#include "settings_service.h"
#include "ota_service.h"

#include "bsp_papermono.h"
#include "alarm_service.h"
#include "connectivity_service.h"
#include "firmware_version.h"
#if MONOMESH_HAS_LORA
#include "mesh_service.h"
#endif
#include "mic_recorder.h"
#include "storage_manager.h"

#include <esp_app_format.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_ota_ops.h>
#include <esp_spi_flash.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>

#include <algorithm>
#include <cstring>
#include <utility>
#include <new>

// Arduino 2.x calls this before setup(). Leave a pending image unconfirmed until
// MonoMesh has completed its own startup and runtime checks.
extern "C" bool verifyRollbackLater() { return true; }
// Arduino ships a different esp_crt_bundle.h. Use the SDK's built-in CA bundle.
extern "C" esp_err_t esp_crt_bundle_attach(void* config);

extern const uint8_t otaPublicKey[] asm("_binary_tools_ota_public_key_pem_start");
extern const uint8_t otaPublicKeyEnd[] asm("_binary_tools_ota_public_key_pem_end");

namespace MonoMesh {
namespace {
constexpr char TAG[] = "MonoMesh-OTA";
#ifdef MONOMESH_OTA_INTERNAL_URL
constexpr bool INTERNAL_FEED = true;
constexpr char RELEASES_URL[] = MONOMESH_OTA_INTERNAL_URL;
static_assert(sizeof(RELEASES_URL) <= 200 && RELEASES_URL[sizeof(RELEASES_URL) - 2] == '/',
              "The internal OTA URL must end in a slash and be shorter than 200 bytes");
#else
constexpr bool INTERNAL_FEED = false;
constexpr char RELEASES_URL[] = "https://github.com/andrecolz/MonoMesh/releases/";
#endif
#if MONOMESH_HAS_LORA
constexpr char TARGET[] = "monomesh-paper-mono-ota-v1";
constexpr char MANIFEST[] = "monomesh-ota.txt";
constexpr char BINARY[] = "monomesh-paper-mono.bin";
#else
constexpr char TARGET[] = "monomesh-paper-mono-lite-ota-v1";
constexpr char MANIFEST[] = "monomesh-lite-ota.txt";
constexpr char BINARY[] = "monomesh-paper-mono-lite.bin";
#endif
constexpr size_t MAX_MANIFEST = 384;
constexpr size_t MAX_REDIRECT_URL = 2048;
constexpr int HTTP_BUFFER_SIZE = 4096;
constexpr size_t SECTOR_SIZE = SPI_FLASH_SEC_SIZE;
constexpr uint32_t MIC_STOP_TIMEOUT_MS = 5000;
constexpr uint32_t BOOT_HEALTH_TIMEOUT_MS = 15000;
constexpr uint32_t BOOT_HEALTH_STABLE_MS = 2000;
constexpr uint32_t BOOT_HEALTH_INTERVAL_MS = 200;
constexpr uint8_t BOOT_HEALTH_MIN_LOOPS = 8;
constexpr uint64_t BOOT_WATCHDOG_US = 60000000;

class Download {
public:
    ~Download() { close(); }

    bool open(const char* url) {
        if (openOnce(url)) return true;
        // A CDN connection can close before the headers arrive. Start again
        // from the release URL so the retry gets a fresh signed redirect.
        if (_code == 404) return false;
        close();
        _code = 0;
        delay(300);
        return openOnce(url);
    }

    int read(void* buffer, size_t length) {
        return esp_http_client_read(_client, static_cast<char*>(buffer), length);
    }
    bool complete() const { return esp_http_client_is_complete_data_received(_client); }
    int length() const { return _length; }
    int code() const { return _code; }

private:
    void close() {
        if (_client) esp_http_client_cleanup(_client);
        _client = nullptr;
    }

