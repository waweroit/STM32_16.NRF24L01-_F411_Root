/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * File Name          : freertos.c
  * Description        : Code for freertos applications
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */

/* Includes ------------------------------------------------------------------*/
#include "FreeRTOS.h"
#include "task.h"
#include "main.h"
#include "cmsis_os.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>
#include "spi.h"
#include "UsbDebug.h"
#include "SecureCommunication.h"
#include "Communication.h"
#include "CommunicationLink.h"
#include "NrfLink.h"
#include "CommunicationDevices.h"
#include "RootCar.h"
#include "SecureSessionStorage.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
/* USER CODE BEGIN Variables */
volatile uint8_t ToggleLed = 1u;

/*
 * Select this firmware instance from the central device table.
 * currentDevice is ROOT Device 0x01, measurementDevice is Device 0x02.
 */
static const CommunicationDevice_t * const measurementDevice = &communicationDevices[1];
static const CommunicationDevice_t * const currentDevice = &communicationDevices[0];

static SecureCommunication_t secureCommunication;
static NrfLink_t nrfLink;
static Communication_t communication;
static bool radioReady;
static osMessageQueueId_t carCommandQueue;
static atomic_uint carCommandPeak, carCommandFull;
static uint32_t carFrames, measurementFrames, measurementKinds;
static bool CarSend(uint8_t type, const uint8_t *data, uint16_t length);
static bool CarSubmit(const RootCarCommand *command);
/* USER CODE END Variables */

/* Definitions for defaultTask */
osThreadId_t defaultTaskHandle;
const osThreadAttr_t defaultTask_attributes = {
  .name = "defaultTask",
  .stack_size = 512 * 4,
  .priority = (osPriority_t) osPriorityNormal,
};

/* Definitions for CommunicationTa */
osThreadId_t CommunicationTaHandle;
const osThreadAttr_t CommunicationTa_attributes = {
  .name = "CommunicationTa",
  .stack_size = 1024 * 4,
  .priority = (osPriority_t) osPriorityHigh,
};

/* Definitions for ReadSensorsTask */
osThreadId_t ReadSensorsTaskHandle;
const osThreadAttr_t ReadSensorsTask_attributes = {
  .name = "ReadSensorsTask",
  .stack_size = 512 * 4,
  .priority = (osPriority_t) osPriorityBelowNormal,
};

/* Private function prototypes -----------------------------------------------*/
/* USER CODE BEGIN FunctionPrototypes */
static void LogCommunicationError(CommunicationStatus_t status);
static void LogRadioState(void);
static NRF24_Status_t InitRadio(void);
static void LogQueueStats(void);
/* USER CODE END FunctionPrototypes */

void StartDefaultTask(void *argument);
void StartCommunicationTask(void *argument);
void StartReadSensorsTask(void *argument);

extern void MX_USB_DEVICE_Init(void);
void MX_FREERTOS_Init(void); /* (MISRA C 2004 rule 8.1) */

/**
  * @brief  FreeRTOS initialization
  * @param  None
  * @retval None
  */
void MX_FREERTOS_Init(void) {
  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* USER CODE BEGIN RTOS_MUTEX */
  /* add mutexes, ... */
  /* USER CODE END RTOS_MUTEX */

  /* USER CODE BEGIN RTOS_SEMAPHORES */
  /* add semaphores, ... */
  /* USER CODE END RTOS_SEMAPHORES */

  /* USER CODE BEGIN RTOS_TIMERS */
  /* start timers, add new ones, ... */
  /* USER CODE END RTOS_TIMERS */

  /* USER CODE BEGIN RTOS_QUEUES */
  if (!UsbDebug_CreateOsObjects()) Error_Handler();
  carCommandQueue = osMessageQueueNew(8u, sizeof(RootCarCommand), NULL);
  if (carCommandQueue == NULL) Error_Handler();
  const RootCarIo carIo = {CarSend, SecureSessionStorage_NextCarRequestId, CarSubmit, Debug};
  RootCar_Init(&carIo);
  /* USER CODE END RTOS_QUEUES */

  /* Create the thread(s) */
  /* creation of defaultTask */
  defaultTaskHandle = osThreadNew(StartDefaultTask, NULL, &defaultTask_attributes);

  /* creation of CommunicationTa */
  CommunicationTaHandle = osThreadNew(StartCommunicationTask, NULL, &CommunicationTa_attributes);

  /* creation of ReadSensorsTask */
  ReadSensorsTaskHandle = osThreadNew(StartReadSensorsTask, NULL, &ReadSensorsTask_attributes);

  /* USER CODE BEGIN RTOS_THREADS */
  /* add threads, ... */
  /* USER CODE END RTOS_THREADS */

  /* USER CODE BEGIN RTOS_EVENTS */
  /* add events, ... */
  /* USER CODE END RTOS_EVENTS */
}

