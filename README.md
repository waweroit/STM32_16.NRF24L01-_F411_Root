# STM32F411 Root — MeasurementUnit i CarStarter

Root pracuje na STM32F411CEU6 z FreeRTOS / CMSIS-RTOS2. Odbiera raporty
MeasurementUnit (0x02), obsługuje CarStarter (0x03) i udostępnia komendy przez
USB CDC. CarStarter działa bez RTOS; format Secure i parametry radia są wspólne.

**Stan implementacji:** firmware Root zawiera routing, autoryzację obu urządzeń,
cache samochodu, parser USB i śledzenie wyników poleceń. Kompilacja i testy
logiki nie zastępują pomiarów na sprzęcie. Nie wykonano flashowania ani testu
radiowego z dwoma fizycznymi urządzeniami.

## 1. Aktualny schemat sieci

```mermaid
flowchart LR
    M["MeasurementUnit · 0x02\nŚwiatło, temperatura, ciśnienie, wilgotność"]
    R["Root · 0x01\nFreeRTOS + routing + Secure"]
    P["Komputer / terminal USB CDC"]
    C["CarStarter · 0x03\nPomiary i sterowanie samochodem"]
    M -->|"Szyfrowane raporty"| R
    C <-->|"READY, raporty, polecenia, wyniki"| R
    P <-->|"Komendy i logi USB"| R
```

| Urządzenie | Indeks tabeli | ID | Adres nRF — kolejność tablicy |
|---|---:|---|---|
| Root | 0 | `0x01` | `E7 E7 E7 E7 A1` |
| MeasurementUnit | 1 | `0x02` | `E7 E7 E7 E7 B2` |
| CarStarter | 2 | `0x03` | `E7 E7 E7 E7 C3` |

Adresy i klucze: [CommunicationDevices.c](Core/Src/CommunicationDevices.c).
MeasurementUnit i CarStarter są osobno autoryzowane i mają osobne trasy.
Kluczy nie powielamy w README.

## 2. Gdzie znajduje się logika

| Plik | Zadanie |
|---|---|
| [main.c](Core/Src/main.c) | inicjalizacja HAL, zegarów, GPIO/SPI, uruchomienie RTOS |
| [freertos.c](Core/Src/freertos.c) | zadania, kolejka żądań USB, autoryzacja i trasy, dispatch wiadomości |
| [RootCar.c](Core/Src/RootCar.c) / [RootCar.h](Core/Inc/RootCar.h) | parser USB, cache, tokeny, maszyna stanów komend samochodu |
| [CarProtocol.h](Core/Inc/CarProtocol.h) | typy wiadomości samochodu i kodowanie big endian |
| [Communication.c](Core/Src/Communication.c) | istniejące kolejki CMSIS TX/RX i routing |
| [SecureCommunication.c](Core/Src/SecureCommunication.c) | inicjalizacja sesji i autoryzacja peerów |
| [SecureTransport.c](Core/Src/SecureTransport.c) / [SecureProtocol.c](Core/Src/SecureProtocol.c) | fragmentacja, szyfrowanie, tagi, liczniki |
| [NrfLink.c](Core/Src/NrfLink.c) / [nRF24L01.c](Core/Src/nRF24L01.c) | warstwa radia/SPI |
| [UsbDebug.c](Core/Src/UsbDebug.c) | kolejka logów USB |
| [SecureSessionStorage.c](Core/Src/SecureSessionStorage.c) | licznik uruchomień i trwałe identyfikatory START |

Pętla `while (1)` w `main.c` jest pętlą awaryjną po `osKernelStart()`.
Normalna aplikacja pracuje w zadaniach `freertos.c`. Obsługa samochodu jest
w jednym module RootCar, bez nowych zadań RTOS dla poszczególnych komend.

```mermaid
flowchart TD
    A["main.c: HAL + zegary + GPIO + SPI1"] --> B["Kernel init + kolejki + RootCar_Init"]
    B --> C["osKernelStart"]
    C --> D["defaultTask\nUSB, parser linii, logi, LED"]
    C --> E["CommunicationTa\nSecure, nRF, trasy, stan samochodu"]
    C --> F["ReadSensorsTask\nObecnie bez aktywnych pomiarów"]
    D -->|"Kolejka 8 żądań"| E
    E -->|"Kolejka logów"| D
```