    bool openOnce(const char* url) {
        esp_http_client_config_t config = {};
        config.crt_bundle_attach = esp_crt_bundle_attach;
        config.disable_auto_redirect = true;
        config.timeout_ms = 7000;
        // The default 512-byte buffers can split GitHub's Location header and
        // cannot hold the request line for the resulting signed asset URL.
        config.buffer_size = HTTP_BUFFER_SIZE;
        config.buffer_size_tx = HTTP_BUFFER_SIZE;
        config.user_agent = "MonoMesh-OTA";
        config.event_handler = receiveHeader;
        config.user_data = this;

        for (int attempt = 0; attempt < 5; ++attempt) {
            if (strncmp(url, "https://", 8) != 0 &&
                !(INTERNAL_FEED && strncmp(url, "http://", 7) == 0)) return false;
            config.url = url;
            _client = esp_http_client_init(&config);
            _redirect[0] = '\0';
            if (!_client) {
                ESP_LOGW(TAG, "Could not initialize HTTPS client");
                return false;
            }
            const esp_err_t error = esp_http_client_open(_client, 0);
            if (error != ESP_OK) {
                ESP_LOGW(TAG, "HTTPS open failed on request %d: %s", attempt + 1, esp_err_to_name(error));
                return false;
            }
            _length = esp_http_client_fetch_headers(_client);
            _code = esp_http_client_get_status_code(_client);
            if (_code == 200) return _length >= 0;
            if (INTERNAL_FEED || (_code != 301 && _code != 302 && _code != 303 && _code != 307 && _code != 308)) {
                ESP_LOGW(TAG, "Unexpected OTA HTTP status %d on request %d", _code, attempt + 1);
                return false;
            }
            if (strncmp(_redirect, "https://", 8) != 0) {
                ESP_LOGW(TAG, "Invalid HTTPS redirect on request %d", attempt + 1);
                return false;
            }
            // A fresh client drops any body bytes cached during the redirect.
            close();
            url = _redirect;
        }
        return false;
    }

    static esp_err_t receiveHeader(esp_http_client_event_t* event) {
        if (event->event_id != HTTP_EVENT_ON_HEADER || strcasecmp(event->header_key, "Location") != 0) return ESP_OK;
        auto& self = *static_cast<Download*>(event->user_data);
        const size_t size = strlen(event->header_value);
        if (size < sizeof(self._redirect)) memcpy(self._redirect, event->header_value, size + 1);
        return ESP_OK;
    }

    esp_http_client_handle_t _client = nullptr;
    char _redirect[MAX_REDIRECT_URL] = {};
    int _length = -1;
    int _code = 0;
};

bool decimal(const char* first, const char* end, uint32_t& result) {
    if (first == end || (end - first > 1 && *first == '0')) return false;
    result = 0;
    for (const char* digit = first; digit != end; ++digit) {
        const char c = *digit;
        if (c < '0' || c > '9' || result > (UINT32_MAX - (c - '0')) / 10) return false;
        result = result * 10 + (c - '0');
    }
    return true;
}

bool versionNumber(const char* input, uint64_t& result) {
    result = 0;
    for (int i = 0; i < 3; ++i) {
        const char* dot = strchr(input, '.');
        if ((dot != nullptr) != (i < 2)) return false;
        uint32_t part;
        if (!decimal(input, dot ? dot : input + strlen(input), part) || part > 65535) return false;
        result = (result << 16) | part;
        if (dot) input = dot + 1;
    }
    return true;
}

int nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

bool decodeHex(const char* input, uint8_t* output, size_t size) {
    if (strlen(input) != size * 2) return false;
    for (size_t i = 0; i < size; ++i) {
        const int hi = nibble(input[i * 2]);
        const int lo = nibble(input[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        output[i] = (hi << 4) | lo;
    }
    return true;
}

bool verifyManifest(const char* payload, size_t payloadSize, const char* signatureHex) {
    uint8_t signature[72];  // DER-encoded ECDSA P-256 signature
    const size_t size = strlen(signatureHex) / 2;
    if (!size || size > sizeof(signature) || !decodeHex(signatureHex, signature, size)) return false;
    uint8_t digest[32];
    if (mbedtls_sha256_ret(reinterpret_cast<const uint8_t*>(payload), payloadSize, digest, 0)) return false;
    uint8_t publicKey[256] = {};
    const size_t keySize = otaPublicKeyEnd - otaPublicKey;
    if (keySize >= sizeof(publicKey)) return false;
    memcpy(publicKey, otaPublicKey, keySize);
    mbedtls_pk_context key;
    mbedtls_pk_init(&key);
    const bool verified = mbedtls_pk_parse_public_key(&key, publicKey, keySize + 1) == 0 &&
                          mbedtls_pk_verify(&key, MBEDTLS_MD_SHA256, digest, sizeof(digest), signature, size) == 0;
    mbedtls_pk_free(&key);
    return verified;
}

const esp_partition_t* updatePartition() {
    const auto* running = esp_ota_get_running_partition();
    const auto* target = esp_ota_get_next_update_partition(nullptr);
    const auto* metadata = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, nullptr);
    if (!running || !target || !metadata || running->address == target->address) return nullptr;
    if (running->subtype != ESP_PARTITION_SUBTYPE_APP_OTA_0 &&
        running->subtype != ESP_PARTITION_SUBTYPE_APP_OTA_1) return nullptr;
    return target;
}
} // namespace

// The first sector stays in RAM while the remainder is flushed and verified.
// Its absence also keeps the bootloader's fallback scan from loading the slot
// if power is lost before the image is authenticated.
struct OtaService::StagedImage {
    const esp_partition_t* partition;
    esp_ota_handle_t handle = 0;
    alignas(16) uint8_t firstSector[SECTOR_SIZE];

