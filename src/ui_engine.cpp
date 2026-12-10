#include "connectivity_service.h"
#include "ui_engine.h"
#include "alarm_service.h"
#include "bsp_papermono.h"
#include "mesh_service.h"
#include "ota_service.h"
#include "storage_manager.h"
#include "views/view_alarm.h"
#include "views/view_calc.h"
#include "views/view_chat.h"
#include "views/view_mic.h"
#include "views/view_nodes.h"
#include "views/view_map.h"
#include "views/view_settings.h"
#include "views/settings_widgets.h"
#include <esp_log.h>
#include <cctype>

static constexpr const char* TAG = "MonoMesh-UI";

namespace MonoMesh {

// Keyboard geometry shared by the draw and touch paths. Only the input box (a 46 px tall strip) is
// pushed to the e-paper panel while typing: flushing the whole 370 px keyboard costs ~8x more SPI
// traffic and panel time (~150-200 ms vs ~25-40 ms per keystroke).
static constexpr int32_t KB_BOX_X = 6;
static constexpr int32_t KB_BOX_Y = 434;
static constexpr int32_t KB_BOX_W = 468;
static constexpr int32_t KB_BOX_H = 46;
// Longest text the radio can carry: with PKI a DM frame fits 222 bytes, so a longer buffer would
// only be truncated (invisibly) at send time. 224 is the hard width of ChatMessage::text anyway.
static constexpr size_t KB_MAX_CHARS = 222;
static constexpr int KB_SYMBOLS_X = 380;
static constexpr const char* KB_PUNCTUATION[] = {
    "!\"#$%&'()*", "+,-./:;<=>", "?@[\\]^_`{", "|}~    "
};

// Quick menu geometry shared by the draw and touch paths. The panel hangs from the status bar with
// zero side margins: while it is open the bar separator row is covered (so bar + menu read as one
// surface) and only the bottom edge is closed by a 2 px line with rounded corners.
static constexpr int32_t QM_X = 0;
static constexpr int32_t QM_Y = STATUS_BAR_HEIGHT - 1; // covers the status bar separator row
static constexpr int32_t QM_W = 480;
static constexpr int32_t QM_H = 171;               // Y: 43..213
static constexpr int32_t QM_BOTTOM = QM_Y + QM_H;  // exclusive
static constexpr int32_t QM_R = 18;                // bottom corner radius
static constexpr int32_t QM_T = 2;                 // bottom border thickness

// Quick menu button grid: same 14..466 span as the chat/settings cards (452 px wide, exclusive
// right edge 466), three 74 px buttons and one stepper per row, with 10 px gaps.
static constexpr int32_t QM_COL1_X = 14;
static constexpr int32_t QM_COL2_X = 98;
static constexpr int32_t QM_COL3_X = 182;
static constexpr int32_t QM_BOX_X = 266;
static constexpr int32_t QM_BOX_W = 200;
static constexpr int32_t QM_ROW1_Y = 51;
static constexpr int32_t QM_ROW2_Y = 131;
static constexpr int32_t QM_BTN_W = 74;
static constexpr int32_t QM_BTN_H = 70;
static constexpr int32_t QM_STEP_W = 61;           // [-] / [+] buttons inside the boxes
static constexpr int32_t QM_STEP_H = 58;
static constexpr int32_t QM_STEP_X1 = QM_BOX_X + 6;             // [-]
static constexpr int32_t QM_STEP_X2 = QM_BOX_X + QM_BOX_W - QM_STEP_W - 6; // [+]
static constexpr int32_t QM_STEP_Y1 = QM_ROW1_Y + 6;
static constexpr int32_t QM_STEP_Y2 = QM_ROW2_Y + 6;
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
static constexpr int32_t FD_CELL_W = (452 - FD_COL_GAP) / 2;
static constexpr int32_t FD_CELL_H = 64;
static constexpr int32_t FD_ROW_STEP = 72;
static constexpr size_t FD_COLS = 2;
static constexpr int GESTURE_EDGE_HEIGHT = 24;
static constexpr int OVERLAY_SWIPE_DISTANCE = 60;

static constexpr int DRAWER_HANDLE_W = 158;
static constexpr int DRAWER_HANDLE_H = 6;
static constexpr int DRAWER_HANDLE_X = (480 - DRAWER_HANDLE_W) / 2;
static constexpr int DRAWER_HANDLE_Y = DISPLAY_HEIGHT - 5 - DRAWER_HANDLE_H;
static constexpr int DRAWER_HANDLE_TOP = DISPLAY_HEIGHT - 20;
static constexpr int DRAWER_HANDLE_TOUCH_PADDING = 22;

static bool drawerHandleVisible() {
    const auto& mesh = MeshService::getInstance();
    return !mesh.showNavBar() && mesh.showDrawerHandle();
}

static bool drawerHandleTap(const TouchEvent& ev) {
    return ev.type == TouchEventType::Click && drawerHandleVisible() &&
           SWSettings::inRect(ev, DRAWER_HANDLE_X - DRAWER_HANDLE_TOUCH_PADDING, DRAWER_HANDLE_TOP,
                              DRAWER_HANDLE_W + 2 * DRAWER_HANDLE_TOUCH_PADDING,
                              DISPLAY_HEIGHT - DRAWER_HANDLE_TOP);
}

static void drawDrawerHandle(M5GFX& gfx) {
    constexpr int radius = DRAWER_HANDLE_H / 2;
    gfx.fillRoundRect(DRAWER_HANDLE_X, DRAWER_HANDLE_Y, DRAWER_HANDLE_W, DRAWER_HANDLE_H, radius, TFT_BLACK);
    gfx.fillRect(DRAWER_HANDLE_X, DRAWER_HANDLE_Y + radius, DRAWER_HANDLE_W, DRAWER_HANDLE_H - radius, TFT_BLACK);
}

int viewTop() {
    return VIEW_HEADER_MARGIN + (MeshService::getInstance().showStatusBar() ? STATUS_BAR_HEIGHT : 0);
}

int viewBottom() {
    if (MeshService::getInstance().showNavBar()) return NAV_BAR_TOP;
    return drawerHandleVisible() ? DRAWER_HANDLE_TOP : DISPLAY_HEIGHT;
}

ViewBase* UIEngine::currentView() const {
    return _currentViewIndex >= 0 && _currentViewIndex < (int)_views.size() ? _views[_currentViewIndex] : nullptr;
}

bool UIEngine::init() {
    ESP_LOGI(TAG, "Initializing UI Engine & Views...");

    _views.push_back(new ViewChat());     // View 0 (CHAT - unified channels & DMs)
    _views.push_back(new ViewNodes());    // View 1 (NODI)
    _views.push_back(new ViewMap());      // View 2 (MAPPA)
    _views.push_back(new ViewSettings()); // View 3 (SET)
    _views.push_back(new ViewAlarm());    // View 4 (ALARM)
    _views.push_back(new ViewCalc());     // View 5 (CALC)
    _views.push_back(new ViewMic());      // View 6 (MIC)

    _currentViewIndex = 0;
    _views[_currentViewIndex]->onEnter();

    // Last-used order of the nav bar (only the drawer reorders it): kept on the SD card when one
    // is mounted, RAM-only otherwise.
    loadNavHistory();

    _needsFullRedraw = true;
    return true;
}

void UIEngine::setView(int viewIndex) {
    if (viewIndex >= 0 && viewIndex < (int)_views.size() && viewIndex != _currentViewIndex) {
        if (_currentViewIndex >= 0 && _currentViewIndex < (int)_views.size()) {
            _views[_currentViewIndex]->onExit();
        }
        _currentViewIndex = viewIndex;
        _views[_currentViewIndex]->onEnter();
        _needsFullRedraw = true;
    }
}

bool UIEngine::isMicViewVisible() const {
    return _currentViewIndex == MIC_VIEW_INDEX && !_keyboardOpen && !_quickMenuOpen &&
           !_funcDrawerOpen && !_meshTimePopupOpen && !_alarmPopupOpen;
}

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
    _keyShift = KeyShift::Off;
    _onKeyboardSend = onSend;

