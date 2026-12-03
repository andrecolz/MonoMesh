#pragma once

#include <stdint.h>

namespace MonoMesh {

enum class RadioRegion : uint8_t { Unknown = 0, Eu868, Us915, Eu433, Jp920, Anz915, Br902, Ph915, Kr };

enum class ModemPreset {
    LongFast = 0,
    LongModerate = 1,
    LongSlow = 2,
    MediumSlow = 3,
    MediumFast = 4,
    ShortFast = 5,
    ShortSlow = 6
};

struct RadioBand {
    RadioRegion region;
    const char* name;
    int startKHz;
    int endKHz;
    int legacyKHz;
    uint8_t dutyCyclePct;
    int8_t maxPowerDbm;
};

// Band edges for the regions offered on the device. legacyKHz is the centre
// frequency used by the old Region selector and is also used to seed a slot.
constexpr RadioBand RADIO_BANDS[] = {
    {RadioRegion::Eu868, "EU_868",   869400, 869650, 869525, 10, 22},
    {RadioRegion::Us915, "US_915",   902000, 928000, 906875, 100, 22},
    {RadioRegion::Jp920, "JP_920",   920500, 923500, 920800, 100, 13},
    {RadioRegion::Anz915, "ANZ_915", 915000, 928000, 915000, 100, 22},
    {RadioRegion::Br902, "BR_902",   902000, 907500, 906875, 100, 22},
    {RadioRegion::Ph915, "PH_915",   915000, 918000, 915125, 100, 22},
    {RadioRegion::Kr, "KR",          920000, 923000, 920125, 100, 22},
};

constexpr int RADIO_BAND_COUNT = sizeof(RADIO_BANDS) / sizeof(RADIO_BANDS[0]);

inline const RadioBand* radioBand(RadioRegion region) {
    for (const auto& band : RADIO_BANDS) {
        if (band.region == region) return &band;
    }
    return nullptr;
}

inline RadioRegion legacyRadioRegion(float frequency) {
    for (const auto& band : RADIO_BANDS) {
        const float delta = frequency - band.legacyKHz / 1000.0f;
        if (delta > -0.05f && delta < 0.05f) return band.region;
    }
    // The European bands have no overlap with the other profiles. An arbitrary
    // old 915 MHz-band centre alone cannot identify its region.
    for (const auto& band : RADIO_BANDS) {
        if (band.dutyCyclePct < 100 &&
            frequency >= band.startKHz / 1000.0f && frequency <= band.endKHz / 1000.0f) {
            return band.region;
        }
    }
    return RadioRegion::Unknown;
}

struct ModemParameters {
    int bandwidthKHz;
    uint8_t spreadingFactor;
    uint8_t codingRate;
};

inline ModemParameters modemParameters(ModemPreset preset) {
    switch (preset) {
        case ModemPreset::LongModerate: return {125, 11, 8};
        case ModemPreset::LongSlow:     return {125, 12, 8};
        case ModemPreset::MediumSlow:   return {250, 10, 5};
        case ModemPreset::MediumFast:   return {250,  9, 5};
        case ModemPreset::ShortFast:    return {250,  7, 5};
        case ModemPreset::ShortSlow:    return {125,  8, 5};
        default:                        return {250, 11, 5};
    }
}

inline uint16_t frequencySlotCount(RadioRegion region, ModemPreset preset) {
    const RadioBand* band = radioBand(region);
    if (!band) return 0;
    const int end = band->endKHz < 923000 ? band->endKHz : 923000;
    return (end - band->startKHz) / modemParameters(preset).bandwidthKHz;
}

// Slots shown to users are 1-based. The first is centred half a bandwidth
// from the lower band edge, as in Meshtastic for these zero-spacing bands.
inline float frequencyForSlot(RadioRegion region, ModemPreset preset, uint16_t slot) {
    const RadioBand* band = radioBand(region);
    if (!band || slot == 0 || slot > frequencySlotCount(region, preset)) return 0;
    if (band->startKHz + (slot - 1) * modemParameters(preset).bandwidthKHz < 868000) return 0;
    const int bandwidth = modemParameters(preset).bandwidthKHz;
    return (2 * band->startKHz + (2 * slot - 1) * bandwidth) / 2000.0f;
}

inline uint16_t nearestFrequencySlot(RadioRegion region, ModemPreset preset, float frequency) {
    const RadioBand* band = radioBand(region);
    if (!band) return 0;
    const int count = frequencySlotCount(region, preset);
    const int slot = 1 + (int)((frequency * 1000.0f - band->startKHz) / modemParameters(preset).bandwidthKHz);
    if (slot < 1) return 1;
    return slot > count ? count : slot;
}

} // namespace MonoMesh