/* USER CODE BEGIN Header_StartDefaultTask */
/**
  * @brief  Function implementing the defaultTask thread.
  * @param  argument: Not used
  * @retval None
  */
/* USER CODE END Header_StartDefaultTask */
void StartDefaultTask(void *argument)
{
  /* init code for USB_DEVICE */
  MX_USB_DEVICE_Init();
  /* USER CODE BEGIN StartDefaultTask */
  uint32_t lastLedToggle = HAL_GetTick();
  (void)argument;

  DebugPrintf("Device 0x%02X started\r\n", currentDevice->deviceId);

  for (;;)
  {
    uint32_t now = HAL_GetTick();

    RootCar_UsbProcess();
    UsbDebug_Process();

    if (ToggleLed != 0u && (uint32_t)(now - lastLedToggle) >= 15000u)
    {
      lastLedToggle = now;
      HAL_GPIO_TogglePin(BLUE_LED_GPIO_Port, BLUE_LED_Pin);
      Debug("ROOT alive\r\n");
    }

    osDelay(2u);
  }
  /* USER CODE END StartDefaultTask */
}

/* USER CODE BEGIN Header_StartCommunicationTask */
/**
* @brief Function implementing the CommunicationTa thread.
* @param argument: Not used
* @retval None
*/
/* USER CODE END Header_StartCommunicationTask */
void StartCommunicationTask(void *argument)
{
  /* USER CODE BEGIN StartCommunicationTask */
  CommunicationMessage_t receivedMessage;
  CommunicationLink_t linkInterface;
  NRF24_Status_t nrfStatus;
  (void)argument;

  /* 1. Software/security layer: logical Device ID + key. */
  if (!SecureCommunication_Init(&secureCommunication,
                                currentDevice->deviceId,
                                currentDevice->deviceKey))
  {
    Debug("SecureCommunication init failed: boot-counter Flash storage (sector 7, 0x08060000)\r\n");
    for (;;)
    {
      osDelay(1000u);
    }
  }
  RootCar_SetLocalSession(secureCommunication.localSessionId);

  /* Authorize the selected peer with that device's individual key. */
  if (!SecureCommunication_AuthorizePeer(&secureCommunication,
										  measurementDevice->deviceId,
										  measurementDevice->deviceKey))
  {
    Debug("Secure peer authorization failed\r\n");
    for (;;)
    {
      osDelay(1000u);
    }
  }

  const CommunicationDevice_t *carDevice = &communicationDevices[2];
  if (!SecureCommunication_AuthorizePeer(&secureCommunication, carDevice->deviceId, carDevice->deviceKey))
  {
    Debug("CarStarter authorization failed\r\n");
    for (;;) osDelay(1000u);
  }

  /* 2. Hardware/link layer: SPI + GPIO + physical nRF24 address only. */
  nrfStatus = InitRadio();
  if (nrfStatus != NRF24_OK)
  {
    DebugPrintf("NRF init failed: %s\r\n", NRF24_StatusToString(nrfStatus));
    LogRadioState();
    for (;;)
    {
      osDelay(1000u);
    }
  }

  /* 3. Generic routing joins SecureCommunication with the selected HW link. */
  linkInterface = NrfLink_AsCommunicationLink(&nrfLink);
  if (!Communication_Init(&communication, &secureCommunication, &linkInterface) ||
      !Communication_AddRoute(&communication,
                                measurementDevice->deviceId,
                                measurementDevice->nrfAddress,
                                NRF_LINK_ADDRESS_SIZE) ||
      !Communication_AddRoute(&communication, carDevice->deviceId, carDevice->nrfAddress, NRF_LINK_ADDRESS_SIZE))
  {
    Debug("Communication routing init failed\r\n");
    for (;;)
    {
      osDelay(1000u);
    }
  }

  DebugPrintf("Communication initialized: logical ID=0x%02X\r\n",
              currentDevice->deviceId);
  LogRadioState();
  radioReady = true;
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
  uint32_t radioRetryAt = HAL_GetTick();
  uint32_t statsAt = radioRetryAt;

  for (;;)
  {
    RootCarCommand command;
    /* Bounded drain: the USB producer cannot starve radio service. */
    for (unsigned i = 0u; i < 8u && osMessageQueueGet(carCommandQueue, &command, NULL, 0u) == osOK; ++i)
      RootCar_Command(&command, HAL_GetTick());

    if (!radioReady && HAL_GetTick() - radioRetryAt >= 5000u)
    {
      radioRetryAt = HAL_GetTick();
      nrfStatus = InitRadio();
      radioReady = nrfStatus == NRF24_OK;
      DebugPrintf("ROOT radio recovery: %s\r\n", NRF24_StatusToString(nrfStatus));
      if (radioReady) LogRadioState();
    }
    uint32_t thresholdTxBefore = communication.thresholdTxCount;
    CommunicationStatus_t status = radioReady ? Communication_Process(&communication) : COMMUNICATION_IDLE;
    if (status == COMMUNICATION_OK && thresholdTxBefore != communication.thresholdTxCount)
    {
      uint32_t cyclesPerUs = SystemCoreClock / 1000000u;
      uint32_t restoreCycles = nrfLink.radio.rxCeCycles - nrfLink.radio.txAckCycles;
      DebugPrintf("ROOT DIAG threshold_rx_restore observed_ack_to_ce_us=%lu ack_poll_interval_us=%lu\r\n",
                  (unsigned long)(restoreCycles / cyclesPerUs),
                  (unsigned long)(nrfLink.radio.txAckPollCycles / cyclesPerUs));
    }

    if (status != COMMUNICATION_OK && status != COMMUNICATION_IDLE)
    {
      LogCommunicationError(status);
      CommunicationLinkStatus_t linkStatus = Communication_GetLastLinkStatus(&communication);
      if (status == COMMUNICATION_PROCESS_LINK_ERROR &&
          (linkStatus == COMMUNICATION_LINK_ERROR || linkStatus == COMMUNICATION_LINK_TIMEOUT))
      {
        radioReady = false;
        radioRetryAt = HAL_GetTick();
        /* Don't execute queued control later, after its caller has timed out. */
        uint32_t pendingTx = osMessageQueueGetCount(communication.txQueue);
        if (pendingTx != 0u && osMessageQueueReset(communication.txQueue) == osOK)
        {
          communication.txDiscarded += pendingTx;
          Debug("ROOT radio unavailable: discarded pending TX; control will not be retried\r\n");
        }
      }
    }

    while (Communication_TryReceive(&communication, &receivedMessage))
    {
      if (receivedMessage.sourceId == communicationDevices[2].deviceId)
      {
        ++carFrames;
        if (!RootCar_OnMessage(receivedMessage.sourceId, receivedMessage.destinationId,
                              (uint8_t)receivedMessage.messageType,
                              receivedMessage.payload, receivedMessage.payloadLength, HAL_GetTick()))
          Debug("CAR malformed/unsupported message\r\n");
      }
      else
      {
        if (receivedMessage.sourceId == measurementDevice->deviceId)
        {
          ++measurementFrames;
          unsigned type = receivedMessage.messageType;
          if (type >= MESSAGE_TYPE_TEMPERATURE && type <= MESSAGE_TYPE_LIGHT_MESURMENT)
            measurementKinds |= 1u << (type - MESSAGE_TYPE_TEMPERATURE);
        }
        DebugMessage("RX", receivedMessage.sourceId, receivedMessage.destinationId,
                     (uint8_t)receivedMessage.messageType, receivedMessage.payload,
                     receivedMessage.payloadLength);
      }
    }

    uint32_t now = HAL_GetTick();
    RootCar_Process(now);
    if (now - statsAt >= 15000u)
    {
      statsAt = now;
      LogQueueStats();
    }
    osDelay(1u);
  }
  /* USER CODE END StartCommunicationTask */
}

