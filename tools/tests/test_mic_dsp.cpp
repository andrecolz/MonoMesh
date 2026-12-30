// c++ -std=c++11 -O2 tools/tests/test_mic_dsp.cpp -o /tmp/test_mic && /tmp/test_mic
#include "../../src/mic_dsp.h"
#include <cassert>
#include <cstdio>
#include <random>
#include <vector>

using MonoMesh::MicDsp;
using Audio = std::vector<int16_t>;

static Audio record(Audio input, size_t chunk) {
    Audio result;
    MicDsp dsp;
    int16_t tail[MicDsp::FRAME];
    for (size_t i = 0; i < input.size(); i += chunk) {
        auto block = input.data() + i;
        const size_t written = dsp.process(block, std::min(chunk, input.size() - i));
        result.insert(result.end(), block, block + written);
    }
    const size_t written = dsp.finish(tail);
    result.insert(result.end(), tail, tail + written);
    assert(result.size() == input.size());
    assert(dsp.finish(tail) == 0);
    if (!result.empty()) assert(result.front() == 0 && result.back() == 0);
    for (auto sample : result) assert(std::abs(int(sample)) <= 29000);
    return result;
}

static double gainDb(unsigned frequency) {
    Audio tone(MicDsp::SAMPLE_RATE);
    for (size_t i = 0; i < tone.size(); ++i)
        tone[i] = std::lround(2000 * std::sin(6.28318530718 * frequency * i / tone.size()));
    const auto out = record(tone, 1024);
    double inPower = 0, outPower = 0;
    for (size_t i = tone.size() / 4; i < tone.size() * 3 / 4; ++i) {
        inPower += tone[i] * tone[i];
        outPower += out[i] * out[i];
    }
    const auto gain = 10 * std::log10(outPower / inPower);
    std::printf("%u Hz: %+.2f dB\n", frequency, gain);
    return gain;
}

int main() {
    assert(record({}, 512).empty());
    assert(record(Audio(512), 512) == Audio(512));
    const auto dc = record(Audio(2048, 32000), 512);
    for (size_t i = 1024; i < dc.size(); ++i) assert(dc[i] == 0);
    assert(gainDb(10) < -7);
    assert(gainDb(150) > 5.5);
    assert(std::abs(gainDb(1000) - 6.02) < 0.05);
    assert(std::abs(gainDb(7000) - 6.02) < 0.05);

    Audio burst(2048);
    burst[1023] = 32767;
    burst[1024] = -32768;
    const auto limited = record(burst, 512);
    assert(limited[1023] > 28000 && limited[1024] < -28000);
    std::mt19937 rng(31);
    Audio random(512 * 127);
    for (auto& sample : random) sample = int(rng() % 65536) - 32768;
    assert(record(random, MicDsp::FRAME) == record(random, 1024));
}
