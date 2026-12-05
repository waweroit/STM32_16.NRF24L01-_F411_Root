/* Root's car application: protocol, cache, command state machine and USB line
 * parser in one module. Hardware/RTOS access is injected by freertos.c. */
#include "RootCar.h"
#include "CarProtocol.h"
#include <limits.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define USB_RING_SIZE 512u
#define USB_LINE_SIZE 96u
#define THRESHOLD_READ_RETRY_MS 1000u
#define THRESHOLD_READ_ATTEMPTS 3u
#define CAR_READY_SETTLE_MS 50u
#define CAR_REPORT_PAIR_MS 30000u
_Static_assert(ATOMIC_SHORT_LOCK_FREE == 2 && ATOMIC_BOOL_LOCK_FREE == 2,
               "USB IRQ ring requires lock-free atomics");
static RootCarIo io;
static RootCarState car;
static uint32_t responseAt, responseLimit, sentSession, readyLifetimeMs;
static uint32_t thresholdReadAt;
static unsigned thresholdReadAttempts;
static uint32_t localSession, stopSequence, uncertainStartId, uncertainStopId;
static bool statusProbe, staleLogged, reportAwaitingReady, reportPaired;
static uint32_t reportSession;
static uint16_t reportWindow;
static uint8_t usbRing[USB_RING_SIZE];
static atomic_ushort usbHead, usbTail;
static atomic_bool usbOverflow;
static atomic_uint usbRxPeak, usbRxDrops;
static char line[USB_LINE_SIZE];
static unsigned lineLength;
static bool discardLine;

