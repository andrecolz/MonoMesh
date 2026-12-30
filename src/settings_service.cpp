#include "settings_service.h"
#include "bsp_papermono.h"
#include "epd_driver.h"
#include "ui_engine.h"
#if MONOMESH_HAS_LORA
#include "mesh_service.h"
#else
#include <Preferences.h>
#endif

namespace MonoMesh {
bool SettingsService::reportSave(bool saved) {
    if (_settingsSaveFailed != !saved) {
        _settingsSaveFailed = !saved;
        UIEngine::getInstance().requestFullRefresh();
    }
    return saved;
}

void SettingsService::setTimezoneOffset(int8_t hours) {
    if (hours < -12) hours = -12;
    if (hours > 14) hours = 14;
    const int8_t delta = (int8_t)(hours - _timezoneOffset);
    _timezoneOffset = hours;
    BSP::getInstance().setTimezoneOffset(hours);
    // The RTC stores local wall-clock time: shift it by the offset delta so the displayed time
    // follows the new timezone at once (fixes "clock one hour behind" with a single tap).
    if (delta != 0 && BSP::getInstance().isRtcValid()) {
        BSP::getInstance().addRtcSeconds((int32_t)delta * 3600);
    }
#if MONOMESH_HAS_LORA
    MeshService::getInstance().invalidateEpochCache();
#endif
    ESP_LOGI("Settings", "Timezone offset set to UTC%+d", (int)hours);
    // Persistence is left to the caller (the settings screen debounces it): saving here also rewrote
    // the whole node CSV on every single stepper tap.
}

#if MONOMESH_HAS_LORA
bool SettingsService::saveConfig(bool withNodes) {
    return MeshService::getInstance().saveConfig(withNodes);
}

void SettingsService::apply(const SettingsConfig& cfg) {
    _frontlight = cfg.frontlight;
    _antiGhostThreshold = cfg.antiGhostThreshold;
    // The counter is disabled by default (0): the automatic full clear used to be dead code
    // because the value was never applied here.
    EPDDriver::getInstance().setAntiGhostingThreshold(_antiGhostThreshold);
    // 0..3 = PowerOff/Standby/Clock/Standby+Clock; anything else (stale blob) falls back to Standby
    _powerBtnAction = (cfg.powerBtnAction <= 3) ? cfg.powerBtnAction : 1;
    _clockLandscape = cfg.clockLandscape;
    _clockAuto = cfg.clockAuto;
    _mapDarkTheme = cfg.mapDarkTheme;
    _showStatusBar = cfg.showStatusBar;
    _showNavBar = cfg.showNavBar;
    _hideNavOnKey = cfg.hideNavOnKey;
    _autoRotate = cfg.autoRotate;
    _showDrawerHandle = cfg.showDrawerHandle;
    _clockFlip180 = cfg.clockFlip180;
    _timezoneOffset = cfg.timezoneOffset;
    BSP::getInstance().setLedNotifications(cfg.ledNotifications);
    BSP::getInstance().setBuzzerVolume(cfg.buzzerVolume);
    BSP::getInstance().setBuzzerMode((cfg.buzzerMode <= 4) ? static_cast<BSP::BuzzerMode>(cfg.buzzerMode)
                                                           : BSP::BuzzerMode::All);
    BSP::getInstance().setTimezoneOffset(_timezoneOffset);
}

void SettingsService::capture(SettingsConfig& cfg) const {
    cfg.frontlight = _frontlight;
    cfg.powerBtnAction = _powerBtnAction;
    cfg.antiGhostThreshold = _antiGhostThreshold;
    cfg.clockLandscape = _clockLandscape;
    cfg.clockAuto = _clockAuto;
    cfg.mapDarkTheme = _mapDarkTheme;
    cfg.showStatusBar = _showStatusBar;
    cfg.showNavBar = _showNavBar;
    cfg.hideNavOnKey = _hideNavOnKey;
    cfg.autoRotate = _autoRotate;
    cfg.showDrawerHandle = _showDrawerHandle;
    cfg.clockFlip180 = _clockFlip180;
    cfg.buzzerMode = static_cast<uint8_t>(BSP::getInstance().getBuzzerMode());
    cfg.timezoneOffset = _timezoneOffset;
    cfg.ledNotifications = BSP::getInstance().getLedNotifications();
    cfg.buzzerVolume = BSP::getInstance().getBuzzerVolume();
}
#else
namespace {
// Byte fields keep the v1 record independent of compiler padding.
struct LitePreferences {
    uint8_t frontlight, power, landscape, flip, autoClock, dark, status, nav;
    uint8_t hideOnKey, rotate, handle, volume, muted;
    int8_t timezone;
};
static_assert(sizeof(LitePreferences) == 14, "Bump the NVS key on layout changes");
constexpr char KEY[] = "deviceLite1";
}

void SettingsService::load() {
    Preferences prefs;
    LitePreferences cfg;
    if (!prefs.begin("monomesh", true) || prefs.getBytesLength(KEY) != sizeof(cfg) ||
        prefs.getBytes(KEY, &cfg, sizeof(cfg)) != sizeof(cfg)) return;
    setFrontlight(cfg.frontlight);
    setPowerBtnAction(cfg.power);
    _clockLandscape = cfg.landscape;
    _clockFlip180 = cfg.flip;
    _clockAuto = cfg.autoClock;
    _mapDarkTheme = cfg.dark;
    _showStatusBar = cfg.status;
    _showNavBar = cfg.nav;
    _hideNavOnKey = cfg.hideOnKey;
    _autoRotate = cfg.rotate;
    _showDrawerHandle = cfg.handle;
    auto& bsp = BSP::getInstance();
    bsp.setBuzzerVolume(cfg.volume);
    bsp.setBuzzerMode(cfg.muted ? BSP::BuzzerMode::Disabled : BSP::BuzzerMode::All);
    if (cfg.timezone >= -12 && cfg.timezone <= 14) _timezoneOffset = cfg.timezone;
    bsp.setTimezoneOffset(_timezoneOffset);
}

bool SettingsService::saveConfig(bool) {
    auto& bsp = BSP::getInstance();
    LitePreferences cfg{_frontlight, _powerBtnAction, _clockLandscape, _clockFlip180,
        _clockAuto, _mapDarkTheme, _showStatusBar, _showNavBar, _hideNavOnKey,
        _autoRotate, _showDrawerHandle, bsp.getBuzzerVolume(),
        bsp.getBuzzerMode() == BSP::BuzzerMode::Disabled, _timezoneOffset};
    Preferences prefs;
    return reportSave(prefs.begin("monomesh", false) &&
                      prefs.putBytes(KEY, &cfg, sizeof(cfg)) == sizeof(cfg));
}
#endif
} // namespace MonoMesh
