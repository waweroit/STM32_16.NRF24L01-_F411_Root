# Narzędzia i weryfikacja

Root to projekt STM32CubeIDE w C z FreeRTOS i CMSIS-RTOS2. Plik `.ioc` deklaruje STM32CubeMX 6.18.1 i pakiet STM32Cube FW_F4 V1.28.3.

| Narzędzie | Sprawdzone środowisko lub dostęp |
| --- | --- |
| Platforma | Windows, PowerShell, Python 3.14.4 |
| Kompilator | GNU Tools for STM32 14.3.rel1, GCC 14.3.1, wykrywany w `C:/ST` przez `tools/build.py` |
| Testy | Unicorn 2.1.4 i pyelftools 0.33 z katalogu zależności sąsiedniego CarStartera |
| GitHub | Odczyt przez konektor i publiczne API. Uprawnień zapisu nie weryfikowano. |

Sprawdzone polecenia z katalogu głównego:

```powershell
python tools/build.py
python tools/build.py --debug
python tools/test.py
```

Wyniki kompilacji to `build/release/Root.elf` i `build/debug/Root.elf` oraz odpowiadające pliki HEX. `--gcc` pozwala wskazać inny kompilator. Testy można uruchomić także z zależnościami projektu w `build/test-deps`. [Budowanie i testy w README](../../README.md#9-budowanie-i-testy)

Repozytorium nie ma osobnego polecenia lint. Do kontroli białych znaków można użyć `git diff --check`. Pełna kontrola bieżących zmian zgłosiła spacje na końcu wierszy w istniejącej wygenerowanej mapie w `Debug/`.

Unicorn sprawdza kod ARM z zastępczymi peryferiami, w tym parser USB, cykl komend, terminy READY, cache, dziennik ID i zachowanie warstwy radiowej. USB CDC, fizyczną łączność między trzema węzłami i operacje Flash sprawdzaj na płytce. Przed wgraniem zweryfikuj płytkę, wariant i plik ELF. Przy regeneracji CubeMX stosuj ustawienia pamięci i instrukcje dla plików `USER CODE` opisane w README. [Weryfikacja sprzętowa](../../README.md#10-co-pozostaje-do-sprawdzenia-lub-dalszej-rozbudowy)
