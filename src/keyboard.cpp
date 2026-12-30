#include "ble_devices.h"
#include "keyboard.h"
#include <Arduino.h>
#include <Preferences.h>
#include <esp_bt_main.h>
#include <esp_gap_ble_api.h>
#include <esp_gattc_api.h>
#include <esp_gatt_common_api.h>
#include <mutex>

namespace MonoMesh {
namespace Bluetooth {
bool stop();
using Keyboard::decode;
using Keyboard::Key;
using Keyboard::Keys;
using Keyboard::State;
namespace {
// Bluedroid dispatches GAP and GATT on BTC. Serialize them with loop() and
// keep blocking operations (bond lookup, NVS writes and deinit) off that stack.
std::mutex guard;
using Lock = std::lock_guard<std::mutex>;
struct Peer {
    esp_bd_addr_t addr;
    uint8_t type;
    char name[24];
};
// Keep the original NVS peer layout across upgrades. Scan-only properties
// (RSSI, appearance, connection flags) never become an authorization token.
Peer target, saved;
struct ScanResult {
    Device row;
    uint8_t type;
};
ScanResult found[MaxDevices];
bool automatic = true, savedKeyboard = false, expectKeyboard = false;
int services;
bool comparing, repair, resumeBond;
uint32_t number;
bool samePeer(const uint8_t* a, const uint8_t* b) {
    return !memcmp(a, b, 6);
}
int count;
bool enabled, changed, manual, paused, secure, scanning;
enum Phase {
    Idle,
    Opening,
    Pairing,
    Negotiating,
    Discovering,
    Mapping,
    Reference,
    Registering,
    Subscribe,
    Authorizing,
    Ready,
    Closing
};
Phase phase;
uint32_t deadline, retry;
char message[48];
esp_gatt_if_t client = ESP_GATT_IF_NONE;
uint16_t conn, first, last, mapHandle, led;
uint8_t map[512];
size_t mapLen;
struct Report {
    uint16_t handle, ref, ccc;
    uint8_t id;
    bool registered, keyboardInput;
    Keys keys;
};
Report reports[10];
int total, indexReport, inputs;
QueueHandle_t queue;
State keyboard;
Preferences prefs;

void show(const char* msg) {
    snprintf(message, sizeof message, "%s", msg);
    changed = true;
}
bool same(const uint8_t* addr) {
    return !memcmp(target.addr, addr, 6);
}
bool known() {
    return saved.name[0];
}
bool bonded() {
    // Bluedroid ORs available key types into the caller's mask. An identity
    // entry alone does not mean the central can restore link encryption.
    esp_ble_bond_dev_t list[15] = {};
    int n = 15;
    if (esp_ble_get_bond_device_list(&n, list) != ESP_OK)
        return false;
    for (int i = 0; i < n; i++)
        if (same(list[i].bd_addr))
            return (list[i].bond_key.key_mask & ESP_BLE_ENC_KEY_MASK) != 0;
    return false;
}
void reset(const char* reason) {
    for (int i = 0; i < total; i++)
        if (reports[i].registered && client != ESP_GATT_IF_NONE)
            esp_ble_gattc_unregister_for_notify(client, target.addr, reports[i].handle);
    total = 0;
    comparing = false;
    phase = Idle;
    changed = true;
    secure = false;
    manual = false;
    retry = millis() + 8000;
    keyboard = State{};
    xQueueReset(queue);
    if (reason)
        show(reason);
}
void closeLink(const char* reason) {
    ESP_LOGI("BLE", "closing phase %d: %s", int(phase), reason);
    secure = false;
    if (phase != Idle) {
        phase = Closing;
        deadline = millis() + 4000;
        esp_ble_gap_disconnect(target.addr);
    }
    if (reason)
        show(reason);
}
void openPeer() {
    inputs = services = 0;
    resumeBond = bonded();
    ESP_LOGI("BLE", "Opening GATT: requested=%s saved=%d encryption-key=%d", manual ? "pair" : "resume",
             known(), resumeBond);
    if (!manual && !resumeBond) {
        paused = repair = true;
        show("Bond incomplete: pair again");
        return;
    }
    // Request authenticated pairing on a new association. For an existing
    // bond use the saved security level and do not initiate an upgrade.
    uint8_t auth = resumeBond ? ESP_LE_AUTH_REQ_SC_BOND : ESP_LE_AUTH_REQ_SC_MITM_BOND;
    if (esp_ble_gap_set_security_param(ESP_BLE_SM_AUTHEN_REQ_MODE, &auth, 1) != ESP_OK) {
        show("Security setup failed");
        return;
    }
    phase = Opening;
    deadline = millis() + 45000;
    show("Connecting");
    if (esp_ble_gattc_open(client, target.addr, (esp_ble_addr_type_t)target.type, true) != ESP_OK)
        reset("Open failed");
}
void remember(esp_ble_gap_cb_param_t::ble_scan_result_evt_param& r) {
    int i = 0;
    while (i < count && !samePeer(found[i].row.address, r.bda))
        ++i;
    ScanResult entry = i < count ? found[i] : ScanResult{};
    Device& row = entry.row;
    memcpy(row.address, r.bda, 6);
    entry.type = r.ble_addr_type;
    row.rssi = r.rssi;
    row.connectable |= r.ble_evt_type == ESP_BLE_EVT_CONN_ADV || r.ble_evt_type == ESP_BLE_EVT_CONN_DIR_ADV;
    row.parse(r.ble_adv, r.adv_data_len);
    row.parse(r.ble_adv + r.adv_data_len, r.scan_rsp_len);
    if (r.ble_evt_type == ESP_BLE_EVT_SCAN_RSP && row.hid)
        row.connectable = true;
    row.saved = known() && samePeer(saved.addr, r.bda);
    if (row.saved && savedKeyboard)
        row.keyboard = true;
    if (i == MaxDevices) {
        auto weakest = std::min_element(found, found + count, [](const ScanResult& a, const ScanResult& b) {
            return a.row.priority() < b.row.priority();
        });
        if (weakest->row.priority() < row.priority())
            *weakest = entry;
        return;
    }
    found[i] = entry;
    if (i == count)
        ++count;
}
void search() {
    phase = Discovering;
    first = last = mapHandle = led = total = inputs = 0;
    show("Discovering");
    if (esp_ble_gattc_search_service(client, conn, nullptr) != ESP_OK)
        closeLink("GATT search failed");
}
void gap(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t* p) {
    Lock lock(guard);
    if (!enabled)
        return;
    switch (event) {
    case ESP_GAP_BLE_SCAN_PARAM_SET_COMPLETE_EVT:
        if (scanning && esp_ble_gap_start_scanning(6) != ESP_OK) {
            scanning = false;
            show("Scan failed");
        }
        break;
    case ESP_GAP_BLE_SCAN_START_COMPLETE_EVT:
        if (p->scan_start_cmpl.status) {
            scanning = false;
            show("Scan failed");
        }
        break;
    case ESP_GAP_BLE_SCAN_RESULT_EVT:
        if (!scanning)
            break;
        if (p->scan_rst.search_evt == ESP_GAP_SEARCH_INQ_RES_EVT)
            remember(p->scan_rst);
        if (p->scan_rst.search_evt == ESP_GAP_SEARCH_INQ_CMPL_EVT) {
            scanning = false;
            // Keep the Bluetooth callback stack bounded for dense scans.
            for (int i = 1; i < count; ++i) {
                for (int j = i; j > 0; --j) {
                    const auto& a = found[j].row;
                    const auto& b = found[j - 1].row;
                    if (a.priority() < b.priority() || (a.priority() == b.priority() && a.rssi <= b.rssi))
                        break;
                    std::swap(found[j], found[j - 1]);
                }
            }
            show(count ? "Select a device" : "No devices found");
        }
        break;
    case ESP_GAP_BLE_SEC_REQ_EVT: {
        auto addr = p->ble_security.ble_req.bd_addr;
        esp_ble_gap_security_rsp(addr, same(addr) && (phase == Opening || phase == Pairing) &&
                                           (manual || (!paused && known())));
        break;
    }
    case ESP_GAP_BLE_NC_REQ_EVT: {
        auto& request = p->ble_security.key_notif;
        if (!manual || phase != Pairing || !same(request.bd_addr)) {
            esp_ble_confirm_reply(request.bd_addr, false);
            break;
        }
        number = request.passkey;
        comparing = true;
        show("Compare code");
        break;
    }
    case ESP_GAP_BLE_PASSKEY_NOTIF_EVT:
        if (phase == Pairing && same(p->ble_security.key_notif.bd_addr)) {
            snprintf(message, sizeof message, "PIN %06lu", (unsigned long)p->ble_security.key_notif.passkey);
            changed = true;
        }
        break;
    case ESP_GAP_BLE_AUTH_CMPL_EVT: {
        auto& a = p->ble_security.auth_cmpl;
        if (phase != Pairing || !same(a.bd_addr))
            break;
        comparing = false;
        ESP_LOGI("BLE", "Authentication: resume=%d success=%d reason=0x%02x", resumeBond, a.success,
                 a.fail_reason);
        if (!a.success) {
            if (a.fail_reason == 0x50) {
                paused = true;
                repair = known() && same(saved.addr);
                closeLink("Auth rejected (0x50)");
                break;
            }
            char reason[40];
            snprintf(reason, sizeof reason, "Pairing failed (0x%02X)", a.fail_reason);
            closeLink(reason);
            break;
        }
        secure = true;
        phase = Negotiating;
        if (esp_ble_gattc_send_mtu_req(client, conn) != ESP_OK)
            search();
        break;
    }
    default:
        break;
    }
}
uint16_t descriptor(uint16_t h, uint16_t uuid) {
    esp_bt_uuid_t u = {};
    u.len = 2;
    u.uuid.uuid16 = uuid;
    esp_gattc_descr_elem_t d;
    uint16_t n = 1;
    return esp_ble_gattc_get_descr_by_char_handle(client, conn, h, u, &d, &n) == ESP_GATT_OK && n ? d.handle
                                                                                                  : 0;
}
void nextReport() {
    if (++indexReport < total) {
        phase = Reference;
        if (esp_ble_gattc_read_char_descr(client, conn, reports[indexReport].ref, ESP_GATT_AUTH_REQ_NONE) !=
            ESP_OK)
            closeLink("Report error");
        return;
    }
    if (!inputs && expectKeyboard) {
        closeLink("HID input unavailable");
        return;
    }
    phase = Authorizing;
}
void discover() {
    if (!first) {
        if (expectKeyboard)
            closeLink("HID service unavailable");
        else if (services)
            phase = Authorizing;
        else
            closeLink("No GATT services");
        return;
    }
    static esp_gattc_char_elem_t chars[24];
    uint16_t n = 24;
    if (esp_ble_gattc_get_all_char(client, conn, first, last, chars, &n, 0) != ESP_GATT_OK) {
        closeLink("HID error");
        return;
    }
    for (int i = 0; i < n; i++) {
        auto& c = chars[i];
        if (c.uuid.len != 2)
            continue;
        if (c.uuid.uuid.uuid16 == 0x2a4b)
            mapHandle = c.char_handle;
        if (c.uuid.uuid.uuid16 != 0x2a4d || total == 10)
            continue;
        Report r = {};
        r.handle = c.char_handle;
        r.ref = descriptor(r.handle, 0x2908);
        if (c.properties & ESP_GATT_CHAR_PROP_BIT_NOTIFY)
            r.ccc = descriptor(r.handle, 0x2902);
        if (r.ref)
            reports[total++] = r;
    }
    phase = Mapping;
    if (!mapHandle || !total ||
        esp_ble_gattc_read_char(client, conn, mapHandle, ESP_GATT_AUTH_REQ_NONE) != ESP_OK)
        closeLink("No report map");
}
void notify(esp_ble_gattc_cb_param_t* p) {
    Keys all = {};
    bool valid = false;
    for (int i = 0; i < total; i++) {
        auto& r = reports[i];
        if (r.handle == p->notify.handle && r.ccc) {
            Keys k;
            if (!decode(map, mapLen, r.id, p->notify.value, p->notify.value_len, k))
                return;
            r.keys = k;
            valid = true;
        }
        for (int j = 0; j < 32; j++)
            all[j] |= r.keys[j];
    }
    if (!valid)
        return;
    keyboard.apply(all, millis(), [](Key k) {
        if (xQueueSend(queue, &k, 0) != pdTRUE)
            show("Input overflow");
        if (k.code == 57 && led) {
            uint8_t value = k.caps ? 2 : 0;
            esp_ble_gattc_write_char(client, conn, led, 1, &value, ESP_GATT_WRITE_TYPE_RSP,
                                     ESP_GATT_AUTH_REQ_NONE);
        }
    });
}
void gatt(esp_gattc_cb_event_t event, esp_gatt_if_t id, esp_ble_gattc_cb_param_t* p) {
    Lock lock(guard);
    if (!enabled)
        return;
    if (event == ESP_GATTC_REG_EVT) {
        if (!p->reg.status) {
            client = id;
            show("Idle");
        } else
            show("GATT error");
        return;
    }
    if (id != client && id != ESP_GATT_IF_NONE)
        return;
    switch (event) {
    case ESP_GATTC_OPEN_EVT:
        if (!same(p->open.remote_bda))
            break;
        if (p->open.status) {
            if (phase == Opening)
                reset("Open failed");
            break;
        }
        conn = p->open.conn_id;
        if (phase != Opening) {
            esp_ble_gattc_close(client, conn);
            break;
        }
        phase = Pairing;
        show(resumeBond ? "Restoring encryption" : "Pairing");
        if (esp_ble_set_encryption(target.addr, ESP_BLE_SEC_ENCRYPT) != ESP_OK)
            closeLink("Encryption error");
        break;
    case ESP_GATTC_DISCONNECT_EVT:
        if (same(p->disconnect.remote_bda) && phase != Idle) {
            ESP_LOGI("BLE", "disconnect phase=%d reason=0x%02x", int(phase), p->disconnect.reason);
            if (phase == Closing)
                reset(nullptr);
            else {
                char detail[48];
                const char* stage = phase == Pairing   ? "Pairing"
                                    : phase == Ready   ? "Link"
                                    : phase == Opening ? "Connection"
                                                       : "GATT";
                snprintf(detail, sizeof detail, "%s lost (0x%02X)", stage, p->disconnect.reason);
                reset(detail);
            }
        }
        break;
    case ESP_GATTC_CFG_MTU_EVT:
        if (phase == Negotiating && p->cfg_mtu.conn_id == conn)
            search();
        break;
    case ESP_GATTC_SEARCH_RES_EVT:
        if (phase == Discovering)
            ++services;
        if (phase == Discovering && p->search_res.srvc_id.uuid.len == 2 &&
            p->search_res.srvc_id.uuid.uuid.uuid16 == 0x1812) {
            first = p->search_res.start_handle;
            last = p->search_res.end_handle;
        }
        break;
    case ESP_GATTC_SEARCH_CMPL_EVT:
        if (phase == Discovering)
            discover();
        break;
    case ESP_GATTC_READ_CHAR_EVT:
        if (phase != Mapping)
            break;
        mapLen = p->read.value_len;
        if (p->read.status || !mapLen || mapLen > sizeof map) {
            closeLink("Invalid HID map");
            break;
        }
        memcpy(map, p->read.value, mapLen);
        indexReport = -1;
        nextReport();
        break;
    case ESP_GATTC_READ_DESCR_EVT: {
        if (phase != Reference)
            break;
        auto& r = reports[indexReport];
        if (!p->read.status && p->read.value_len == 2) {
            r.id = p->read.value[0];
            uint8_t zero[64] = {};
            Keys k;
            bool supported = decode(map, mapLen, r.id, zero, sizeof zero, k, &r.keyboardInput);
            if (supported && r.keyboardInput && p->read.value[1] == 2)
                led = r.handle;
            if (supported && p->read.value[1] == 1 && r.ccc) {
                phase = Registering;
                if (esp_ble_gattc_register_for_notify(client, target.addr, r.handle) != ESP_OK)
                    closeLink("Notify error");
                break;
            }
        }
        nextReport();
        break;
    }
    case ESP_GATTC_REG_FOR_NOTIFY_EVT: {
        if (phase != Registering)
            break;
        reports[indexReport].registered = !p->reg_for_notify.status;
        uint8_t on[] = {1, 0};
        phase = Subscribe;
        if (p->reg_for_notify.status ||
            esp_ble_gattc_write_char_descr(client, conn, reports[indexReport].ccc, 2, on,
                                           ESP_GATT_WRITE_TYPE_RSP, ESP_GATT_AUTH_REQ_NONE) != ESP_OK)
            closeLink("Subscribe error");
        break;
    }
    case ESP_GATTC_WRITE_DESCR_EVT:
        if (phase == Subscribe) {
            if (!p->write.status) {
                if (reports[indexReport].keyboardInput)
                    inputs++;
            } else if (reports[indexReport].keyboardInput) {
                closeLink("Notifications rejected");
                break;
            }
            nextReport();
        }
        break;
    case ESP_GATTC_NOTIFY_EVT:
        if (secure && phase == Ready && p->notify.conn_id == conn && same(p->notify.remote_bda))
            notify(p);
        break;
    default:
        break;
    }
}
} // namespace
bool start() {
    if (!queue)
        queue = xQueueCreate(192, sizeof(Key));
    if (!queue || esp_bluedroid_init() != ESP_OK)
        return false;
    if (esp_bluedroid_enable() != ESP_OK) {
        esp_bluedroid_deinit();
        return false;
    }
    prefs.begin("hid-host");
    automatic = prefs.getBool("automatic", true);
    savedKeyboard = prefs.getBool("keyboard", true);
    saved = {};
    if (prefs.isKey("peer") && prefs.getBytesLength("peer") == sizeof saved)
        prefs.getBytes("peer", &saved, sizeof saved);
    count = total = 0;
    esp_ble_gatt_set_local_mtu(ESP_GATT_MAX_MTU_SIZE);
    repair = paused = scanning = false;
    enabled = true;
    client = ESP_GATT_IF_NONE;
    reset("Starting");
    retry = millis();
    uint8_t auth = ESP_LE_AUTH_REQ_SC_BOND, io = ESP_IO_CAP_IO,
            keys = ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK;
    if (esp_ble_gap_register_callback(gap) != ESP_OK || esp_ble_gattc_register_callback(gatt) != ESP_OK ||
        esp_ble_gap_set_security_param(ESP_BLE_SM_AUTHEN_REQ_MODE, &auth, 1) != ESP_OK ||
        esp_ble_gap_set_security_param(ESP_BLE_SM_IOCAP_MODE, &io, 1) != ESP_OK ||
        esp_ble_gap_set_security_param(ESP_BLE_SM_SET_INIT_KEY, &keys, 1) != ESP_OK ||
        esp_ble_gap_set_security_param(ESP_BLE_SM_SET_RSP_KEY, &keys, 1) != ESP_OK ||
        esp_ble_gattc_app_register(0) != ESP_OK) {
        stop();
        return false;
    }
    return true;
}
bool stop() {
    {
        Lock lock(guard);
        enabled = false;
        if (queue)
            xQueueReset(queue);
    }
    prefs.end();
    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_ENABLED && esp_bluedroid_disable() != ESP_OK)
        return false;
    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_INITIALIZED && esp_bluedroid_deinit() != ESP_OK)
        return false;
    return btStop();
}
bool update() {
    Lock lock(guard);
    if (!enabled)
        return false;
    if (phase == Authorizing) {
        if (!bonded())
            closeLink("Bond missing");
        else if (manual && prefs.putBytes("peer", &target, sizeof target) != sizeof target)
            closeLink("NVS error");
        else {
            if (manual && known() && !same(saved.addr))
                esp_ble_remove_bond_device(saved.addr);
            saved = target;
            savedKeyboard = inputs > 0;
            if (manual)
                prefs.putBool("keyboard", savedKeyboard);
            manual = false;
            repair = false;
            phase = Ready;
            paused = false;
            show("Connected");
            ESP_LOGI("BLE", "GATT ready: services=%d keyboard inputs=%d", services, inputs);
        }
    }
    if (phase != Idle && phase != Ready && int32_t(millis() - deadline) >= 0) {
        if (phase == Closing)
            reset(nullptr);
        else
            closeLink("Timeout");
    }
    if (client != ESP_GATT_IF_NONE && phase == Idle && automatic && !paused && !scanning && known() &&
        int32_t(millis() - retry) >= 0) {
        target = saved;
        expectKeyboard = savedKeyboard;
        openPeer();
    }
    bool dirty = changed;
    changed = false;
    return dirty;
}
bool connected() {
    Lock lock(guard);
    return enabled && secure && phase == Ready && inputs > 0;
}
bool read(Key& key) {
    Lock lock(guard);
    return enabled && secure && phase == Ready &&
           (xQueueReceive(queue, &key, 0) == pdTRUE || keyboard.poll(millis(), key));
}
void scan() {
    Lock lock(guard);
    if (phase != Idle || scanning || client == ESP_GATT_IF_NONE) {
        return;
    }
    count = 0;
    paused = true;
    esp_ble_scan_params_t params = {};
    params.scan_type = BLE_SCAN_TYPE_ACTIVE;
    params.scan_interval = 0x70;
    params.scan_window = 0x40;
    scanning = esp_ble_gap_set_scan_params(&params) == ESP_OK;
    show(scanning ? "Scanning..." : "Scan failed");
}
void connect(const Device& row) {
    Lock lock(guard);
    if (!enabled || phase != Idle || scanning || client == ESP_GATT_IF_NONE)
        return;
    if (known() && samePeer(row.address, saved.addr)) {
        target = saved;
        expectKeyboard = savedKeyboard;
        manual = repair;
        paused = false;
        openPeer();
        return;
    }
    for (int i = 0; i < count; ++i) {
        auto& current = found[i];
        if (!samePeer(current.row.address, row.address) || !current.row.connectable)
            continue;
        memcpy(target.addr, row.address, 6);
        target.type = current.type;
        char addr[18];
        row.addressText(addr);
        snprintf(target.name, sizeof target.name, "%s", row.name[0] ? row.name : addr);
        manual = true;
        expectKeyboard = row.keyboard;
        openPeer();
        return;
    }
}
void setAutomatic(bool value) {
    Lock lock(guard);
    if (prefs.putBool("automatic", value)) {
        automatic = value;
        if (value) {
            paused = false;
            retry = millis();
        }
        changed = true;
    } else
        show("NVS error");
}
void confirmPairing(uint32_t code, bool accept) {
    Lock lock(guard);
    if (!comparing || phase != Pairing || number != code)
        return;
    comparing = false;
    if (esp_ble_confirm_reply(target.addr, accept) != ESP_OK || !accept)
        closeLink("Pairing cancelled");
    else
        show("Pairing");
}
void disconnect(bool forget) {
    Lock lock(guard);
    paused = true;
    if (scanning) {
        scanning = false;
        esp_ble_gap_stop_scanning();
        count = 0;
        show("Scan cancelled");
        return;
    }
    if (forget && known()) {
        if (!prefs.remove("peer")) {
            show("NVS error");
            return;
        }
        esp_ble_remove_bond_device(saved.addr);
        saved = {};
        repair = false;
        savedKeyboard = false;
        for (int i = 0; i < count; i++)
            found[i].row.saved = false;
    }
    closeLink(forget ? "Device forgotten" : "Disconnected");
}
Panel panel() {
    Lock lock(guard);
    Panel out = {};
    out.repair = repair;
    out.comparing = comparing && phase == Pairing;
    out.number = number;
    out.scanning = scanning;
    out.connected = phase == Ready && secure;
    out.busy = scanning || (phase != Idle && phase != Ready);
    out.saved = known();
    out.automatic = automatic;
    snprintf(out.status, sizeof out.status, "%s", message);
    if (phase != Idle)
        snprintf(out.peer, sizeof out.peer, "%s", target.name);
    if (scanning)
        return out;
    if (known()) {
        Device& row = out.rows[out.count++];
        memcpy(row.address, saved.addr, 6);
        snprintf(row.name, sizeof row.name, "%s", saved.name);
        row.saved = row.connectable = true;
        row.connected = out.connected && same(saved.addr);
        row.keyboard = savedKeyboard;
    }
    for (int i = 0; i < count; i++) {
        auto row = found[i].row;
        if (known() && samePeer(row.address, saved.addr)) {
            out.rows[0].rssi = row.rssi;
            continue;
        }
        row.saved = false;
        out.rows[out.count++] = row;
    }
    return out;
}
} // namespace Bluetooth
namespace Keyboard {
bool start() {
    return Bluetooth::start();
}
bool stop() {
    return Bluetooth::stop();
}
bool update() {
    return Bluetooth::update();
}
bool connected() {
    return Bluetooth::connected();
}
bool read(Key& key) {
    return Bluetooth::read(key);
}
} // namespace Keyboard
} // namespace MonoMesh