| Zadanie | Priorytet | Stos | Działanie |
|---|---|---:|---|
| defaultTask | Normal | 2048 B | inicjalizacja USB, parser, `UsbDebug_Process`, LED / ROOT alive co 15 s; osDelay(2) |
| CommunicationTa | High | 4096 B | radio, Secure, oba urządzenia, żądania i `RootCar_Process`; osDelay(1) |
| ReadSensorsTask | BelowNormal | 2048 B | czeka na komunikację, następnie osDelay(10000); kod przykładowy jest zakomentowany |

Tick RTOS: 1 kHz. HAL używa osobnego TIM10. Heap FreeRTOS: **24576 B**.
Kolejka logów ma 16 wpisów. Utworzenie wymaganych kolejek jest sprawdzane;
niepowodzenie zatrzymuje inicjalizację. Błędy komunikacji tego samego rodzaju
są logowane najwyżej raz na sekundę, żeby nie wypierały odpowiedzi na komendy.

Przy nieudanej inicjalizacji sesji/radia/trasy zadanie komunikacji nadal pozostaje
w pętli błędu, jak w pierwotnym kodzie. Automatyczne odtwarzanie po takim błędzie
nie jest jeszcze zaimplementowane.

## 3. USB → polecenie → radio → wynik

```mermaid
flowchart TD
    PC["Terminal USB"] --> IRQ["CDC_Receive_FS\nKopia pakietu przed ponownym uzbrojeniem RX"]
    IRQ --> RING["Pierścień SPSC 512 B\nBez RTOS i Flash w IRQ"]
    RING --> PARSE["defaultTask\nSkładanie linii CR/LF i parser"]
    PARSE --> QUEUE["Kolejka 8 żądań aplikacji"]
    QUEUE --> CAR["CommunicationTa / RootCar\nToken, request ID, cache i wynik"]
    CAR --> SEND["Communication TX → Secure → nRF"]
    SEND <-->|"Wiadomości samochodu"| DEVICE["CarStarter"]
    DEVICE --> RX["nRF → Secure → kolejka RX"]
    RX --> CAR
    CAR --> LOG["UsbDebug → terminal"]
```

Pakiet USB nie jest granicą komendy: obsługiwane są części linii i kilka linii
w jednym pakiecie. Linia może mieć do 95 znaków, rozróżniana jest wielkość liter.
Niedozwolone znaki, przepełniona linia lub pierścień nie mogą wykonać fragmentu
polecenia. Po przepełnieniu pierścienia należy wysłać pustą linię, a potem
powtórzyć komendę. Pełna kolejka żądań daje jawny komunikat odrzucenia.

Tylko CommunicationTa zmienia stan klienta i korzysta z radia/Flash. Parser
z defaultTask przekazuje żądania przez kolejkę. Cache nie jest współdzielony
bezpośrednio pomiędzy zadaniami. Odebrane wiadomości MeasurementUnit nadal
trafiają do `DebugMessage`; wiadomości CarStartera są dekodowane w RootCar.

## 4. Terminal USB Root — komendy i odczyt pomiarów

Otwórz port COM modułu Root. Polecenia wpisuj małymi literami i kończ przez
CR, LF lub CRLF. Wpisz `help` (alias `car help`), aby wyświetlić listę poleceń.

### CarStarter (0x03)

Na porcie COM Root odebrany raport samochodu i odpowiedź na `car temperature`
mają ten sam nagłówek `[RX]` co pomiary MeasurementUnit. Przykładowe linie:

```text
[RX] SRC=0x03 DST=0x01 TYPE=0x29 LEN=11 DATA="engine=stopped voltage=10060mV adc=valid temp=25.37C remaining=0s limit=900s flags=0x03"
[RX] SRC=0x03 DST=0x01 TYPE=0x02 LEN=5 DATA="25.37"
```

`LEN` oznacza liczbę bajtów danych w wiadomości radiowej. W raporcie
`0x29` pole `DATA` pokazuje te dane po zdekodowaniu. CarStarter wysyła
po raporcie również ramkę limitu (`0x2B`). Root pomija jej osobny wydruk,
jeśli limit jest już znany i ma tę samą wartość. Przy pierwszym odczycie
samego limitu, zmianie wartości lub odpowiedzi na `car timeout` pokazuje np.
`[RX] SRC=0x03 DST=0x01 TYPE=0x2B LEN=2 DATA="900s"`.
Pola lokalne Root (`age`, `op`, `id`) można odczytać przez `car cache`.