    // Fast partial switch for responsive typing
    EPDDriver::getInstance().setRefreshMode(RefreshMode::FastPartial);
    drawKeyboard(M5.Display);
    EPDDriver::getInstance().flushRect(0, 430, 480, 370);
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
    if (_keyboardOpen || _funcDrawerOpen || _alarmPopupOpen || _meshTimePopupOpen) return;
    const auto* view = currentView();
    if (view && view->hasModal()) return;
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

void UIEngine::update() {
    uint32_t now = millis();

    // An alarm started or ended ringing: the popup follows the service state. The full redraw puts
    // the popup over the current screen (or removes it).
    const bool ringing = AlarmService::getInstance().isRinging();
    if (ringing != _alarmPopupOpen) {
        _alarmPopupOpen = ringing;
        _needsFullRedraw = true;
    }

    auto& mesh = MeshService::getInstance();
    auto* view = currentView();
    const bool showMeshTime = mesh.getPendingMeshTime() && !_keyboardOpen && !_quickMenuOpen &&
                              !_funcDrawerOpen && !(view && view->hasModal());
    if (showMeshTime != _meshTimePopupOpen) {
        _meshTimePopupOpen = showMeshTime;
        _needsFullRedraw = true;
    }

    // Update current active view. Skipped while the function drawer is up (the panel covers the
    // whole content area, and a view that repaints itself asynchronously (the map's settle pass)
    // would otherwise draw over it), while the alarm popup owns the screen, and while the quick menu
    // is open (same overlay-owns-the-panel rule: the map used to paint over the menu).
    if (!_funcDrawerOpen && !_alarmPopupOpen && !_meshTimePopupOpen && !_quickMenuOpen && view) {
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
    const uint8_t radioIcons = (mesh.isRadioActive() ? 1 : 0) |
                               (connectivity.wifiEnabled() ? 2 : 0) |
                               (connectivity.bluetoothEnabled() ? 4 : 0) |
                               (connectivity.wifiConnected() ? 8 : 0);
    if (_lastRadioIcons != radioIcons) {
        _lastRadioIcons = radioIcons;
        _needsStatusRedraw = true;
        _needsQuickRedraw = _quickMenuOpen;
    }

    // Radio activity icon: follow TX/RX in near real time (MeshService clears the flags ~2 s after
    // the last activity, so otherwise the icon would only move at the minute change).
    const bool rxActive = MeshService::getInstance().isRxActive();
    const bool txActive = MeshService::getInstance().isTxActive();
    if (rxActive != _lastRxActive || txActive != _lastTxActive) {
        _lastRxActive = rxActive;
        _lastTxActive = txActive;
        _needsStatusRedraw = true;
    }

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

        if (_meshTimePopupOpen) {
            if (ev.type == TouchEventType::Click &&
                (SWSettings::confirmHitOk(ev) || SWSettings::confirmHitCancel(ev))) {
                mesh.resolveMeshTime(SWSettings::confirmHitOk(ev));
                _meshTimePopupOpen = false;
                requestFullRefresh();
            }
            return;
        }

        if (_keyboardOpen) {
            handleKeyboardTouch(ev);
            return;
        }

        if (view && view->hasModal()) {
            view->handleTouch(ev);
            return;
        }

        if (_funcDrawerOpen) {
            handleFuncDrawerTouch(ev);
            return;
        }

        if (drawerHandleTap(ev)) {
            closeQuickMenu();
            openFuncDrawer();
            return;
        }

        if (_quickMenuOpen) {
            handleQuickMenuTouch(ev);
            return;
        }

        const bool navVisible = mesh.showNavBar();
        const int statusBottom = mesh.showStatusBar() ? STATUS_BAR_HEIGHT : 0;
        const int bottom = viewBottom();
        const int top = viewTop();
        const bool fromStatus = ev.startY < statusBottom;
        const bool fromTop = fromStatus || ev.startY < GESTURE_EDGE_HEIGHT;
        const bool fromNav = navVisible && ev.startY >= bottom;
        const bool fromBottom = fromNav || ev.startY >= DISPLAY_HEIGHT - GESTURE_EDGE_HEIGHT;
        const int dy = ev.y - ev.startY;
        const bool vertical = abs(ev.x - ev.startX) < OVERLAY_SWIPE_DISTANCE;

        if (fromBottom && vertical && dy <= -OVERLAY_SWIPE_DISTANCE &&
            (ev.type == TouchEventType::SwipeUp || ev.type == TouchEventType::Up)) {
            openFuncDrawer();
            return;
        }

        if (fromTop && vertical && dy >= OVERLAY_SWIPE_DISTANCE &&
            (ev.type == TouchEventType::SwipeDown || ev.type == TouchEventType::Up)) {
            openQuickMenu();
            return;
        }
        if (fromStatus && ev.type == TouchEventType::Click) {
            openQuickMenu();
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

void UIEngine::render() {
    // Any low-power mode owns the panel (standby logo or clock face): the UI must not draw over it.
    if (BSP::getInstance().isLowPower()) return;

    auto& gfx = M5.Display;

    if (_needsFullRedraw) {
        _needsFullRedraw = false;
        _needsStatusRedraw = false;
        _needsNavRedraw = false;
        _needsQuickRedraw = false;

        EPDDriver::getInstance().setRefreshMode(RefreshMode::Grayscale);
        gfx.fillScreen(TFT_WHITE);

        const bool statusBarEnabled = MeshService::getInstance().showStatusBar();
        if (statusBarEnabled) drawStatusBar(gfx);

        if (_currentViewIndex >= 0 && _currentViewIndex < (int)_views.size()) {
            _views[_currentViewIndex]->draw(gfx);
        }

        if (_keyboardOpen) {
            drawKeyboard(gfx);
        } else if (MeshService::getInstance().showNavBar()) {
            drawNavBar(gfx);
        } else if (drawerHandleVisible()) {
            drawDrawerHandle(gfx);
        }

        if (_quickMenuOpen) {
            if (!statusBarEnabled) drawStatusBar(gfx);
            drawQuickMenu(gfx);
        }

        if (_funcDrawerOpen) {
            drawFuncDrawer(gfx);
        }

        if (_meshTimePopupOpen) {
            const time_t proposed = MeshService::getInstance().getPendingMeshTime();
            struct tm date = {};
            gmtime_r(&proposed, &date);
            char description[64];
            strftime(description, sizeof(description), "Apply mesh time?\n%Y-%m-%d %H:%M UTC", &date);
            SWSettings::confirmModal(gfx, "CLOCK CORRECTION", description);
        }

        if (_alarmPopupOpen) {
            drawAlarmPopup(gfx);
        }

        if (isMicViewVisible()) {
            // Btn Down spans about 10 mm on the left side of the portrait panel.
            gfx.fillRoundRect(4, 139, 6, 92, 3, TFT_BLACK);
        }

        EPDDriver::getInstance().flush();
        return;
    }

    if (_needsQuickRedraw && _quickMenuOpen && !_alarmPopupOpen) {
        _needsQuickRedraw = false;
        drawQuickMenu(gfx);
        EPDDriver::getInstance().flushRect(QM_X, QM_Y, QM_W, QM_H);
    }

    if (_needsStatusRedraw && (MeshService::getInstance().showStatusBar() || _quickMenuOpen) &&
        !_funcDrawerOpen && !_alarmPopupOpen) {
        _needsStatusRedraw = false;
        drawStatusBar(gfx);
        // The quick panel covers the separator at y=43.
        EPDDriver::getInstance().flushRect(0, 0, 480, _quickMenuOpen ? QM_Y : STATUS_BAR_HEIGHT);
    }

    if (_needsNavRedraw && MeshService::getInstance().showNavBar() &&
        !_keyboardOpen && !_quickMenuOpen && !_funcDrawerOpen && !_alarmPopupOpen && !_meshTimePopupOpen) {
        _needsNavRedraw = false;
        drawNavBar(gfx);
        EPDDriver::getInstance().flushRect(0, NAV_BAR_TOP, 480, NAV_BAR_HEIGHT);
    }
}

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
    gfx.fillRect(0, 0, 480, STATUS_BAR_HEIGHT - 1, TFT_WHITE);
    if (!_quickMenuOpen) gfx.drawFastHLine(0, STATUS_BAR_HEIGHT - 1, 480, TFT_BLACK);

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
    int iconX = 360;
    if (MeshService::getInstance().isRadioActive()) {
        drawRadioActivityIcon(gfx, iconX, 23);
        iconX -= 37;
    }
    if (connectivity.wifiEnabled()) {
        drawWifiIcon(gfx, iconX, 23, TFT_BLACK, 20, !connectivity.wifiConnected());
        iconX -= 37;
    }
    if (connectivity.bluetoothEnabled()) drawBluetoothIcon(gfx, iconX, 23, TFT_BLACK);

    if (MeshService::getInstance().settingsSaveFailed()) {
        gfx.setTextSize(1);
        gfx.setTextDatum(textdatum_t::middle_left);
        gfx.drawString("SAVE FAILED", 110, 24);
    }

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

    // 4. Battery State (Only icon with discrete ticks, NO percentage). A few px larger than before
    // and nudged down like the clock, so it reads centred in the bar; the bolt stays on its left.
    BatteryState bat = BSP::getInstance().getBatteryState();
    // Critically low cell: the icon goes inverted, so the warning shows up on any screen without
    // stealing space from the views. The cutoff itself lives in main.cpp.
    const bool lowBattery = !bat.isCharging && bat.voltageMv > 0 &&
                            bat.voltageMv <= BSP::LOW_BATTERY_WARN_MV;
    int batX = 404;   // cluster shifted 6px left: battery terminal ends at x=466, flush with the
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
    }
}

void UIEngine::drawNavBar(M5GFX& gfx) {
    // Height: 70 px (Y: 730..799)
    gfx.fillRect(0, NAV_BAR_TOP, 480, NAV_BAR_HEIGHT, TFT_WHITE);

    for (size_t i = 0; i < NUM_NAV_ITEMS; ++i) {
        const int viewIndex = _navHistory[i];
        bool isActive = (viewIndex == _currentViewIndex);

        const int bx = navItemX(i);
        // The tab we are on is drawn inverted (black background, white icon) so the current view is
        // obvious at a glance.
        const uint16_t bg = isActive ? TFT_BLACK : TFT_WHITE;
        const uint16_t fg = isActive ? TFT_WHITE : TFT_BLACK;
        gfx.drawRoundRect(bx, NAV_BAR_TOP, NAV_ITEM_WIDTH, 62, 5, TFT_BLACK);
        gfx.fillRoundRect(bx + 1, NAV_BAR_TOP + 1, NAV_ITEM_WIDTH - 2, 60, 4, bg);

        int cx = bx + NAV_ITEM_WIDTH / 2;
        int cy = NAV_BAR_TOP + 31;
        drawNavIcon(gfx, viewIndex, cx, cy, fg, bg);
    }
}

bool UIEngine::handleNavBarTouch(const TouchEvent& ev) {
    if (ev.type != TouchEventType::Click && ev.type != TouchEventType::Up) return false;

    for (size_t i = 0; i < NUM_NAV_ITEMS; ++i) {
        const int bx = navItemX(i);
        if (ev.x >= bx && ev.x < bx + NAV_ITEM_WIDTH) {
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

void UIEngine::drawKeyboard(M5GFX& gfx) {
    // Large Keyboard occupies Y: 430..799 (H: 370 px, covers nav bar)
    gfx.fillRect(0, 430, 480, 370, TFT_WHITE);

    // Input preview box (Y: 434..480, H: 46 px)
    gfx.drawRoundRect(KB_BOX_X, KB_BOX_Y, KB_BOX_W, KB_BOX_H, 5, TFT_BLACK);
    gfx.fillRoundRect(KB_BOX_X + 2, KB_BOX_Y + 2, KB_BOX_W - 4, KB_BOX_H - 4, 4, TFT_LIGHTGRAY);
    gfx.setTextColor(TFT_BLACK, TFT_LIGHTGRAY);
    gfx.setTextDatum(textdatum_t::middle_left);
    gfx.setTextSize(2);
    // Scroll the field: show the tail that fits, so typing at the limit keeps the caret visible
    // instead of running off the box (the whole keyboard is refreshed with a partial update).
    const int maxTextPx = _keyboardPassword ? KB_SYMBOLS_X - 26 : 448;
    const size_t maxChars = 40; // more than can ever fit: keeps the measuring loop bounded
    std::string shown;
    const int firstIdx = (int)((_keyboardBuffer.size() > maxChars) ? (_keyboardBuffer.size() - maxChars) : 0);
    for (int i = (int)_keyboardBuffer.size() - 1; i >= firstIdx; --i) {
        // Sanitize before measuring so the fitted suffix matches what is actually drawn: the buffer
        // can start from a channel/name read from NVS or config.json (control bytes, broken UTF-8).
        // The shared helper keeps '\n' for the chat bubbles, but this field is single-line.
        std::string raw = (_keyboardPassword ? std::string(_keyboardBuffer.size() - i, '*')
                                             : _keyboardBuffer.substr((size_t)i)) + "_";
        char candidate[96];
        sanitizeDisplayText(raw.c_str(), candidate, sizeof(candidate));
        for (char* q = candidate; *q != '\0'; ++q) {
            if (*q == '\n') *q = ' ';
        }
        if (gfx.textWidth(candidate) > maxTextPx && !shown.empty()) break;
        shown = candidate;
        if (gfx.textWidth(shown.c_str()) > maxTextPx) break;
    }
    if (shown.empty()) shown = _keyboardPassword ? "Wi-Fi password" : "_";
    gfx.drawString(shown.c_str(), 16, 457);
    if (_keyboardPassword) {
        gfx.drawRoundRect(KB_SYMBOLS_X, KB_BOX_Y + 4, 88, KB_BOX_H - 8, 4, TFT_BLACK);
        gfx.setTextDatum(textdatum_t::middle_center);
        gfx.drawString(_keyboardSymbols ? "ABC" : "SYM", KB_SYMBOLS_X + 44, 457);
    }

    int kw = 42;
    int kh = 54;
    int kgap = 5;

    // Row 0: Numbers, or symbols while shift/caps is active (Y: 488..542)
    const char* row0[] = { "1","2","3","4","5","6","7","8","9","0" };
    const char* sym0[] = { ",",".",";",":","?","!","\"","/","-","'" };
    const bool shifted = (_keyShift != KeyShift::Off);
    // Keycaps follow the shift state (lowercase when off, uppercase when shift/caps is active).
    // The typed character matches what the keycap shows.
    char caseBuf[2] = {0, 0};
    auto drawKey = [&](char c, int row, int i, int x, int y) {
        caseBuf[0] = _keyboardSymbols ? KB_PUNCTUATION[row][i] :
                     shifted ? c : (char)tolower((unsigned char)c);
        gfx.drawString(caseBuf, x, y);
    };
    for (int i = 0; i < 10; ++i) {
        int kx = 7 + i * (kw + kgap);
        gfx.drawRoundRect(kx, 488, kw, kh, 5, TFT_BLACK);
        gfx.fillRoundRect(kx + 1, 489, kw - 2, kh - 2, 4, TFT_WHITE);
        gfx.setTextColor(TFT_BLACK, TFT_WHITE);
        gfx.setTextDatum(textdatum_t::middle_center);
        if (_keyboardSymbols) drawKey(' ', 0, i, kx + kw / 2, 488 + kh / 2);
        else gfx.drawString(shifted ? sym0[i] : row0[i], kx + kw / 2, 488 + kh / 2);
    }

    // Row 1: Q W E R T Y U I O P (Y: 548..602)
    const char* row1 = "QWERTYUIOP";
    for (int i = 0; i < 10; ++i) {
        int kx = 7 + i * (kw + kgap);
        gfx.drawRoundRect(kx, 548, kw, kh, 5, TFT_BLACK);
        gfx.fillRoundRect(kx + 1, 549, kw - 2, kh - 2, 4, TFT_WHITE);
        gfx.setTextColor(TFT_BLACK, TFT_WHITE);
        gfx.setTextDatum(textdatum_t::middle_center);
        drawKey(row1[i], 1, i, kx + kw / 2, 548 + kh / 2);
    }

    // Row 2: A S D F G H J K L (Y: 608..662)
    const char* row2 = "ASDFGHJKL";
    int kw2 = 46;
    int r2StartX = 12;
    for (int i = 0; i < 9; ++i) {
        int kx = r2StartX + i * (kw2 + kgap);
        gfx.drawRoundRect(kx, 608, kw2, kh, 5, TFT_BLACK);
        gfx.fillRoundRect(kx + 1, 609, kw2 - 2, kh - 2, 4, TFT_WHITE);
        gfx.setTextColor(TFT_BLACK, TFT_WHITE);
        gfx.setTextDatum(textdatum_t::middle_center);
        drawKey(row2[i], 2, i, kx + kw2 / 2, 608 + kh / 2);
    }

    // Row 3: Z X C V B N M + [<-] (Y: 668..722)
    const char* row3 = "ZXCVBNM";
    int kw3 = 44;
    int r3StartX = 12;
    for (int i = 0; i < 7; ++i) {
        int kx = r3StartX + i * (kw3 + kgap);
        gfx.drawRoundRect(kx, 668, kw3, kh, 5, TFT_BLACK);
        gfx.fillRoundRect(kx + 1, 669, kw3 - 2, kh - 2, 4, TFT_WHITE);
        gfx.setTextColor(TFT_BLACK, TFT_WHITE);
        gfx.setTextDatum(textdatum_t::middle_center);
        drawKey(row3[i], 3, i, kx + kw3 / 2, 668 + kh / 2);
    }
    // Backspace [<-] (W: 110 px)
    int bkX = r3StartX + 7 * (kw3 + kgap);
    int bkW = 480 - bkX - 12;
    gfx.drawRoundRect(bkX, 668, bkW, kh, 5, TFT_BLACK);
    gfx.fillRoundRect(bkX + 1, 669, bkW - 2, kh - 2, 4, TFT_LIGHTGRAY);
    gfx.setTextColor(TFT_BLACK, TFT_LIGHTGRAY);
    gfx.setTextDatum(textdatum_t::middle_center);
    gfx.drawString("<-", bkX + bkW / 2, 668 + kh / 2);

    // Row 4: [MAIUSC], [ SPAZIO ], [ INVIA ] (Y: 728..786, H: 58 px)
    // Tap cycles shift: off -> one-shot -> caps lock -> off. The close action moved to the usual
    // gestures (swipe right, or tap above the keyboard).
    int r4H = 58;
    const bool lock = (_keyShift == KeyShift::Lock);
    gfx.drawRoundRect(10, 728, 100, r4H, 5, TFT_BLACK);
    gfx.fillRoundRect(11, 729, 98, r4H - 2, 4, lock ? TFT_BLACK : TFT_WHITE);
    {
        const int cx = 60;
        const int cy = 728 + r4H / 2 + 2;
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
    gfx.drawRoundRect(120, 728, 236, r4H, 5, TFT_BLACK);
    gfx.fillRoundRect(121, 729, 234, r4H - 2, 4, TFT_WHITE);
    // The label was inheriting the LIGHTGRAY background of the backspace key: M5GFX fills each glyph
    // cell with the background colour, which showed as grey boxes behind "SPACE" on the white key.
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    gfx.drawString("SPACE", 238, 728 + r4H / 2);

    // Send
    gfx.drawRoundRect(366, 728, 104, r4H, 5, TFT_BLACK);
    gfx.fillRoundRect(367, 729, 102, r4H - 2, 4, TFT_LIGHTGRAY);
    gfx.setTextColor(TFT_BLACK, TFT_LIGHTGRAY);
    gfx.drawString(_keyboardPassword ? "JOIN" : "SEND", 418, 728 + r4H / 2);
}

bool UIEngine::handleKeyboardTouch(const TouchEvent& ev) {
    // Close with the existing right swipe or an inward edge swipe.
    if (ev.type == TouchEventType::SwipeRight || isEdgeBackSwipe(ev)) {
        closeKeyboard();
        return true;
    }

    // 2. Click outside the keyboard (Y < 430) closes the keyboard only if QuickMenu is not active
    if (!_quickMenuOpen && (ev.type == TouchEventType::Click || ev.type == TouchEventType::Up)) {
        if (ev.y >= (MeshService::getInstance().showStatusBar() ? STATUS_BAR_HEIGHT : 0) && ev.y < 430) {
            closeKeyboard();
            return true;
        }
    }

    if (ev.type != TouchEventType::Click) return true; // Consume other touches while keyboard open
    if (ev.y < 430 || ev.y > 800) return true;
    if (_keyboardPassword && ev.x >= KB_SYMBOLS_X && ev.x < 468 &&
        ev.y >= KB_BOX_Y && ev.y < KB_BOX_Y + KB_BOX_H) {
        _keyboardSymbols = !_keyboardSymbols;
        _keyShift = KeyShift::Off;
        drawKeyboard(M5.Display);
        EPDDriver::getInstance().flushRect(0, 430, 480, 370);
        return true;
    }

    int kw = 42;
    int kh = 54;
    int kgap = 5;
    const bool shifted = (_keyShift != KeyShift::Off);

    // One-shot shift is consumed by the next keypress (letters and symbols alike)
    auto typeChar = [&](char c) {
        if (_keyboardBuffer.size() >= _keyboardLimit) {
            ESP_LOGW(TAG, "Keyboard limit reached (%u characters)", (unsigned)_keyboardLimit);
            return;
        }
        _keyboardBuffer += c;
        const bool consumedShift = (_keyShift == KeyShift::Once);
        if (consumedShift) _keyShift = KeyShift::Off;
        drawKeyboard(M5.Display);
        // When the one-shot shift is consumed the keycaps change back to lowercase, so the whole
        // keyboard area has to be pushed - flushing only the input box left stale uppercase caps.
        if (consumedShift) {
            EPDDriver::getInstance().flushRect(0, 430, 480, 370);
        } else {
            EPDDriver::getInstance().flushRect(KB_BOX_X, KB_BOX_Y, KB_BOX_W, KB_BOX_H);
        }
    };

    // Row 0: digits, or symbols while shift/caps is active (Y: 488..542)
    if (ev.y >= 488 && ev.y <= 542) {
        const char* r0 = "1234567890";
        const char* s0 = ",.;:?!\"/-'";
        for (int i = 0; i < 10; ++i) {
            int kx = 7 + i * (kw + kgap);
            if (ev.x >= kx && ev.x <= kx + kw) {
                typeChar(_keyboardSymbols ? KB_PUNCTUATION[0][i] : shifted ? s0[i] : r0[i]);
                return true;
            }
        }
    }

    // Row 1: Q W E R T Y U I O P (Y: 548..602)
    if (ev.y >= 548 && ev.y <= 602) {
        const char* r1 = "QWERTYUIOP";
        for (int i = 0; i < 10; ++i) {
            int kx = 7 + i * (kw + kgap);
            if (ev.x >= kx && ev.x <= kx + kw) {
                const char key = _keyboardSymbols ? KB_PUNCTUATION[1][i] :
                                 shifted ? r1[i] : (char)tolower((unsigned char)r1[i]);
                if (key != ' ') typeChar(key);
                return true;
            }
        }
    }

    // Row 2: A S D F G H J K L (Y: 608..662)
    if (ev.y >= 608 && ev.y <= 662) {
        const char* r2 = "ASDFGHJKL";
        int kw2 = 46;
        int r2StartX = 12;
        for (int i = 0; i < 9; ++i) {
            int kx = r2StartX + i * (kw2 + kgap);
            if (ev.x >= kx && ev.x <= kx + kw2) {
                const char key = _keyboardSymbols ? KB_PUNCTUATION[2][i] :
                                 shifted ? r2[i] : (char)tolower((unsigned char)r2[i]);
                if (key != ' ') typeChar(key);
                return true;
            }
        }
    }

    // Row 3: Z X C V B N M + Bksp (Y: 668..722)
    if (ev.y >= 668 && ev.y <= 722) {
        const char* r3 = "ZXCVBNM";
        int kw3 = 44;
        int r3StartX = 12;
        for (int i = 0; i < 7; ++i) {
            int kx = r3StartX + i * (kw3 + kgap);
            if (ev.x >= kx && ev.x <= kx + kw3) {
                const char key = _keyboardSymbols ? KB_PUNCTUATION[3][i] :
                                 shifted ? r3[i] : (char)tolower((unsigned char)r3[i]);
                if (key != ' ') typeChar(key);
                return true;
            }
        }
        // Backspace
        int bkX = r3StartX + 7 * (kw3 + kgap);
        if (ev.x >= bkX && ev.x <= 470) {
            if (!_keyboardBuffer.empty()) {
                _keyboardBuffer.pop_back();
                drawKeyboard(M5.Display);
                EPDDriver::getInstance().flushRect(KB_BOX_X, KB_BOX_Y, KB_BOX_W, KB_BOX_H);
            }
            return true;
        }
    }

    // Row 4: Shift, Space, Send (Y: 728..786)
    if (ev.y >= 728 && ev.y <= 790) {
        // Shift / caps: off -> once -> lock -> off
        if (ev.x >= 10 && ev.x <= 110) {
            if (_keyboardSymbols) return true;
            switch (_keyShift) {
                case KeyShift::Off:  _keyShift = KeyShift::Once; break;
                case KeyShift::Once: _keyShift = KeyShift::Lock; break;
                case KeyShift::Lock: _keyShift = KeyShift::Off;  break;
            }
            drawKeyboard(M5.Display);
            EPDDriver::getInstance().flushRect(0, 430, 480, 370);
            return true;
        }
        // Space
        if (ev.x >= 120 && ev.x <= 356) {
            if (_keyboardBuffer.size() >= _keyboardLimit) {
                ESP_LOGW(TAG, "Keyboard limit reached (%u characters)", (unsigned)_keyboardLimit);
                return true;
            }
            _keyboardBuffer += ' ';
            drawKeyboard(M5.Display);
            EPDDriver::getInstance().flushRect(KB_BOX_X, KB_BOX_Y, KB_BOX_W, KB_BOX_H);
            return true;
        }
        // Send
        if (ev.x >= 366 && ev.x <= 474) {
            auto onSend = std::move(_onKeyboardSend);
            const std::string text = std::move(_keyboardBuffer);
            closeKeyboard();
            if (onSend) onSend(text);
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
    gfx.drawRoundRect(x, y, QM_BTN_W, QM_BTN_H, 6, TFT_BLACK);
    gfx.fillRoundRect(x + 1, y + 1, QM_BTN_W - 2, QM_BTN_H - 2, 5,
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
    const int y = brightness ? QM_ROW1_Y : QM_ROW2_Y;
    const int cy = y + QM_BTN_H / 2;
    const int cx = QM_BOX_X + QM_BOX_W / 2;
    auto drawControls = [&](uint16_t color) {
        for (int x : {QM_STEP_X1, QM_STEP_X2}) {
            const int center = x + QM_STEP_W / 2;
            gfx.drawRoundRect(x, y + 6, QM_STEP_W, QM_STEP_H, 4, color);
            gfx.fillRect(center - 11, cy - 1, 23, 3, color);
            if (x == QM_STEP_X2) gfx.fillRect(center - 1, cy - 11, 3, 23, color);
        }
        if (brightness) drawQuickSun(gfx, cx, cy, color);
        else drawQuickVolume(gfx, cx, cy, value, color);
    };

    gfx.fillRect(QM_BOX_X, y, QM_BOX_W, QM_BTN_H, TFT_WHITE);
    drawControls(TFT_BLACK);
    if (brightness && value > 0) {
        int32_t clipX, clipY, clipW, clipH;
        gfx.getClipRect(&clipX, &clipY, &clipW, &clipH);
        gfx.setClipRect(QM_BOX_X, y, QM_BOX_W * value / 100, QM_BTN_H);
        gfx.fillRoundRect(QM_BOX_X, y, QM_BOX_W, QM_BTN_H, 6, TFT_BLACK);
        drawControls(TFT_WHITE);
        gfx.setClipRect(clipX, clipY, clipW, clipH);
    }
    gfx.drawRoundRect(QM_BOX_X, y, QM_BOX_W, QM_BTN_H, 6, TFT_BLACK);
}

void UIEngine::drawQuickMenu(M5GFX& gfx) {
    // Panel hanging from the status bar: full-bleed (zero side margins, no side borders), square top
    // merging into the bar above, bottom closed by a thicker line with rounded corners.
    gfx.fillRect(QM_X, QM_Y, QM_W, QM_H - QM_R, TFT_WHITE);
    gfx.fillRoundRect(QM_X, QM_BOTTOM - 2 * QM_R, QM_W, 2 * QM_R, QM_R, TFT_WHITE);

    // Bottom border: solid QM_T px band built as the outer rounded shape minus its white interior
    // (two fillRoundRect keep the thickness uniform around the curve), then wipe the top edge and
    // the side bands so only the bottom outline is left.
    gfx.fillRoundRect(QM_X, QM_Y, QM_W, QM_H, QM_R, TFT_BLACK);
    gfx.fillRoundRect(QM_X + QM_T, QM_Y, QM_W - 2 * QM_T, QM_H - QM_T, QM_R - QM_T, TFT_WHITE);
    gfx.fillRect(QM_X, QM_Y, QM_W, QM_R + 1, TFT_WHITE);
    gfx.fillRect(QM_X, QM_Y + QM_R + 1, QM_T, QM_H - 2 * QM_R - 2, TFT_WHITE);
    gfx.fillRect(QM_X + QM_W - QM_T, QM_Y + QM_R + 1, QM_T, QM_H - 2 * QM_R - 2, TFT_WHITE);

    const auto& mesh = MeshService::getInstance();
    const auto& connectivity = ConnectivityService::getInstance();
    const auto& bsp = BSP::getInstance();
    const int row1Center = QM_ROW1_Y + QM_BTN_H / 2;
    const int row2Center = QM_ROW2_Y + QM_BTN_H / 2;
    const int col1Center = QM_COL1_X + QM_BTN_W / 2;
    const int col2Center = QM_COL2_X + QM_BTN_W / 2;
    const int col3Center = QM_COL3_X + QM_BTN_W / 2;

    drawQuickButton(gfx, QM_COL1_X, QM_ROW1_Y, false);
    drawPowerIcon(gfx, col1Center, row1Center, 20);
    const auto loraColor = drawQuickButton(gfx, QM_COL2_X, QM_ROW1_Y, mesh.isRadioActive());
    drawRadioArrow(gfx, col2Center - 8, row1Center, false, true, loraColor);
    drawRadioArrow(gfx, col2Center + 8, row1Center, true, true, loraColor);
    const bool wifiOn = connectivity.wifiEnabled();
    const auto wifiColor = drawQuickButton(gfx, QM_COL3_X, QM_ROW1_Y, wifiOn);
    drawWifiIcon(gfx, col3Center, row1Center, wifiColor, 30, wifiOn && !connectivity.wifiConnected(),
                 wifiOn ? TFT_BLACK : TFT_WHITE);

    const bool ledActive = bsp.getLedNotifications();
    const uint8_t volume = bsp.getBuzzerVolume();
    drawQuickButton(gfx, QM_COL1_X, QM_ROW2_Y, ledActive);
    drawLedIcon(gfx, col1Center, row2Center, ledActive);
    drawQuickButton(gfx, QM_COL2_X, QM_ROW2_Y, volume > 0);
    drawSpeakerIcon(gfx, col2Center, row2Center, volume == 0);
    drawBluetoothIcon(gfx, col3Center, row2Center,
                      drawQuickButton(gfx, QM_COL3_X, QM_ROW2_Y, connectivity.bluetoothEnabled()), 20);

    drawQuickStepper(gfx, true, mesh.getFrontlight());
    drawQuickStepper(gfx, false, volume);
}

UIEngine::QuickStep UIEngine::quickStepAt(int x, int y) {
    const bool minus = x >= QM_STEP_X1 && x < QM_STEP_X1 + QM_STEP_W;
    const bool plus = x >= QM_STEP_X2 && x < QM_STEP_X2 + QM_STEP_W;
    if (!minus && !plus) return QuickStep::None;
    if (y >= QM_STEP_Y1 && y < QM_STEP_Y1 + QM_STEP_H) return minus ? QuickStep::Dimmer : QuickStep::Brighter;
    if (y >= QM_STEP_Y2 && y < QM_STEP_Y2 + QM_STEP_H) return minus ? QuickStep::Quieter : QuickStep::Louder;
    return QuickStep::None;
}

void UIEngine::updateQuickStep(uint32_t now) {
    if (_quickStep == QuickStep::None) return;
    auto& touch = TouchManager::getInstance();
    int16_t x, y;
    touch.getCoordinates(x, y);
    if (!touch.isPressed() || quickStepAt(x, y) != _quickStep) {
        finishQuickStep();
    } else if (static_cast<int32_t>(now - _quickRepeatAt) >= 0) {
        _quickRepeatAt = now + QM_REPEAT_INTERVAL_MS;
        applyQuickStep();
    }
}

void UIEngine::applyQuickStep() {
    auto& mesh = MeshService::getInstance();
    auto& bsp = BSP::getInstance();
    auto& gfx = M5.Display;
    auto& epd = EPDDriver::getInstance();
    if (_quickStep == QuickStep::Dimmer || _quickStep == QuickStep::Brighter) {
        const int old = mesh.getFrontlight();
        const int value = _quickStep == QuickStep::Dimmer ? std::max(0, old - 10) : std::min(100, old + 10);
        if (value == old) return;
        mesh.setFrontlight(value);
        bsp.setFrontlight(value);
        drawQuickStepper(gfx, true, value);
        epd.flushRect(QM_BOX_X, QM_ROW1_Y, QM_BOX_W, QM_BTN_H);
    } else {
        const int old = bsp.getBuzzerVolume();
        const int value = _quickStep == QuickStep::Quieter ? std::max(0, old - 1) : std::min(3, old + 1);
        if (value == old) return;
        bsp.setBuzzerVolume(value);
        if (value > 0) bsp.beep(BSP::NOTIFY_TONE_HZ, 60);
        drawQuickStepper(gfx, false, value);
        if (old == 0 || value == 0) {
            drawQuickButton(gfx, QM_COL2_X, QM_ROW2_Y, value > 0);
            drawSpeakerIcon(gfx, QM_COL2_X + QM_BTN_W / 2, QM_ROW2_Y + QM_BTN_H / 2, value == 0);
            epd.flushRect(QM_COL2_X, QM_ROW2_Y, QM_BTN_W, QM_BTN_H);
        }
        epd.flushRect(QM_BOX_X, QM_ROW2_Y, QM_BOX_W, QM_BTN_H);
    }
    _quickStepChanged = true;
}

void UIEngine::finishQuickStep() {
    _quickStep = QuickStep::None;
    if (_quickStepChanged) {
        _quickStepChanged = false;
        MeshService::getInstance().saveConfig(false);
    }
}

UIEngine::QuickRadio UIEngine::quickRadioAt(int x, int y) {
    const bool firstRow = y >= QM_ROW1_Y && y < QM_ROW1_Y + QM_BTN_H;
    if (firstRow && x >= QM_COL2_X && x < QM_COL2_X + QM_BTN_W) return QuickRadio::LoRa;
    if (x >= QM_COL3_X && x < QM_COL3_X + QM_BTN_W) {
        if (firstRow) return QuickRadio::Wifi;
        if (y >= QM_ROW2_Y && y < QM_ROW2_Y + QM_BTN_H) return QuickRadio::Bluetooth;
    }
    return QuickRadio::None;
}

void UIEngine::updateQuickRadioHold(uint32_t now) {
    auto& touch = TouchManager::getInstance();
    if (_quickRadioHold == QuickRadio::None || !touch.isPressed() ||
        touch.peekEvent().type == TouchEventType::Down) {
        return;
    }
    int16_t x, y;
    touch.getCoordinates(x, y);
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
        case QuickRadio::LoRa: page = Page::Radio; break;
        case QuickRadio::Wifi: page = Page::Wifi; break;
        case QuickRadio::Bluetooth: page = Page::Bluetooth; break;
        case QuickRadio::None: return;
    }
    closeQuickMenu();
    setView(SETTINGS_VIEW_INDEX);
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
                int16_t x, y;
                TouchManager::getInstance().getCoordinates(x, y);
                if (quickRadioAt(x, y) == radio) openQuickRadioSettings(radio);
            }
            return true;
        }
    }

    // A gesture that began on a stepper is consumed there, even if it ends outside the panel.
    if (quickStepAt(ev.startX, ev.startY) != QuickStep::None) return true;

    // Close with the existing right swipe or an inward edge swipe.
    if (ev.type == TouchEventType::SwipeRight || isEdgeBackSwipe(ev)) {
        closeQuickMenu();
        return true;
    }

    // 2. Click on Bottom Nav Bar while Quick Menu is open:
    // Close quick menu AND navigate to tapped app/view directly (single refresh)!
    if (MeshService::getInstance().showNavBar() && ev.y >= viewBottom()) {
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
    if (ev.x < QM_X || ev.x >= QM_X + QM_W || ev.y < QM_Y || ev.y >= QM_BOTTOM) {
        closeQuickMenu();
        return true;
    }

    // ================= ROW 1 TOUCH =================
    // 4. Power Off button (X: 14..88, Y: 51..121)
    if (ev.x >= QM_COL1_X && ev.x <= QM_COL1_X + QM_BTN_W &&
        ev.y >= QM_ROW1_Y && ev.y <= QM_ROW1_Y + QM_BTN_H) {
        auto& ota = OtaService::getInstance();
        if (ota.installing() || ota.bootVerificationPending()) {
            closeQuickMenu();
            return true;
        }
        _quickMenuOpen = false;
        MeshService::getInstance().saveConfig();
        BSP::getInstance().powerOff("Power Off");
        return true;
    }

    auto& connectivity = ConnectivityService::getInstance();
    switch (quickRadioAt(ev.x, ev.y)) {
        case QuickRadio::LoRa: {
            if (OtaService::getInstance().bootVerificationPending()) return true;
            auto& mesh = MeshService::getInstance();
            mesh.requestRadioEnabled(!mesh.radioRequested());
            return true;
        }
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
    // 8. LED Notifications Toggle (X: 14..88, Y: 131..201)
    if (ev.x >= QM_COL1_X && ev.x <= QM_COL1_X + QM_BTN_W &&
        ev.y >= QM_ROW2_Y && ev.y <= QM_ROW2_Y + QM_BTN_H) {
        bool current = BSP::getInstance().getLedNotifications();
        BSP::getInstance().setLedNotifications(!current);
        MeshService::getInstance().saveConfig(false);
        drawQuickMenu(M5.Display);
        EPDDriver::getInstance().flushRect(QM_X, QM_Y, QM_W, QM_H);
        return true;
    }

    // 9. Buzzer Mute Toggle (X: 98..172, Y: 131..201)
    if (ev.x >= QM_COL2_X && ev.x <= QM_COL2_X + QM_BTN_W &&
        ev.y >= QM_ROW2_Y && ev.y <= QM_ROW2_Y + QM_BTN_H) {
        uint8_t curVol = BSP::getInstance().getBuzzerVolume();
        if (curVol > 0) {
            BSP::getInstance().setBuzzerVolume(0);
        } else {
            uint8_t restoreVol = BSP::getInstance().getLastNonZeroVolume();
            if (restoreVol == 0) restoreVol = 2;
            BSP::getInstance().setBuzzerVolume(restoreVol);
            BSP::getInstance().beep(BSP::NOTIFY_TONE_HZ, 60); // same tone as the RX notification
        }
        MeshService::getInstance().saveConfig(false);
        drawQuickMenu(M5.Display);
        EPDDriver::getInstance().flushRect(QM_X, QM_Y, QM_W, QM_H);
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
    const int panelH = DISPLAY_HEIGHT - panelTop + 2 * FD_R; // bottom corners fall off-screen

    gfx.fillRoundRect(0, panelTop, 480, panelH, FD_R, TFT_BLACK);
    gfx.fillRoundRect(FD_T, panelTop + FD_T, 480 - 2 * FD_T, panelH - FD_T, FD_R - FD_T, TFT_WHITE);
    gfx.fillRect(0, panelTop + FD_R + 1, FD_T, panelH - FD_R - 1, TFT_WHITE);
    gfx.fillRect(480 - FD_T, panelTop + FD_R + 1, FD_T, panelH - FD_R - 1, TFT_WHITE);

    // Function cells, left to right then top to bottom, in catalogue order. The function already
    // on screen is inverted.
    for (size_t i = 0; i < NUM_APPS; ++i) {
        const AppEntry& app = _apps[i];
        const int col = (int)(i % FD_COLS);
        const int row = (int)(i / FD_COLS);
        const int x = FD_COL_X + col * (FD_CELL_W + FD_COL_GAP);
        const int y = panelTop + 8 + row * FD_ROW_STEP;
        const bool active = (app.viewIndex == _currentViewIndex);
        const uint16_t bg = active ? TFT_BLACK : TFT_WHITE;
        const uint16_t fg = active ? TFT_WHITE : TFT_BLACK;

        gfx.drawRoundRect(x, y, FD_CELL_W, FD_CELL_H, 6, TFT_BLACK);
        gfx.fillRoundRect(x + 1, y + 1, FD_CELL_W - 2, FD_CELL_H - 2, 5, bg);
        drawNavIcon(gfx, app.viewIndex, x + 34, y + FD_CELL_H / 2, fg, bg);

        gfx.setTextColor(fg, bg);
        gfx.setTextDatum(textdatum_t::middle_left);
        gfx.setTextSize(2.5f);
        gfx.drawString(app.label, x + 66, y + FD_CELL_H / 2);
    }
}

bool UIEngine::handleFuncDrawerTouch(const TouchEvent& ev) {
    // An inward swipe from either edge closes the drawer.
    if (isEdgeBackSwipe(ev)) {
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
        const int col = (int)(i % FD_COLS);
        const int row = (int)(i / FD_COLS);
        const int x = FD_COL_X + col * (FD_CELL_W + FD_COL_GAP);
        const int y = panelTop + 8 + row * FD_ROW_STEP;
        if (ev.x >= x && ev.x <= x + FD_CELL_W && ev.y >= y && ev.y <= y + FD_CELL_H) {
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
    constexpr int X = 40;
    constexpr int Y = 230;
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
    const int viewIndex = _apps[appIndex].viewIndex;

    // Only a pick from the drawer reorders (and persists) the bar.
    if (pushHistory(viewIndex)) {
        saveNavHistory();
    }

    _funcDrawerOpen = false;
    EPDDriver::getInstance().setRefreshMode(RefreshMode::Grayscale);
    if (viewIndex == _currentViewIndex) {
        // Same function: reopen it at its root (conversation list / settings categories).
        if (_currentViewIndex >= 0 && _currentViewIndex < (int)_views.size()) {
            _views[_currentViewIndex]->resetToRoot();
        }
    } else {
        setView(viewIndex);
    }
    _needsFullRedraw = true; // the drawer must disappear even when the view did not change
}

// Last-used bar order: a tiny text file on the SD card ("2,0,1,3"), no NVS (pure UI state). Without
// a card the default order is kept for the session.
void UIEngine::loadNavHistory() {
    int order[NUM_NAV_ITEMS];
    if (!StorageManager::getInstance().loadNavHistory(order, (int)NUM_NAV_ITEMS)) return;

    // Reject duplicates / unknown ids: a hand-edited file must not leave a button blank.
    bool seen[NUM_APPS] = {false};
    const int viewCount = (int)_views.size();
    for (size_t i = 0; i < NUM_NAV_ITEMS; ++i) {
        const int v = order[i];
        if (v < 0 || v >= viewCount || v >= (int)NUM_APPS || seen[v]) return;
        seen[v] = true;
    }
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
