#pragma once
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <cstdio>

namespace MonoMesh {
namespace Bluetooth {
constexpr int MaxDevices = 24;
struct Device {
    char name[24];
    uint8_t address[6];
    int rssi;
    bool connectable, keyboard, hid, saved, connected;
    int priority() const {
        return (connected ? 128 : 0) + (saved ? 64 : 0) + (keyboard ? 32 : 0) + (hid ? 16 : 0) +
               (connectable ? 8 : 0) + (name[0] ? 4 : 0);
    }
    void parse(const uint8_t* bytes, size_t length) {
        for (size_t offset = 0; offset < length;) {
            const size_t n = bytes[offset++];
            if (!n || n > length - offset)
                break;
            const auto field = bytes + offset;
            if (field[0] == 2 || field[0] == 3)
                for (size_t i = 1; i + 1 < n; i += 2)
                    if (field[i] == 0x12 && field[i + 1] == 0x18)
                        hid = true;
            if (field[0] == 0x19 && n >= 3 && field[1] == 0xc1 && field[2] == 3)
                keyboard = hid = true;
            if ((field[0] == 9 || (field[0] == 8 && !name[0])) && n > 1) {
                const size_t len = std::min(n - 1, sizeof(name) - 1);
                for (size_t i = 0; i < len; i++) {
                    const unsigned c = field[i + 1];
                    name[i] = c >= 32 && c < 127 ? char(c) : '?';
                }
                name[len] = 0;
            }
            offset += n;
        }
    }
    void addressText(char (&out)[18]) const {
        snprintf(out, sizeof out, "%02X:%02X:%02X:%02X:%02X:%02X", address[0], address[1], address[2],
                 address[3], address[4], address[5]);
    }
};
struct Panel {
    bool scanning, busy, connected, saved, automatic, comparing, repair;
    uint32_t number;
    char status[48], peer[24];
    int count;
    Device rows[MaxDevices + 1];
};
Panel panel();
void scan();
void connect(const Device&);
void confirmPairing(uint32_t number, bool accept);
void disconnect(bool forget);
void setAutomatic(bool);
} // namespace Bluetooth
} // namespace MonoMesh
