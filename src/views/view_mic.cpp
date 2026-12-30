#include "view_mic.h"
#include "file_row.h"
#include "../storage_manager.h"
#include "../ui_engine.h"
#include <algorithm>

namespace MonoMesh {

using namespace SWSettings;

namespace {

constexpr int STATUS_H = 84;
constexpr int TAPE_W = 128;
constexpr int TAPE_H = 76;
constexpr int REEL_RADIUS = 14;
constexpr int REEL_OFFSET = 34;
constexpr int LABEL_X = CONTENT_X + TAPE_W + 20;
constexpr int TIMER_W = 7 * 24; // Up to four minutes digits and :ss at 4x.
constexpr int TIMER_H = 32;
constexpr uint32_t TICK_MS = 500;

int tapeY() { return viewBodyTop() + (STATUS_H - TAPE_H) / 2; }
int reelY() { return tapeY() + 30; }
int timerY() { return tapeY() + 52; }

void drawReels(M5GFX& gfx, unsigned phase) {
    // Three holes per hub, advanced one clock position per frame.
    static constexpr int8_t offsets[12][2] = {
        {0,-10}, {5,-9}, {9,-5}, {10,0}, {9,5}, {5,9},
        {0,10}, {-5,9}, {-9,5}, {-10,0}, {-9,-5}, {-5,-9}
    };
    const int cy = reelY();
    for (int cx : {CONTENT_X + REEL_OFFSET, CONTENT_X + TAPE_W - 1 - REEL_OFFSET}) {
        gfx.fillCircle(cx, cy, REEL_RADIUS, TFT_WHITE);
        gfx.fillCircle(cx, cy, 4, TFT_BLACK);
        for (unsigned i = phase; i < 12; i += 4)
            gfx.fillCircle(cx + offsets[i][0], cy + offsets[i][1], 2, TFT_BLACK);
    }
}

void drawCassette(M5GFX& gfx, unsigned phase) {
    const int x = CONTENT_X, y = tapeY();
    gfx.fillRoundRect(x, y, TAPE_W, TAPE_H, 10, TFT_BLACK);
    gfx.fillRoundRect(x + 6, y + 6, TAPE_W - 12, 50, 6, TFT_WHITE);
    gfx.fillRoundRect(x + 16, y + 12, TAPE_W - 32, 37, 18, TFT_BLACK);
    gfx.fillRect(x + 56, y + 25, 16, 11, TFT_WHITE);
    drawReels(gfx, phase);
    for (int i = 0; i < 12; ++i)
        gfx.drawFastHLine(x + 30 - i / 2, y + 60 + i, 68 + 2 * (i / 2), TFT_WHITE);
    for (int dx : {40, 87}) gfx.fillCircle(x + dx, y + 66, 3, TFT_BLACK);
    gfx.fillRect(x + 52, y + 64, 24, 4, TFT_BLACK);
}

void drawTimer(M5GFX& gfx, uint32_t seconds) {
    char text[12];
    snprintf(text, sizeof(text), "%02u:%02u", unsigned(seconds / 60), unsigned(seconds % 60));
    gfx.fillRect(LABEL_X, timerY() - TIMER_H / 2, TIMER_W, TIMER_H, TFT_WHITE);
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    gfx.setTextDatum(textdatum_t::middle_left);
    gfx.setTextSize(4);
    gfx.drawString(text, LABEL_X, timerY());
    gfx.setTextSize(2);
    gfx.setTextDatum(textdatum_t::middle_center);
}

int cursorX() { return M5.Display.getRotation() == 2 ? 4 : viewWidth() - 10; }
constexpr int ROW_STEP = ROW_H + GAP;
int rightEdge() { return viewWidth() - CONTENT_X; }

int listTop() { return viewBodyTop() + STATUS_H + GAP; }
size_t pageSize() { return (viewBottom() - listTop()) / ROW_STEP; }

std::string displayName(std::string name) {
    name[2] = ':';
    if (name[5] == '-') name[5] = ':';
    return name;
}

} // namespace

void ViewMic::onEnter() {
    _page = 0;
    _pendingDelete.clear();
    _deleteError = false;
    reload();
}

void ViewMic::onExit() {
    MicRecorder::getInstance().requestStop();
}

void ViewMic::reload() {
    auto& mic = MicRecorder::getInstance();
    const auto& storage = StorageManager::getInstance();
    _revision = mic.revision();
    _mountGeneration = storage.getSdMountGeneration();
    _mounted = storage.isSdMounted();
    _listError = !mic.list(_names);
    _page = std::min(_page, pageCount() - 1);
}

size_t ViewMic::pageCount() const {
    const size_t limit = pageSize();
    return std::max<size_t>(1, (_names.size() + limit - 1) / limit);
}

void ViewMic::update() {
    auto& mic = MicRecorder::getInstance();
    const auto& storage = StorageManager::getInstance();
    const auto state = mic.state();
    const bool cardChanged = _mountGeneration != storage.getSdMountGeneration() ||
                             _mounted != storage.isSdMounted();
    if (cardChanged || _revision != mic.revision()) {
        if (cardChanged) _pendingDelete.clear();
        _deleteError = false;
        reload();
        UIEngine::getInstance().requestFullRefresh();
    } else if (_lastState != state || _talk != mic.pushToTalk()) {
        _lastState = state;
        drawStatus(M5.Display);
        UIEngine::getInstance().requestPartialRefresh(CONTENT_X, viewBodyTop(), viewWidth() - 2 * CONTENT_X, STATUS_H);
    } else if (state == MicRecorder::State::Recording && _mounted && !hasModal() &&
               UIEngine::getInstance().isMicViewVisible()) {
        // Use the same audio clock for both elements. Skip missed frames on a busy panel.
        const uint32_t tick = mic.recordedMs() / TICK_MS;
        if (tick == _displayedTick || M5.Display.displayBusy()) return;
        const bool secondChanged = tick / 2 != _displayedTick / 2;
        _displayedTick = tick;
        drawReels(M5.Display, tick % 4);
        if (secondChanged) drawTimer(M5.Display, tick / 2);

        // One partial refresh, covering only the reels on intermediate frames.
        constexpr int inset = REEL_OFFSET - REEL_RADIUS;
        const int x = CONTENT_X + inset, y = reelY() - REEL_RADIUS;
        const int w = secondChanged ? LABEL_X + TIMER_W - x : TAPE_W - 2 * inset;
        const int h = secondChanged ? timerY() + TIMER_H / 2 - y : 2 * REEL_RADIUS + 1;
        EPDDriver::getInstance().flushRect(x, y, w, h, false);
    }
}

void ViewMic::drawStatus(M5GFX& gfx) {
    using State = MicRecorder::State;
    _talk = MicRecorder::getInstance().pushToTalk();
    const char* label = Keyboard::connected() ? "SPACE: REC / STOP" : "HOLD: REC   >3S: TALK";
    switch (_lastState) {
        case State::Starting: label = "STARTING..."; break;
        case State::Saving: label = "SAVING..."; break;
        case State::MicError: label = "MICROPHONE ERROR"; break;
        case State::SdError: label = "SD WRITE ERROR"; break;
        case State::AudioDropped: label = "SAVED WITH AUDIO GAPS"; break;
        case State::Recording:
            if (_talk) label = "RELEASE TO SAVE";
            else if (!Keyboard::connected()) label = "CLICK TO STOP";
            break;
        case State::NoCard:
        case State::Idle: break;
    }
    if (!_mounted) label = "INSERT MICROSD";
    else if (_deleteError && _lastState == State::Idle) label = "DELETE FAILED";
    else if (_listError && _lastState == State::Idle) label = "SD READ ERROR";

    const bool active = _mounted && _lastState == State::Recording;
    _displayedTick = active || _lastState == State::Saving
        ? MicRecorder::getInstance().recordedMs() / TICK_MS : 0;
    gfx.fillRect(CONTENT_X, viewBodyTop(), viewWidth() - 2 * CONTENT_X, STATUS_H, TFT_WHITE);
    drawCassette(gfx, _displayedTick % 4);
    gfx.setTextSize(2);
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    gfx.setTextDatum(textdatum_t::middle_left);
    gfx.drawString(label, LABEL_X, tapeY() + 15);
    if (active) {
        const int x = LABEL_X + TIMER_W + 12;
        gfx.fillCircle(x, timerY(), 6, TFT_BLACK);
        gfx.drawString("REC", x + 14, timerY());
    }
    drawTimer(gfx, _displayedTick / 2);
}

void ViewMic::draw(M5GFX& gfx) {
    header(gfx, "MIC");
    _lastState = MicRecorder::getInstance().state();
    drawStatus(gfx);

    const size_t limit = pageSize();
    const size_t pages = pageCount();
    _page = std::min(_page, pages - 1);
    drawPageNumber(gfx, _page + 1, pages);
    gfx.setTextDatum(textdatum_t::middle_center);
    const size_t first = _page * limit;
    const size_t last = std::min(first + limit, _names.size());
    for (size_t i = first; i < last; ++i) {
        const int y = listTop() + (i - first) * ROW_STEP;
        markRow(gfx, int(i - first), y, ROW_H, cursorX());
        gfx.setTextSize(2);
        FileRow::draw(gfx, y, displayName(_names[i]), !Keyboard::connected());
    }

    gfx.setTextSize(2);
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    gfx.setTextDatum(textdatum_t::middle_center);
    if (_names.empty() && _mounted && !_listError) {
        gfx.drawString("No recordings", viewWidth() / 2, 320);
    }
    if (hasModal()) {
        confirmModal(gfx, "DELETE RECORDING", displayName(_pendingDelete).c_str());
        if (Keyboard::connected()) {
            const int x = _confirmDelete ? modalOkX() : modalCancelX();
            for (int i = 3; i <= 5; ++i)
                gfx.drawRoundRect(x - i, modalBtnY() - i, MODAL_BTN_W + 2*i, MODAL_BTN_H + 2*i, 8, TFT_BLACK);
        }
    }
}

bool ViewMic::scrollPage(int8_t direction) {
    if (hasModal() || direction == 0) return false;
    if (direction < 0 && _page > 0) --_page;
    else if (direction > 0 && _page + 1 < pageCount()) ++_page;
    else return false;
    UIEngine::getInstance().requestFullRefresh();
    return true;
}

bool ViewMic::resetToRoot() {
    if (_page == 0) return false;
    _page = 0;
    UIEngine::getInstance().requestFullRefresh();
    return true;
}

bool ViewMic::handleTouch(const TouchEvent& ev) {
    auto& ui = UIEngine::getInstance();
    if (hasModal()) {
        if (ev.type == TouchEventType::Click && confirmHitOk(ev)) {
            _deleteError = !MicRecorder::getInstance().remove(_pendingDelete);
            reload();
        } else if (ev.type != TouchEventType::Click || !confirmHitCancel(ev)) {
            return true;
        }
        _pendingDelete.clear();
        ui.requestFullRefresh();
        return true;
    }

    if (ev.type == TouchEventType::SwipeUp) return scrollPage(1);
    if (ev.type == TouchEventType::SwipeDown) return scrollPage(-1);
    if (ev.type != TouchEventType::Click) return false;
    if (Keyboard::connected() || ev.x < FileRow::separatorX() || ev.x >= rightEdge() || ev.y < listTop()) return false;

    const int row = ev.y - listTop();
    const size_t index = _page * pageSize() + row / ROW_STEP;
    if (row % ROW_STEP >= ROW_H || index >= _names.size() || row / ROW_STEP >= int(pageSize())) return false;
    requestDelete(index);
    return true;
}

void ViewMic::requestDelete(size_t index) {
    _confirmDelete = false;
    _pendingDelete = _names[index];
    UIEngine::getInstance().requestFullRefresh();
}

void ViewMic::onKey(Keyboard::Key key) {
    if (hasModal()) {
        if (key.code == 41 || key.code == 40 || key.code == 88) {
            const int x = key.code != 41 && _confirmDelete ? modalOkX() : modalCancelX();
            handleTouch(keyboardClick(x + 10, modalBtnY() + 10));
        } else if (key.code == 43 || (key.code >= 79 && key.code <= 82)) {
            const bool next = key.code == 43 ? !_confirmDelete : key.code == 79 || key.code == 81;
            if (next != _confirmDelete) {
                _confirmDelete = next;
                M5.Display.setClipRect(modalCancelX() - 6, modalBtnY() - 6,
                    modalOkX() - modalCancelX() + MODAL_BTN_W + 12, MODAL_BTN_H + 12);
                draw(M5.Display);
                M5.Display.clearClipRect();
                EPDDriver::getInstance().flushRect(modalCancelX() - 6, modalBtnY() - 6,
                    modalOkX() - modalCancelX() + MODAL_BTN_W + 12, MODAL_BTN_H + 12, false);
            }
        }
        return;
    }
    if (key.code == 44) {
        if (!key.repeated && !key.mods && UIEngine::getInstance().isMicViewVisible()) MicRecorder::getInstance().toggle();
        return;
    }
    int n = std::min(int(pageSize()), int(_names.size()) - int(_page * pageSize()));
    if (moveListCursor(key, n, listTop(), ROW_STEP, ROW_H, int(pageSize()),
                       _page > 0, _page + 1 < pageCount(), cursorX())) return;
    else if (key.code == 76 && _keyRow >= 0 && _keyRow < n)
        requestDelete(_page * pageSize() + _keyRow);
    else ViewBase::onKey(key);
}

} // namespace MonoMesh
