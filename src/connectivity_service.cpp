#include "keyboard.h"
#include "connectivity_service.h"

#include <algorithm>
#include <esp_bt.h>
#include <esp_log.h>
#include <esp_wifi.h>
#include <esp_wps.h>
#include <WiFi.h>

namespace MonoMesh {

static constexpr const char* TAG = "Connectivity";
static constexpr uint32_t CONNECT_TIMEOUT_MS = 20000;
static constexpr uint32_t RECONNECT_DELAY_MS = 30000;
static constexpr uint32_t WPS_TIMEOUT_MS = 120000;
static constexpr size_t MAX_NETWORKS = 40;

struct WpsResult {
    int32_t event;
    wifi_event_sta_wps_er_success_t credentials;
};

static QueueHandle_t s_wpsResults = nullptr;

// ESP-IDF delivers WPS credentials on its event task. Only the Arduino loop drives the state
// machine and touches the UI and preferences.
static void onWpsEvent(void*, esp_event_base_t, int32_t event, void* data) {
    switch (event) {
        case WIFI_EVENT_STA_WPS_ER_SUCCESS:
        case WIFI_EVENT_STA_WPS_ER_FAILED:
        case WIFI_EVENT_STA_WPS_ER_TIMEOUT:
        case WIFI_EVENT_STA_WPS_ER_PBC_OVERLAP: {
            WpsResult result = {};
            result.event = event;
            if (event == WIFI_EVENT_STA_WPS_ER_SUCCESS && data) {
                result.credentials = *static_cast<wifi_event_sta_wps_er_success_t*>(data);
            }
            xQueueOverwrite(s_wpsResults, &result);
            break;
        }
    }
}

static bool startBluetooth() {
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) {
        esp_bt_controller_config_t config = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
        if (esp_bt_controller_init(&config) != ESP_OK) return false;
    }
    if (esp_bt_controller_enable(ESP_BT_MODE_BLE) == ESP_OK && Keyboard::start()) return true;
    if (btStarted()) btStop();
    return false;
}

ConnectivityService& ConnectivityService::getInstance() {
    static ConnectivityService service;
    return service;
}

void ConnectivityService::init() {
    if (_preferences.begin("connectivity")) {
        _wifiRequested = _preferences.getBool("wifi", false);
        _bluetoothRequested = _preferences.getBool("ble", false);
        _autoReconnect = _preferences.getBool("reconnect", true);
        _preferences.getBytes("network", &_saved, sizeof(_saved));
        _saved.ssid[32] = '\0';
        _saved.password[64] = '\0';
    }
    WiFi.persistent(false);
    WiFi.setAutoReconnect(false);
}

bool ConnectivityService::busy() const {
    return _state == WifiState::Scanning || _state == WifiState::Connecting || _state == WifiState::Wps;
}

void ConnectivityService::setState(WifiState state) {
    _state = state;
    ++_revision;
}

void ConnectivityService::setWifiEnabled(bool enabled) {
    _wifiRequested = enabled;
    _preferences.putBool("wifi", enabled);
    if (_state == WifiState::Unavailable && enabled) setState(WifiState::Off);
    ++_revision;
}

void ConnectivityService::setBluetoothEnabled(bool enabled) {
    _bluetoothRequested = enabled;
    _bluetoothFailed = false;
    _preferences.putBool("ble", enabled);
    ++_revision;
}

void ConnectivityService::setAutoReconnect(bool enabled) {
    _autoReconnect = enabled;
    _preferences.putBool("reconnect", enabled);
    if (!enabled) _retry = false;
    ++_revision;
}

void ConnectivityService::scheduleReconnect() {
    _retry = _autoReconnect && hasSavedNetwork();
    _retryAt = millis() + RECONNECT_DELAY_MS;
}

bool ConnectivityService::stopWifi() {
    if (!_wifiOn) return true;
    disconnect();
    if (!WiFi.mode(WIFI_OFF) && WiFi.getMode() != WIFI_OFF) return false;
    WiFi.scanDelete();
    _wifiOn = false;
    _networks.clear();
    setState(WifiState::Off);
    return true;
}

void ConnectivityService::suspend() {
    stopWifi();
    if (_bluetoothOn) {
        Keyboard::stop();
        _bluetoothOn = btStarted();
        ++_revision;
    }
}

void ConnectivityService::scan() {
    if (!_wifiOn || busy()) return;
    _networks.clear();
    const int16_t result = WiFi.scanNetworks(true);
    setState(result == WIFI_SCAN_RUNNING ? WifiState::Scanning : WifiState::ScanFailed);
}

