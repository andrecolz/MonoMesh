#pragma once
#include <Arduino.h>
#include <SPI.h>
#include <atomic>
#include <esp_timer.h>
#include <freertos/semphr.h>

// Passive ADS-B receiver. Views and MeshService only talk to it on the main loop.
// The sampler, decoder and SD writer have independent workers and bounded queues.
namespace MonoMesh {
enum class AdsbState : uint8_t { Idle, Starting, Listening, Stopping, Error };
enum class AdsbLoopPhase : uint8_t { Idle, Loop, Touch, Controls, UiEvent, Display };

struct AdsbAircraft {
    uint32_t icao, lastSeenMs, altitudeAtMs, motionAtMs, positionAtMs;
    char callsign[9];
    int altitudeFt, speedKt, trackDeg;
    double lat, lon;
    bool hasAltitude, hasMotion, hasPosition, onGround;
};
struct AdsbSnapshot {
    AdsbState state;
    bool sd, meshPaused;
    uint32_t count,captured,received,captureDrops,filtered,decoderDrops,logDrops;
    int error;
    AdsbAircraft aircraft[32];
    bool rawActive, rawDraining;
    uint32_t rawRemainingMs, rawWritten, rawDrops;
};

class AdsbService {
public:
    static AdsbService& getInstance();
    static constexpr int MemoryError = 0x2003;
    void begin();
    void end();
    void update();                    // run even when the view changes
    void snapshot(AdsbSnapshot& out);
    bool setRawCaptureEnabled(bool enabled); // explicit opt-in, maximum five minutes
    void loopPhase(AdsbLoopPhase phase); // lightweight main-thread timing; diagnostic worker reads it
    void noteInput(bool button);
    bool stopForPower();              // false: main loop must keep running to finish the handoff
    bool prepareSdUnmount(uint32_t timeoutMs);
private:
    AdsbService() = default;
    static void radioEntry(void*);
    static void decodeEntry(void*);
    static void logEntry(void*);
    static void poll(void*);
    static void acceptResult(const void*); // see C receiver bridge
    void runRadio();
    void runDecoder();
    void runLog();
    bool launch();
    bool stopWorkers();
    void resetState();
    void fail(int error);
    bool maybeLog(const char* body, size_t size, const char* extension);
    bool rawWrite(const char* body, size_t size, bool create);
    void serviceRawLog();
    enum class RawState : uint8_t { Idle, Active, Draining };

    std::atomic<bool> _wanted{false}, _stop{false}, _radioRunning{false}, _decodeRunning{false},
                      _logRunning{false}, _sdAvailable{false};
    std::atomic<AdsbState> _state{AdsbState::Idle};
    std::atomic<int> _error{0};
    std::atomic<uint32_t> _captured{0}, _received{0}, _candidateDrops{0}, _filtered{0},
        _decoderDrops{0}, _logDrops{0}, _rearmMaxUs{0}, _lastPollUs{0}, _pollMaxUs{0};
    std::atomic<AdsbLoopPhase> _phase{AdsbLoopPhase::Idle};
    std::atomic<uint32_t> _phaseAt{0}, _loopAt{0}, _maxLoopMs{0}, _maxDisplayMs{0},
        _maxEventMs{0}, _maxTouchMs{0}, _touchEvents{0}, _buttonEvents{0}, _stopRequests{0}, _powerRequests{0};
    uint32_t _startAt=0, _retryAt=0, _session=0, _startEpoch=0;
    std::atomic<RawState> _rawState{RawState::Idle};
    std::atomic<bool> _rawRequested{false};
    uint32_t _rawNonce=0, _rawStartedAt=0;
    // Large, opt-in buffers are in PSRAM, never internal heap needed by live RX/UI.
    StaticQueue_t _rawQueueStorage{};
    QueueHandle_t _rawQueue=nullptr;
    uint8_t* _rawQueueBytes=nullptr;
    char* _rawBatch=nullptr;
    char* _logBuffer=nullptr; // shared by sequential CSV and diagnostic writes
    bool _rawHeaderWritten=false; // logger owned while Active/Draining
    std::atomic<uint32_t> _rawWritten{0}, _rawEnqueued{0}, _rawQueueDrops{0}, _rawSdDrops{0},
        _rawPushMaxUs{0}, _rawRearmMaxUs{0}, _rawPollMaxUs{0}, _rawQueuePeak{0}, _rawFooterFailures{0};
    bool _lease=false, _launched=false, _startAgain=false;
    portMUX_TYPE _pollMux = portMUX_INITIALIZER_UNLOCKED;
    TaskHandle_t _pollTask=nullptr;
    QueueHandle_t _captures=nullptr, _logs=nullptr;
    SemaphoreHandle_t _sdGate=nullptr;
};
}
