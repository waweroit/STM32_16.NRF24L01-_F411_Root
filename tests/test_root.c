#include "RootCar.h"
#include "CarProtocol.h"
#include "SecureSessionStorage.h"
#include "stm32f4xx_hal.h"
#include <string.h>
#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
static unsigned sends, allocations, submits, logs;
static bool sendOk, idOk, submitOk;
static uint8_t sentType, sentData[11];
static uint16_t sentLength;
static uint32_t nextId;
#define LOCAL_SESSION 0x103u
static RootCarCommand submitted[32];
static bool Send(uint8_t type, const uint8_t *data, uint16_t n)
{
    if (!sendOk) return false;
    ++sends; sentType=type; sentLength=n;
    if(n) memcpy(sentData,data,n);
    return true;
}
static bool Id(uint32_t *id) { ++allocations; if(!idOk) return false; *id=++nextId; return true; }
static bool Submit(const RootCarCommand *command)
{
    if(!submitOk || submits>=32u) return false;
    submitted[submits++]=*command; return true;
}
static char lastLog[256];
static void Log(const char *text) { strncpy(lastLog,text,sizeof(lastLog)-1u); ++logs; }
static RootCarIo io={Send,Id,Submit,Log};
static void Init(void)
{
    RootCar_Init(&io); RootCar_SetLocalSession(LOCAL_SESSION);
    sends=allocations=submits=logs=0u;
    sendOk=idOk=submitOk=true; nextId=100u;
}
static void Ready(uint32_t now, uint32_t session)
{
    uint8_t data[8]; Car_Put32(data,session); Car_Put16(data+4,1u); data[6]=30u; data[7]=1u;
    RootCar_OnMessage(3u,1u,CAR_MSG_READY,data,sizeof(data),now);
}
static void ReadyWindow(uint32_t now, uint32_t session, uint16_t window, uint8_t seconds)
{
    uint8_t data[8]; Car_Put32(data,session); Car_Put16(data+4,window); data[6]=seconds; data[7]=1u;
    RootCar_OnMessage(3u,1u,CAR_MSG_READY,data,sizeof(data),now);
}
static void Result(uint32_t now, uint8_t cmd, uint8_t code, uint32_t id)
{
    uint8_t data[6]={cmd,code}; Car_Put32(data+2,id);
    RootCar_OnMessage(3u,1u,CAR_MSG_RESULT,data,sizeof(data),now);
}
static bool StopResult(uint32_t now, uint8_t code, uint32_t id, uint32_t session)
{
    uint8_t data[10]={CAR_MSG_STOP,code};
    Car_Put32(data+2,id); Car_Put32(data+6,session);
    return RootCar_OnMessage(3u,1u,CAR_MSG_RESULT,data,sizeof(data),now);
}
static void TelemetryWithFlags(uint32_t now, uint8_t engine, uint8_t flags)
{
    uint8_t data[11]={1u,engine,flags};
    Car_Put16(data+3,12345u); Car_Put16(data+5,(uint16_t)-1234);
    Car_Put16(data+7,123u); Car_Put16(data+9,900u);
    RootCar_OnMessage(3u,1u,CAR_MSG_TELEMETRY,data,sizeof(data),now);
}
static void Telemetry(uint32_t now, uint8_t engine)
{
    TelemetryWithFlags(now,engine,3u);
}
static int ParserTests(void)
{
    Init(); RootCarCommand c;
    CHECK(RootCar_ParseLine("  car\tstatus  ",&c) && c.type==ROOT_CAR_STATUS);
    CHECK(RootCar_ParseLine("car timeout 30",&c) && c.seconds==30u && c.type==ROOT_CAR_TIMEOUT_SET);
    CHECK(RootCar_ParseLine("car timeout 3600",&c) && c.seconds==3600u);
    CHECK(RootCar_ParseLine("car timeout",&c) && c.type==ROOT_CAR_TIMEOUT_GET);
    CHECK(!RootCar_ParseLine("car timeout 29",&c));
    CHECK(!RootCar_ParseLine("car timeout 3601",&c));
    CHECK(!RootCar_ParseLine("car timeout -30",&c));
    CHECK(!RootCar_ParseLine("car timeout 900x",&c));
    CHECK(!RootCar_ParseLine("car timeout 999999999999999",&c));
    CHECK(!RootCar_ParseLine("car start now",&c));
    CHECK(!RootCar_ParseLine("car start extra extra extra",&c));
    CHECK(RootCar_ParseLine("car start 1",&c) && c.type==ROOT_CAR_START && c.startMinutes==1u);
    CHECK(RootCar_ParseLine("car start 30",&c) && c.startMinutes==30u);
    CHECK(!RootCar_ParseLine("car start 0",&c) && !RootCar_ParseLine("car start 31",&c));
    CHECK(RootCar_ParseLine("car start",&c) && c.type==ROOT_CAR_START && !c.startMinutes);
    CHECK(RootCar_ParseLine("car debug on",&c) && c.type==ROOT_CAR_DEBUG_ON);
    CHECK(RootCar_ParseLine("car debug off",&c) && c.type==ROOT_CAR_DEBUG_OFF);
    CHECK(!RootCar_ParseLine("car debug",&c));
    CHECK(!RootCar_ParseLine("car debug 2",&c));
    CHECK(!RootCar_ParseLine("car debug on extra",&c));
    CHECK(RootCar_ParseLine("car thresholds",&c) && c.type==ROOT_CAR_THRESHOLDS_GET);
    CHECK(RootCar_ParseLine("car thresholds 12960 12950",&c) && c.type==ROOT_CAR_THRESHOLDS_SET &&
          c.runningMv==12960u && c.stoppedMv==12950u);
    CHECK(!RootCar_ParseLine("car thresholds 12950 12960",&c));
    CHECK(!RootCar_ParseLine("car thresholds 12960 12960",&c));
    CHECK(!RootCar_ParseLine("car thresholds 16001 12950",&c));
    CHECK(!RootCar_ParseLine("car thresholds 12960",&c));
    const char *a="car sta",*b="tus\r\ncar timeout 900\ncar stop\n";
    RootCar_UsbReceiveISR((const uint8_t *)a,strlen(a)); RootCar_UsbProcess(); CHECK(submits==0u);
    RootCar_UsbReceiveISR((const uint8_t *)b,strlen(b)); RootCar_UsbProcess();
    CHECK(submits==3u && submitted[0].type==ROOT_CAR_STATUS && submitted[1].seconds==900u && submitted[2].type==ROOT_CAR_STOP);
    /* Overlong input may not turn into a valid command suffix. */
    uint8_t longLine[200]; memset(longLine,'x',sizeof(longLine));
    RootCar_UsbReceiveISR(longLine,sizeof(longLine)); RootCar_UsbProcess();
    const char *suffix="car start\ncar cache\n";
    RootCar_UsbReceiveISR((const uint8_t *)suffix,strlen(suffix)); RootCar_UsbProcess();
    CHECK(submits==4u && submitted[3].type==ROOT_CAR_CACHE);
    /* Ring overflow flushes buffered prefixes and discards through next newline. */
    Init(); RootCar_UsbReceiveISR((const uint8_t *)"car sta",7u);
    uint8_t huge[512]; memset(huge,'x',sizeof(huge)); RootCar_UsbReceiveISR(huge,sizeof(huge)); RootCar_UsbProcess();
    const char *recover="rt\ncar status\n";
    RootCar_UsbReceiveISR((const uint8_t *)recover,strlen(recover)); RootCar_UsbProcess();
    CHECK(submits==1u && submitted[0].type==ROOT_CAR_STATUS);
    submitOk=false; RootCar_UsbReceiveISR((const uint8_t *)"car start\n",10u); RootCar_UsbProcess(); CHECK(submits==1u);
    return 0;
}
static int OperationTests(void)
{
    RootCarCommand start={.type=ROOT_CAR_START},cancel={.type=ROOT_CAR_CANCEL},status={.type=ROOT_CAR_STATUS};
    Init(); RootCar_Command(&start,0u); RootCar_Process(1u); CHECK(sends==0u);
    RootCar_Command(&cancel,2u); Ready(3u,0x102u); RootCar_Process(4u); CHECK(sends==0u && RootCar_GetState()->operation==ROOT_CAR_CANCELLED);
    RootCar_Command(&start,10u); RootCar_Process(11u);
    CHECK(sends==1u && allocations==1u && sentType==CAR_MSG_START && sentLength==10u);
    CHECK(Car_Get32(sentData)==0x102u && Car_Get16(sentData+4)==1u && Car_Get32(sentData+6)==101u);
    RootCar_Command(&cancel,12u); CHECK(RootCar_GetState()->operation==ROOT_CAR_WAIT_ACCEPT);
    Result(13u,CAR_MSG_START,1u,999u); CHECK(RootCar_GetState()->operation==ROOT_CAR_WAIT_ACCEPT);
    Result(14u,CAR_MSG_START,0u,101u); CHECK(RootCar_GetState()->operation==ROOT_CAR_WAIT_RESULT);
    Result(15u,CAR_MSG_START,1u,101u); CHECK(RootCar_GetState()->operation==ROOT_CAR_DONE);
    /* A lost ACCEPTED must still allow the final matching result. */
    Init(); Ready(0u,0x102u); RootCar_Command(&start,1u); RootCar_Process(2u);
    Result(18000u,CAR_MSG_START,1u,101u); CHECK(RootCar_GetState()->operation==ROOT_CAR_DONE);
    /* Lost final response: probe status but never retransmit START. */
    Init(); Ready(0u,0x102u); RootCar_Command(&start,1u); RootCar_Process(2u);
    ReadyWindow(30000u,0x102u,2u,30u);
    RootCar_Process(54999u); CHECK(sends==1u && RootCar_GetState()->operation==ROOT_CAR_WAIT_ACCEPT);
    RootCar_Process(55000u); CHECK(sends==2u && sentType==CAR_MSG_GET_STATUS && RootCar_GetState()->startUncertain);
    RootCar_Process(55001u); CHECK(sends==2u);
    RootCar_Command(&start,55002u); CHECK(RootCar_GetState()->operation==ROOT_CAR_UNKNOWN);
    /* Running telemetry plus an explicit query does not clear uncertainty. */
    Telemetry(55003u,2u); RootCar_Command(&status,55004u); RootCar_Process(55005u); Telemetry(55006u,2u);
    RootCar_Command(&start,55007u); CHECK(RootCar_GetState()->operation==ROOT_CAR_DONE && sends==3u);
    Telemetry(55008u,1u); RootCar_Command(&start,55009u); RootCar_Process(55010u);
    CHECK(sends==4u && Car_Get32(sentData+6)==102u);
    /* Expired tokens and queue backpressure don't trigger a control resend. */
    Init(); Ready(0u,0x102u); RootCar_Command(&start,30000u); RootCar_Process(30001u); CHECK(sends==0u);
    ReadyWindow(30002u,0x102u,2u,30u); sendOk=false; RootCar_Process(30003u); RootCar_Process(30004u); CHECK(allocations==1u);
    RootCar_Command(&cancel,30005u); sendOk=true; RootCar_Process(30006u); CHECK(sends==0u);
    Init(); RootCar_Command(&start,0u); RootCar_Process(120000u); CHECK(RootCar_GetState()->operation==ROOT_CAR_FAILED && sends==0u);
    /* Storage failure blocks only START before handoff. */
    Init(); Ready(0u,0x102u); idOk=false; RootCar_Command(&start,1u); RootCar_Process(2u);
    CHECK(sends==0u && RootCar_GetState()->operation==ROOT_CAR_FAILED);
    RootCarCommand stop={.type=ROOT_CAR_STOP}; RootCar_Command(&stop,3u); RootCar_Process(4u);
    CHECK(sentType==CAR_MSG_STOP && sentLength==10u && Car_Get32(sentData+6)==1u);
    CHECK(StopResult(5u,0u,1u,LOCAL_SESSION));
    CHECK(StopResult(8000u,3u,1u,LOCAL_SESSION) && RootCar_GetState()->operation==ROOT_CAR_DONE);
    /* STOP can finish past the old 15 s limit, even if ACCEPTED was lost. */
    Init(); Ready(0u,0x102u); RootCar_Command(&stop,1u); RootCar_Process(2u);
    RootCar_Process(17002u); CHECK(RootCar_GetState()->operation==ROOT_CAR_WAIT_ACCEPT && sends==1u);
    CHECK(StopResult(17202u,3u,1u,LOCAL_SESSION) && RootCar_GetState()->operation==ROOT_CAR_DONE);
    /* ACCEPTED starts the final deadline. A local stop and duplicate ACK do not finish or extend it. */
    Init(); Ready(0u,0x102u); RootCar_Command(&stop,1u); RootCar_Process(2u);
    CHECK(StopResult(6002u,0u,1u,LOCAL_SESSION));
    CHECK(StopResult(8002u,0u,1u,LOCAL_SESSION)); Result(9002u,0u,3u,0u);
    RootCar_Process(25002u); CHECK(RootCar_GetState()->operation==ROOT_CAR_WAIT_RESULT && sends==1u);
    ReadyWindow(30002u,0x102u,2u,30u); RootCar_Process(31002u);
    CHECK(RootCar_GetState()->operation==ROOT_CAR_UNKNOWN && sends==2u && sentType==CAR_MSG_GET_STATUS);
    /* Reset of the receiver mid-operation: no retry with its new token. */
    Init(); Ready(0u,0x102u); RootCar_Command(&start,1u); RootCar_Process(2u); Ready(3u,0x202u);
    CHECK(RootCar_GetState()->operation==ROOT_CAR_UNKNOWN); RootCar_Process(4u); CHECK(sentType==CAR_MSG_GET_STATUS && sends==2u);
    /* Unsigned tick rollover preserves readiness and the full handoff deadline. */
    Init(); Ready(UINT32_MAX-100u,0x102u); RootCar_Command(&start,UINT32_MAX-50u); RootCar_Process(0u); CHECK(sends==1u);
    RootCar_Process(54898u); CHECK(RootCar_GetState()->operation==ROOT_CAR_WAIT_ACCEPT);
    RootCar_Process(54899u); CHECK(RootCar_GetState()->operation==ROOT_CAR_UNKNOWN);
    /* Timeout is cached only after a matching device confirmation. */
    Init(); Ready(0u,0x102u); RootCarCommand limit={.type=ROOT_CAR_TIMEOUT_SET,.seconds=600u};
    RootCar_Command(&limit,1u); RootCar_Process(2u); CHECK(sentType==CAR_MSG_SET_TIMEOUT && sentLength==8u && Car_Get16(sentData+6)==600u);
    CHECK(!RootCar_GetState()->haveTimeout); Result(3u,CAR_MSG_SET_TIMEOUT,12u,0u);
    CHECK(RootCar_GetState()->operation==ROOT_CAR_DONE && RootCar_GetState()->timeoutSeconds==600u);
    /* Repeated READY must never extend the same window, even over tick rollover. */
    Init(); Ready(0u,0x102u); Ready(10000u,0x102u);
    RootCar_Command(&status,29000u); RootCar_Process(29000u); CHECK(sends==0u);
    ReadyWindow(30000u,0x102u,1u,30u); RootCar_Process(30001u); CHECK(sends==0u);
    ReadyWindow(30002u,0x102u,2u,30u); RootCar_Process(30003u); CHECK(sends==1u);
    Init(); Ready(UINT32_MAX-10000u,0x102u); Ready(0u,0x102u);
    RootCar_Command(&status,19000u); RootCar_Process(19000u); CHECK(sends==0u);
    /* A shorter advertised lifetime must also shorten the cached deadline. */
    Init(); Ready(0u,0x102u); ReadyWindow(1000u,0x102u,1u,2u);
    RootCar_Command(&status,2000u); RootCar_Process(2000u); CHECK(sends==0u);
    return 0;
}
static int StartFromReportTests(void)
{
    RootCarCommand start={.type=ROOT_CAR_START,.startMinutes=10u};
    RootCarCommand status={.type=ROOT_CAR_STATUS};

    /* A spontaneous RAM-mode report satisfies STATUS and can authorize START. */
    Init(); RootCar_Command(&status,0u); RootCar_Process(1u);
    TelemetryWithFlags(100u,1u,0x23u);
    CHECK(sends==0u && RootCar_GetState()->operation==ROOT_CAR_DONE);
    RootCar_Command(&start,101u); RootCar_Process(102u);
    CHECK(sends==0u);
    Ready(110u,0x102u); RootCar_Process(159u); CHECK(sends==0u);
    RootCar_Process(160u);
    CHECK(sends==1u && allocations==1u && sentType==CAR_MSG_START && sentLength==11u &&
          Car_Get32(sentData)==0x102u && Car_Get16(sentData+4)==1u &&
          Car_Get32(sentData+6)==101u && sentData[10]==10u);
    Result(200u,CAR_MSG_START,0u,101u); Result(17600u,CAR_MSG_START,1u,101u);
    RootCar_Process(17700u);
    CHECK(sends==1u && RootCar_GetState()->operation==ROOT_CAR_DONE);

    /* READY alone cannot pair old telemetry with another window. */
    Init(); Telemetry(0u,1u); Ready(1u,0x102u);
    ReadyWindow(30002u,0x102u,2u,30u);
    RootCar_Command(&start,30003u); RootCar_Process(30052u); CHECK(sends==0u);
    Telemetry(30200u,1u); RootCar_Process(30201u); CHECK(sends==0u);
    ReadyWindow(30202u,0x102u,2u,29u); RootCar_Process(30252u);
    CHECK(sends==1u && sentType==CAR_MSG_START && Car_Get16(sentData+4)==2u);

    /* Missing result stays unknown, with one status check and no START retry. */
    ReadyWindow(60002u,0x102u,3u,30u);
    RootCar_Process(84201u); CHECK(sends==1u);
    RootCar_Process(84202u);
    CHECK(sends==2u && sentType==CAR_MSG_GET_STATUS && RootCar_GetState()->operation==ROOT_CAR_UNKNOWN);
    RootCar_Process(84203u); CHECK(sends==2u);

    /* RAM mode still requires a confirmed stop. */
    Init(); TelemetryWithFlags(0u,2u,0x23u); Ready(1u,0x102u);
    RootCar_Command(&start,2u); RootCar_Process(51u);
    CHECK(sends==0u && allocations==0u && RootCar_GetState()->operation==ROOT_CAR_FAILED);
    return 0;
}
static int LateResultTests(void)
{
    RootCarCommand start={.type=ROOT_CAR_START}, stop={.type=ROOT_CAR_STOP}, status={.type=ROOT_CAR_STATUS};
    /* The radio task drains RX before testing the deadline in the same tick. */
    Init(); Ready(0u,0x102u); RootCar_Command(&start,1u); RootCar_Process(2u);
    Result(55000u,CAR_MSG_START,1u,101u); RootCar_Process(55000u);
    CHECK(RootCar_GetState()->operation==ROOT_CAR_DONE);
    /* Late acceptance within the token's lifetime gets a full result budget. */
    Init(); Ready(0u,0x102u); RootCar_Command(&start,1u); RootCar_Process(2u);
    Result(23000u,CAR_MSG_START,0u,101u); RootCar_Process(47999u);
    CHECK(RootCar_GetState()->operation==ROOT_CAR_WAIT_RESULT);
    RootCar_Process(48000u); CHECK(RootCar_GetState()->operation==ROOT_CAR_UNKNOWN);
    Result(48001u,CAR_MSG_START,0u,101u);
    CHECK(RootCar_GetState()->operation==ROOT_CAR_UNKNOWN);
    Result(48002u,CAR_MSG_START,1u,101u);
    CHECK(RootCar_GetState()->operation==ROOT_CAR_DONE && !RootCar_GetState()->startUncertain &&
          strstr(lastLog,"CAR LATE RESULT cmd=0x23 STARTED id=101"));
    /* A late START result can clear uncertainty while a read is in progress. */
    Init(); Ready(0u,0x102u); RootCar_Command(&start,1u); RootCar_Process(2u);
    Ready(3u,0x202u); RootCar_Command(&status,4u); RootCar_Process(5u);
    Result(6u,CAR_MSG_START,2u,101u);
    CHECK(RootCar_GetState()->operation==ROOT_CAR_WAIT_RESULT && !RootCar_GetState()->startUncertain);
    Telemetry(7u,1u); CHECK(RootCar_GetState()->operation==ROOT_CAR_DONE);
    /* Neither an old STOP ID nor an old ROOT session can complete the next STOP. */
    Init(); Ready(0u,0x102u); RootCar_Command(&stop,1u); RootCar_Process(2u);
    ReadyWindow(30000u,0x102u,2u,30u);
    RootCar_Process(55000u); CHECK(RootCar_GetState()->operation==ROOT_CAR_UNKNOWN);
    RootCar_Command(&stop,55001u); RootCar_Process(55002u);
    CHECK(sentType==CAR_MSG_STOP && Car_Get32(sentData+6)==2u);
    CHECK(StopResult(55003u,3u,1u,LOCAL_SESSION));
    CHECK(RootCar_GetState()->operation==ROOT_CAR_WAIT_ACCEPT && strstr(lastLog,"CAR LATE RESULT cmd=0x26 STOPPED id=1"));
    CHECK(StopResult(55004u,3u,2u,LOCAL_SESSION-1u) && RootCar_GetState()->operation==ROOT_CAR_WAIT_ACCEPT);
    CHECK(StopResult(55005u,3u,2u,LOCAL_SESSION) && RootCar_GetState()->operation==ROOT_CAR_DONE);
    /* A late final failure resolves the original STOP when it is still shown in cache. */
    Init(); Ready(0u,0x102u); RootCar_Command(&stop,1u); RootCar_Process(2u);
    RootCar_Process(55000u); CHECK(RootCar_GetState()->operation==ROOT_CAR_UNKNOWN);
    CHECK(StopResult(55001u,4u,1u,LOCAL_SESSION) && RootCar_GetState()->operation==ROOT_CAR_FAILED);
    return 0;
}
static int ThresholdTests(void)
{
    RootCarCommand set={.type=ROOT_CAR_THRESHOLDS_SET,.runningMv=12960u,.stoppedMv=12950u};
    RootCarCommand get={.type=ROOT_CAR_THRESHOLDS_GET};
    uint8_t reply[4];
    Init(); Ready(0u,0x102u); Telemetry(100u,1u); RootCar_Command(&set,101u);
    RootCar_Process(150u); CHECK(sends==0u && RootCar_GetState()->operation==ROOT_CAR_WAIT_READY);
    Ready(160u,0x102u); RootCar_Process(209u); CHECK(sends==0u);
    RootCar_Process(210u);
    CHECK(sentType==CAR_MSG_SET_THRESHOLDS && sentLength==10u && Car_Get32(sentData)==0x102u &&
          Car_Get16(sentData+4)==1u && Car_Get16(sentData+6)==12960u && Car_Get16(sentData+8)==12950u);
    Car_Put16(reply,12960u); Car_Put16(reply+2,12960u);
    CHECK(!RootCar_OnMessage(3u,1u,CAR_MSG_THRESHOLDS,reply,sizeof(reply),211u));
    Car_Put16(reply+2,12940u);
    CHECK(RootCar_OnMessage(3u,1u,CAR_MSG_THRESHOLDS,reply,sizeof(reply),212u));
    CHECK(RootCar_GetState()->operation==ROOT_CAR_WAIT_ACCEPT);
    Car_Put16(reply+2,12950u);
    RootCar_Process(3000u);
    CHECK(RootCar_GetState()->operation==ROOT_CAR_WAIT_ACCEPT && sends==1u);
    CHECK(RootCar_OnMessage(3u,1u,CAR_MSG_THRESHOLDS,reply,sizeof(reply),3001u));
    CHECK(RootCar_GetState()->operation==ROOT_CAR_DONE && strstr(lastLog,"thresholds saved"));
    /* The app requests thresholds right after telemetry, before the new READY. */
    Telemetry(3002u,1u); RootCar_Command(&get,3003u); RootCar_Process(3004u);
    CHECK(sends==1u && RootCar_GetState()->operation==ROOT_CAR_WAIT_READY);
    unsigned before=logs;
    CHECK(RootCar_OnMessage(3u,1u,CAR_MSG_THRESHOLDS,reply,sizeof(reply),3004u));
    CHECK(logs==before+2u && strstr(lastLog,"ROOT DIAG threshold_ignored") &&
          RootCar_GetState()->operation==ROOT_CAR_WAIT_READY);
    uint8_t timeout[2]; Car_Put16(timeout,900u);
    CHECK(RootCar_OnMessage(3u,1u,CAR_MSG_TIMEOUT,timeout,sizeof(timeout),3005u));
    RootCar_Process(3100u); CHECK(sends==1u);
    Ready(3110u,0x102u); RootCar_Process(3159u); CHECK(sends==1u);
    RootCar_Process(3160u); CHECK(sentType==CAR_MSG_GET_THRESHOLDS && sentLength==0u);
    CHECK(RootCar_GetState()->operation==ROOT_CAR_WAIT_RESULT && sends==2u);
    /* A new report blocks the retry until its READY too. */
    Telemetry(4000u,1u); RootCar_Process(4160u); CHECK(sends==2u);
    Ready(4200u,0x102u); RootCar_Process(4249u); CHECK(sends==2u);
    RootCar_Process(4250u); CHECK(sends==3u && sentType==CAR_MSG_GET_THRESHOLDS);
    CHECK(RootCar_OnMessage(3u,1u,CAR_MSG_THRESHOLDS,reply,sizeof(reply),4251u));
    CHECK(RootCar_GetState()->operation==ROOT_CAR_DONE && strstr(lastLog,"stopped_below=12950mV"));
    RootCar_Command(&set,4252u); RootCar_Process(4253u);
    Result(4254u,CAR_MSG_SET_THRESHOLDS,8u,0u);
    CHECK(RootCar_GetState()->operation==ROOT_CAR_FAILED);
    Init(); Ready(0u,0x102u); RootCar_Command(&get,1u); RootCar_Process(50u);
    RootCar_Process(1050u); RootCar_Process(2050u); RootCar_Process(3050u);
    CHECK(sends==3u && RootCar_GetState()->operation==ROOT_CAR_WAIT_RESULT);
    RootCar_Process(5050u); CHECK(sends==3u && RootCar_GetState()->operation==ROOT_CAR_FAILED);
    return 0;
}
static int DebugCommandTests(void)
{
    RootCarCommand enable={.type=ROOT_CAR_DEBUG_ON}, disable={.type=ROOT_CAR_DEBUG_OFF};
    uint8_t state=0u;
    Init(); RootCar_Command(&enable,0u); RootCar_Process(1u);
    CHECK(sends==0u);
    Ready(2u,0x102u); RootCar_Process(3u);
    CHECK(sends==1u && allocations==0u && sentType==CAR_MSG_SET_DEBUG &&
          sentLength==1u && sentData[0]==1u);
    CHECK(RootCar_GetState()->operation==ROOT_CAR_WAIT_RESULT);
    CHECK(RootCar_OnMessage(3u,1u,CAR_MSG_SET_DEBUG,&state,1u,4u));
    CHECK(RootCar_GetState()->operation==ROOT_CAR_WAIT_RESULT);
    CHECK(!RootCar_OnMessage(3u,1u,CAR_MSG_SET_DEBUG,&state,0u,5u));
    state=2u; CHECK(!RootCar_OnMessage(3u,1u,CAR_MSG_SET_DEBUG,&state,1u,6u));
    state=1u; CHECK(RootCar_OnMessage(3u,1u,CAR_MSG_SET_DEBUG,&state,1u,7u));
    CHECK(RootCar_GetState()->operation==ROOT_CAR_DONE && strstr(lastLog,"debug ON confirmed"));
    RootCar_Command(&disable,8u); RootCar_Process(9u);
    CHECK(sentType==CAR_MSG_SET_DEBUG && sentLength==1u && sentData[0]==0u);
    CHECK(RootCar_OnMessage(3u,1u,CAR_MSG_SET_DEBUG,&state,1u,10u));
    CHECK(RootCar_GetState()->operation==ROOT_CAR_WAIT_RESULT);
    state=0u; CHECK(RootCar_OnMessage(3u,1u,CAR_MSG_SET_DEBUG,&state,1u,11u));
    CHECK(RootCar_GetState()->operation==ROOT_CAR_DONE && strstr(lastLog,"debug OFF confirmed"));
    RootCar_Command(&enable,12u); RootCar_Process(13u); RootCar_Process(5013u);
    CHECK(RootCar_GetState()->operation==ROOT_CAR_FAILED && sends==3u && !RootCar_GetState()->startUncertain);
    return 0;
}
static int ReceiveTests(void)
{
    Init(); Telemetry(100u,1u); const RootCarState *s=RootCar_GetState();
    CHECK(s->haveTelemetry && s->millivolts==12345u && s->temperature==-1234 && s->remainingSeconds==123u);
    CHECK(strstr(lastLog,"[RX] SRC=0x03 DST=0x01 TYPE=0x29 LEN=11 DATA=\"engine=stopped") && strstr(lastLog,"temp=-12.34C"));
    uint8_t timeout[2]; Car_Put16(timeout,900u);
    unsigned before=logs;
    CHECK(RootCar_OnMessage(3u,1u,CAR_MSG_TIMEOUT,timeout,2u,110u) && logs==before);
    RootCarCommand getTimeout={.type=ROOT_CAR_TIMEOUT_GET};
    Ready(111u,0x102u); RootCar_Command(&getTimeout,112u); RootCar_Process(113u);
    CHECK(RootCar_OnMessage(3u,1u,CAR_MSG_TIMEOUT,timeout,2u,114u));
    CHECK(!strcmp(lastLog,"[RX] SRC=0x03 DST=0x01 TYPE=0x2B LEN=2 DATA=\"900s\"\r\n") && s->operation==ROOT_CAR_DONE);
    uint8_t bad[11]={2u}; CHECK(!RootCar_OnMessage(3u,1u,CAR_MSG_TELEMETRY,bad,11u,200u));
    CHECK(s->telemetryAt==100u); CHECK(!RootCar_OnMessage(2u,1u,CAR_MSG_TELEMETRY,bad,11u,200u));
    CHECK(!RootCar_OnMessage(3u,1u,CAR_MSG_TELEMETRY,NULL,11u,200u));
    uint8_t wrongDestination[11]={1u,1u,3u}; Car_Put16(wrongDestination+9,900u);
    CHECK(!RootCar_OnMessage(3u,2u,CAR_MSG_TELEMETRY,wrongDestination,11u,200u));
    CHECK(RootCar_OnMessage(3u,1u,2u,(const uint8_t *)"-0.25",5u,200u) && s->temperature==-25);
    CHECK(!strcmp(lastLog,"[RX] SRC=0x03 DST=0x01 TYPE=0x02 LEN=5 DATA=\"-0.25\"\r\n"));
    CHECK(!RootCar_OnMessage(3u,1u,2u,(const uint8_t *)"999.99",6u,201u));
    CHECK(RootCar_OnMessage(3u,1u,2u,(const uint8_t *)"ERR",3u,202u) && !s->temperatureValid);
    RootCar_Process(180100u); CHECK(s->telemetryAt==100u);
    return 0;
}
static int failProgram=-1;
static unsigned erases;
HAL_StatusTypeDef HAL_FLASH_Unlock(void) { return HAL_OK; }
HAL_StatusTypeDef HAL_FLASH_Lock(void) { return HAL_OK; }
HAL_StatusTypeDef HAL_FLASH_Program(uint32_t type, uint32_t addr, uint64_t v)
{
    (void)type;
    if(failProgram==0) return HAL_ERROR;
    if(failProgram>0) --failProgram;
    uint32_t *p=(uint32_t *)addr, value=(uint32_t)v;
    if ((*p & value)!=value) return HAL_ERROR;
    *p &= value; return HAL_OK;
}
HAL_StatusTypeDef HAL_FLASHEx_Erase(FLASH_EraseInitTypeDef *erase, uint32_t *error)
{
    (void)erase; (void)error; ++erases; return HAL_ERROR;
}
static int JournalTests(void)
{
    uint8_t *flash=(uint8_t *)0x08040000u; uint32_t id=0u;
    memset(flash,255,0x40000u); erases=0u;
    CHECK(SecureSessionStorage_NextCarRequestId(&id) && id==1u);
    CHECK(SecureSessionStorage_NextCarRequestId(&id) && id==2u);
    failProgram=1; CHECK(!SecureSessionStorage_NextCarRequestId(&id)); failProgram=-1;
    CHECK(SecureSessionStorage_NextCarRequestId(&id) && id==3u);
    CHECK(SecureSessionStorage_NextCarRequestId(&id) && id==4u);
    CHECK(*(uint32_t *)0x08060000u==UINT32_MAX); /* boot sector untouched */
    memset(flash,255,0x20000u); failProgram=0;
    CHECK(!SecureSessionStorage_NextCarRequestId(&id)); failProgram=-1;
    CHECK(SecureSessionStorage_NextCarRequestId(&id) && id==1u);
    /* First ever reservation torn after ID: fail closed, never silently restart IDs. */
    memset(flash,255,0x20000u); failProgram=1;
    CHECK(!SecureSessionStorage_NextCarRequestId(&id)); failProgram=-1;
    CHECK(!SecureSessionStorage_NextCarRequestId(&id));
    memset(flash,0,0x20000u); CHECK(!SecureSessionStorage_NextCarRequestId(&id));
    for (uint32_t i=0;i<16384u;++i) { ((uint32_t *)flash)[i*2u]=i+1u; ((uint32_t *)flash)[i*2u+1u]=~(i+1u); }
    CHECK(!SecureSessionStorage_NextCarRequestId(&id) && erases==0u);
    return 0;
}
volatile uint32_t test_stage;
int RadioTests(void);
int test_main(void)
{
    int r;
    test_stage=1u; r=ParserTests(); if(r) return r;
    test_stage=2u; r=OperationTests(); if(r) return r;
    r=StartFromReportTests(); if(r) return r;
    r=LateResultTests(); if(r) return r;
    r=DebugCommandTests(); if(r) return r;
    r=ThresholdTests(); if(r) return r;
    test_stage=3u; r=ReceiveTests(); if(r) return r;
    test_stage=4u; r=JournalTests(); if(r) return r;
    test_stage=5u; r=RadioTests(); if(r) return r;
    test_stage=6u; return 0;
}