    explicit StagedImage(const esp_partition_t* target) : partition(target) {}
    ~StagedImage() { if (handle) esp_ota_abort(handle); }

    const char* activate() {
        esp_err_t result = esp_ota_write_with_offset(handle, firstSector, sizeof(firstSector), 0);
        const char* error = nullptr;
        if (result != ESP_OK) {
            error = "Could not publish firmware";
        } else {
            result = esp_ota_end(handle);
            handle = 0; // esp_ota_end consumes the handle on success or failure.
            if (result != ESP_OK) error = "Firmware image rejected";
            else if (esp_ota_set_boot_partition(partition) != ESP_OK) error = "Could not select OTA slot";
        }
        if (error && esp_partition_erase_range(partition, 0, SECTOR_SIZE) != ESP_OK) {
            ESP_LOGE(TAG, "Could not invalidate OTA header after activation failure");
        }
        return error;
    }
};

OtaService::OtaService() = default;
OtaService::~OtaService() = default;

OtaService& OtaService::getInstance() {
    static OtaService instance;
    return instance;
}

OtaService::Status OtaService::status() {
    portENTER_CRITICAL(&_lock);
    const Status copy = _status;
    portEXIT_CRITICAL(&_lock);
    return copy;
}

bool OtaService::installing() {
    const State state = status().state;
    return state == State::Installing || state == State::PreparingRestart || state == State::Restarting;
}

void OtaService::setStatus(State state, const char* message, uint8_t progress) {
    portENTER_CRITICAL(&_lock);
    _status.state = state;
    _status.message = message;
    _status.progress = progress;
    if (state == State::Available) memcpy(_status.version, _release.version, sizeof(_status.version));
    ++_status.revision;
    portEXIT_CRITICAL(&_lock);
}

void OtaService::check() {
    if (!_bootPending && status().state != State::Checking && !installing()) start(State::Checking);
}

void OtaService::install() {
    if (_bootPending || status().state != State::Available) return;
    const auto battery = BSP::getInstance().getBatteryState();
    if (!battery.isCharging && battery.voltageMv < 3700) {
        setStatus(State::Available, "Connect a charger");
        return;
    }
    start(State::Installing);
}

void OtaService::start(State state) {
    if (!updatePartition()) {
        setStatus(State::Error, "USB migration required");
        return;
    }
    if (!ConnectivityService::getInstance().wifiConnected()) {
        setStatus(state == State::Installing ? State::Available : State::Error, "Connect to Wi-Fi");
        return;
    }
    setStatus(state, state == State::Checking ? "Checking for updates" : "Downloading firmware");
    if (xTaskCreatePinnedToCore(run, "monomesh-ota", 12288, this, 1, nullptr, 0) != pdPASS) {
        setStatus(State::Error, "Could not start update");
    }
}

void OtaService::run(void* context) {
    auto& service = *static_cast<OtaService*>(context);
    if (service.status().state == State::Checking) {
        service.checkRelease();
    } else {
        const char* error = service.downloadRelease();
        if (error) {
            ESP_LOGW(TAG, "%s", error);
            service.setStatus(State::Error, error);
        } else {
            service._prepareStartedAt = millis();
            service.setStatus(State::PreparingRestart, "Preparing to restart", 100);
        }
    }
    vTaskDelete(nullptr);
}

void OtaService::checkRelease() {
    Download download;
    char url[288];
    snprintf(url, sizeof(url), "%slatest/download/%s", RELEASES_URL, MANIFEST);
    if (!download.open(url)) {
        const char* message = download.code() == 404 ? "No release found" : "Update server unavailable";
        setStatus(State::Error, message);
        return;
    }
    char data[MAX_MANIFEST + 1];
    size_t size = 0;
    const uint32_t start = millis();
    while (size < sizeof(data) && millis() - start < 15000) {
        const int count = download.read(data + size, sizeof(data) - size);
        if (count <= 0) break;
        size += count;
    }
    if (!download.complete() || size == 0 || size > MAX_MANIFEST || data[size - 1] != '\n') {
        setStatus(State::Error, "Incomplete release manifest");
        return;
    }

    // Four signed lines, followed by the hex-encoded signature on its own line.
    char* fields[5];
    char* ends[5];
    char* cursor = data;
    for (size_t i = 0; i < 5; ++i) {
        fields[i] = cursor;
        ends[i] = static_cast<char*>(memchr(cursor, '\n', data + size - cursor));
        if (!ends[i] || ends[i] == cursor || memchr(cursor, '\0', ends[i] - cursor)) {
            setStatus(State::Error, "Invalid release manifest");
            return;
        }
        cursor = ends[i] + 1;
    }
    *ends[4] = '\0';
    if (cursor != data + size || !verifyManifest(data, fields[4] - data, fields[4])) {
        setStatus(State::Error, "Invalid release signature");
        return;
    }
    for (size_t i = 0; i < 4; ++i) *ends[i] = '\0';
    Release release;
    uint64_t nextVersion, currentVersion;
    const auto* target = updatePartition();
    if (strcmp(fields[0], TARGET) != 0 || !versionNumber(fields[1], nextVersion) ||
        !versionNumber(MONOMESH_VERSION, currentVersion) || !decimal(fields[2], ends[2], release.size) ||
        !target || release.size == 0 || release.size > target->size ||
        !decodeHex(fields[3], release.digest, sizeof(release.digest))) {
        setStatus(State::Error, "Invalid release manifest");
        return;
    }
    if (nextVersion <= currentVersion) {
        ESP_LOGI(TAG, "Verified release v%s. Installed firmware is up to date", fields[1]);
        setStatus(State::UpToDate, "Firmware is up to date");
        return;
    }
    memcpy(release.version, fields[1], strlen(fields[1]) + 1);
    _release = release;
    setStatus(State::Available, "Update available");
}

const char* OtaService::downloadRelease() {
    const auto* target = updatePartition();
    if (!target || _release.size > target->size) return "No space for this update";
    if (_release.size < sizeof(esp_image_header_t)) return "Firmware image rejected";

    Download download;
    char url[288];
    snprintf(url, sizeof(url), "%sdownload/v%s/%s", RELEASES_URL, _release.version, BINARY);
    if (!download.open(url)) return "Firmware download failed";
    if (download.length() > 0 && static_cast<uint32_t>(download.length()) != _release.size) {
        return "Firmware size mismatch";
    }
    std::unique_ptr<StagedImage> image(new (std::nothrow) StagedImage(target));
    std::unique_ptr<uint8_t[]> buffer(new (std::nothrow) uint8_t[SECTOR_SIZE]);
    if (!image || !buffer) return "Not enough memory";

    // A definite length makes ESP-IDF erase the entire image range before we
    // use its offset writes. In particular it erases the previous header.
    esp_ota_handle_t handle;
    if (esp_ota_begin(target, _release.size, &handle) != ESP_OK) return "Could not open OTA slot";
    image->handle = handle;

    const uint32_t start = millis();
    uint8_t progress = 0;
    for (size_t offset = 0; offset < _release.size; offset += SECTOR_SIZE) {
        uint8_t* sector = offset == 0 ? image->firstSector : buffer.get();
        const size_t size = std::min<size_t>(SECTOR_SIZE, _release.size - offset);
        size_t filled = 0;
        while (filled < size) {
            if (millis() - start >= 180000) return "Firmware download timed out";
            const int count = download.read(sector + filled, size - filled);
            if (count <= 0) return "Firmware download interrupted";
            filled += count;
        }
        // Padding keeps the final flash write aligned, including on encrypted
        // partitions. The digest covers exactly the signed image length.
        memset(sector + size, 0xFF, SECTOR_SIZE - size);
        if (offset != 0 && esp_ota_write_with_offset(handle, sector, SECTOR_SIZE, offset) != ESP_OK) {
            return "Could not write firmware";
        }
        const uint8_t nextProgress = ((offset + size) * 20 / _release.size) * 5;
        if (nextProgress != progress) {
            progress = nextProgress;
            setStatus(State::Installing, progress == 100 ? "Verifying firmware" : "Downloading firmware", progress);
        }
    }
    if (!download.complete()) {
        // With chunked transfers the final chunk marker can follow the last
        // firmware byte. A further data byte would exceed the signed length.
        uint8_t extra;
        const int count = download.read(&extra, 1);
        if (count > 0) return "Firmware size mismatch";
        if (!download.complete()) return "Firmware download interrupted";
    }

    esp_image_header_t header;
    memcpy(&header, image->firstSector, sizeof(header));
    if (header.magic != ESP_IMAGE_HEADER_MAGIC || header.chip_id != ESP_CHIP_ID_ESP32S3) {
        return "Firmware image rejected";
    }

    // Verify the exact bytes that will boot: the sector retained in RAM and
    // the rest read back from flash. Unverified bytes never get a boot header.
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    const size_t firstBytes = std::min<size_t>(SECTOR_SIZE, _release.size);
    bool hashed = mbedtls_sha256_starts_ret(&sha, 0) == 0 &&
                  mbedtls_sha256_update_ret(&sha, image->firstSector, firstBytes) == 0;
    for (size_t offset = SECTOR_SIZE; hashed && offset < _release.size; offset += SECTOR_SIZE) {
        const size_t size = std::min<size_t>(SECTOR_SIZE, _release.size - offset);
        hashed = esp_partition_read(target, offset, buffer.get(), size) == ESP_OK &&
                 mbedtls_sha256_update_ret(&sha, buffer.get(), size) == 0;
    }
    uint8_t digest[32];
    hashed = hashed && mbedtls_sha256_finish_ret(&sha, digest) == 0;
    mbedtls_sha256_free(&sha);
    if (!hashed) return "Could not verify staged firmware";
    if (memcmp(digest, _release.digest, sizeof(digest)) != 0) return "Firmware checksum mismatch";

    _staged = std::move(image);
    return nullptr;
}

void OtaService::cancelInstall(const char* message) {
    _staged.reset();
    ESP_LOGW(TAG, "%s", message);
    setStatus(State::Error, message);
}

void OtaService::update() {
    if (status().state != State::PreparingRestart) return;
    if (!MicRecorder::getInstance().stopAndWait(0)) {
        if (millis() - _prepareStartedAt >= MIC_STOP_TIMEOUT_MS) cancelInstall("MIC save timed out");
        return;
    }
    if (!AlarmService::getInstance().flushPending()) {
        cancelInstall("Could not save alarms");
        return;
    }
    if (!SettingsService::getInstance().saveConfig(false)) {
        cancelInstall("Could not save settings");
        return;
    }
    if (!StorageManager::getInstance().unmountSd(0)) {
        cancelInstall("Could not close MicroSD");
        return;
    }
    // Commit the header and boot selection only after the running firmware
    // has finished with the recorder and durably saved its settings.
    if (const char* error = _staged->activate()) {
        cancelInstall(error);
        return;
    }
    _staged.reset();
    setStatus(State::Restarting, "Restarting", 100);
    esp_restart();
}

void OtaService::beginBootVerification() {
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) != ESP_OK ||
        state != ESP_OTA_IMG_PENDING_VERIFY) return;

