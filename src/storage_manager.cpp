#include "views/view_notes.h"
#if MONOMESH_HAS_LORA
#include "adsb_service.h"
#endif
#include "storage_manager.h"
#include "storage_io.h"
#include "bsp_papermono.h"
#if MONOMESH_HAS_LORA
#include <SPIFFS.h>
#include <esp_partition.h>
#endif
#include <SD_MMC.h>
#include "mic_recorder.h"
#include <FS.h>
#include <algorithm>
#include <tuple>
#include <ctype.h>
#include <math.h>
#include <esp_log.h>
#if MONOMESH_HAS_LORA
#include <sodium.h>
#endif
#include <unistd.h>

static constexpr const char* TAG = "MonoMesh-Storage";

namespace MonoMesh {

namespace {
#if MONOMESH_HAS_LORA
// Hard caps for the files read back from the card: they are all tiny by design (the only unbounded
// one is messages.csv, handled with a rolling window) and a corrupted/hand-crafted file must not be
// able to make the firmware allocate for minutes or walk gigabytes.
// Bump the key when the SettingsConfig disk layout changes. The legacy keys
// remain readable for migration and are never invalidated by a new save.
constexpr char settingsKey[] = "settings_v1";
constexpr char clockAutoKey[] = "clockAuto";
constexpr size_t settingsBlobSize = offsetof(SettingsConfig, clockAuto);
constexpr char messagesCsv[] = "/monomesh/messages.csv";
constexpr char messagesPath[] = "/sdcard/monomesh/messages.csv";
constexpr size_t MAX_SETTINGS_JSON_BYTES = 4 * 1024;
#endif
constexpr size_t MAX_ALARMS_FILE_BYTES = 16 * 1024;
#if MONOMESH_HAS_LORA
constexpr size_t MAX_NODES_CSV_BYTES = 1024 * 1024;
constexpr size_t MAX_CHAT_REWRITE_BYTES = 4 * 1024 * 1024;
constexpr size_t MAX_CHAT_SCAN_BYTES = 512 * 1024;
// Live chat keeps at most MAX_MESSAGES (50) per queue; restoring more than this only wastes heap.
constexpr size_t MAX_RESTORED_CHAT_MESSAGES = 128;
#endif

using StorageIO::Line;
using StorageIO::readLineBounded;

#if MONOMESH_HAS_LORA
// Strict hex decode. sscanf("%02x") silently yields 0 for any non-hex char, so a corrupt CSV row
// could inject an all-zero public key/MAC that looks valid. Returns false on bad length/digits.
bool hexToBytes(const char* hex, size_t outLen, uint8_t* out) {
    if (!hex || !out || strlen(hex) != outLen * 2) return false;
    for (size_t i = 0; i < outLen * 2; ++i) {
        if (!isxdigit((unsigned char)hex[i])) return false;
    }
    for (size_t i = 0; i < outLen; ++i) {
        const char pair[3] = {hex[i * 2], hex[i * 2 + 1], '\0'};
        out[i] = (uint8_t)strtoul(pair, nullptr, 16);
    }
    return true;
}

// config.json is written line by line with a plain %s: a double quote, backslash or newline in a
// user-provided name would break the file and make the NVS recovery path restore a truncated (or
// mis-parsed) configuration.
void sanitizeJsonString(const char* in, char* out, size_t cap) {
    if (!out || cap == 0) return;
    if (!in) {
        out[0] = '\0';
        return;
    }
    size_t j = 0;
    for (size_t i = 0; in[i] != '\0' && j + 1 < cap; ++i) {
        char c = in[i];
        if (c == '"') c = '\'';
        else if (c == '\\') c = '/';
        else if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        else if ((unsigned char)c < 0x20) continue;
        out[j++] = c;
    }
    out[j] = '\0';
}

// A corrupt NVS blob or a hand-edited config.json must not configure values outside the ranges the
// radio stack, the UI and the schedulers accept. Applied on every LOAD path.
void sanitizeSettings(SettingsConfig& cfg) {
    if (cfg.txPower < -3) cfg.txPower = -3;            // same clamp as setTxPower()/applyRadioConfig()
    if (cfg.txPower > 22) cfg.txPower = 22;
    if (!(cfg.frequency >= 150.0f && cfg.frequency <= 960.0f)) cfg.frequency = 869.525f; // SX1262 range
    if (cfg.modemPreset > 6) cfg.modemPreset = 4;      // MediumFast (EU868 default)
    if (!radioBand(cfg.radioRegion)) {
        cfg.radioRegion = legacyRadioRegion(cfg.frequency);
        cfg.frequencySlot = 0;
    }
    const float slotFrequency = frequencyForSlot(cfg.radioRegion, static_cast<ModemPreset>(cfg.modemPreset),
                                                 cfg.frequencySlot);
    if (slotFrequency > 0) cfg.frequency = slotFrequency;
    else cfg.frequencySlot = 0;
    if (cfg.hopLimit < 1) cfg.hopLimit = 1;
    if (cfg.hopLimit > 7) cfg.hopLimit = 7;
    if (cfg.frontlight > 100) cfg.frontlight = 100;
    if (cfg.powerBtnAction > 3) cfg.powerBtnAction = 1; // Standby
    if (cfg.nodeRole > 2) cfg.nodeRole = 0;            // CLIENT
    // seconds * 1000 must not overflow the uint32 millis math in mesh_service
    if (cfg.nodeInfoIntervalSec > 604800UL) cfg.nodeInfoIntervalSec = 604800UL;
    if (cfg.telemetryIntervalSec > 604800UL) cfg.telemetryIntervalSec = 604800UL;
    if (cfg.positionIntervalSec > 604800UL) cfg.positionIntervalSec = 604800UL;
    if (cfg.neighborInfoIntervalSec > 604800UL) cfg.neighborInfoIntervalSec = 604800UL;
    if (cfg.dutyCyclePct > 100) cfg.dutyCyclePct = 0;  // 0 = region default
    if (cfg.rebroadcastMode > 2) cfg.rebroadcastMode = 0;
    if (cfg.buzzerMode > 4) cfg.buzzerMode = 0;
    if (cfg.buzzerVolume > 3) cfg.buzzerVolume = 3;
    if (cfg.timezoneOffset < -12) cfg.timezoneOffset = -12;
    if (cfg.timezoneOffset > 14) cfg.timezoneOffset = 14;
    if (cfg.primaryPskLen != 0 && cfg.primaryPskLen != 16 && cfg.primaryPskLen != 32) cfg.primaryPskLen = 16;
    if (cfg.learnedChanKeyLen != 0 && cfg.learnedChanKeyLen != 16 && cfg.learnedChanKeyLen != 32) {
        cfg.learnedChanKeyLen = 0;
    }
    if (cfg.learnedChanKeyLen == 0) cfg.learnedChanValid = false;
    // Force NUL termination on every fixed char array, whatever wrote the source blob.
    cfg.longName[sizeof(cfg.longName) - 1] = '\0';
    cfg.shortName[sizeof(cfg.shortName) - 1] = '\0';
    cfg.primaryChannelName[sizeof(cfg.primaryChannelName) - 1] = '\0';
    if (cfg.secondaryChannelCount > 7) cfg.secondaryChannelCount = 7;
    uint8_t keptCh = 0;
    for (uint8_t i = 0; i < cfg.secondaryChannelCount; ++i) {
        ChannelConfig& ch = cfg.secondaryChannels[i];
        ch.name[sizeof(ch.name) - 1] = '\0';
        // Only 0/16/32 are legal Meshtastic key lengths: drop a channel whose key is unusable
        // instead of feeding it to the hash/AES paths.
        if (ch.pskLen != 0 && ch.pskLen != 16 && ch.pskLen != 32) continue;
        if (keptCh != i) cfg.secondaryChannels[keptCh] = ch;
        ++keptCh;
    }
    cfg.secondaryChannelCount = keptCh;
}
#endif
} // namespace

#if MONOMESH_HAS_LORA
namespace {
constexpr char standbyChatDir[] = "/standby-";
constexpr char standbyAcks[] = "/standby-acks.log";
constexpr char sdAcks[] = "/monomesh/acks.log";

// Early stdio writes can succeed even when a later flush fails. Only confirm
// persistence after both the stdio and filesystem buffers have been synced.
bool syncFile(FILE* file) {
    return fflush(file) == 0 && fsync(fileno(file)) == 0;
}

// Chat records are at most 383 bytes. Discard an unfinished tail before any
// append so the next row cannot become part of it.
bool repairChatTail(FILE* file, long& size) {
    if (fseek(file, 0, SEEK_END) != 0 || (size = ftell(file)) < 0) return false;
    if (size == 0) return true;
    if (fseek(file, -1, SEEK_END) != 0) return false;
    const int last = fgetc(file);
    if (last == '\n') return fseek(file, 0, SEEK_END) == 0;
    if (last == EOF) return false;
    char tail[512];
    const long count = size < (long)sizeof(tail) ? size : (long)sizeof(tail);
    const long start = size - count;
    if (fseek(file, start, SEEK_SET) != 0 ||
        fread(tail, 1, count, file) != (size_t)count) return false;
    long kept = count;
    while (kept > 0 && tail[kept - 1] != '\n') --kept;
    if (kept == 0 && start != 0) return false;
    if (kept != count) {
        size = start + kept;
        // Reposition first to discard stdio's read buffer before truncating.
        if (fseek(file, size, SEEK_SET) != 0 || ftruncate(fileno(file), size) != 0) return false;
    }
    return fseek(file, 0, SEEK_END) == 0;
}

struct LearnedChannel {
    uint8_t hash;
    uint8_t length;
    uint16_t hits;
    uint8_t key[32];
};

void loadLearnedChannel(Preferences& pref, SettingsConfig& cfg) {
    LearnedChannel learned = {};
    if (pref.isKey("learned_v1") &&
        pref.getBytes("learned_v1", &learned, sizeof(learned)) == sizeof(learned)) {
        cfg.learnedChanValid = learned.length != 0;
        cfg.learnedChanHash = learned.hash;
        cfg.learnedChanKeyLen = learned.length;
        cfg.learnedChanHits = learned.hits;
        memcpy(cfg.learnedChanKey, learned.key, sizeof(learned.key));
    }
    sodium_memzero(&learned, sizeof(learned));
}

bool readSettingsSnapshot(Preferences& pref, SettingsConfig& cfg) {
    if (!pref.isKey(settingsKey) || pref.getBytesLength(settingsKey) != settingsBlobSize) return false;
    return pref.getBytes(settingsKey, &cfg, settingsBlobSize) == settingsBlobSize;
}

bool appendDelivery(bool onSd, uint32_t id, uint32_t peer, ChatDelivery event) {
    const char code = event == ChatDelivery::Acked ? 'A' : event == ChatDelivery::Sent ? 'S' : 'F';
    char row[36];
    // A leading newline isolates a partially written final record.
    const int size = snprintf(row, sizeof(row), "\n%c,%08lx,%08lx!\n", code,
                              (unsigned long)id, (unsigned long)peer);
    FILE* file = fopen(onSd ? "/sdcard/monomesh/acks.log" : "/spiffs/standby-acks.log", "ab");
    if (!file) return false;
    const bool saved = fwrite(row, 1, size, file) == (size_t)size &&
                       (onSd ? syncFile(file) : fflush(file) == 0);
    // The SPIFFS VFS has no fsync callback. Close flushes its file cache.
    return fclose(file) == 0 && saved;
}

bool parseDelivery(const String& line, uint32_t& id, uint32_t& peer, ChatDelivery& event) {
    unsigned long packet = 0, dest = 0;
    int end = 0;
    event = ChatDelivery::Acked;
    if (line.length() == 20 &&
        sscanf(line.c_str() + 1, ",%8lx,%8lx!%n", &packet, &dest, &end) == 2 && end == 19) {
        if (line[0] == 'S') event = ChatDelivery::Sent;
        else if (line[0] == 'F') event = ChatDelivery::Failed;
        else if (line[0] != 'A') return false;
        id = packet;
        peer = dest;
        return true;
    }
    // Compatibility with the original decimal-ID journal.
    if (line.length() == 0 || line.length() > 10) return false;
    for (size_t i = 0; i < line.length(); ++i)
        if (line[i] < '0' || line[i] > '9') return false;
    id = strtoul(line.c_str(), nullptr, 10);
    peer = 0;
    return true;
}


// The existing SPIFFS partition is dedicated to firmware storage. Initialize
// a blank partition once; preserve its contents if mounting later fails.
bool mountStandbyChat() {
    if (SPIFFS.begin(false)) return true;
    const auto* partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                      ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "spiffs");
    if (!partition) return false;
    uint8_t bytes[512];
    for (size_t offset = 0; offset < partition->size; offset += sizeof(bytes)) {
        if (esp_partition_read(partition, offset, bytes, sizeof(bytes)) != ESP_OK) return false;
        for (auto byte : bytes) if (byte != 0xff) return false;
    }
    return SPIFFS.begin(true);
}

void standbyMessagePath(char (&path)[40], const SavedMessage& message) {
    snprintf(path, sizeof(path), "%s%08lx-%08lx", standbyChatDir,
             (unsigned long)message.fromNode, (unsigned long)message.id);
}

bool persistStandbyMessage(const SavedMessage& message) {
    char path[40];
    standbyMessagePath(path, message);
    if (SPIFFS.exists(path)) {
        // Old filenames have no destination. Do not silently drop a second
        // DM with the same source and packet id; let NVS/RAM preserve it.
        File existing = SPIFFS.open(path, FILE_READ);
        SavedMessage previous = {};
        return existing && existing.size() == sizeof(previous) &&
               existing.read(reinterpret_cast<uint8_t*>(&previous), sizeof(previous)) == sizeof(previous) &&
               previous.toNode == message.toNode;
    }
    if (!StorageIO::absent("/spiffs/standby.tmp")) return false;
    FILE* temp = fopen("/spiffs/standby.tmp", "wb");
    if (!temp) return false;
    const bool saved = fwrite(&message, 1, sizeof(message), temp) == sizeof(message) && fflush(temp) == 0;
    const bool closed = fclose(temp) == 0;
    if (saved && closed) return SPIFFS.rename("/standby.tmp", path);
    SPIFFS.remove("/standby.tmp");
    return false;
}

std::vector<std::string> standbyMessageFiles(bool* opened = nullptr) {
    std::vector<std::string> paths;
    File root = SPIFFS.open("/");
    if (opened) *opened = static_cast<bool>(root);
    if (!root) return paths;
    for (File file = root.openNextFile(); file; file = root.openNextFile()) {
        const char* path = file.path();
        if (strlen(path) == 26 && !strncmp(path, standbyChatDir, sizeof(standbyChatDir) - 1)) paths.emplace_back(path);
    }
    return paths;
}

bool readStandbyMessage(const char* path, SavedMessage& message) {
    File file = SPIFFS.open(path, FILE_READ);
    if (!file || file.size() != sizeof(message) ||
        file.read(reinterpret_cast<uint8_t*>(&message), sizeof(message)) != sizeof(message)) return false;
    message.normalizeDelivery();
    message.senderShort[sizeof(message.senderShort) - 1] = '\0';
    message.text[sizeof(message.text) - 1] = '\0';
    message.timeStr[sizeof(message.timeStr) - 1] = '\0';
    message.channelPreset[sizeof(message.channelPreset) - 1] = '\0';
    return true;
}
}
#endif

