#include "view_adsb.h"
#include "settings_widgets.h"
#include "../ui_engine.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <esp_log.h>

namespace MonoMesh {
namespace {
using namespace SWSettings;

constexpr int STATUS_H = 186;
constexpr int STATUS_STRIP_Y = 8;
constexpr int STATUS_STRIP_H = 48;
constexpr int COUNTER_STRIP_Y = 59;
constexpr int COUNTER_STRIP_H = 46;
constexpr int ROW_STEP = 65;
constexpr int ROW_H_ADSB = 60;
constexpr int FOOTER_H = 49;
constexpr int BUTTON_H = 44;
constexpr int PAGE_BUTTON_W = 80;
constexpr int ACTION_BUTTON_W = 101;
constexpr int ACTION_BUTTON_H = 52;
int content_right() { return CONTENT_X + (viewWidth() - 2 * CONTENT_X); }
int action_x() { return content_right() - 8 - ACTION_BUTTON_W; }
constexpr int EXIT_Y = 7;
constexpr int REFRESH_Y = 64;
constexpr int TEXT_X = CONTENT_X + 12;
int text_w() { return action_x() - TEXT_X - 6; }
constexpr int RAW_Y = 127;
constexpr int RAW_H = 51;
constexpr int RAW_BUTTON_W = 143;
int raw_x() { return content_right() - 8 - RAW_BUTTON_W; }
int raw_text_w() { return raw_x() - TEXT_X - 6; }
constexpr uint32_t RAW_TIME_BUCKET_MS = 15000;
constexpr uint32_t SAMPLE_MS = 1000;
constexpr uint32_t AUTO_PAINT_MS = 1800;
constexpr uint32_t MANUAL_PAINT_MS = 160;
constexpr uint32_t TRACK_MAX_AGE_MS = 90000;
constexpr uint32_t FIELD_MAX_AGE_MS = 60000;

int listY() { return viewBodyTop() + STATUS_H + 7; }
int pageY() { return viewBottom() - FOOTER_H; }
int pageRows() { return std::max(1, (pageY() - listY()) / ROW_STEP); }
bool canRetry(AdsbState state) { return state == AdsbState::Idle || state == AdsbState::Error; }

void textLeft(M5GFX& gfx, const char* text, int x, int y, float size, int maxWidth) {
    gfx.setTextSize(size);
    if (gfx.textWidth(text) > maxWidth) gfx.setTextSize(1);
    gfx.setTextDatum(textdatum_t::middle_left);
    gfx.drawString(text, x, y);
}

void button(M5GFX& gfx, int x, int y, int w, int h, const char* label) {
    gfx.drawRoundRect(x, y, w, h, CORNER, TFT_BLACK);
    gfx.setTextSize(2);
    gfx.setTextDatum(textdatum_t::middle_center);
    gfx.drawString(label, x + w / 2, y + h / 2);
}

bool different(const char* lhs, const char* rhs) { return std::strcmp(lhs, rhs) != 0; }

void pushStrip(int x, int y, int w, int h, const char* name) {
    const uint32_t start = millis();
    // Never let routine ADS-B redraws trigger the driver's synchronous full-screen anti-ghost pass.
    EPDDriver::getInstance().flushRect(x, y, w, h, false);
    const uint32_t elapsed = millis() - start;
    static uint32_t lastWarn = 0;
    if (elapsed >= 80 && (!lastWarn || millis() - lastWarn >= 5000)) {
        lastWarn = millis();
        ESP_LOGW("ADSB-UI", "Slow %s refresh: %u ms (%d px high)", name, unsigned(elapsed), h);
    }
}

bool shownPosition(const AdsbAircraft& a, uint32_t now) {
    return a.hasPosition && now - a.positionAtMs <= FIELD_MAX_AGE_MS &&
           std::isfinite(a.lat) && std::isfinite(a.lon) &&
           a.lat >= -90 && a.lat <= 90 && a.lon >= -180 && a.lon <= 180;
}
}

void ViewAdsb::onEnter() {
    _page = _nextRow = 0;
    _sessionAt = millis();
    _refreshRequested = _manual = _fastRawPaint = false;
    _rawOptedIn = _rawStartDeclined = false;
    AdsbService::getInstance().begin();
}

void ViewAdsb::onExit() {
    _refreshRequested = _manual = _fastRawPaint = false;
    AdsbService::getInstance().end(); // also stops raw recording and lets the service finish the file
}

ViewAdsb::Panel ViewAdsb::sample() {
    AdsbService::getInstance().snapshot(_snapshot);
    const uint32_t now = millis(); // age against a time no earlier than the copied samples
    Panel out{};
    const char* label = "Receiver stopped";
    switch (_snapshot.state) {
        case AdsbState::Idle: break;
        case AdsbState::Starting: label = "Starting receiver"; break;
        case AdsbState::Listening: label = "1090 MHz / RX only"; break;
        case AdsbState::Stopping: label = "Stopping receiver"; break;
        case AdsbState::Error:
            label = _snapshot.error == AdsbService::MemoryError ? "Not enough memory" : "Receiver error";
            break;
    }
    snprintf(out.state, sizeof(out.state), "%s", label);
    out.canStart = canRetry(_snapshot.state);

    const char* mesh = _snapshot.meshPaused ? "Mesh paused" : "Mesh unchanged";
    if (_snapshot.state == AdsbState::Error) {
        snprintf(out.info, sizeof(out.info), "%s  |  Error 0x%X", mesh, unsigned(_snapshot.error));
    } else {
        snprintf(out.info, sizeof(out.info), "%s  |  %s", mesh, _snapshot.sd ? "microSD" : "No microSD");
    }
    snprintf(out.receive, sizeof(out.receive), "Frames %lu  Bursts %lu  Filt %lu",
             static_cast<unsigned long>(_snapshot.received), static_cast<unsigned long>(_snapshot.captured),
             static_cast<unsigned long>(_snapshot.filtered));
    snprintf(out.drops, sizeof(out.drops), "Drops RX/CPU/SD: %lu/%lu/%lu",
             static_cast<unsigned long>(_snapshot.captureDrops), static_cast<unsigned long>(_snapshot.decoderDrops),
             static_cast<unsigned long>(_snapshot.logDrops));

    if (_snapshot.rawDraining) {
        out.rawAction = RawAction::Writing;
        snprintf(out.rawState, sizeof(out.rawState), "RAW RSSI WRITING");
        snprintf(out.rawDetail, sizeof(out.rawDetail), "Finishing microSD file");
    } else if (_snapshot.rawActive) {
        out.rawAction = RawAction::Stop;
        const uint32_t remainingMs = std::min(uint32_t(300000), _snapshot.rawRemainingMs);
        const uint32_t seconds = ((remainingMs + RAW_TIME_BUCKET_MS - 1) / RAW_TIME_BUCKET_MS) *
                                 (RAW_TIME_BUCKET_MS / 1000);
        snprintf(out.rawState, sizeof(out.rawState), "RAW RSSI ACTIVE");
        if (seconds <= 15) snprintf(out.rawDetail, sizeof(out.rawDetail), "Up to 15 s left");
        else snprintf(out.rawDetail, sizeof(out.rawDetail), "About %lu:%02lu left",
                      static_cast<unsigned long>(seconds / 60), static_cast<unsigned long>(seconds % 60));
    } else {
        out.rawAction = _snapshot.state != AdsbState::Listening ? RawAction::Unavailable :
                        (_snapshot.sd ? RawAction::Start : RawAction::InsertSd);
        snprintf(out.rawState, sizeof(out.rawState), "RAW RSSI OFF");
        if (out.rawAction == RawAction::InsertSd) {
            snprintf(out.rawDetail, sizeof(out.rawDetail), "Insert microSD");
        } else if (out.rawAction == RawAction::Unavailable) {
            snprintf(out.rawDetail, sizeof(out.rawDetail), "Available while listening");
        } else if (_rawStartDeclined) {
            snprintf(out.rawDetail, sizeof(out.rawDetail), "Could not start / check SD");
        } else if (_rawOptedIn || _snapshot.rawWritten || _snapshot.rawDrops) {
            snprintf(out.rawDetail, sizeof(out.rawDetail), "Wrote %lu / dropped %lu",
                     static_cast<unsigned long>(_snapshot.rawWritten), static_cast<unsigned long>(_snapshot.rawDrops));
        } else {
            snprintf(out.rawDetail, sizeof(out.rawDetail), "Optional 5-min debug log");
        }
    }

    const auto capacity = sizeof(_snapshot.aircraft) / sizeof(_snapshot.aircraft[0]);
    const size_t pageSize = std::min(size_t(MAX_ROWS), size_t(pageRows()));
    const AdsbAircraft* recent[capacity];
    size_t n = 0;
    if (_snapshot.state == AdsbState::Listening) {
        for (size_t i = 0; i < std::min<size_t>(_snapshot.count, capacity); ++i) {
            const AdsbAircraft& a = _snapshot.aircraft[i];
            if (a.icao && now - a.lastSeenMs <= TRACK_MAX_AGE_MS) recent[n++] = &a;
        }
    }
    // ICAO order is stable as packets arrive; a frequently reporting plane cannot
    // jump around the screen just because it happened to be heard again.
    std::sort(recent, recent + n, [](const AdsbAircraft* a, const AdsbAircraft* b) {
        return a->icao < b->icao;
    });
    const size_t pages = std::max<size_t>(1, (n + pageSize - 1) / pageSize);
    _page = std::min(_page, pages - 1);
    const size_t first = _page * pageSize;
    for (size_t i = first; i < std::min(n, first + pageSize); ++i) {
        const auto& a = *recent[i];
        auto& row = out.rows[i - first];
        // ADS-B identification is untrusted. Only display its defined alphabet;
        // never pass raw bytes or nonterminated input into the e-paper font.
        char callsign[9]{};
        for (size_t j = 0; j < sizeof(callsign) - 1 && a.callsign[j]; ++j) {
            const char ch = a.callsign[j];
            if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == ' ') callsign[j] = ch;
            else { callsign[0] = 0; break; }
        }
        snprintf(row.label, sizeof(row.label), "%s%s%06lX", callsign, callsign[0] ? "  " : "",
                 static_cast<unsigned long>(a.icao & 0xFFFFFFu));


        // A session-relative timestamp stays true even when the display is idle.
        const uint32_t seconds = int32_t(a.lastSeenMs - _sessionAt) >= 0 ? (a.lastSeenMs - _sessionAt) / 1000 : 0;
        snprintf(row.observed, sizeof(row.observed), "+%lu:%02lu", static_cast<unsigned long>(seconds / 60),
                 static_cast<unsigned long>(seconds % 60));

        char altitude[20] = "Altitude --";
        char motion[28] = "Speed / track --";
        if (now - a.altitudeAtMs <= FIELD_MAX_AGE_MS) {
            if (a.onGround) snprintf(altitude, sizeof(altitude), "On ground");
            else if (a.hasAltitude) snprintf(altitude, sizeof(altitude), "%d ft", a.altitudeFt);
        }
        if (a.hasMotion && now - a.motionAtMs <= FIELD_MAX_AGE_MS) {
            snprintf(motion, sizeof(motion), "%d kt   Track %03d", a.speedKt, a.trackDeg);
        }
        snprintf(row.motion, sizeof(row.motion), "%s   |   %s", altitude, motion);
        if (shownPosition(a, now)) {
            snprintf(row.position, sizeof(row.position), "%.4f, %.4f", a.lat, a.lon);
        }
    }
    out.canPrev = _page > 0;
    out.canNext = _page + 1 < pages;
    if (pages > 1) snprintf(out.pageLabel, sizeof(out.pageLabel), "%u / %u", unsigned(_page + 1), unsigned(pages));
    if (n == 0) {
        const char* empty = "";
        switch (_snapshot.state) {
            case AdsbState::Idle: empty = "Tap status to start"; break;
            case AdsbState::Starting: empty = "Waiting for the radio"; break;
            case AdsbState::Listening: empty = _snapshot.received ? "No recent aircraft" : "Waiting for valid frames"; break;
            case AdsbState::Stopping: empty = "Releasing the radio"; break;
            case AdsbState::Error: empty = "Tap status to retry"; break;
        }
        out.rows[0].placeholder = true;
        snprintf(out.rows[0].label, sizeof(out.rows[0].label), "%s", empty);
    }
    return out;
}