    _bootPending = true;
    setStatus(State::VerifyingBoot, "Checking the new firmware");
    esp_timer_create_args_t watchdog = {};
    watchdog.callback = [](void*) {
        // A stalled setup/loop cannot run the health checks. Reset while the
        // image is still pending so the bootloader can recover the old app.
        esp_restart();
    };
    watchdog.name = "ota-boot";
    if (esp_timer_create(&watchdog, &_bootWatchdog) != ESP_OK ||
        esp_timer_start_once(_bootWatchdog, BOOT_WATCHDOG_US) != ESP_OK) {
        ESP_LOGE(TAG, "Could not start OTA boot watchdog");
        finishBootVerification(false);
    }
}

void OtaService::completeBootSetup(bool initialized) {
    if (!_bootPending) return;
    if (!initialized) {
        finishBootVerification(false);
        return;
    }
#if MONOMESH_HAS_LORA
    _bootNeedsRadio = MeshService::getInstance().radioRequested();
#endif
    _bootChecksStartedAt = millis();
}

void OtaService::checkBootHealth() {
    if (!_bootPending) return;
    const uint32_t now = millis();
    if (now - _bootChecksStartedAt >= BOOT_HEALTH_TIMEOUT_MS) {
        finishBootVerification(false);
        return;
    }
    const uint32_t sinceLastCheck = now - _bootLastCheckAt;
    if (sinceLastCheck < BOOT_HEALTH_INTERVAL_MS) return;
    if (sinceLastCheck >= BOOT_HEALTH_STABLE_MS) _bootHealthyLoops = 0;
    _bootLastCheckAt = now;
    _bootDisplayReady = _bootDisplayReady || !M5.Display.displayBusy();

#if MONOMESH_HAS_LORA
    const bool radioFailed = _bootNeedsRadio && !MeshService::getInstance().radioOperational();
#else
    const bool radioFailed = false;
#endif
    if (!_bootDisplayReady || !M5.Touch.isEnabled() || radioFailed ||
        !M5.In_I2C.scanID(I2CAddr::TOUCH_FT)) {
        _bootHealthyLoops = 0;
        return;
    }
    if (_bootHealthyLoops == 0) _bootHealthySince = now;
    if (_bootHealthyLoops < BOOT_HEALTH_MIN_LOOPS) ++_bootHealthyLoops;
    if (_bootHealthyLoops >= BOOT_HEALTH_MIN_LOOPS && now - _bootHealthySince >= BOOT_HEALTH_STABLE_MS) {
        finishBootVerification(true);
    }
}

void OtaService::finishBootVerification(bool healthy) {
    _bootPending = false;
    if (_bootWatchdog) {
        esp_timer_stop(_bootWatchdog);
        esp_timer_delete(_bootWatchdog);
        _bootWatchdog = nullptr;
    }
    if (healthy && esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
        setStatus(State::Installed, "Update installed");
        ESP_LOGI(TAG, "OTA functional checks passed; boot confirmed");
        return;
    }
    ESP_LOGE(TAG, "OTA boot verification failed, rolling back");
    const esp_err_t error = esp_ota_mark_app_invalid_rollback_and_reboot();
    setStatus(State::Error, "Could not confirm firmware");
    ESP_LOGE(TAG, "OTA rollback failed: %s", esp_err_to_name(error));
}

} // namespace MonoMesh