bool StorageManager::init() {
    ESP_LOGI(TAG, "Initializing Storage Subsystem (NVS + MicroSD)...");

#if MONOMESH_HAS_LORA
    // libsodium must be initialised before any other call: the PKI path uses
    // crypto_scalarmult_curve25519 / crypto_box_keypair, and getPkiKeyPair() returns early when the
    // keypair already exists in NVS (which was skipping the old lazy init). Idempotent and cheap.
    if (sodium_init() < 0) {
        ESP_LOGE(TAG, "libsodium init failed");
        return false;
    }
#endif

    if (!_pref.begin("monomesh", false)) {
        // Without a namespace every put*/get* below silently fails: settings "saved" that never
        // persist, keys lost at reboot. Surface it instead of pretending the init worked.
        ESP_LOGE(TAG, "NVS namespace 'monomesh' could not be opened (partition corrupt?): storage degraded");
        return false;
    }
    ESP_LOGI(TAG, "NVS namespace 'monomesh' opened (free entries: %u)", (unsigned)_pref.freeEntries());

#if MONOMESH_HAS_LORA
    // Legacy "clear on next mount" requests were never tied to a card.
    // Retire the marker even on a cardless boot; never execute it.
    if (_pref.isKey("chatClrPend") && !_pref.remove("chatClrPend"))
        ESP_LOGW(TAG, "Obsolete deferred clear marker ignored");
    _standbyChatMounted = mountStandbyChat();
    if (_standbyChatMounted) {
        SavedMessage interrupted = {};
        if (readStandbyMessage("/standby.tmp", interrupted)) {
            char path[40];
            standbyMessagePath(path, interrupted);
            if (!SPIFFS.exists(path)) {
                if (!SPIFFS.rename("/standby.tmp", path))
                    ESP_LOGW(TAG, "Standby recovery pending");
            } else {
                SavedMessage existing = {};
                if (readStandbyMessage(path, existing) &&
                    memcmp(&existing, &interrupted, sizeof(existing)) == 0)
                    SPIFFS.remove("/standby.tmp");
            }
        }
    } else {
        ESP_LOGW(TAG, "Standby flash journal unavailable; using NVS ring");
    }

    // Older firmware clears the ring when this marker is absent.
    if (_pref.getUChar("msgVer", 1) < 2) _pref.putUChar("msgVer", 2);
#endif

    remountSd();

    return true;
}

bool StorageManager::initSdCard() {
    if (_sdMounted) return true;   // idempotent: never re-begin an already mounted FAT
    auto& ioe1 = BSP::getInstance().getIOE1();

    ioe1.pinMode(IOEPins::TF_EN, OUTPUT);
    ioe1.setDriveMode(IOEPins::TF_EN, M5IOE1_DRIVE_PUSHPULL);

    ioe1.pinMode(IOEPins::TF_DET, INPUT);
    ioe1.setPullMode(IOEPins::TF_DET, M5IOE1_PULL_UP);

    int detVal = ioe1.digitalRead(IOEPins::TF_DET);
    if (detVal != LOW) {
        if (detVal == HIGH) ioe1.digitalWrite(IOEPins::TF_EN, LOW);
        ESP_LOGI(TAG, "MicroSD slot empty (TF_DET HIGH)");
        SD_MMC.end();   // no-op when never mounted; releases the driver if the card was pulled hot
        _sdMounted = false;
        _sdTotalBytes = 0;
        _sdFreeBytes = 0;
        return false;
    }

    ESP_LOGI(TAG, "MicroSD card detected in slot. Powering rail on...");
    ioe1.digitalWrite(IOEPins::TF_EN, HIGH);
    delay(300); // 300ms rail stabilization

    SD_MMC.setPins(13, 12, 11, 10, 9, 8); // CLK=13, CMD=12, D0=11, D1=10, D2=9, D3=8
    // High Speed first (40 MHz): the map bulk preloads and chunk reads run at
    // twice the clock when the card and the board wiring take it.  Fall back to
    // the 20 MHz default and then 1-bit so a slow card still mounts.
    bool mounted = SD_MMC.begin("/sdcard", false, false, SDMMC_FREQ_HIGHSPEED, 5);
    if (!mounted) {
        ESP_LOGW(TAG, "SD_MMC 40 MHz 4-bit mount failed, trying 20 MHz...");
        mounted = SD_MMC.begin("/sdcard", false, false, SDMMC_FREQ_DEFAULT, 5);
    }
    if (!mounted) {
        ESP_LOGW(TAG, "SD_MMC 4-bit mount failed, trying 1-bit mode...");
        mounted = SD_MMC.begin("/sdcard", true, false, SDMMC_FREQ_DEFAULT, 5);
    }
    if (!mounted) {
        ESP_LOGE(TAG, "SD_MMC mount failed entirely!");
        SD_MMC.end();   // clear any half-open driver state so a later retry starts clean
        _sdMounted = false;
        _sdTotalBytes = 0;
        _sdFreeBytes = 0;
        return false;
    }

    _sdMounted = true;
    ++_sdMountGeneration;
    _sdTotalBytes = SD_MMC.totalBytes();
    const uint64_t used = SD_MMC.usedBytes();
    _sdFreeBytes = (used <= _sdTotalBytes) ? (_sdTotalBytes - used) : 0;   // FAT readback can race

    ESP_LOGI(TAG, "MicroSD mounted successfully! Total: %llu MB, Free: %llu MB",
             _sdTotalBytes / (1024 * 1024), _sdFreeBytes / (1024 * 1024));

    if (!SD_MMC.exists("/monomesh")) {
        SD_MMC.mkdir("/monomesh");
    }
    // NOTE: the firmware used to create an empty "/tiles" folder here on every mount, but it never
    // writes PNG tiles (they are produced on the PC by tools/mmap_converter.py): the folder was pure
    // clutter and made the legacy tree look "used". Remove a stray empty one, but never touch a real
    // legacy tree (the rmdir only succeeds on an empty directory; a card with /tiles/<z>/... stays).
    if (SD_MMC.exists("/tiles")) {
        File dir = SD_MMC.open("/tiles");
        if (dir && dir.isDirectory()) {
            File entry = dir.openNextFile();
            const bool empty = !entry;
            if (entry) entry.close();
            dir.close();
            if (empty && SD_MMC.rmdir("/tiles")) {
                ESP_LOGI(TAG, "Removed the stray empty /tiles folder (the firmware no longer creates it)");
            }
        } else if (dir) {
            dir.close();
        }
    }

    return true;
}

namespace {
bool recoverTempFile(const char* tmp, const char* final, size_t limit) {
    if (StorageIO::recover(tmp, final, limit)) return true;
    ESP_LOGW(TAG, "Recovery pending for %s, writes suspended until remount", tmp);
    return false;
}
} // namespace

void StorageManager::updateSdCard() {
    const uint32_t now = millis();
    if (now - _sdPollAt < 250) return;
    _sdPollAt = now;

    const int level = BSP::getInstance().getIOE1().digitalRead(IOEPins::TF_DET);
    if (level < 0) {
        _sdDetectSample = -1;
        return;
    }
    const bool stable = level == _sdDetectSample;
    _sdDetectSample = level;
    // Stop using a removed card as soon as TF_DET reports it. Debounce only
    // insertion so a bouncing contact cannot start an expensive mount.
    if (level != LOW && _sdMounted && !_sdDetachPending) {
        _sdDetachPending = true;
        ++_sdMountGeneration;
    }
    if (_sdDetachPending) {
        if (!unmountSd(0)) return;
        BSP::getInstance().getIOE1().digitalWrite(IOEPins::TF_EN, LOW);
    }
    if (level == LOW && stable && !_sdMounted && (int32_t)(now - _sdMountRetryAt) >= 0) {
        remountSd();
    }
}

bool StorageManager::unmountSd(uint32_t timeoutMs) {
    if (!_sdMounted) return true;
    if (!ViewNotes::prepareUnmount(timeoutMs, false)) return false;
    if (!MicRecorder::getInstance().stopAndWait(timeoutMs)) {
        if (timeoutMs != 0) ESP_LOGW(TAG, "Waiting for MIC to close the SD file; power transition cancelled");
        return false;
    }
#if MONOMESH_HAS_LORA
    if (!AdsbService::getInstance().prepareSdUnmount(timeoutMs)) return false;
#endif
    if (_sdReleaseHook) _sdReleaseHook(_sdReleaseArg);
    SD_MMC.end();
    _sdMounted = false;
    _sdDetachPending = false;
    _sdTotalBytes = 0;
    _sdFreeBytes = 0;
    ++_sdMountGeneration;
    ESP_LOGI(TAG, "MicroSD unmounted");
    return true;
}

bool StorageManager::remountSd() {
    if (_sdMounted) return isSdMounted();
    _sdMountRetryAt = millis() + 5000;
    if (!initSdCard()) return false;
    MicRecorder::getInstance().recover();
    // Same temp-file recovery as init(): a card pulled during a write can leave a .tmp behind.
#if MONOMESH_HAS_LORA
    _settingsReady = recoverTempFile("/sdcard/monomesh/config.json.tmp", "/sdcard/monomesh/config.json", MAX_SETTINGS_JSON_BYTES);
    _nodesReady = recoverTempFile("/sdcard/monomesh/nodes.csv.tmp", "/sdcard/monomesh/nodes.csv", MAX_NODES_CSV_BYTES);
#endif
    _alarmsReady = recoverTempFile("/sdcard/monomesh/alarms.tmp", "/sdcard/monomesh/alarms.txt", MAX_ALARMS_FILE_BYTES);
#if MONOMESH_HAS_LORA
    _messagesReady = recoverTempFile("/sdcard/monomesh/messages.tmp", "/sdcard/monomesh/messages.csv", MAX_CHAT_REWRITE_BYTES);
    if (_messagesReady) flushNvsMessagesToSd();
#endif
    // Alarms changed while the card was out (a one-shot disabled by the ringing alarm): the NVS
    // blob is already up to date, rewrite the text mirror now that the FAT is back.
    if (_alarmsFileDirty) {
        if (saveAlarmsFile(_alarmsFileCache)) {
            _alarmsFileDirty = false;
            _pref.putBool("alarmDirty", false);
            ESP_LOGI(TAG, "Alarm text mirror rewritten after standby (%u entries)",
                     (unsigned)_alarmsFileCache.size());
        }
    }
    return true;
}

#if MONOMESH_HAS_LORA
uint8_t StorageManager::getQuickFrontlight() {
    Preferences p;
    if (p.begin("monomesh", true)) {
        SettingsConfig snapshot = {};
        const uint8_t fl = readSettingsSnapshot(p, snapshot)
            ? (uint8_t)std::min<int>(snapshot.frontlight, 100) : p.getUChar("frontlight", 30);
        sodium_memzero(&snapshot, sizeof(snapshot));
        p.end();
        return fl;
    }
    return 30;
}