static void Log(const char *format, ...)
{
    char text[256]; va_list args;
    va_start(args,format); vsnprintf(text,sizeof(text),format,args); va_end(args);
    io.log(text);
}
static bool Active(void)
{
    return car.operation==ROOT_CAR_WAIT_READY || car.operation==ROOT_CAR_WAIT_ACCEPT ||
           car.operation==ROOT_CAR_WAIT_RESULT;
}
static bool EngineCommand(void)
{
    return car.command.type==ROOT_CAR_START || car.command.type==ROOT_CAR_STOP;
}
static void MarkUnknown(uint32_t now)
{
    car.operation=ROOT_CAR_UNKNOWN;
    statusProbe=car.command.type!=ROOT_CAR_THRESHOLDS_SET;
    if (car.command.type==ROOT_CAR_START) {
        uncertainStartId=car.requestId;
        car.startUncertain=true;
        car.uncertainAt=now;
    } else if (car.command.type==ROOT_CAR_STOP) {
        uncertainStopId=car.requestId;
    }
}
static bool Control(void)
{
    return car.command.type==ROOT_CAR_START || car.command.type==ROOT_CAR_STOP ||
           car.command.type==ROOT_CAR_TIMEOUT_SET || car.command.type==ROOT_CAR_THRESHOLDS_SET;
}
static uint8_t MessageType(void)
{
    switch (car.command.type) {
    case ROOT_CAR_STATUS: return CAR_MSG_GET_STATUS;
    case ROOT_CAR_TEMPERATURE: return CAR_MSG_GET_TEMPERATURE;
    case ROOT_CAR_VOLTAGE: return CAR_MSG_GET_VOLTAGE;
    case ROOT_CAR_START: return CAR_MSG_START;
    case ROOT_CAR_STOP: return CAR_MSG_STOP;
    case ROOT_CAR_TIMEOUT_GET: return CAR_MSG_GET_TIMEOUT;
    case ROOT_CAR_TIMEOUT_SET: return CAR_MSG_SET_TIMEOUT;
    case ROOT_CAR_THRESHOLDS_GET: return CAR_MSG_GET_THRESHOLDS;
    case ROOT_CAR_THRESHOLDS_SET: return CAR_MSG_SET_THRESHOLDS;
    case ROOT_CAR_DEBUG_ON:
    case ROOT_CAR_DEBUG_OFF: return CAR_MSG_SET_DEBUG;
    default: return 0u;
    }
}
static const char *OperationName(void)
{
    static const char *names[]={"IDLE","WAIT_READY","WAIT_ACCEPT","WAIT_RESULT",
        "DONE","FAILED","UNKNOWN","CANCELLED"};
    return names[car.operation];
}
static bool TokenValid(uint32_t now)
{
    return car.ready && readyLifetimeMs>1000u &&
        now-car.readyAt < readyLifetimeMs-1000u;
}
static bool ReadyAfterReport(uint32_t now)
{
    return !reportAwaitingReady && now-car.readyAt>=CAR_READY_SETTLE_MS && TokenValid(now);
}
static const char *StartRejection(void)
{
    if (!(car.flags&1u)) return "invalid ADC";
    if (car.flags&0x1Cu) return "engine sequence or timer active";
    if (car.engine!=1u) return "engine not confirmed stopped";
    return NULL;
}
static void FormatMeasurements(char *out, size_t size, uint32_t now)
{
    char temperature[16];
    bool tempValid=car.temperatureValid && now-car.temperatureAt<ROOT_CAR_STALE_MS;
    if (tempValid) {
        int value=car.temperature, magnitude=value<0?-value:value;
        snprintf(temperature,sizeof(temperature),"%s%d.%02d",value<0?"-":"",magnitude/100,magnitude%100);
    } else strcpy(temperature,"invalid");
    bool fresh=car.haveTelemetry && now-car.telemetryAt<ROOT_CAR_STALE_MS;
    const char *engine=!fresh || !(car.flags&1u) || car.engine==0u ? "unknown" :
        car.engine==1u ? "stopped":"running";
    uint32_t age=car.haveTelemetry?(now-car.telemetryAt)/1000u:0u;
    unsigned remaining=fresh && car.remainingSeconds>age ? car.remainingSeconds-age:0u;
    snprintf(out,size,"engine=%s voltage=%umV adc=%s temp=%sC remaining=%us limit=%us flags=0x%02X",
        engine,car.millivolts,
        fresh && (car.flags&1u)?"valid":"invalid",temperature,remaining,
        car.timeoutSeconds,car.flags);
}
static void Snapshot(uint32_t now)
{
    char measurements[128];
    FormatMeasurements(measurements,sizeof(measurements),now);
    uint32_t elapsed=now-car.telemetryAt;
    Log("CAR %s %s age=%lus op=%s id=%lu\r\n",
        !car.haveTelemetry?"NO_DATA":elapsed<ROOT_CAR_STALE_MS?"FRESH":"STALE",
        measurements,(unsigned long)(car.haveTelemetry?elapsed/1000u:0u),
        OperationName(),(unsigned long)car.requestId);
}
void RootCar_Init(const RootCarIo *callbacks)
{
    io=*callbacks; memset(&car,0,sizeof(car)); car.temperature=INT16_MIN;
    car.lastResult=UINT8_MAX;
    responseLimit=sentSession=readyLifetimeMs=0u; statusProbe=staleLogged=false;
    reportAwaitingReady=reportPaired=false;
    reportSession=0u; reportWindow=0u;
    responseAt=localSession=stopSequence=uncertainStartId=uncertainStopId=0u;
    atomic_init(&usbHead,0u); atomic_init(&usbTail,0u); atomic_init(&usbOverflow,false);
    atomic_init(&usbRxPeak,0u); atomic_init(&usbRxDrops,0u);
    lineLength=0u; discardLine=false;
}
void RootCar_SetLocalSession(uint32_t session) { localSession=session; }
const RootCarState *RootCar_GetState(void) { return &car; }
void RootCar_Command(const RootCarCommand *command, uint32_t now)
{
    if (!command) return;
    if (command->type==ROOT_CAR_HELP) {
        Log("Commands: car status|temperature|voltage|start [1..30 min]|stop|timeout [30..3600]|thresholds [running_mV stopped_mV]|debug on|debug off|cancel|cache|help\r\n"); return;
    }
    if (command->type==ROOT_CAR_CACHE) { Snapshot(now); return; }
    if (command->type==ROOT_CAR_CANCEL) {
        if (car.operation==ROOT_CAR_WAIT_READY) {
            car.operation=ROOT_CAR_CANCELLED; Log("CAR CANCELLED before radio handoff\r\n");
        } else Log("CAR cancel: no waiting request; a radio-handoff command cannot be recalled\r\n");
        return;
    }
    if (Active()) { Log("CAR BUSY op=%s; use car cache or car cancel while waiting\r\n",OperationName()); return; }
    if ((unsigned)command->type>(unsigned)ROOT_CAR_THRESHOLDS_SET ||
        (command->type==ROOT_CAR_START && command->startMinutes>CAR_START_MAX_MINUTES) ||
        (command->type==ROOT_CAR_TIMEOUT_SET && (command->seconds<30u || command->seconds>3600u)) ||
        (command->type==ROOT_CAR_THRESHOLDS_SET && !Car_ThresholdsValid(command->runningMv,command->stoppedMv))) {
        Log("CAR invalid command/range\r\n"); return;
    }
    if (command->type==ROOT_CAR_START && car.startUncertain &&
        (!car.haveTelemetry || now-car.telemetryAt>=ROOT_CAR_STALE_MS ||
         (car.flags&0x11u)!=1u || car.engine!=1u || car.telemetryAt==car.uncertainAt ||
         car.telemetryAt-car.uncertainAt>=0x80000000u)) {
        Log("CAR previous result UNKNOWN: request car status and confirm stopped before a new start\r\n"); return;
    }
    if (command->type==ROOT_CAR_STATUS || command->type==ROOT_CAR_VOLTAGE) Snapshot(now);
    if (command->type==ROOT_CAR_START) car.startUncertain=false;
    car.command=*command; car.operation=ROOT_CAR_WAIT_READY; car.operationAt=now;
    car.requestId=0u; car.lastResult=UINT8_MAX;
    Log("CAR WAIT_READY command=0x%02X limit=120s; car cancel aborts waiting\r\n",MessageType());
}
void RootCar_Process(uint32_t now)
{
    if (car.haveTelemetry && !staleLogged && now-car.telemetryAt>=ROOT_CAR_STALE_MS) {
        staleLogged=true; Log("CAR telemetry STALE: no fresh report for 180s\r\n");
    }
    if (car.operation==ROOT_CAR_WAIT_READY) {
        if (now-car.operationAt>=ROOT_CAR_WAIT_READY_MS) {
            car.operation=ROOT_CAR_FAILED; Log("CAR availability timeout; command not handed to radio\r\n"); return;
        }
        bool startFromReport=car.command.type==ROOT_CAR_START && car.command.startMinutes;
        if (startFromReport || car.command.type==ROOT_CAR_THRESHOLDS_GET || car.command.type==ROOT_CAR_THRESHOLDS_SET) {
            if (!ReadyAfterReport(now)) return;
        } else if (!TokenValid(now)) return;
        if (startFromReport) {
            if (!reportPaired || reportSession!=car.session || reportWindow!=car.window ||
                now-car.telemetryAt>=CAR_REPORT_PAIR_MS) return;
            const char *reason=StartRejection();
            if (reason) {
                car.operation=ROOT_CAR_FAILED; Log("CAR START blocked: %s\r\n",reason); return;
            }
        }
        uint8_t data[11]; uint16_t length=0u;
        if (Control()) { Car_Put32(data,car.session); Car_Put16(data+4,car.window); length=6u; }
        if (car.command.type==ROOT_CAR_START) {
            if (!car.requestId && (!io.nextRequestId(&car.requestId) || !car.requestId)) {
                car.operation=ROOT_CAR_FAILED; Log("CAR START blocked: request-ID Flash journal unavailable/full\r\n"); return;
            }
            Car_Put32(data+6,car.requestId); length=10u;
            if (startFromReport) data[length++]=car.command.startMinutes;
        } else if (car.command.type==ROOT_CAR_STOP) {
            if (!localSession || (!car.requestId && stopSequence==UINT32_MAX)) {
                car.operation=ROOT_CAR_FAILED; Log("CAR STOP blocked: request ID unavailable\r\n"); return;
            }
            if (!car.requestId) car.requestId=++stopSequence;
            Car_Put32(data+6,car.requestId); length=10u;
        } else if (car.command.type==ROOT_CAR_TIMEOUT_SET) {
            Car_Put16(data+6,car.command.seconds); length=8u;
        } else if (car.command.type==ROOT_CAR_THRESHOLDS_SET) {
            Car_Put16(data+6,car.command.runningMv); Car_Put16(data+8,car.command.stoppedMv); length=10u;
        } else if (car.command.type==ROOT_CAR_DEBUG_ON || car.command.type==ROOT_CAR_DEBUG_OFF) {
            data[0]=car.command.type==ROOT_CAR_DEBUG_ON ? 1u : 0u; length=1u;
        }
        if (!io.send(MessageType(),data,length)) return; /* queue full: no handoff yet */
        car.sentAt=responseAt=now; sentSession=car.session;
        if (car.command.type==ROOT_CAR_THRESHOLDS_GET) {
            thresholdReadAt=now; thresholdReadAttempts=1u;
        }
        if (car.command.type==ROOT_CAR_THRESHOLDS_GET || car.command.type==ROOT_CAR_THRESHOLDS_SET) {
            Log("ROOT DIAG threshold_queued t_ms=%lu wait_ready_ms=%lu ready_age_ms=%lu report_age_ms=%lu paired=%u window=%u\r\n",
                (unsigned long)now, (unsigned long)(now-car.operationAt),
                (unsigned long)(now-car.readyAt), (unsigned long)(now-car.telemetryAt),
                (unsigned)(car.haveTelemetry && reportPaired && reportSession==car.session && reportWindow==car.window),
                car.window);
        }
        /* Before ACCEPTED the receiver may still admit the request until READY expires. */
        responseLimit=EngineCommand() ? readyLifetimeMs-(now-car.readyAt)+CAR_ENGINE_RESULT_MS : 5000u;
        car.operation=Control()?ROOT_CAR_WAIT_ACCEPT:ROOT_CAR_WAIT_RESULT;
        Log("CAR QUEUED command=0x%02X id=%lu; awaiting application response\r\n",MessageType(),(unsigned long)car.requestId);
    } else if ((car.operation==ROOT_CAR_WAIT_ACCEPT || car.operation==ROOT_CAR_WAIT_RESULT) &&
               now-responseAt>=responseLimit) {
        if (Control()) MarkUnknown(now);
        else car.operation=ROOT_CAR_FAILED;
        Log("CAR response timeout: %s; no automatic control retry\r\n",OperationName());
    } else if (car.operation==ROOT_CAR_WAIT_RESULT && car.command.type==ROOT_CAR_THRESHOLDS_GET &&
               thresholdReadAttempts<THRESHOLD_READ_ATTEMPTS && now-thresholdReadAt>=THRESHOLD_READ_RETRY_MS &&
               ReadyAfterReport(now) && io.send(CAR_MSG_GET_THRESHOLDS,NULL,0u)) {
        thresholdReadAt=now; ++thresholdReadAttempts;
        Log("CAR threshold read retry %u/%u\r\n",thresholdReadAttempts,THRESHOLD_READ_ATTEMPTS);
    }
    if (statusProbe && !Active() && TokenValid(now) && io.send(CAR_MSG_GET_STATUS,NULL,0u)) {
        statusProbe=false; Log("CAR querying status after uncertain result\r\n");
    }
}
static bool Temperature(const uint8_t *p, uint16_t n, int16_t *value)
{
    if (!n || n>8u) return false;
    unsigned i=0; bool negative=false;
    if (p[0]=='-') { negative=true; ++i; }
    unsigned whole=0u, digits=0u;
    while (i<n && p[i]>='0' && p[i]<='9') { whole=whole*10u+p[i++]-'0'; ++digits; }
    if (!digits || digits>3u || i+3u!=n || p[i]!='.' ||
        p[i+1]<'0' || p[i+1]>'9' || p[i+2]<'0' || p[i+2]>'9') return false;
    int result=(int)(whole*100u+(p[i+1]-'0')*10u+p[i+2]-'0');
    if (negative) result=-result;
    if (result < -5500 || result > 12500) return false;
    *value=(int16_t)result; return true;
}
static bool HandleEngineResult(uint8_t command, uint8_t result, uint32_t request, const char *name, uint32_t now)
{
    bool start=command==CAR_MSG_START;
    bool success=result==(start?1u:3u);
    bool failure=result==(start?2u:4u) || (result>=5u && result<=9u) || result==11u;
    if (!request || (!success && !failure && result!=0u && result!=10u)) return false;

    uint32_t *uncertainId=start ? &uncertainStartId : &uncertainStopId;
    bool waiting=car.operation==ROOT_CAR_WAIT_ACCEPT || car.operation==ROOT_CAR_WAIT_RESULT;
    bool current=command==MessageType() && request==car.requestId;
    bool match=waiting && current;
    bool late=!match && request==*uncertainId;
    if (!match && !late) {
        Log("CAR ignoring unmatched engine response cmd=0x%02X id=%lu\r\n",command,(unsigned long)request);
        return true;
    }

    Log(late?"CAR LATE RESULT cmd=0x%02X %s id=%lu\r\n":"CAR RESULT cmd=0x%02X %s id=%lu\r\n",
        command,name,(unsigned long)request);
    if (result==0u) {
        if (!late && car.operation==ROOT_CAR_WAIT_ACCEPT) {
            car.lastResult=result;
            car.operation=ROOT_CAR_WAIT_RESULT;
            responseAt=now; responseLimit=CAR_ENGINE_RESULT_MS;
        }
    } else if (result==10u) {
        if (!late) { car.lastResult=result; MarkUnknown(now); }
    } else {
        if (!late || (current && car.operation==ROOT_CAR_UNKNOWN)) {
            car.lastResult=result;
            car.operation=success?ROOT_CAR_DONE:ROOT_CAR_FAILED;
        }
        if (request==*uncertainId) {
            *uncertainId=0u;
            if (start) car.startUncertain=false;
        }
        if (!start || (current && !car.command.startMinutes)) statusProbe=true;
    }
    return true;
}
bool RootCar_OnMessage(uint8_t source, uint8_t destination, uint8_t type, const uint8_t *p, uint16_t n, uint32_t now)
{
    if (source!=ROOT_CAR_ID || destination!=0x01u || (!p && n)) return false;
    if (type==CAR_MSG_READY) {
        if (n!=8u || p[7]!=1u || !Car_Get32(p) || !Car_Get16(p+4) || p[6]>30u) return false;
        uint32_t session=Car_Get32(p);
        if ((car.operation==ROOT_CAR_WAIT_ACCEPT || car.operation==ROOT_CAR_WAIT_RESULT) &&
            Control() && session!=sentSession) {
            MarkUnknown(now);
            Log("CAR session changed during operation: result UNKNOWN, no retry\r\n");
        }
        uint32_t lifetime=(uint32_t)p[6]*1000u;
        if (car.ready && car.session==session && car.window==Car_Get16(p+4)) {
            uint32_t elapsed=now-car.readyAt;
            uint32_t remaining=elapsed<readyLifetimeMs ? readyLifetimeMs-elapsed : 0u;
            if (lifetime>remaining) lifetime=remaining;
        }
        readyLifetimeMs=lifetime;
        car.session=session; car.window=Car_Get16(p+4); car.validSeconds=p[6];
        car.readyAt=now; car.ready=true;
        if (reportAwaitingReady) {
            reportPaired=now-car.telemetryAt<CAR_REPORT_PAIR_MS;
            reportSession=car.session; reportWindow=car.window;
            reportAwaitingReady=false;
        }
    } else if (type==CAR_MSG_TELEMETRY) {
        if (n!=11u || p[0]!=1u || p[1]>2u || (p[2]&0xC0u) ||
            Car_Get16(p+9)<30u || Car_Get16(p+9)>3600u) return false;
        int16_t t=(int16_t)Car_Get16(p+5);
        if ((p[2]&2u) && (t < -5500 || t > 12500)) return false;
        /* TELEMETRY starts an outgoing report. Wait for the READY that ends it. */
        reportAwaitingReady=true; reportPaired=false;
        car.haveTelemetry=car.haveTimeout=true;
        car.engine=p[1]; car.flags=p[2]; car.millivolts=Car_Get16(p+3);
        car.temperatureValid=(p[2]&2u)!=0u; car.temperature=car.temperatureValid?t:INT16_MIN;
        car.temperatureAt=car.telemetryAt=now;
        car.remainingSeconds=Car_Get16(p+7); car.timeoutSeconds=Car_Get16(p+9); staleLogged=false;
        if ((car.operation==ROOT_CAR_WAIT_READY || car.operation==ROOT_CAR_WAIT_RESULT) &&
            (car.command.type==ROOT_CAR_STATUS || car.command.type==ROOT_CAR_VOLTAGE)) car.operation=ROOT_CAR_DONE;
        char measurements[128];
        FormatMeasurements(measurements,sizeof(measurements),now);
        Log("[RX] SRC=0x%02X DST=0x%02X TYPE=0x%02X LEN=%u DATA=\"%s\"\r\n",
            source,destination,type,n,measurements);
    } else if (type==CAR_MSG_THRESHOLDS) {
        Log("ROOT DIAG threshold_rx len=%u op=%s t_ms=%lu\r\n", n, OperationName(), (unsigned long)now);
        if (n!=4u) {
            Log("ROOT DIAG threshold_rejected reason=length\r\n");
            return false;
        }
        uint16_t runningMv=Car_Get16(p), stoppedMv=Car_Get16(p+2);
        if (!Car_ThresholdsValid(runningMv,stoppedMv)) {
            Log("ROOT DIAG threshold_rejected reason=range\r\n");
            return false;
        }
        bool requested=car.operation==ROOT_CAR_WAIT_RESULT && car.command.type==ROOT_CAR_THRESHOLDS_GET;
        bool saved=car.operation==ROOT_CAR_WAIT_ACCEPT && car.command.type==ROOT_CAR_THRESHOLDS_SET &&
            car.command.runningMv==runningMv && car.command.stoppedMv==stoppedMv;
        if (requested || saved) {
            car.operation=ROOT_CAR_DONE;
            Log("CAR thresholds%s running_at=%umV stopped_below=%umV\r\n",
                saved?" saved":"",runningMv,stoppedMv);
        } else {
            Log("ROOT DIAG threshold_ignored running_mv=%u stopped_mv=%u\r\n", runningMv, stoppedMv);
        }
    } else if (type==CAR_MSG_TIMEOUT) {
        if (n!=2u || Car_Get16(p)<30u || Car_Get16(p)>3600u) return false;
        uint16_t seconds=Car_Get16(p);
        bool requested=car.operation==ROOT_CAR_WAIT_RESULT && car.command.type==ROOT_CAR_TIMEOUT_GET;
        if (requested || !car.haveTimeout || seconds!=car.timeoutSeconds)
            Log("[RX] SRC=0x%02X DST=0x%02X TYPE=0x%02X LEN=%u DATA=\"%us\"\r\n",
                source,destination,type,n,seconds);
        car.haveTimeout=true; car.timeoutSeconds=seconds;
        if (requested) car.operation=ROOT_CAR_DONE;
    } else if (type==0x02u) { /* shared TEMPERATURE: ASCII Celsius */
        int16_t t=INT16_MIN;
        bool error=n==3u && !memcmp(p,"ERR",3u);
        if (!error && !Temperature(p,n,&t)) return false;
        car.temperature=t; car.temperatureValid=!error; car.temperatureAt=now;
        if (car.operation==ROOT_CAR_WAIT_RESULT && car.command.type==ROOT_CAR_TEMPERATURE)
            car.operation=error?ROOT_CAR_FAILED:ROOT_CAR_DONE;
        Log("[RX] SRC=0x%02X DST=0x%02X TYPE=0x%02X LEN=%u DATA=\"%.*s\"\r\n",
            source,destination,type,n,(int)n,(const char *)p);
    } else if (type==CAR_MSG_SET_DEBUG) {
        if (n!=1u || p[0]>1u) return false;
        bool requested=car.operation==ROOT_CAR_WAIT_RESULT &&
            (car.command.type==ROOT_CAR_DEBUG_ON || car.command.type==ROOT_CAR_DEBUG_OFF);
        bool expected=car.command.type==ROOT_CAR_DEBUG_ON;
        if (requested && (p[0]!=0u)==expected) {
            car.operation=ROOT_CAR_DONE;
            Log("CAR debug %s confirmed\r\n",p[0] ? "ON" : "OFF");
        }
    } else if (type==CAR_MSG_RESULT) {
        static const char *names[]={"ACCEPTED","STARTED","START_FAILED","STOPPED","STOP_FAILED",
            "BUSY","ALREADY_RUNNING","BAD_REQUEST","STORAGE_ERROR","STALE_WINDOW","DUPLICATE",
            "SENSOR_ERROR","TIMEOUT_SAVED","TIMER_CANCELLED"};
        if ((n!=6u && n!=10u) || p[1]>=sizeof(names)/sizeof(names[0]) ||
            (p[0]!=0u && (p[0]<CAR_MSG_GET_TEMPERATURE || p[0]>CAR_MSG_SET_DEBUG) &&
             p[0]!=CAR_MSG_SET_THRESHOLDS && p[0]!=CAR_MSG_GET_THRESHOLDS)) return false;
        uint8_t result=p[1]; uint32_t request=Car_Get32(p+2);
        if (p[0]==CAR_MSG_STOP) {
            if (n!=10u) return false;
            if (Car_Get32(p+6)!=localSession || !localSession) return true;
        } else if (n!=6u) return false;
        if (p[0]==CAR_MSG_START || p[0]==CAR_MSG_STOP) {
            if (!HandleEngineResult(p[0],result,request,names[result],now)) return false;
        } else {
            Log("CAR RESULT cmd=0x%02X %s id=%lu\r\n",p[0],names[result],(unsigned long)request);
            if ((car.operation==ROOT_CAR_WAIT_ACCEPT || car.operation==ROOT_CAR_WAIT_RESULT) && p[0]==MessageType()) {
                car.lastResult=result;
                if (car.command.type==ROOT_CAR_TIMEOUT_SET && result==12u) {
                    car.operation=ROOT_CAR_DONE;
                    car.timeoutSeconds=car.command.seconds; car.haveTimeout=true;
                } else if (result>=2u && result<=11u) {
                    car.operation=result==10u?ROOT_CAR_UNKNOWN:ROOT_CAR_FAILED;
                }
            }
        }
    } else return false;
    car.contactAt=now;
    return true;
}
static bool ParseUnsigned(const char *word, uint16_t limit, uint16_t *value)
{
    uint32_t parsed=0u;
    for (;*word;++word) {
        if (*word<'0' || *word>'9') return false;
        parsed=parsed*10u+(unsigned)(*word-'0');
        if (parsed>limit) return false;
    }
    *value=(uint16_t)parsed;
    return true;
}