void ViewAdsb::drawState(M5GFX& gfx, const Panel& panel) const {
    const int top = viewBodyTop();
    gfx.fillRect(TEXT_X, top + STATUS_STRIP_Y, text_w(), STATUS_STRIP_H, TFT_WHITE);
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    textLeft(gfx, panel.state, TEXT_X, top + 20, 2, text_w());
    textLeft(gfx, panel.info, TEXT_X, top + 43, 1.5f, text_w());
}

void ViewAdsb::drawCounters(M5GFX& gfx, const Panel& panel) const {
    const int top = viewBodyTop();
    gfx.fillRect(TEXT_X, top + COUNTER_STRIP_Y, text_w(), COUNTER_STRIP_H, TFT_WHITE);
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    textLeft(gfx, panel.receive, TEXT_X, top + 70, 1.5f, text_w());
    textLeft(gfx, panel.drops, TEXT_X, top + 92, 1.5f, text_w());
}

void ViewAdsb::drawRawStatus(M5GFX& gfx, const Panel& panel) const {
    const int y = viewBodyTop() + RAW_Y;
    gfx.fillRect(TEXT_X, y, raw_text_w(), RAW_H, TFT_WHITE);
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    textLeft(gfx, panel.rawState, TEXT_X, y + 15, 2, raw_text_w());
    textLeft(gfx, panel.rawDetail, TEXT_X, y + 36, 1.5f, raw_text_w());
}

