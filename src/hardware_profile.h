#pragma once
#include <stddef.h>
#include <stdint.h>

#if !defined(MONOMESH_HAS_LORA) || !defined(MONOMESH_HAS_NFC)
#error "Select a PaperMono profile in platformio.ini"
#endif

namespace MonoMesh {
namespace HardwareProfile {
constexpr bool hasLoRa = MONOMESH_HAS_LORA;
constexpr bool hasNfc = MONOMESH_HAS_NFC;

// View IDs are persisted on SD. Never renumber them to compact the drawer.
enum ViewId : int { Chat = 0, Nodes, Map, Settings, Alarm, Calc, Mic, Adsb, Notes, ViewCount };
struct AppEntry {
    const char* label;
    int viewIndex;
};
constexpr AppEntry apps[] = {
#if MONOMESH_HAS_LORA
    {"CHAT", Chat}, {"NODES", Nodes},
#endif
    {"MAP", Map}, {"SETTINGS", Settings}, {"ALARM", Alarm}, {"CALC", Calc}, {"MIC", Mic},
#if MONOMESH_HAS_LORA
    {"ADS-B", Adsb},
#endif
    {"NOTE", Notes}
};
constexpr size_t appCount = sizeof(apps) / sizeof(apps[0]);
#if MONOMESH_HAS_LORA
constexpr int defaultNav[] = {Chat, Nodes, Map, Settings};
#else
constexpr int defaultNav[] = {Notes, Map, Alarm, Settings};
#endif
constexpr size_t navCount = sizeof(defaultNav) / sizeof(defaultNav[0]);

inline bool validHistory(const int (&order)[navCount]) {
    bool seen[ViewCount] = {};
    for (int id : order) {
        if (id < 0 || id >= ViewCount || seen[id]) return false;
        bool available = false;
        for (const auto& app : apps) if (app.viewIndex == id) available = true;
        if (!available) return false;
        seen[id] = true;
    }
    return true;
}

constexpr uint8_t powerAction(uint8_t requested) {
    return requested <= (hasLoRa ? 3 : 2) ? requested : 1;
}
} // namespace HardwareProfile
} // namespace MonoMesh