| Komenda | Działanie |
|---|---|
| car status | pokazuje cache i zleca świeży raport urządzenia |
| car temperature | zleca nową konwersję DS18B20 |
| car voltage | pokazuje cache i żąda pełnego raportu z napięciem |
| car timeout | odczytuje limit gaszenia |
| car debug on | włącza szczegółowe logi USB CarStartera i czeka na potwierdzenie |
| car debug off | wyłącza szczegółowe logi USB CarStartera i czeka na potwierdzenie |
| `car timeout <sekundy>` | ustawia limit od 30 do 3600 sekund, np. `car timeout 900` |
| `car thresholds` | odczytuje progi wykrywania pracy i zatrzymania w mV |
| `car thresholds 12960 12950` | zapisuje w CarStarterze próg pracy od 12,960 V i próg zatrzymania poniżej 12,950 V |
| car start | nowa intencja START z trwałym, niezerowym request ID |
| `car start 10` | START na 10 minut po świeżej telemetrii i aktualnym READY |
| car stop | żądanie zgaszenia; potwierdzenie przyjęcia i wynik są osobne |
| car cancel | anuluje tylko oczekiwanie przed przekazaniem do kolejki radia |
| car cache | lokalny odczyt cache i stanu operacji; bez transmisji |

Jednocześnie śledzona jest jedna operacja. Podczas niej nowe żądanie otrzymuje
BUSY. `car cache`, `car help` i `car cancel` pozostają dostępne. Komendy START/STOP
przekazane już do warstwy komunikacji nie mogą być wycofane przez `car cancel`.
Root nie realizuje automatycznego ponawiania poleceń sterujących.
Telemetria `0x29` rozpoczyna raport CarStartera. Przy odczycie lub zapisie
progów ROOT czeka na końcowe `READY` i dodatkowe 50 ms na przejście radia
CarStartera do nasłuchu. WetherAI może złożyć polecenie przez USB zaraz po
telemetrii. Odczyt `car thresholds` może być ponowiony maksymalnie dwa razy
w ramach 5 s oczekiwania. Udany zapis daje `CAR thresholds saved ...`.
Wpis `ROOT TX ACK dst=0x03 type=0x2D` oznacza potwierdzenie radiowe
odczytu. Osobny wpis `CAR thresholds ...` potwierdza odpowiedź aplikacyjną.

Logi szczegółowe CarStartera są domyślnie wyłączone. Polecenie debug czeka
na READY tak jak odczyty, a po wysłaniu ma 5 s na odpowiedź. Potwierdzenie
ma postać `CAR debug ON confirmed` lub `CAR debug OFF confirmed`.
Logi RX/TX, okien, snu i rejestrów radia są widoczne na USB CarStartera.
Ustawienie pozostaje w RAM podczas STOP i wraca do OFF po resecie
CarStartera. Włączenie logów pozwala na uśpienie i odłączenie USB.
ROOT zachowuje diagnostykę rejestrów i adresów po inicjalizacji radia
oraz po błędach łącza. Polecenie debug steruje szczegółowymi logami CarStartera.

Root wypisuje `ROOT STAT` co 15 s. Liczniki ramek i zapełnienia kolejek są
narastające od startu, a `measurement_types` pokazuje typy zaakceptowanych
pomiarów od poprzedniego podsumowania. W masce bity od 0 do 3 oznaczają
temperaturę, ciśnienie, wilgotność i światło.

Dla progów `ROOT DIAG` pokazuje wiek `READY`, czas w kolejce TX, wynik radia
i odebraną odpowiedź. `observed_ack_to_ce_us` mierzy czas od wykrycia ACK przez
STM32 do ustawienia CE w trybie RX. `ack_poll_interval_us` podaje odstęp od
poprzedniego sprawdzenia statusu, a dla pierwszego odczytu od wyzwolenia TX.
Wynik nie obejmuje sprzętowego czasu wejścia radia w nasłuch po ustawieniu CE.

### MeasurementUnit (0x02)

MeasurementUnit sam wysyła pomiary przez radio. Root wypisuje każdy odebrany
pomiar na porcie COM. Parser USB Root nie ma komendy do odpytywania tego modułu.

Aby odczytać temperaturę, poczekaj na linię zaczynającą się od
`[RX] SRC=0x02 DST=0x01 TYPE=0x02`. Wartość znajdziesz w polu `DATA`.
Pozostałe raporty z tego samego źródła rozpoznasz po polu `TYPE`.