bool StorageManager::getPkiKeyPair(uint8_t pubKey[32], uint8_t privKey[32]) {
    if (_pref.isKey("pki_priv") && _pref.isKey("pki_pub")) {
        size_t lenPriv = _pref.getBytes("pki_priv", privKey, 32);
        size_t lenPub = _pref.getBytes("pki_pub", pubKey, 32);
        if (lenPriv == 32 && lenPub == 32) {
            // A partial write (NVS full) can leave a private key paired with a *different* stored
            // public key: both read back "valid" but every incoming DM stops decrypting. Check that
            // the public key really derives from the private one before trusting the pair.
            uint8_t derived[32] = {0};
            const bool consistent = (crypto_scalarmult_base(derived, privKey) == 0 &&
                                     memcmp(derived, pubKey, 32) == 0);
            sodium_memzero(derived, sizeof(derived));
            if (consistent) {
                ESP_LOGI(TAG, "Loaded existing PKI keypair from NVS");
                return true;
            }
            ESP_LOGE(TAG, "PKI keypair in NVS is inconsistent (pub does not match priv): regenerating");
            _pref.remove("pki_priv");
            _pref.remove("pki_pub");
        }
    }

    if (sodium_init() < 0) {
        ESP_LOGE(TAG, "libsodium init failed");
        return false;
    }

    // A new keypair means our public key changes: peers that already store a key for this node will
    // reject our NodeInfo ("Public Key mismatch, drop NodeInfo") and their direct messages will stop
    // decrypting here. Make it loud, it is the usual root cause of "others cannot DM me anymore".
    ESP_LOGW(TAG, "No usable PKI keypair in NVS -> generating a NEW keypair (peers must relearn our key)");
    crypto_box_keypair(pubKey, privKey);
    size_t wPriv = _pref.putBytes("pki_priv", privKey, 32);
    size_t wPub = _pref.putBytes("pki_pub", pubKey, 32);
    if (wPriv != 32 || wPub != 32) {
        ESP_LOGE(TAG, "Could not persist the keypair (priv %u/32, pub %u/32 bytes): NVS full?",
                 (unsigned)wPriv, (unsigned)wPub);
        ESP_LOGE(TAG, "The key will change again at the next boot until NVS has room!");
    } else {
        ESP_LOGI(TAG, "Generated and saved new X25519 PKI keypair into NVS");
    }
    return true;
}

bool StorageManager::savePkiKeyPair(const uint8_t pubKey[32], const uint8_t privKey[32]) {
    size_t wPriv = _pref.putBytes("pki_priv", privKey, 32);
    size_t wPub = _pref.putBytes("pki_pub", pubKey, 32);
    if (wPriv != 32 || wPub != 32) {
        ESP_LOGE(TAG, "savePkiKeyPair failed (priv %u/32, pub %u/32): NVS full?",
                 (unsigned)wPriv, (unsigned)wPub);
        return false;
    }
    return true;
}

bool StorageManager::loadSettings(SettingsConfig& cfg) {
    cfg.hideNavOnKey = _pref.getBool("hideNavOnKey", true);
    cfg.autoRotate = _pref.getBool("autoRotate", true);
    if (readSettingsSnapshot(_pref, cfg)) {
        cfg.clockAuto = _pref.getBool(clockAutoKey, false);
        loadLearnedChannel(_pref, cfg);
        sanitizeSettings(cfg);
        return true;
    }
    // Read the per-field layout written by earlier firmware.
    if (_pref.isKey("cfg_init") && _pref.getBool("cfg_init", false)) {
        String lName = _pref.getString("longName", cfg.longName);
        String sName = _pref.getString("shortName", cfg.shortName);
        strncpy(cfg.longName, lName.c_str(), sizeof(cfg.longName) - 1);
        cfg.longName[sizeof(cfg.longName) - 1] = '\0';
        strncpy(cfg.shortName, sName.c_str(), sizeof(cfg.shortName) - 1);
        cfg.shortName[sizeof(cfg.shortName) - 1] = '\0';

        cfg.frequency = _pref.getFloat("freq", cfg.frequency);
        cfg.radioRegion = static_cast<RadioRegion>(_pref.getUChar("rfRegion", 0));
        cfg.frequencySlot = _pref.getUShort("rfSlot", 0);
        cfg.txPower = _pref.getChar("txPower", cfg.txPower);
        cfg.modemPreset = _pref.getUChar("preset", cfg.modemPreset);
        cfg.hopLimit = _pref.getUChar("hopLimit", cfg.hopLimit);
        cfg.frontlight = _pref.getUChar("frontlight", cfg.frontlight);
        cfg.powerBtnAction = _pref.getUChar("pwrBtnAct", cfg.powerBtnAction);
        cfg.antiGhostThreshold = _pref.getUShort("antiGhost", cfg.antiGhostThreshold);
        cfg.clockLandscape = _pref.getBool("clockLand", true);
        cfg.clockFlip180 = _pref.getBool("clockFlip", false);
        cfg.mapDarkTheme = _pref.getBool("mapDark", false);
        cfg.showStatusBar = _pref.getBool("showStatusBar", cfg.showStatusBar);
        cfg.showNavBar = _pref.getBool("showNavBar", cfg.showNavBar);
        cfg.showDrawerHandle = _pref.getBool("drawerHandle", cfg.showDrawerHandle);

        cfg.nodeRole = _pref.getUChar("nodeRole", 0);
        cfg.nodeInfoIntervalSec = _pref.getUInt("niIntSec", 10800);
        cfg.telemetryIntervalSec = _pref.getUInt("telIntSec", 1800);
        cfg.neighborInfoIntervalSec = _pref.getUInt("nbIntSec", 3600);
        cfg.dutyCyclePct = _pref.getUChar("dutyPct", 0);
        cfg.rebroadcastMode = _pref.getUChar("rbcMode", 0);
        cfg.buzzerMode = _pref.getUChar("buzMode", 0);
        cfg.pkiEnabled = _pref.getBool("pkiEn", true);
        cfg.gpsEnabled = _pref.getBool("gpsEn", true);
        cfg.timezoneOffset = _pref.getChar("tzOff", 1);
        // Secondary channels are only restored when they were written with the current layout
        cfg.secondaryChannelCount = 0;
        if (_pref.getUChar("chVer", 0) == 2) {
            uint8_t cnt = _pref.getUChar("secChCnt", 0);
            for (uint8_t i = 0; i < cnt && i < 7; ++i) {
                char k[16];
                snprintf(k, sizeof(k), "ch_%u", (unsigned)i);
                ChannelConfig tmp = {};
                if (!_pref.isKey(k)) continue;   // missing key: getBytes() would only log a len fail
                if (_pref.getBytes(k, &tmp, sizeof(ChannelConfig)) == sizeof(ChannelConfig)) {
                    cfg.secondaryChannels[cfg.secondaryChannelCount++] = tmp;
                }
            }
        } else {
            ESP_LOGW(TAG, "Secondary channel layout changed -> resetting secondary channels");
        }

        // Primary channel (Ch 0)
        String ch0 = _pref.getString("ch0Name", "");
        strncpy(cfg.primaryChannelName, ch0.c_str(), sizeof(cfg.primaryChannelName) - 1);
        cfg.primaryChannelName[sizeof(cfg.primaryChannelName) - 1] = '\0';
        cfg.primaryPskLen = _pref.getUChar("ch0PskLen", 16);
        // Only 0/16/32 are legal Meshtastic PSK lengths (0 = no key): anything else from a corrupt
        // blob collapses to 16, matching the setter.
        if (cfg.primaryPskLen != 0 && cfg.primaryPskLen != 16 && cfg.primaryPskLen != 32) {
            cfg.primaryPskLen = 16;
        }
        memset(cfg.primaryPsk, 0, sizeof(cfg.primaryPsk));
        if (cfg.primaryPskLen > 0) {
            if (!_pref.isKey("ch0Psk") ||
                _pref.getBytes("ch0Psk", cfg.primaryPsk, cfg.primaryPskLen) != cfg.primaryPskLen) {
                const uint8_t defKey[16] = {0xd4,0xf1,0xbb,0x3a,0x20,0x29,0x07,0x59,0xf0,0xbc,0xff,0xab,0xcf,0x4e,0x69,0x01};
                memcpy(cfg.primaryPsk, defKey, 16);
                cfg.primaryPskLen = 16;
            }
        }
        cfg.nodeIdSalt = _pref.getUInt("idSalt", 0);
        cfg.positionIntervalSec = _pref.getUInt("posIntSec", 900);

        cfg.ledNotifications = _pref.getBool("ledNotif", true);
        cfg.buzzerVolume = _pref.getUChar("buzVol", 2);

        // Channel auto-adapt: restore the (hash,key) pair learned from peers before the last reboot
        cfg.learnedChanValid = _pref.getBool("lcValid", false);
        cfg.learnedChanHash = _pref.getUChar("lcHash", 0);
        cfg.learnedChanKeyLen = _pref.getUChar("lcKeyLen", 0);
        if (cfg.learnedChanKeyLen > 32) {
            cfg.learnedChanValid = false;
            cfg.learnedChanKeyLen = 0;
        }
        memset(cfg.learnedChanKey, 0, sizeof(cfg.learnedChanKey));
        if (cfg.learnedChanKeyLen > 0) {
            if (!_pref.isKey("lcKey") ||
                _pref.getBytes("lcKey", cfg.learnedChanKey, cfg.learnedChanKeyLen) != cfg.learnedChanKeyLen) {
                memset(cfg.learnedChanKey, 0, sizeof(cfg.learnedChanKey));
                cfg.learnedChanKeyLen = 0;
                cfg.learnedChanValid = false;
            }
        }
        cfg.learnedChanHits = _pref.getUShort("lcHits", 0);
        cfg.meshTimeSync = _pref.getBool("meshTsync", true);

        // Clamp every field read back from a possibly corrupt NVS partition.
        loadLearnedChannel(_pref, cfg);
        sanitizeSettings(cfg);

        ESP_LOGI(TAG, "Loaded legacy settings from NVS (Node: %s / %s, Freq: %.3f MHz, Pwr: %d dBm, FL: %u%%, PwrBtn: %u, Clock: %s%s, Role: %u, Led: %d, Vol: %u, Duty: %u%%, RBC: %u)",
                 cfg.shortName, cfg.longName, cfg.frequency, cfg.txPower, cfg.frontlight, cfg.powerBtnAction,
                 cfg.clockLandscape ? "landscape" : "portrait", cfg.clockFlip180 ? " 180" : "", cfg.nodeRole,
                 cfg.ledNotifications ? 1 : 0, cfg.buzzerVolume, (unsigned)cfg.dutyCyclePct,
                 (unsigned)cfg.rebroadcastMode);
        return true;
    }

    ESP_LOGI(TAG, "No NVS settings found, using defaults");
    // NVS lost the settings: try the mirror we keep on the SD card before falling back to defaults
    SettingsConfig restored = cfg;
    if (loadSettingsFromConfigJson(restored)) {
        ESP_LOGW(TAG, "Recovered settings from /monomesh/config.json (NVS was empty)");
        cfg = restored;
        sodium_memzero(&restored, sizeof(restored));
        saveSettings(cfg); // re-seed NVS so the next boot is normal again
        return true;
    }
    sodium_memzero(&restored, sizeof(restored));
    ESP_LOGI(TAG, "No usable settings on SD, using built-in defaults");
    return false;
}

namespace {
// Extract the value of `"key": value` from one line of our own flat config.json
bool jsonLineValue(const String& line, const char* key, String& value) {
    String token = String("\"") + key + "\"";
    int k = line.indexOf(token);
    if (k < 0) return false;
    int colon = line.indexOf(':', k + token.length());
    if (colon < 0) return false;
    String v = line.substring(colon + 1);
    v.trim();
    if (v.endsWith(",")) v.remove(v.length() - 1);
    v.trim();
    if (v.length() >= 2 && v.startsWith("\"") && v.endsWith("\"")) {
        v = v.substring(1, v.length() - 1);
    }
    value = v;
    return true;
}
} // namespace

bool StorageManager::loadSecondaryChannelBackup(std::vector<ChannelConfig>& channels) {
    SettingsConfig cfg = {};
    bool complete = false;
    if (!loadSettingsFromConfigJson(cfg, &complete) || !complete) return false;
    channels.assign(cfg.secondaryChannels, cfg.secondaryChannels + cfg.secondaryChannelCount);
    return true;
}

