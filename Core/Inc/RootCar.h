#ifndef ROOT_CAR_H
#define ROOT_CAR_H
#include <stdbool.h>
#include <stdint.h>
#define ROOT_CAR_ID 0x03u
#define ROOT_CAR_STALE_MS 180000u
#define ROOT_CAR_WAIT_READY_MS 120000u
typedef enum { ROOT_CAR_STATUS, ROOT_CAR_TEMPERATURE, ROOT_CAR_VOLTAGE,
    ROOT_CAR_START, ROOT_CAR_STOP, ROOT_CAR_TIMEOUT_GET, ROOT_CAR_TIMEOUT_SET,
    ROOT_CAR_DEBUG_ON, ROOT_CAR_DEBUG_OFF, ROOT_CAR_THRESHOLDS_GET, ROOT_CAR_THRESHOLDS_SET,
    ROOT_CAR_CANCEL, ROOT_CAR_CACHE, ROOT_CAR_HELP } RootCarCommandType;
typedef struct {
    RootCarCommandType type;
    uint16_t seconds, runningMv, stoppedMv;
    uint8_t startMinutes;
} RootCarCommand;
typedef enum { ROOT_CAR_IDLE, ROOT_CAR_WAIT_READY, ROOT_CAR_WAIT_ACCEPT,
    ROOT_CAR_WAIT_RESULT, ROOT_CAR_DONE, ROOT_CAR_FAILED, ROOT_CAR_UNKNOWN,
    ROOT_CAR_CANCELLED } RootCarOperation;
typedef struct {
    bool (*send)(uint8_t type, const uint8_t *data, uint16_t length);
    bool (*nextRequestId)(uint32_t *id);
    bool (*submit)(const RootCarCommand *command);
    void (*log)(const char *text);
} RootCarIo;
typedef struct {
    bool haveTelemetry, haveTimeout, temperatureValid, ready, startUncertain;
    uint8_t engine, flags, validSeconds;
    uint16_t millivolts, remainingSeconds, timeoutSeconds, window;
    int16_t temperature;
    uint32_t telemetryAt, temperatureAt, contactAt, readyAt, session;
    RootCarOperation operation;
    RootCarCommand command;
    uint32_t requestId, operationAt, sentAt, uncertainAt;
    uint8_t lastResult;
} RootCarState;
/* Init once before starting RTOS tasks. Protocol/cache/state functions are
 * owned by CommunicationTa. USB producer/consumer use a separate SPSC ring. */
void RootCar_Init(const RootCarIo *io);
void RootCar_SetLocalSession(uint32_t session);
void RootCar_Command(const RootCarCommand *command, uint32_t now);
void RootCar_Process(uint32_t now);
bool RootCar_OnMessage(uint8_t source, uint8_t destination, uint8_t type, const uint8_t *data, uint16_t length, uint32_t now);
const RootCarState *RootCar_GetState(void); /* communication task only */
bool RootCar_ParseLine(const char *line, RootCarCommand *command);
void RootCar_UsbReceiveISR(const uint8_t *data, uint32_t length);
void RootCar_UsbProcess(void); /* defaultTask only */
void RootCar_GetUsbStats(unsigned *rxPeakBytes, unsigned *rxDroppedPackets);
#endif
