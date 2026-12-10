#include "view_mic.h"
#include "settings_widgets.h"
#include "../storage_manager.h"
#include "../ui_engine.h"
#include <algorithm>

namespace MonoMesh {

using namespace SWSettings;

namespace {

constexpr int STATUS_H = 44;
constexpr int ROW_STEP = ROW_H + GAP;
constexpr int PAGINATION_H = 50;
constexpr int PAGE_BUTTON_W = 80;
constexpr int DELETE_W = 56;
constexpr int RIGHT = CONTENT_X + CONTENT_W;
constexpr int DELETE_X = RIGHT - DELETE_W;

int listTop() { return viewBodyTop() + STATUS_H + GAP; }
int paginationY() { return viewBottom() - PAGINATION_H; }
size_t pageSize() { return (paginationY() - listTop()) / ROW_STEP; }

std::string displayName(std::string name) {
    name[2] = ':';
    if (name[5] == '-') name[5] = ':';
    return name;
}

void drawDelete(M5GFX& gfx, int cx, int cy) {
    gfx.fillRect(cx - 10, cy - 8, 20, 3, TFT_BLACK);
    gfx.fillRect(cx - 3, cy - 12, 6, 4, TFT_BLACK);
    gfx.drawRect(cx - 7, cy - 5, 14, 16, TFT_BLACK);
    gfx.fillRect(cx - 3, cy - 3, 1, 11, TFT_BLACK);
    gfx.fillRect(cx + 2, cy - 3, 1, 11, TFT_BLACK);
}

void drawPageButton(M5GFX& gfx, int x, const char* label) {
    gfx.drawRoundRect(x, paginationY(), PAGE_BUTTON_W, 44, CORNER, TFT_BLACK);
    gfx.drawString(label, x + PAGE_BUTTON_W / 2, paginationY() + 22);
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
    } else if (_lastState != state) {
        _lastState = state;
        drawStatus(M5.Display);
        UIEngine::getInstance().requestPartialRefresh(CONTENT_X, viewBodyTop(), CONTENT_W, STATUS_H);
    }
}

void ViewMic::drawStatus(M5GFX& gfx) const {
    const char* label = "CLICK TO RECORD / HOLD TO TALK";
    bool active = false;
    switch (_lastState) {
        case MicRecorder::State::Starting: label = "STARTING..."; break;
        case MicRecorder::State::Recording: label = "RECORDING"; active = true; break;
        case MicRecorder::State::Saving: label = "SAVING..."; break;
        case MicRecorder::State::MicError: label = "MICROPHONE ERROR"; break;
        case MicRecorder::State::SdError: label = "SD WRITE ERROR"; break;
        case MicRecorder::State::AudioDropped: label = "SAVED WITH AUDIO GAPS"; break;
        case MicRecorder::State::NoCard:
        case MicRecorder::State::Idle: break;
    }
    if (!_mounted) label = "INSERT MICROSD";
    else if (_deleteError && _lastState == MicRecorder::State::Idle) label = "DELETE FAILED";
    else if (_listError && _lastState == MicRecorder::State::Idle) label = "SD READ ERROR";

    const uint16_t bg = active ? TFT_BLACK : TFT_WHITE;
    const uint16_t fg = active ? TFT_WHITE : TFT_BLACK;
    gfx.fillRect(CONTENT_X, viewBodyTop(), CONTENT_W, STATUS_H, TFT_WHITE);
    gfx.fillRoundRect(CONTENT_X, viewBodyTop(), CONTENT_W, STATUS_H, CORNER, bg);
    gfx.drawRoundRect(CONTENT_X, viewBodyTop(), CONTENT_W, STATUS_H, CORNER, TFT_BLACK);
    gfx.setTextSize(2);
    gfx.setTextColor(fg, bg);
    gfx.setTextDatum(textdatum_t::middle_center);
    gfx.drawString(label, 240, viewBodyTop() + STATUS_H / 2);
}

void ViewMic::draw(M5GFX& gfx) {
    header(gfx, "MIC");
    _lastState = MicRecorder::getInstance().state();
    drawStatus(gfx);

    const size_t limit = pageSize();
    const size_t pages = pageCount();
    _page = std::min(_page, pages - 1);
    const size_t first = _page * limit;
    const size_t last = std::min(first + limit, _names.size());
    for (size_t i = first; i < last; ++i) {
        const int y = listTop() + (i - first) * ROW_STEP;
        gfx.drawRoundRect(CONTENT_X, y, CONTENT_W, ROW_H, CORNER, TFT_BLACK);
        gfx.drawFastVLine(DELETE_X, y + GAP, ROW_H - 2 * GAP, TFT_BLACK);
        gfx.setTextSize(2);
        gfx.setTextColor(TFT_BLACK, TFT_WHITE);
        gfx.setTextDatum(textdatum_t::middle_left);
        gfx.drawString(displayName(_names[i]).c_str(), CONTENT_X + 12, y + ROW_H / 2);
        drawDelete(gfx, DELETE_X + DELETE_W / 2, y + ROW_H / 2);
    }

    gfx.setTextSize(2);
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    gfx.setTextDatum(textdatum_t::middle_center);
    if (_names.empty() && _mounted && !_listError) {
        gfx.drawString("No recordings", 240, 320);
    }
    if (pages > 1) {
        char position[32];
        snprintf(position, sizeof(position), "%u / %u", unsigned(_page + 1), unsigned(pages));
        gfx.drawString(position, 240, paginationY() + 22);
        if (_page > 0) drawPageButton(gfx, CONTENT_X, "<");
        if (_page + 1 < pages) drawPageButton(gfx, RIGHT - PAGE_BUTTON_W, ">");
    }

    if (hasModal()) confirmModal(gfx, "DELETE RECORDING", displayName(_pendingDelete).c_str());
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
    if (inRect(ev, CONTENT_X, paginationY(), PAGE_BUTTON_W, 44)) return scrollPage(-1);
    if (inRect(ev, RIGHT - PAGE_BUTTON_W, paginationY(), PAGE_BUTTON_W, 44)) return scrollPage(1);
    if (ev.x < DELETE_X || ev.x >= RIGHT || ev.y < listTop()) return false;

    const int row = ev.y - listTop();
    const size_t index = _page * pageSize() + row / ROW_STEP;
    if (row % ROW_STEP >= ROW_H || index >= _names.size() || row / ROW_STEP >= int(pageSize())) return false;
    _pendingDelete = _names[index];
    ui.requestFullRefresh();
    return true;
}

} // namespace MonoMesh
