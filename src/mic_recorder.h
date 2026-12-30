#pragma once

#include "mic_button.h"
#include <Arduino.h>
#include <atomic>
#include <string>
#include <vector>

namespace MonoMesh {

class MicRecorder {
public:
    static MicRecorder& getInstance() {
        static MicRecorder instance;
        return instance;
    }

    enum class State : uint8_t { Idle, Starting, Recording, Saving, NoCard, MicError, SdError, AudioDropped };

    State state() const { return _state.load(); }
    uint32_t recordedMs() const;
    bool busy() const { return _busy.load(); }
    uint32_t revision() const { return _revision.load(); }

    bool pushToTalk() const { return _button.pushToTalk(); }
    bool handleButton(bool pressed, bool recordingAllowed); // true for page forward
    void toggle();
    void requestStop();
    bool stopAndWait(uint32_t timeoutMs);
    void recover();

    bool list(std::vector<std::string>& names) const;
    bool remove(const std::string& name) const;

private:
    void start();
    static void run(void* context);
    State record();

    std::atomic<State> _state{State::Idle};
    std::atomic<bool> _stopRequested{false};
    std::atomic<uint32_t> _pcmBytes{0};
    std::atomic<uint32_t> _revision{0};
    std::atomic<bool> _busy{false};
    char _timestamp[sizeof("00-00 - 0000-00-00")] = {};
    MicButton _button;
};

} // namespace MonoMesh