/* USER CODE BEGIN Header_StartReadSensorsTask */
/**
* @brief Function implementing the ReadSensorsTask thread.
* @param argument: Not used
* @retval None
*/
/* USER CODE END Header_StartReadSensorsTask */
void StartReadSensorsTask(void *argument)
{
  /* USER CODE BEGIN StartReadSensorsTask */
//  static const char helloWorld[] = "Hello World";
//  uint8_t counter = 0;
//  char buffer[32];

  (void)argument;

  while (!Communication_IsInitialized(&communication))
  {
    osDelay(100u);
  }

  osDelay(1000u);

  for (;;)
  {
//	snprintf(buffer, sizeof(buffer), " %.11s %d !", helloWorld, counter);
//
//	if (Communication_Send(&communication,
//						   rootDevice->deviceId,
//						   MESSAGE_TYPE_HEARTBEAT,
//						   buffer,
//						   (uint16_t)strlen(buffer)))
//	{
//	  DebugMessage("TX QUEUED",
//					currentDevice->deviceId,
//					rootDevice->deviceId,
//					(uint8_t)MESSAGE_TYPE_HEARTBEAT,
//					(const uint8_t *)buffer,
//					(uint16_t)strlen(buffer));
//	}
//	else
//	{
//	  Debug("Hello World TX queue failed\r\n");
//	}

	osDelay(10000u);
  }
  /* USER CODE END StartReadSensorsTask */
}

