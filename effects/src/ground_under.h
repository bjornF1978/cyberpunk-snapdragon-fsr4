// The ground under the player. In the benchmark (and in a jump) what the game calls the player flies along
// with the camera, up to 6 m above the street: with that as the ground's height the water outside came and went. No game types: tests.
#pragma once
#include <cmath>
#include <cstdint>

constexpr float kUnderFeet = 12.0f;                      // metres: how far down the ground is looked for
struct GroundUnder {
    float z = -1e9f;                                     // the ground
    uint64_t other = 0;                                  // since when something higher than it has been under the player, 0 not
};
// body: the player's own height; hit: what a ray down from it found (found false: nothing). Returns the ground's height.
inline float groundUnder(GroundUnder& g, float body, bool found, float hit, uint64_t now) {
    const bool lastFits = g.z > body - kUnderFeet && g.z < body + 1.0f;
    if (!found) {                                        // over a gap: what was, if it can still be right
        if (!lastFits) g.z = body;
        return g.z;
    }
    const bool flies = body - hit > 0.6f;
    if (!flies) { g.z = hit; g.other = 0; return g.z; }
    if (lastFits && hit > g.z + 1.0f) {                  // flying over a roof or a sign: the street is still the ground, for a second
        if (!g.other) g.other = now;
        if (now - g.other < 1000) return g.z;
    }
    g.other = 0;
    g.z = hit;
    return g.z;
}

// a new answer about a place that differs from what is known (another height, outside or not) counts only when the next look
// says the same: a ray that met something on its way took the water there away, until the place was asked again.
struct SecondLook {
    float height = 0;
    bool shut = false, waits = false;
};
inline bool believe(SecondLook& s, bool knownBefore, float oldHeight, bool oldShut, float height, bool shut) {
    if (!knownBefore || (std::abs(height - oldHeight) < 0.3f && shut == oldShut)) { s.waits = false; return true; }
    if (s.waits && std::abs(height - s.height) < 0.3f && shut == s.shut) { s.waits = false; return true; }
    s = {height, shut, true};
    return false;
}
