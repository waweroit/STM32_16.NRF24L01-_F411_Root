# Domena Root

Root to brama na STM32F411CEU6 z FreeRTOS i CMSIS-RTOS2. Dwa obszary odpowiedzialności to odbiór telemetrii z węzłów i obsługa zdalnych poleceń samochodu. Warstwa komunikacji łączy oba obszary z USB CDC i nRF24L01. Węzły sieci to Root (`0x01`), MeasurementUnit (`0x02`) i CarStarter (`0x03`). [README projektu](../../README.md)

- `RootCar` obsługuje polecenia USB, aktualność cache, identyfikatory żądań i maszynę stanów komunikacji z CarStarterem. `READY` otwiera okno dla poleceń. AutoACK potwierdza ramkę radiową, a `ACCEPTED` przyjęcie polecenia przez CarStarter. Wynik końcowy jest osobną wiadomością. `UNKNOWN` oznacza brak rozstrzygnięcia i może uruchomić odczyt statusu. `car cache` zwraca lokalny stan, a `car status` dodatkowo zleca świeży odczyt. [RootCar.c](../../Core/Src/RootCar.c)
- Telemetria MeasurementUnit obejmuje światło, temperaturę, ciśnienie i wilgotność. Rozpoznawaj ją po źródle i typie wiadomości. Dane z CarStartera mają odrębne formaty i trasy. [README projektu](../../README.md)
- Kod protokołu określa bieżące formaty ramek, a README opisuje oczekiwania odbiorców USB. Przy rozbieżności zapisz wersje obu firmware’ów, ID żądania oraz obserwowany wynik. Zmiany po stronie USB sprawdzaj również w kliencie, np. WetherAI. Zmiany formatu ramek sprawdzaj po obu stronach połączenia. [CarProtocol.h](../../Core/Inc/CarProtocol.h)

Repozytorium nie ma osobnego glosariusza ani katalogu ADR. Terminy i kontrakty są opisane w README oraz w nagłówkach protokołów.