void ViewAdsb::drawRawButton(M5GFX& gfx, const Panel& panel) const {
    const int y = viewBodyTop() + RAW_Y;
    gfx.fillRect(raw_x(), y, RAW_BUTTON_W, RAW_H, TFT_WHITE);
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    if (panel.rawAction == RawAction::Start) {
        button(gfx, raw_x(), y, RAW_BUTTON_W, RAW_H, "RSSI 5 MIN");
    } else if (panel.rawAction == RawAction::Stop) {
        gfx.fillRoundRect(raw_x(), y, RAW_BUTTON_W, RAW_H, CORNER, TFT_BLACK);
        gfx.setTextSize(2);
        gfx.setTextDatum(textdatum_t::middle_center);
        gfx.setTextColor(TFT_WHITE, TFT_BLACK);
        gfx.drawString("STOP RAW", raw_x() + RAW_BUTTON_W / 2, y + RAW_H / 2);
    } else if (panel.rawAction == RawAction::Writing) {
        gfx.setTextSize(1.5f);
        gfx.setTextDatum(textdatum_t::middle_center);
        gfx.drawString("WRITING", raw_x() + RAW_BUTTON_W / 2, y + RAW_H / 2);
    }
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
}

void ViewAdsb::drawRow(M5GFX& gfx, size_t index, const Row& row) const {
    const int y = listY() + int(index) * ROW_STEP;
    gfx.fillRect(CONTENT_X, y, (viewWidth() - 2 * CONTENT_X), ROW_H_ADSB, TFT_WHITE);
    if (!row.label[0]) return;
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    if (row.placeholder) {
        gfx.setTextSize(2);
        gfx.setTextDatum(textdatum_t::middle_center);
        gfx.drawString(row.label, viewWidth() / 2, y + ROW_H_ADSB / 2);
        return;
    }
    card(gfx, CONTENT_X, y, (viewWidth() - 2 * CONTENT_X), ROW_H_ADSB);
    textLeft(gfx, row.label, TEXT_X, y + 15, 2, 238);
    gfx.setTextSize(1.5f);
    gfx.setTextDatum(textdatum_t::middle_right);
    gfx.drawString(row.observed, content_right() - 12, y + 15);
    textLeft(gfx, row.motion, TEXT_X, y + (row.position[0] ? 34 : 43), 1.5f, (viewWidth() - 2 * CONTENT_X) - 24);
    if (row.position[0]) textLeft(gfx, row.position, TEXT_X, y + 50, 1.5f, (viewWidth() - 2 * CONTENT_X) - 24);
}