bool StorageManager::loadSettingsFromConfigJson(SettingsConfig& cfg, bool* secondaryComplete) {
    if (secondaryComplete) *secondaryComplete = false;
    if (!isSdMounted() || !SD_MMC.exists("/monomesh/config.json")) return false;

    File f = SD_MMC.open("/monomesh/config.json", FILE_READ);
    if (!f) return false;
    if (f.size() > MAX_SETTINGS_JSON_BYTES) {
        ESP_LOGW(TAG, "config.json is unexpectedly large (%u B): ignoring it", (unsigned)f.size());
        f.close();
        return false;
    }

    bool gotIdentity = false;
    int expectedChannels = -1;
    bool closed = false;
    String line;
    while (f.available()) {
        if (readLineBounded(f, line, 256) != Line::Ok) {
            ESP_LOGW(TAG, "config.json has an unreadable or over-long line: ignoring the rest of the file");
            break;
        }
        String v;
        line.trim();
        if (line == "}") {
            closed = true;
            break;
        }
        if (jsonLineValue(line, "secondaryChannelCount", v)) {
            if (v.length() == 1 && v[0] >= '0' && v[0] <= '7') expectedChannels = v[0] - '0';
        } else if (line.startsWith("\"secondaryChannel")) {
            char field[24];
            snprintf(field, sizeof(field), "secondaryChannel%u", (unsigned)cfg.secondaryChannelCount);
            if (!jsonLineValue(line, field, v)) continue;
            const int separator = v.indexOf(':', 2);
            if (cfg.secondaryChannelCount >= 7 || separator < 4 || separator > 32 ||
                v[1] != ':' || (v[0] != '0' && v[0] != '1')) continue;
            const String name = v.substring(2, separator);
            const String key = v.substring(separator + 1);
            ChannelConfig channel = {};
            if ((name.length() & 1) || (key.length() != 0 && key.length() != 32 && key.length() != 64) ||
                !hexToBytes(name.c_str(), name.length() / 2, reinterpret_cast<uint8_t*>(channel.name)) ||
                (key.length() && !hexToBytes(key.c_str(), key.length() / 2, channel.psk))) continue;
            channel.enabled = v[0] == '1';
            channel.pskLen = key.length() / 2;
            if (strlen(channel.name) == name.length() / 2) {
                cfg.secondaryChannels[cfg.secondaryChannelCount++] = channel;
            }
        } else if (jsonLineValue(line, "longName", v)) {
            if (v.length() > 0) {
                strncpy(cfg.longName, v.c_str(), sizeof(cfg.longName) - 1);
                cfg.longName[sizeof(cfg.longName) - 1] = '\0';
                gotIdentity = true;
            }
        } else if (jsonLineValue(line, "shortName", v)) {
            if (v.length() > 0) {
                strncpy(cfg.shortName, v.c_str(), sizeof(cfg.shortName) - 1);
                cfg.shortName[sizeof(cfg.shortName) - 1] = '\0';
            }
        } else if (jsonLineValue(line, "frequency", v)) {
            float fq = v.toFloat();
            if (fq > 100.0f && fq < 1000.0f) cfg.frequency = fq;
        } else if (jsonLineValue(line, "radioRegion", v)) {
            const long region = v.toInt();
            if (region > 0 && region <= UINT8_MAX) cfg.radioRegion = static_cast<RadioRegion>(region);
        } else if (jsonLineValue(line, "frequencySlot", v)) {
            const long slot = v.toInt();
            if (slot > 0 && slot <= UINT16_MAX) cfg.frequencySlot = static_cast<uint16_t>(slot);
        } else if (jsonLineValue(line, "txPower", v)) {
            cfg.txPower = (int8_t)v.toInt();
        } else if (jsonLineValue(line, "modemPreset", v)) {
            cfg.modemPreset = (uint8_t)v.toInt();
        } else if (jsonLineValue(line, "hopLimit", v)) {
            cfg.hopLimit = (uint8_t)v.toInt();
        } else if (jsonLineValue(line, "frontlight", v)) {
            cfg.frontlight = (uint8_t)v.toInt();
        } else if (jsonLineValue(line, "powerBtnAction", v)) {
            cfg.powerBtnAction = (uint8_t)v.toInt();
        } else if (jsonLineValue(line, "clockLandscape", v)) {
            cfg.clockLandscape = (v == "true");
        } else if (jsonLineValue(line, "clockFlip180", v)) {
            cfg.clockFlip180 = (v == "true");
        } else if (jsonLineValue(line, "hideNavOnKey", v)) {
            if (v == "true" || v == "false") cfg.hideNavOnKey = (v == "true");
        } else if (jsonLineValue(line, "autoRotate", v)) {
            if (v == "true" || v == "false") cfg.autoRotate = (v == "true");
        } else if (jsonLineValue(line, "clockAuto", v)) {
            cfg.clockAuto = (v == "true");
        } else if (jsonLineValue(line, "mapDarkTheme", v)) {
            cfg.mapDarkTheme = (v == "true");
        } else if (jsonLineValue(line, "showStatusBar", v)) {
            if (v == "true" || v == "false") cfg.showStatusBar = (v == "true");
        } else if (jsonLineValue(line, "showNavBar", v)) {
            if (v == "true" || v == "false") cfg.showNavBar = (v == "true");
        } else if (jsonLineValue(line, "showDrawerHandle", v)) {
            if (v == "true" || v == "false") cfg.showDrawerHandle = (v == "true");
        } else if (jsonLineValue(line, "nodeRole", v)) {
            cfg.nodeRole = (uint8_t)v.toInt();
        } else if (jsonLineValue(line, "antiGhostThreshold", v)) {
            cfg.antiGhostThreshold = (uint16_t)v.toInt();
        } else if (jsonLineValue(line, "nodeInfoIntervalSec", v)) {
            cfg.nodeInfoIntervalSec = (uint32_t)v.toInt();
        } else if (jsonLineValue(line, "telemetryIntervalSec", v)) {
            cfg.telemetryIntervalSec = (uint32_t)v.toInt();
        } else if (jsonLineValue(line, "positionIntervalSec", v)) {
            cfg.positionIntervalSec = (uint32_t)v.toInt();
        } else if (jsonLineValue(line, "neighborInfoIntervalSec", v)) {
            cfg.neighborInfoIntervalSec = (uint32_t)v.toInt();
        } else if (jsonLineValue(line, "dutyCyclePct", v)) {
            cfg.dutyCyclePct = (uint8_t)v.toInt();
        } else if (jsonLineValue(line, "rebroadcastMode", v)) {
            cfg.rebroadcastMode = (uint8_t)v.toInt();
        } else if (jsonLineValue(line, "buzzerMode", v)) {
            cfg.buzzerMode = (uint8_t)v.toInt();
        } else if (jsonLineValue(line, "pkiEnabled", v)) {
            cfg.pkiEnabled = (v == "true");
        } else if (jsonLineValue(line, "gpsEnabled", v)) {
            cfg.gpsEnabled = (v == "true");
        } else if (jsonLineValue(line, "timezoneOffset", v)) {
            cfg.timezoneOffset = (int8_t)v.toInt();
        } else if (jsonLineValue(line, "primaryChannelName", v)) {
            strncpy(cfg.primaryChannelName, v.c_str(), sizeof(cfg.primaryChannelName) - 1);
            cfg.primaryChannelName[sizeof(cfg.primaryChannelName) - 1] = '\0';
        } else if (jsonLineValue(line, "primaryPskHex", v)) {
            uint8_t key[32] = {};
            if (v.length() == 32 && hexToBytes(v.c_str(), 16, key)) {
                memcpy(cfg.primaryPsk, key, 16);
                cfg.primaryPskLen = 16;
            } else if (v.length() == 64 && hexToBytes(v.c_str(), 32, key)) {
                memcpy(cfg.primaryPsk, key, 32);
                cfg.primaryPskLen = 32;
            } else if (v.length() > 0) {
                ESP_LOGW(TAG, "config.json primaryPskHex is malformed: keeping the default key");
            }
            sodium_memzero(key, sizeof(key));
        }
    }
    f.close();
    // Hand-edited/truncated file: clamp every numeric field and force the string terminators.
    sanitizeSettings(cfg);
    const bool complete = closed && expectedChannels >= 0 && cfg.secondaryChannelCount == expectedChannels;
    if (secondaryComplete) *secondaryComplete = complete;
    if (!complete) cfg.secondaryChannelCount = 0;
    return gotIdentity && closed;
}
#endif

