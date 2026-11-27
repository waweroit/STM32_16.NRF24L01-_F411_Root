#include "NrfLink.h"
#include <string.h>

#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
static uint8_t registers[32][5], command, offset, txOutcome;
static bool selected, ceHigh, txLoaded, txAttempted, failRestore, failFifo, ackAddressMatched;
static bool dropDynpd;
static bool refusePowerDown;
static HAL_StatusTypeDef restoreFailure;
static SPI_HandleTypeDef spi;
static GPIO_TypeDef gpio;
static uint32_t tick;

uint32_t HAL_GetTick(void) { return tick; }
void HAL_Delay(uint32_t delay) { tick += delay; }
void HAL_GPIO_WritePin(GPIO_TypeDef *port, uint16_t pin, GPIO_PinState state)
{
    (void)port;
    if (pin==2u) { selected=state==GPIO_PIN_RESET; offset=0u; }
    if (pin==1u) {
        ceHigh=state==GPIO_PIN_SET;
        if (ceHigh && txLoaded && !(registers[0][0]&1u)) {
            ackAddressMatched=memcmp(registers[10],registers[16],5u)==0;
            registers[7][0] |= txOutcome;
            txLoaded=false; txAttempted=true;
        }
    }
}
HAL_StatusTypeDef HAL_SPI_TransmitReceive(SPI_HandleTypeDef *handle, uint8_t *tx,
    uint8_t *rx, uint16_t size, uint32_t timeout)
{
    (void)timeout;
    if (handle!=&spi || !selected || size!=1u || offset>5u) return HAL_ERROR;
    *rx=0u;
    if (offset==0u) {
        command=*tx;
        if (command==0x17u && failFifo) return HAL_TIMEOUT;
        if (command==0x2au && failRestore && txAttempted) {
            failRestore=false;
            return restoreFailure;
        }
        if (command==0xa0u) txLoaded=true;
    } else if (command<32u) *rx=registers[command][offset-1u];
    else if ((command&0xe0u)==0x20u) {
        if (command==0x27u) registers[7][0] &= ~*tx;
        else if (command==0x20u && refusePowerDown && !(*tx&2u)) registers[0][offset-1u]=*tx|2u;
        else registers[command&31u][offset-1u]=(dropDynpd && command==0x3cu) ? 0u : *tx;
    }
    ++offset;
    return HAL_OK;
}
int RadioTests(void)
{
    NrfLink_t link;
    const uint8_t local[]={0xe7,0xe7,0xe7,0xe7,0xa1};
    const uint8_t destination[]={0xe7,0xe7,0xe7,0xe7,0xc3};
    const uint8_t frame[]={1u,2u,3u};
    CHECK(NrfLink_Init(&link,&spi,&gpio,1u,&gpio,2u,local)==NRF24_OK);
    CHECK(ceHigh && !selected && registers[0][0]==0x0fu && registers[1][0]==1u);
    refusePowerDown=true;
    CHECK(NRF24_PowerDown(&link.radio)==NRF24_ERROR && !ceHigh);
    refusePowerDown=false;
    for (unsigned wake=0u; wake<3u; ++wake) {
        CHECK(NRF24_PowerDown(&link.radio)==NRF24_OK && !ceHigh && !(registers[0][0]&2u));
        CHECK(memcmp(registers[10],local,5u)==0);
        uint32_t before=tick;
        CHECK(NRF24_StartListening(&link.radio)==NRF24_OK && ceHigh && registers[0][0]==0x0fu);
        CHECK(tick-before>=2u);
        CHECK(NRF24_PowerDown(&link.radio)==NRF24_OK);
        CHECK(NrfLink_Init(&link,&spi,&gpio,1u,&gpio,2u,local)==NRF24_OK);
        CHECK(ceHigh && registers[28][0]==1u && registers[29][0]==4u &&
              memcmp(registers[10],local,5u)==0);
    }
    for (unsigned outcome=0u; outcome<2u; ++outcome) {
        txOutcome=outcome ? 0x10u : 0x20u;
        NRF24_Status_t expected=outcome ? NRF24_MAX_RETRY : NRF24_OK;
        CHECK(NrfLink_SendFrame(&link,destination,frame,sizeof(frame),30u)==expected);
        CHECK(ceHigh && !selected && ackAddressMatched && registers[0][0]==0x0fu);
        CHECK(memcmp(registers[10],local,5u)==0 && memcmp(registers[16],destination,5u)==0);
        CHECK(link.txFailureSnapshotValid==(outcome!=0u));
        if (outcome) {
            CHECK(link.txFailureConfig==0x0eu);
            CHECK(memcmp(link.txFailureAddress,destination,5u)==0);
            CHECK(memcmp(link.txFailureAckAddress,destination,5u)==0);
        }

    }
    for (unsigned failure=0u; failure<2u; ++failure) {
        txAttempted=false; failRestore=true; txOutcome=0x10u;
        restoreFailure=failure ? HAL_TIMEOUT : HAL_ERROR;
        NRF24_Status_t expected=failure ? NRF24_TIMEOUT : NRF24_ERROR;
        CHECK(NrfLink_SendFrame(&link,destination,frame,sizeof(frame),30u)==expected);
        CHECK(!ceHigh && !selected && !failRestore);
    }
    uint8_t received[32], length=99u;
    failFifo=true;
    CHECK(NrfLink_ReceiveFrame(&link,received,sizeof(received),&length)==NRF24_TIMEOUT);
    CHECK(length==0u && !selected);
    failFifo=false; registers[23][0]=0x11u;
    CHECK(NrfLink_ReceiveFrame(&link,received,sizeof(received),&length)==NRF24_OK && length==0u);
    /* FEATURE can latch while the per-pipe DPL bit fails to latch. */
    memset(registers,0,sizeof(registers)); dropDynpd=true;
    CHECK(NrfLink_Init(&link,&spi,&gpio,1u,&gpio,2u,local)==NRF24_ERROR);
    CHECK(!ceHigh && !selected && !link.radio.dynamicPayloadEnabled && registers[29][0]==4u);
    dropDynpd=false;
    CHECK(NrfLink_Init(&link,&spi,&gpio,1u,&gpio,2u,local)==NRF24_OK);
    CHECK(ceHigh && link.radio.dynamicPayloadEnabled && registers[28][0]==1u);
    return 0;
}
