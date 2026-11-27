#ifndef TEST_HAL_H
#define TEST_HAL_H
#include <stdint.h>
#include <stddef.h>
typedef enum { HAL_OK, HAL_ERROR, HAL_BUSY, HAL_TIMEOUT } HAL_StatusTypeDef;
typedef enum { GPIO_PIN_RESET, GPIO_PIN_SET } GPIO_PinState;
typedef struct { unsigned unused; } GPIO_TypeDef;
typedef struct { unsigned unused; } SPI_HandleTypeDef;
void HAL_GPIO_WritePin(GPIO_TypeDef *port, uint16_t pin, GPIO_PinState state);
HAL_StatusTypeDef HAL_SPI_TransmitReceive(SPI_HandleTypeDef *spi, uint8_t *tx,
    uint8_t *rx, uint16_t size, uint32_t timeout);
void HAL_Delay(uint32_t delay);
uint32_t HAL_GetTick(void);
typedef struct { uint32_t TypeErase, VoltageRange, Sector, NbSectors; } FLASH_EraseInitTypeDef;
#define FLASH_FLAG_EOP 1u
#define FLASH_FLAG_OPERR 2u
#define FLASH_FLAG_WRPERR 4u
#define FLASH_FLAG_PGAERR 8u
#define FLASH_FLAG_PGPERR 16u
#define FLASH_FLAG_PGSERR 32u
#define FLASH_TYPEPROGRAM_WORD 0u
#define FLASH_TYPEERASE_SECTORS 0u
#define FLASH_SECTOR_7 7u
#define FLASH_VOLTAGE_RANGE_3 3u
#define __HAL_FLASH_CLEAR_FLAG(flags) ((void)(flags))
HAL_StatusTypeDef HAL_FLASH_Unlock(void);
HAL_StatusTypeDef HAL_FLASH_Lock(void);
HAL_StatusTypeDef HAL_FLASH_Program(uint32_t type, uint32_t address, uint64_t value);
HAL_StatusTypeDef HAL_FLASHEx_Erase(FLASH_EraseInitTypeDef *erase, uint32_t *error);
#endif