bool RootCar_ParseLine(const char *text, RootCarCommand *command)
{
    if (!text || !command) return false;
    char words[4][16]; unsigned count=0u;
    while (*text) {
        while (*text==' ' || *text=='\t') ++text;
        if (!*text) break;
        if (count==4u) return false;
        unsigned len=0u;
        while (*text && *text!=' ' && *text!='\t') {
            if (len==sizeof(words[0])-1u || (unsigned char)*text<32u || (unsigned char)*text>126u) return false;
            words[count][len++]=*text++;
        }
        words[count++][len]='\0';
    }
    if (count==1u && !strcmp(words[0],"help")) { *command=(RootCarCommand){.type=ROOT_CAR_HELP}; return true; }
    if (count<2u || strcmp(words[0],"car")) return false;
    if (!strcmp(words[1],"thresholds")) {
        RootCarCommand thresholds={.type=ROOT_CAR_THRESHOLDS_GET};
        if (count==4u &&
            ParseUnsigned(words[2],CAR_MAX_THRESHOLD_MV,&thresholds.runningMv) &&
            ParseUnsigned(words[3],CAR_MAX_THRESHOLD_MV,&thresholds.stoppedMv) &&
            Car_ThresholdsValid(thresholds.runningMv,thresholds.stoppedMv)) {
            thresholds.type=ROOT_CAR_THRESHOLDS_SET;
        } else if (count!=2u) return false;
        *command=thresholds;
        return true;
    }
    if (!strcmp(words[1],"debug")) {
        if (count!=3u) return false;
        if (!strcmp(words[2],"on")) *command=(RootCarCommand){.type=ROOT_CAR_DEBUG_ON};
        else if (!strcmp(words[2],"off")) *command=(RootCarCommand){.type=ROOT_CAR_DEBUG_OFF};
        else return false;
        return true;
    }
    static const char *names[]={"status","temperature","voltage","start","stop","timeout","cancel","cache","help"};
    static const RootCarCommandType codes[]={ROOT_CAR_STATUS,ROOT_CAR_TEMPERATURE,ROOT_CAR_VOLTAGE,
        ROOT_CAR_START,ROOT_CAR_STOP,ROOT_CAR_TIMEOUT_GET,ROOT_CAR_CANCEL,ROOT_CAR_CACHE,ROOT_CAR_HELP};
    for (unsigned i=0u;i<sizeof(codes)/sizeof(codes[0]);++i) if (!strcmp(words[1],names[i])) {
        *command=(RootCarCommand){.type=codes[i]};
        if (count==2u) return true;
        if (command->type==ROOT_CAR_START && count==3u) {
            uint16_t minutes;
            if (!ParseUnsigned(words[2],CAR_START_MAX_MINUTES,&minutes) || !minutes) return false;
            command->startMinutes=(uint8_t)minutes;
            return true;
        }
        if (command->type!=ROOT_CAR_TIMEOUT_GET || count!=3u) return false;
        if (!ParseUnsigned(words[2],3600u,&command->seconds) || command->seconds<30u) return false;
        command->type=ROOT_CAR_TIMEOUT_SET; return true;
    }
    return false;
}
void RootCar_UsbReceiveISR(const uint8_t *data, uint32_t length)
{
    if (!data || !length) return;
    unsigned head=atomic_load_explicit(&usbHead,memory_order_relaxed);
    unsigned tail=atomic_load_explicit(&usbTail,memory_order_acquire);
    unsigned free=(tail+USB_RING_SIZE-head-1u)%USB_RING_SIZE;
    if (length>free) {
        atomic_fetch_add_explicit(&usbRxDrops,1u,memory_order_relaxed);
        atomic_store_explicit(&usbOverflow,true,memory_order_release);
        return;
    }
    unsigned used=USB_RING_SIZE-1u-free+(unsigned)length;
    if (used>atomic_load_explicit(&usbRxPeak,memory_order_relaxed))
        atomic_store_explicit(&usbRxPeak,used,memory_order_relaxed);
    for (uint32_t i=0;i<length;++i) { usbRing[head]=data[i]; head=(head+1u)%USB_RING_SIZE; }
    atomic_store_explicit(&usbHead,(unsigned short)head,memory_order_release);
}
void RootCar_GetUsbStats(unsigned *rxPeakBytes, unsigned *rxDroppedPackets)
{
    *rxPeakBytes=atomic_load_explicit(&usbRxPeak,memory_order_relaxed);
    *rxDroppedPackets=atomic_load_explicit(&usbRxDrops,memory_order_relaxed);
}