| TYPE | Pomiar |
|---|---|
| `0x02` | Temperatura |
| `0x03` | Ciśnienie |
| `0x04` | Wilgotność |
| `0x05` | Natężenie oświetlenia |

## 5. Dostępność i maszyna stanów

CarStarter ma około 30 s aktywności + 60 s STOP. W spoczynku raporty przychodzą
około co 90 s plus obsługa peryferiów. Podczas pracy silnika, rozruchu i
lokalnych timerów CarStarter oraz radio pozostają aktywne, raporty są co 60 s,
a token READY zmienia się co 30 s. USB CarStartera domyślnie pozwala na STOP
(`CAR_USB_KEEP_AWAKE=0`) i jest ponownie inicjalizowane po wybudzeniu.
Po starcie MCU CarStarter czeka 10 s na otwarcie COM. Root stale obsługuje radio.

Każde żądanie radiowe czeka na aktualny READY, najwyżej **120 s**. READY zawiera
sesję, numer 30-sekundowego okna i pozostały czas jego ważności. Root zachowuje
1 s marginesu na transmisję. Kolejne READY nie przedłużają terminu tego samego
okna. Po przekazaniu żądania do kolejki TX biegnie termin odpowiedzi:

| Żądanie | Termin odpowiedzi |
|---|---:|
| START / STOP | do końca ważności READY + 25 s. Od pierwszego ACCEPTED 25 s na wynik końcowy |
| odczyt / ustawienie czasu lub progów | 5 s |

```mermaid
stateDiagram-v2
    [*] --> IDLE
    IDLE --> WAIT_READY: komenda
    WAIT_READY --> CANCELLED: car cancel
    WAIT_READY --> FAILED: brak dostępności przez 120 s / błąd pamięci START
    WAIT_READY --> WAIT_ACCEPT: sterowanie przekazane do TX
    WAIT_READY --> WAIT_RESULT: odczyt przekazany do TX
    WAIT_ACCEPT --> WAIT_RESULT: ACCEPTED
    WAIT_ACCEPT --> DONE: wynik końcowy bez odebranego ACCEPTED
    WAIT_ACCEPT --> FAILED: odmowa urządzenia
    WAIT_ACCEPT --> UNKNOWN: brak odpowiedzi / zmiana sesji
    WAIT_RESULT --> DONE: prawidłowa odpowiedź końcowa
    WAIT_RESULT --> FAILED: błąd / timeout odczytu
    WAIT_RESULT --> UNKNOWN: timeout sterowania / zmiana sesji
    DONE --> WAIT_READY: następna komenda
    FAILED --> WAIT_READY: następna komenda
    CANCELLED --> WAIT_READY: następna komenda
    UNKNOWN --> WAIT_READY: odczyt statusu lub jawna nowa intencja po weryfikacji
    UNKNOWN --> DONE: spóźniony wynik sukcesu dla bieżącego ID
    UNKNOWN --> FAILED: spóźniony wynik błędu dla bieżącego ID
```

AutoACK nRF oznacza odbiór radiowy; nie potwierdza uruchomienia silnika.
Przy nieznanym wyniku START/STOP Root zleca odczyt statusu po uzyskaniu
ważnego READY. Jeśli później dotrze wynik dla zapamiętanego ID, Root wypisuje
`CAR LATE RESULT` i aktualizuje `car cache`, gdy cache nadal pokazuje tę
operację. STOP używa ID w sesji Secure ROOT, więc wynik poprzedniego STOP
nie kończy nowszego żądania. Format STOP wymaga aktualizacji obu firmware’ów.
Po nieznanym wyniku zapisu progów ich wartości można sprawdzić
przez `car thresholds`. Po nieznanym wyniku START kolejny START
jest blokowany do rozliczenia spóźnionego wyniku lub odebrania świeżego raportu
po przejściu do UNKNOWN z ważnym pomiarem, zatrzymanym silnikiem i zakończoną
sekwencją. Po resecie Root nie wznawia oczekujących operacji.

### START z WetherAI

WetherAI wysyła jedną komendę `car start <minuty>` przy ręcznym i zaplanowanym
starcie. ROOT używa świeżej telemetrii z tego samego raportu co aktualny
`READY`. Jeśli telemetria jeszcze nie dotarła, komenda czeka na raport
z CarStartera. Po `READY` ROOT zostawia 50 ms na powrót radia do nasłuchu.