void ViewAdsb::drawFooter(M5GFX& gfx, const Panel& panel) const {
    gfx.fillRect(CONTENT_X, pageY(), (viewWidth() - 2 * CONTENT_X), BUTTON_H, TFT_WHITE);
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    gfx.setTextDatum(textdatum_t::middle_center);
    if (panel.pageLabel[0]) {
        gfx.setTextSize(2);
        gfx.drawString(panel.pageLabel, viewWidth() / 2, pageY() + BUTTON_H / 2);
    } else {
        gfx.setTextSize(1.5f);
        gfx.drawString("Experimental receiver", viewWidth() / 2, pageY() + BUTTON_H / 2);
    }
    if (panel.canPrev) button(gfx, CONTENT_X, pageY(), PAGE_BUTTON_W, BUTTON_H, "<");
    if (panel.canNext) button(gfx, content_right() - PAGE_BUTTON_W, pageY(), PAGE_BUTTON_W, BUTTON_H, ">");
}

void ViewAdsb::draw(M5GFX& gfx) {
    header(gfx, "ADS-B");
    const int top = viewBodyTop();
    _lastSampleAt = _lastPaintAt = millis();
    _panel = _target = sample();
    _refreshRequested = _manual = _fastRawPaint = false;

    card(gfx, CONTENT_X, top, (viewWidth() - 2 * CONTENT_X), STATUS_H);
    drawState(gfx, _panel);
    drawCounters(gfx, _panel);
    textLeft(gfx, "Hold B to exit / REFRESH for stats", TEXT_X, top + 117, 1.5f, (viewWidth() - 2 * CONTENT_X) - 24);
    button(gfx, action_x(), top + EXIT_Y, ACTION_BUTTON_W, ACTION_BUTTON_H, "EXIT");
    button(gfx, action_x(), top + REFRESH_Y, ACTION_BUTTON_W, ACTION_BUTTON_H, "REFRESH");
    drawRawStatus(gfx, _panel);
    drawRawButton(gfx, _panel);
    for (size_t i = 0; i < std::min(size_t(MAX_ROWS), size_t(pageRows())); ++i) {
        if (_panel.rows[i].label[0]) drawRow(gfx, i, _panel.rows[i]);
    }
    drawFooter(gfx, _panel);
}

