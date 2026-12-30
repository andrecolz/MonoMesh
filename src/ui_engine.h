#pragma once

#include <Arduino.h>
#include <M5Unified.h>
#include <array>
#include "hardware_profile.h"
#include <string>
#include <functional>
#include "views/view_base.h"
#include "touch_manager.h"
#include "epd_driver.h"

namespace MonoMesh {

// Minimal cog used by the nav bar and by the settings header. Declared here so both the UI engine
// and the settings widgets draw the exact same glyph.
void drawGearIcon(M5GFX& gfx, int cx, int cy, uint16_t color, uint16_t bg, int radius = 15);

void drawWifiIcon(M5GFX& gfx, int cx, int cy, uint16_t color, int radius = 20,
                  bool disconnected = false, uint16_t background = TFT_WHITE);
void drawBluetoothIcon(M5GFX& gfx, int cx, int cy, uint16_t color, int halfHeight = 13);

class UIEngine {
public:
    static UIEngine& getInstance() {
        static UIEngine instance;
        return instance;
    }

    bool init();
    void update();
    void render();

    // View Navigation
    bool setView(int viewIndex);
    void openFirmwareUpdate();
    int getCurrentViewIndex() const { return _currentViewIndex; }
    bool isMicViewVisible() const;
#if MONOMESH_HAS_LORA
    bool isAdsbViewVisible() const; // true even when a menu covers ADS-B (physical escape)
    void exitAdsbView();
#else
    static constexpr bool isAdsbViewVisible() { return false; }
#endif
    // Pagination from the physical buttons: direction -1 = page up, +1 = page down. Returns false
    // when an overlay (keyboard/quick menu) owns the screen or the view has no pages.
    bool scrollCurrentView(int8_t direction);

    // Top Status Bar
    void requestStatusBarRedraw();

    // Virtual Keyboard
    void openKeyboard(const std::string& initialText, std::function<void(const std::string&)> onSend,
                      bool password = false);
    void closeKeyboard();
    void editKeyboard(Keyboard::Key key);
    bool isKeyboardOpen() const { return _keyboardOpen; }

    // Quick Settings Menu
    void openQuickMenu();
    void closeQuickMenu();
    bool isQuickMenuOpen() const { return _quickMenuOpen; }

    // Function Drawer (swipe up from the bottom bar): catalogue of every function, while the nav
    // bar keeps showing the last four selected from here.
    void openFuncDrawer();
    void closeFuncDrawer();
    bool isFuncDrawerOpen() const { return _funcDrawerOpen; }

    // Fast partial refresh helper
    void requestPartialRefresh(int32_t x, int32_t y, int32_t w, int32_t h);
    void requestFullRefresh();

private:
    UIEngine() = default;
    ~UIEngine() = default;

    int _currentViewIndex = 0;
    std::array<ViewBase*, HardwareProfile::ViewCount> _views{};
#if MONOMESH_HAS_LORA
    uint32_t _adsbLastTouchAt = 0;
    bool _adsbExitAwaitPanel = false;
#endif

    // Navigation Bar State. The bar always has 4 buttons: _navHistory maps each position to a
    // function, most recently selected first (only a pick from the drawer reorders it).
    static constexpr size_t NUM_NAV_ITEMS = HardwareProfile::navCount;
    static constexpr int NAV_SIDE_MARGIN = 14; // matches the list cards
    static constexpr int NAV_ITEM_GAP = 8;
    static int navItemWidth() {
        return (M5.Display.width() - 2 * NAV_SIDE_MARGIN - (int(NUM_NAV_ITEMS) - 1) * NAV_ITEM_GAP) /
               int(NUM_NAV_ITEMS);
    }
    static int navItemX(size_t index) {
        return NAV_SIDE_MARGIN + int(index) * (navItemWidth() + NAV_ITEM_GAP);
    }

    static constexpr int SETTINGS_VIEW_INDEX = HardwareProfile::Settings;
    static constexpr int MIC_VIEW_INDEX = HardwareProfile::Mic;
    static constexpr int ADSB_VIEW_INDEX = HardwareProfile::Adsb;
    static constexpr int NOTES_VIEW_INDEX = HardwareProfile::Notes;
    static constexpr size_t NUM_APPS = HardwareProfile::appCount;
    int _navHistory[NUM_NAV_ITEMS]{};