```mermaid
sequenceDiagram
    participant W as WetherAI
    participant R as ROOT
    participant C as CarStarter
    W->>R: car start 10
    C-->>R: TELEMETRY 0x29 i READY 0x28
    R->>R: Sprawdza stan i trwale rezerwuje ID
    R->>C: START 0x23 z tokenem, ID i minutami
    C->>C: Weryfikuje stan i zapisuje ID wraz z czasem
    C-->>R: ACCEPTED
    C->>C: Lokalna sekwencja rozruchu
    C-->>R: STARTED lub START_FAILED i nowa telemetria
    R-->>W: Wynik START i stan silnika oraz timera
```

Przy `UNKNOWN` ROOT może wykonać jeden odczyt statusu. WetherAI korzysta
z telemetrii odebranej po przekazaniu START do radia. Raport z działającym
silnikiem, zgodnym limitem i aktywnym timerem potwierdza obserwowany stan.
Ręczne `car start` bez minut używa zapisanego limitu i dotychczasowej ramki
10 B. Wariant z minutami wymaga bieżącego firmware CarStartera i ROOT.

### Fizyczna sekwencja START po stronie CarStarter

Termin „fizyczna sekwencja START” oznacza sterowanie rzeczywistymi wyjściami MCU
podłączonymi do instalacji samochodu, a nie komunikację HTTP/USB/nRF. Po
zaakceptowaniu `START 0x23` CarStarter wykonuje lokalnie:

1. `KEY=true` — załączenie linii zapłonu/kluczyka.
2. Po `CAR_KEY_SETTLE_MS = 200 ms`: `START_BUTTON=true`.
3. Po `CAR_BUTTON_PULSE_MS = 2200 ms`: `START_BUTTON=false`.
4. Obserwację napięcia po impulsie przez maksymalnie `CAR_START_OBSERVE_MS = 15000 ms`.
   `KEY` pozostaje włączony do potwierdzenia rozruchu lub upływu tego czasu.
5. CarStarter potwierdza rozruch i wyłącza `KEY`, gdy ważny pomiar jest równy
   zapisanemu progowi pracy (`runningMv`) lub wyższy.
6. Jeżeli silnik jest rozpoznany jako pracujący, CarStarter uzbraja lokalny
   `autoStop` z wcześniej potwierdzonym limitem. Timer działa w MCU niezależnie
   od Raspberry Pi i Roota.

## 6. Cache samochodu

### Przykład odczytu przez `car cache`

```text
CAR FRESH engine=stopped voltage=10064mV adc=valid temp=25.06C remaining=0s limit=900s flags=0x03 age=0s op=IDLE id=0
```

CarStarter zgłosił zatrzymany silnik, napięcie 10,064 V i temperaturę 25,06 °C.
Limit automatycznego gaszenia wynosi 900 s (15 min). W tym przykładzie żaden
licznik gaszenia nie jest aktywny, więc `remaining=0s`.

| Pole | Jak odczytać wartość |
|---|---|
| `flags=0x03` | W ostatnim pełnym raporcie ustawione były bity `0x01` i `0x02`. CarStarter uznał oba pomiary za ważne. |
| `age=0s` | Od odebrania przez Root ostatniego pełnego raportu minęła mniej niż sekunda. Root wyświetla `FRESH` poniżej 180 s, a od 180 s wyświetla `STALE`. Osobna odpowiedź na `car temperature` aktualizuje temperaturę i zachowuje dotychczasowy wiek pełnego raportu. |
| `op=IDLE` | Stan obsługi polecenia po stronie Root. W stanie początkowym `IDLE` Root nie czeka na wykonanie komendy. Pozostałe stany operacji pokazuje diagram w sekcji 5. |
| `id=0` | Identyfikator żądania rozruchu. Zero oznacza brak przypisanego numeru. Root nadaje niezerowy numer przy przygotowaniu `car start` do wysłania i po nim rozpoznaje odpowiedź dla tego żądania. |

Każdy ustawiony bit pola `flags` ma osobne znaczenie.

| Bit | Maska | Znaczenie ustawionego bitu |
|---|---|---|
| 0 | `0x01` | Pomiar napięcia z ADC jest ważny. |
| 1 | `0x02` | Pomiar temperatury jest ważny. |
| 2 | `0x04` | Trwa odliczanie do automatycznego zgaszenia silnika. |
| 3 | `0x08` | Aktywny jest licznik gaszenia uruchomiony przyciskiem. |
| 4 | `0x10` | CarStarter wykonuje sekwencję sterowania silnikiem. |
| 5 | `0x20` | CarStarter pracuje z ustawieniami w RAM, bez dostępnej pamięci trwałej W25Q64. |

