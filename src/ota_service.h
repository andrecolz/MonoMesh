#pragma once

#include <Arduino.h>
#include <esp_timer.h>
#include <memory>

namespace MonoMesh {

class OtaService {
public:
    enum class State : uint8_t { Idle, Checking, UpToDate, Available, Installing, PreparingRestart, Restarting, VerifyingBoot, Installed, Error };

    struct Status {
        State state = State::Idle;
        const char* message = "Check for updates";
        char version[18] = {};
        uint8_t progress = 0;
        uint32_t revision = 0;
    };

    static OtaService& getInstance();
    Status status();
    bool installing();
    void check();
    void install();
    void update();
    void beginBootVerification();
    void completeBootSetup(bool initialized);
    void checkBootHealth();
    bool bootVerificationPending() const { return _bootPending; }

private:
    OtaService();
    ~OtaService();

    struct StagedImage;
    struct Release {
        char version[18] = {};
        uint32_t size = 0;
        uint8_t digest[32] = {};
    };

    void start(State state);
    static void run(void* context);
    void checkRelease();
    const char* downloadRelease();
    void setStatus(State state, const char* message, uint8_t progress = 0);
    void finishBootVerification(bool healthy);
    void cancelInstall(const char* message);

    portMUX_TYPE _lock = portMUX_INITIALIZER_UNLOCKED;
    Status _status;
    Release _release;
    std::unique_ptr<StagedImage> _staged;
    uint32_t _prepareStartedAt = 0;

    esp_timer_handle_t _bootWatchdog = nullptr;
    bool _bootPending = false;
#if MONOMESH_HAS_LORA
    bool _bootNeedsRadio = false;
#endif
    bool _bootDisplayReady = false;
    uint32_t _bootChecksStartedAt = 0;
    uint32_t _bootHealthySince = 0;
    uint32_t _bootLastCheckAt = 0;
    uint8_t _bootHealthyLoops = 0;
};

} // namespace MonoMesh
