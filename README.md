# STM32F411 Root — stan obecny i rozbudowa o CarStarter

Dokument opisuje kod projektu `STM32_16.NRF24L01 _F411_Root` oraz plan jego
rozbudowy. **Obsługa CarStartera po stronie Root jest na razie planowana.**
Schematy poniżej rozdzielają działające elementy od przyszłych zmian.

Root pracuje na **STM32F411CEU6 z FreeRTOS / CMSIS-RTOS2**. CarStarter działa
bez RTOS; urządzenia wymieniają wiadomości przez wspólny protokół radiowy.

## 1. Obecna sieć

```mermaid
flowchart LR
    M["MeasurementUnit · ID 0x02\nPomiary światła, temperatury,\nciśnienia i wilgotności"]
    R["Root · ID 0x01\nOdbiór, weryfikacja i logowanie"]
    P["Komputer\nTerminal USB CDC"]
    C["CarStarter · ID 0x03\nIntegracja z Root do wykonania"]
    M -->|"Szyfrowane raporty nRF24L01"| R
    R -->|"Logi USB"| P
    C -.->|"Planowana komunikacja"| R
```

| Urządzenie | Wpis w `communicationDevices` | ID | Adres nRF — kolejność tablicy | Obsługa w obecnym Root |
|---|---:|---|---|---|
| Root | 0 | `0x01` | `E7 E7 E7 E7 A1` | urządzenie lokalne |
| MeasurementUnit | 1 | `0x02` | `E7 E7 E7 E7 B2` | autoryzowany peer i trasa |
| CarStarter | 2 | `0x03` | `E7 E7 E7 E7 C3` | wpis istnieje; brak autoryzacji i trasy w aplikacji |

Tabela adresów i kluczy jest w [CommunicationDevices.c](Core/Src/CommunicationDevices.c).
Sam wpis w tabeli nie uruchamia obsługi urządzenia: aplikacja musi osobno
autoryzować peer i zarejestrować trasę. Kluczy nie powielamy w dokumentacji.

## 2. Gdzie znajduje się logika Root

| Plik | Rola |
|---|---|
| [main.c](Core/Src/main.c) | HAL, zegary, GPIO/SPI1, uruchomienie kernela RTOS |
| [freertos.c](Core/Src/freertos.c) | zadania aplikacji, inicjalizacja komunikacji, odbiór i logowanie |
| [Communication.c](Core/Src/Communication.c) | kolejki TX/RX, routing i obsługa wiadomości |
| [SecureCommunication.c](Core/Src/SecureCommunication.c) | inicjalizacja sesji, autoryzacja peerów, interfejs SecureTransport |
| [SecureTransport.c](Core/Src/SecureTransport.c) | dzielenie i składanie dłuższych wiadomości |
| [SecureProtocol.c](Core/Src/SecureProtocol.c) | format ramki, uwierzytelnianie, szyfrowanie i anty-replay |
| [NrfLink.c](Core/Src/NrfLink.c) / [nRF24L01.c](Core/Src/nRF24L01.c) | transmisja przez SPI i sterowanie radiem |
| [UsbDebug.c](Core/Src/UsbDebug.c) | kolejka logów oraz wysyłanie przez USB CDC |
| [SecureSessionStorage.c](Core/Src/SecureSessionStorage.c) | trwały licznik uruchomień we Flash STM32 |

`while (1)` w `main.c` jest pustą pętlą awaryjną po `osKernelStart()`.
Normalna praca Root odbywa się w zadaniach z `freertos.c`.

### Uruchomienie i zadania — aktualny schemat

```mermaid
flowchart TD
    A["main.c: HAL_Init + SystemClock_Config"] --> B["GPIO + SPI1"]
    B --> C["osKernelInitialize + MX_FREERTOS_Init"]
    C --> D["Utworzenie kolejki logów USB i zadań"]
    D --> E["osKernelStart"]
    E --> F["defaultTask\nUSB CDC, logi, LED"]
    E --> G["CommunicationTa\nSecure, radio, routing, RX/TX"]
    E --> H["ReadSensorsTask\nObecnie bez aktywnych pomiarów"]
    G --> I["Odebrana wiadomość → DebugMessage"]
    I --> J["Kolejka UsbDebug"]
    J --> F
```