/* Private application code --------------------------------------------------*/
/* USER CODE BEGIN Application */
static NRF24_Status_t InitRadio(void)
{
  NRF24_Status_t status = NrfLink_Init(&nrfLink, &hspi1, NRF24_CE_GPIO_Port, NRF24_CE_Pin,
                     SPI1_NRF24_CS_GPIO_Port, SPI1_NRF24_CS_Pin, currentDevice->nrfAddress);
  if (status == NRF24_OK) {
    uint8_t rfSetup;
    NRF24_Status_t readStatus = NRF24_ReadRegister(&nrfLink.radio, 0x06u, &rfSetup);
    if (readStatus != NRF24_OK) {
        DebugPrintf("WARN NRF RF_SETUP read failed: %s\r\n", NRF24_StatusToString(readStatus));
    } else if ((rfSetup & 0x2Eu) != 0x26u) {
        DebugPrintf("WARN NRF settings not accepted: RF_SETUP=0x%02X, expected 250 kbps / 0 dBm\r\n",
                    (unsigned)rfSetup);
    }
  }
  return status;
}

static void LogRadioState(void)
{
  const uint8_t registers[] = {0x00u, 0x01u, 0x02u, 0x03u, 0x04u, 0x05u, 0x06u,
                               0x1Du, 0x1Cu, 0x11u};
  uint8_t values[sizeof(registers)], rx[NRF_LINK_ADDRESS_SIZE], tx[NRF_LINK_ADDRESS_SIZE];
  for (unsigned i = 0u; i < sizeof(registers); ++i)
  {
    if (NRF24_ReadRegister(&nrfLink.radio, registers[i], &values[i]) != NRF24_OK)
    {
      Debug("ROOT radio diagnostic SPI read failed\r\n");
      return;
    }
  }
  if (NRF24_ReadBuffer(&nrfLink.radio, 0x0Au, rx, sizeof(rx)) != NRF24_OK ||
      NRF24_ReadBuffer(&nrfLink.radio, 0x10u, tx, sizeof(tx)) != NRF24_OK)
  {
    Debug("ROOT radio diagnostic address read failed\r\n");
    return;
  }
  DebugPrintf("ROOT radio CONFIG=%02X EN_AA=%02X EN_RXADDR=%02X AW=%02X RETR=%02X CH=%02X RF=%02X CE=%u\r\n",
              values[0], values[1], values[2], values[3], values[4], values[5], values[6],
              HAL_GPIO_ReadPin(NRF24_CE_GPIO_Port, NRF24_CE_Pin) == GPIO_PIN_SET);
  DebugPrintf("ROOT radio FEATURE=%02X DYNPD=%02X RX_PW_P0=%02X\r\n",
              values[7], values[8], values[9]);
  DebugPrintf("ROOT radio RX0=%02X%02X%02X%02X%02X TX=%02X%02X%02X%02X%02X\r\n",
              rx[0], rx[1], rx[2], rx[3], rx[4], tx[0], tx[1], tx[2], tx[3], tx[4]);
  if (nrfLink.txFailureSnapshotValid)
  {
    const uint8_t *sent=nrfLink.txFailureAddress, *ack=nrfLink.txFailureAckAddress;
    DebugPrintf("ROOT TX snapshot t=%lums CONFIG=%02X TX=%02X%02X%02X%02X%02X ACK_RX0=%02X%02X%02X%02X%02X\r\n",
                (unsigned long)nrfLink.txFailureAt, nrfLink.txFailureConfig,
                sent[0], sent[1], sent[2], sent[3], sent[4], ack[0], ack[1], ack[2], ack[3], ack[4]);
  }
}