void ConnectivityService::connect(const Network& network, const std::string& password) {
    if (!_wifiOn || _state == WifiState::Scanning || _state == WifiState::Wps || !network.supported) return;
    if (network.secured && (password.size() < 8 || password.size() > 64 ||
        (password.size() == 64 && password.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos))) {
        if (_state != WifiState::Connecting) setState(WifiState::InvalidPassword);
        return;
    }

    Profile profile;
    network.ssid.toCharArray(profile.ssid, sizeof(profile.ssid));
    if (network.secured) memcpy(profile.password, password.data(), password.size());
    startConnection(profile);
}

void ConnectivityService::startConnection(const Profile& profile) {
    _retry = false;
    _connected = false;
    _active = profile;
    esp_wifi_disconnect();

    wifi_config_t config = {};
    memcpy(config.sta.ssid, profile.ssid, sizeof(config.sta.ssid));
    memcpy(config.sta.password, profile.password, sizeof(config.sta.password));
    config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    config.sta.threshold.authmode = profile.password[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    config.sta.pmf_cfg.capable = true;

    if (!profile.ssid[0] || esp_wifi_set_config(WIFI_IF_STA, &config) != ESP_OK ||
        esp_wifi_connect() != ESP_OK) {
        _active = {};
        if (strcmp(profile.ssid, _saved.ssid) == 0) scheduleReconnect();
        setState(WifiState::ConnectionFailed);
        return;
    }
    _deadline = millis() + CONNECT_TIMEOUT_MS;
    setState(WifiState::Connecting);
}

void ConnectivityService::connectSaved() {
    if (_wifiOn && !busy() && hasSavedNetwork()) startConnection(_saved);
}

void ConnectivityService::disconnect() {
    if (!_wifiOn) return;
    if (_state == WifiState::Wps) esp_wifi_wps_disable();
    if (_state == WifiState::Scanning) esp_wifi_scan_stop();
    // Discard the driver's RAM profile so its initial retry cannot undo a manual disconnect.
    // The last successful profile remains in MonoMesh preferences.
    WiFi.disconnect(false, true);
    _active = {};
    _connected = false;
    _retry = false;
    setState(WifiState::Idle);
}

void ConnectivityService::startWps() {
    if (!_wifiOn || busy()) return;
    // Register once, after Arduino Wi-Fi has created the default ESP-IDF event loop.
    if (!s_wpsResults) {
        s_wpsResults = xQueueCreate(1, sizeof(WpsResult));
        if (!s_wpsResults || esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, onWpsEvent, nullptr) != ESP_OK) {
            if (s_wpsResults) vQueueDelete(s_wpsResults);
            s_wpsResults = nullptr;
            setState(WifiState::WpsFailed);
            return;
        }
    }
    disconnect();
    xQueueReset(s_wpsResults);
    esp_wps_config_t config = WPS_CONFIG_INIT_DEFAULT(WPS_TYPE_PBC);
    if (esp_wifi_wps_enable(&config) != ESP_OK || esp_wifi_wps_start(0) != ESP_OK) {
        esp_wifi_wps_disable();
        setState(WifiState::WpsFailed);
        return;
    }
    _deadline = millis() + WPS_TIMEOUT_MS;
    setState(WifiState::Wps);
}