    // Status Bar & Redraw tracking
    bool _lastChargingState = false;
    uint8_t _lastRadioIcons = 0;
    bool _needsQuickRedraw = false;
#if MONOMESH_HAS_LORA
    bool _lastRxActive = false;
    bool _lastTxActive = false;
#endif
    bool _needsFullRedraw = true;
    bool _needsStatusRedraw = true;
    bool _needsNavRedraw = true;

    // Quick Menu Overlay State
    int _quickFocus = -1;
    bool _quickMenuOpen = false;
    enum class QuickStep : uint8_t { None, Dimmer, Brighter, Quieter, Louder };
    QuickStep _quickStep = QuickStep::None;
    uint32_t _quickRepeatAt = 0;
    bool _quickStepChanged = false;

    static QuickStep quickStepAt(int x, int y);
    void updateQuickStep(uint32_t now);
    void applyQuickStep();
    void finishQuickStep();

    enum class QuickRadio : uint8_t { None, LoRa, Wifi, Bluetooth };
    QuickRadio _quickRadioHold = QuickRadio::None;
    uint32_t _quickRadioHoldAt = 0;
    bool _swallowQuickRadioRelease = false;

    static QuickRadio quickRadioAt(int x, int y);
    void updateQuickRadioHold(uint32_t now);
    void openQuickRadioSettings(QuickRadio radio);

    // Function Drawer Overlay State
    void drawDrawerCell(M5GFX&, size_t index);
    void updateRotation(uint32_t now);
    size_t _drawerFocus = 0;
    size_t _paintedDrawerFocus = 0;
    bool _funcDrawerOpen = false;

    // Alarm popup: shown while an alarm rings in the normal UI (in standby/clock the alarm uses the
    // clock face + banner instead). It is the topmost overlay and owns every touch while it is up.
#if MONOMESH_HAS_LORA
    bool _meshTimePopupOpen = false;
#else
    static constexpr bool _meshTimePopupOpen = false;
#endif
    bool _alarmPopupOpen = false;
    bool _alarmSaveFailed = false;
    bool _alarmPopupSwallow = false;   // swallow the rest of the gesture that dismissed the popup

    // Virtual Keyboard State
    enum class KeyShift : uint8_t { Off, Once, Lock };
    bool _keyboardOpen = false;
    bool _keyboardPassword = false;
    bool _keyboardSymbols = false;
    size_t _keyboardLimit = 0;
    std::string _keyboardBuffer;
    size_t _keyboardPos = 0;
    uint32_t _lightSaveAt = 0;
    void dispatchKey(Keyboard::Key key);
    void submitKeyboard();
    KeyShift _keyShift = KeyShift::Off;
    std::function<void(const std::string&)> _onKeyboardSend;

    ViewBase* currentView() const;
    void drawStatusBar(M5GFX& gfx);
    void drawNavBar(M5GFX& gfx);
    void drawKeyboard(M5GFX& gfx);
    void drawKeyboardPreview(M5GFX& gfx);
    void drawQuickMenu(M5GFX& gfx);
    void drawFuncDrawer(M5GFX& gfx);
    void drawAlarmPopup(M5GFX& gfx);
    bool handleKeyboardTouch(const TouchEvent& ev);
    bool handleNavBarTouch(const TouchEvent& ev);
    bool handleQuickMenuTouch(const TouchEvent& ev);
    bool handleFuncDrawerTouch(const TouchEvent& ev);
    bool handleAlarmPopupTouch(const TouchEvent& ev);

    // Drawer helpers: moves a function to the front of the bar order (returns true when it really
    // changed) and persists it (SD only).
    bool pushHistory(int viewIndex);
    void selectApp(size_t appIndex);
    void loadNavHistory();
    void saveNavHistory() const;

    void drawPowerIcon(M5GFX& gfx, int cx, int cy, int radius);
    void drawChargingBolt(M5GFX& gfx, int cx, int cy);
    void drawRadioActivityIcon(M5GFX& gfx, int cx, int cy);
    void drawLedIcon(M5GFX& gfx, int cx, int cy, bool active);
    void drawSpeakerIcon(M5GFX& gfx, int cx, int cy, bool muted);
};

} // namespace MonoMesh