| Zadanie | Priorytet | Stos | Aktualna praca |
|---|---|---:|---|
| `defaultTask` | Normal | 1024 B | inicjalizacja USB, `UsbDebug_Process()`, zmiana LED i log `ROOT alive` co 15 s; `osDelay(2)` |
| `CommunicationTa` | High | 4096 B | inicjalizacja Secure/radia/tras, `Communication_Process()`, opróżnianie RX do logów; `osDelay(1)` |
| `ReadSensorsTask` | BelowNormal | 2048 B | czeka na komunikację, następnie pętla z `osDelay(10000)`; przykładowe wysyłanie jest zakomentowane |

Powyższe opóźnienia `osDelay` są podane w tickach RTOS. HAL ma osobną bazę
czasu na TIM10, zdefiniowaną w `stm32f4xx_hal_timebase_tim.c`.

Inicjalizacja zadania komunikacji przebiega kolejno:

1. Utworzenie lokalnej sesji Root z trwałym licznikiem uruchomień.
2. Autoryzacja MeasurementUnit z jego indywidualnym kluczem.
3. Uruchomienie nRF z fizycznym adresem Root.
4. Inicjalizacja `Communication` i dodanie trasy do MeasurementUnit.
5. Pętla odbioru i nadawania; odebrane wiadomości trafiają do `DebugMessage`.

Przy błędzie inicjalizacji kod loguje przyczynę i pozostaje w pętli oczekiwania.
Nie ma obecnie automatycznej ponownej inicjalizacji po takim błędzie.

### Warstwy komunikacji — aktualny przepływ

```mermaid
flowchart LR
    RF["nRF24L01"] --> N["nRF24L01.c / NrfLink"]
    N --> C["Communication\nRX + routing TX"]
    C --> S["SecureCommunication\nSecureTransport / SecureProtocol"]
    S --> Q["Kolejka wiadomości RX"]
    Q --> T["CommunicationTa\nDebugMessage"]
    T --> U["UsbDebug → USB CDC"]
```

W odbiorze najpierw sprawdzana jest ramka Secure, następnie ewentualnie składana
wiadomość aplikacyjna. TX przechodzi przez kolejkę, szyfrowanie/fragmentację,
wybór adresu docelowego i nRF. Radio po nadawaniu wraca do nasłuchu na adresie Root.

## 3. Aktualne parametry i ograniczenia

| Element | Konfiguracja z kodu |
|---|---|
| Zegar systemowy | 96 MHz, HSE 25 MHz i PLL |
| SPI1 | mode 0, 8 bitów, MSB first, preskaler /16 — 6 MHz |
| Piny SPI1 | PA5 SCK, PA6 MISO, PA7 MOSI |
| nRF CE / CS | PA2 / PA3 |
| Pozostałe oznaczenia GPIO | LED PC13, `SPI1_EEPROM_CS` PA4 |
| Radio | kanał 76, 1 Mb/s, 0 dBm, adresy 5 B, dynamic payload, AutoACK |
| Ramka Secure | maks. 32 B; nagłówek 13 B, tag 8 B, dane do 11 B |
| Wiadomość aplikacyjna | do 256 B przez fragmentację |
| Szyfrowanie / uwierzytelnianie | AES-128-CTR / skrócony AES-CMAC 8 B |
| Kolejki `Communication` | TX 3 wiadomości, RX 3 wiadomości |
| Timeout wysyłania ramki | 30 ms |

Obecnie Root loguje typ, nadawcę, odbiorcę i payload. Nie ma cache pomiarów,
dekodowania stanu samochodu ani śledzenia wykonania polecenia. Nazwy typów
pomiarowych są w [SecureProtocol.h](Core/Inc/SecureProtocol.h).

USB CDC odbiera pakiety i ustawia `recvDone` / `recvLen`, ale aplikacja nie ma
jeszcze parsera poleceń. Samo wpisanie `car start` do terminala nie wykona akcji.

Root stale obsługuje radio; obecna aplikacja nie realizuje cyklu STOP.
Usypianie urządzeń pomiarowych i CarStartera jest ich lokalną funkcją.