static bool CarSend(uint8_t type, const uint8_t *data, uint16_t length)
{
  return radioReady && Communication_Send(&communication, communicationDevices[2].deviceId,
                            (SecureMessageType_t)type, data, length);
}
static bool CarSubmit(const RootCarCommand *command)
{
  if (carCommandQueue == NULL || osMessageQueuePut(carCommandQueue, command, 0u, 0u) != osOK)
  {
    atomic_fetch_add_explicit(&carCommandFull, 1u, memory_order_relaxed);
    return false;
  }
  unsigned depth = osMessageQueueGetCount(carCommandQueue);
  if (depth > atomic_load_explicit(&carCommandPeak, memory_order_relaxed))
    atomic_store_explicit(&carCommandPeak, depth, memory_order_relaxed);
  return true;
}

static void LogQueueStats(void)
{
  UsbDebugStats_t usb = UsbDebug_GetStats();
  unsigned usbRxPeak, usbRxDropped;
  RootCar_GetUsbStats(&usbRxPeak, &usbRxDropped);
  DebugPrintf("ROOT STAT rx_car=%lu rx_measurement=%lu measurement_types=0x%lX radio_ready=%u\r\n",
              (unsigned long)carFrames, (unsigned long)measurementFrames,
              (unsigned long)measurementKinds, (unsigned)radioReady);
  DebugPrintf("ROOT STAT queues cmd_peak=%u cmd_full=%u tx_peak=%lu tx_full=%lu tx_discarded=%lu rx_peak=%lu rx_full=%lu usb_peak=%lu usb_sent=%lu usb_drop=%lu\r\n",
              atomic_load_explicit(&carCommandPeak, memory_order_relaxed),
              atomic_load_explicit(&carCommandFull, memory_order_relaxed),
              (unsigned long)communication.txPeak, (unsigned long)communication.txFull,
              (unsigned long)communication.txDiscarded, (unsigned long)communication.rxPeak, (unsigned long)communication.rxFull,
              (unsigned long)usb.peakDepth, (unsigned long)usb.sentCount,
              (unsigned long)usb.droppedCount);
  DebugPrintf("ROOT STAT usb_input peak_bytes=%u dropped_packets=%u diag_skipped=%lu\r\n",
              usbRxPeak, usbRxDropped, (unsigned long)usb.diagnosticSkipped);
  measurementKinds = 0u;
}

static void LogCommunicationError(CommunicationStatus_t status)
{
    static bool logged;
    static uint32_t lastAt, lastRadioSnapshotAt;
    static bool haveRadioSnapshot;
    static CommunicationStatus_t lastStatus;
    uint32_t now = HAL_GetTick();
    if (logged && status == lastStatus && now - lastAt < 1000u) return;
    logged = true; lastAt = now; lastStatus = status;
    if (status == COMMUNICATION_PROCESS_LINK_ERROR)
    {
        DebugPrintf("Communication link error: %s\r\n",
                    CommunicationLink_StatusToString(
                        Communication_GetLastLinkStatus(&communication)));
        if (!haveRadioSnapshot || now - lastRadioSnapshotAt >= 10000u)
        {
            LogRadioState();
            haveRadioSnapshot = true;
            lastRadioSnapshotAt = now;
        }
    }
    else if (status == COMMUNICATION_SECURE_ERROR)
    {
        SecureTransportStatus_t secureStatus =
            Communication_GetLastSecureStatus(&communication);

        if (secureStatus == SECURE_TRANSPORT_PROTOCOL_ERROR)
        {
            DebugPrintf("Secure communication error: %s / %s\r\n",
                        SecureTransport_StatusToString(secureStatus),
                        SecureProtocol_StatusToString(
                            SecureCommunication_GetLastProtocolStatus(&secureCommunication)));
        }
        else
        {
            DebugPrintf("Secure communication error: %s\r\n",
                        SecureTransport_StatusToString(secureStatus));
        }
    }
    else
    {
        DebugPrintf("Communication error: %s\r\n",
                    Communication_StatusToString(status));
    }
}

/* USER CODE END Application */
