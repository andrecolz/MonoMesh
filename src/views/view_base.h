#pragma once

#include <Arduino.h>
#include <M5Unified.h>
#include <cstddef>
#include <cstring>
#include "../touch_manager.h"
#include "../keyboard.h"
#include "../epd_driver.h"

namespace MonoMesh {

constexpr int DISPLAY_HEIGHT = 800;
constexpr int STATUS_BAR_HEIGHT = 44;
constexpr int NAV_BAR_HEIGHT = 70;
constexpr int NAV_BAR_TOP = DISPLAY_HEIGHT - NAV_BAR_HEIGHT;
constexpr int VIEW_HEADER_MARGIN = 4;
constexpr int VIEW_HEADER_HEIGHT = 32;
constexpr int VIEW_BODY_OFFSET = VIEW_HEADER_HEIGHT + 8;

inline int viewWidth() { return M5.Display.width(); }
inline bool landscape() { return viewWidth() > M5.Display.height(); }
int viewTop();
int viewBottom(); // exclusive
inline int viewBodyTop() { return viewTop() + VIEW_BODY_OFFSET; }
inline int viewHeight() { return viewBottom() - viewTop(); }

// Network texts (node names, status strings, message bodies, channel labels learned from peers) and
// the values recovered from config.json/NVS are untrusted byte sequences. The GLCD font of M5GFX
// maps every byte 0x00..0xFF to a glyph and shifts 0xB0..0xFF by one for CP437 compatibility, so
// byte 0xFF makes it read one glyph (5 bytes) past the 1280-byte font table; control bytes are
// silently skipped by the renderer but still make the layout math disagree with what is drawn.
// Copy at most cap-1 bytes of `src` into `out`, keeping printable ASCII and valid UTF-8 sequences,
// keeping '\n' (the chat bubble wrapper uses it as a line break), dropping '\r' and turning every
// other control/invalid byte into '?'. Always NUL-terminates (when cap > 0) and returns the length.
inline size_t sanitizeDisplayText(const char* src, char* out, size_t cap) {
    if (!out || cap == 0) return 0;
    if (!src) {
        out[0] = '\0';
        return 0;
    }
    const unsigned char* p = reinterpret_cast<const unsigned char*>(src);
    size_t n = 0;
    while (*p != 0) {
        const unsigned char c = *p;
        if (c == '\r') {
            ++p;
            continue;
        }
        if (c == '\n') {
            if (n + 1 >= cap) break;
            out[n++] = '\n';
            ++p;
            continue;
        }
        if (c < 0x20 || c == 0x7F) {
            if (n + 1 >= cap) break;
            out[n++] = '?';
            ++p;
            continue;
        }
        if (c < 0x80) {
            if (n + 1 >= cap) break;
            out[n++] = static_cast<char>(c);
            ++p;
            continue;
        }
        // UTF-8: only accept a well-formed sequence (the bytes before the NUL are always readable,
        // because a truncated sequence ends on the terminator itself).
        int extra = 0;
        if (c >= 0xC2 && c <= 0xDF) {
            extra = 1;
        } else if (c >= 0xE0 && c <= 0xEF) {
            extra = 2;
        } else if (c >= 0xF0 && c <= 0xF4) {
            extra = 3;
        }
        bool valid = extra != 0;
        for (int i = 1; valid && i <= extra; ++i) {
            if ((p[i] & 0xC0) != 0x80) valid = false;
        }
        // The only code point that still hits the M5GFX shift bug is U+00FF (encoded C3 BF): the
        // renderer maps it to glyph 256 and reads past the font table, so it becomes '?' too.
        if (valid && extra == 1 && c == 0xC3 && p[1] == 0xBF) valid = false;
        if (valid && n + static_cast<size_t>(extra) + 1 < cap) {
            for (int i = 0; i <= extra; ++i) out[n++] = static_cast<char>(p[i]);
            p += extra + 1;
        } else {
            if (n + 1 >= cap) break;
            out[n++] = '?';
            ++p;
        }
    }
    out[n] = '\0';
    return n;
}

// Shared background for the view header bars: 1-bit dot screen (black 1 px dots on white, 4 px
// diagonal pitch). Pure black/white is what the panel renders identically on the first frame after
// boot and after every 1-bit partial update: a mid-gray fill is pushed to an endpoint by those
// updates (and can show a different texture on the very first pass), so the bar looked glitched
// until a manual full refresh.
inline void headerBackground(lgfx::LGFXBase& gfx, int y, int h, int x = 0, int w = 480) {
    gfx.fillRect(x, y, w, h, TFT_WHITE);
    for (int row = 0; row < h; ++row) {
        for (int dx = (4 - (row & 3)) & 3; dx < w; dx += 4) {
            gfx.drawPixel(x + dx, y + row, TFT_BLACK);
        }
    }
}

inline void drawAppHeaderBackground(lgfx::LGFXBase& gfx, int top) {
    if (top == VIEW_HEADER_MARGIN) gfx.fillRect(0, 0, gfx.width(), VIEW_HEADER_MARGIN, TFT_BLACK);
    headerBackground(gfx, top, VIEW_HEADER_HEIGHT, 0, gfx.width());
    gfx.drawFastHLine(0, top, gfx.width(), TFT_BLACK);
    gfx.drawFastHLine(0, top + VIEW_HEADER_HEIGHT, gfx.width(), TFT_BLACK);
}

inline void drawPageNumber(lgfx::LGFXBase& gfx, size_t page, size_t total) {
    if (total <= 1) return;
    char text[32];
    snprintf(text, sizeof(text), "[%u/%u]", unsigned(page), unsigned(total));
    gfx.setTextSize(2);
    gfx.setTextColor(TFT_BLACK);
    gfx.setTextDatum(textdatum_t::middle_right);
    gfx.drawString(text, viewWidth() - 14, viewTop() + VIEW_HEADER_HEIGHT / 2);
}

// Retain the GLCD 12px cell for ASCII and use the same Unicode font as Note
// for multibyte characters. Caller supplies a single sanitized line.
constexpr int TEXT_CELL_WIDTH = 12;
inline void drawTextCells(M5GFX& g, const std::string& line, int x, int centerY) {
    auto font = g.getFont();
    g.setTextDatum(textdatum_t::middle_center);
    for (size_t i = 0; i < line.size();) {
        size_t end = i + 1;
        while (end < line.size() && (line[end] & 0xc0) == 0x80) ++end;
        char glyph[5] = {};
        memcpy(glyph, line.data() + i, std::min<size_t>(4, end - i));
        if (end > i + 1) {
            g.setFont(&fonts::efontJA_24);
            g.setTextSize(0.8f);
        }
        g.drawString(glyph, x + TEXT_CELL_WIDTH / 2, centerY);
        if (end > i + 1) {
            g.setFont(font);
            g.setTextSize(2);
        }
        x += TEXT_CELL_WIDTH;
        i = end;
    }
}

inline TouchEvent keyboardClick(int x, int y) {
    TouchEvent ev;
    ev.type = TouchEventType::Click;
    ev.x = ev.startX = x;
    ev.y = ev.startY = y;
    return ev;
}

class ViewBase {
protected:
    int _keyRow = -1;
    void markRow(M5GFX& gfx, int row, int y, int h, int x = 4) const {
        if (_keyRow == row) gfx.fillRoundRect(x, y + 3, 6, h - 6, 3, TFT_BLACK);
    }
    bool moveListCursor(Keyboard::Key key, int count, int top, int step, int height,
                        int pageSize, bool previous, bool next, int x = 4) {
        if (count > 0 && ((key.code == 81 && next && _keyRow >= count - 1) ||
                          (key.code == 82 && previous && _keyRow == 0))) {
            _keyRow = key.code == 81 ? 0 : pageSize - 1;
            return scrollPage(key.code == 81 ? 1 : -1);
        }
        const int old = _keyRow;
        if (!moveRow(key, count)) return false;
        if (old == _keyRow) return true;
        for (int row : {old, _keyRow}) {
            if (row < 0 || row >= count) continue;
            const int y = top + row * step;
            M5.Display.fillRect(x, y, 6, height, TFT_WHITE);
            markRow(M5.Display, row, y, height, x);
            EPDDriver::getInstance().flushRect(x, y, 6, height, false);
        }
        return true;
    }
    bool moveRow(Keyboard::Key key, int count) {
        if (count < 1) return false;
        int delta = key.code == 82 || (key.code == 43 && key.shift()) ? -1 :
                    key.code == 81 || key.code == 43 ? 1 : 0;
        if (!delta && key.code != 74 && key.code != 77) return false;
        if (key.code == 74) _keyRow = 0;
        else if (key.code == 77) _keyRow = count - 1;
        else _keyRow = std::max(0, std::min(count - 1, _keyRow + delta));
        return true;
    }
public:
    virtual ~ViewBase() = default;
    virtual void onEnter() {}
    // Called when the view is about to be replaced by another one: lets a view flush pending work
    // (e.g. the settings debounced save) before its screen disappears.
    virtual bool canExit() { return true; }
    virtual void onExit() {}
    virtual void draw(M5GFX& gfx) = 0;
    virtual bool handleTouch(const TouchEvent& ev) = 0;
    virtual void update() {}
    virtual void onKey(Keyboard::Key key) {
        if (key.code == 41) resetToRoot();
        if (hasModal()) return;
        if (key.code == 75 || key.code == 80 || key.code == 82) scrollPage(-1);
        if (key.code == 78 || key.code == 79 || key.code == 81) scrollPage(1);
    }
    virtual bool hasModal() const { return false; }
    // Pagination from the physical buttons: direction is -1 (page up / toward the start) or +1
    // (page down / toward the end). Views without pages simply return false.
    virtual bool scrollPage(int8_t direction) { (void)direction; return false; }
    // Tapping the tab of the view that is already on screen goes back to its root page (the chat
    // conversation list, the settings category list). Returns true when something changed.
    virtual bool resetToRoot() { return false; }
};

} // namespace MonoMesh