### Trwałe dane i reset

Licznik uruchomień Root jest zapisywany w sektorze 7 wewnętrznego Flash,
`0x08060000–0x0807FFFF`. Linker ogranicza obszar programu do **384 KiB**, aby
oddzielić go od tego sektora. Oznaczenie CS pamięci na PA4 nie oznacza, że
obecny Root używa zewnętrznej W25Q64.

Licznik wysłanych/odebranych ramek jest częścią sesji Secure. Stan anty-replay
odebranych sesji peerów nie jest obecnie odtwarzany przez aplikację Root po
resecie. Trwały licznik własnych uruchomień i trwały stan odebranych wiadomości
to osobne zagadnienia; nie należy opisywać ich jako jednej funkcji.

## 4. Docelowa rozbudowa o CarStarter — plan

Założenie organizacyjne: zachować obecne zadanie komunikacji i dodać **jeden
moduł obsługi samochodu**, oparty na przygotowanym `RootCarClient.c/.h`.
Nie tworzyć osobnego zadania RTOS dla każdej komendy czy każdego pomiaru.
Obsługa MeasurementUnit pozostaje równolegle aktywna.

```mermaid
flowchart TD
    PC["Terminal USB\ncar status / start / stop / timeout"] --> RX["Callback USB\nKopia danych do bufora RX"]
    RX --> PARSE["defaultTask\nSkładanie linii + parser komend"]
    PARSE --> CMD["Kolejka żądań aplikacji"]
    CMD --> COMM["CommunicationTa\nWłaściciel radia i stanu klienta"]
    COMM --> CLIENT["RootCarClient\nToken READY, request ID, wynik operacji"]
    CLIENT --> NET["Communication + Secure + nRF"]
    NET <-->|"Szyfrowane wiadomości"| CAR["CarStarter 0x03\nPomiary i sterowanie silnikiem"]
    NET <-->|"Raporty pomiarowe"| MEAS["MeasurementUnit 0x02"]
    COMM --> CACHE["Cache danych\nWartość + ważność + czas odbioru"]
    COMM --> LOG["UsbDebug\nPotwierdzenia, wyniki, błędy"]
    LOG --> PC
```

Na diagramie cały przepływ od parsera USB do klienta samochodu jest **planem**.
Obecnie istnieją już transport, Secure, kolejki komunikacji i logowanie USB.

Zasady współbieżności planowanej implementacji:

- Callback USB tylko kopiuje odebrane bajty do bufora; bez wywołań radia i Flash.
  Pakiety USB nie są granicami komend: trzeba składać linie zakończone CR/LF
  i obsłużyć przepełnienie bufora.
- Parser przekazuje żądania do kolejki aplikacji. Nie blokuje logowania USB.
- `CommunicationTa` obsługuje radio, klienta CarStartera i identyfikatory operacji.
- Z tego samego zadania aktualizowany jest cache i generowane są odpowiedzi/logi.
  Przy odczycie cache z innych zadań trzeba zapewnić spójny snapshot.

### Etapy wdrożenia

| Etap | Zmiana | Warunek zakończenia |
|---|---|---|
| 1. Połączenie | autoryzacja i trasa do wpisu 0x03, dispatch po `sourceId` | Root odbiera CarStarter i nadal odbiera MeasurementUnit |
| 2. Odczyty | dekodowanie TELEMETRY / READY / TIMEOUT / RESULT, cache | poprawne wartości i jawne oznaczenie danych nieaktualnych |
| 3. USB | bufor RX, parser linii i kolejka żądań | odczyty oraz niepoprawne komendy obsługiwane bez blokowania radia |
| 4. Sterowanie | START/STOP, ustawianie czasu, trwałe request ID | rozróżnienie przyjęcia i wyniku, brak ponownego startu po utracie odpowiedzi |
| 5. Sprawdzenie całości | reset, brak zasięgu, sen, pełne kolejki | poprawna reakcja na błędy i równoległa obsługa obu urządzeń |

## 5. Dostępność CarStartera i wykonanie polecenia