void ViewAdsb::queueRefresh() {
    _refreshRequested = _manual = true;
}

void ViewAdsb::update() {
    // UIEngine only reaches us after dispatching touch and finishing overlays.
    // Avoid starting another operation while the panel is still BUSY.
    auto& gfx = M5.Display;
    if (gfx.displayBusy()) return;
    const uint32_t now = millis();
    if (_refreshRequested || (!_manual && now - _lastSampleAt >= SAMPLE_MS)) {
        _target = sample();
        _lastSampleAt = now;
        _refreshRequested = false;
    }
    const bool rawActionChanged = _panel.rawAction != _target.rawAction;
    const bool rawChanged = rawActionChanged || different(_panel.rawState, _target.rawState) ||
                            different(_panel.rawDetail, _target.rawDetail);
    const bool quickRaw = _fastRawPaint && rawChanged;
    if (now - _lastPaintAt < (_manual || quickRaw ? MANUAL_PAINT_MS : AUTO_PAINT_MS)) return;

    const int top = viewBodyTop();
    const auto finish = [&](int x, int y, int w, int h, const char* what) {
        pushStrip(x, y, w, h, what);
        _lastPaintAt = millis();
    };
    if (rawChanged) {
        drawRawStatus(gfx, _target);
        if (rawActionChanged) drawRawButton(gfx, _target);
        _panel.rawAction = _target.rawAction;
        std::memcpy(_panel.rawState, _target.rawState, sizeof(_panel.rawState));
        std::memcpy(_panel.rawDetail, _target.rawDetail, sizeof(_panel.rawDetail));
        const int right = rawActionChanged ? raw_x() + RAW_BUTTON_W : TEXT_X + raw_text_w();
        finish(TEXT_X, top + RAW_Y, right - TEXT_X, RAW_H, "raw capture");
        _fastRawPaint = false;
        return;
    }
    _fastRawPaint = false;
    if (_panel.canStart != _target.canStart ||
        different(_panel.state, _target.state) || different(_panel.info, _target.info)) {
        drawState(gfx, _target);
        _panel.canStart = _target.canStart;
        std::memcpy(_panel.state, _target.state, sizeof(_panel.state));
        std::memcpy(_panel.info, _target.info, sizeof(_panel.info));
        finish(TEXT_X, top + STATUS_STRIP_Y, text_w(), STATUS_STRIP_H, "state");
        return;
    }

    if (_manual && (different(_panel.receive, _target.receive) || different(_panel.drops, _target.drops))) {
        drawCounters(gfx, _target);
        std::memcpy(_panel.receive, _target.receive, sizeof(_panel.receive));
        std::memcpy(_panel.drops, _target.drops, sizeof(_panel.drops));
        finish(TEXT_X, top + COUNTER_STRIP_Y, text_w(), COUNTER_STRIP_H, "counters");
        return;
    }

    const size_t count = std::min(size_t(MAX_ROWS), size_t(pageRows()));
    for (size_t j = 0; j < count; ++j) {
        const size_t i = (_nextRow + j) % count;
        const auto& a = _panel.rows[i];
        const auto& b = _target.rows[i];
        if (a.placeholder == b.placeholder && !different(a.label, b.label) &&
            !different(a.motion, b.motion) && !different(a.position, b.position) &&
            (!_manual || !different(a.observed, b.observed))) continue;
        drawRow(gfx, i, b);
        _panel.rows[i] = b;
        _nextRow = (i + 1) % count;
        finish(CONTENT_X, listY() + int(i) * ROW_STEP, (viewWidth() - 2 * CONTENT_X), ROW_H_ADSB, "aircraft");
        return;
    }

    if (_panel.canPrev != _target.canPrev || _panel.canNext != _target.canNext ||
        different(_panel.pageLabel, _target.pageLabel)) {
        drawFooter(gfx, _target);
        _panel.canPrev = _target.canPrev;
        _panel.canNext = _target.canNext;
        std::memcpy(_panel.pageLabel, _target.pageLabel, sizeof(_panel.pageLabel));
        finish(CONTENT_X, pageY(), (viewWidth() - 2 * CONTENT_X), BUTTON_H, "pagination");
        return;
    }
    _manual = false;
}

