#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>

namespace MonoMesh {
namespace Keyboard {
// Internal events for Consumer Page controls, outside the keyboard usage range.
constexpr uint8_t LightUp = 232, LightDown = 233;
struct Key {
    uint8_t code, mods;
    bool caps;
    bool repeated;
    uint32_t time;
    Key(uint8_t c = 0, uint8_t m = 0, bool lock = false, uint32_t at = 0, bool rep = false)
        : code(c), mods(m), caps(lock), repeated(rep), time(at) {}
    bool shift() const { return mods & 0x22; }
    bool ctrl() const { return mods & 0x11; }
    std::string italian() const {
        bool s = shift();
        if (mods & 0x40) {
            switch (code) {
            case 8:
                return "€";
            case 47:
                return s ? "{" : "[";
            case 48:
                return s ? "}" : "]";
            case 51:
                return "@";
            case 52:
                return "#";
            case 50:
            case 49:
                return "`";
            }
            return "";
        }
        if (mods & 0xdd)
            return "";
        if (code >= 4 && code <= 29)
            return std::string(1, (s != caps ? 'A' : 'a') + code - 4);
        static const char* normal[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "0",  "\n", "",  "", "",
                                       " ", "'", "ì", "è", "+", "ù", "ù", "ò", "à", "\\", ",",  ".", "-"};
        static const char* upper[] = {"!", "\"", "£", "$", "%", "&", "/", "(", ")", "=", "\n", "",  "", "",
                                      " ", "?",  "^", "é", "*", "§", "§", "ç", "°", "|", ";",  ":", "_"};
        if (code >= 30 && code <= 56)
            return (s ? upper : normal)[code - 30];
        if (code == 100)
            return s ? ">" : "<";
        if (code >= 84 && code <= 87)
            return std::string(1, "/*-+"[code - 84]);
        if (code == 103)
            return "=";
        if (code == 133)
            return ",";
        if (code == 88)
            return "\n";
        if (code >= 89 && code <= 99)
            return std::string(1, "1234567890."[code - 89]);
        return "";
    }
};
using Keys = std::array<uint8_t, 32>;
inline bool has(const Keys& k, int code) {
    return k[code / 8] & (1 << (code % 8));
}
inline void add(Keys& k, int code) {
    k[code / 8] |= 1 << (code % 8);
}

// Report IDs come from the GATT Report Reference, not the notification payload.
// Walk short HID items and account for padding and unrelated fields sharing the ID.
inline bool decode(const uint8_t* map, size_t len, int id, const uint8_t* data, size_t n, Keys& keys,
                   bool* hasKeyboard = nullptr) {
    struct Global {
        unsigned page, size, count, report;
    } g = {}, stack[4];
    unsigned depth = 0, first = 0, offset = 0;
    bool keyboard = false, consumer = false;
    unsigned usages = 0, up = ~0u, down = ~0u;
    if (hasKeyboard)
        *hasKeyboard = false;
    keys.fill(0);
    for (size_t i = 0; i < len;) {
        unsigned tag = map[i++], bytes = tag & 3;
        if (bytes == 3)
            bytes = 4;
        if (tag == 254 || bytes > len - i)
            return false;
        unsigned v = 0;
        for (unsigned j = 0; j < bytes; j++)
            v |= unsigned(map[i++]) << (8 * j);
        switch (tag & 252) {
        case 0x04:
            g.page = v;
            break;
        case 0x74:
            g.size = v;
            break;
        case 0x94:
            g.count = v;
            break;
        case 0x84:
            g.report = v;
            break;
        case 0xa4:
            if (depth == 4)
                return false;
            stack[depth++] = g;
            break;
        case 0xb4:
            if (!depth)
                return false;
            g = stack[--depth];
            break;
        case 0x08:
            if (v == 0x6f)
                up = usages;
            if (v == 0x70)
                down = usages;
            ++usages;
            first = v;
            break;
        case 0x18:
            first = v;
            break;
        case 0x80:
            if (g.report == unsigned(id)) {
                if (g.size > 32 || g.count > 4096 || offset + g.size * g.count > 8 * n)
                    return false;
                if ((g.page == 7 || g.page == 12) && !(v & 1)) {
                    if (g.page == 7)
                        keyboard = true;
                    else
                        consumer = true;
                    for (unsigned j = 0; j < g.count; j++) {
                        unsigned value = 0;
                        for (unsigned b = 0; b < g.size; b++) {
                            unsigned bit = offset + j * g.size + b;
                            value |= unsigned((data[bit / 8] >> (bit % 8)) & 1) << b;
                        }
                        if (!value)
                            continue;
                        unsigned code = v & 2 ? first + j : value;
                        if (g.page == 12) {
                            if ((v & 2) && usages)
                                code = j == up ? 0x6f : j == down ? 0x70 : 0;
                            if (code == 0x6f)
                                add(keys, LightUp);
                            if (code == 0x70)
                                add(keys, LightDown);
                            continue;
                        }
                        if (code > 0 && code < 4)
                            return false; // rollover: retain previous state
                        if (code >= 4 && code < 232)
                            add(keys, code);
                    }
                }
                offset += g.size * g.count;
            }
            break;
        }
        if ((tag & 12) == 0) {
            first = usages = 0;
            up = down = ~0u;
        }
    }
    if (hasKeyboard)
        *hasKeyboard = keyboard;
    return keyboard || consumer;
}

struct State {
    Keys held = {};
    bool caps = false;
    int repeat = 0;
    uint32_t due = 0;
    template <class Emit> void apply(const Keys& next, uint32_t now, Emit emit) {
        if (!has(next, repeat))
            repeat = 0;
        if (has(next, 57) && !has(held, 57))
            caps = !caps;
        if ((next[28] & 0x88) && !(held[28] & 0x88))
            emit(Key{227, next[28], caps, now});
        for (int c = 4; c <= LightDown; c++)
            if ((c < 224 || c >= LightUp) && has(next, c) && !has(held, c)) {
                emit(Key{uint8_t(c), next[28], caps, now});
                if (c != 57 && c != 41 && c != 43 && c != 40 && c != 88 && !((next[28] & 0x11) && c < 30)) {
                    repeat = c;
                    due = now + 480;
                }
            }
        held = next;
    }
    bool poll(uint32_t now, Key& key) {
        if (!repeat || int32_t(now - due) < 0)
            return false;
        due = now + 55;
        key = {uint8_t(repeat), held[28], caps, now, true};
        return true;
    }
};
bool start();
bool stop();
bool update();
bool connected();
bool read(Key&);
} // namespace Keyboard
} // namespace MonoMesh