### Aktualizacja danych

Root dekoduje stan silnika (`unknown/stopped/running`), napięcie w mV,
temperaturę w setnych °C, flagi pomiarów, aktywne timery, czas pozostały do
zgaszenia, limit gaszenia oraz wynik operacji. Przechowuje czasy odbioru.
Raport starszy niż **180 s** jest oznaczany STALE; nieważny ADC nie potwierdza
stanu silnika. Temperatura ma własną ważność i czas odbioru. Napięcie nie jest
przeliczane na procent naładowania akumulatora.

`car cache` nie odświeża daty pomiaru. Pozostały czas jest przybliżany przez
odjęcie wieku raportu od ostatniej wartości; dane przeterminowane nie wskazują
aktualnego odliczania. Limit z SET_TIMEOUT jest potwierdzany dopiero wynikiem
TIMEOUT_SAVED. Zmiany lokalnym przyciskiem CarStartera są odzwierciedlane
w telemetrii/wynikach i nie powodują przywracania poprzedniego ustawienia.

## 7. Parametry komunikacji i format danych

| Element | Konfiguracja |
|---|---|
| Zegar MCU / SPI1 | 96 MHz / mode 0, 8 bitów, MSB, /16 = 6 MHz |
| Piny SPI1 | PA5 SCK, PA6 MISO, PA7 MOSI |
| nRF CE / CS | PA2 / PA3 |
| Radio | kanał 100, 250 kb/s, 0 dBm, adres 5 B, dynamic payload, AutoACK |
| Secure | AES-128-CTR + AES-CMAC 8 B |
| Ramka | do 32 B: nagłówek 13 B + dane do 11 B + tag 8 B |
| Wiadomość aplikacyjna | do 256 B, fragmentacja istniejącej warstwy |
| Communication | kolejki CMSIS TX 3 / RX 3; timeout ramki 30 ms |

Wartości samochodu są big endian; bez surowych struktur C i float.
Kody są w lokalnym [CarProtocol.h](Core/Inc/CarProtocol.h).

| Typ | Kod | Payload / odpowiedź |
|---|---|---|
| GET_TEMPERATURE | 0x20 | pusty → TEMPERATURE 0x02, ASCII °C lub ERR |
| GET_VOLTAGE / GET_STATUS | 0x21 / 0x22 | pusty → pełny raport |
| START | 0x23 | session u32 + window u16 + request ID u32. Opcjonalny bajt minut 1–30 |
| SET_TIMEOUT | 0x24 | session u32 + window u16 + seconds u16 |
| GET_TIMEOUT | 0x25 | pusty → TIMEOUT |
| STOP | 0x26 | session u32 + window u16 + request ID u32 |
| SET_DEBUG | 0x27 | jeden bajt 00/01 → odpowiedź 0x27 z aktualnym stanem logów |
| READY | 0x28 | session u32 + window u16 + pozostałe sekundy u8 + wersja u8 |
| TELEMETRY | 0x29 | 11 B: wersja, silnik, flagi, napięcie, temperatura, czas pozostały, limit |
| RESULT | 0x2A | kod komendy u8 + wynik u8 + request ID u32. Dla STOP także sesja ROOT u32 |
| TIMEOUT | 0x2B | seconds u16 |

Root sprawdza nadawcę, długość, wersję i zakresy danych przed aktualizacją cache.
Dla START wynik zawiera pasujący request ID. Dla STOP ROOT dopasowuje wynik
po ID żądania i własnej sesji Secure.

Pełne offsety i kody wyników:
[Protokół CarStartera](<../STM32_16.NRF24L01 _F411_CarStarter/Integration/ROOT_PROTOCOL.md>).
Zachowanie wykonawcze, czujniki i lokalny przycisk:
[README CarStartera](<../STM32_16.NRF24L01 _F411_CarStarter/README.md>).
Pomocniczy klient w jego folderze Integration był punktem wyjścia; Root używa
teraz własnego kompletnego modułu RootCar. Nie kopiować wersji Communication
bez RTOS ani portu W25Q64 z CarStartera do Root.

## 8. Trwałe dane Root