void ConnectivityService::update() {
    if (_bluetoothOn && Keyboard::update()) ++_revision;
    if (_bluetoothRequested != _bluetoothOn && !_bluetoothFailed) {
        _bluetoothFailed = _bluetoothRequested ? !startBluetooth() : !Keyboard::stop();
        _bluetoothOn = btStarted();
        if (_bluetoothFailed) {
            _bluetoothRequested = _bluetoothOn;
            _preferences.putBool("ble", _bluetoothOn);
        }
        ++_revision;
    }
    if (!_wifiRequested && _wifiOn) {
        if (!stopWifi()) {
            _wifiRequested = true;
            _preferences.putBool("wifi", true);
            setState(WifiState::Unavailable);
        }
    } else if (_wifiRequested && !_wifiOn && _state != WifiState::Unavailable) {
        _wifiOn = WiFi.mode(WIFI_STA);
        setState(_wifiOn ? WifiState::Idle : WifiState::Unavailable);
        if (_wifiOn) {
            WiFi.setSleep(true); // modem power save while associated
            if (_autoReconnect) connectSaved();
        } else {
            _wifiRequested = false;
            _preferences.putBool("wifi", false);
        }
    }
    if (!_wifiOn) return;

    const uint32_t now = millis();
    if (_state == WifiState::Scanning) {
        const int16_t count = WiFi.scanComplete();
        if (count == WIFI_SCAN_RUNNING) return;
        for (int16_t i = 0; i < count; ++i) {
            const String ssid = WiFi.SSID(i);
            if (ssid.isEmpty()) continue;
            const auto auth = WiFi.encryptionType(i);
            const bool secured = auth != WIFI_AUTH_OPEN;
            const bool supported = auth == WIFI_AUTH_OPEN || auth == WIFI_AUTH_WPA_PSK ||
                                  auth == WIFI_AUTH_WPA2_PSK || auth == WIFI_AUTH_WPA_WPA2_PSK ||
                                  auth == WIFI_AUTH_WPA3_PSK || auth == WIFI_AUTH_WPA2_WPA3_PSK;
            const int32_t rssi = WiFi.RSSI(i);
            auto it = std::find_if(_networks.begin(), _networks.end(), [&](const Network& item) {
                return item.ssid == ssid && item.secured == secured && item.supported == supported;
            });
            if (it != _networks.end()) {
                it->rssi = std::max(it->rssi, rssi);
            } else if (_networks.size() < MAX_NETWORKS) {
                _networks.push_back({ssid, rssi, secured, supported});
            } else {
                auto weakest = std::min_element(_networks.begin(), _networks.end(),
                    [](const Network& a, const Network& b) { return a.rssi < b.rssi; });
                if (rssi > weakest->rssi) *weakest = {ssid, rssi, secured, supported};
            }
        }
        WiFi.scanDelete();
        std::stable_sort(_networks.begin(), _networks.end(),
                         [](const Network& a, const Network& b) { return a.rssi > b.rssi; });
        if (count < 0) setState(WifiState::ScanFailed);
        else if (_networks.empty()) setState(WifiState::NoNetworks);
        else setState(_connected ? WifiState::Connected : WifiState::Idle);
    }

    if (_state == WifiState::Wps) {
        WpsResult result;
        const bool finished = xQueueReceive(s_wpsResults, &result, 0) == pdTRUE;
        if (!finished && (int32_t)(now - _deadline) < 0) return;
        esp_wifi_wps_disable();
        if (finished && result.event == WIFI_EVENT_STA_WPS_ER_SUCCESS) {
            Profile profile;
            if (result.credentials.ap_cred_cnt != 0) {
                const auto& ap = result.credentials.ap_cred[0];
                memcpy(profile.ssid, ap.ssid, sizeof(ap.ssid));
                memcpy(profile.password, ap.passphrase, sizeof(ap.passphrase));
            } else {
                // With one AP the ESP-IDF WPS enrollee sets the station configuration itself.
                wifi_config_t config = {};
                if (esp_wifi_get_config(WIFI_IF_STA, &config) == ESP_OK) {
                    memcpy(profile.ssid, config.sta.ssid, sizeof(config.sta.ssid));
                    memcpy(profile.password, config.sta.password, sizeof(config.sta.password));
                }
            }
            if (profile.ssid[0]) {
                startConnection(profile);
                return;
            }
        }
        setState(WifiState::WpsFailed);
        return;
    }

    if (_state == WifiState::Connecting) {
        wifi_ap_record_t ap = {};
        if (WiFi.status() == WL_CONNECTED && esp_wifi_sta_get_ap_info(&ap) == ESP_OK &&
            strcmp(reinterpret_cast<const char*>(ap.ssid), _active.ssid) == 0) {
            _connected = true;
            if (memcmp(&_saved, &_active, sizeof(_saved)) != 0) {
                _saved = _active;
                if (_preferences.putBytes("network", &_saved, sizeof(_saved)) != sizeof(_saved)) {
                    ESP_LOGW(TAG, "Could not persist Wi-Fi credentials");
                }
            }
            setState(WifiState::Connected);
        } else if ((int32_t)(now - _deadline) >= 0) {
            const bool wasSaved = strcmp(_active.ssid, _saved.ssid) == 0;
            disconnect();
            if (wasSaved) scheduleReconnect();
            setState(WifiState::ConnectionFailed);
        }
    } else if (_connected && WiFi.status() != WL_CONNECTED) {
        _connected = false;
        scheduleReconnect();
        setState(WifiState::Idle);
    } else if (_retry && (int32_t)(now - _retryAt) >= 0) {
        connectSaved();
    }
}

} // namespace MonoMesh
