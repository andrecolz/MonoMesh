#pragma once

#include <Arduino.h>
#include <M5Unified.h>

namespace MonoMesh {

// One rasterized clock glyph: 1 bit per pixel, one row per line, MSB first and every row padded to
// a byte. The bitmap's top-left corner is drawn at (pen + xOffset, baseline + yOffset), where the
// pen is the left end of the baseline (yOffset is negative above the baseline).
// The glyphs come from tools/gen_clock_font.py, rendered at the final pixel size: nothing is scaled
// by the GFX bitmap font engine, which is what made the first implementation look pixelated.
struct ClockGlyph {
    const uint8_t* bitmap;
    int16_t width;
    int16_t height;
    int16_t xOffset;
    int16_t yOffset;
};

// Big HH:MM clock face for the CLOCK and STANDBY+CLOCK power modes.
//
// Refresh policy: the digits that changed are pushed with a 1-bit partial refresh (no flash), and
// every FULL_CLEAN_EVERY partial updates a full quality refresh (4 gray levels) wipes the ghosting
// the differential waveform accumulates. The whole face always lives in the M5GFX canvas, so a
// partial flush only limits what the panel waveform touches - never what the canvas contains.
class ClockMode {
public:
    static ClockMode& getInstance() {
        static ClockMode instance;
        return instance;
    }

    // Complete face and full-quality refresh in the configured orientation. The optional alarm
    // banner is drawn above the digits and stays in place during minute updates.
    void drawFace(const char* banner = nullptr);

    // At a minute change, update the digits and check orientation when Auto is active.
    void maybeRefresh(const char* banner = nullptr);

    // Milliseconds to the next RTC minute boundary, capped at maxSliceMs, so the clock sleep slices
    // land on the minute change instead of polling it. Never returns 0.
    uint32_t msToNextMinute(int rtcSecond, uint32_t maxSliceMs) const;

    // Start a clock session with a clean refresh counter and the default Auto orientation.
    void reset() {
        _lastValid = false;
        _lastHour = -1;
        _lastMinute = -1;
        _partials = 0;
        _rotation = Rotation::Landscape180;
    }

    static constexpr uint8_t FULL_CLEAN_EVERY = 10;

private:
    ClockMode() = default;
    ~ClockMode() = default;

    enum class Rotation : uint8_t { Portrait, Landscape, Portrait180, Landscape180 };
    Rotation _rotation = Rotation::Landscape180;
    uint32_t _lastOrientationCheckMs = 0;
    bool _lastValid = false;
    int16_t _lastHour = -1;
    int16_t _lastMinute = -1;
    uint8_t _partials = 0;

    // One generated font (see clock_font_large.h / clock_font_small.h).
    struct Face {
        const ClockGlyph* digits; // 10 entries, index = digit value
        const ClockGlyph* colon;
        int digitHeight;
        int digitAdvance;
        int colonAdvance;
    };

    // Everything needed to draw/refresh the face at its current orientation.
    struct Layout {
        Face face;
        int centerX;
        int centerY;
        int x0;       // pen of the first hour digit
        int baseline;
    };

    Layout layoutFor(bool landscape) const;
    bool useAutoOrientation() const;
    Rotation sampleOrientation();
    void drawFace(Rotation rotation, int hour, int minute, bool valid, const char* banner);
    void drawTime(M5GFX& gfx, const Layout& l, int hour, int minute, bool valid,
                  bool hourChanged, bool minuteChanged);
    void refreshRegion(const Layout& l, bool hourChanged, bool minuteChanged);
};

} // namespace MonoMesh
