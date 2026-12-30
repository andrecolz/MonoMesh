#pragma once

// Shared drawing/hit-testing primitives for the settings screen.
//
// WHY THIS FILE EXISTS
// The old settings tabs hardcoded every button rectangle twice (once in the draw path and once in
// the touch path), which is how the touch boxes ended up 14 px above the buttons (see the CANALE
// history in view_settings.cpp). Here the geometry lives in one place: a page describes its rows as
// a RowDef list, layoutRows() turns that into concrete rects, and both the draw and the touch code
// walk the same list. Fonts and touch targets are fixed the same way for every page:
//   * interactive labels are always text size 2 (the size the rest of the firmware uses),
//   * size 1 is only for secondary/read-only text,
//   * every tappable control is at least 44 px tall.

#include <Arduino.h>
#include <M5Unified.h>
#include "touch_manager.h"
#include "view_base.h"

namespace MonoMesh {
namespace SWSettings {

// ---------------------------------------------------------------- geometry
// CONTENT_X/W match the conversation list cards in view_chat (14 + 452 px): every list in the UI
// has the same box length.
constexpr int CONTENT_X = 14;
constexpr int CONTENT_W = 452;
constexpr int GAP = 6;
constexpr int ROW_H = 56;            // standard row (toggle / stepper / value / action)
constexpr int SLIDER_H = 72;         // slider and SD card rows
constexpr int ROOT_ROW_H = 64;       // category list rows (no subtitle: shorter than before)
constexpr int ROOT_GAP = 8;          // same spacing as the mesh node cards (80 + 8)
constexpr int CORNER = 6;
constexpr int MAX_ROWS = 12;

enum class RowKind : uint8_t {
    Value,    // label left, value + chevron right  (opens a select modal / keyboard)
    Info,     // read-only: light gray card, no chevron
    Toggle,   // label left, switch right
    Slider,   // label + value on top, draggable track below (SLIDER_H)
    Stepper,  // label left, [-] value [+] on the right
    Action,   // full-width button row
    SdCard    // label/value + usage bar, read-only (SLIDER_H)
};

struct RowDef {
    RowKind kind;
    const char* label;
};

struct RowRect {
    int y = 0;
    int h = ROW_H;
    int x = CONTENT_X;
    int w = CONTENT_W;
    void column(int index) {
        if (!landscape()) return;
        w = (viewWidth() - 2 * CONTENT_X - 16) / 2;
        x = CONTENT_X + index * (w + 16);
    }
};

inline int rowHeight(RowKind k) {
    switch (k) {
        case RowKind::Slider:
        case RowKind::SdCard: return SLIDER_H;
        default: return ROW_H;
    }
}

// Fills `out` with the on-screen rect of every row, in the order they are drawn.
inline int layoutRows(const RowDef* defs, int n, RowRect* out) {
    int y = viewBodyTop();
    for (int i = 0; i < n && i < MAX_ROWS; ++i) {
        if (landscape() && i == (n + 1) / 2) y = viewBodyTop();
        out[i].column(i >= (n + 1) / 2);
        out[i].y = y;
        out[i].h = rowHeight(defs[i].kind);
        y += out[i].h + GAP;
    }
    return n;
}

// Fill visible row rectangles by their original index, and return the total
// page count. Hidden rows have zero height for both drawing and hit testing.
inline int layoutPagedRows(const RowDef* defs, int n, int page, RowRect* out = nullptr) {
    int current = 0;
    const int top = viewBodyTop();
    int y = top;
    for (int i = 0; i < n; ++i) {
        const int h = rowHeight(defs[i].kind);
        // Keep the bottom bar and its dependent switch on the same page.
        const int groupHeight = i == n - 2 ? h + GAP + rowHeight(defs[i + 1].kind) : h;
        if (y + groupHeight > viewBottom()) {
            ++current;
            y = top;
        }
        if (out) {
            out[i].y = y;
            out[i].w = viewWidth() - 2 * CONTENT_X;
            out[i].h = current == page ? h : 0;
        }
        y += h + GAP;
    }
    return current + 1;
}

inline bool inRect(const TouchEvent& ev, int x, int y, int w, int h) {
    return ev.x >= x && ev.x < x + w && ev.y >= y && ev.y < y + h;
}

inline bool inRow(const TouchEvent& ev, const RowRect& r) {
    return inRect(ev, r.x, r.y, r.w, r.h);
}

// Slider track: the whole row is draggable, so the touch code maps x -> position.
constexpr int SLIDER_INSET = 18;
inline int sliderPosFromX(int x, int steps) {
    const int tx = CONTENT_X + SLIDER_INSET;
    const int tw = viewWidth() - 2 * CONTENT_X - 2 * SLIDER_INSET - 1; // same span the knob uses in sliderRow()
    int p = (int)(((x - tx) * (int64_t)steps + tw / 2) / tw);
    if (p < 0) p = 0;
    if (p > steps) p = steps;
    return p;
}

// Stepper controls (right-aligned: [-] [value] [+])
constexpr int STEPPER_BTN_W = 52;
constexpr int STEPPER_BTN_H = 44;
constexpr int STEPPER_VALUE_W = 140;
inline int stepperPlusX(const RowRect& r) { return r.x + r.w - 14 - STEPPER_BTN_W; }
inline int stepperValueX(const RowRect& r) { return stepperPlusX(r) - 6 - STEPPER_VALUE_W; }
inline int stepperMinusX(const RowRect& r) { return stepperValueX(r) - 6 - STEPPER_BTN_W; }
inline bool stepperHitMinus(const TouchEvent& ev, const RowRect& r) {
    return inRect(ev, stepperMinusX(r), r.y + (r.h - STEPPER_BTN_H) / 2, STEPPER_BTN_W, STEPPER_BTN_H);
}
inline bool stepperHitPlus(const TouchEvent& ev, const RowRect& r) {
    return inRect(ev, stepperPlusX(r), r.y + (r.h - STEPPER_BTN_H) / 2, STEPPER_BTN_W, STEPPER_BTN_H);
}

// ---------------------------------------------------------------- drawing
inline void card(lgfx::LGFXBase& g, int x, int y, int w, int h, uint16_t fill = TFT_WHITE) {
    g.drawRoundRect(x, y, w, h, CORNER, TFT_BLACK);
    g.fillRoundRect(x + 1, y + 1, w - 2, h - 2, CORNER - 1, fill);
}

inline void chevron(lgfx::LGFXBase& g, int cx, int cy, uint16_t color = TFT_BLACK) {
    // Three parallel strokes instead of two: a slightly bolder ">" as asked for the settings list.
    for (int i = 0; i < 3; ++i) {
        g.drawLine(cx - 3, cy - 8 + i, cx + 4, cy - i, color);
        g.drawLine(cx + 4, cy - i, cx - 3, cy + 8 - i, color);
    }
}

inline void switchControl(lgfx::LGFXBase& g, int x, int y, bool on, uint16_t fg = TFT_BLACK, uint16_t bg = TFT_WHITE) {
    const int w = 76, h = 34;
    if (on) {
        g.fillRoundRect(x, y, w, h, h / 2, fg);
        g.fillCircle(x + w - h / 2, y + h / 2, h / 2 - 6, bg);
    } else {
        g.drawRoundRect(x, y, w, h, h / 2, fg);
        g.fillRoundRect(x + 1, y + 1, w - 2, h - 2, h / 2 - 1, bg);
        g.fillCircle(x + h / 2, y + h / 2, h / 2 - 7, fg);
    }
}

inline void fitValue(lgfx::LGFXBase& g, const char* text, int space) {
    const int width = g.textWidth(text);
    if (width > space) g.setTextSize(std::max(1.f, 2.f * space / width));
}

// Read-only row: light gray so it is obvious that nothing happens on tap.
inline void infoRow(lgfx::LGFXBase& g, const RowRect& r, const char* label, const char* value) {
    card(g, r.x, r.y, r.w, r.h, TFT_LIGHTGRAY);
    g.setTextColor(TFT_BLACK, TFT_LIGHTGRAY);
    g.setTextDatum(textdatum_t::middle_left);
    g.setTextSize(2.f);
    g.drawString(label, r.x + 16, r.y + r.h / 2);
    g.setTextDatum(textdatum_t::middle_right);
    g.setTextSize(2.f);
    fitValue(g, value, r.w - 50 - g.textWidth(label));
    g.drawString(value, r.x + r.w - 16, r.y + r.h / 2);
}

inline void valueRow(M5GFX& g, const RowRect& r, const char* label, const char* value) {
    card(g, r.x, r.y, r.w, r.h);
    g.setTextColor(TFT_BLACK, TFT_WHITE);
    g.setTextDatum(textdatum_t::middle_left);
    g.setTextSize(2.f);
    g.drawString(label, r.x + 16, r.y + r.h / 2);
    g.setTextDatum(textdatum_t::middle_right);
    g.setTextSize(2.f);
    const int valueRight = r.x + r.w - 40;
    fitValue(g, value, r.w - 70 - g.textWidth(label));
    g.drawString(value, valueRight, r.y + r.h / 2);
    chevron(g, r.x + r.w - 22, r.y + r.h / 2);
}

inline void toggleRow(lgfx::LGFXBase& g, const RowRect& r, const char* label, bool on) {
    card(g, r.x, r.y, r.w, r.h);
    g.setTextColor(TFT_BLACK, TFT_WHITE);
    g.setTextDatum(textdatum_t::middle_left);
    g.setTextSize(2.f);
    fitValue(g, label, r.w - 118);
    g.drawString(label, r.x + 16, r.y + r.h / 2);
    switchControl(g, r.x + r.w - 16 - 76, r.y + (r.h - 34) / 2, on);
}

inline void sliderRow(M5GFX& g, const RowRect& r, const char* label, const char* valueText,
                      int pos, int steps, bool ticks) {
    card(g, r.x, r.y, r.w, r.h);
    g.setTextColor(TFT_BLACK, TFT_WHITE);
    g.setTextDatum(textdatum_t::middle_left);
    g.setTextSize(2.f);
    g.drawString(label, r.x + 16, r.y + 22);
    g.setTextDatum(textdatum_t::middle_right);
    g.drawString(valueText, r.x + r.w - 16, r.y + 22);

    const int tx = r.x + SLIDER_INSET;
    const int tw = r.w - 2 * SLIDER_INSET;
    const int ty = r.y + r.h - 26;
    const int th = 12;
    g.drawRoundRect(tx, ty, tw, th, 6, TFT_BLACK);
    g.fillRoundRect(tx + 1, ty + 1, tw - 2, th - 2, 5, TFT_WHITE);
    // Defensive clamp: a stored value outside 0..steps (hand-edited config.json) must not push the
    // knob past the track (the old code drew it off the card).
    if (steps < 1) steps = 1;
    if (pos < 0) pos = 0;
    if (pos > steps) pos = steps;
    const int knobX = tx + (int)((float)pos / (float)steps * (tw - 1));
    if (knobX > tx + 2) g.fillRect(tx + 2, ty + 2, knobX - tx - 2, th - 4, TFT_BLACK);
    if (ticks && steps > 1) {
        for (int i = 1; i < steps; ++i) {
            const int tickX = tx + (i * (tw - 1)) / steps;
            g.drawFastVLine(tickX, ty + 2, th - 4, TFT_BLACK);
        }
    }
    g.fillCircle(knobX, ty + th / 2, 13, TFT_BLACK);
    g.fillCircle(knobX, ty + th / 2, 10, TFT_WHITE);
    g.fillCircle(knobX, ty + th / 2, 5, TFT_BLACK);
}

inline void stepperRow(M5GFX& g, const RowRect& r, const char* label, const char* value,
                       bool canDown = true, bool canUp = true) {
    card(g, r.x, r.y, r.w, r.h);
    g.setTextColor(TFT_BLACK, TFT_WHITE);
    g.setTextDatum(textdatum_t::middle_left);
    g.setTextSize(2.f);
    fitValue(g, label, stepperMinusX(r) - r.x - 20);
    g.drawString(label, r.x + 16, r.y + r.h / 2);

    const int by = r.y + (r.h - STEPPER_BTN_H) / 2;
    const uint16_t arrowBg = TFT_LIGHTGRAY;
    // [-]
    g.drawRoundRect(stepperMinusX(r), by, STEPPER_BTN_W, STEPPER_BTN_H, 4, TFT_BLACK);
    g.fillRoundRect(stepperMinusX(r) + 1, by + 1, STEPPER_BTN_W - 2, STEPPER_BTN_H - 2, 3,
                    canDown ? arrowBg : TFT_WHITE);
    g.setTextColor(canDown ? TFT_BLACK : TFT_LIGHTGRAY, canDown ? arrowBg : TFT_WHITE);
    g.setTextDatum(textdatum_t::middle_center);
    g.setTextSize(3);
    g.drawString("-", stepperMinusX(r) + STEPPER_BTN_W / 2, by + STEPPER_BTN_H / 2);
    // [+]
    g.drawRoundRect(stepperPlusX(r), by, STEPPER_BTN_W, STEPPER_BTN_H, 4, TFT_BLACK);
    g.fillRoundRect(stepperPlusX(r) + 1, by + 1, STEPPER_BTN_W - 2, STEPPER_BTN_H - 2, 3,
                    canUp ? arrowBg : TFT_WHITE);
    g.setTextColor(canUp ? TFT_BLACK : TFT_LIGHTGRAY, canUp ? arrowBg : TFT_WHITE);
    g.drawString("+", stepperPlusX(r) + STEPPER_BTN_W / 2, by + STEPPER_BTN_H / 2);
    // value
    g.setTextColor(TFT_BLACK, TFT_WHITE);
    g.setTextDatum(textdatum_t::middle_center);
    g.setTextSize(2.f);
    g.drawString(value, stepperValueX(r) + STEPPER_VALUE_W / 2, r.y + r.h / 2);
}

inline void actionRow(M5GFX& g, const RowRect& r, const char* label) {
    card(g, r.x, r.y, r.w, r.h);
    g.setTextColor(TFT_BLACK, TFT_WHITE);
    g.setTextDatum(textdatum_t::middle_center);
    g.setTextSize(2.f);
    fitValue(g, label, r.w - 24);
    g.drawString(label, r.x + r.w / 2, r.y + r.h / 2);
}

inline void sdCardRow(M5GFX& g, const RowRect& r, const char* value, float fraction, bool mounted) {
    card(g, r.x, r.y, r.w, r.h);
    g.setTextColor(TFT_BLACK, TFT_WHITE);
    g.setTextDatum(textdatum_t::middle_left);
    g.setTextSize(2.f);
    g.drawString("SD card", r.x + 16, r.y + 22);
    g.setTextDatum(textdatum_t::middle_right);
    g.drawString(value, r.x + r.w - 16, r.y + 22);

    const int bx = r.x + 16;
    const int bw = r.w - 32;
    const int by = r.y + r.h - 26;
    const int bh = 14;
    g.drawRect(bx, by, bw, bh, TFT_BLACK);
    if (mounted) {
        if (fraction < 0.0f) fraction = 0.0f;
        if (fraction > 1.0f) fraction = 1.0f;
        const int fillW = (int)(fraction * (bw - 2));
        if (fillW > 0) g.fillRect(bx + 1, by + 1, fillW, bh - 2, TFT_BLACK);
    }
}

// ---------------------------------------------------------------- header
// No back button: the settings page is left with a left-to-right swipe (and BtnA). The gear that
// used to sit on the right cluttered the bar without adding anything.
// Gray bar (black dot screen, black text) like every other view header.
inline void header(lgfx::LGFXBase& g, const char* title) {
    const int top = viewTop();
    drawAppHeaderBackground(g, top);
    g.setTextColor(TFT_BLACK);
    g.setTextDatum(textdatum_t::middle_left);
    g.setTextSize(2);
    // Header text: 4 px inside the card edge (CONTENT_X), so it lines up with the card content and
    // not with the 1 px border.
    g.drawString(title, CONTENT_X + 4, top + VIEW_HEADER_HEIGHT / 2);
}

// ---------------------------------------------------------------- category icons
enum class RootIcon : uint8_t { System = 0, Radio, Channels, Node, Mesh, Clock, Storage };

inline void rootIcon(M5GFX& g, RootIcon kind, int cx, int cy, uint16_t color, uint16_t bg) {
    switch (kind) {
        case RootIcon::System: { // two sliders
            g.drawFastHLine(cx - 14, cy - 7, 28, color);
            g.drawFastHLine(cx - 14, cy + 7, 28, color);
            g.fillCircle(cx - 6, cy - 7, 5, color);
            g.fillCircle(cx + 7, cy + 7, 5, color);
            break;
        }
        case RootIcon::Radio: { // antenna with waves
            g.fillTriangle(cx, cy + 2, cx - 10, cy - 12, cx + 10, cy - 12, color);
            g.fillRect(cx - 2, cy - 10, 4, 20, color);
            g.drawCircle(cx, cy + 10, 3, color);
            g.drawCircle(cx, cy + 10, 7, color);
            break;
        }
        case RootIcon::Channels: { // key
            g.drawCircle(cx - 7, cy - 6, 7, color);
            g.fillCircle(cx - 7, cy - 6, 3, bg);
            g.drawCircle(cx - 7, cy - 6, 7, color);
            g.drawLine(cx - 2, cy - 1, cx + 12, cy + 13, color);
            g.drawLine(cx - 1, cy - 2, cx + 13, cy + 12, color);
            g.drawLine(cx + 6, cy + 6, cx + 11, cy + 11, color);
            g.drawLine(cx + 9, cy + 3, cx + 14, cy + 8, color);
            break;
        }
        case RootIcon::Node: { // person
            g.drawCircle(cx, cy - 6, 7, color);
            g.drawCircle(cx, cy - 6, 6, color);
            for (int i = 0; i < 2; ++i) {
                g.drawLine(cx - 13, cy + 14 + i, cx - 8, cy + 2 + i, color);
                g.drawLine(cx + 13, cy + 14 + i, cx + 8, cy + 2 + i, color);
                g.drawLine(cx - 8, cy + 3 + i, cx + 8, cy + 3 + i, color);
            }
            break;
        }
        case RootIcon::Mesh: { // three linked nodes
            g.drawLine(cx, cy - 9, cx - 11, cy + 9, color);
            g.drawLine(cx + 1, cy - 9, cx - 10, cy + 9, color);
            g.drawLine(cx, cy - 9, cx + 11, cy + 9, color);
            g.drawLine(cx - 1, cy - 9, cx + 10, cy + 9, color);
            g.drawLine(cx - 11, cy + 9, cx + 11, cy + 9, color);
            g.fillCircle(cx, cy - 9, 4, color);
            g.fillCircle(cx - 11, cy + 9, 4, color);
            g.fillCircle(cx + 11, cy + 9, 4, color);
            break;
        }
        case RootIcon::Clock: { // clock face
            g.drawCircle(cx, cy, 13, color);
            g.drawCircle(cx, cy, 12, color);
            g.fillRect(cx - 2, cy - 8, 4, 10, color);
            g.fillRect(cx - 1, cy - 1, 9, 4, color);
            break;
        }
        case RootIcon::Storage: { // SD card
            g.drawRoundRect(cx - 10, cy - 13, 20, 26, 3, color);
            g.drawRoundRect(cx - 9, cy - 12, 18, 24, 2, color);
            g.fillRect(cx - 8, cy - 13, 16, 8, bg);
            g.fillRect(cx - 6, cy - 12, 2, 6, color);
            g.fillRect(cx - 2, cy - 12, 2, 6, color);
            g.fillRect(cx + 2, cy - 12, 2, 6, color);
            g.fillRect(cx - 6, cy + 1, 12, 9, color);
            break;
        }
    }
}

// ---------------------------------------------------------------- modals
// Confirmation dialog.
inline int CONFIRM_X() { return viewWidth() / 2 - 200; }
inline int CONFIRM_Y() { return landscape() ? 115 : 250; }
constexpr int CONFIRM_W = 400;
constexpr int CONFIRM_H = 250;
constexpr int MODAL_BTN_H = 56;
inline int modalCancelX() { return CONFIRM_X() + 18; }
inline int modalOkX() { return CONFIRM_X() + CONFIRM_W - 18 - 170; }
inline int modalBtnY() { return CONFIRM_Y() + CONFIRM_H - 18 - MODAL_BTN_H; }
constexpr int MODAL_BTN_W = 170;

inline void modalCard(M5GFX& g, int x, int y, int w, int h, const char* title) {
    g.fillRoundRect(x, y, w, h, 8, TFT_WHITE);
    g.drawRoundRect(x, y, w, h, 8, TFT_BLACK);
    g.drawRoundRect(x + 1, y + 1, w - 2, h - 2, 7, TFT_BLACK);
    g.fillRect(x + 2, y + 2, w - 4, 38, TFT_LIGHTGRAY);
    g.drawFastHLine(x + 2, y + 40, w - 4, TFT_BLACK);
    g.setTextColor(TFT_BLACK, TFT_LIGHTGRAY);
    g.setTextDatum(textdatum_t::middle_center);
    g.setTextSize(2);
    g.drawString(title, x + w / 2, y + 21);
}

inline void confirmModal(M5GFX& g, const char* title, const char* message) {
    modalCard(g, CONFIRM_X(), CONFIRM_Y(), CONFIRM_W, CONFIRM_H, title);
    g.setTextColor(TFT_BLACK, TFT_WHITE);
    g.setTextDatum(textdatum_t::middle_center);
    g.setTextSize(2);
    // Draw the message line by line (max two lines): no dependency on the library's newline handling.
    const char* nl = message ? strchr(message, '\n') : nullptr;
    if (nl) {
        char line1[64];
        size_t len = (size_t)(nl - message);
        if (len >= sizeof(line1)) len = sizeof(line1) - 1;
        memcpy(line1, message, len);
        line1[len] = '\0';
        g.drawString(line1, CONFIRM_X() + CONFIRM_W / 2, CONFIRM_Y() + 84);
        g.drawString(nl + 1, CONFIRM_X() + CONFIRM_W / 2, CONFIRM_Y() + 116);
    } else {
        g.drawString(message, CONFIRM_X() + CONFIRM_W / 2, CONFIRM_Y() + 96);
    }
    // Cancel
    const int by = modalBtnY();
    g.drawRoundRect(modalCancelX(), by, MODAL_BTN_W, MODAL_BTN_H, 6, TFT_BLACK);
    g.fillRoundRect(modalCancelX() + 1, by + 1, MODAL_BTN_W - 2, MODAL_BTN_H - 2, 5, TFT_LIGHTGRAY);
    g.setTextColor(TFT_BLACK, TFT_LIGHTGRAY);
    g.drawString("CANCEL", modalCancelX() + MODAL_BTN_W / 2, by + MODAL_BTN_H / 2);
    // Confirm
    g.drawRoundRect(modalOkX(), by, MODAL_BTN_W, MODAL_BTN_H, 6, TFT_BLACK);
    g.fillRoundRect(modalOkX() + 1, by + 1, MODAL_BTN_W - 2, MODAL_BTN_H - 2, 5, TFT_BLACK);
    g.setTextColor(TFT_WHITE, TFT_BLACK);
    g.drawString("CONFIRM", modalOkX() + MODAL_BTN_W / 2, by + MODAL_BTN_H / 2);
}

// Selection list ("phone style" picker). Height depends on the number of options.
inline int SEL_X() { return viewWidth() / 2 - 210; }
inline int SEL_TOP() { return landscape() ? 12 : 150; }
constexpr int SEL_W = 420;
inline int SEL_ROW_H() { return landscape() ? 49 : 52; }
constexpr int SEL_HEAD_H = 44;
inline int selHeight(int n) { return SEL_HEAD_H + n * SEL_ROW_H() + 12; }
inline int selRowY(int i) { return SEL_TOP() + SEL_HEAD_H + i * SEL_ROW_H(); }

inline void selectModal(M5GFX& g, const char* title, const char* const* labels, int count, int selected) {
    const int h = selHeight(count);
    modalCard(g, SEL_X(), SEL_TOP(), SEL_W, h, title);
    for (int i = 0; i < count; ++i) {
        const int ry = selRowY(i);
        const bool on = (selected >= 0 && i == selected);
        g.drawRoundRect(SEL_X() + 12, ry + 2, SEL_W - 24, SEL_ROW_H() - 4, 5, TFT_BLACK);
        g.fillRoundRect(SEL_X() + 13, ry + 3, SEL_W - 26, SEL_ROW_H() - 6, 4, on ? TFT_BLACK : TFT_WHITE);
        g.setTextColor(on ? TFT_WHITE : TFT_BLACK, on ? TFT_BLACK : TFT_WHITE);
        g.setTextDatum(textdatum_t::middle_left);
        g.setTextSize(2);
        g.drawString(labels[i], SEL_X() + 32, ry + SEL_ROW_H() / 2);
        if (on) {
            // check mark
            const int cx = SEL_X() + SEL_W - 40;
            const int cy = ry + SEL_ROW_H() / 2;
            g.drawLine(cx - 7, cy, cx - 2, cy + 6, TFT_WHITE);
            g.drawLine(cx - 7, cy + 1, cx - 2, cy + 7, TFT_WHITE);
            g.drawLine(cx - 2, cy + 6, cx + 8, cy - 7, TFT_WHITE);
            g.drawLine(cx - 2, cy + 7, cx + 8, cy - 6, TFT_WHITE);
        }
    }
}

inline void clipSelection(int old, int selected) {
    const int first = old < 0 ? selected : std::min(old, selected);
    M5.Display.setClipRect(SEL_X() + 12, selRowY(first), SEL_W - 24,
                           (std::max(old, selected) - first + 1) * SEL_ROW_H());
}

inline void flushSelection(int old, int selected) {
    const int first = old < 0 ? selected : std::min(old, selected);
    const int last = std::max(old, selected);
    EPDDriver::getInstance().flushRect(SEL_X() + 12, selRowY(first), SEL_W - 24,
                                       (last - first + 1) * SEL_ROW_H(), false);
}

inline int selectModalHit(const TouchEvent& ev, int count) {
    if (!inRect(ev, SEL_X(), SEL_TOP(), SEL_W, selHeight(count))) return -1;
    for (int i = 0; i < count; ++i) {
        if (inRect(ev, SEL_X() + 12, selRowY(i) + 2, SEL_W - 24, SEL_ROW_H() - 4)) return i;
    }
    return -1;
}

inline bool confirmHitCancel(const TouchEvent& ev) {
    return inRect(ev, modalCancelX(), modalBtnY(), MODAL_BTN_W, MODAL_BTN_H);
}
inline bool confirmHitOk(const TouchEvent& ev) {
    return inRect(ev, modalOkX(), modalBtnY(), MODAL_BTN_W, MODAL_BTN_H);
}
inline bool inConfirmCard(const TouchEvent& ev) {
    return inRect(ev, CONFIRM_X(), CONFIRM_Y(), CONFIRM_W, CONFIRM_H);
}

// ---------------------------------------------------------------- pickers
inline int daysInMonth(int year, int month) {
    static const int d[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1) month = 1;
    if (month > 12) month = 12;
    if (month == 2) {
        const bool leap = ((year % 4 == 0) && (year % 100 != 0)) || (year % 400 == 0);
        return leap ? 29 : 28;
    }
    return d[month - 1];
}

// Time picker (HH:MM with up/down arrows and Cancel/OK). Geometry and drawing live here so the
// settings page and the alarm editor show the exact same control; the caller owns the values and
// the arrow auto-repeat timing.
namespace TimePicker {
inline int X() { return 40 + (viewWidth() - 480) / 2; }
inline int Y() { return M5.Display.height() / 2 - 230; }
constexpr int W = 400;
constexpr int H = 460;
constexpr int ARROW_W = 80;
constexpr int ARROW_H = 56;
inline int UP_Y() { return Y() + 56; }
inline int DOWN_Y() { return Y() + 268; }
inline int DIGITS_CY() { return Y() + 190; }
inline int HOUR_CX() { return 195 + (viewWidth() - 480) / 2; }
inline int MIN_CX() { return 285 + (viewWidth() - 480) / 2; }
inline int DIGITS_X() { return X() + 80; }
inline int DIGITS_Y() { return DIGITS_CY() - 30; }
constexpr int DIGITS_W = W - 160;
constexpr int DIGITS_H = 60;
inline int BTN_Y() { return Y() + H - 18 - MODAL_BTN_H; }
constexpr int BTN_W = 170;
inline int OK_X() { return X() + W - 18 - BTN_W; }

inline void drawDigits(M5GFX& g, int hour, int minute) {
    g.fillRect(DIGITS_X(), DIGITS_Y(), DIGITS_W, DIGITS_H, TFT_WHITE);
    g.setTextColor(TFT_BLACK, TFT_WHITE);
    g.setTextDatum(textdatum_t::middle_center);
    g.setTextSize(5);
    char buf[8];
    snprintf(buf, sizeof(buf), "%02d:%02d", hour, minute);
    g.drawString(buf, X() + W / 2, DIGITS_CY());
}

inline void draw(M5GFX& g, int hour, int minute, bool digitsOnly = false) {
    if (!digitsOnly) {
        modalCard(g, X(), Y(), W, H, "SET TIME");
        const int centers[2] = {HOUR_CX(), MIN_CX()};
        for (int i = 0; i < 2; ++i) {
            for (int up = 0; up < 2; ++up) {
                const int by = up ? UP_Y() : DOWN_Y();
                const int bx = centers[i] - ARROW_W / 2;
                g.drawRoundRect(bx, by, ARROW_W, ARROW_H, 5, TFT_BLACK);
                g.fillRoundRect(bx + 1, by + 1, ARROW_W - 2, ARROW_H - 2, 4, TFT_LIGHTGRAY);
                const int cx = centers[i];
                const int cy = by + ARROW_H / 2;
                if (up) {
                    g.fillTriangle(cx - 14, cy + 8, cx + 14, cy + 8, cx, cy - 10, TFT_BLACK);
                } else {
                    g.fillTriangle(cx - 14, cy - 8, cx + 14, cy - 8, cx, cy + 10, TFT_BLACK);
                }
            }
        }
        g.drawRoundRect(X() + 18, BTN_Y(), BTN_W, MODAL_BTN_H, 6, TFT_BLACK);
        g.fillRoundRect(X() + 19, BTN_Y() + 1, BTN_W - 2, MODAL_BTN_H - 2, 5, TFT_LIGHTGRAY);
        g.setTextColor(TFT_BLACK, TFT_LIGHTGRAY);
        g.setTextDatum(textdatum_t::middle_center);
        g.setTextSize(2);
        g.drawString("CANCEL", X() + 18 + BTN_W / 2, BTN_Y() + MODAL_BTN_H / 2);
        g.drawRoundRect(OK_X(), BTN_Y(), BTN_W, MODAL_BTN_H, 6, TFT_BLACK);
        g.fillRoundRect(OK_X() + 1, BTN_Y() + 1, BTN_W - 2, MODAL_BTN_H - 2, 5, TFT_BLACK);
        g.setTextColor(TFT_WHITE, TFT_BLACK);
        g.drawString("OK", OK_X() + BTN_W / 2, BTN_Y() + MODAL_BTN_H / 2);
    }
    drawDigits(g, hour, minute);
}

// Arrow hit: 0 = none, 1 = hour+, 2 = hour-, 3 = minute+, 4 = minute-.
inline int arrowHit(const TouchEvent& ev) {
    const int centers[2] = {HOUR_CX(), MIN_CX()};
    for (int i = 0; i < 2; ++i) {
        const int bx = centers[i] - ARROW_W / 2;
        if (inRect(ev, bx, UP_Y(), ARROW_W, ARROW_H)) return 1 + i * 2;
        if (inRect(ev, bx, DOWN_Y(), ARROW_W, ARROW_H)) return 2 + i * 2;
    }
    return 0;
}

inline bool hitCancel(const TouchEvent& ev) { return inRect(ev, X() + 18, BTN_Y(), BTN_W, MODAL_BTN_H); }
inline bool hitOk(const TouchEvent& ev) { return inRect(ev, OK_X(), BTN_Y(), BTN_W, MODAL_BTN_H); }

inline bool step(int& hour, int& minute, int button) {
    switch (button) {
        case 1: hour = (hour + 1) % 24; break;
        case 2: hour = (hour + 23) % 24; break;
        case 3: minute = (minute + 1) % 60; break;
        case 4: minute = (minute + 59) % 60; break;
        default: return false;
    }
    return true;
}
} // namespace TimePicker

// Date picker (DD/MM/YYYY), same card/arrow language as the time picker.
namespace DatePicker {
inline int X() { return 30 + (viewWidth() - 480) / 2; }
inline int Y() { return M5.Display.height() / 2 - 230; }
constexpr int W = 420;
constexpr int H = 460;
inline int DD_CX() { return 105 + (viewWidth() - 480) / 2; }
inline int MM_CX() { return 240 + (viewWidth() - 480) / 2; }
inline int YY_CX() { return 375 + (viewWidth() - 480) / 2; }
inline int DIGITS_CY() { return Y() + 190; }
inline int DIGITS_X() { return X() + 12; }
inline int DIGITS_Y() { return DIGITS_CY() - 28; }
constexpr int DIGITS_W = W - 24;
constexpr int DIGITS_H = 56;
inline int BTN_Y() { return TimePicker::BTN_Y(); }
constexpr int BTN_W = TimePicker::BTN_W;
inline int OK_X() { return X() + W - 18 - BTN_W; }

inline void drawDigits(M5GFX& g, int year, int month, int day) {
    g.fillRect(DIGITS_X(), DIGITS_Y(), DIGITS_W, DIGITS_H, TFT_WHITE);
    g.setTextColor(TFT_BLACK, TFT_WHITE);
    g.setTextDatum(textdatum_t::middle_center);
    g.setTextSize(4);
    char d[4], m[4], y[8];
    snprintf(d, sizeof(d), "%02d", day);
    snprintf(m, sizeof(m), "%02d", month);
    snprintf(y, sizeof(y), "%04d", year);
    g.drawString(d, DD_CX(), DIGITS_CY());
    g.drawString(m, MM_CX(), DIGITS_CY());
    g.drawString(y, YY_CX(), DIGITS_CY());
}

inline void draw(M5GFX& g, int year, int month, int day, bool digitsOnly = false) {
    if (!digitsOnly) {
        modalCard(g, X(), Y(), W, H, "SET DATE");
        const int centers[3] = {DD_CX(), MM_CX(), YY_CX()};
        const int widths[3] = {100, 100, 130};
        for (int i = 0; i < 3; ++i) {
            for (int up = 0; up < 2; ++up) {
                const int by = up ? TimePicker::UP_Y() : TimePicker::DOWN_Y();
                const int bx = centers[i] - widths[i] / 2;
                g.drawRoundRect(bx, by, widths[i], TimePicker::ARROW_H, 5, TFT_BLACK);
                g.fillRoundRect(bx + 1, by + 1, widths[i] - 2, TimePicker::ARROW_H - 2, 4, TFT_LIGHTGRAY);
                const int cx = centers[i];
                const int cy = by + TimePicker::ARROW_H / 2;
                if (up) {
                    g.fillTriangle(cx - 14, cy + 8, cx + 14, cy + 8, cx, cy - 10, TFT_BLACK);
                } else {
                    g.fillTriangle(cx - 14, cy - 8, cx + 14, cy - 8, cx, cy + 10, TFT_BLACK);
                }
            }
        }
        g.drawRoundRect(X() + 18, BTN_Y(), BTN_W, MODAL_BTN_H, 6, TFT_BLACK);
        g.fillRoundRect(X() + 19, BTN_Y() + 1, BTN_W - 2, MODAL_BTN_H - 2, 5, TFT_LIGHTGRAY);
        g.setTextColor(TFT_BLACK, TFT_LIGHTGRAY);
        g.setTextDatum(textdatum_t::middle_center);
        g.setTextSize(2);
        g.drawString("CANCEL", X() + 18 + BTN_W / 2, BTN_Y() + MODAL_BTN_H / 2);
        g.drawRoundRect(OK_X(), BTN_Y(), BTN_W, MODAL_BTN_H, 6, TFT_BLACK);
        g.fillRoundRect(OK_X() + 1, BTN_Y() + 1, BTN_W - 2, MODAL_BTN_H - 2, 5, TFT_BLACK);
        g.setTextColor(TFT_WHITE, TFT_BLACK);
        g.drawString("OK", OK_X() + BTN_W / 2, BTN_Y() + MODAL_BTN_H / 2);
    }
    drawDigits(g, year, month, day);
}

// Arrow hit: 0 = none, 1 = day+, 2 = day-, 3 = month+, 4 = month-, 5 = year+, 6 = year-.
inline int arrowHit(const TouchEvent& ev) {
    const int centers[3] = {DD_CX(), MM_CX(), YY_CX()};
    const int widths[3] = {100, 100, 130};
    for (int i = 0; i < 3; ++i) {
        const int bx = centers[i] - widths[i] / 2;
        if (inRect(ev, bx, TimePicker::UP_Y(), widths[i], TimePicker::ARROW_H)) return 1 + i * 2;
        if (inRect(ev, bx, TimePicker::DOWN_Y(), widths[i], TimePicker::ARROW_H)) return 2 + i * 2;
    }
    return 0;
}

inline bool hitCancel(const TouchEvent& ev) { return inRect(ev, X() + 18, BTN_Y(), BTN_W, MODAL_BTN_H); }
inline bool hitOk(const TouchEvent& ev) { return inRect(ev, OK_X(), BTN_Y(), BTN_W, MODAL_BTN_H); }

inline bool step(int& year, int& month, int& day, int button) {
    const int dim = daysInMonth(year, month);
    switch (button) {
        case 1: day = (day % dim) + 1; break;
        case 2: day = (day <= 1) ? dim : day - 1; break;
        case 3: month = (month % 12) + 1; break;
        case 4: month = (month <= 1) ? 12 : month - 1; break;
        case 5: if (year < 2099) ++year; break;
        case 6: if (year > 2023) --year; break;
        default: return false;
    }
    const int dimAfter = daysInMonth(year, month);
    if (day > dimAfter) day = dimAfter;
    return true;
}
} // namespace DatePicker

} // namespace SWSettings
} // namespace MonoMesh
