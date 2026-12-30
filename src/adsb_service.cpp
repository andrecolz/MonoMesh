#include "adsb_service.h"
#include "bsp_papermono.h"
#include "mesh_service.h"
#include "ota_service.h"
#include "storage_manager.h"
#include <SD_MMC.h>
#include <esp_log.h>
#include <esp_heap_caps.h>
#include <esp_rom_sys.h>
#include <math.h>
#include <cstring>

extern "C" {
#include "adsb/upstream/radio_bus.h"
#include "adsb/upstream/cpr.h"
}

namespace MonoMesh {
namespace {
constexpr char TAG[] = "ADSB";
constexpr uint32_t kDialHz = 1089800000; // upstream center for 1090 MHz; board not yet characterized
constexpr int kCaptureDepth=64, kLogDepth=128, kRawDepth=128, kRawBatchRows=24;
constexpr uint32_t kRawDurationMs=300000;
constexpr size_t kLogCapacity=2048;
constexpr size_t kRawBatchCapacity=kRawBatchRows*608;
enum class RawAdmission : uint8_t { Queued, Filtered, QueueFull };
struct RawBurst { Capture capture; RawAdmission admission; };
constexpr int kBusy=0x2001,kInit=0x2002,kBlocked=0x2004,kRestore=0x2005;
struct LogRow {
    int64_t ms;
    uint32_t block,icao;
    int score, rank;
    const char* method;
    uint8_t df, tc, length, floor, word[14];
};
struct Track { AdsbAircraft ui; CprTrack cpr; };
Track s_tracks[32]{};
portMUX_TYPE s_tracksMux=portMUX_INITIALIZER_UNLOCKED;
SPIClass* s_spi=nullptr; // only the capture worker talks to the radio under the app lease
bool s_resetFailed=false; // capture worker only
std::atomic<int> s_resetRequest{-1}; // -1 done, -2 failed; 0/1 dispatched by the main loop
SPISettings s_settings(8000000,MSBFIRST,SPI_MODE0);

uint32_t icaoOf(const uint8_t* w) { return uint32_t(w[1])<<16 | uint32_t(w[2])<<8 | w[3]; }
int gray(unsigned code, const int* bit, int count) {
    int n=0,v=0;
    for (int i=0;i<count;++i) { v^=(code>>bit[i])&1; n=2*n+v; }
    return n;
}
bool barometricAltitude(unsigned code,int& feet) {
    if (!code) return false;
    if (code&16) { feet=25*int((code>>5)*16+(code&15))-1000; return true; }
    const int fineBits[]={11,9,7},coarseBits[]={2,0,10,8,6,5,3,1};
    int fine=gray(code,fineBits,3);
    if (fine==0 || fine==5 || fine==6) return false;
    if (fine==7) fine=5;
    int coarse=gray(code,coarseBits,8);
    feet=500*coarse+100*((coarse&1)?6-fine:fine)-1300;
    return true;
}
void applyAirframe(const Result& r) {
    const auto* w=r.word;
    const auto now=uint32_t(r.capture.last_ms);
    const uint32_t addr=icaoOf(w);
    const uint8_t tc=w[4]>>3;
    int slot=0;
    Track result{};
    // Only the decoder writes. Copy under the lock then do the floating-point
    // CPR and callsign parsing outside it; the UI is never locked behind that work.
    portENTER_CRITICAL(&s_tracksMux);
    for (int i=0;i<32;++i) {
        if (s_tracks[i].ui.icao==addr) { slot=i; break; }
        if (!s_tracks[i].ui.icao || (s_tracks[slot].ui.icao &&
             int32_t(s_tracks[i].ui.lastSeenMs-s_tracks[slot].ui.lastSeenMs)<0)) slot=i;
    }
    if (s_tracks[slot].ui.icao==addr) result=s_tracks[slot];
    portEXIT_CRITICAL(&s_tracksMux);
    auto& a=result.ui;
    a.icao=addr;
    if (!a.lastSeenMs || int32_t(now-a.lastSeenMs)>0) a.lastSeenMs=now;
    if (r.length==14 && tc>=1 && tc<=4) {
        uint64_t bits=0;
        for (int i=5;i<=10;++i) bits=(bits<<8)|w[i];
        char name[9]{};
        bool valid=true;
        for (int i=0;i<8;++i) {
            unsigned ch=(bits>>(42-6*i))&63;
            if (ch==32) name[i]=' ';
            else if (ch>=1 && ch<=26) name[i]=char('A'+ch-1);
            else if (ch>=48 && ch<=57) name[i]=char(ch);
            else { valid=false; break; }
        }
        for (int i=7;i>=0 && name[i]==' ';--i) name[i]=0;
        if (valid && name[0]) memcpy(a.callsign,name,sizeof(name));
    }
    if (r.length==14 && (!a.altitudeAtMs || int32_t(now-a.altitudeAtMs)>=0)) {
        if (tc>=5 && tc<=8) {
            a.onGround=true; a.hasAltitude=false; a.altitudeAtMs=now;
        } else if (tc>=9 && tc<=18) {
            a.onGround=false; a.hasAltitude=barometricAltitude(w[5]*16+(w[6]>>4),a.altitudeFt);
            a.altitudeAtMs=now;
        }
    }
    if (r.length==14 && tc==19 && (!a.motionAtMs || int32_t(now-a.motionAtMs)>=0)) {
        const int sub=w[4]&7, ew=((w[5]&3)<<8)|w[6], ns=((w[7]&127)<<3)|(w[8]>>5);
        if ((sub==1 || sub==2) && ew && ns) {
            const int scale=sub==2?4:1;
            const int east=(ew-1)*scale*((w[5]&4)?-1:1),north=(ns-1)*scale*((w[7]&128)?-1:1);
            a.speedKt=int(lrint(hypot(east,north)));
            a.trackDeg=(int(lrint(atan2(east,north)*180.0/3.141592653589793))+360)%360;
            a.motionAtMs=now;
            a.hasMotion=true;
        }
    }
    if (r.length==14 && (!a.hasPosition || int32_t(now-a.positionAtMs)>=0)) {
        cpr_update(&result.cpr,w,r.capture.last_ms);
        if (result.cpr.fixed) {
            a.lat=result.cpr.lat; a.lon=result.cpr.lon;
            a.hasPosition=true; a.positionAtMs=uint32_t(result.cpr.fix_ms);
        }
    }
    portENTER_CRITICAL(&s_tracksMux);
    s_tracks[slot]=result;
    portEXIT_CRITICAL(&s_tracksMux);
}
} // namespace

AdsbService& AdsbService::getInstance() { static AdsbService service; return service; }
void AdsbService::resetState() {
    _error=0; _captured=0; _received=0; _candidateDrops=0; _filtered=0;
    _decoderDrops=0; _logDrops=0; _rearmMaxUs=0; _lastPollUs=0; _pollMaxUs=0;
    _phase=AdsbLoopPhase::Idle; _phaseAt=0; _loopAt=0; _maxLoopMs=0; _maxDisplayMs=0;
    _maxEventMs=0; _maxTouchMs=0; _touchEvents=0; _buttonEvents=0; _stopRequests=0; _powerRequests=0;
    _rawRequested=false; _rawState=RawState::Idle;
    _rawWritten=0; _rawEnqueued=0; _rawQueueDrops=0; _rawSdDrops=0;
    _rawPushMaxUs=0; _rawRearmMaxUs=0; _rawPollMaxUs=0; _rawQueuePeak=0; _rawFooterFailures=0;
    portENTER_CRITICAL(&s_tracksMux);
    memset(s_tracks,0,sizeof(s_tracks));
    portEXIT_CRITICAL(&s_tracksMux);
}
void AdsbService::begin() {
    if (_wanted) return;
    // A user can reopen while the previous decoder/logger are draining. Don't
    // change the session filename/counters until those workers have stopped.
    if (_lease || _launched) { _startAgain=true; return; }
    _startAgain=false;
    resetState();
    if (OtaService::getInstance().bootVerificationPending() || OtaService::getInstance().installing()) {
        fail(kBlocked);
        return;
    }
    _startAt=millis(); _retryAt=0;
    _session=esp_random();
    const uint32_t rtc=BSP::getInstance().getRtcUnix();
    _startEpoch=rtc>1700000000U?rtc:0;
    _stop=false; _wanted=true; _state=AdsbState::Starting;
}
void AdsbService::end() {
    _startAgain=false;
    _rawRequested=false;
    if (_wanted.exchange(false)) {
        ++_stopRequests;
        ESP_LOGI(TAG,"ADS-B stop requested");
    }
    _stop=true;
    if (_state!=AdsbState::Error) _state=_lease||_launched?AdsbState::Stopping:AdsbState::Idle;
}
void AdsbService::fail(int error) {
    _rawRequested=false;
    _error=error;
    _state=AdsbState::Error;
    _wanted=false; _stop=true;
    ESP_LOGW(TAG,"error 0x%x",error);
}
bool AdsbService::prepareSdUnmount(uint32_t timeoutMs) {
    if (!_sdGate) return true;
    if (xSemaphoreTake(_sdGate,pdMS_TO_TICKS(timeoutMs))!=pdTRUE) return false;
    _sdAvailable=false;
    xSemaphoreGive(_sdGate);
    return true;
}
bool AdsbService::stopForPower() {
    if (_wanted) ++_powerRequests;
    end();
    // Radio must have been turned back over to MeshService before light sleep.
    return !_lease && !_launched;
}
void AdsbService::update() {
    _sdAvailable=StorageManager::getInstance().isSdMounted();
    // The expander writes an entire GPIO word. Keep its reset bit updates on
    // the same thread that changes TF_EN, PDM_EN and the other board outputs.
    const int reset=s_resetRequest.load();
    if (reset>=0) {
        m5ioe1_err_t err=M5IOE1_OK;
        BSP::getInstance().getIOE1().digitalWriteWithRes(IOEPins::LORA_NRST,reset?HIGH:LOW,&err);
        s_resetRequest=err==M5IOE1_OK?-1:-2;
    }
    if (_wanted && !_lease) {
        if (!MeshService::getInstance().acquireAdsbRadio(s_spi)) {
            if (millis()-_startAt>=3000) fail(kBusy);
            return;
        }
        _lease=true;
        if (!BSP::getInstance().setLoRaPower(true) || !launch()) fail(_error ? int(_error) : kInit);
    }
    if (_stop && _lease && !_radioRunning &&
        (!_retryAt || int32_t(millis()-_retryAt)>=0)) {
        s_spi=nullptr;
        if (MeshService::getInstance().releaseAdsbRadio()) {
            ESP_LOGI(TAG,"Mesh ownership restored (tx/rx preference unchanged)");
            _lease=false;
        } else if (!MeshService::getInstance().isAdsbRadioOwned()) {
            _lease=false; // MeshService will retry; failed hardware won't block power-off.
            if (!_error) _error=kRestore;
            _state=AdsbState::Error;
        } else {
            _retryAt=millis()+50; // mutex busy
        }
    }
    if (_stop && _launched && stopWorkers()) _launched=false;
    if (!_lease && !_launched) {
        if (_state==AdsbState::Stopping) _state=AdsbState::Idle;
        if (_startAgain) begin();
    }
}
bool AdsbService::launch() {
    _launched=true;
    auto noMemory = [this](const char* stage) {
        ESP_LOGE(TAG,"Allocation failed: %s internal=%u largest=%u PSRAM=%u",
                 stage,ESP.getFreeHeap(),ESP.getMaxAllocHeap(),ESP.getFreePsram());
        _error=MemoryError;
        return false;
    };
    ESP_LOGI(TAG,"Starting: internal=%u largest=%u PSRAM=%u",
             ESP.getFreeHeap(),ESP.getMaxAllocHeap(),ESP.getFreePsram());
    if (!_sdGate) _sdGate=xSemaphoreCreateMutex();
    if (!_sdGate) return noMemory("SD mutex");
    _captures=xQueueCreate(kCaptureDepth,sizeof(Capture));
    if (!_captures) return noMemory("capture queue");
    _logs=xQueueCreate(kLogDepth,sizeof(LogRow));
    if (!_logs) return noMemory("log queue");
    _logBuffer=static_cast<char*>(heap_caps_malloc(kLogCapacity,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if (!_logBuffer) return noMemory("log buffer");
    if (!decoder_init([](const Result* r){AdsbService::acceptResult(r);}))
        return noMemory("decoder PSRAM");

    // Allocate the largest contiguous stack first. The decoder shares core 1
    // with the Arduino loop at equal priority, so a long search can yield.
    _radioRunning=true;
    _decodeRunning=true;
    _logRunning=true;
    if (xTaskCreatePinnedToCore(decodeEntry,"adsbDecode",12288,this,1,nullptr,1)!=pdPASS) {
        _logRunning=false; _radioRunning=false; _decodeRunning=false;
        return noMemory("decoder task");
    }
    if (xTaskCreatePinnedToCore(logEntry,"adsbSD",10240,this,1,nullptr,0)!=pdPASS) {
        _radioRunning=false; _logRunning=false;
        return noMemory("SD task");
    }
    if (xTaskCreatePinnedToCore(radioEntry,"adsbRadio",6144,this,7,nullptr,0)!=pdPASS) {
        _radioRunning=false;
        return noMemory("radio task");
    }
    return true;
}
bool AdsbService::stopWorkers() {
    if (_radioRunning || _decodeRunning || _logRunning) return false;
    if (_captures) { vQueueDelete(_captures); _captures=nullptr; }
    if (_logs) { vQueueDelete(_logs); _logs=nullptr; }
    if (_rawQueue) { vQueueDelete(_rawQueue); _rawQueue=nullptr; }
    free(_logBuffer); _logBuffer=nullptr;
    free(_rawQueueBytes); _rawQueueBytes=nullptr;
    free(_rawBatch); _rawBatch=nullptr;
    _rawState=RawState::Idle;
    _rawRequested=false;
    decoder_release();
    return true;
}
void AdsbService::loopPhase(AdsbLoopPhase phase) {
    if (!_wanted && !_lease && !_launched) return;
    const uint32_t now=millis(), started=_phaseAt.exchange(now);
    const auto previous=_phase.exchange(phase);
    auto noteMax=[](std::atomic<uint32_t>& value,uint32_t candidate) {
        if (candidate>value.load(std::memory_order_relaxed)) value.store(candidate,std::memory_order_relaxed);
    };
    if (started) {
        if (previous==AdsbLoopPhase::Display) noteMax(_maxDisplayMs,now-started);
        if (previous==AdsbLoopPhase::UiEvent) noteMax(_maxEventMs,now-started);
        if (previous==AdsbLoopPhase::Touch) noteMax(_maxTouchMs,now-started);
    }
    if (phase==AdsbLoopPhase::Loop) {
        const auto last=_loopAt.exchange(now);
        if (last) noteMax(_maxLoopMs,now-last);
    }
}
void AdsbService::noteInput(bool button) {
    if (!_wanted && !_lease && !_launched) return;
    if (button) ++_buttonEvents;
    else ++_touchEvents;
}
bool AdsbService::setRawCaptureEnabled(bool enabled) {
    if (!enabled) { _rawRequested=false; return true; }
    if (_state!=AdsbState::Listening || !_sdAvailable || _rawState!=RawState::Idle) return false;
    if (!_rawQueue) {
        _rawQueueBytes=static_cast<uint8_t*>(heap_caps_malloc(kRawDepth*sizeof(RawBurst),
                                                               MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
        _rawBatch=static_cast<char*>(heap_caps_malloc(kRawBatchCapacity,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
        if (_rawQueueBytes && _rawBatch)
            _rawQueue=xQueueCreateStatic(kRawDepth,sizeof(RawBurst),_rawQueueBytes,&_rawQueueStorage);
        if (!_rawQueue) {
            free(_rawQueueBytes); _rawQueueBytes=nullptr;
            free(_rawBatch); _rawBatch=nullptr;
            return false;
        }
    }
    _rawStartedAt=millis();
    _rawNonce=esp_random();
    _rawWritten=0; _rawEnqueued=0; _rawQueueDrops=0; _rawSdDrops=0;
    _rawPushMaxUs=0; _rawRearmMaxUs=0; _rawPollMaxUs=0; _rawQueuePeak=0; _rawFooterFailures=0;
    _rawHeaderWritten=false;
    _rawRequested=true;
    // Publish the buffers/session attributes only after every field is ready.
    _rawState=RawState::Active;
    ESP_LOGI(TAG,"RSSI diagnostic enabled (5 min; RX only)");
    return true;
}
void AdsbService::snapshot(AdsbSnapshot& out) {
    out.state=_state; out.sd=_sdAvailable; out.meshPaused=_lease;
    out.captured=_captured; out.received=_received; out.captureDrops=_candidateDrops;
    out.filtered=_filtered; out.decoderDrops=_decoderDrops; out.logDrops=_logDrops; out.error=_error;
    const auto raw=_rawState.load();
    out.rawActive=raw==RawState::Active && _rawRequested;
    out.rawDraining=raw==RawState::Draining || (raw==RawState::Active && !_rawRequested);
    const uint32_t elapsed=millis()-_rawStartedAt;
    out.rawRemainingMs=out.rawActive && elapsed<kRawDurationMs?kRawDurationMs-elapsed:0;
    out.rawWritten=_rawWritten;
    out.rawDrops=_rawQueueDrops+_rawSdDrops;
    out.count=0;
    portENTER_CRITICAL(&s_tracksMux);
    for (const auto& t:s_tracks) if (t.ui.icao) out.aircraft[out.count++]=t.ui;
    portEXIT_CRITICAL(&s_tracksMux);
}
void AdsbService::poll(void* arg) {
    auto& s=*static_cast<AdsbService*>(arg);
    portENTER_CRITICAL(&s._pollMux);
    if (s._pollTask) xTaskNotifyGive(s._pollTask);
    portEXIT_CRITICAL(&s._pollMux);
}
void AdsbService::radioEntry(void* arg) {
    auto& s=*static_cast<AdsbService*>(arg);
    s.runRadio();
    ESP_LOGI(TAG,"Radio stack minimum free=%u",unsigned(uxTaskGetStackHighWaterMark(nullptr)));
    s._radioRunning=false;
    vTaskDelete(nullptr);
}
void AdsbService::decodeEntry(void* arg) {
    auto& s=*static_cast<AdsbService*>(arg);
    s.runDecoder();
    ESP_LOGI(TAG,"Decoder stack minimum free=%u",unsigned(uxTaskGetStackHighWaterMark(nullptr)));
    s._decodeRunning=false;
    vTaskDelete(nullptr);
}
void AdsbService::logEntry(void* arg) {
    auto& s=*static_cast<AdsbService*>(arg);
    s.runLog();
    ESP_LOGI(TAG,"SD stack minimum free=%u",unsigned(uxTaskGetStackHighWaterMark(nullptr)));
    s._logRunning=false;
    vTaskDelete(nullptr);
}
void AdsbService::runRadio() {
    Capture c{};
    c.dial_hz=kDialHz;
    int err=0;
    esp_timer_handle_t timer=nullptr;
    s_resetFailed=false;
    s_resetRequest=-1;
    if (!_stop) err=radio_self_test();
    if (!_stop && !err) err=radio_start(false); // replace test sampler with genuine RSSI sampler
    if (!_stop && !err) err=radio_tune(c.dial_hz);
    if (!_stop && !err) err=radio_calibrate(&c.floor,&c.threshold);
    if (!_stop && !err) err=radio_arm(c.threshold);
    if (!_stop && !err) {
        esp_timer_create_args_t args{};
        args.callback=poll; args.arg=this; args.dispatch_method=ESP_TIMER_TASK; args.name="adsbPoll";
        args.skip_unhandled_events=true;
        err=esp_timer_create(&args,&timer);
        portENTER_CRITICAL(&_pollMux);
        _pollTask=xTaskGetCurrentTaskHandle();
        portEXIT_CRITICAL(&_pollMux);
        if (!err) err=esp_timer_start_periodic(timer,250);
    }
    if (!_stop && !err) {
        _state=AdsbState::Listening;
        ESP_LOGI(TAG,"SX1262 listening (RX only, dial %lu Hz), decoder PSRAM, internal=%u largest=%u",
                 (unsigned long)c.dial_hz,ESP.getFreeHeap(),ESP.getMaxAllocHeap());
    }
    int64_t lastArm=esp_timer_get_time()/1000, lastCal=lastArm;
    while (!_stop && !err) {
        ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(20));
        if (_stop) break;
        const int64_t pollAt=esp_timer_get_time();
        const auto us=uint32_t(pollAt);
        const uint32_t prev=_lastPollUs.exchange(us);
        if (prev && us-prev>_pollMaxUs) _pollMaxUs=us-prev;
        bool rawActive=_rawState==RawState::Active;
        if (rawActive && (!_rawRequested || !_sdAvailable ||
            uint32_t(pollAt/1000)-_rawStartedAt>=kRawDurationMs)) {
            _rawRequested=false;
            _rawState=RawState::Draining; // only the producer seals the raw queue
            rawActive=false;
        }
        if (rawActive && prev && us-prev>_rawPollMaxUs) _rawPollMaxUs=us-prev;
        uint8_t state=0;
        err=radio_state(&state);
        if (err) break;
        if (state!=SCAN_ARMED && state!=SCAN_COMPLETE) { err=RADIO_BAD_RESPONSE; break; }
        const bool retune=pollAt/1000-lastCal>=60000;
        if (state==SCAN_COMPLETE) {
            c.first_ms=lastArm; c.last_ms=pollAt/1000;
            err=radio_read(c.raw);
            if (err) break;
            c.block=++_captured;
            if (!retune) {
                err=radio_arm(c.threshold);
                const int64_t armed=esp_timer_get_time();
                lastArm=armed/1000;
                const uint32_t rearm=uint32_t(armed-pollAt);
                if (rearm>_rearmMaxUs) _rearmMaxUs=rearm;
                if (rawActive && rearm>_rawRearmMaxUs) _rawRearmMaxUs=rearm;
            }
            const auto used=uxQueueMessagesWaiting(_captures);
            RawAdmission admission=RawAdmission::Queued;
            if (used>=8 && decoder_candidate(&c)<(used>=kCaptureDepth/2?LONG_REPLY:SHORT_REPLY)) {
                ++_filtered;
                admission=RawAdmission::Filtered;
            } else if (xQueueSend(_captures,&c,0)!=pdTRUE) {
                ++_candidateDrops;
                admission=RawAdmission::QueueFull;
            }
            if (rawActive) {
                const int64_t t=esp_timer_get_time();
                const RawBurst r{c,admission};
                if (xQueueSend(_rawQueue,&r,0)==pdTRUE) {
                    ++_rawEnqueued;
                    const auto depth=uxQueueMessagesWaiting(_rawQueue);
                    if (depth>_rawQueuePeak) _rawQueuePeak=depth;
                } else ++_rawQueueDrops;
                const uint32_t elapsed=uint32_t(esp_timer_get_time()-t);
                if (elapsed>_rawPushMaxUs) _rawPushMaxUs=elapsed;
            }
        }
        if (err) break;
        if (retune && !_stop) {
            if (state==SCAN_ARMED) err=radio_finish();
            if (!err) err=radio_calibrate(&c.floor,&c.threshold);
            if (!err) err=radio_arm(c.threshold);
            lastArm=lastCal=esp_timer_get_time()/1000;
        }
    }
    if (_rawState==RawState::Active) {
        _rawRequested=false;
        _rawState=RawState::Draining;
    }
    if (timer) { esp_timer_stop(timer); esp_timer_delete(timer); }
    portENTER_CRITICAL(&_pollMux);
    _pollTask=nullptr;
    portEXIT_CRITICAL(&_pollMux);
    if (!_stop && err) fail(err);
}
void AdsbService::runDecoder() {
    if (!_stop && !decoder_self_test()) { fail(RADIO_BAD_RESPONSE); return; }
    Capture c;
    int64_t drainStart=0;
    // Do not keep the mesh paused while draining. Once the radio stops, retain
    // only accepted results; a bounded SD queue preserves UI and radio latency.
    while (!_stop || _radioRunning || uxQueueMessagesWaiting(_captures)) {
        if (_stop && !_radioRunning) {
            const int64_t now=esp_timer_get_time();
            if (!drainStart) drainStart=now;
            if (now-drainStart>1500000) {
                _candidateDrops+=uxQueueMessagesWaiting(_captures);
                break;
            }
        }
        if (xQueueReceive(_captures,&c,0)==pdTRUE) decoder_capture(&c);
        else if (!_stop && !decoder_idle(esp_timer_get_time()/1000)) {
            if (xQueueReceive(_captures,&c,pdMS_TO_TICKS(10))==pdTRUE) decoder_capture(&c);
        }
        _decoderDrops=decoder_evictions();
        vTaskDelay(1);
    }
    decoder_discard_pending();
    _decoderDrops=decoder_evictions();
}
void AdsbService::acceptResult(const void* ptr) {
    const auto& r=*static_cast<const Result*>(ptr);
    if (r.evidence_index || (r.length!=14 && r.length!=7)) return;
    const uint8_t df=r.word[0]>>3;
    if ((r.length==14 && df!=17) || (r.length==7 && df!=11)) return;
    auto& s=getInstance();
    ++s._received;
    applyAirframe(r);
    LogRow row{};
    row.ms=r.capture.last_ms; row.block=r.capture.block; row.icao=icaoOf(r.word);
    row.score=r.score; row.rank=r.rank; row.method=r.method; row.df=df;
    row.tc=df==17?r.word[4]>>3:0; row.length=r.length; row.floor=r.capture.floor;
    memcpy(row.word,r.word,r.length);
    if (xQueueSend(s._logs,&row,0)!=pdTRUE) ++s._logDrops;
}
bool AdsbService::maybeLog(const char* body,size_t size,const char* extension) {
    if (!_sdAvailable || xSemaphoreTake(_sdGate,pdMS_TO_TICKS(25))!=pdTRUE) return false;
    bool ok=false;
    if (_sdAvailable && (SD_MMC.exists("/monomesh/adsb") || SD_MMC.mkdir("/monomesh/adsb"))) {
        char path[64];
        snprintf(path,sizeof(path),"/monomesh/adsb/%08lx.%s",(unsigned long)_session,extension);
        const bool existed=SD_MMC.exists(path);
        File f=SD_MMC.open(path,FILE_APPEND);
        if (f) {
            // Arduino VFS caches the pre-open stat. Its size isn't defined
            // when FILE_APPEND created the file; check existence first.
            const bool headerNeeded=strcmp(extension,"csv")==0 && (!existed || f.size()==0);
            constexpr char header[]="capture_ms,block,icao,df,tc,noise_dbm,score,rank,method,raw_hex\n";
            const bool headerOk=!headerNeeded ||
                f.write(reinterpret_cast<const uint8_t*>(header),sizeof(header)-1)==sizeof(header)-1;
            ok=headerOk && f.write(reinterpret_cast<const uint8_t*>(body),size)==size;
            f.close();
        }
    }
    xSemaphoreGive(_sdGate);
    return ok;
}
bool AdsbService::rawWrite(const char* body,size_t size,bool create) {
    if (!_sdAvailable || xSemaphoreTake(_sdGate,pdMS_TO_TICKS(25))!=pdTRUE) return false;
    bool ok=false;
    if (_sdAvailable && (SD_MMC.exists("/monomesh/adsb") || SD_MMC.mkdir("/monomesh/adsb"))) {
        char path[64];
        snprintf(path,sizeof(path),"/monomesh/adsb/%08lx-%08lx.rssi",
                 (unsigned long)_session,(unsigned long)_rawNonce);
        // Never overwrite an earlier capture; don't recreate a body-only
        // file if the original card was removed or the capture was deleted.
        const bool exists=SD_MMC.exists(path);
        if (exists!=create) {
            File f=SD_MMC.open(path,FILE_APPEND);
            if (f) {
                ok=f.write(reinterpret_cast<const uint8_t*>(body),size)==size;
                f.close();
            }
        }
    }
    xSemaphoreGive(_sdGate);
    return ok;
}
void AdsbService::serviceRawLog() {
    auto state=_rawState.load();
    if (state==RawState::Idle) return;
    if (_stop && !_radioRunning && state==RawState::Active) {
        _rawRequested=false;
        _rawState=state=RawState::Draining; // producer already stopped on a radio error
    }
    if (!_rawHeaderWritten && _sdAvailable) {
        const int len=snprintf(_rawBatch,kRawBatchCapacity,
            "# monomesh_adsb_rssi_v1 session=%08lx capture=%08lx start_epoch=%lu session_ms=%lu raw_start_ms=%lu dial_hz=%lu duration_ms=%lu\n"
            "block\tarmed_ms\tcapture_ms\tfloor_code\tthreshold_code\tdisposition\traw_hex\n",
            (unsigned long)_session,(unsigned long)_rawNonce,(unsigned long)_startEpoch,(unsigned long)_startAt,
            (unsigned long)_rawStartedAt,(unsigned long)kDialHz,(unsigned long)kRawDurationMs);
        _rawHeaderWritten=len>0 && size_t(len)<kRawBatchCapacity && rawWrite(_rawBatch,size_t(len),true);
        if (!_rawHeaderWritten) _rawRequested=false;
    }
    RawBurst r;
    size_t used=0; unsigned taken=0, serialized=0;
    static constexpr char hex[]="0123456789abcdef";
    while (taken<kRawBatchRows && xQueueReceive(_rawQueue,&r,0)==pdTRUE) {
        ++taken;
        if (!_rawHeaderWritten) continue;
        const auto& c=r.capture;
        const char* decision=r.admission==RawAdmission::Queued?"queued":
                             r.admission==RawAdmission::Filtered?"filtered":"queue_full";
        const int len=snprintf(_rawBatch+used,kRawBatchCapacity-used,"%lu\t%lld\t%lld\t%u\t%u\t%s\t",
                 (unsigned long)c.block,(long long)c.first_ms,(long long)c.last_ms,c.floor,c.threshold,decision);
        if (len<=0 || size_t(len)+sizeof(c.raw)*2+1>=kRawBatchCapacity-used) continue;
        used+=len;
        for (auto v:c.raw) { _rawBatch[used++]=hex[v>>4]; _rawBatch[used++]=hex[v&15]; }
        _rawBatch[used++]='\n';
        ++serialized;
    }
    if (used && !rawWrite(_rawBatch,used,false)) {
        serialized=0;
        _rawRequested=false;
    }
    _rawWritten+=serialized;
    _rawSdDrops+=taken-serialized;
    if (_rawState!=RawState::Draining || uxQueueMessagesWaiting(_rawQueue)) return;
    const int len=snprintf(_rawBatch,kRawBatchCapacity,
        "# end ms=%lu raw_enqueued=%lu raw_written=%lu raw_queue_drops=%lu raw_sd_drops=%lu raw_queue_peak=%lu raw_push_max_us=%lu raw_rearm_max_us=%lu raw_poll_max_us=%lu\n",
        millis(),(unsigned long)_rawEnqueued.load(),(unsigned long)_rawWritten.load(),(unsigned long)_rawQueueDrops.load(),
        (unsigned long)_rawSdDrops.load(),(unsigned long)_rawQueuePeak.load(),(unsigned long)_rawPushMaxUs.load(),
        (unsigned long)_rawRearmMaxUs.load(),(unsigned long)_rawPollMaxUs.load());
    const bool footer=_rawHeaderWritten && len>0 && size_t(len)<kRawBatchCapacity && rawWrite(_rawBatch,size_t(len),false);
    if (!footer) ++_rawFooterFailures;
    ESP_LOGI(TAG,"RSSI diagnostic ended: %lu rows, %lu queue drops, %lu SD drops, footer=%s",
             (unsigned long)_rawWritten.load(),(unsigned long)_rawQueueDrops.load(),
             (unsigned long)_rawSdDrops.load(),footer?"yes":"no");
    _rawState=RawState::Idle;
}
void AdsbService::runLog() {
    uint32_t last=0;
    bool announced=false;
    do {
        LogRow r;
        char* batch=_logBuffer;
        size_t used=0; unsigned taken=0;
        const bool rawBusy=_rawState!=RawState::Idle;
        if (xQueueReceive(_logs,&r,pdMS_TO_TICKS(rawBusy?5:200))==pdTRUE) {
            do {
                char hex[29]{};
                static constexpr char digits[]="0123456789ABCDEF";
                for (unsigned j=0;j<r.length;++j) {
                    hex[2*j]=digits[r.word[j]>>4]; hex[2*j+1]=digits[r.word[j]&15];
                }
                const int len=snprintf(batch+used,kLogCapacity-used,"%lld,%lu,%06lX,%u,%u,%.1f,%d,%d,%s,%s\n",
                        (long long)r.ms,(unsigned long)r.block,(unsigned long)r.icao,
                        r.df,r.tc,-0.5*r.floor,r.score,r.rank,r.method?r.method:"",hex);
                if (len>0 && size_t(len)<kLogCapacity-used) { used+=len; ++taken; }
                else ++_logDrops;
            } while (taken<12 && xQueueReceive(_logs,&r,0)==pdTRUE);
            if (used && !maybeLog(batch,used,"csv")) _logDrops+=taken;
        }
        serviceRawLog();
        const uint32_t now=millis();
        bool finished=_stop && !_decodeRunning && !uxQueueMessagesWaiting(_logs) && _rawState==RawState::Idle;
        if (!announced || now-last>=5000 || finished) {
            char* diag=_logBuffer;
            const uint32_t loopAt=_loopAt.load(), phaseAt=_phaseAt.load();
            const auto phase=_phase.load();
            const int len=snprintf(diag,kLogCapacity,
                "ms=%lu start_epoch=%lu dial=%lu state=%u err=%x captures=%lu accepted=%lu filtered=%lu input_drops=%lu retry_drops=%lu sd_drops=%lu rearm_max_us=%lu poll_max_us=%lu internal=%u loop_gap_ms=%lu loop_max_ms=%lu phase=%u phase_ms=%lu display_max_ms=%lu ui_event_max_ms=%lu touch_max_ms=%lu touch_events=%lu button_events=%lu stops=%lu power_requests=%lu raw_state=%u raw_enqueued=%lu raw_written=%lu raw_queue_drops=%lu raw_sd_drops=%lu raw_queue_peak=%lu raw_push_max_us=%lu raw_rearm_max_us=%lu raw_poll_max_us=%lu raw_footer_fail=%lu\n",
                (unsigned long)now,(unsigned long)_startEpoch,(unsigned long)kDialHz,unsigned(_state.load()),int(_error),
                (unsigned long)_captured.load(),(unsigned long)_received.load(),(unsigned long)_filtered.load(),
                (unsigned long)_candidateDrops.load(),(unsigned long)_decoderDrops.load(),(unsigned long)_logDrops.load(),
                (unsigned long)_rearmMaxUs.load(),(unsigned long)_pollMaxUs.load(),0u,
                (unsigned long)(loopAt && int32_t(now-loopAt)>=0 ? now-loopAt : 0), (unsigned long)_maxLoopMs.load(),
                unsigned(phase),(unsigned long)(phaseAt && int32_t(now-phaseAt)>=0 ? now-phaseAt : 0),
                (unsigned long)_maxDisplayMs.load(),(unsigned long)_maxEventMs.load(),(unsigned long)_maxTouchMs.load(),
                (unsigned long)_touchEvents.load(),(unsigned long)_buttonEvents.load(),
                (unsigned long)_stopRequests.load(),(unsigned long)_powerRequests.load(),unsigned(_rawState.load()),
                (unsigned long)_rawEnqueued.load(),(unsigned long)_rawWritten.load(),(unsigned long)_rawQueueDrops.load(),
                (unsigned long)_rawSdDrops.load(),(unsigned long)_rawQueuePeak.load(),(unsigned long)_rawPushMaxUs.load(),
                (unsigned long)_rawRearmMaxUs.load(),(unsigned long)_rawPollMaxUs.load(),(unsigned long)_rawFooterFailures.load());
            if (len>0 && size_t(len)<kLogCapacity && _sdAvailable) {
                const bool saved=maybeLog(diag,size_t(len),"log");
                if (!announced && saved)
                    ESP_LOGI(TAG,"Session log written, SD stack minimum free=%u",
                             unsigned(uxTaskGetStackHighWaterMark(nullptr)));
                announced=saved;
            }
            last=now;
            if (finished) break;
        }
    } while (true);
}
// C driver hooks: private raw transport, invoked only by upstream RX commands.
extern "C" int radio_exchange(const uint8_t* tx,uint8_t* rx,size_t n) {
    if (!s_spi || s_resetFailed || !n || n>RADIO_SPI_BYTES) return RADIO_BAD_STATE;
    esp_rom_delay_us(2);
    const int64_t deadline=esp_timer_get_time()+20000;
    while (digitalRead(Pins::LORA_BUSY)) {
        if (esp_timer_get_time()>=deadline) return RADIO_TIMEOUT;
    }
    s_spi->beginTransaction(s_settings);
    digitalWrite(Pins::LORA_NSS,LOW);
    // Guard the only RF transport in this app against every SX1262 TX opcode.
    const bool reading=tx[0]!=0x83 && tx[0]!=0xd1 && tx[0]!=0xd2;
    if (reading) s_spi->transferBytes(tx,rx,n);
    digitalWrite(Pins::LORA_NSS,HIGH);
    s_spi->endTransaction();
    return reading?0:RADIO_BAD_STATE;
}
extern "C" void radio_reset_pin(bool high) {
    if (s_resetFailed) return;
    int request=high?1:0;
    s_resetRequest=request;
    const auto deadline=esp_timer_get_time()+2500000;
    while (s_resetRequest>=0 && esp_timer_get_time()<deadline) vTaskDelay(1);
    s_resetRequest.compare_exchange_strong(request,-2);
    if (s_resetRequest!=-1) s_resetFailed=true;
}
extern "C" uint32_t radio_clock_us() { return uint32_t(esp_timer_get_time()); }
extern "C" void radio_delay_us(unsigned us) { esp_rom_delay_us(us); }
extern "C" unsigned radio_tcxo() { return 6; } // SX1262 DIO3 / 3.0 V as used by Paper Mono
} // namespace MonoMesh