void RootCar_UsbProcess(void)
{
    for (unsigned budget=0u;budget<USB_RING_SIZE;++budget) {
        if (atomic_exchange_explicit(&usbOverflow,false,memory_order_acq_rel)) {
            atomic_store_explicit(&usbTail,atomic_load_explicit(&usbHead,memory_order_acquire),memory_order_release);
            lineLength=0u; discardLine=true;
            Log("USB RX overflow: discarded input; send a newline, then repeat command\r\n");
        }
        unsigned tail=atomic_load_explicit(&usbTail,memory_order_relaxed);
        if (tail==atomic_load_explicit(&usbHead,memory_order_acquire)) break;
        uint8_t ch=usbRing[tail];
        atomic_store_explicit(&usbTail,(unsigned short)((tail+1u)%USB_RING_SIZE),memory_order_release);
        if (ch=='\r' || ch=='\n') {
            if (!discardLine && lineLength) {
                RootCarCommand command; line[lineLength]='\0';
                if (!RootCar_ParseLine(line,&command)) Log("USB invalid command; use car help\r\n");
                else if (!io.submit(&command)) Log("USB command queue full; request not submitted\r\n");
            }
            lineLength=0u; discardLine=false;
        } else if (!discardLine) {
            if ((ch<32u && ch!='\t') || ch>126u || lineLength==USB_LINE_SIZE-1u) {
                discardLine=true; lineLength=0u; Log("USB invalid/long line: discarded through newline\r\n");
            } else line[lineLength++]=(char)ch;
        }
    }
}