Root korzysta z wewnętrznego Flash STM32. Oznaczenie CS na PA4 nie oznacza
aktywnej obsługi zewnętrznej W25Q64.

| Obszar | Zakres | Zastosowanie |
|---|---|---|
| Sektory 0–5 | 0x08000000–0x0803FFFF | program — linker **256 KiB** |
| Sektor 6 | 0x08040000–0x0805FFFF | trwały dziennik request ID START |
| Sektor 7 | 0x08060000–0x0807FFFF | istniejący licznik uruchomień sesji Secure |

Przed każdą nową intencją START zapisywany i weryfikowany jest ID oraz jego
uzupełnienie bitowe. Dopiero potem żądanie trafia do TX. Utrata zasilania
podczas rezerwacji nie może spowodować wysłania częściowo zapisanego ID.
Pominięte rezerwacje są dopuszczalne; ponowne użycie wykonanego ID nie jest.

Sektor 6 mieści **16384 rezerwacje** i nie jest automatycznie kasowany. Pełny,
nieczytelny lub niepoprawny dziennik blokuje nowy START z komunikatem błędu;
odczyty i STOP pozostają dostępne. Dotychczasowej zawartości sektora 6 nie
kasujemy przy pierwszym uruchomieniu. Przy starych danych w tym obszarze
konieczne jest świadome przygotowanie pamięci. Nie kasować liczników sesji
ani request ID jako rutynowej metody rozwiązywania błędów komunikacji.

Root zachowuje własny licznik bootów po resecie. Stan odbioru sesji peerów
pozostaje w RAM, jak w pierwotnej aplikacji: nie wdrożono trwałego odtwarzania
całego anty-replay odbiornika. CarStarter sam sprawdza token okna i przechowuje
swoje liczniki. Po resecie Root nie wysyła sterowania samoczynnie.

## 9. Budowanie i testy

W CubeIDE nowe pliki są w Core/Src i Core/Inc. Odświeżyć projekt i budować
Debug / Release. Alternatywnie:

```powershell
python tools/build.py
python tools/build.py --debug
python -m pip install --target build/test-deps unicorn pyelftools
python tools/test.py
```

`--gcc <pełna ścieżka do arm-none-eabi-gcc.exe>` wskazuje konkretny kompilator.
Wyniki: `build/release/Root.elf/.hex` i `build/debug/Root.elf/.hex`.
Skrypt wykrywa toolchain STM32CubeIDE w C:/ST. Testy mogą też korzystać
z zależności zainstalowanych wcześniej w sąsiednim projekcie CarStarter.

Testy wykonują produkcyjny kod ARM C w Unicorn. Obejmują składanie pakietów USB,
CR/LF, niepoprawne argumenty, długie linie, overflow i pełną kolejkę, cykl
START/STOP, utratę ACCEPTED/wyniku bez ponowienia sterowania, odrzucanie
niepasujących ID, tokeny, rollover ticka, reset sesji, walidację cache i trwały
dziennik ID z przerwanym zapisem oraz pełnym/uszkodzonym sektorem.
Nie emulują USB/nRF jako peryferiów ani rzeczywistego programowania Flash.

Po regeneracji CubeMX zachować stos defaultTask 512 słów, heap 24576 B,
wywołania aplikacji w USER CODE oraz rezerwację sektorów 6 i 7 w obu linkerach.
Nie włączać przykładów z `!STM32_NRF__RTOS_ENC_Example` do kompilacji firmware.

## 10. Co pozostaje do sprawdzenia lub dalszej rozbudowy

- Fizyczna łączność trzech urządzeń i brak regresji raportów MeasurementUnit.
- USB CDC na płytce: odczyty, zapis czasu, START/STOP, sen i kolejne READY.
- Reset każdego MCU, utrata zasięgu i odpowiedzi oraz zachowanie lokalnego
  przycisku/timera CarStartera podczas braku kontaktu z Root.
- Rzeczywiste zużycie stosów, heap oraz trwałość danych po zaniku zasilania.
- Ewentualne automatyczne odtwarzanie radia po błędzie inicjalizacji,
  trwały cache / anty-replay odbiornika oraz osobny interfejs użytkownika.
- Procedura serwisowej migracji pełnego dziennika request ID, zachowująca
  monotoniczność identyfikatorów. Obecnie program blokuje START po zapełnieniu.

To są dalsze prace; obsługa poleceń i schematy z wcześniejszych sekcji są już
częścią bieżącego firmware Root.
