// What libxess.dll and the graphics effects (npu-fsr4-effects.dll, a RED4ext plugin) tell each other. They come in packages of
// their own: either works without the other, and the menu says so when the effects are not installed.
#pragma once
#include <cstdint>

namespace effects {
constexpr wchar_t kFile[] = L"npu-fsr4-effects.dll";
constexpr uint32_t kEffects = 7;     // in the order of kOpt in src\dll\mod.h and kEffects in effects\src\table.h
constexpr uint32_t kStatusVersion = 6;

struct Status {
	uint32_t size = sizeof(Status), version = kStatusVersion;     // set by the caller
	uint32_t active = 0;         // REDGraph has connected the effects
	uint32_t paused = 0;         // by a key, to compare
	uint32_t ready = 0;          // bit i: effect i can run every other picture
	uint32_t coarse = 1;         // 0: this graphics card cannot shade coarsely
	float cost[kEffects]{};      // ms on the card, for each effect
	float coarseSaves = 0;       // what coarse shading saves, all in all, ms
	float coarseMeasured = 0;    // from how many measured parts, 0 not measured yet
};
static_assert(sizeof(Status) == 60);

struct CoarseParts { float surfaces = 0, moving = 0, decals = 0, light = 0, lightMap = 0, nearMap = 0; };     // ms saved, and what the two maps cost
struct WaterParts { float puddles = 0, floors = 0; };                                                                   // ms

// where the camera looked in one of the game's ticks
struct GameTick {
	int64_t at;                  // QueryPerformanceCounter
	float forward[3];
	uint32_t number;             // counted from 1
};
static_assert(sizeof(GameTick) == 24);

// The functions of npu-fsr4-effects.dll:
using GetStatus = void(Status *);
using Apply = void(uint32_t everyOther, uint32_t paused);    // bit i: effect i runs every other picture
using Hold = void(uint32_t pictures);                        // the camera cut: everything in full for so many pictures
using Capture = uint32_t();                                  // the photo key: the game's own buffers of the next picture as files. 0: not now
// an ID3D12Resource the caller releases (R8G8, half the picture: x skin and hair, y the whole person), or null
using PeopleMask = void *();
// of the picture being drawn, and the last ticks, oldest first
using Camera = uint32_t(float *forward, GameTick *ticks, uint32_t *count, uint32_t tickSize);
using SetGpuFrequency = void(uint64_t);
using GetCoarseParts = uint32_t(CoarseParts *);
using GetWaterParts = uint32_t(WaterParts *);
}
