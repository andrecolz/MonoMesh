#pragma once
#include "hardware_profile.h"

namespace MonoMesh {
struct SettingsConfig;

// Device preferences are independent of radio state. Standard keeps its
// existing combined snapshot, Lite stores only device fields in NVS.
class SettingsService {
public:
    static SettingsService& getInstance() {
        static SettingsService instance;
        return instance;
    }
    bool saveConfig(bool withNodes = true);
    bool settingsSaveFailed() const { return _settingsSaveFailed; }
    bool reportSave(bool saved);
#if MONOMESH_HAS_LORA
    void apply(const SettingsConfig& cfg);
    void capture(SettingsConfig& cfg) const;
#else
    void load();
#endif
    int8_t getTimezoneOffset() const { return _timezoneOffset; }
    void setTimezoneOffset(int8_t hours);
    uint8_t getFrontlight() const { return _frontlight; }
    void setFrontlight(uint8_t fl) { _frontlight = (fl > 100) ? 100 : fl; }
    uint16_t getAntiGhostThreshold() const { return _antiGhostThreshold; }
    uint8_t getPowerBtnAction() const { return _powerBtnAction; }
    void setPowerBtnAction(uint8_t act) { _powerBtnAction = HardwareProfile::powerAction(act); }
    bool getClockLandscape() const { return _clockLandscape; }
    void setClockLandscape(bool en) { _clockLandscape = en; }
    bool getClockAuto() const { return _clockAuto; }
    void setClockAuto(bool en) { _clockAuto = en; }
    // Map view theme. Containers are always stored in the light style: the dark
    // palette is applied by the renderer at runtime (FLAG_DARK is ignored).
    bool getMapDarkTheme() const { return _mapDarkTheme; }
    void setMapDarkTheme(bool en) { _mapDarkTheme = en; }
    bool showStatusBar() const { return _showStatusBar; }
    void setShowStatusBar(bool visible) { _showStatusBar = visible; }
    bool showNavBar() const { return _showNavBar; }
    void setShowNavBar(bool visible) { _showNavBar = visible; }
    bool hideNavOnKey() const { return _hideNavOnKey; }
    bool autoRotate() const { return _autoRotate; }
    void setHideNavOnKey(bool enabled) { _hideNavOnKey = enabled; }
    void setAutoRotate(bool enabled) { _autoRotate = enabled; }
    bool showDrawerHandle() const { return _showDrawerHandle; }
    void setShowDrawerHandle(bool visible) { _showDrawerHandle = visible; }
    bool getClockFlip180() const { return _clockFlip180; }
    void setClockFlip180(bool en) { _clockFlip180 = en; }

private:
    SettingsService() = default;
    bool _settingsSaveFailed = false;
    int8_t _timezoneOffset = 1;
    uint8_t _frontlight = 30;
    uint16_t _antiGhostThreshold = 0; // 0 = disabled (partial updates only), see EPDDriver
    uint8_t _powerBtnAction = 1; // 0=PowerOff, 1=Standby, 2=Clock, 3=Standby+Clock (default Standby)
    bool _clockLandscape = true; // clock face orientation (default landscape)
    bool _clockFlip180 = false;  // clock face upside down (180°, for an inverted wall mount)
    bool _clockAuto = false;
    bool _mapDarkTheme = false;  // map view: inverted palette (device setting)
    bool _showStatusBar = true;
    bool _showNavBar = true;
    bool _hideNavOnKey = true;
    bool _autoRotate = true;
    bool _showDrawerHandle = false;
};
} // namespace MonoMesh