CarStarter ma około **30 s aktywności + 60 s STOP**, więc w spoczynku raporty
przychodzą mniej więcej co 90 s plus obsługa peryferiów. Podczas rozruchu
i aktywnych timerów pozostaje aktywny, a raportuje co 60 s. Skonfigurowane USB
diagnostyczne również może utrzymywać go aktywnego.

Root nie może zakładać, że brak odpowiedzi podczas snu oznacza awarię. Cache
powinien rozróżniać: aktualne dane, oczekiwanie na planowy kontakt i przekroczony
czas kontaktu. Proponowany próg oznaczenia danych jako przeterminowanych to
**180 s od ostatniego poprawnego raportu**; to parametr do wdrożenia i pomiarów.

READY udostępnia sesję, numer okna i pozostały czas jego ważności. Token jest
wymagany dla START, STOP i SET_TIMEOUT. Klient rezerwuje 1 s marginesu na
transmisję. Kolejne READY w tym samym oknie nie przedłużają jego terminu.

```mermaid
sequenceDiagram
    participant U as Użytkownik / USB
    participant R as Root — plan
    participant C as CarStarter
    C->>R: TELEMETRY + TIMEOUT + READY
    U->>R: car start
    R->>R: Sprawdź token, zapisz nowy request ID
    R->>C: START(session, window, request ID)
    C-->>R: RESULT: ACCEPTED
    C->>C: Kluczyk → impuls START → ocena napięcia
    C-->>R: RESULT: STARTED albo START_FAILED
    R-->>U: Wynik operacji
    Note over R,C: Gdy brak wyniku, Root odczytuje status przed decyzją o kolejnej próbie
```

Planowany stan operacji w Root: `oczekuje na dostępność → wysłano → przyjęto →
zakończono wynikiem`. Należy dodać także stan `wynik nieznany` po przekroczeniu
czasu odpowiedzi. Sprzętowy AutoACK nRF potwierdza odbiór radiowy, a nie
uruchomienie silnika ani wykonanie polecenia aplikacyjnego.

START nie powinien być wykonywany automatycznie po wielu cyklach oczekiwania.
Proponowana polityka: oczekiwanie na najbliższe READY z jawnym limitem czasu
i możliwością anulowania; po upływie limitu ponowne zlecenie przez użytkownika.
To zachowanie wymaga dopiero implementacji. Utrata odpowiedzi nie może
powodować samoczynnego wysłania nowej intencji START z innym request ID.

Identyfikator nowej intencji START powinien być niezerowy, trwały i zapisany
przed wysłaniem. Powtórzenie tej samej intencji używa tego samego ID. Restart
Root nie może przywracać licznika do wartości, które wcześniej wykorzystano.

## 6. Planowane komendy USB i cache

Poniższe komendy **nie są jeszcze zaimplementowane**:

| Komenda | Planowane działanie |
|---|---|
| `car status` | żądanie raportu stanu; pokazanie wieku i ważności danych |
| `car temperature` | świeży pomiar DS18B20 |
| `car voltage` | żądanie napięcia w ramach pełnego raportu |
| `car start` | żądanie rozruchu z aktualnym tokenem i request ID |
| `car stop` | żądanie zgaszenia z aktualnym tokenem |
| `car timeout` | odczyt zapisanego limitu gaszenia |
| `car timeout 900` | zapis 900 s; dopuszczalny zakres 30–3600 s |

Cache CarStartera powinien przechowywać: stan silnika `unknown/stopped/running`,
napięcie w mV, temperaturę w setnych °C, flagi poprawności pomiarów, aktywne
timery, czas pozostały do zgaszenia, zapisany limit, czas odbioru oraz ostatni
wynik operacji. `unknown` i nieważny pomiar trzeba pokazywać jawnie.
Napięcie nie jest bezpośrednim pomiarem procentu naładowania akumulatora.

Ustawienie limitu podczas pracy CarStartera zmienia bieżące odliczanie liczone
od zakończenia próby rozruchu. Root powinien potwierdzić zapis dopiero po
`TIMEOUT_SAVED`, a odczytaną wartość pokazać jako ustawienie urządzenia.

Pojedynczy klik lokalnego przycisku CarStartera anuluje automatyczne gaszenie,
podwójny uruchamia osobne odliczanie 20 s, a długi jest logowany. Root powinien
prezentować te lokalne zmiany na podstawie telemetrii i wyników, bez ponownego
narzucania poprzedniego stanu. Lokalny timer działa niezależnie od łączności.

