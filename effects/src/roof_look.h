// The map the game draws from above for its rain, copied back to the processor: how high the highest thing is at each place,
// 64 x 64 m round the camera (pools.hlsl's roof() makes it). It is asked about ceilings that no ray meets. No game types: tests.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

struct RoofLook {
    static constexpr int kSize = 256, kHeader = 16;      // words
    static constexpr float kCell = 0.25f, kNothing = -9000.0f;
    std::vector<uint32_t> words;                         // as the card wrote it: the header, then the heights
    void take(const uint32_t* from) { words.assign(from, from + kHeader + kSize * kSize); }
    // 0 the map does not reach here, 1 nothing is drawn here, 2 the highest thing is at this height
    int at(float x, float y, float* top) const {
        if (words.empty() || words[3] == 0) return 0;
        float from[2];
        std::memcpy(from, words.data(), sizeof from);
        const float cx = (x - from[0]) / kCell, cy = (y - from[1]) / kCell;
        if (!(cx >= 1 && cy >= 1 && cx < kSize - 1 && cy < kSize - 1)) return 0;
        const auto wrap = [](float v) { return static_cast<size_t>(static_cast<int>(std::floor(v / kCell)) & (kSize - 1)); };
        float h;
        std::memcpy(&h, &words[kHeader + wrap(y) * kSize + wrap(x)], sizeof h);
        if (!(std::abs(h) < -kNothing - 1)) return 1;
        *top = words[8] > words[9] ? h : -h;             // which way up its heights are, as counted round the player
        return 2;
    }
};

enum class Above { notKnown, notHigh, high };
// is the highest thing over this place between least and most metres above its ground? Nine points a metre apart, so that a
// cable, a sign or a lamp is no roof.
inline Above whatIsAbove(const RoofLook& map, float x, float y, float ground, float least, float most) {
    int high = 0;
    float top = 0;
    if (map.at(x, y, &top) == 0) return Above::notKnown;
    for (int k = 0; k < 9; ++k)
        if (map.at(x + static_cast<float>(k % 3 - 1), y + static_cast<float>(k / 3 - 1), &top) == 2 && top - ground >= least && top - ground <= most) ++high;
    return high >= 5 ? Above::high : Above::notHigh;
}
