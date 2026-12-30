#include "settings_service.h"
#include "touch_keys.h"
#include "views/view_notes.h"
#include "chat_text.h"
#include "connectivity_service.h"
#include "ui_engine.h"
#include "alarm_service.h"
#include "bsp_papermono.h"
#if MONOMESH_HAS_LORA
#include "mesh_service.h"
#endif
#include "ota_service.h"
#include "storage_manager.h"
#if MONOMESH_HAS_LORA
#include "views/view_adsb.h"
#endif
#include "views/view_alarm.h"
#include "views/view_calc.h"
#if MONOMESH_HAS_LORA
#include "views/view_chat.h"
#endif
#include "views/view_mic.h"
#if MONOMESH_HAS_LORA
#include "views/view_nodes.h"
#endif
#include "views/view_map.h"
#include "views/view_settings.h"
#include "views/settings_widgets.h"
#include <esp_log.h>
#include <cctype>
#include <algorithm>

static constexpr const char* TAG = "MonoMesh-UI";

namespace MonoMesh {

// Keyboard geometry shared by the draw and touch paths. Only the input box (a 46 px tall strip) is
// redrawn and pushed for ordinary input. A layout or shift change invalidates all keycaps.
static constexpr int32_t KB_BOX_X = 6;
static bool physicalKeyboard = false;
static int keyboardTop() { return physicalKeyboard ? viewBottom() - 62 : M5.Display.height() - (landscape() ? 282 : 370); }
static int keyboardHeight() { return physicalKeyboard ? 60 : M5.Display.height() - keyboardTop(); }
static int keyboardStep() { return landscape() ? 44 : 60; }
static int keyboardBottomRow() { return keyboardTop() + 58 + 4 * keyboardStep(); }
static int previewY() { return keyboardTop() + 4; }
static int previewWidth() { return viewWidth() - 12; }
static constexpr int32_t KB_BOX_H = 46;
// Longest text the radio can carry: with PKI a DM frame fits 222 bytes, so a longer buffer would
// only be truncated (invisibly) at send time. 224 is the hard width of ChatMessage::text anyway.
static constexpr size_t KB_MAX_CHARS = 222;
static int symbolsX() { return viewWidth() - 100; }
// Quick menu geometry shared by the draw and touch paths. The panel hangs from the status bar with
// zero side margins: while it is open the bar separator row is covered (so bar + menu read as one
// surface) and only the bottom edge is closed by a 2 px line with rounded corners.
static constexpr int32_t QM_X = 0;
static constexpr int32_t QM_Y = STATUS_BAR_HEIGHT;
// The same logical controls occupy two rows in portrait and one in landscape.
static bool wideMenu() { return M5.Display.width() > M5.Display.height(); }
static int quickHeight() { return wideMenu() ? 91 : 171; }
static constexpr int QM_R = 18, QM_T = 2, QM_BTN_H = 70, QM_STEP_H = 58;
static int quickWidth() { return wideMenu() ? 64 : 74; }
static int quickX(int button) { return 14 + (wideMenu() ? 70 * button : 84 * (button % 3)); }
static int quickY(int button) { return !wideMenu() && button >= 3 ? 131 : 51; }
static int boxX(bool brightness) { return wideMenu() ? (brightness ? 434 : 613) : 266; }
static int boxWidth() { return wideMenu() ? 173 : 200; }
static int stepWidth() { return wideMenu() ? 50 : 61; }
static int stepX(bool brightness, bool plus) {
    return boxX(brightness) + (plus ? boxWidth() - stepWidth() - 6 : 6);
}
static bool quickHit(int x, int y, int button) {
    return x >= quickX(button) && x < quickX(button) + quickWidth() &&
           y >= quickY(button) && y < quickY(button) + QM_BTN_H;
}
static void quickCoordinates(int& x, int& y) {
    int16_t px, py;
    TouchManager::getInstance().getCoordinates(px, py);
    x = px;
    y = py;
    Notes::rotateTouch(M5.Display.getRotation(), x, y);
}
static constexpr uint32_t QM_REPEAT_DELAY_MS = 380;
static constexpr uint32_t QM_REPEAT_INTERVAL_MS = 180;
static constexpr uint32_t QM_RADIO_HOLD_MS = 550;

// Function drawer geometry. The panel rises from the bottom and stops exactly where the first box
// of every list starts (8 px below the view header line): the top
// border lands on the top edge of the first box of the view underneath. It is the vertical mirror
// of the quick menu: full-bleed sides, 2 px border with 18 px radius only on the open side (the top
// here), bottom running off the screen.
static constexpr int32_t FD_R = 18;
static constexpr int32_t FD_T = 2;
// Function grid: two 222 px cells per row inside the same 452 px span used by every card (14..466),
// so more functions fit without adding buttons to the bar. First row 8 px under the panel border
// (the same inset the quick menu buttons use).
static constexpr int32_t FD_COL_X = 14;
static constexpr int32_t FD_COL_GAP = 8;
static int drawerColumns() { return wideMenu() ? 3 : 2; }
static int drawerWidth() {
    return (M5.Display.width() - 2 * FD_COL_X + FD_COL_GAP) / drawerColumns() - FD_COL_GAP;
}
static constexpr int32_t FD_CELL_H = 64;
static constexpr int32_t FD_ROW_STEP = 72;

static constexpr int GESTURE_EDGE_HEIGHT = 24;
static constexpr int OVERLAY_SWIPE_DISTANCE = 60;

static constexpr int DRAWER_HANDLE_W = 158;
static constexpr int DRAWER_HANDLE_H = 6;
static int drawerHandleX() { return (M5.Display.width() - DRAWER_HANDLE_W) / 2; }
static int drawerHandleY() { return M5.Display.height() - 5 - DRAWER_HANDLE_H; }
static int navTop() { return M5.Display.height() - NAV_BAR_HEIGHT; }
static constexpr int DRAWER_HANDLE_TOUCH_PADDING = 30;
static constexpr int DRAWER_HANDLE_TOUCH_HEIGHT = 26;

static bool navVisibleNow() {
    const auto& settings = SettingsService::getInstance();
    return settings.showNavBar() && !(physicalKeyboard && settings.hideNavOnKey());
}

static bool drawerHandleVisible() {
    const auto& settings = SettingsService::getInstance();
    return !navVisibleNow() && settings.showDrawerHandle();
}

static bool onDrawerHandle(int x, int y) {
    return drawerHandleVisible() && y >= M5.Display.height() - DRAWER_HANDLE_TOUCH_HEIGHT &&
           x >= drawerHandleX() - DRAWER_HANDLE_TOUCH_PADDING &&
           x < drawerHandleX() + DRAWER_HANDLE_W + DRAWER_HANDLE_TOUCH_PADDING;
}

static void drawDrawerHandle(M5GFX& gfx) {
    constexpr int radius = DRAWER_HANDLE_H / 2;
    gfx.fillRoundRect(drawerHandleX(), drawerHandleY(), DRAWER_HANDLE_W, DRAWER_HANDLE_H, radius, TFT_BLACK);
    gfx.fillRect(drawerHandleX(), drawerHandleY() + radius, DRAWER_HANDLE_W, DRAWER_HANDLE_H - radius, TFT_BLACK);
}

int viewTop() {
    return SettingsService::getInstance().showStatusBar() ? STATUS_BAR_HEIGHT : VIEW_HEADER_MARGIN;
}

int viewBottom() {
    if (navVisibleNow()) return navTop();
    return M5.Display.height() - (drawerHandleVisible() ? 20 : 0);
}

ViewBase* UIEngine::currentView() const {
    return _currentViewIndex >= 0 && _currentViewIndex < (int)_views.size() ? _views[_currentViewIndex] : nullptr;
}

bool UIEngine::init() {
    ESP_LOGI(TAG, "Initializing UI Engine & Views...");

#if MONOMESH_HAS_LORA
    _views[HardwareProfile::Chat] = new ViewChat();
    _views[HardwareProfile::Nodes] = new ViewNodes();
#endif
    _views[HardwareProfile::Map] = new ViewMap();
    _views[HardwareProfile::Settings] = new ViewSettings();
    _views[HardwareProfile::Alarm] = new ViewAlarm();
    _views[HardwareProfile::Calc] = new ViewCalc();
    _views[HardwareProfile::Mic] = new ViewMic();
#if MONOMESH_HAS_LORA
    _views[HardwareProfile::Adsb] = new ViewAdsb();
#endif
    _views[HardwareProfile::Notes] = new ViewNotes();
    for (const auto& app : HardwareProfile::apps) if (!_views[app.viewIndex]) return false;
    std::copy_n(HardwareProfile::defaultNav, NUM_NAV_ITEMS, _navHistory);
    _currentViewIndex = _navHistory[0];
    _views[_currentViewIndex]->onEnter();

    // Last-used order of the nav bar (only the drawer reorders it): kept on the SD card when one
    // is mounted, RAM-only otherwise.
    loadNavHistory();

    _needsFullRedraw = true;
    return true;
}

bool UIEngine::setView(int viewIndex) {
    if (viewIndex < 0 || viewIndex >= (int)_views.size() || !_views[viewIndex]) return false;
    if (viewIndex == _currentViewIndex) return true;
    if (_currentViewIndex >= 0 && _currentViewIndex < (int)_views.size()) {
        auto* current = _views[_currentViewIndex];
        if (!current->canExit()) {
            _needsFullRedraw = true;
            return false;
        }
        current->onExit();
    }
    _currentViewIndex = viewIndex;
#if MONOMESH_HAS_LORA
    if (isAdsbViewVisible()) _adsbLastTouchAt = millis();
#endif
    _views[_currentViewIndex]->onEnter();
    _needsFullRedraw = true;
    return true;
}

void UIEngine::openFirmwareUpdate() {
    if (!setView(SETTINGS_VIEW_INDEX)) return;
    static_cast<ViewSettings*>(currentView())->gotoPage(ViewSettings::Page::Firmware);
}

bool UIEngine::isMicViewVisible() const {
    return _currentViewIndex == MIC_VIEW_INDEX && !_keyboardOpen && !_quickMenuOpen &&
           !_funcDrawerOpen && !_meshTimePopupOpen && !_alarmPopupOpen &&
           currentView() && !currentView()->hasModal();
}

#if MONOMESH_HAS_LORA
bool UIEngine::isAdsbViewVisible() const {
    return _currentViewIndex == ADSB_VIEW_INDEX;
}

void UIEngine::exitAdsbView() {
    if (!isAdsbViewVisible()) return;
    if (TouchManager::getInstance().isPressed()) _swallowQuickRadioRelease = true;
    // Leave the active alert intact, but close navigation overlays without starting any display
    // transactions; first let the view release the radio, then paint Chat in render().
    _quickMenuOpen = false;
    _funcDrawerOpen = false;
    _needsQuickRedraw = false;
    _quickStep = QuickStep::None;
    _quickRadioHold = QuickRadio::None;
    EPDDriver::getInstance().resetPartialCounter();
    _adsbExitAwaitPanel = true;
    setView(0);
}
#endif

bool UIEngine::scrollCurrentView(int8_t direction) {
    // While the keyboard or an overlay is on screen the physical buttons must not move the view
    // underneath it: the overlay is what the user is looking at.
    if (_quickMenuOpen || _keyboardOpen || _funcDrawerOpen || _meshTimePopupOpen || _alarmPopupOpen) return false;
    if (_currentViewIndex < 0 || _currentViewIndex >= (int)_views.size()) return false;
    return _views[_currentViewIndex]->scrollPage(direction);
}

void UIEngine::requestStatusBarRedraw() {
    _needsStatusRedraw = true;
}

void UIEngine::requestFullRefresh() {
    _needsFullRedraw = true;
}

void UIEngine::requestPartialRefresh(int32_t x, int32_t y, int32_t w, int32_t h) {
    EPDDriver::getInstance().flushRect(x, y, w, h);
}

void UIEngine::openKeyboard(const std::string& initialText, std::function<void(const std::string&)> onSend,
                            bool password) {
    _keyboardOpen = true;
    _keyboardPassword = password;
    _keyboardSymbols = false;
    _keyboardLimit = password ? 64 : KB_MAX_CHARS;
    _keyboardBuffer = initialText.substr(0, _keyboardLimit);
    if (initialText.size() > _keyboardLimit && Notes::trail(initialText[_keyboardLimit]))
        _keyboardBuffer.resize(Notes::prev(initialText, _keyboardLimit));
    _keyboardPos = _keyboardBuffer.size();
    _keyShift = KeyShift::Off;
    _onKeyboardSend = onSend;

    // Fast partial switch for responsive typing
    EPDDriver::getInstance().setRefreshMode(RefreshMode::FastPartial);
    drawKeyboard(M5.Display);
    EPDDriver::getInstance().flushRect(0, keyboardTop(), viewWidth(), keyboardHeight());
}

void UIEngine::closeKeyboard() {
    if (_keyboardOpen) {
        _keyboardOpen = false;
        _keyboardBuffer.clear();
        _onKeyboardSend = {};
        EPDDriver::getInstance().setRefreshMode(RefreshMode::Grayscale);
        _needsFullRedraw = true;
    }
}

void UIEngine::openQuickMenu() {
    if (_keyboardOpen || _alarmPopupOpen || _meshTimePopupOpen) return;
    const auto* view = currentView();
    if (view && view->hasModal()) return;
    closeFuncDrawer();
    _quickFocus = -1;
    _quickMenuOpen = true;
    EPDDriver::getInstance().setRefreshMode(RefreshMode::Grayscale);
    _needsFullRedraw = true;
}

void UIEngine::closeQuickMenu() {
    if (_quickMenuOpen) {
        finishQuickStep();
        _quickRadioHold = QuickRadio::None;
        _quickMenuOpen = false;
        EPDDriver::getInstance().setRefreshMode(RefreshMode::Grayscale);
        requestFullRefresh();
    }
}

void UIEngine::openFuncDrawer() {
    if (_funcDrawerOpen) return;
    closeQuickMenu();
    for (size_t i = 0; i < NUM_APPS; ++i)
        if (HardwareProfile::apps[i].viewIndex == _currentViewIndex) _drawerFocus = i;
    _funcDrawerOpen = true;
    _needsFullRedraw = true;
}

void UIEngine::closeFuncDrawer() {
    if (_funcDrawerOpen) {
        _funcDrawerOpen = false;
        EPDDriver::getInstance().setRefreshMode(RefreshMode::Grayscale);
        requestFullRefresh();
    }
}

void UIEngine::submitKeyboard() {
    auto send = std::move(_onKeyboardSend);
    const auto text = std::move(_keyboardBuffer);
    closeKeyboard();
    if (send) send(text);
}

void UIEngine::editKeyboard(Keyboard::Key key) {
    auto& text = _keyboardBuffer;
    auto& pos = _keyboardPos;
    switch (key.code) {
        case 41: closeKeyboard(); return;
        case 40: case 88: submitKeyboard(); return;
        case 74: pos = 0; break;
        case 77: pos = text.size(); break;
        case 80: pos = key.ctrl() ? Notes::word(text, pos, false) : Notes::prev(text, pos); break;
        case 79: pos = key.ctrl() ? Notes::word(text, pos, true) : Notes::next(text, pos); break;
        case 42: {
            size_t before = Notes::prev(text, pos);
            text.erase(before, pos - before);
            pos = before;
            break;
        }
        case 76: text.erase(pos, Notes::next(text, pos) - pos); break;
        default: {
            auto input = key.italian();
            if (input.empty() || text.size() + input.size() > _keyboardLimit) return;
            text.insert(pos, input);
            pos += input.size();
        }
    }
    drawKeyboardPreview(M5.Display);
    EPDDriver::getInstance().flushRect(KB_BOX_X, previewY(), previewWidth(), KB_BOX_H);
}

void UIEngine::dispatchKey(Keyboard::Key key) {
    auto* view = currentView();
    if (_alarmPopupOpen || _meshTimePopupOpen || !view) return;
    if (key.code == Keyboard::LightUp || key.code == Keyboard::LightDown ||
        key.code == 58 || key.code == 59) {
        auto& settings = SettingsService::getInstance();
        const int delta = key.code == Keyboard::LightUp || key.code == 59 ? 10 : -10;
        int value = std::min(100, std::max(0, int(settings.getFrontlight()) + delta));
        if (value != settings.getFrontlight()) {
            settings.setFrontlight(value);
            BSP::getInstance().setFrontlight(value);
            _lightSaveAt = millis() + 800;
            if (_quickMenuOpen) _needsQuickRedraw = true;
        }
        return;
    }
    if (_keyboardOpen) {
        editKeyboard(key);
        return;
    }
    if (key.code == 227 && !view->hasModal()) {
        if (_funcDrawerOpen) closeFuncDrawer();
        else openFuncDrawer();
        return;
    }
    if (_funcDrawerOpen) {
        int i = int(_drawerFocus);
        switch (key.code) {
            case 41: closeFuncDrawer(); return;
            case 40: case 88: selectApp(_drawerFocus); return;
            case 79: ++i; break;
            case 80: --i; break;
            case 81: i += drawerColumns(); break;
            case 82: i -= drawerColumns(); break;
            case 43: i += key.shift() ? -1 : 1; break;
            case 74: i = 0; break;
            case 77: i = NUM_APPS - 1; break;
            default: return;
        }
        if (i >= 0 && i < int(NUM_APPS) && i != int(_drawerFocus)) {
            _drawerFocus = i;
        }
        return;
    }
    if (_quickMenuOpen) {
        if (key.code == 41) {
            closeQuickMenu();
        } else if (key.code == 43 || (key.code >= 79 && key.code <= 82)) {
            const int delta = key.code == 80 || key.code == 82 || (key.code == 43 && key.shift()) ? -1 : 1;
            _quickFocus = _quickFocus < 0 ? 6 : (_quickFocus + delta + 10) % 10;
            _needsQuickRedraw = true;
        } else if ((key.code == 40 || key.code == 88) && _quickFocus > 0) {
            // Leave power-off touch-only to avoid an accidental shutdown.
            if (_quickFocus < 6) {
                handleQuickMenuTouch(keyboardClick(quickX(_quickFocus) + 10, quickY(_quickFocus) + 10));
            } else {
                _quickStep = _quickFocus == 6 ? QuickStep::Dimmer : _quickFocus == 7 ? QuickStep::Brighter :
                             _quickFocus == 8 ? QuickStep::Quieter : QuickStep::Louder;
                applyQuickStep();
                finishQuickStep();
            }
            _needsQuickRedraw = true;
        }
        return;
    }
    const bool modal = view->hasModal();
    view->onKey(key);
    if (landscape() && modal && !view->hasModal()) requestFullRefresh();
}

void UIEngine::updateRotation(uint32_t now) {
    static Notes::Orientation orientation;
    static uint32_t sampleAt = 0;
    static bool sampling = false;
    auto& bsp = BSP::getInstance();
    auto& display = M5.Display;
    auto& touch = TouchManager::getInstance();
    const bool enabled = SettingsService::getInstance().autoRotate();
    if (!enabled && sampling) {
        bsp.stopAcceleration();
        sampling = false;
    }
    if (touch.isPressed() || touch.hasEvent() || display.displayBusy()) return;
    int rotation = display.getRotation();
    if (!enabled) {
        orientation = {};
        rotation = 0;
    } else {
        if (int32_t(now - sampleAt) < 0) return;
        if (!sampling) {
            sampling = bsp.startAcceleration();
            sampleAt = now + (sampling ? 60 : 3000);
            if (!sampling) orientation = {};
            return;
        }
        float x, y, z;
        const bool ok = bsp.readAcceleration(x, y, z);
        bsp.stopAcceleration();
        sampling = false;
        sampleAt = now + 190;
        if (!ok) {
            orientation = {};
            return;
        }
        rotation = orientation.sample(x, y, z, rotation);
    }
    if (rotation == display.getRotation()) return;
    display.setRotation(rotation);
    ESP_LOGI(TAG, "BMI270 rotation=%d panel=%dx%d", rotation, display.width(), display.height());
    _needsFullRedraw = true;
}

void UIEngine::update() {
    uint32_t now = millis();

    // An alarm started or ended ringing: the popup follows the service state. The full redraw puts
    // the popup over the current screen (or removes it).
    const bool ringing = AlarmService::getInstance().isRinging();
    if (AlarmService::getInstance().saveFailed() != _alarmSaveFailed) {
        _alarmSaveFailed = AlarmService::getInstance().saveFailed();
        _needsFullRedraw = true;
    }
    if (ringing != _alarmPopupOpen) {
        _alarmPopupOpen = ringing;
        _needsFullRedraw = true;
    }

    auto& settings = SettingsService::getInstance();
    auto* view = currentView();
#if MONOMESH_HAS_LORA
    const bool showMeshTime = MeshService::getInstance().getPendingMeshTime() && !_keyboardOpen && !_quickMenuOpen &&
                              !_funcDrawerOpen && !(view && view->hasModal());
    if (showMeshTime != _meshTimePopupOpen) {
        _meshTimePopupOpen = showMeshTime;
        _needsFullRedraw = true;
    }
#endif

    const bool notes = _currentViewIndex == NOTES_VIEW_INDEX;
    if (_lightSaveAt && int32_t(now - _lightSaveAt) >= 0) {
        _lightSaveAt = 0;
        settings.saveConfig(false);
    }
    const bool connectedKeyboard = Keyboard::connected();
    if (physicalKeyboard != connectedKeyboard) {
        physicalKeyboard = connectedKeyboard;
        if (_keyboardOpen || _currentViewIndex == MIC_VIEW_INDEX || (settings.showNavBar() && settings.hideNavOnKey())) {
            _needsFullRedraw = true;
            return;
        }
    }
    const int previousRotation = M5.Display.getRotation();
    updateRotation(now);
    // Rebuild page geometry and map buffers before dispatching input in the new coordinates.
    if (previousRotation != M5.Display.getRotation()) return;
    Keyboard::Key key;
    for (int n = 0; n < 128 && Keyboard::read(key); ++n) {
        dispatchKey(key);
        if (currentView() != view) break;
    }
    if (currentView() != view) return;

    // Update current active view. Skipped while the function drawer is up (the panel covers the
    // whole content area, and a view that repaints itself asynchronously (the map's settle pass)
    // would otherwise draw over it), while the alarm popup owns the screen, and while the quick menu
    // is open (same overlay-owns-the-panel rule: the map used to paint over the menu).
    // ADS-B paints in render() after physical button and touch dispatch, and never underneath
    // an overlay. Keep the existing update order for other views.
    // Notes can autosave without painting over a menu.
    if (!_alarmPopupOpen && !_meshTimePopupOpen && (notes || (!_funcDrawerOpen && !_quickMenuOpen)) &&
        view && !isAdsbViewVisible()) {
        view->update();
    }

    // Refresh status bar once per minute or when unread/activity state changes
    static int lastMinute = -1;
    int hour = 0, minute = 0, second = 0;
    BSP::getInstance().getRtcTime(hour, minute, second);
    if (minute != lastMinute) {
        lastMinute = minute;
        _needsStatusRedraw = true;
    }

    // Immediate detection of battery charging state change
    BatteryState curBat = BSP::getInstance().getBatteryState();
    if (curBat.isCharging != _lastChargingState) {
        _lastChargingState = curBat.isCharging;
        _needsStatusRedraw = true;
    }

    const auto& connectivity = ConnectivityService::getInstance();
#if MONOMESH_HAS_LORA
    const auto& radio = MeshService::getInstance();
    const uint8_t radioIcons = (radio.isRadioActive() ? 1 : 0) | (radio.radioStartFailed() ? 16 : 0) |
#else
    const uint8_t radioIcons =
#endif
                               (connectivity.wifiEnabled() ? 2 : 0) |
                               (connectivity.bluetoothEnabled() ? 4 : 0) |
                               (connectivity.wifiConnected() ? 8 : 0);
    if (_lastRadioIcons != radioIcons) {
        _lastRadioIcons = radioIcons;
        _needsStatusRedraw = true;
        _needsQuickRedraw = _quickMenuOpen;
    }

#if MONOMESH_HAS_LORA
    // Radio activity icon: follow TX/RX in near real time (MeshService clears the flags ~2 s after
    // the last activity, so otherwise the icon would only move at the minute change).
    const bool rxActive = MeshService::getInstance().isRxActive();
    const bool txActive = MeshService::getInstance().isTxActive();
    if (rxActive != _lastRxActive || txActive != _lastTxActive) {
        _lastRxActive = rxActive;
        _lastTxActive = txActive;
        _needsStatusRedraw = true;
    }
#endif

    if (_quickMenuOpen && !_alarmPopupOpen && !_alarmPopupSwallow) {
        updateQuickStep(now);
        updateQuickRadioHold(now);
    } else {
        finishQuickStep();
        _quickRadioHold = QuickRadio::None;
    }

    // Check touch events
    if (TouchManager::getInstance().hasEvent()) {
        TouchEvent ev = TouchManager::getInstance().popEvent();
        if (M5.Display.getRotation()) {
            // FT6336 reports portrait coordinates. Classify system edges in display space.
            const int r = M5.Display.getRotation();
            int x = ev.x, y = ev.y, sx = ev.startX, sy = ev.startY;
            Notes::rotateTouch(r, x, y);
            Notes::rotateTouch(r, sx, sy);
            ev.x = x;
            ev.y = y;
            ev.startX = sx;
            ev.startY = sy;
            using Type = TouchEventType;
            if (ev.type == Type::SwipeLeft || ev.type == Type::SwipeRight ||
                ev.type == Type::SwipeUp || ev.type == Type::SwipeDown) {
                ev.type = abs(x - sx) > abs(y - sy) ? (x > sx ? Type::SwipeRight : Type::SwipeLeft)
                                                    : (y > sy ? Type::SwipeDown : Type::SwipeUp);
            }
        }
#if MONOMESH_HAS_LORA
        if (isAdsbViewVisible()) _adsbLastTouchAt = now;
#endif

        // The finger that opened Settings may still be down over an interactive control.
        if (_swallowQuickRadioRelease) {
            if (ev.type != TouchEventType::Move) _swallowQuickRadioRelease = false;
            if (ev.type != TouchEventType::Down) return;
        }

        // 0. The alarm popup is the topmost overlay: any tap stops the alarm. _alarmPopupSwallow keeps
        // consuming the rest of the gesture after the dismissal (see handleAlarmPopupTouch).
        if (_alarmPopupOpen || _alarmPopupSwallow) {
            handleAlarmPopupTouch(ev);
            return;
        }

#if MONOMESH_HAS_LORA
        if (_meshTimePopupOpen) {
            if (ev.type == TouchEventType::Click &&
                (SWSettings::confirmHitOk(ev) || SWSettings::confirmHitCancel(ev))) {
                MeshService::getInstance().resolveMeshTime(SWSettings::confirmHitOk(ev));
                _meshTimePopupOpen = false;
                requestFullRefresh();
            }
            return;
        }
#endif

        if (_keyboardOpen) {
            handleKeyboardTouch(ev);
            return;
        }

        if (view && view->hasModal()) {
            view->handleTouch(ev);
            if (landscape() && !view->hasModal()) requestFullRefresh();
            return;
        }

        const bool navVisible = navVisibleNow();
        const int statusBottom = settings.showStatusBar() ? STATUS_BAR_HEIGHT : 0;
        const int bottom = viewBottom();
        const int top = viewTop();
        const bool fromStatus = ev.startY < statusBottom;
        const bool fromTop = fromStatus || ev.startY < GESTURE_EDGE_HEIGHT;
        const bool fromNav = navVisible && ev.startY >= bottom;
        const bool fromHandle = onDrawerHandle(ev.startX, ev.startY);
        const bool fromBottom = fromHandle || fromNav || ev.startY >= M5.Display.height() - GESTURE_EDGE_HEIGHT;
        const int dy = ev.y - ev.startY;
        const bool vertical = abs(ev.x - ev.startX) < OVERLAY_SWIPE_DISTANCE;

        // Route gestures from the opposite edge before the open panel consumes them.
        const bool openDrawer = (fromHandle && ev.type == TouchEventType::Click) ||
            (fromBottom && vertical && dy <= -(fromHandle ? 50 : OVERLAY_SWIPE_DISTANCE) &&
             (ev.type == TouchEventType::SwipeUp || ev.type == TouchEventType::Up));
        if (!_funcDrawerOpen && openDrawer) {
            openFuncDrawer();
            return;
        }

        const bool openQuick = (fromStatus && ev.type == TouchEventType::Click) ||
            (fromTop && vertical && dy >= OVERLAY_SWIPE_DISTANCE &&
             (ev.type == TouchEventType::SwipeDown || ev.type == TouchEventType::Up));
        if (!_quickMenuOpen && openQuick) {
            openQuickMenu();
            return;
        }
        if (_funcDrawerOpen) {
            handleFuncDrawerTouch(ev);
            return;
        }
        if (_quickMenuOpen) {
            handleQuickMenuTouch(ev);
            return;
        }

        // A gesture reserved for an overlay must not drag the view before the finger lifts.
        if ((fromTop || fromBottom) && (ev.type == TouchEventType::Down || ev.type == TouchEventType::Move)) {
            return;
        }

        if (fromNav && ev.y >= bottom) {
            handleNavBarTouch(ev);
            return;
        }

        if (view && ev.y >= top && ev.y < bottom && ev.startY >= top && ev.startY < bottom) {
            view->handleTouch(ev);
        }
    }
}

static void drawMicMarker(M5GFX& gfx) {
    if (!UIEngine::getInstance().isMicViewVisible()) return;
    // Btn Down spans about 10 mm on the left side of the portrait panel.
    int x = 4, y = 139, x2 = 9, y2 = 230;
    Notes::rotateTouch(gfx.getRotation(), x, y);
    Notes::rotateTouch(gfx.getRotation(), x2, y2);
    gfx.fillRoundRect(std::min(x, x2), std::min(y, y2), abs(x2 - x) + 1, abs(y2 - y) + 1, 3, TFT_BLACK);
}

void UIEngine::render() {
    // Any low-power mode owns the panel (standby logo or clock face): the UI must not draw over it.
    if (BSP::getInstance().isLowPower()) return;

    auto& gfx = M5.Display;
#if MONOMESH_HAS_LORA
    const bool adsb = isAdsbViewVisible();
    if ((adsb || _adsbExitAwaitPanel) && gfx.displayBusy()) return;
    _adsbExitAwaitPanel = false;

    const auto& touch = TouchManager::getInstance();
    const bool adsbInputQuiet = !touch.isPressed() && !touch.hasEvent() &&
                                !M5.BtnA.isPressed() && !M5.BtnB.isPressed() &&
                                millis() - _adsbLastTouchAt >= 180;
    // In ADS-B, never send a background paint during a gesture. A full redraw
    // requested by navigation or an overlay is an explicit action.
    if (adsb && !_needsFullRedraw && !adsbInputQuiet) return;
#endif

    if (_needsFullRedraw) {
        _needsFullRedraw = false;
        _needsStatusRedraw = false;
        _needsNavRedraw = false;
        _needsQuickRedraw = false;

        EPDDriver::getInstance().setRefreshMode(RefreshMode::Grayscale);
        gfx.fillScreen(TFT_WHITE);

        const bool statusBarEnabled = SettingsService::getInstance().showStatusBar();
        if (statusBarEnabled) drawStatusBar(gfx);

        // Tall pickers can overlap both bars in landscape.
        if (!_keyboardOpen || physicalKeyboard) {
            if (navVisibleNow()) drawNavBar(gfx);
            else if (drawerHandleVisible()) drawDrawerHandle(gfx);
        }
        if (currentView()) currentView()->draw(gfx);
        if (_keyboardOpen) drawKeyboard(gfx);

        if (_quickMenuOpen) {
            if (!statusBarEnabled) drawStatusBar(gfx);
            drawQuickMenu(gfx);
        }

        if (_funcDrawerOpen) {
            drawFuncDrawer(gfx);
        }

#if MONOMESH_HAS_LORA
        if (_meshTimePopupOpen) {
            const time_t proposed = MeshService::getInstance().getPendingMeshTime();
            struct tm date = {};
            gmtime_r(&proposed, &date);
            char description[64];
            strftime(description, sizeof(description), "Apply mesh time?\n%Y-%m-%d %H:%M UTC", &date);
            SWSettings::confirmModal(gfx, "CLOCK CORRECTION", description);
        }
#endif

        if (_alarmPopupOpen) {
            drawAlarmPopup(gfx);
        }

        drawMicMarker(gfx);

        EPDDriver::getInstance().flush();
        return;
    }

    if (_funcDrawerOpen && !_alarmPopupOpen && _paintedDrawerFocus != _drawerFocus && !gfx.displayBusy()) {
        // Coalesce all key events from this frame. Only the two inverted cells change.
        for (size_t i : {_paintedDrawerFocus, _drawerFocus}) {
            drawDrawerCell(gfx, i);
            int x = FD_COL_X + (i % drawerColumns()) * (drawerWidth() + FD_COL_GAP);
            int y = viewBodyTop() + 8 + (i / drawerColumns()) * FD_ROW_STEP;
            EPDDriver::getInstance().flushRect(x, y, drawerWidth(), FD_CELL_H, false);
        }
        _paintedDrawerFocus = _drawerFocus;
    }

    if (_needsQuickRedraw && _quickMenuOpen && !_alarmPopupOpen) {
        _needsQuickRedraw = false;
        drawQuickMenu(gfx);
        EPDDriver::getInstance().flushRect(QM_X, QM_Y, M5.Display.width(), quickHeight());
    }

    if (landscape() && currentView() && currentView()->hasModal()) return;
    if (_needsStatusRedraw && (SettingsService::getInstance().showStatusBar() || _quickMenuOpen) &&
        !_funcDrawerOpen && !_alarmPopupOpen) {
        _needsStatusRedraw = false;
        drawStatusBar(gfx);
        drawMicMarker(gfx);
        // The quick panel covers the separator at y=43.
        EPDDriver::getInstance().flushRect(0, 0, gfx.width(), _quickMenuOpen ? QM_Y : STATUS_BAR_HEIGHT);
    }

    if (_needsNavRedraw && navVisibleNow() &&
        !_keyboardOpen && !_quickMenuOpen && !_funcDrawerOpen && !_alarmPopupOpen && !_meshTimePopupOpen) {
        _needsNavRedraw = false;
        drawNavBar(gfx);
        drawMicMarker(gfx);
        EPDDriver::getInstance().flushRect(0, navTop(), gfx.width(), NAV_BAR_HEIGHT);
    }
#if MONOMESH_HAS_LORA
    if (adsb && adsbInputQuiet && !_keyboardOpen && !_quickMenuOpen && !_funcDrawerOpen &&
        !_alarmPopupOpen && !_alarmPopupSwallow && !_meshTimePopupOpen && !_swallowQuickRadioRelease) {
        // The view checks BUSY again in case a status/navbar flush just started.
        if (auto* view = currentView()) view->update();
    }
#endif
}

#if MONOMESH_HAS_LORA
// One arrow of the RX/TX indicator: pointing up (TX) or down (RX). Drawn as a single closed
// outline (head and shaft are one piece: the barbs close onto the shaft walls, no detached bar and
// chevron), and filled solid while that direction is active.
static void drawRadioArrow(M5GFX& gfx, int cx, int cy, bool up, bool active, uint16_t color) {
    const int barbHalf = 6;   // head: 13 px wide
    const int shaftHalf = 2;  // shaft: 5 px wide
    const int yTop = up ? (cy - 10) : (cy + 10);
    const int yBarb = up ? (cy - 1) : (cy + 1);
    const int yBottom = up ? (cy + 10) : (cy - 10);
    const int yShaft = (yBarb < yBottom) ? yBarb : yBottom;
    const int shaftH = ((yBottom > yBarb) ? (yBottom - yBarb) : (yBarb - yBottom)) + 1;

    if (active) {
        gfx.fillRect(cx - shaftHalf, yShaft, 2 * shaftHalf + 1, shaftH, color);
        gfx.fillTriangle(cx - barbHalf, yBarb, cx + barbHalf, yBarb, cx, yTop, color);
        gfx.fillCircle(cx, yBottom, shaftHalf, color); // rounded end like the reference glyph
        return;
    }

    // Outline: head slopes, barb under-lines that join the shaft walls, then the shaft itself.
    gfx.drawLine(cx - barbHalf, yBarb, cx, yTop, color);
    gfx.drawLine(cx + barbHalf, yBarb, cx, yTop, color);
    gfx.drawFastHLine(cx - barbHalf, yBarb, barbHalf - shaftHalf + 1, color);
    gfx.drawFastHLine(cx + shaftHalf, yBarb, barbHalf - shaftHalf + 1, color);
    gfx.drawFastVLine(cx - shaftHalf, yShaft, shaftH, color);
    gfx.drawFastVLine(cx + shaftHalf, yShaft, shaftH, color);
    gfx.drawFastHLine(cx - shaftHalf, yBottom, 2 * shaftHalf + 1, color);
}

// Radio activity: down arrow (RX) on the left, up arrow (TX) on the right, to the left of the
// battery and with a gap from the charging bolt (drawn at batX - 14).
void UIEngine::drawRadioActivityIcon(M5GFX& gfx, int cx, int cy) {
    const auto& mesh = MeshService::getInstance();
    drawRadioArrow(gfx, cx - 8, cy, false, mesh.isRxActive(), TFT_BLACK);
    drawRadioArrow(gfx, cx + 8, cy, true, mesh.isTxActive(), TFT_BLACK);
}
#endif

void drawWifiIcon(M5GFX& gfx, int cx, int cy, uint16_t color, int radius, bool disconnected,
                  uint16_t background) {
    const int originY = cy + radius / 2 - 1;
    const int stroke = radius / 7;
    for (int ring = 1; ring <= 3; ++ring) {
        const int r = radius * ring / 3;
        gfx.fillArc(cx, originY, r, r - stroke, 222, 318, color);
    }
    gfx.fillCircle(cx, originY + 1, stroke + 1, color);
    if (disconnected) {
        const int dx = radius * 2 / 3;
        const int dy = radius * 3 / 5;
        // Leave a clear gap around the slash so it does not merge with the three arcs.
        for (int offset = -stroke - 1; offset <= stroke + 1; ++offset) {
            gfx.drawLine(cx - dx, cy - dy + offset, cx + dx, cy + dy + offset,
                         abs(offset) <= stroke / 2 ? color : background);
        }
    }
}

void drawBluetoothIcon(M5GFX& gfx, int cx, int cy, uint16_t color, int halfHeight) {
    const int halfWidth = halfHeight * 3 / 5;
    const int mid = halfHeight / 2;
    const int stroke = halfHeight >= 18 ? 3 : 2;
    for (int dx = 0; dx < stroke; ++dx) {
        const int x = cx + dx - stroke / 2;
        gfx.drawFastVLine(x, cy - halfHeight, 2 * halfHeight + 1, color);
        gfx.drawLine(x, cy - halfHeight, x + halfWidth, cy - mid, color);
        gfx.drawLine(x + halfWidth, cy - mid, x - halfWidth, cy + mid, color);
        gfx.drawLine(x - halfWidth, cy - mid, x + halfWidth, cy + mid, color);
        gfx.drawLine(x + halfWidth, cy + mid, x, cy + halfHeight, color);
    }
}

void UIEngine::drawStatusBar(M5GFX& gfx) {
    gfx.fillRect(0, 0, gfx.width(), STATUS_BAR_HEIGHT, TFT_WHITE);

    // 1. RTC Time (HH:MM) - size 2.5, shifted down (the GLCD glyphs only occupy rows 0..6 of the
    // 8-row cell, so a "middle" datum would leave them visibly high in the 44 px bar) and aligned
    // with the header text below.
    int hour = 0, minute = 0, second = 0;
    BSP::getInstance().getRtcTime(hour, minute, second);
    char timeStr[16];
    snprintf(timeStr, sizeof(timeStr), "%02d:%02d", hour, minute);
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    gfx.setTextDatum(textdatum_t::middle_left);
    gfx.setTextSize(2.5f);
    gfx.drawString(timeStr, 18, 25);

    const auto& connectivity = ConnectivityService::getInstance();
    int iconX = gfx.width() - 120;
#if MONOMESH_HAS_LORA
    if (MeshService::getInstance().isRadioActive()) {
        drawRadioActivityIcon(gfx, iconX, 23);
        iconX -= 37;
    }
#endif
    if (connectivity.wifiEnabled()) {
        drawWifiIcon(gfx, iconX, 23, TFT_BLACK, 20, !connectivity.wifiConnected());
        iconX -= 37;
    }
    if (connectivity.bluetoothEnabled()) drawBluetoothIcon(gfx, iconX, 23, TFT_BLACK);

    if (_alarmSaveFailed || SettingsService::getInstance().settingsSaveFailed()) {
        gfx.setTextSize(1);
        gfx.setTextDatum(textdatum_t::middle_left);
        gfx.drawString(_alarmSaveFailed ? "ALARM SAVE ERR" : "SAVE FAILED", 110, 24);
    }

#if MONOMESH_HAS_LORA
    // 3. Notification Badge - width follows the text: "[100]" in size 2 is 60 px and used to spill
    // out of the fixed 42 px box.
    uint32_t unread = MeshService::getInstance().getUnreadCount();
    if (unread > 0) {
        int badgeX = 200;
        char bStr[8];
        if (unread > 99) {
            snprintf(bStr, sizeof(bStr), "[99+]");
        } else {
            snprintf(bStr, sizeof(bStr), "[%u]", (unsigned)unread);
        }
        gfx.setTextColor(TFT_WHITE, TFT_BLACK);
        gfx.setTextDatum(textdatum_t::middle_center);
        gfx.setTextSize(2);
        const int badgeW = gfx.textWidth(bStr) + 10;
        gfx.fillRoundRect(badgeX, 10, badgeW, 26, 4, TFT_BLACK);
        gfx.drawString(bStr, badgeX + badgeW / 2, 24);
    }
#endif

    // 4. Battery State (Only icon with discrete ticks, NO percentage). A few px larger than before
    // and nudged down like the clock, so it reads centred in the bar; the bolt stays on its left.
    BatteryState bat = BSP::getInstance().getBatteryState();
    // Critically low cell: the icon goes inverted, so the warning shows up on any screen without
    // stealing space from the views. The cutoff itself lives in main.cpp.
    const bool lowBattery = !bat.isCharging && bat.voltageMv > 0 &&
                            bat.voltageMv <= BSP::LOW_BATTERY_WARN_MV;
    int batX = gfx.width() - 76;   // cluster shifted 6px left: battery terminal ends at x=466, flush with the
                      // right edge of the list cards/bubbles (the clock on the left does not move)
    int batY = 10;
    int batW = 58;
    int batH = 26;

    if (lowBattery) {
        gfx.fillRoundRect(batX, batY, batW, batH, 3, TFT_BLACK);
        gfx.fillRect(batX + batW, batY + (batH - 12) / 2, 4, 12, TFT_BLACK); // battery terminal
    } else {
        gfx.drawRoundRect(batX, batY, batW, batH, 3, TFT_BLACK);
        gfx.fillRect(batX + batW, batY + (batH - 12) / 2, 4, 12, TFT_BLACK); // battery terminal
    }

    // Draw 4 discrete battery level bars (ticks)
    int numBars = 0;
    if (bat.percentage >= 80) numBars = 4;
    else if (bat.percentage >= 55) numBars = 3;
    else if (bat.percentage >= 30) numBars = 2;
    else if (bat.percentage >= 10) numBars = 1;

    int barW = 10;
    int barH = 18;
    int barGap = 2;
    int barStartX = batX + 6; // centred inside the 2 px border (54 - 46) / 2
    int barStartY = batY + 4;

    for (int b = 0; b < numBars; ++b) {
        gfx.fillRect(barStartX + b * (barW + barGap), barStartY, barW, barH,
                     lowBattery ? TFT_WHITE : TFT_BLACK);
    }

    // Charging indicator (sleek, symmetrical lightning bolt placed just left of the battery icon)
    if (bat.isCharging) {
        drawChargingBolt(gfx, batX - 14, batY + batH / 2);
    }
}

// Minimal filled cog (settings): a solid body, eight rounded teeth and a round hole, like the
// classic Material gear. Drawn with primitives only, so it stays readable at the nav-bar size and
// can be inverted (fg/bg) on the active tab.
void drawGearIcon(M5GFX& gfx, int cx, int cy, uint16_t color, uint16_t bg, int radius) {
    const int bodyR = (radius * 74) / 100;
    const int holeR = (radius * 34) / 100;
    const int halfW = (radius * 29) / 100; // tooth half-width (and tip rounding radius)
    for (int k = 0; k < 8; ++k) {
        const float a = k * 0.7853982f; // 45 degrees
        const float ca = cosf(a), sa = sinf(a);
        const int baseR = bodyR - 1;
        const int tipR = radius - halfW;
        for (int off = -halfW; off <= halfW; ++off) {
            const int bx = cx + (int)lroundf(ca * baseR) - (int)lroundf(sa * off);
            const int by = cy + (int)lroundf(sa * baseR) + (int)lroundf(ca * off);
            const int tx = cx + (int)lroundf(ca * tipR) - (int)lroundf(sa * off);
            const int ty = cy + (int)lroundf(sa * tipR) + (int)lroundf(ca * off);
            gfx.drawLine(bx, by, tx, ty, color);
        }
        // Rounded tip
        gfx.fillCircle(cx + (int)lroundf(ca * tipR), cy + (int)lroundf(sa * tipR), halfW, color);
    }
    gfx.fillCircle(cx, cy, bodyR, color);
    gfx.fillCircle(cx, cy, holeR, bg);
}

// fg = icon colour, bg = colour of the button behind it (used for the "holes" so the icon can also
// be drawn inverted on the active tab).
static void drawNavIcon(M5GFX& gfx, int index, int cx, int cy, uint16_t color, uint16_t bg) {
    switch (index) {
#if MONOMESH_HAS_LORA
        case 0: { // CHAT: Speech bubble
            gfx.drawRoundRect(cx - 16, cy - 12, 32, 22, 5, color);
            gfx.drawRoundRect(cx - 15, cy - 11, 30, 20, 4, color);
            gfx.fillTriangle(cx - 10, cy + 9, cx - 4, cy + 9, cx - 12, cy + 16, color);
            gfx.fillRoundRect(cx - 10, cy - 6, 20, 3, 1, color);
            gfx.fillRoundRect(cx - 10, cy, 14, 3, 1, color);
            break;
        }
        case 1: { // NODI: Mesh Network of 3 connected nodes
            gfx.drawLine(cx, cy - 10, cx - 12, cy + 9, color);
            gfx.drawLine(cx + 1, cy - 10, cx - 11, cy + 9, color);
            gfx.drawLine(cx, cy - 10, cx + 12, cy + 9, color);
            gfx.drawLine(cx - 1, cy - 10, cx + 11, cy + 9, color);
            gfx.drawLine(cx - 12, cy + 9, cx + 12, cy + 9, color);
            gfx.drawLine(cx - 12, cy + 10, cx + 12, cy + 10, color);
            gfx.fillCircle(cx, cy - 10, 5, color);
            gfx.fillCircle(cx - 12, cy + 9, 5, color);
            gfx.fillCircle(cx + 12, cy + 9, 5, color);
            break;
        }
#endif
        case 2: { // MAPPA: Compass with dial & needle
            gfx.drawCircle(cx, cy, 14, color);
            gfx.drawCircle(cx, cy, 13, color);
            gfx.drawFastVLine(cx, cy - 14, 3, color);
            gfx.drawFastVLine(cx, cy + 12, 3, color);
            gfx.drawFastHLine(cx - 14, cy, 3, color);
            gfx.drawFastHLine(cx + 12, cy, 3, color);
            gfx.fillTriangle(cx, cy - 10, cx - 4, cy + 1, cx + 4, cy + 1, color);
            gfx.drawTriangle(cx, cy + 10, cx - 4, cy - 1, cx + 4, cy - 1, color);
            gfx.fillCircle(cx, cy, 2, color);
            break;
        }
        case 3: { // SET: minimal cog / gear
            drawGearIcon(gfx, cx, cy, color, bg);
            break;
        }
        case 4: { // ALARM: clock face with bells and feet
            gfx.drawCircle(cx, cy + 3, 12, color);
            gfx.drawCircle(cx, cy + 3, 11, color);
            gfx.fillRect(cx - 2, cy - 4, 4, 9, color);
            gfx.fillRect(cx - 1, cy + 1, 7, 4, color);
            gfx.fillCircle(cx - 10, cy - 9, 4, color);
            gfx.fillCircle(cx + 10, cy - 9, 4, color);
            gfx.fillRect(cx - 14, cy + 13, 6, 3, color);
            gfx.fillRect(cx + 8, cy + 13, 6, 3, color);
            break;
        }
        case 5: { // CALC: calculator body with screen and keys
            gfx.drawRoundRect(cx - 14, cy - 17, 28, 34, 4, color);
            gfx.drawRoundRect(cx - 13, cy - 16, 26, 32, 3, color);
            gfx.fillRect(cx - 9, cy - 12, 18, 7, color);
            for (int row = 0; row < 2; ++row) {
                for (int col = 0; col < 3; ++col) {
                    gfx.fillRect(cx - 10 + col * 8, cy + 1 + row * 7, 5, 4, color);
                }
            }
            break;
        }
        case 6: { // MIC: voice waveform
            constexpr int BAR_WIDTH = 4;
            constexpr int BAR_SPACING = 6;
            constexpr int HEIGHTS[] = {6, 14, 24, 34, 20, 12, 6};
            int x = cx - 3 * BAR_SPACING - BAR_WIDTH / 2;
            for (const int height : HEIGHTS) {
                gfx.fillRoundRect(x, cy - height / 2, BAR_WIDTH, height, BAR_WIDTH / 2, color);
                x += BAR_SPACING;
            }
            break;
        }
        case 8: {
            gfx.drawRoundRect(cx - 13, cy - 16, 27, 33, 3, color);
            for (int dy = -9; dy <= 9; dy += 6) gfx.fillRect(cx - 8, cy + dy, 16, 2, color);
            break;
        }
#if MONOMESH_HAS_LORA
        case 7: { // ADS-B: aircraft silhouette
            gfx.fillRoundRect(cx - 2, cy - 17, 5, 34, 2, color);
            gfx.fillTriangle(cx, cy - 7, cx - 16, cy + 6, cx, cy + 3, color);
            gfx.fillTriangle(cx, cy - 7, cx + 16, cy + 6, cx, cy + 3, color);
            gfx.fillTriangle(cx, cy + 8, cx - 8, cy + 14, cx, cy + 13, color);
            gfx.fillTriangle(cx, cy + 8, cx + 8, cy + 14, cx, cy + 13, color);
            break;
        }
#endif
    }
}

void UIEngine::drawNavBar(M5GFX& gfx) {
    gfx.fillRect(0, navTop(), gfx.width(), NAV_BAR_HEIGHT, TFT_WHITE);

    for (size_t i = 0; i < NUM_NAV_ITEMS; ++i) {
        const int viewIndex = _navHistory[i];
        bool isActive = (viewIndex == _currentViewIndex);

        const int bx = navItemX(i);
        // The tab we are on is drawn inverted (black background, white icon) so the current view is
        // obvious at a glance.
        const uint16_t bg = isActive ? TFT_BLACK : TFT_WHITE;
        const uint16_t fg = isActive ? TFT_WHITE : TFT_BLACK;
        gfx.drawRoundRect(bx, navTop(), navItemWidth(), 62, 5, TFT_BLACK);
        gfx.fillRoundRect(bx + 1, navTop() + 1, navItemWidth() - 2, 60, 4, bg);

        int cx = bx + navItemWidth() / 2;
        int cy = navTop() + 31;
        drawNavIcon(gfx, viewIndex, cx, cy, fg, bg);
    }
}

bool UIEngine::handleNavBarTouch(const TouchEvent& ev) {
    if (ev.type != TouchEventType::Click && ev.type != TouchEventType::Up) return false;

    for (size_t i = 0; i < NUM_NAV_ITEMS; ++i) {
        const int bx = navItemX(i);
        if (ev.x >= bx && ev.x < bx + navItemWidth()) {
            int target = _navHistory[i];
            if (target == _currentViewIndex) {
                // Tapping the tab of the view already on screen returns to its root page (chat
                // conversation list, settings category list).
                _views[_currentViewIndex]->resetToRoot();
            } else {
                setView(target);
            }
            _needsNavRedraw = true;
            return true;
        }
    }
    return false;
}

void UIEngine::drawKeyboardPreview(M5GFX& gfx) {
    // Input preview box (Y: 434..480, H: 46 px)
    gfx.drawRoundRect(KB_BOX_X, previewY(), previewWidth(), KB_BOX_H, 5, TFT_BLACK);
    gfx.fillRoundRect(KB_BOX_X + 2, previewY() + 2, previewWidth() - 4, KB_BOX_H - 4, 4, TFT_LIGHTGRAY);
    gfx.setTextColor(TFT_BLACK, TFT_LIGHTGRAY);
    gfx.setTextDatum(textdatum_t::middle_left);
    gfx.setTextSize(2);
    const bool showSymbols = _keyboardPassword && !physicalKeyboard;
    const int maxTextPx = showSymbols ? symbolsX() - 26 : previewWidth() - 20;
    const auto raw = _keyboardPassword ? std::string(_keyboardBuffer.size(), '*') : _keyboardBuffer;
    const auto window = ChatText::preview(raw, _keyboardPos, maxTextPx / TEXT_CELL_WIDTH);
    char candidate[KB_MAX_CHARS + 2];
    sanitizeDisplayText(window.c_str(), candidate, sizeof(candidate));
    for (char* q = candidate; *q; ++q) if (*q == '\n') *q = ' ';
    std::string shown = _keyboardPassword && _keyboardBuffer.empty() ? "Wi-Fi password" : candidate;
    drawTextCells(gfx, shown, 16, previewY() + 23);
    if (showSymbols) {
        gfx.drawRoundRect(symbolsX(), previewY() + 4, 88, KB_BOX_H - 8, 4, TFT_BLACK);
        gfx.setTextDatum(textdatum_t::middle_center);
        gfx.drawString(_keyboardSymbols ? "ABC" : "SYM", symbolsX() + 44, previewY() + 23);
    }
}

void UIEngine::drawKeyboard(M5GFX& gfx) {
    // Full keyboard occupies Y: 430..799 (covers the nav bar).
    gfx.fillRect(0, keyboardTop(), viewWidth(), keyboardHeight(), TFT_WHITE);
    drawKeyboardPreview(gfx);

    if (physicalKeyboard) return;
    TouchKeys::draw(gfx, viewWidth(), keyboardTop() + 58, keyboardStep(), _keyShift != KeyShift::Off, _keyboardSymbols);

    // Row 4: [MAIUSC], [ SPAZIO ], [ INVIA ] (Y: 728..786, H: 58 px)
    // Tap cycles shift: off -> one-shot -> caps lock -> off. The close action moved to the usual
    // gestures (swipe right, or tap above the keyboard).
    int r4H = keyboardStep() - 2;
    const bool lock = (_keyShift == KeyShift::Lock);
    gfx.drawRoundRect(10, keyboardBottomRow(), 100, r4H, 5, TFT_BLACK);
    gfx.fillRoundRect(11, keyboardBottomRow() + 1, 98, r4H - 2, 4, lock ? TFT_BLACK : TFT_WHITE);
    {
        const int cx = 60;
        const int cy = keyboardBottomRow() + r4H / 2 + 2;
        const uint16_t fg = lock ? TFT_WHITE : TFT_BLACK;
        // Up arrow (hollow when off, filled otherwise) + underline bar
        gfx.fillTriangle(cx - 11, cy - 2, cx + 11, cy - 2, cx, cy - 15, fg);
        if (_keyShift == KeyShift::Off) {
            gfx.fillTriangle(cx - 6, cy - 3, cx + 6, cy - 3, cx, cy - 9, lock ? TFT_BLACK : TFT_WHITE);
        }
        gfx.fillRect(cx - 9, cy + 1, 18, 4, fg);
        if (lock) {
            // Caps lock: a second bar marks the latched state
            gfx.fillRect(cx - 9, cy + 8, 18, 3, fg);
        }
    }

    // Space
    gfx.drawRoundRect(120, keyboardBottomRow(), viewWidth() - 244, r4H, 5, TFT_BLACK);
    gfx.fillRoundRect(121, keyboardBottomRow() + 1, viewWidth() - 246, r4H - 2, 4, TFT_WHITE);
    // The label was inheriting the LIGHTGRAY background of the backspace key: M5GFX fills each glyph
    // cell with the background colour, which showed as grey boxes behind "SPACE" on the white key.
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    gfx.drawString("SPACE", viewWidth() / 2 - 2, keyboardBottomRow() + r4H / 2);

    // Send
    gfx.drawRoundRect(viewWidth() - 114, keyboardBottomRow(), 104, r4H, 5, TFT_BLACK);
    gfx.fillRoundRect(viewWidth() - 113, keyboardBottomRow() + 1, 102, r4H - 2, 4, TFT_LIGHTGRAY);
    gfx.setTextColor(TFT_BLACK, TFT_LIGHTGRAY);
    gfx.drawString(_keyboardPassword ? "JOIN" : "SEND", viewWidth() - 62, keyboardBottomRow() + r4H / 2);
}

bool UIEngine::handleKeyboardTouch(const TouchEvent& ev) {
#ifdef MONOMESH_KEYBOARD_TIMING
    const uint32_t inputStart = micros();
#endif
    // Close with the existing right swipe or an inward edge swipe.
    if (ev.type == TouchEventType::SwipeRight || (ev.type == TouchEventType::SwipeLeft && ev.startX >= M5.Display.width() - TOUCH_EDGE_PX)) {
        closeKeyboard();
        return true;
    }

    // 2. Click outside the keyboard (Y < 430) closes the keyboard only if QuickMenu is not active
    if (!_quickMenuOpen && (ev.type == TouchEventType::Click || ev.type == TouchEventType::Up)) {
        if (ev.y >= (SettingsService::getInstance().showStatusBar() ? STATUS_BAR_HEIGHT : 0) && ev.y < keyboardTop()) {
            closeKeyboard();
            return true;
        }
    }

    if (physicalKeyboard || ev.type != TouchEventType::Click) return true; // no hidden touch keys
    if (ev.y < keyboardTop() || ev.y > M5.Display.height()) return true;
    auto redraw = [&](bool keycapsChanged) {
#ifdef MONOMESH_KEYBOARD_TIMING
        const uint32_t renderStart = micros();
#endif
        if (keycapsChanged) drawKeyboard(M5.Display);
        else drawKeyboardPreview(M5.Display);
#ifdef MONOMESH_KEYBOARD_TIMING
        const uint32_t rendered = micros();
#endif
        auto& epd = EPDDriver::getInstance();
        if (keycapsChanged) epd.flushRect(0, keyboardTop(), viewWidth(), keyboardHeight());
        else epd.flushRect(KB_BOX_X, previewY(), previewWidth(), KB_BOX_H);
#ifdef MONOMESH_KEYBOARD_TIMING
        // Neither the physical touch scan nor the panel's optical settling time.
        const uint32_t flushed = micros();
        ESP_LOGI(TAG, "keyboard %s: render=%u us, handler-to-flush-return=%u us",
                 keycapsChanged ? "full" : "preview", (unsigned)(rendered - renderStart),
                 (unsigned)(flushed - inputStart));
#endif
    };
    if (_keyboardPassword && ev.x >= symbolsX() && ev.x < viewWidth() - 12 &&
        ev.y >= previewY() && ev.y < previewY() + KB_BOX_H) {
        _keyboardSymbols = !_keyboardSymbols;
        _keyShift = KeyShift::Off;
        redraw(true);
        return true;
    }

    auto key = TouchKeys::hit(ev.x, ev.y, viewWidth(), keyboardTop() + 58, keyboardStep(), _keyShift != KeyShift::Off, _keyboardSymbols);
    if (key == "\b") {
        if (_keyboardPos) {
            size_t before = Notes::prev(_keyboardBuffer, _keyboardPos);
            _keyboardBuffer.erase(before, _keyboardPos - before);
            _keyboardPos = before;
            redraw(false);
        }
        return true;
    }
    if (!key.empty()) {
        if (_keyboardBuffer.size() + key.size() <= _keyboardLimit) {
            _keyboardBuffer.insert(_keyboardPos, key);
            _keyboardPos += key.size();
            const bool once = _keyShift == KeyShift::Once;
            if (once) _keyShift = KeyShift::Off;
            redraw(once);
        }
        return true;
    }

    // Row 4: Shift, Space, Send (Y: 728..786)
    if (ev.y >= keyboardBottomRow() && ev.y <= M5.Display.height() - 10) {
        // Shift / caps: off -> once -> lock -> off
        if (ev.x >= 10 && ev.x <= 110) {
            if (_keyboardSymbols) return true;
            switch (_keyShift) {
                case KeyShift::Off:  _keyShift = KeyShift::Once; break;
                case KeyShift::Once: _keyShift = KeyShift::Lock; break;
                case KeyShift::Lock: _keyShift = KeyShift::Off;  break;
            }
            redraw(true);
            return true;
        }
        // Space
        if (ev.x >= 120 && ev.x <= viewWidth() - 124) {
            if (_keyboardBuffer.size() >= _keyboardLimit) {
                ESP_LOGW(TAG, "Keyboard limit reached (%u characters)", (unsigned)_keyboardLimit);
                return true;
            }
            _keyboardBuffer.insert(_keyboardPos++, 1, ' ');
            redraw(false);
            return true;
        }
        // Send
        if (ev.x >= viewWidth() - 114 && ev.x <= viewWidth() - 6) {
            submitKeyboard();
            return true;
        }
    }

    return true;
}

void UIEngine::drawChargingBolt(M5GFX& gfx, int cx, int cy) {
    // Sharp symmetrical black vector lightning bolt
    gfx.fillTriangle(cx + 1, cy - 9, cx - 6, cy + 1, cx + 2, cy + 1, TFT_BLACK);
    gfx.fillTriangle(cx - 1, cy + 9, cx + 6, cy - 1, cx - 2, cy - 1, TFT_BLACK);
    gfx.fillRect(cx - 2, cy - 1, 5, 3, TFT_BLACK);
}

void UIEngine::drawPowerIcon(M5GFX& gfx, int cx, int cy, int radius) {
    // Standard power icon: Circle arc with top vertical notch
    for (int r = radius - 2; r <= radius + 1; ++r) {
        gfx.drawCircle(cx, cy, r, TFT_BLACK);
    }
    // Erase top opening notch
    gfx.fillRect(cx - 8, cy - radius - 3, 16, 12, TFT_WHITE);
    // Vertical center stroke
    gfx.fillRect(cx - 3, cy - radius - 4, 6, radius + 2, TFT_BLACK);
}

void UIEngine::drawLedIcon(M5GFX& gfx, int cx, int cy, bool active) {
    uint16_t color = active ? TFT_WHITE : TFT_BLACK;

    // LED bulb: rounded top dome + rectangular base + pins
    gfx.fillCircle(cx, cy - 4, 10, color);
    gfx.fillRect(cx - 10, cy - 4, 21, 10, color);
    gfx.fillRect(cx - 12, cy + 6, 25, 4, color);
    gfx.fillRect(cx - 6, cy + 10, 3, 9, color);
    gfx.fillRect(cx + 3, cy + 10, 3, 9, color);

    if (active) {
        // Radiant light rays around active LED
        gfx.drawLine(cx, cy - 18, cx, cy - 24, color);
        gfx.drawLine(cx - 1, cy - 18, cx - 1, cy - 24, color);
        gfx.drawLine(cx - 13, cy - 13, cx - 18, cy - 18, color);
        gfx.drawLine(cx + 13, cy - 13, cx + 18, cy - 18, color);
        gfx.drawLine(cx - 16, cy - 3, cx - 22, cy - 3, color);
        gfx.drawLine(cx + 16, cy - 3, cx + 22, cy - 3, color);
    } else {
        // Diagonal strike-through slash across disabled LED
        gfx.drawLine(cx - 16, cy + 16, cx + 16, cy - 16, TFT_BLACK);
        gfx.drawLine(cx - 16, cy + 17, cx + 16, cy - 15, TFT_BLACK);
        gfx.drawLine(cx - 16, cy + 15, cx + 16, cy - 17, TFT_BLACK);
    }
}

void UIEngine::drawSpeakerIcon(M5GFX& gfx, int cx, int cy, bool muted) {
    uint16_t color = muted ? TFT_BLACK : TFT_WHITE;

    int sx = cx - 6;
    gfx.fillRect(sx - 8, cy - 6, 6, 12, color);
    gfx.fillTriangle(sx - 3, cy - 6, sx + 5, cy - 14, sx + 5, cy + 14, color);

    if (!muted) {
        // Sound waves radiating to the right
        for (int r = 10; r <= 11; ++r) {
            gfx.drawCircle(sx + 5, cy, r, color);
        }
        for (int r = 17; r <= 18; ++r) {
            gfx.drawCircle(sx + 5, cy, r, color);
        }
        // Mask left side of wave circles
        gfx.fillRect(sx - 20, cy - 22, 25, 44, TFT_BLACK);
        // Re-fill speaker body over mask
        gfx.fillRect(sx - 8, cy - 6, 6, 12, color);
        gfx.fillTriangle(sx - 3, cy - 6, sx + 5, cy - 14, sx + 5, cy + 14, color);
    } else {
        // Muted 'X' symbol
        int xx = sx + 15;
        gfx.drawLine(xx - 5, cy - 6, xx + 5, cy + 6, color);
        gfx.drawLine(xx - 5, cy - 5, xx + 5, cy + 7, color);
        gfx.drawLine(xx - 5, cy + 6, xx + 5, cy - 6, color);
        gfx.drawLine(xx - 5, cy + 7, xx + 5, cy - 5, color);
    }
}

static uint16_t drawQuickButton(M5GFX& gfx, int x, int y, bool active) {
    gfx.drawRoundRect(x, y, quickWidth(), QM_BTN_H, 6, TFT_BLACK);
    gfx.fillRoundRect(x + 1, y + 1, quickWidth() - 2, QM_BTN_H - 2, 5,
                      active ? TFT_BLACK : TFT_WHITE);
    return active ? TFT_WHITE : TFT_BLACK;
}

static void drawQuickSun(M5GFX& gfx, int cx, int cy, uint16_t color) {
    gfx.drawCircle(cx, cy, 7, color);
    gfx.drawCircle(cx, cy, 6, color);
    for (int side : {-1, 1}) {
        gfx.fillRect(cx + (side < 0 ? -16 : 11), cy - 1, 6, 3, color);
        gfx.fillRect(cx - 1, cy + (side < 0 ? -16 : 11), 3, 6, color);
        for (int offset : {0, 1}) {
            gfx.drawLine(cx + side * 8 + offset, cy - 8, cx + side * 11 + offset, cy - 11, color);
            gfx.drawLine(cx + side * 8 + offset, cy + 8, cx + side * 11 + offset, cy + 11, color);
        }
    }
}

static void drawQuickVolume(M5GFX& gfx, int cx, int cy, uint8_t volume, uint16_t color) {
    gfx.fillRect(cx - 20, cy - 5, 11, 11, color);
    gfx.fillTriangle(cx - 15, cy, cx - 6, cy - 12, cx - 6, cy + 12, color);
    if (volume == 0) {
        for (int offset : {0, 1}) {
            gfx.drawLine(cx + 2, cy - 5 + offset, cx + 12, cy + 5 + offset, color);
            gfx.drawLine(cx + 2, cy + 5 + offset, cx + 12, cy - 5 + offset, color);
        }
    }
    for (int level = 0; level < volume; ++level) {
        const int height = 8 + 5 * level;
        gfx.fillRoundRect(cx + 1 + 6 * level, cy + 9 - height, 4, height, 1, color);
    }
}

static void drawQuickStepper(M5GFX& gfx, bool brightness, uint8_t value) {
    const int y = brightness ? quickY(0) : quickY(3);
    const int cy = y + QM_BTN_H / 2;
    const int cx = boxX(brightness) + boxWidth() / 2;
    auto drawControls = [&](uint16_t color) {
        for (int x : {stepX(brightness, false), stepX(brightness, true)}) {
            const int center = x + stepWidth() / 2;
            gfx.drawRoundRect(x, y + 6, stepWidth(), QM_STEP_H, 4, color);
            gfx.fillRect(center - 11, cy - 1, 23, 3, color);
            if (x == stepX(brightness, true)) gfx.fillRect(center - 1, cy - 11, 3, 23, color);
        }
        if (brightness) drawQuickSun(gfx, cx, cy, color);
        else drawQuickVolume(gfx, cx, cy, value, color);
    };

    gfx.fillRect(boxX(brightness), y, boxWidth(), QM_BTN_H, TFT_WHITE);
    drawControls(TFT_BLACK);
    if (brightness && value > 0) {
        int32_t clipX, clipY, clipW, clipH;
        gfx.getClipRect(&clipX, &clipY, &clipW, &clipH);
        gfx.setClipRect(boxX(brightness), y, boxWidth() * value / 100, QM_BTN_H);
        gfx.fillRoundRect(boxX(brightness), y, boxWidth(), QM_BTN_H, 6, TFT_BLACK);
        drawControls(TFT_WHITE);
        gfx.setClipRect(clipX, clipY, clipW, clipH);
    }
    gfx.drawRoundRect(boxX(brightness), y, boxWidth(), QM_BTN_H, 6, TFT_BLACK);
}

void UIEngine::drawQuickMenu(M5GFX& gfx) {
    // Panel hanging from the status bar: full-bleed (zero side margins, no side borders), square top
    // merging into the bar above, bottom closed by a thicker line with rounded corners.
    gfx.fillRect(QM_X, QM_Y, M5.Display.width(), quickHeight() - QM_R, TFT_WHITE);
    gfx.fillRoundRect(QM_X, (QM_Y + quickHeight()) - 2 * QM_R, M5.Display.width(), 2 * QM_R, QM_R, TFT_WHITE);

    // Bottom border: solid QM_T px band built as the outer rounded shape minus its white interior
    // (two fillRoundRect keep the thickness uniform around the curve), then wipe the top edge and
    // the side bands so only the bottom outline is left.
    gfx.fillRoundRect(QM_X, QM_Y, M5.Display.width(), quickHeight(), QM_R, TFT_BLACK);
    gfx.fillRoundRect(QM_X + QM_T, QM_Y, M5.Display.width() - 2 * QM_T, quickHeight() - QM_T, QM_R - QM_T, TFT_WHITE);
    gfx.fillRect(QM_X, QM_Y, M5.Display.width(), QM_R + 1, TFT_WHITE);
    gfx.fillRect(QM_X, QM_Y + QM_R + 1, QM_T, quickHeight() - 2 * QM_R - 2, TFT_WHITE);
    gfx.fillRect(QM_X + M5.Display.width() - QM_T, QM_Y + QM_R + 1, QM_T, quickHeight() - 2 * QM_R - 2, TFT_WHITE);

    const auto& settings = SettingsService::getInstance();
    const auto& connectivity = ConnectivityService::getInstance();
    const auto& bsp = BSP::getInstance();
    auto center = [](int i) { return quickX(i) + quickWidth() / 2; };
    const int row1Center = quickY(0) + QM_BTN_H / 2;
    const int row2Center = quickY(3) + QM_BTN_H / 2;
    drawQuickButton(gfx, quickX(0), quickY(0), false);
    drawPowerIcon(gfx, center(0), row1Center, 20);
#if MONOMESH_HAS_LORA
    const auto loraColor = drawQuickButton(gfx, quickX(1), quickY(1), MeshService::getInstance().isRadioActive());
    if (MeshService::getInstance().radioStartFailed()) {
        gfx.setTextDatum(textdatum_t::middle_center);
        gfx.setTextColor(TFT_BLACK, TFT_WHITE);
        gfx.setTextSize(2);
        gfx.drawString("RF !", center(1), row1Center);
    } else {
        drawRadioArrow(gfx, center(1) - 8, row1Center, false, true, loraColor);
        drawRadioArrow(gfx, center(1) + 8, row1Center, true, true, loraColor);
    }
#else
    drawQuickButton(gfx, quickX(1), quickY(1), false);
    drawGearIcon(gfx, center(1), row1Center, TFT_BLACK, TFT_WHITE, 20);
#endif
    const bool wifiOn = connectivity.wifiEnabled();
    const auto wifiColor = drawQuickButton(gfx, quickX(2), quickY(2), wifiOn);
    drawWifiIcon(gfx, center(2), row1Center, wifiColor, 30, wifiOn && !connectivity.wifiConnected(),
                 wifiOn ? TFT_BLACK : TFT_WHITE);

    const uint8_t volume = bsp.getBuzzerVolume();
#if MONOMESH_HAS_LORA
    const bool ledActive = bsp.getLedNotifications();
    drawQuickButton(gfx, quickX(3), quickY(3), ledActive);
    drawLedIcon(gfx, center(3), row2Center, ledActive);
#else
    drawQuickButton(gfx, quickX(3), quickY(3), false);
    gfx.drawArc(center(3), row2Center, 18, 15, 20, 320, TFT_BLACK);
    gfx.fillTriangle(center(3) + 17, row2Center - 6, center(3) + 5, row2Center - 8,
                     center(3) + 17, row2Center - 18, TFT_BLACK);
#endif
    drawQuickButton(gfx, quickX(4), quickY(4), volume > 0);
    drawSpeakerIcon(gfx, center(4), row2Center, volume == 0);
    drawBluetoothIcon(gfx, center(5), row2Center,
                      drawQuickButton(gfx, quickX(5), quickY(5), connectivity.bluetoothEnabled()), 20);

    drawQuickStepper(gfx, true, settings.getFrontlight());
    drawQuickStepper(gfx, false, volume);
    if (_quickFocus >= 0) {
        const bool button = _quickFocus < 6;
        const int x = button ? quickX(_quickFocus) : stepX(_quickFocus < 8, _quickFocus % 2);
        const int y = quickY(button ? _quickFocus : _quickFocus < 8 ? 0 : 3);
        gfx.fillRect(x, y + QM_BTN_H + 2, button ? quickWidth() : stepWidth(), 4, TFT_BLACK);
    }
}

UIEngine::QuickStep UIEngine::quickStepAt(int x, int y) {
    for (bool light : {true, false}) {
        int top = quickY(light ? 0 : 3) + 6;
        if (y < top || y >= top + QM_STEP_H) continue;
        for (bool plus : {true, false}) {
            int left = stepX(light, plus);
            if (x >= left && x < left + stepWidth())
                return light ? (plus ? QuickStep::Brighter : QuickStep::Dimmer)
                             : (plus ? QuickStep::Louder : QuickStep::Quieter);
        }
    }
    return QuickStep::None;
}

void UIEngine::updateQuickStep(uint32_t now) {
    if (_quickStep == QuickStep::None) return;
    auto& touch = TouchManager::getInstance();
    int x, y;
    quickCoordinates(x, y);
    if (!touch.isPressed() || quickStepAt(x, y) != _quickStep) {
        finishQuickStep();
    } else if (static_cast<int32_t>(now - _quickRepeatAt) >= 0) {
        _quickRepeatAt = now + QM_REPEAT_INTERVAL_MS;
        applyQuickStep();
    }
}

void UIEngine::applyQuickStep() {
    auto& settings = SettingsService::getInstance();
    auto& bsp = BSP::getInstance();
    auto& gfx = M5.Display;
    auto& epd = EPDDriver::getInstance();
    if (_quickStep == QuickStep::Dimmer || _quickStep == QuickStep::Brighter) {
        const int old = settings.getFrontlight();
        const int value = _quickStep == QuickStep::Dimmer ? std::max(0, old - 10) : std::min(100, old + 10);
        if (value == old) return;
        settings.setFrontlight(value);
        bsp.setFrontlight(value);
        drawQuickStepper(gfx, true, value);
        epd.flushRect(boxX(true), quickY(0), boxWidth(), QM_BTN_H);
    } else {
        const int old = bsp.getBuzzerVolume();
        const int value = _quickStep == QuickStep::Quieter ? std::max(0, old - 1) : std::min(3, old + 1);
        if (value == old) return;
        bsp.setBuzzerVolume(value);
        if (value > 0) bsp.beep(BSP::NOTIFY_TONE_HZ, 60);
        drawQuickStepper(gfx, false, value);
        if (old == 0 || value == 0) {
            drawQuickButton(gfx, quickX(4), quickY(4), value > 0);
            drawSpeakerIcon(gfx, quickX(4) + quickWidth() / 2, quickY(4) + QM_BTN_H / 2, value == 0);
            epd.flushRect(quickX(4), quickY(4), quickWidth(), QM_BTN_H);
        }
        epd.flushRect(boxX(false), quickY(3), boxWidth(), QM_BTN_H);
    }
    _quickStepChanged = true;
}

void UIEngine::finishQuickStep() {
    _quickStep = QuickStep::None;
    if (_quickStepChanged) {
        _quickStepChanged = false;
        SettingsService::getInstance().saveConfig(false);
    }
}

UIEngine::QuickRadio UIEngine::quickRadioAt(int x, int y) {
#if MONOMESH_HAS_LORA
    if (quickHit(x, y, 1)) return QuickRadio::LoRa;
#endif
    if (quickHit(x, y, 2)) return QuickRadio::Wifi;
    if (quickHit(x, y, 5)) return QuickRadio::Bluetooth;
    return QuickRadio::None;
}

void UIEngine::updateQuickRadioHold(uint32_t now) {
    auto& touch = TouchManager::getInstance();
    if (_quickRadioHold == QuickRadio::None || !touch.isPressed() ||
        touch.peekEvent().type == TouchEventType::Down) {
        return;
    }
    int x, y;
    quickCoordinates(x, y);
    if (quickRadioAt(x, y) != _quickRadioHold) {
        _quickRadioHold = QuickRadio::None;
    } else if (static_cast<int32_t>(now - _quickRadioHoldAt) >= 0) {
        _swallowQuickRadioRelease = true;
        openQuickRadioSettings(_quickRadioHold);
    }
}

void UIEngine::openQuickRadioSettings(QuickRadio radio) {
    using Page = ViewSettings::Page;
    Page page;
    switch (radio) {
#if MONOMESH_HAS_LORA
        case QuickRadio::LoRa: page = Page::Radio; break;
#else
        case QuickRadio::LoRa: return;
#endif
        case QuickRadio::Wifi: page = Page::Wifi; break;
        case QuickRadio::Bluetooth: page = Page::Bluetooth; break;
        case QuickRadio::None: return;
    }
    closeQuickMenu();
    if (!setView(SETTINGS_VIEW_INDEX)) return;
    static_cast<ViewSettings*>(currentView())->gotoPage(page);
}

bool UIEngine::handleQuickMenuTouch(const TouchEvent& ev) {
    if (ev.type == TouchEventType::Down) {
        finishQuickStep();
        _quickRadioHold = quickRadioAt(ev.x, ev.y);
        _quickRadioHoldAt = millis() + QM_RADIO_HOLD_MS;
        _quickStep = quickStepAt(ev.x, ev.y);
        if (_quickStep != QuickStep::None) {
            _quickRepeatAt = millis() + QM_REPEAT_DELAY_MS;
            applyQuickStep();
        }
        return true;
    }
    if (ev.type != TouchEventType::Move) {
        const auto radio = _quickRadioHold;
        _quickRadioHold = QuickRadio::None;
        if ((ev.type == TouchEventType::Click || ev.type == TouchEventType::Up) &&
            ev.durationMs >= QM_RADIO_HOLD_MS && quickRadioAt(ev.startX, ev.startY) != QuickRadio::None) {
            // A slow redraw can span the hold deadline and the release in the same frame.
            if (radio != QuickRadio::None) {
                int x, y;
                quickCoordinates(x, y);
                if (quickRadioAt(x, y) == radio) openQuickRadioSettings(radio);
            }
            return true;
        }
    }

    // A gesture that began on a stepper is consumed there, even if it ends outside the panel.
    if (quickStepAt(ev.startX, ev.startY) != QuickStep::None) return true;

    // Close with the existing right swipe or an inward edge swipe.
    if (ev.type == TouchEventType::SwipeRight || (ev.type == TouchEventType::SwipeLeft && ev.startX >= M5.Display.width() - TOUCH_EDGE_PX)) {
        closeQuickMenu();
        return true;
    }

    // 2. Click on Bottom Nav Bar while Quick Menu is open:
    // Close quick menu AND navigate to tapped app/view directly (single refresh)!
    if (navVisibleNow() && ev.y >= viewBottom()) {
        if (ev.type == TouchEventType::Click || ev.type == TouchEventType::Up) {
            _quickMenuOpen = false;
            EPDDriver::getInstance().setRefreshMode(RefreshMode::Grayscale);
            handleNavBarTouch(ev);
            _needsFullRedraw = true;
        }
        return true;
    }

    if (ev.type != TouchEventType::Click) return true; // consume touch

    // 3. Tap outside the panel to close (a tap on the status bar itself included)
    if (ev.x < QM_X || ev.x >= QM_X + M5.Display.width() || ev.y < QM_Y || ev.y >= (QM_Y + quickHeight())) {
        closeQuickMenu();
        return true;
    }

    // ================= ROW 1 TOUCH =================
    // 4. Power Off button (X: 14..88, Y: 51..121)
    if (quickHit(ev.x, ev.y, 0)) {
        auto& ota = OtaService::getInstance();
        if (ota.installing() || ota.bootVerificationPending()) {
            closeQuickMenu();
            return true;
        }
        closeQuickMenu(); // restore the underlying view if a save or unmount fails
        BSP::getInstance().powerOff("Power Off");
        return true;
    }

    auto& connectivity = ConnectivityService::getInstance();
    switch (quickRadioAt(ev.x, ev.y)) {
#if MONOMESH_HAS_LORA
        case QuickRadio::LoRa: {
            if (OtaService::getInstance().bootVerificationPending()) return true;
            auto& mesh = MeshService::getInstance();
            mesh.requestRadioEnabled(!mesh.radioRequested());
            return true;
        }
#else
        case QuickRadio::LoRa: return true;
#endif
        case QuickRadio::Wifi:
            connectivity.setWifiEnabled(!connectivity.wifiRequested());
            return true;
        case QuickRadio::Bluetooth:
            connectivity.setBluetoothEnabled(!connectivity.bluetoothRequested());
            return true;
        case QuickRadio::None:
            break;
    }

    // ================= ROW 2 TOUCH =================
#if MONOMESH_HAS_LORA
    // 8. LED Notifications Toggle (X: 14..88, Y: 131..201)
    if (quickHit(ev.x, ev.y, 3)) {
        bool current = BSP::getInstance().getLedNotifications();
        BSP::getInstance().setLedNotifications(!current);
        SettingsService::getInstance().saveConfig(false);
        drawQuickMenu(M5.Display);
        EPDDriver::getInstance().flushRect(QM_X, QM_Y, M5.Display.width(), quickHeight());
        return true;
    }
#else
    if (quickHit(ev.x, ev.y, 1)) {
        closeQuickMenu();
        if (!setView(SETTINGS_VIEW_INDEX)) return true;
        static_cast<ViewSettings*>(currentView())->gotoPage(ViewSettings::Page::Root);
        return true;
    }
    if (quickHit(ev.x, ev.y, 3)) {
        closeQuickMenu();
        EPDDriver::getInstance().fullClear();
        requestFullRefresh();
        return true;
    }
#endif

    // 9. Buzzer Mute Toggle (X: 98..172, Y: 131..201)
    if (quickHit(ev.x, ev.y, 4)) {
        uint8_t curVol = BSP::getInstance().getBuzzerVolume();
        if (curVol > 0) {
            BSP::getInstance().setBuzzerVolume(0);
        } else {
            uint8_t restoreVol = BSP::getInstance().getLastNonZeroVolume();
            if (restoreVol == 0) restoreVol = 2;
            BSP::getInstance().setBuzzerVolume(restoreVol);
            BSP::getInstance().beep(BSP::NOTIFY_TONE_HZ, 60); // same tone as the RX notification
        }
        SettingsService::getInstance().saveConfig(false);
        drawQuickMenu(M5.Display);
        EPDDriver::getInstance().flushRect(QM_X, QM_Y, M5.Display.width(), quickHeight());
        return true;
    }

    return true;
}

// ---------------------------------------------------------------- function drawer
// The drawer is the vertical mirror of the quick menu: full-bleed panel hanging from the
// top edge of the first box of the lists) all the way off the bottom of the screen, with a 2 px
// border and an 18 px radius only on the open side (the top). The straight side bands below the
// curve are wiped, exactly like the quick menu wipes its bottom ones.
void UIEngine::drawFuncDrawer(M5GFX& gfx) {
    const int panelTop = viewBodyTop();
    const int panelH = gfx.height() - panelTop + 2 * FD_R; // bottom corners fall off-screen

    gfx.fillRoundRect(0, panelTop, gfx.width(), panelH, FD_R, TFT_BLACK);
    gfx.fillRoundRect(FD_T, panelTop + FD_T, gfx.width() - 2 * FD_T, panelH - FD_T, FD_R - FD_T, TFT_WHITE);
    gfx.fillRect(0, panelTop + FD_R + 1, FD_T, panelH - FD_R - 1, TFT_WHITE);
    gfx.fillRect(gfx.width() - FD_T, panelTop + FD_R + 1, FD_T, panelH - FD_R - 1, TFT_WHITE);

    for (size_t i = 0; i < NUM_APPS; ++i) drawDrawerCell(gfx, i);
    _paintedDrawerFocus = _drawerFocus;
}

void UIEngine::drawDrawerCell(M5GFX& gfx, size_t i) {
    const int panelTop = viewBodyTop();
    const auto& app = HardwareProfile::apps[i];
    const int col = (int)(i % drawerColumns());
    const int row = (int)(i / drawerColumns());
    const int x = FD_COL_X + col * (drawerWidth() + FD_COL_GAP);
    const int y = panelTop + 8 + row * FD_ROW_STEP;
    const bool active = (i == _drawerFocus);
    const uint16_t bg = active ? TFT_BLACK : TFT_WHITE;
    const uint16_t fg = active ? TFT_WHITE : TFT_BLACK;

    gfx.drawRoundRect(x, y, drawerWidth(), FD_CELL_H, 6, TFT_BLACK);
    gfx.fillRoundRect(x + 1, y + 1, drawerWidth() - 2, FD_CELL_H - 2, 5, bg);
    drawNavIcon(gfx, app.viewIndex, x + 34, y + FD_CELL_H / 2, fg, bg);

    gfx.setTextColor(fg, bg);
    gfx.setTextDatum(textdatum_t::middle_left);
    gfx.setTextSize(2.5f);
    gfx.drawString(app.label, x + 66, y + FD_CELL_H / 2);
}

bool UIEngine::handleFuncDrawerTouch(const TouchEvent& ev) {
    // An inward swipe from either edge closes the drawer.
    if ((ev.type == TouchEventType::SwipeRight && ev.startX <= TOUCH_EDGE_PX) ||
        (ev.type == TouchEventType::SwipeLeft && ev.startX >= M5.Display.width() - TOUCH_EDGE_PX)) {
        closeFuncDrawer();
        return true;
    }

    if (ev.type != TouchEventType::Click && ev.type != TouchEventType::Up) return true;

    // A tap above the panel (status bar / view header stays visible) closes it.
    const int panelTop = viewBodyTop();
    if (ev.y < panelTop) {
        closeFuncDrawer();
        return true;
    }

    for (size_t i = 0; i < NUM_APPS; ++i) {
        const int col = (int)(i % drawerColumns());
        const int row = (int)(i / drawerColumns());
        const int x = FD_COL_X + col * (drawerWidth() + FD_COL_GAP);
        const int y = panelTop + 8 + row * FD_ROW_STEP;
        if (ev.x >= x && ev.x <= x + drawerWidth() && ev.y >= y && ev.y <= y + FD_CELL_H) {
            selectApp(i);
            return true;
        }
    }
    return true; // consume everything else while the drawer is up
}

// ---------------------------------------------------------------- alarm popup
// Shown while an alarm rings in the normal UI: no way to miss it, and any tap stops it (the same
// "any touch dismisses" rule the low-power path uses).
void UIEngine::drawAlarmPopup(M5GFX& gfx) {
    const int X = gfx.width() / 2 - 200;
    const int Y = gfx.height() / 2 - 170;
    constexpr int W = 400;
    constexpr int H = 340;

    gfx.fillRoundRect(X, Y, W, H, 8, TFT_WHITE);
    gfx.drawRoundRect(X, Y, W, H, 8, TFT_BLACK);
    gfx.drawRoundRect(X + 1, Y + 1, W - 2, H - 2, 7, TFT_BLACK);
    gfx.fillRect(X + 2, Y + 2, W - 4, 46, TFT_BLACK);
    gfx.setTextColor(TFT_WHITE, TFT_BLACK);
    gfx.setTextDatum(textdatum_t::middle_center);
    gfx.setTextSize(2.5f);
    gfx.drawString("ALARM", X + W / 2, Y + 25);

    // Alarm name: local data (typed on the keyboard or read back from /monomesh/alarms.txt), so it
    // can carry control bytes or be longer than the popup. Sanitize and clip it to the box.
    char nameBuf[64];
    sanitizeDisplayText(AlarmService::getInstance().ringingName(), nameBuf, sizeof(nameBuf));
    for (char* q = nameBuf; *q != '\0'; ++q) {
        if (*q == '\n') *q = ' '; // single-line popup title
    }
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    gfx.setTextSize(3);
    size_t nameLen = strlen(nameBuf);
    while (nameLen > 1 && gfx.textWidth(nameBuf) > W - 40) {
        nameBuf[--nameLen] = '\0';
    }
    gfx.drawString(nameBuf, X + W / 2, Y + 92);

    int hh = 0, mm = 0, ss = 0;
    BSP::getInstance().getRtcTime(hh, mm, ss);
    char timeStr[8];
    snprintf(timeStr, sizeof(timeStr), "%02d:%02d", hh, mm);
    gfx.setTextSize(5);
    gfx.drawString(timeStr, X + W / 2, Y + 175);

    // STOP button (the whole popup is tappable, this is the affordance).
    const int bx = X + 40;
    const int by = Y + H - 92;
    const int bw = W - 80;
    const int bh = 60;
    gfx.drawRoundRect(bx, by, bw, bh, 6, TFT_BLACK);
    gfx.fillRoundRect(bx + 1, by + 1, bw - 2, bh - 2, 5, TFT_BLACK);
    gfx.setTextColor(TFT_WHITE, TFT_BLACK);
    gfx.setTextSize(3);
    gfx.drawString("STOP", bx + bw / 2, by + bh / 2);
}

bool UIEngine::handleAlarmPopupTouch(const TouchEvent& ev) {
    // Any touch stops the alarm; the popup consumes everything while it is up.
    if (_alarmPopupOpen &&
        (ev.type == TouchEventType::Down || ev.type == TouchEventType::Click ||
         ev.type == TouchEventType::Up)) {
        AlarmService::getInstance().dismiss();
    }
    // The popup goes away on touch-DOWN, so the release of the same finger would fall through to the
    // view underneath and open whatever sits under the tap. Swallow until the gesture ends.
    if (ev.type == TouchEventType::Down) {
        _alarmPopupSwallow = true;
    } else if (ev.type == TouchEventType::Click || ev.type == TouchEventType::Up) {
        _alarmPopupSwallow = false;
    }
    return true;
}

// Moves a function to the front of the bar order. A function that is not in the bar yet (the
// catalogue is bigger than the 4 buttons) enters at the front and the least recently used one falls
// out. Returns true when the order really changed.
bool UIEngine::pushHistory(int viewIndex) {
    int pos = -1;
    for (size_t i = 0; i < NUM_NAV_ITEMS; ++i) {
        if (_navHistory[i] == viewIndex) {
            pos = (int)i;
            break;
        }
    }
    if (pos == 0) return false; // already in front
    if (pos > 0) {
        for (int i = pos; i > 0; --i) {
            _navHistory[i] = _navHistory[i - 1];
        }
    } else {
        // Not in the bar: shift everything right, the 4th entry falls out of the bar (it stays
        // reachable from the drawer, which keeps the full catalogue).
        for (int i = (int)NUM_NAV_ITEMS - 1; i > 0; --i) {
            _navHistory[i] = _navHistory[i - 1];
        }
    }
    _navHistory[0] = viewIndex;
    _needsNavRedraw = true;
    return true;
}

void UIEngine::selectApp(size_t appIndex) {
    if (appIndex >= NUM_APPS) return;
    const int viewIndex = HardwareProfile::apps[appIndex].viewIndex;

    _funcDrawerOpen = false;
    EPDDriver::getInstance().setRefreshMode(RefreshMode::Grayscale);
    if (viewIndex == _currentViewIndex) {
        // Same function: reopen it at its root (conversation list / settings categories).
        if (_currentViewIndex >= 0 && _currentViewIndex < (int)_views.size()) {
            _views[_currentViewIndex]->resetToRoot();
        }
    } else {
        if (!setView(viewIndex)) return;
    }
    // Only a pick from the drawer reorders (and persists) the bar.
    if (pushHistory(viewIndex)) {
        saveNavHistory();
    }

    _needsFullRedraw = true; // the drawer must disappear even when the view did not change
}

// Last-used bar order: a tiny text file on the SD card ("2,0,1,3"), no NVS (pure UI state). Without
// a card the default order is kept for the session.
void UIEngine::loadNavHistory() {
    int order[NUM_NAV_ITEMS];
    if (!StorageManager::getInstance().loadNavHistory(order, (int)NUM_NAV_ITEMS)) return;

    // Reject duplicates / unknown ids: a hand-edited file must not leave a button blank.
    if (!HardwareProfile::validHistory(order)) return;
    for (size_t i = 0; i < NUM_NAV_ITEMS; ++i) {
        _navHistory[i] = order[i];
    }
    ESP_LOGI(TAG, "Nav bar order restored from SD: %d %d %d %d",
             _navHistory[0], _navHistory[1], _navHistory[2], _navHistory[3]);
}

void UIEngine::saveNavHistory() const {
    if (!StorageManager::getInstance().isSdMounted()) return;
    StorageManager::getInstance().saveNavHistory(_navHistory, (int)NUM_NAV_ITEMS);
}

} // namespace MonoMesh
