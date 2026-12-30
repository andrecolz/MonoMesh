#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace MonoMesh {

// One instance per take. Run on the SD writer task, outside the M5.Mic callback.
class MicDsp {
public:
    static constexpr unsigned SAMPLE_RATE = 16000;
    static constexpr size_t FRAME = SAMPLE_RATE / 250; // 4 ms of look-ahead

    // In-place. Input is a whole number of frames. The first call holds back
    // one frame, returned by finish() so the WAV keeps the original duration.
    size_t process(int16_t* pcm, size_t count) {
        size_t written = 0;
        for (size_t pos = 0; pos < count; pos += FRAME) {
            float peak = 0;
            for (size_t i = 0; i < FRAME; ++i) {
                // 45 Hz first-order high pass (bilinear transform at 16 kHz).
                // M5Unified already removes DC. Roll off handling rumble gently.
                const float input = pcm[pos + i];
                _filtered = 0.991241f * (input - _last) + 0.982482f * _filtered;
                _last = input;
                _frames[_next][i] = _filtered;
                peak = std::max(peak, std::fabs(_filtered));
            }

            // Fixed +6 dB for quiet material, no silence-seeking AGC.
            // Keep sample peaks below -1 dBFS, including filter overshoot.
            const float limit = peak > 14500.f ? 29000.f / peak : 2.f;
            if (_pending) {
                // Both endpoints of the ramp must be safe for the entire
                // buffered frame. Attenuate before the transient arrives,
                // then recover exponentially with a ~400 ms time constant.
                const float release = _gain + 0.01f * (2.f - _gain);
                render(pcm + written, std::min(release, std::min(_limit, limit)));
                written += FRAME;
            } else {
                _gain = limit;
            }
            _limit = limit;
            _next ^= 1;
            _pending = true;
        }
        return written;
    }

    size_t finish(int16_t* pcm) {
        if (!_pending) return 0;
        render(pcm, 0.f);
        _pending = false;
        return FRAME;
    }

private:
    void render(int16_t* pcm, float endGain) {
        const float step = (endGain - _gain) / (FRAME - 1);
        for (size_t i = 0; i < FRAME; ++i) {
            float sample = _frames[_next ^ 1][i] * (_gain + step * i);
            if (_first) sample *= float(i) / (FRAME - 1);
            pcm[i] = static_cast<int16_t>(sample + (sample < 0.f ? -0.5f : 0.5f));
        }
        _first = false;
        _gain = endGain;
    }

    float _frames[2][FRAME];
    unsigned _next = 0;
    float _last = 0, _filtered = 0, _gain = 0, _limit = 0;
    bool _first = true, _pending = false;
};

} // namespace MonoMesh