## 7. Kontrakt wiadomości CarStartera

Liczby wielobajtowe są kodowane **big endian**. Sesja u32 i okno u16 tworzą
token. Wiadomości samochodu mają do 11 B payloadu i mieszczą się w jednej
ramce Secure; nie wymagają zmiany mechanizmu fragmentacji.

| Typ | Kod | Payload / odpowiedź |
|---|---|---|
| GET_TEMPERATURE | `0x20` | pusty; odpowiedź TEMPERATURE `0x02`, ASCII °C lub `ERR` |
| GET_VOLTAGE | `0x21` | pusty; odpowiedź pełnym raportem |
| GET_STATUS | `0x22` | pusty; odpowiedź pełnym raportem |
| START | `0x23` | session u32 + window u16 + request ID u32 |
| SET_TIMEOUT | `0x24` | session u32 + window u16 + seconds u16 |
| GET_TIMEOUT | `0x25` | pusty; odpowiedź TIMEOUT |
| STOP | `0x26` | session u32 + window u16 |
| READY | `0x28` | session u32 + window u16 + pozostałe sekundy u8 + wersja u8 |
| TELEMETRY | `0x29` | wersja, stan silnika, flagi, napięcie, temperatura, czas pozostały, limit |
| RESULT | `0x2A` | kod komendy u8 + wynik u8 + request ID u32 |
| TIMEOUT | `0x2B` | seconds u16 |

Pełny układ TELEMETRY, kody RESULT oraz przygotowane funkcje klienta:

- [Protokół CarStartera](<../STM32_16.NRF24L01 _F411_CarStarter/Integration/ROOT_PROTOCOL.md>)
- [RootCarClient.h](<../STM32_16.NRF24L01 _F411_CarStarter/Integration/RootCarClient.h>)
- [RootCarClient.c](<../STM32_16.NRF24L01 _F411_CarStarter/Integration/RootCarClient.c>)
- [CarProtocol.h](<../STM32_16.NRF24L01 _F411_CarStarter/Core/Inc/CarProtocol.h>)
- [Opis działania CarStartera](<../STM32_16.NRF24L01 _F411_CarStarter/README.md>)

Te pliki znajdują się w sąsiednim projekcie; nie zostały jeszcze włączone do
kompilacji Root. Klient pomocniczy obsługuje token i budowanie żądań, ale nie
zastępuje parsera USB, cache ani pełnej maszyny stanów operacji.

Nie należy kopiować do Root plików `Communication.c/.h` z CarStartera: jego
wersja używa statycznych kolejek bez RTOS, podczas gdy Root ma kolejki CMSIS.
Nie należy też zastępować obecnego `SecureSessionStorage` wersją zależną od
W25Q64 bez osobnej decyzji o pamięci Root. Oba urządzenia muszą zachować
zgodność formatu ramek, ID, adresów i kluczy.

## 8. Sprawdzenie po przyszłym wdrożeniu

- Odbiór i rozróżnienie raportów 0x02 / 0x03; brak regresji MeasurementUnit.
- Odrzucanie ramek z błędnym tagiem, starego tokena i powtórzonego START.
- USB: komendy podzielone pomiędzy pakiety, kilka komend w pakiecie,
  niepoprawne argumenty, zbyt długa linia i pełna kolejka.
- Sen CarStartera, najbliższe READY, anulowanie oczekiwania i limit jego czasu.
- Brak AutoACK, brak wyniku aplikacyjnego po ACCEPTED i odczyt statusu.
- Reset Root lub CarStartera w trakcie oczekiwania/operacji, bez automatycznego
  ponownego rozruchu; trwałość request ID i licznika sesji.
- Zmiana limitu podczas pracy, lokalny przycisk oraz nieważne/stare pomiary.

Ten README dokumentuje aktualny kod i uzgodniony kierunek rozbudowy.
Implementacja kolejnych etapów powinna aktualizować status sekcji planowanych.
Przykłady w `!STM32_NRF__RTOS_ENC_Example` są osobną dokumentacją referencyjną.
