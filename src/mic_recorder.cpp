#include "mic_recorder.h"
#include "bsp_papermono.h"
#include "storage_manager.h"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <freertos/stream_buffer.h>
#include <esp_log.h>
#include <sys/stat.h>
#include <unistd.h>

namespace MonoMesh {
namespace {

constexpr const char* TAG = "MonoMesh-MIC";
constexpr char DIRECTORY[] = "/sdcard/monomesh/recordings";
constexpr uint32_t SAMPLE_RATE = 16000;
constexpr size_t CHUNK_SAMPLES = 512;
constexpr size_t WAV_HEADER_BYTES = 44;
// Limit RIFF and FAT32 lengths before a write could overflow either one.
// POSIX seek/truncate on this target uses signed offsets.
constexpr uint32_t MAX_DATA_BYTES = (INT32_MAX - WAV_HEADER_BYTES) & ~1u;
constexpr size_t PATH_CAPACITY = 96;
constexpr size_t WRITE_BYTES = 2048;
constexpr size_t AUDIO_BUFFER_BYTES = 16 * 1024;

void put16(uint8_t* dst, uint16_t value) {
    dst[0] = value;
    dst[1] = value >> 8;
}

void put32(uint8_t* dst, uint32_t value) {
    put16(dst, value);
    put16(dst + 2, value >> 16);
}

bool writeHeader(FILE* file, uint32_t dataBytes) {
    uint8_t header[WAV_HEADER_BYTES] = {};
    memcpy(header, "RIFF", 4);
    put32(header + 4, 36 + dataBytes);
    memcpy(header + 8, "WAVEfmt ", 8);
    put32(header + 16, 16); // PCM format chunk size
    put16(header + 20, 1);  // PCM
    put16(header + 22, 1);  // mono
    put32(header + 24, SAMPLE_RATE);
    put32(header + 28, SAMPLE_RATE * sizeof(int16_t));
    put16(header + 32, sizeof(int16_t));
    put16(header + 34, 16);
    memcpy(header + 36, "data", 4);
    put32(header + 40, dataBytes);
    return fwrite(header, 1, sizeof(header), file) == sizeof(header);
}

bool matchesName(const std::string& name, const char* pattern) {
    const size_t lengthWithSuffix = strlen(pattern);
    if (name.size() != lengthWithSuffix - 4 && name.size() != lengthWithSuffix) return false;
    for (size_t i = 0; i < name.size(); ++i) {
        if (pattern[i] == '0') {
            if (name[i] < '0' || name[i] > '9') return false;
        } else if (name[i] != pattern[i]) {
            return false;
        }
    }
    return true;
}

bool validName(const std::string& name) {
    // FAT uses a dash inside the time. Accept both minute names and older names with seconds.
    return matchesName(name, "00-00 - 0000-00-00-000") ||
           matchesName(name, "00-00-00 - 0000-00-00-000");
}

bool choosePath(const char* timestamp, char* path, size_t capacity) {
    struct stat info;
    for (unsigned copy = 1; copy <= 999; ++copy) {
        const int length = copy == 1
            ? snprintf(path, capacity, "%s/%s.wav", DIRECTORY, timestamp)
            : snprintf(path, capacity, "%s/%s-%03u.wav", DIRECTORY, timestamp, copy);
        if (length < 0 || (size_t)length >= capacity) return false;
        if (stat(path, &info) == 0) continue;
        if (errno != ENOENT) return false;
        char partial[PATH_CAPACITY];
        snprintf(partial, sizeof(partial), "%s.part", path);
        if (stat(partial, &info) == 0) continue;
        if (errno == ENOENT) return true;
        return false;
    }
    return false;
}

bool syncWav(FILE* file, uint32_t bytes) {
    return fseek(file, 0, SEEK_SET) == 0 && writeHeader(file, bytes) &&
           fflush(file) == 0 && fsync(fileno(file)) == 0;
}

bool recoverWav(const char* partial, const char* path) {
    FILE* file = fopen(partial, "r+b");
    if (!file) return false;
    const long length = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    if (length >= 0 && length <= (long)WAV_HEADER_BYTES) {
        fclose(file);
        unlink(partial); // no samples could have reached disk
        return false;
    }
    bool saved = false;
    if (length > (long)WAV_HEADER_BYTES) {
        const auto bytes = (uint32_t)(length - WAV_HEADER_BYTES) & ~1u;
        saved = bytes > 0 && (length % 2 == 0 || ftruncate(fileno(file), length - 1) == 0) &&
                syncWav(file, bytes);
    }
    const bool closed = fclose(file) == 0;
    return saved && closed && rename(partial, path) == 0;
}

struct Capture {
    std::atomic<bool>& stop;
    StreamBufferHandle_t stream;
    std::atomic<unsigned> pending{0};
    std::atomic<uint32_t> droppedSamples{0};
    std::atomic<bool> failed{false};