// ---------------------------------------------------------------- alarms
// The text mirror is the primary store when the card is mounted: one alarm per line, '|' separated,
// name last. The on-screen keyboard has no '|' key, so no escaping is needed. Reading a file that
// exists but is empty returns true with zero alarms: a deliberate "all deleted" state must not be
// overridden by the NVS mirror.
namespace {
bool alarmRecordValid(const AlarmRecord& a) {
    if (a.hour > 23 || a.minute > 59) return false;
    if (a.repeat > 1 || a.tone > 2) return false;
    if (a.repeat == 0 && (a.month < 1 || a.month > 12 || a.day < 1 || a.day > 31 ||
                          a.year < 2023 || a.year > 2099)) {
        return false;
    }
    if (a.repeat == 0) {
        // Reject impossible dates (30/02, 31/04...): they parse fine but will never ring.
        static const uint8_t daysPerMonth[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        uint8_t dim = daysPerMonth[a.month - 1];
        if (a.month == 2 && ((a.year % 4 == 0 && a.year % 100 != 0) || (a.year % 400 == 0))) dim = 29;
        if (a.day > dim) return false;
    }
    return true;
}
} // namespace

bool StorageManager::saveAlarmsFile(const std::vector<AlarmRecord>& alarms) {
    if (!isSdMounted()) return false;
    constexpr char tmp[] = "/sdcard/monomesh/alarms.tmp";
    constexpr char final[] = "/sdcard/monomesh/alarms.txt";
    if (!_alarmsReady || !StorageIO::absent(tmp)) return false;
    FILE* f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = StorageIO::writeRow(f, "# MonoMesh alarms: enabled|powerWake|backlight|repeat|days|year|month|day|hour|minute|tone|name\n");
    size_t n = 0;
    for (const auto& a : alarms) {
        if (n++ >= MAX_ALARMS) break;
        // The name is the last field and the reader splits on '|': sanitize it so a corrupt NVS blob
        // cannot inject extra separators (which would make the alarm unparseable on the next boot).
        char cleanName[sizeof(a.name)];
        size_t j = 0;
        for (size_t i = 0; a.name[i] != '\0' && j + 1 < sizeof(cleanName); ++i) {
            char c = a.name[i];
            if (c == '|' || c == '\n' || c == '\r' || c == '\t') c = ' ';
            cleanName[j++] = c;
        }
        cleanName[j] = '\0';
        ok = ok && StorageIO::writeRow(f, "%d|%d|%d|%u|%u|%u|%u|%u|%u|%u|%u|%s\n",
                     a.enabled ? 1 : 0, a.powerWake ? 1 : 0, a.backlight ? 1 : 0, (unsigned)a.repeat,
                     (unsigned)a.daysMask, (unsigned)a.year, (unsigned)a.month, (unsigned)a.day,
                     (unsigned)a.hour, (unsigned)a.minute, (unsigned)a.tone, cleanName);
        if (!ok) break;
    }
    if (!StorageIO::publish(f, ok, tmp, final)) {
        ESP_LOGE(TAG, "Could not commit %s", final);
        return false;
    }
    return true;
}

bool StorageManager::loadAlarmsFile(std::vector<AlarmRecord>& alarms) {
    if (!isSdMounted() || !SD_MMC.exists("/monomesh/alarms.txt")) return false;
    File f = SD_MMC.open("/monomesh/alarms.txt", FILE_READ);
    if (!f) return false;
    if (f.size() > MAX_ALARMS_FILE_BYTES) {
        ESP_LOGW(TAG, "alarms.txt is unexpectedly large (%u B): ignoring it", (unsigned)f.size());
        f.close();
        return false;
    }

    alarms.clear();
    bool sawHeader = false;
    String line;
    while (f.available() && alarms.size() < MAX_ALARMS) {
        if (readLineBounded(f, line, 256) != Line::Ok) {
            ESP_LOGW(TAG, "alarms.txt has an unreadable or over-long line: file looks corrupt, ignoring it");
            alarms.clear();
            f.close();
            return false;
        }
        line.trim();
        if (line.isEmpty()) continue;
        if (line.startsWith("#")) {
            if (line.startsWith("# MonoMesh alarms")) sawHeader = true;
            continue;
        }
        if (!sawHeader) {
            // Data before the header means a truncated/hand-edited file: trust the NVS mirror
            // instead of loading a partial list that would then be written back over it.
            ESP_LOGW(TAG, "alarms.txt has no header: file looks corrupt, ignoring it");
            alarms.clear();
            f.close();
            return false;
        }

        String fields[12];
        int n = 0;
        int start = 0;
        while (n < 12) {
            const int sep = line.indexOf('|', start);
            if (sep < 0) {
                fields[n++] = line.substring(start);
                break;
            }
            fields[n++] = line.substring(start, sep);
            start = sep + 1;
        }
        if (n != 12) {
            ESP_LOGW(TAG, "Skipping malformed alarm line (%d fields)", n);
            continue;
        }
        AlarmRecord a = {};
        a.enabled = fields[0].toInt() != 0;
        a.powerWake = fields[1].toInt() != 0;
        a.backlight = fields[2].toInt() != 0;
        a.repeat = (uint8_t)fields[3].toInt();
        a.daysMask = (uint8_t)fields[4].toInt();
        a.year = (uint16_t)fields[5].toInt();
        a.month = (uint8_t)fields[6].toInt();
        a.day = (uint8_t)fields[7].toInt();
        a.hour = (uint8_t)fields[8].toInt();
        a.minute = (uint8_t)fields[9].toInt();
        a.tone = (uint8_t)fields[10].toInt();
        strncpy(a.name, fields[11].c_str(), sizeof(a.name) - 1);
        a.name[sizeof(a.name) - 1] = '\0';
        if (!alarmRecordValid(a)) {
            ESP_LOGW(TAG, "Skipping invalid alarm from SD: %02u:%02u", (unsigned)a.hour, (unsigned)a.minute);
            continue;
        }
        alarms.push_back(a);
    }
    f.close();
    return true;
}

bool StorageManager::saveAlarmsNvs(const std::vector<AlarmRecord>& alarms) {
    uint8_t buf[2 + MAX_ALARMS * sizeof(AlarmRecord)] = {0};
    buf[0] = 1; // layout version
    const size_t n = (alarms.size() > MAX_ALARMS) ? MAX_ALARMS : alarms.size();
    buf[1] = (uint8_t)n;
    if (n > 0) memcpy(buf + 2, alarms.data(), n * sizeof(AlarmRecord));
    const size_t len = 2 + n * sizeof(AlarmRecord);
    const size_t written = _pref.putBytes("alarms", buf, len);
    if (written != len) {
        ESP_LOGE(TAG, "Alarm NVS write failed (%u/%u bytes): NVS full?", (unsigned)written, (unsigned)len);
        return false;
    }
    // A shutdown may follow immediately. Check the committed blob before
    // using these alarms to program the power-wake RTC.
    uint8_t verify[sizeof(buf)];
    if (_pref.getBytes("alarms", verify, sizeof(verify)) != len || memcmp(buf, verify, len) != 0) {
        ESP_LOGE(TAG, "Alarm NVS readback failed");
        return false;
    }
    return true;
}

bool StorageManager::loadAlarmsNvs(std::vector<AlarmRecord>& alarms) {
    if (!_pref.isKey("alarms")) return false;   // avoid a noisy nvs_get_blob len fail on a fresh unit
    const size_t len = _pref.getBytesLength("alarms");
    uint8_t buf[2 + MAX_ALARMS * sizeof(AlarmRecord)];
    if (len < 2 || len > sizeof(buf)) return false;
    if (_pref.getBytes("alarms", buf, len) != len) return false;
    if (buf[0] != 1) {
        ESP_LOGW(TAG, "Alarm NVS layout changed (v%u): ignoring the blob", (unsigned)buf[0]);
        return false;
    }
    const size_t n = buf[1];
    if (n > MAX_ALARMS || len < 2 + n * sizeof(AlarmRecord)) return false;
    alarms.clear();
    for (size_t i = 0; i < n; ++i) {
        AlarmRecord a = {};
        memcpy(&a, buf + 2 + i * sizeof(AlarmRecord), sizeof(AlarmRecord));
        a.name[sizeof(a.name) - 1] = '\0';   // blob may come from a different build: keep %s safe
        if (!alarmRecordValid(a)) continue;
        alarms.push_back(a);
    }
    return true;
}

bool StorageManager::saveAlarms(const std::vector<AlarmRecord>& alarms) {
    // Mark NVS authoritative before changing either copy. A reset during the SD
    // write must not let an older file overwrite the latest NVS state.
    if (_pref.putBool("alarmDirty", true) != 1) return false;
    const bool wroteNvs = saveAlarmsNvs(alarms);
    if (!wroteNvs) return false;
    _alarmsFileCache = alarms;
    _alarmsFileDirty = true;
    if (isSdMounted() && saveAlarmsFile(alarms)) {
        _alarmsFileDirty = false;
        _pref.putBool("alarmDirty", false);
    }
    return true;
}

bool StorageManager::loadAlarms(std::vector<AlarmRecord>& alarms) {
    alarms.clear();
    if (_pref.getBool("alarmDirty", false) && loadAlarmsNvs(alarms)) {
        _alarmsFileCache = alarms;
        _alarmsFileDirty = true;
        if (isSdMounted() && saveAlarmsFile(alarms)) {
            _alarmsFileDirty = false;
            _pref.putBool("alarmDirty", false);
        }
        return true;
    }
    if (isSdMounted() && loadAlarmsFile(alarms)) {
        saveAlarmsNvs(alarms);
        return true;
    }
    return loadAlarmsNvs(alarms);
}

#if MONOMESH_HAS_LORA
bool StorageManager::saveSettings(const SettingsConfig& cfg) {
    SettingsConfig previous = {};
    const bool unchanged = readSettingsSnapshot(_pref, previous) &&
                           memcmp(&previous, &cfg, settingsBlobSize) == 0;
    sodium_memzero(&previous, sizeof(previous));
    // NVS replaces one blob as a unit and retains the old value during the write.
    if (!unchanged && _pref.putBytes(settingsKey, &cfg, settingsBlobSize) != settingsBlobSize) {
        ESP_LOGE(TAG, "Could not commit settings to NVS");
        return false;
    }

    if (!unchanged) _settingsMirrorGeneration = 0;
    if (_pref.getBool("hideNavOnKey", true) != cfg.hideNavOnKey) {
        if (_pref.putBool("hideNavOnKey", cfg.hideNavOnKey) != 1) return false;
        _settingsMirrorGeneration = 0;
    }
    if (_pref.getBool("autoRotate", true) != cfg.autoRotate) {
        if (_pref.putBool("autoRotate", cfg.autoRotate) != 1) return false;
        _settingsMirrorGeneration = 0;
    }
    if (_pref.getBool(clockAutoKey, false) != cfg.clockAuto) {
        if (_pref.putBool(clockAutoKey, cfg.clockAuto) != 1) {
            ESP_LOGE(TAG, "Could not commit clock auto setting to NVS");
            return false;
        }
        _settingsMirrorGeneration = 0;
    }
    if (isSdMounted() && _settingsReady && _settingsMirrorGeneration != _sdMountGeneration &&
        StorageIO::absent("/sdcard/monomesh/config.json.tmp")) {
        // Publish the recovery copy only once the temporary file is durable.
        FILE* file = fopen("/sdcard/monomesh/config.json.tmp", "wb");
        if (file) {
            char jsonLong[48], jsonShort[16], jsonChName[24];
            sanitizeJsonString(cfg.longName, jsonLong, sizeof(jsonLong));
            sanitizeJsonString(cfg.shortName, jsonShort, sizeof(jsonShort));
            sanitizeJsonString(cfg.primaryChannelName, jsonChName, sizeof(jsonChName));
            bool jsonOk = true;
            const auto checked = [&](int written) {
                if (written < 0) jsonOk = false;
            };
            checked(fprintf(file, "{\n"));
            checked(fprintf(file, "  \"longName\": \"%s\",\n", jsonLong));
            checked(fprintf(file, "  \"shortName\": \"%s\",\n", jsonShort));
            checked(fprintf(file, "  \"frequency\": %.4f,\n", cfg.frequency));
            checked(fprintf(file, "  \"radioRegion\": %u,\n", (unsigned)cfg.radioRegion));
            checked(fprintf(file, "  \"frequencySlot\": %u,\n", (unsigned)cfg.frequencySlot));
            checked(fprintf(file, "  \"txPower\": %d,\n", cfg.txPower));
            checked(fprintf(file, "  \"modemPreset\": %u,\n", cfg.modemPreset));
            checked(fprintf(file, "  \"hopLimit\": %u,\n", cfg.hopLimit));
            checked(fprintf(file, "  \"frontlight\": %u,\n", cfg.frontlight));
            checked(fprintf(file, "  \"powerBtnAction\": %u,\n", cfg.powerBtnAction));
            checked(fprintf(file, "  \"antiGhostThreshold\": %u,\n", cfg.antiGhostThreshold));
            checked(fprintf(file, "  \"clockLandscape\": %s,\n", cfg.clockLandscape ? "true" : "false"));
            checked(fprintf(file, "  \"clockFlip180\": %s,\n", cfg.clockFlip180 ? "true" : "false"));
            checked(fprintf(file, "  \"hideNavOnKey\": %s,\n", cfg.hideNavOnKey ? "true" : "false"));
            checked(fprintf(file, "  \"autoRotate\": %s,\n", cfg.autoRotate ? "true" : "false"));
            checked(fprintf(file, "  \"clockAuto\": %s,\n", cfg.clockAuto ? "true" : "false"));
            checked(fprintf(file, "  \"mapDarkTheme\": %s,\n", cfg.mapDarkTheme ? "true" : "false"));
            checked(fprintf(file, "  \"showStatusBar\": %s,\n", cfg.showStatusBar ? "true" : "false"));
            checked(fprintf(file, "  \"showNavBar\": %s,\n", cfg.showNavBar ? "true" : "false"));
            checked(fprintf(file, "  \"showDrawerHandle\": %s,\n", cfg.showDrawerHandle ? "true" : "false"));
            checked(fprintf(file, "  \"nodeRole\": %u,\n", cfg.nodeRole));
            checked(fprintf(file, "  \"nodeInfoIntervalSec\": %u,\n", (unsigned)cfg.nodeInfoIntervalSec));
            checked(fprintf(file, "  \"telemetryIntervalSec\": %u,\n", (unsigned)cfg.telemetryIntervalSec));
            checked(fprintf(file, "  \"positionIntervalSec\": %u,\n", (unsigned)cfg.positionIntervalSec));
            checked(fprintf(file, "  \"neighborInfoIntervalSec\": %u,\n", (unsigned)cfg.neighborInfoIntervalSec));
            checked(fprintf(file, "  \"dutyCyclePct\": %u,\n", (unsigned)cfg.dutyCyclePct));
            checked(fprintf(file, "  \"rebroadcastMode\": %u,\n", (unsigned)cfg.rebroadcastMode));
            checked(fprintf(file, "  \"buzzerMode\": %u,\n", (unsigned)cfg.buzzerMode));
            checked(fprintf(file, "  \"pkiEnabled\": %s,\n", cfg.pkiEnabled ? "true" : "false"));
            checked(fprintf(file, "  \"gpsEnabled\": %s,\n", cfg.gpsEnabled ? "true" : "false"));
            checked(fprintf(file, "  \"timezoneOffset\": %d,\n", (int)cfg.timezoneOffset));
            // Channel identity too, so a recovery from this file restores the full configuration
            checked(fprintf(file, "  \"primaryChannelName\": \"%s\",\n", jsonChName));
            char pskHex[65] = {0};
            for (uint8_t i = 0; i < cfg.primaryPskLen && i < 32; ++i) {
                snprintf(pskHex + (i * 2), 3, "%02x", cfg.primaryPsk[i]);
            }
            checked(fprintf(file, "  \"secondaryChannelCount\": %u,\n", (unsigned)cfg.secondaryChannelCount));
            for (size_t i = 0; i < cfg.secondaryChannelCount && i < 7; ++i) {
                const auto& channel = cfg.secondaryChannels[i];
                char nameHex[31] = {}, keyHex[65] = {};
                for (size_t n = 0; n < strnlen(channel.name, 15); ++n)
                    snprintf(nameHex + n * 2, 3, "%02x", (unsigned)(uint8_t)channel.name[n]);
                for (size_t n = 0; n < channel.pskLen && n < 32; ++n)
                    snprintf(keyHex + n * 2, 3, "%02x", (unsigned)channel.psk[n]);
                checked(fprintf(file, "  \"secondaryChannel%u\": \"%u:%s:%s\",\n",
                              (unsigned)i, channel.enabled ? 1u : 0u, nameHex, keyHex));
                sodium_memzero(keyHex, sizeof(keyHex));
            }
            checked(fprintf(file, "  \"primaryPskHex\": \"%s\"\n", pskHex));
            checked(fprintf(file, "}\n"));
            const bool synced = jsonOk && syncFile(file);
            const bool closed = fclose(file) == 0;
            sodium_memzero(pskHex, sizeof(pskHex));
            if (!synced || !closed) {
                ESP_LOGE(TAG, "Could not sync config.json.tmp; keeping the previous backup");
                SD_MMC.remove("/monomesh/config.json.tmp");
            } else {
                SD_MMC.remove("/monomesh/config.json");
                if (SD_MMC.rename("/monomesh/config.json.tmp", "/monomesh/config.json")) {
                    _settingsMirrorGeneration = _sdMountGeneration;
                    ESP_LOGI(TAG, "Saved settings to /sdcard/monomesh/config.json");
                } else {
                    ESP_LOGE(TAG, "config.json swap failed: recovery file kept in /monomesh/config.json.tmp");
                }
            }
        }
    }

    return true;
}
#endif

bool StorageManager::saveMapView(int32_t latE7, int32_t lonE7, uint8_t zoom) {
    _pref.putInt("mapLatI", latE7);
    _pref.putInt("mapLonI", lonE7);
    _pref.putUChar("mapZoom", zoom);
    return true;
}

bool StorageManager::loadMapView(int32_t& latE7, int32_t& lonE7, uint8_t& zoom) {
    // mapZoom is written together with the coordinates, so its presence marks a real save: (0,0)
    // is a legitimate view too (equator/prime meridian) and must not be treated as "never saved".
    if (!_pref.isKey("mapZoom")) return false;
    latE7 = _pref.getInt("mapLatI", 0);
    lonE7 = _pref.getInt("mapLonI", 0);
    zoom = _pref.getUChar("mapZoom", 13);
    // Corrupt NVS: reject a position outside the valid range and bound the zoom, so the map cannot be
    // asked for a tile level/path built from a nonsense value.
    if (latE7 < -900000000 || latE7 > 900000000 || lonE7 < -1800000000 || lonE7 > 1800000000) {
        return false;
    }
    if (zoom > 22) zoom = 22;
    return true;
}

// Nav bar order: one comma-separated line on the SD card. Written only when the user picks a
// function from the drawer, so it costs one tiny file write per selection and zero NVS writes.
bool StorageManager::saveNavHistory(const int* order, int count) {
    if (!isSdMounted() || !order || count <= 0) return false;
    File f = SD_MMC.open("/monomesh/nav.txt", FILE_WRITE);
    if (!f) {
        ESP_LOGW(TAG, "Cannot write /monomesh/nav.txt");
        return false;
    }
    char line[64];
    int len = 0;
    for (int i = 0; i < count && len < (int)sizeof(line) - 16; ++i) {
        len += snprintf(line + len, sizeof(line) - len, (i == 0) ? "%d" : ",%d", order[i]);
    }
    char out[68];
    const int n = snprintf(out, sizeof(out), "%s\n", line);
    if (n <= 0 || (size_t)n >= sizeof(out)) {
        f.close();
        return false;
    }
    const size_t w = f.write(reinterpret_cast<const uint8_t*>(out), (size_t)n);
    f.close();
    return w == (size_t)n;
}

bool StorageManager::loadNavHistory(int* order, int count) {
    if (!isSdMounted() || !order || count <= 0) return false;
    if (!SD_MMC.exists("/monomesh/nav.txt")) return false;
    File f = SD_MMC.open("/monomesh/nav.txt", FILE_READ);
    if (!f) return false;
    if (f.size() > 256) {   // 4 small ints: anything bigger is not ours
        ESP_LOGW(TAG, "nav.txt is unexpectedly large (%u B): ignoring it", (unsigned)f.size());
        f.close();
        return false;
    }
    String line;
    const bool lineOk = readLineBounded(f, line, 64) == Line::Ok;
    f.close();
    if (!lineOk) return false;
    line.trim();
    if (line.isEmpty()) return false;

    int parsed = 0;
    int pos = 0;
    while (parsed < count) {
        const int comma = line.indexOf(',', pos);
        String tok = (comma < 0) ? line.substring(pos) : line.substring(pos, comma);
        tok.trim();
        if (tok.isEmpty()) break;
        order[parsed++] = tok.toInt();
        if (comma < 0) break;
        pos = comma + 1;
    }
    return parsed == count;
}

#if MONOMESH_HAS_LORA
bool StorageManager::saveLearnedChannel(bool valid, uint8_t hash, const uint8_t* key, uint8_t keyLen, uint16_t hits) {
    if (valid && (!key || (keyLen != 16 && keyLen != 32))) return false;
    LearnedChannel learned = {};
    if (valid) {
        learned.hash = hash;
        learned.length = keyLen;
        learned.hits = hits;
        memcpy(learned.key, key, keyLen);
    }
    const bool saved = _pref.putBytes("learned_v1", &learned, sizeof(learned)) == sizeof(learned);
    sodium_memzero(&learned, sizeof(learned));
    return saved;
}

bool StorageManager::saveNodes(const std::vector<NodeRecord>& nodes) {
    if (isSdMounted()) return saveNodesCsv(nodes);
    return saveNodesNvs(nodes);
}

namespace {
// messages.csv exists in three layouts (10, 8 and 7 columns) and the text - always the last field -
// may contain commas. A column-counting sscanf mis-reads a legacy row whose text has commas,
// "inventing" the time/preset fields, so split the structural columns first and decide the layout
// from what follows: an isAck flag (0/1), then optionally a "--:--"/"HH:MM" clock label.
bool isClockLabel(const char* s) {
    if (!s || !*s) return false;
    if (strcmp(s, "--:--") == 0) return true;
    return strlen(s) == 5 && isdigit((unsigned char)s[0]) && isdigit((unsigned char)s[1]) && s[2] == ':' &&
           isdigit((unsigned char)s[3]) && isdigit((unsigned char)s[4]);
}

bool parseMessageCsvLine(const String& line, SavedMessage& sm) {
    sm = SavedMessage();
    int isOut = 0;
    int pos = 0;
    const int matched = sscanf(line.c_str(), "%u,%u,%u,%7[^,],%d,%u,%n", &sm.id, &sm.fromNode, &sm.toNode,
                               sm.senderShort, &isOut, &sm.timestamp, &pos);
    if (matched != 6 || pos <= 0) return false;
    sm.senderShort[sizeof(sm.senderShort) - 1] = '\0';
    // 0/1 retain their legacy meanings; older readers accept all nonzero
    // values as outgoing, so even mixed histories retain the same 10 columns.
    sm.isOutgoing = isOut != 0;
    switch (isOut) {
        case 0:
        case 1: break;
        case 2: sm.delivery = ChatDelivery::Queued; break;
        case 3: sm.delivery = ChatDelivery::Sent; break;
        case 4: sm.delivery = ChatDelivery::Failed; break;
        default: return false;
    }

    String rest = line.substring(pos);
    int isAck = 0;
    if (rest.length() >= 2 && (rest[0] == '0' || rest[0] == '1') && rest[1] == ',') {
        isAck = rest[0] - '0';
        rest = rest.substring(2);
        const int c1 = rest.indexOf(',');
        if (c1 > 0 && isClockLabel(rest.substring(0, c1).c_str())) {
            // 10 columns: time,preset,text (text may still contain commas)
            const String head = rest.substring(0, c1);
            String tail = rest.substring(c1 + 1);
            const int c2 = tail.indexOf(',');
            if (c2 < 0) return false;
            const String preset = tail.substring(0, c2);
            const String text = tail.substring(c2 + 1);
            strncpy(sm.timeStr, head.c_str(), sizeof(sm.timeStr) - 1);
            strncpy(sm.channelPreset, preset.c_str(), sizeof(sm.channelPreset) - 1);
            strncpy(sm.text, text.c_str(), sizeof(sm.text) - 1);
        } else {
            // 8 columns: the text starts right after isAck
            strncpy(sm.timeStr, "--:--", sizeof(sm.timeStr) - 1);
            strncpy(sm.channelPreset, "MedFast", sizeof(sm.channelPreset) - 1);
            strncpy(sm.text, rest.c_str(), sizeof(sm.text) - 1);
        }
    } else {
        // 7 columns: no isAck field, the rest is the text (isAcked stays false)
        strncpy(sm.timeStr, "--:--", sizeof(sm.timeStr) - 1);
        strncpy(sm.channelPreset, "MedFast", sizeof(sm.channelPreset) - 1);
        strncpy(sm.text, rest.c_str(), sizeof(sm.text) - 1);
    }
    sm.timeStr[sizeof(sm.timeStr) - 1] = '\0';
    sm.channelPreset[sizeof(sm.channelPreset) - 1] = '\0';
    sm.text[sizeof(sm.text) - 1] = '\0';
    sm.isAcked = (isAck != 0);
    return true;
}

// The sender column is not quoted: a peer short name containing a comma (or a newline) would shift
// every column of the row and make the message unreadable - and unrecoverable - at the next load.
void sanitizeCsvToken(char* s) {
    for (; *s; ++s) {
        if (*s == ',' || *s == '\n' || *s == '\r') *s = '_';
    }
}

// nodes.csv quotes longName/shortName, and both may legitimately be empty ("") or contain a quote:
// sscanf's "%31[^\"]" needs at least one char and silently drops those nodes, so split by hand.
bool splitCsvQuoted(const String& line, int& pos, String& out) {
    if (pos >= (int)line.length() || line[pos] != ',') return false;
    ++pos;
    out = "";
    if (pos < (int)line.length() && line[pos] == '"') {
        ++pos;
        while (pos < (int)line.length() && line[pos] != '"') {
            out += line[pos++];
        }
        if (pos >= (int)line.length()) return false;   // unterminated quote: corrupt row
        ++pos;                                          // closing quote
        return true;
    }
    const int start = pos;
    while (pos < (int)line.length() && line[pos] != ',') ++pos;
    out = line.substring(start, pos);
    return true;
}

// A double quote inside a quoted field would end it early: the keyboard has one, so swap it out
// (same approach as the pipe-less alarm format - no escaping in the on-disk schema).
void sanitizeQuotedField(String& s) {
    s.replace("\"", "'");
    s.replace("\n", " ");
    s.replace("\r", " ");
}
} // namespace

bool StorageManager::saveNodesCsv(const std::vector<NodeRecord>& nodes) {
    if (!isSdMounted()) return false;

    constexpr char tmp[] = "/sdcard/monomesh/nodes.csv.tmp";
    constexpr char final[] = "/sdcard/monomesh/nodes.csv";
    if (!_nodesReady || !StorageIO::absent(tmp)) return false;
    FILE* f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = StorageIO::writeRow(f, "nodeNum,idStr,longName,shortName,lat,lon,alt,snr,rssi,lastHeard,battery,voltage,role,pubKey,mac,lastEpoch\r\n");
    for (const auto& n : nodes) {
        // Absent fields must not be written as empty: sscanf() with "%64[^,]" stops there and would
        // skip every following column (the MAC and the last-heard epoch used to be lost this way).
        char hexKey[65] = "-";
        if (n.hasPublicKey) {
            for (int b = 0; b < 32; ++b) {
                snprintf(hexKey + (b * 2), 3, "%02x", n.publicKey[b]);
            }
        }
        char hexMac[13] = "-";
        if (n.hasMac) {
            for (int b = 0; b < 6; ++b) {
                snprintf(hexMac + (b * 2), 3, "%02x", n.mac[b]);
            }
        }
        String longName(n.longName);
        String shortName(n.shortName);
        sanitizeQuotedField(longName);
        sanitizeQuotedField(shortName);
        // idStr is unquoted: sanitize it too, or a stray comma from a hand-edited file shifts columns.
        char idStr[12];
        strncpy(idStr, n.idStr, sizeof(idStr) - 1);
        idStr[sizeof(idStr) - 1] = '\0';
        sanitizeCsvToken(idStr);
        ok = ok && StorageIO::writeRow(f, "%u,%s,\"%s\",\"%s\",%.6f,%.6f,%d,%.1f,%.1f,%u,%u,%.2f,%u,%s,%s,%u\n",
                 (unsigned)n.nodeNum, idStr, longName.c_str(), shortName.c_str(),
                 n.lat, n.lon, (int)n.alt, n.snr, n.rssi, (unsigned)n.lastHeard,
                 (unsigned)n.battery, n.voltage, (unsigned)n.role, hexKey, hexMac,
                 (unsigned)n.lastHeardEpoch);
        if (!ok) break;
    }
    if (!StorageIO::publish(f, ok, tmp, final)) {
        ESP_LOGE(TAG, "Could not commit %s", final);
        return false;
    }
    return true;
}

bool StorageManager::loadNodes(std::vector<NodeRecord>& nodes) {
    // The NVS mirror is the safety net when the CSV is missing OR unreadable (a parser bug must
    // never end up as "the database is empty" and then be saved back over the file).
    if (isSdMounted() && SD_MMC.exists("/monomesh/nodes.csv") && loadNodesCsv(nodes)) return true;
    return loadNodesNvs(nodes);
}

bool StorageManager::loadNodesCsv(std::vector<NodeRecord>& nodes) {
    if (!isSdMounted() || !SD_MMC.exists("/monomesh/nodes.csv")) return false;

    File f = SD_MMC.open("/monomesh/nodes.csv", FILE_READ);
    if (!f) return false;
    if (f.size() > MAX_NODES_CSV_BYTES) {
        ESP_LOGW(TAG, "nodes.csv is unexpectedly large (%u B): ignoring it", (unsigned)f.size());
        f.close();
        return false;
    }

    nodes.clear();
    String line;
    if (readLineBounded(f, line, 512) != Line::Ok) {
        _nodesReady = false;
        return false;
    }
    while (f.available()) {
        const Line status = readLineBounded(f, line, 512);
        if (status == Line::Error) {
            _nodesReady = false; // Do not write a fallback database over an unreadable CSV.
            nodes.clear();
            return false;
        }
        if (status == Line::Invalid) {
            ESP_LOGW(TAG, "Skipping over-long nodes.csv row");
            continue;
        }
        line.trim();
        if (line.length() == 0) continue;

        NodeRecord nr = {};
        char idBuf[12] = "";
        String longName, shortName;
        char hexKey[65] = "";
        char hexMac[13] = "";
        unsigned int bat = 0, role = 0;
        unsigned int lastEpoch = 0;
        float volt = 0.0f;
        int pos = 0;
        // NOTE: no comma before %n - splitCsvQuoted() expects to find the separator itself and
        // skips it; sscanf consuming it made every row fail to parse ("nodes all gone" bug).
        int matched = sscanf(line.c_str(), "%u,%11[^,]%n", &nr.nodeNum, idBuf, &pos);
        if (matched != 2 || pos <= 0 || !splitCsvQuoted(line, pos, longName) ||
            !splitCsvQuoted(line, pos, shortName)) {
            ESP_LOGW(TAG, "Skipping unreadable nodes.csv row");
            continue;
        }
        strncpy(nr.idStr, idBuf, sizeof(nr.idStr) - 1);
        nr.idStr[sizeof(nr.idStr) - 1] = '\0';
        // Rest of the row: lat,lon,alt,snr,rssi,lastHeard[,battery,voltage,role,pubKey,mac,lastEpoch].
        // Old rows stop at lastHeard (10-field format): keep the defaults for the missing tail.
        matched = sscanf(line.c_str() + pos, ",%lf,%lf,%d,%f,%f,%u,%u,%f,%u,%64[^,],%12[^,],%u",
                         &nr.lat, &nr.lon, &nr.alt, &nr.snr, &nr.rssi, &nr.lastHeard,
                         &bat, &volt, &role, hexKey, hexMac, &lastEpoch);
        if (matched >= 6) {
            // The row comes from a user-writable file: validate every field the UI/map will trust.
            if (!(nr.lat >= -90.0 && nr.lat <= 90.0) || !(nr.lon >= -180.0 && nr.lon <= 180.0)) {
                nr.lat = 0.0;
                nr.lon = 0.0;
            }
            if (isnan(nr.snr)) nr.snr = 0.0f;
            if (isnan(nr.rssi)) nr.rssi = 0.0f;
            if (matched >= 7) nr.battery = (bat > 100) ? 100 : (uint8_t)bat;
            if (matched >= 8 && !isnan(volt)) nr.voltage = volt;
            if (matched >= 9) nr.role = (role <= 2) ? (uint8_t)role : 0;
            if (matched >= 10 && hexToBytes(hexKey, 32, nr.publicKey)) {
                nr.hasPublicKey = true;
            } else {
                memset(nr.publicKey, 0, sizeof(nr.publicKey));
            }
            if (matched >= 11 && hexToBytes(hexMac, 6, nr.mac)) {
                nr.hasMac = true;
            } else {
                memset(nr.mac, 0, sizeof(nr.mac));
            }
            if (matched >= 12 && lastEpoch > 1700000000UL) {
                nr.lastHeardEpoch = lastEpoch;
            }
            strncpy(nr.longName, longName.c_str(), sizeof(nr.longName) - 1);
            nr.longName[sizeof(nr.longName) - 1] = '\0';
            strncpy(nr.shortName, shortName.c_str(), sizeof(nr.shortName) - 1);
            nr.shortName[sizeof(nr.shortName) - 1] = '\0';
            nodes.push_back(nr);
        }
    }
    f.close();
    ESP_LOGI(TAG, "Loaded %u nodes from /sdcard/monomesh/nodes.csv", (unsigned)nodes.size());
    // A file that parses to nothing is a broken parser/file, not an empty database: report failure
    // so loadNodes() falls back to the NVS mirror instead of trusting a zeroed list (and then
    // saving it back over the CSV).
    return !nodes.empty();
}

// ---- NVS node mirror: keeps the discovered nodes alive when no card is inserted ----
// 8 records per blob (~1.1 KB each, NVS entries hold up to ~4 KB) and a hard cap of 40 nodes so the
// mirror never eats the 24 KB NVS partition shared with settings, keys and the message ring.
// Compact mirror: 16 nodes at ~80 bytes each (2 blobs of ~640 B) instead of the full records, so the
// 24 KB NVS partition shared with settings, keys and the message ring never fills up.
static constexpr uint8_t NVS_NODE_PER_CHUNK = 8;
static constexpr uint8_t NVS_NODE_MAX = 16;
// Slots ever written by any firmware build (2 today, 5 in the old 40-node mirror): cleanup only
// touches ndB_* keys and stops stale blobs from wasting the 24 KB NVS partition forever.
static constexpr uint8_t NVS_NODE_CHUNK_SLOTS = 8;

bool StorageManager::saveNodesNvs(const std::vector<NodeRecord>& nodes) {
    // Refuse to write when the partition is tight: a failed write would corrupt nothing but would
    // silently lose the update (and, in the worst case, starve the settings/keys writes).
    const size_t neededEntries = 32;
    if (_pref.freeEntries() < neededEntries) {
        ESP_LOGE(TAG, "NVS almost full (%u free entries), skipping the node mirror to protect settings",
                 (unsigned)_pref.freeEntries());
        return false;
    }

    uint8_t count = (uint8_t)(nodes.size() > NVS_NODE_MAX ? NVS_NODE_MAX : nodes.size());
    // Invalidate the mirror before overwriting the chunks: if a write fails (NVS full) the next boot
    // must not rebuild a mixed/truncated list from the old count and the new chunks. If even the
    // invalidation fails, abort before touching the chunks.
    if (_pref.putUChar("ndCnt", 0) != 1) {
        ESP_LOGE(TAG, "NVS node mirror invalidation failed: leaving the previous mirror untouched");
        return false;
    }

    NvsNodeRecord buf[NVS_NODE_PER_CHUNK];
    for (uint8_t i = 0; i < count; i += NVS_NODE_PER_CHUNK) {
        uint8_t n = (uint8_t)((count - i) > NVS_NODE_PER_CHUNK ? NVS_NODE_PER_CHUNK : (count - i));
        memset(buf, 0, sizeof(buf));
        for (uint8_t k = 0; k < n; ++k) {
            const NodeRecord& src = nodes[i + k];
            buf[k].nodeNum = src.nodeNum;
            strncpy(buf[k].longName, src.longName, sizeof(buf[k].longName) - 1);
            strncpy(buf[k].shortName, src.shortName, sizeof(buf[k].shortName) - 1);
            buf[k].lastHeardEpoch = src.lastHeardEpoch;
            memcpy(buf[k].mac, src.mac, 6);
            if (src.hasPublicKey) {
                buf[k].flags |= 0x01;
                memcpy(buf[k].publicKey, src.publicKey, 32);
            }
            if (src.hasMac) buf[k].flags |= 0x02;
        }
        char key[10];
        snprintf(key, sizeof(key), "ndB_%u", (unsigned)(i / NVS_NODE_PER_CHUNK));
        size_t wrote = _pref.putBytes(key, buf, n * sizeof(NvsNodeRecord));
        if (wrote != n * sizeof(NvsNodeRecord)) {
            ESP_LOGE(TAG, "NVS node mirror write failed (%u/%u bytes): NVS full?",
                     (unsigned)wrote, (unsigned)(n * sizeof(NvsNodeRecord)));
            return false;
        }
    }
    // Drop chunks left over from a previously longer list (including the old 40-node mirror layout)
    for (uint8_t c = (uint8_t)((count + NVS_NODE_PER_CHUNK - 1) / NVS_NODE_PER_CHUNK);
         c < NVS_NODE_CHUNK_SLOTS; ++c) {
        char key[10];
        snprintf(key, sizeof(key), "ndB_%u", (unsigned)c);
        _pref.remove(key);
    }
    if (_pref.putUChar("ndCnt", count) != 1) {
        ESP_LOGE(TAG, "NVS node mirror count write failed: mirror left invalid");
        return false;
    }
    ESP_LOGI(TAG, "Persisted %u nodes to NVS (no SD card)", (unsigned)count);
    return true;
}

bool StorageManager::loadNodesNvs(std::vector<NodeRecord>& nodes) {
    nodes.clear();
    uint8_t count = _pref.getUChar("ndCnt", 0);
    if (count == 0) return false;
    if (count > NVS_NODE_MAX) count = NVS_NODE_MAX;

    NvsNodeRecord buf[NVS_NODE_PER_CHUNK];
    for (uint8_t i = 0; i < count; i += NVS_NODE_PER_CHUNK) {
        char key[10];
        snprintf(key, sizeof(key), "ndB_%u", (unsigned)(i / NVS_NODE_PER_CHUNK));
        uint8_t n = (uint8_t)((count - i) > NVS_NODE_PER_CHUNK ? NVS_NODE_PER_CHUNK : (count - i));
        size_t want = (size_t)n * sizeof(NvsNodeRecord);
        if (!_pref.isKey(key)) break;   // hole in the mirror: keep what was read so far, no error log
        memset(buf, 0, sizeof(buf));
        if (_pref.getBytes(key, buf, want) != want) break;
        for (uint8_t k = 0; k < n; ++k) {
            // Reject entries a corrupt blob could carry: 0/0xFFFFFFFF are not real node numbers.
            if (buf[k].nodeNum == 0 || buf[k].nodeNum == 0xFFFFFFFFu) continue;
            NodeRecord rec = {};
            rec.nodeNum = buf[k].nodeNum;
            strncpy(rec.longName, buf[k].longName, sizeof(rec.longName) - 1);
            strncpy(rec.shortName, buf[k].shortName, sizeof(rec.shortName) - 1);
            snprintf(rec.idStr, sizeof(rec.idStr), "!%08x", (unsigned)buf[k].nodeNum);
            rec.lastHeardEpoch = buf[k].lastHeardEpoch;
            memcpy(rec.mac, buf[k].mac, 6);
            rec.hasMac = (buf[k].flags & 0x02) != 0;
            rec.hasPublicKey = (buf[k].flags & 0x01) != 0;
            if (rec.hasPublicKey) memcpy(rec.publicKey, buf[k].publicKey, 32);
            nodes.push_back(rec);
        }
    }
    ESP_LOGI(TAG, "Loaded %u nodes from NVS (no SD card)", (unsigned)nodes.size());
    return !nodes.empty();
}

bool StorageManager::clearNodes() {
    if (isSdMounted() && SD_MMC.exists("/monomesh/nodes.csv")) {
        SD_MMC.remove("/monomesh/nodes.csv");
        ESP_LOGI(TAG, "Removed /sdcard/monomesh/nodes.csv");
    }
    // Clear the NVS mirror too, otherwise the deleted list would come back when no card is present
    bool ok = (_pref.putUChar("ndCnt", 0) == 1);
    if (!ok) ESP_LOGE(TAG, "NVS node mirror invalidation failed (NVS full?)");
    for (uint8_t c = 0; c < NVS_NODE_CHUNK_SLOTS; ++c) {
        char key[10];
        snprintf(key, sizeof(key), "ndB_%u", (unsigned)c);
        _pref.remove(key);
    }
    return ok;
}

bool StorageManager::writeMessageToCsv(const SavedMessage& msg) {
    if (!isSdMounted() || !_messagesReady) return false;

    // Replace newlines in text to preserve CSV integrity
    char cleanText[sizeof(msg.text)];
    strncpy(cleanText, msg.text, sizeof(cleanText) - 1);
    cleanText[sizeof(cleanText) - 1] = '\0';
    for (char* p = cleanText; *p; ++p) {
        if (*p == '\n' || *p == '\r') *p = ' ';
    }
    char cleanSender[sizeof(msg.senderShort)];
    strncpy(cleanSender, msg.senderShort, sizeof(cleanSender) - 1);
    cleanSender[sizeof(cleanSender) - 1] = '\0';
    sanitizeCsvToken(cleanSender);
    // Bounded copies too: a corrupt NVS blob can leave these arrays without a terminator.
    char cleanTime[sizeof(msg.timeStr)];
    strncpy(cleanTime, msg.timeStr, sizeof(cleanTime) - 1);
    cleanTime[sizeof(cleanTime) - 1] = '\0';
    if (cleanTime[0] == '\0') strncpy(cleanTime, "--:--", sizeof(cleanTime) - 1);
    sanitizeCsvToken(cleanTime);
    char cleanPreset[sizeof(msg.channelPreset)];
    strncpy(cleanPreset, msg.channelPreset, sizeof(cleanPreset) - 1);
    cleanPreset[sizeof(cleanPreset) - 1] = '\0';
    if (cleanPreset[0] == '\0') strncpy(cleanPreset, "MedFast", sizeof(cleanPreset) - 1);
    sanitizeCsvToken(cleanPreset);

    int direction = msg.isOutgoing ? 1 : 0;
    if (msg.isOutgoing && msg.toNode != UINT32_MAX) {
        if (msg.delivery == ChatDelivery::Queued) direction = 2;
        if (msg.delivery == ChatDelivery::Sent) direction = 3;
        if (msg.delivery == ChatDelivery::Failed) direction = 4;
    }
    char row[384];
    const int n = snprintf(row, sizeof(row), "%u,%u,%u,%s,%d,%u,%d,%s,%s,%s\n",
             (unsigned)msg.id,
             (unsigned)msg.fromNode,
             (unsigned)msg.toNode,
             cleanSender,
             direction,
             (unsigned)msg.timestamp,
             msg.isAcked ? 1 : 0,
             cleanTime,
             cleanPreset,
             cleanText);
    if (n <= 0 || (size_t)n >= sizeof(row)) return false;

    // "a+b" permits inspecting the tail and creates a missing file. Writes
    // still go to the repaired EOF regardless of the read position.
    FILE* file = fopen(messagesPath, "a+b");
    if (!file) return false;
    constexpr char header[] = "id,from,to,sender,isOut,timestamp,isAck,time,preset,text\n";
    long size = 0;
    const bool saved = repairChatTail(file, size) &&
        (size != 0 || fwrite(header, 1, sizeof(header) - 1, file) == sizeof(header) - 1) &&
        fwrite(row, 1, n, file) == (size_t)n && syncFile(file);
    const bool closed = fclose(file) == 0;
    if (!saved || !closed) ESP_LOGW(TAG, "Could not persist message to SD");
    return saved && closed;
}

bool StorageManager::appendChatMessage(const SavedMessage& msg) {
    // 1. Persist to SD card if mounted (otherwise the ring below is the only copy)
    const bool onSd = writeMessageToCsv(msg);
    const bool onFlash = !onSd && _standbyChatMounted && persistStandbyMessage(msg);
    if (!onSd && !onFlash) {
        if (_pendingSdMessages.size() == MAX_RESTORED_CHAT_MESSAGES) _pendingSdMessages.erase(_pendingSdMessages.begin());
        _pendingSdMessages.push_back(msg);
    }

    // 2. Mirror into NVS ring buffer (up to 24 most recent messages). Only advance the ring when the
    // blob was actually stored: counting failed writes made m_cnt point at keys that never existed.
    uint32_t head = _pref.getUInt("m_head", 0);
    uint32_t cnt = _pref.getUInt("m_cnt", 0);
    // Never store a blob with unterminated char arrays: every later %s on it would read past the
    // record (a corrupt/foreign NVS entry would otherwise poison the whole ring).
    SavedMessage safe = msg;
    safe.text[sizeof(safe.text) - 1] = '\0';
    safe.senderShort[sizeof(safe.senderShort) - 1] = '\0';
    safe.timeStr[sizeof(safe.timeStr) - 1] = '\0';
    safe.channelPreset[sizeof(safe.channelPreset) - 1] = '\0';
    char key[16];
    snprintf(key, sizeof(key), "msg_%u", (unsigned)(head % 24));
    if (_pref.putBytes(key, &safe, sizeof(SavedMessage)) != sizeof(SavedMessage)) {
        ESP_LOGE(TAG, "NVS message ring write failed (key %s): NVS full?", key);
        return onSd || onFlash; // on SD the message is safe, without SD it only lives in RAM
    }
    // The blob just written stays invisible until head/count advance; if a counter write fails the
    // slot is simply rewritten by the next append, so the ring never gets a hole.
    if (_pref.putUInt("m_head", (head + 1) % 24) != 4) {
        ESP_LOGE(TAG, "NVS message ring head update failed: newest message not counted");
        return onSd || onFlash;
    }
    if (cnt < 24) {
        if (_pref.putUInt("m_cnt", cnt + 1) != 4) {
            ESP_LOGE(TAG, "NVS message ring count update failed: newest message not counted");
            return onSd || onFlash;
        }
    }

    return true;
}

bool StorageManager::readNvsMessage(const char* key, SavedMessage& message) {
    // Older builds stored the same record with 160 bytes for text. Read both
    // widths in place so changing the firmware never clears the ring.
    constexpr size_t textOffset = offsetof(SavedMessage, text);
    constexpr size_t suffixOffset = offsetof(SavedMessage, timestamp);
    constexpr size_t legacyText = 160;
    constexpr size_t legacySuffix = textOffset + legacyText;
    uint8_t legacy[legacySuffix + sizeof(SavedMessage) - suffixOffset];
    const size_t size = _pref.getBytesLength(key);
    if (size == sizeof(message)) {
        if (_pref.getBytes(key, &message, sizeof(message)) != sizeof(message)) return false;
    } else if (size == sizeof(legacy)) {
        if (_pref.getBytes(key, legacy, sizeof(legacy)) != sizeof(legacy)) return false;
        message = {};
        auto* bytes = reinterpret_cast<uint8_t*>(&message);
        memcpy(bytes, legacy, legacySuffix);
        memcpy(bytes + suffixOffset, legacy + legacySuffix, sizeof(legacy) - legacySuffix);
        message.delivery = ChatDelivery::Unknown; // legacy trailing padding is never a state
    } else {
        return false;
    }
    message.text[sizeof(message.text) - 1] = '\0';
    message.normalizeDelivery();
    message.senderShort[sizeof(message.senderShort) - 1] = '\0';
    message.timeStr[sizeof(message.timeStr) - 1] = '\0';
    message.channelPreset[sizeof(message.channelPreset) - 1] = '\0';
    if (message.timeStr[0] == '\0') strncpy(message.timeStr, "--:--", sizeof(message.timeStr) - 1);
    return true;
}

// Chronological contents of the NVS ring (oldest first). Used both by the boot fallback and by the
// flush that moves standby-received messages into the CSV.
void StorageManager::readNvsMessages(std::vector<SavedMessage>& messages) {
    uint32_t cnt = _pref.getUInt("m_cnt", 0);
    if (cnt == 0) return;
    if (cnt > 24) cnt = 24;
    const uint32_t head = _pref.getUInt("m_head", 0) % 24;
    const uint32_t start = (head >= cnt) ? (head - cnt) : (24 + head - cnt);
    for (uint32_t i = 0; i < cnt; ++i) {
        const uint32_t idx = (start + i) % 24;
        char key[16];
        snprintf(key, sizeof(key), "msg_%u", (unsigned)idx);
        if (!_pref.isKey(key)) continue;   // hole left by an older build/partial write, no error log
        SavedMessage sm = {};
        if (readNvsMessage(key, sm)) messages.push_back(sm);
    }
}

// The device receives messages while the SD card is unmounted (standby) and can only put them in the
// NVS ring. Without this flush they would be invisible on the next boot, where the CSV wins.
bool StorageManager::flushNvsMessagesToSd() {
    if (!isSdMounted()) return false;

    if (_standbyChatMounted && SPIFFS.exists(standbyAcks)) {
        File pending = SPIFFS.open(standbyAcks, FILE_READ);
        if (pending) {
            bool complete = true;
            String line;
            while (pending.available()) {
                uint32_t id, peer;
                ChatDelivery event;
                const Line status = readLineBounded(pending, line, 32, true);
                if (status != Line::Ok) {
                    if (status == Line::Error) { complete = false; break; }
                    continue;
                }
                if (parseDelivery(line, id, peer, event) && !appendDelivery(true, id, peer, event)) {
                    complete = false;
                    break;
                }
            }
            pending.close();
            if (complete) SPIFFS.remove(standbyAcks);
        }
    }

    std::vector<SavedMessage> ring;
    readNvsMessages(ring);
    const auto paths = _standbyChatMounted ? standbyMessageFiles() : std::vector<std::string>{};
    if (ring.empty() && _pendingSdMessages.empty() && paths.empty()) return true;

    // Collect the ids present in the tail of the CSV. The ring holds the newest 24 appends, so a
    // 16 KB window always covers the 24 matching lines (a line is ~300 B at most) and keeps the scan
    // cheap even when the history has grown large.
    std::vector<std::tuple<uint32_t, uint32_t, uint32_t>> knownIds;
    if (SD_MMC.exists(messagesCsv)) {
        // A previous append may have reached the filesystem cache without a
        // successful sync. Keep the flash copy until the SD confirms it.
        FILE* file = fopen(messagesPath, "a+b");
        if (!file) return false;
        long size = 0;
        const bool synced = repairChatTail(file, size) && syncFile(file);
        const bool closed = fclose(file) == 0;
        if (!synced || !closed) return false;

        File f = SD_MMC.open(messagesCsv, FILE_READ);
        if (!f) return false;
        const size_t tailSpan = (24 + paths.size() + _pendingSdMessages.size()) * 512;
        String line;
        if (f.size() > tailSpan) {
            if (!f.seek(f.size() - tailSpan)) return false;
            if (readLineBounded(f, line, 512, true) == Line::Error) return false;
        }
        while (f.available()) {
            const Line status = readLineBounded(f, line, 512, true);
            if (status != Line::Ok) {
                if (status == Line::Error) return false;
                continue;
            }
            SavedMessage record = {};
            if (parseMessageCsvLine(line, record)) knownIds.emplace_back(record.fromNode, record.toNode, record.id);
        }
    }

    uint32_t written = 0;
    auto append = [&](const SavedMessage& message) {
        const auto key = std::make_tuple(message.fromNode, message.toNode, message.id);
        if (std::find(knownIds.begin(), knownIds.end(), key) != knownIds.end()) return true;
        if (!writeMessageToCsv(message)) return false;
        knownIds.push_back(key);
        ++written;
        return true;
    };

    // Read one flash entry at a time: the journal can exceed available RAM.
    for (const auto& path : paths) {
        SavedMessage message = {};
        if (!readStandbyMessage(path.c_str(), message)) continue;
        for (const auto& recent : ring) {
            if (recent.id == message.id && recent.fromNode == message.fromNode &&
                recent.toNode == message.toNode && message.isOutgoing)
                message.mergeDelivery(recent.isAcked ? ChatDelivery::Acked : recent.delivery);
        }
        if (append(message)) SPIFFS.remove(path.c_str());
    }
    _pendingSdMessages.erase(std::remove_if(_pendingSdMessages.begin(), _pendingSdMessages.end(), append),
                             _pendingSdMessages.end());
    for (const auto& message : ring) append(message);
    if (written > 0) {
        ESP_LOGW(TAG, "Moved %u message(s) received while the SD was unmounted into /sdcard/monomesh/messages.csv",
                 (unsigned)written);
    }
    return true;
}

bool StorageManager::updateChatDelivery(uint32_t id, uint32_t peer, ChatDelivery event) {
    if (event != ChatDelivery::Sent && event != ChatDelivery::Failed && event != ChatDelivery::Acked)
        return false;
    bool updated = isSdMounted() && appendDelivery(true, id, peer, event);
    if (!updated && _standbyChatMounted) updated = appendDelivery(false, id, peer, event);
    for (auto& pending : _pendingSdMessages) {
        if (pending.matchesDelivery(id, peer, event)) pending.mergeDelivery(event);
    }
    // Mirror an outcome even when only the NVS ring is available. Walk the
    // actual slots (a failed counter write can leave a partial ring offset).
    const uint32_t cnt = std::min<uint32_t>(_pref.getUInt("m_cnt", 0), 24);
    const uint32_t head = _pref.getUInt("m_head", 0) % 24;
    for (uint32_t i = 0; i < cnt; ++i) {
        char key[16];
        snprintf(key, sizeof(key), "msg_%u", (unsigned)((head + 23 - i) % 24));
        SavedMessage sm = {};
        if (!_pref.isKey(key) || !readNvsMessage(key, sm) || !sm.matchesDelivery(id, peer, event)) continue;
        sm.mergeDelivery(event);
        if (_pref.putBytes(key, &sm, sizeof(sm)) == sizeof(sm)) updated = true;
        else ESP_LOGW(TAG, "Failed to mirror chat delivery in NVS");
    }
    if (!updated) ESP_LOGW(TAG, "Chat delivery outcome not persisted");
    return updated;
}

bool StorageManager::loadChatMessages(std::vector<SavedMessage>& messages) {
    messages.clear();
    // At capacity replace one oldest slot per row. Defer linearization until
    // all three sources have been merged, then rotate at most once.
    size_t oldest = 0;
    auto appendRecent = [&](const SavedMessage& item) {
        if (messages.size() < MAX_RESTORED_CHAT_MESSAGES) {
            messages.push_back(item);
        } else {
            messages[oldest] = item;
            oldest = (oldest + 1) % MAX_RESTORED_CHAT_MESSAGES;
        }
    };

    // 1. Try loading from SD card first
    if (isSdMounted() && SD_MMC.exists("/monomesh/messages.csv")) {
        File f = SD_MMC.open("/monomesh/messages.csv", FILE_READ);
        if (f) {
            // The history grows forever while live chat keeps only the newest MAX_MESSAGES per queue:
            // read just the newest bounded window and cap the restored vector, so a huge/corrupt file
            // cannot exhaust the heap at boot.
            const size_t total = f.size();
            if (total > MAX_CHAT_SCAN_BYTES) {
                f.seek(total - MAX_CHAT_SCAN_BYTES);
                String drop;
                readLineBounded(f, drop, 512);   // drop the partial first line of the window
            } else {
                String header;
                readLineBounded(f, header, 512); // skip header
            }
            String line;
            while (f.available()) {
                const Line status = readLineBounded(f, line, 512, true);
                if (status != Line::Ok) {
                    if (status == Line::Error) break;
                    continue;
                }
                line.trim();
                if (line.length() == 0) continue;

                SavedMessage sm = {};
                if (parseMessageCsvLine(line, sm)) {
                    appendRecent(sm);
                } else {
                    ESP_LOGW(TAG, "Skipping unreadable messages.csv row (id parse failed)");
                }
            }
            f.close();
            ESP_LOGI(TAG, "Loaded %u messages from /sdcard/monomesh/messages.csv", (unsigned)messages.size());
        }
    }

    // 2. Merge the NVS ring. It is the only store when no card is inserted, but it also holds the
    // messages received while the card was unmounted (standby): those must not be discarded just
    // because the CSV exists.
    std::vector<SavedMessage> ring;
    readNvsMessages(ring);
    auto mergeRecent = [&](const SavedMessage& item) {
        for (auto& existing : messages) {
            if (existing.id != item.id || existing.fromNode != item.fromNode ||
                existing.toNode != item.toNode) continue;
            if (existing.isOutgoing)
                existing.mergeDelivery(item.isAcked ? ChatDelivery::Acked : item.delivery);
            return;
        }
        appendRecent(item);
    };
    if (_standbyChatMounted) {
        for (const auto& path : standbyMessageFiles()) {
            SavedMessage message = {};
            if (readStandbyMessage(path.c_str(), message)) mergeRecent(message);
        }
    }
    for (const auto& item : ring) mergeRecent(item);
    if (oldest) std::rotate(messages.begin(), messages.begin() + oldest, messages.end());

    // Index only the retained outgoing messages. Memory is independent of
    // journal length. Preserve all matches for reused IDs on different peers.
    std::vector<SavedMessage*> outgoing;
    outgoing.reserve(messages.size());
    for (auto& message : messages) if (message.isOutgoing) outgoing.push_back(&message);
    if (outgoing.empty()) return !messages.empty();
    std::sort(outgoing.begin(), outgoing.end(),
              [](const SavedMessage* a, const SavedMessage* b) { return a->id < b->id; });
    auto applyJournal = [&](fs::FS& fs, const char* path) {
        if (!fs.exists(path)) return;
        File journal = fs.open(path, FILE_READ);
        if (!journal) return;
        String line;
        while (journal.available()) {
            uint32_t id, peer;
            ChatDelivery event;
            const Line status = readLineBounded(journal, line, 32, true);
            if (status != Line::Ok) {
                if (status == Line::Error) break;
                continue;
            }
            if (!parseDelivery(line, id, peer, event)) continue;
            auto it = std::lower_bound(outgoing.begin(), outgoing.end(), id,
                [](const SavedMessage* msg, uint32_t key) { return msg->id < key; });
            for (; it != outgoing.end() && (*it)->id == id; ++it) {
                if ((*it)->matchesDelivery(id, peer, event)) (*it)->mergeDelivery(event);
            }
        }
    };
    if (isSdMounted()) applyJournal(SD_MMC, sdAcks);
    if (_standbyChatMounted) applyJournal(SPIFFS, standbyAcks);
    return !messages.empty();
}

bool StorageManager::clearChatHistory() {
    bool ok = _standbyChatMounted;
    auto removeFile = [&](fs::FS& fs, const char* path) {
        if (fs.exists(path) && !fs.remove(path)) ok = false;
    };
    if (_standbyChatMounted) {
        bool opened = false;
        for (const auto& path : standbyMessageFiles(&opened)) removeFile(SPIFFS, path.c_str());
        if (!opened) ok = false;
        removeFile(SPIFFS, standbyAcks);
        removeFile(SPIFFS, "/standby.tmp");
    }
    _pendingSdMessages.clear();
    for (uint32_t i = 0; i < 24; ++i) {
        char key[16];
        snprintf(key, sizeof(key), "msg_%u", (unsigned)i);
        if (_pref.isKey(key) && !_pref.remove(key)) ok = false;
    }
    if (_pref.putUInt("m_cnt", 0) != sizeof(uint32_t)) ok = false;
    if (_pref.putUInt("m_head", 0) != sizeof(uint32_t)) ok = false;
    // No deferred deletion: only the card mounted at confirmation is in scope.
    if (isSdMounted()) {
        removeFile(SD_MMC, messagesCsv);
        removeFile(SD_MMC, "/monomesh/messages.txt");
        removeFile(SD_MMC, "/monomesh/messages.tmp");
        removeFile(SD_MMC, sdAcks);
    }
    if (!ok) ESP_LOGW(TAG, "Chat clear incomplete; some records may remain");
    return ok;
}
#endif

} // namespace MonoMesh
