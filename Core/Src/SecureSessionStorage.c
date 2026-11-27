#include "SecureSessionStorage.h"

#include "stm32f4xx_hal.h"

#define SECURE_SESSION_FLASH_ADDRESS     0x08060000u
#define SECURE_SESSION_FLASH_END_ADDRESS 0x08080000u
#define SECURE_SESSION_MAX_COUNTER       0x00FFFFFFu
#define SECURE_SESSION_EMPTY_WORD        0xFFFFFFFFu

static bool ProgramCounter(uint32_t address, uint32_t counter);
static bool EraseStorageSector(void);

bool SecureSessionStorage_NextCarRequestId(uint32_t *requestId)
{
    /* ID + complement, programmed in that order. A torn reservation never
     * reaches the radio. Sector is deliberately never erased automatically:
     * losing the high-water mark would allow an earlier ID to be reused. */
    const uint32_t first = 0x08040000u, end = 0x08060000u;
    uint32_t last = 0u, freeAddress = end;
    bool anyNonblank = false, haveValid = false;
    if (requestId == NULL) return false;
    for (uint32_t addr = first; addr < end; addr += 8u)
    {
        uint32_t id = *(const volatile uint32_t *)addr;
        uint32_t check = *(const volatile uint32_t *)(addr + 4u);
        if (id == UINT32_MAX && check == UINT32_MAX)
        {
            if (freeAddress == end) freeAddress = addr;
        }
        else
        {
            anyNonblank = true;
            /* Never append in a hole before a later occupied/torn record. */
            freeAddress = end;
            if (id != 0u && id != UINT32_MAX && check == ~id)
            {
                if (haveValid && id <= last) return false;
                last = id;
                haveValid = true;
            }
        }
    }
    if ((anyNonblank && !haveValid) || freeAddress == end || last >= UINT32_MAX-1u) return false;
    uint32_t next = last + 1u;
    if (!ProgramCounter(freeAddress, next) || !ProgramCounter(freeAddress + 4u, ~next)) return false;
    if (*(const volatile uint32_t *)freeAddress != next ||
        *(const volatile uint32_t *)(freeAddress + 4u) != ~next) return false;
    *requestId = next;
    return true;
}

bool SecureSessionStorage_NextBootCounter(uint32_t *bootCounter)
{
    uint32_t address;
    uint32_t lastCounter = 0u;
    uint32_t nextCounter;
    uint32_t freeAddress = SECURE_SESSION_FLASH_END_ADDRESS;

    if (bootCounter == NULL)
    {
        return false;
    }

    for (address = SECURE_SESSION_FLASH_ADDRESS;
         address < SECURE_SESSION_FLASH_END_ADDRESS;
         address += sizeof(uint32_t))
    {
        uint32_t value = *(const volatile uint32_t *)address;

        if (value == SECURE_SESSION_EMPTY_WORD)
        {
            freeAddress = address;
            break;
        }

        if (value == 0u || value > SECURE_SESSION_MAX_COUNTER)
        {
            return false;
        }

        lastCounter = value;
    }

    if (lastCounter >= SECURE_SESSION_MAX_COUNTER)
    {
        return false;
    }

    nextCounter = lastCounter + 1u;

    if (freeAddress >= SECURE_SESSION_FLASH_END_ADDRESS)
    {
        if (!EraseStorageSector())
        {
            return false;
        }
        freeAddress = SECURE_SESSION_FLASH_ADDRESS;
    }

    if (!ProgramCounter(freeAddress, nextCounter))
    {
        return false;
    }

    *bootCounter = nextCounter;
    return true;
}

static bool ProgramCounter(uint32_t address, uint32_t counter)
{
    HAL_StatusTypeDef status;

    if (HAL_FLASH_Unlock() != HAL_OK)
    {
        return false;
    }

    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP | FLASH_FLAG_OPERR | FLASH_FLAG_WRPERR |
                           FLASH_FLAG_PGAERR | FLASH_FLAG_PGPERR | FLASH_FLAG_PGSERR);

    status = HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, address, counter);
    (void)HAL_FLASH_Lock();

    if (status != HAL_OK)
    {
        return false;
    }

    return *(const volatile uint32_t *)address == counter;
}

static bool EraseStorageSector(void)
{
    FLASH_EraseInitTypeDef erase = {0};
    uint32_t sectorError = 0u;
    HAL_StatusTypeDef status;

    if (HAL_FLASH_Unlock() != HAL_OK)
    {
        return false;
    }

    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP | FLASH_FLAG_OPERR | FLASH_FLAG_WRPERR |
                           FLASH_FLAG_PGAERR | FLASH_FLAG_PGPERR | FLASH_FLAG_PGSERR);

    erase.TypeErase = FLASH_TYPEERASE_SECTORS;
    erase.Sector = FLASH_SECTOR_7;
    erase.NbSectors = 1u;
    erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;

    status = HAL_FLASHEx_Erase(&erase, &sectorError);
    (void)HAL_FLASH_Lock();

    return status == HAL_OK && sectorError == 0xFFFFFFFFu;
}