    Capture(std::atomic<bool>& stopRequested, StreamBufferHandle_t buffer)
        : stop(stopRequested), stream(buffer) {}

    bool queue(int16_t* samples) {
        ++pending;
        if (M5.Mic.record(samples, CHUNK_SAMPLES, SAMPLE_RATE)) return true;
        failed.store(true);
        --pending;
        return false;
    }

    static void release(void* context, void* data, size_t length) {
        auto& self = *static_cast<Capture*>(context);
        const size_t bytes = length * sizeof(int16_t);
        // The driver callback must keep feeding DMA even while FAT blocks.
        // This is the only producer, so the consumer can only increase space.
        if (xStreamBufferSpacesAvailable(self.stream) >= bytes) {
            xStreamBufferSend(self.stream, data, bytes, 0);
        } else {
            self.droppedSamples.fetch_add(length);
        }
        if (!self.stop.load() && !self.failed.load()) self.queue(static_cast<int16_t*>(data));
        --self.pending;
    }
};

} // namespace

void MicRecorder::handleButton(bool pressed, bool recordingAllowed) {
    if (pressed == _buttonPressed) return;
    _buttonPressed = pressed;
    if (pressed) {
        _pressedAt = millis();
        _pressAction = PressAction::Ignore;
        if (!recordingAllowed) return;
        if (!_busy.load()) {
            start();
            if (_busy.load()) _pressAction = PressAction::Start;
        } else if (!_stopRequested.load()) {
            _pressAction = PressAction::Stop;
        }
        return;
    }

    // Start on the down edge so push-to-talk includes the beginning of the speech.
    // A short release leaves a new recording running. A hold or a second press stops it.
    const bool held = millis() - _pressedAt >= M5.BtnB.getHoldThresh();
    if (_pressAction == PressAction::Stop || (_pressAction == PressAction::Start && held)) {
        requestStop();
    }
    _pressAction = PressAction::Ignore;
}

void MicRecorder::start() {
    auto& storage = StorageManager::getInstance();
    if (!storage.isSdMounted() && !storage.remountSd()) {
        _state.store(State::NoCard);
        return;
    }

    int year, month, day, hour, minute, unusedSecond;
    auto& bsp = BSP::getInstance();
    bsp.getLocalDateTime(year, month, day, hour, minute, unusedSecond);
    if (year < 2023 || year > 2099 || month < 1 || month > 12 || day < 1 || day > 31 ||
        hour < 0 || hour > 23 || minute < 0 || minute > 59) {
        year = month = day = hour = minute = 0;
    }
    snprintf(_timestamp, sizeof(_timestamp), "%02d-%02d - %04d-%02d-%02d",
             hour, minute, year, month, day);

    _stopRequested.store(false);
    _busy.store(true);
    _state.store(State::Starting);
    // Capture and write independently of display refreshes, the map and radio processing.
    if (xTaskCreate(run, "mic-recorder", 8192, this, 2, nullptr) != pdPASS) {
        _state.store(State::MicError);
        _busy.store(false);
    }
}

void MicRecorder::requestStop() {
    if (_busy.load()) _stopRequested.store(true);
}

bool MicRecorder::stopAndWait(uint32_t timeoutMs) {
    requestStop();
    const uint32_t start = millis();
    while (_busy.load()) {
        if (millis() - start >= timeoutMs) return false;
        vTaskDelay(1);
    }
    return true;
}

void MicRecorder::run(void* context) {
    auto& self = *static_cast<MicRecorder*>(context);
    const State result = self.record();
    if (result != State::Idle && result != State::AudioDropped) {
        ESP_LOGW(TAG, "Recording ended with state=%u", unsigned(result));
    }
    self._state.store(result);
    self._busy.store(false);
    vTaskDelete(nullptr);
}

MicRecorder::State MicRecorder::record() {
    char path[PATH_CAPACITY - sizeof(".part")];
    if ((mkdir(DIRECTORY, 0777) != 0 && errno != EEXIST) ||
        !choosePath(_timestamp, path, sizeof(path))) return State::SdError;

    char partial[PATH_CAPACITY];
    snprintf(partial, sizeof(partial), "%s.part", path);
    FILE* file = fopen(partial, "wb");
    if (!file) return State::SdError;
    if (!writeHeader(file, 0) || fflush(file) != 0) {
        fclose(file);
        return State::SdError;
    }

    State result = State::Idle;
    uint32_t bytes = 0;
    auto stream = xStreamBufferCreate(AUDIO_BUFFER_BYTES, WRITE_BYTES);
    auto& mic = M5.Mic;
    if (!stream || !mic.isEnabled()) {
        result = State::MicError;
    } else {
        mic.setSampleRate(SAMPLE_RATE);
        if (!mic.begin()) {
            result = State::MicError;
        } else {
            Capture capture{_stopRequested, stream};
            int16_t samples[2][CHUNK_SAMPLES];
            mic.setBufferReleaseCallback(&capture, Capture::release);
            capture.queue(samples[0]);
            if (!capture.failed.load()) capture.queue(samples[1]);
            if (!capture.failed.load()) _state.store(State::Recording);

            uint8_t block[WRITE_BYTES];
            uint32_t lastAudio = millis();
            for (;;) {
                const bool active = capture.pending.load() != 0;
                const size_t count = xStreamBufferReceive(stream, block, sizeof(block),
                    active ? pdMS_TO_TICKS(100) : 0);
                if (count != 0) {
                    const size_t writable = std::min<size_t>(count, MAX_DATA_BYTES - bytes);
                    if (fwrite(block, 1, writable, file) != writable) {
                        result = State::SdError;
                        break;
                    }
                    bytes += writable;
                    lastAudio = millis();
                    if (bytes == MAX_DATA_BYTES) _stopRequested.store(true);
                } else if (!active) {
                    break;
                } else if (millis() - lastAudio >= 500) {
                    result = State::MicError;
                    break;
                }
            }

            _state.store(State::Saving);
            _stopRequested.store(true);
            mic.end();
            mic.setBufferReleaseCallback(nullptr, nullptr);
            if (result == State::Idle && capture.failed.load()) result = State::MicError;
            if (capture.droppedSamples.load() != 0) {
                ESP_LOGW(TAG, "Dropped %u samples while waiting for SD", (unsigned)capture.droppedSamples.load());
                if (result == State::Idle) result = State::AudioDropped;
            }
        }
    }
    if (stream) vStreamBufferDelete(stream);

    // Keep an incomplete file on any SD failure. The next mount recovers the
    // frames that made it to the card, with the original timestamp.
    const bool saved = result != State::SdError && bytes != 0 && syncWav(file, bytes);
    const bool closed = fclose(file) == 0;
    if (bytes == 0 && result == State::MicError && closed) {
        unlink(partial);
        return result;
    }
    if (!saved || !closed || rename(partial, path) != 0) return State::SdError;
    ++_revision;
    return result;
}

void MicRecorder::recover() {
    DIR* dir = opendir(DIRECTORY);
    if (!dir) return;
    bool recovered = false;
    for (const dirent* entry = readdir(dir); entry; entry = readdir(dir)) {
        const std::string name(entry->d_name);
        const std::string suffix = ".wav.part";
        if (entry->d_type == DT_DIR) continue;
        const bool legacy = name == "recording.tmp";
        const bool partialWav = name.size() > suffix.size() &&
            name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0 &&
            validName(name.substr(0, name.size() - suffix.size()));
        if (!legacy && !partialWav) continue;

        const auto partial = std::string(DIRECTORY) + "/" + name;
        char path[PATH_CAPACITY - sizeof(".part")];
        if (legacy) {
            if (!choosePath("00-00 - 0000-00-00", path, sizeof(path))) continue;
        } else {
            snprintf(path, sizeof(path), "%s", partial.substr(0, partial.size() - 5).c_str());
            struct stat info;
            // Keep both files if an interrupted or external rename left a collision.
            if (stat(path, &info) == 0 || errno != ENOENT) continue;
        }
        if (recoverWav(partial.c_str(), path)) recovered = true;
    }
    closedir(dir);
    if (recovered) ++_revision;
}

bool MicRecorder::list(std::vector<std::string>& names) const {
    names.clear();
    if (!StorageManager::getInstance().isSdMounted()) return false;
    DIR* dir = opendir(DIRECTORY);
    if (!dir) return errno == ENOENT;
    int scanError = 0;
    for (;;) {
        errno = 0;
        const auto* entry = readdir(dir);
        if (!entry) {
            scanError = errno;
            break;
        }
        if (entry->d_type == DT_DIR) continue;
        const size_t len = strlen(entry->d_name);
        if (len < 4 || strcmp(entry->d_name + len - 4, ".wav") != 0) continue;
        std::string name(entry->d_name, len - 4);
        if (validName(name)) names.push_back(std::move(name));
    }
    closedir(dir);
    std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) {
        const size_t aTimeLength = a.find(" - ");
        const size_t bTimeLength = b.find(" - ");
        const int dateOrder = a.compare(aTimeLength + 3, 10, b, bTimeLength + 3, 10);
        if (dateOrder != 0) return dateOrder > 0;
        const int minuteOrder = a.compare(0, 5, b, 0, 5);
        if (minuteOrder != 0) return minuteOrder > 0;
        // Recordings in the new format come first when both formats share a minute.
        if (aTimeLength != bTimeLength) return aTimeLength < bTimeLength;
        return a > b;
    });
    return scanError == 0;
}

bool MicRecorder::remove(const std::string& name) const {
    if (!validName(name) || !StorageManager::getInstance().isSdMounted()) return false;
    const auto path = std::string(DIRECTORY) + "/" + name + ".wav";
    return unlink(path.c_str()) == 0;
}

} // namespace MonoMesh
