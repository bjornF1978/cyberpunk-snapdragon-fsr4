// When the puddles have nothing to do. While the player is inside, the floors under a ceiling are left as the game makes them,
// and while no ground under the open sky is in the picture either, nothing at all is done for water. No game types: tests.
#pragma once
#include <algorithm>
#include <cstdint>

struct WaterRest {
    float share = 1;       // how much of the water there is, 0..1: none in rooms the game keeps apart from the city, where its rain map is empty
    float inside = 0;      // 0 the player is outside .. 1 inside
    float awake = 1;       // 0 all of it rests .. 1

    // Once a picture. gameSays: 1 inside, 0 outside, -1 no answer; mapHas: how much of the rain map round the camera has anything in
    // it, less than 0 not known; open, of: the points of open ground among those looked at (puddles.hlsl's look()), counted since the start.
    void picture(uint64_t now, int gameSays, float mapHas, uint32_t open, uint32_t of) {
        const float seconds = last_ ? std::min(static_cast<float>(now - last_) / 1000.0f, 0.2f) : 0.0f;
        last_ = now;
        const auto towards = [](float& v, bool up, float step) { v = std::clamp(v + (up ? step : -step), 0.0f, 1.0f); };
        dry_ = mapHas >= 0 && mapHas < (dry_ ? 0.03f : 0.015f);
        towards(share, !dry_, seconds);
        towards(inside, gameSays == 1 || (gameSays < 0 && dry_), seconds);
        if (inside < 1 || (of != of_ && static_cast<float>(open - open_) > kLeast * static_cast<float>(of - of_))) seen_ = now;
        open_ = open;
        of_ = of;
        towards(awake, now - seen_ < 1000 && !(inside >= 1 && share <= 0), seconds * 3);
    }
    bool looks() const { return inside >= 1 && share > 0; }     // is look() needed?

private:
    static constexpr float kLeast = 0.001f;              // of the picture
    uint64_t last_ = 0, seen_ = 0;
    uint32_t open_ = 0, of_ = 0;
    bool dry_ = false;
};
