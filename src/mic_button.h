#pragma once
#include <stdint.h>

namespace MonoMesh {

// A press belongs to the screen where it began. Once consumed, it cannot
// start another recording even if saving finishes before the button comes up.
class MicButton {
public:
    static constexpr uint32_t TalkMs = 3000;
    enum class Action { None, Next, Start, Stop };

    Action update(bool down, bool allowed, bool busy, uint32_t now, uint32_t holdMs) {
        if (down && !_down) {
            _down = true;
            _since = now;
            _phase = allowed && !busy ? Phase::Pending : Phase::Ignore;
            return allowed && busy ? Action::Stop : Action::None;
        }
        if (!_down) return Action::None;
        const uint32_t elapsed = now - _since;
        if (_phase == Phase::Pending && !allowed) _phase = Phase::Ignore;
        if (_phase == Phase::Started && elapsed > TalkMs) _phase = Phase::Talk;
        if (!down) {
            _down = false;
            const Phase phase = _phase;
            _phase = Phase::Ignore;
            if (phase == Phase::Talk) return Action::Stop;
            // A panel refresh can span the hold threshold and release.
            if (phase == Phase::Pending && elapsed <= TalkMs)
                return elapsed < holdMs ? Action::Next : Action::Start;
        } else if (_phase == Phase::Pending && elapsed >= holdMs) {
            _phase = Phase::Started;
            return Action::Start;
        }
        return Action::None;
    }

    bool pressed() const { return _down; }
    bool pushToTalk() const { return _phase == Phase::Talk; }

private:
    enum class Phase { Ignore, Pending, Started, Talk };
    Phase _phase = Phase::Ignore;
    bool _down = false;
    uint32_t _since = 0;
};

} // namespace MonoMesh
