#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include <string>
#include <vector>

namespace MonoMesh {

class ConnectivityService {
public:
    enum class WifiState : uint8_t {
        Off, Idle, Scanning, NoNetworks, ScanFailed, Connecting, Connected, InvalidPassword, ConnectionFailed,
        Wps, WpsFailed, Unavailable
    };

    struct Network {
        String ssid;
        int32_t rssi;
        bool secured;
        bool supported;
    };

    static ConnectivityService& getInstance();
    void init();
    void update();
    void suspend();

    bool wifiEnabled() const { return _wifiOn; }
    bool bluetoothEnabled() const { return _bluetoothOn; }
    bool wifiRequested() const { return _wifiRequested; }
    bool bluetoothRequested() const { return _bluetoothRequested; }
    bool bluetoothFailed() const { return _bluetoothFailed; }
    bool autoReconnect() const { return _autoReconnect; }
    bool hasSavedNetwork() const { return _saved.ssid[0] != '\0'; }
    bool wifiConnected() const { return _connected; }
    bool isConnectedTo(const Network& network) const {
        return _connected && network.ssid == _active.ssid && network.secured == (_active.password[0] != '\0');
    }
    bool busy() const;
    WifiState wifiState() const { return _state; }
    const char* connectedSsid() const { return _active.ssid; }
    const std::vector<Network>& networks() const { return _networks; }
    uint32_t revision() const { return _revision; }

    void setWifiEnabled(bool enabled);
    void setBluetoothEnabled(bool enabled);
    void setAutoReconnect(bool enabled);
    void scan();
    void connect(const Network& network, const std::string& password);
    void connectSaved();
    void disconnect();
    void startWps();

private:
    struct Profile {
        char ssid[33] = {};
        char password[65] = {};
    };

    void setState(WifiState state);
    void startConnection(const Profile& profile);
    void scheduleReconnect();
    bool stopWifi();

    Preferences _preferences;
    bool _wifiRequested = false;
    bool _bluetoothRequested = false;
    bool _wifiOn = false;
    bool _bluetoothOn = false;
    bool _bluetoothFailed = false;
    bool _autoReconnect = true;
    bool _connected = false;
    bool _retry = false;
    uint32_t _retryAt = 0;
    uint32_t _deadline = 0;
    uint32_t _revision = 0;
    WifiState _state = WifiState::Off;
    Profile _saved;
    Profile _active;
    std::vector<Network> _networks;
};

} // namespace MonoMesh