bool ViewAdsb::scrollPage(int8_t direction) {
    if (direction < 0 && _page && _target.canPrev) --_page;
    else if (direction > 0 && _target.canNext) ++_page;
    else return false;
    queueRefresh();
    return true;
}

bool ViewAdsb::resetToRoot() {
    if (!_page) return false;
    _page = 0;
    queueRefresh();
    return true;
}

bool ViewAdsb::handleTouch(const TouchEvent& ev) {
    if (ev.type == TouchEventType::SwipeUp) return scrollPage(1);
    if (ev.type == TouchEventType::SwipeDown) return scrollPage(-1);
    const int top = viewBodyTop();
    if ((ev.type == TouchEventType::Click || ev.type == TouchEventType::Up) &&
        inRect(ev, action_x(), top + EXIT_Y, ACTION_BUTTON_W, ACTION_BUTTON_H) &&
        ev.startX >= action_x() && ev.startX < action_x() + ACTION_BUTTON_W &&
        ev.startY >= top + EXIT_Y && ev.startY < top + EXIT_Y + ACTION_BUTTON_H) {
        // Accept an ordinary tap or a long release in the same button, not a swipe.
        UIEngine::getInstance().exitAdsbView();
        return true;
    }
    if (ev.type != TouchEventType::Click) return false;
    if (inRect(ev, action_x(), top + REFRESH_Y, ACTION_BUTTON_W, ACTION_BUTTON_H)) {
        queueRefresh();
        return true;
    }
    if (inRect(ev, raw_x(), top + RAW_Y, RAW_BUTTON_W, RAW_H)) {
        auto& adsb = AdsbService::getInstance();
        if (_panel.rawAction == RawAction::Start) {
            adsb.snapshot(_snapshot);
            // Reject a repeat tap while the previous start is not yet painted.
            if (!_snapshot.rawActive && !_snapshot.rawDraining) {
                _rawStartDeclined = !adsb.setRawCaptureEnabled(true);
                if (!_rawStartDeclined) _rawOptedIn = true;
            }
        } else if (_panel.rawAction == RawAction::Stop) {
            adsb.setRawCaptureEnabled(false);
            _rawStartDeclined = false;
        } else {
            return false;
        }
        // Request a fresh snapshot and fast *strip* paint. Do not refresh the whole screen.
        _refreshRequested = _fastRawPaint = true;
        return true;
    }
    if (_panel.canStart && inRect(ev, CONTENT_X, top, action_x() - CONTENT_X - 5, 54)) {
        _sessionAt = millis();
        _rawOptedIn = _rawStartDeclined = false;
        AdsbService::getInstance().begin();
        queueRefresh();
        return true;
    }
    if (inRect(ev, CONTENT_X, pageY(), PAGE_BUTTON_W, BUTTON_H)) return scrollPage(-1);
    if (inRect(ev, content_right() - PAGE_BUTTON_W, pageY(), PAGE_BUTTON_W, BUTTON_H)) return scrollPage(1);
    return false;
}

} // namespace MonoMesh
