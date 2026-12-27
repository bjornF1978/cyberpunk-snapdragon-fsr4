// npu-fsr4 effects: graphics effects for Cyberpunk 2077, a RED4ext plugin that works through REDGraph (no hooks of its own in
// Direct3D). npu-fsr4's menu chooses them; its settings file (bin\x64\npu-fsr4\settings.ini) is read here too.
//
// What it does, and where:
//   table.h, skipping.h, control.h   effects of the game that run every other frame, half of them in even frames and half in odd
//   timing.h                         what everything takes on the graphics card, and coarse shading of the G-buffer's draws
//   coarse.h                         where the picture may be shaded coarsely without it showing (shaders\vrs_map, light_map)
//   water.h, water_passes.h          puddles outside, sharp reflections in them, glossier floors (shaders\pools, puddles)
//   water_rest.h                     when no water can be seen from inside, so that nothing is done for it
//   people.h                         where the people are, for coarse shading and npu-fsr4's scene colour (shaders\people)
//   capture.h                        the game's own buffers as files, for the photo key
//   hooks.h                          everything is connected to REDGraph
//   report.h                         figures for the log (red4ext\logs\npu-fsr4-effects-*.log) and the menu
//   game_thread.h                    what is asked of the game's scripts: weather, the player's place, roofs, the ground
//
// Two ways to leave out a node's work on the graphics card in a frame, each effect has the one that suits it (table.h):
//   by node    REDGraph's node_remove, which leaves nothing of it. It has only 4 handles.
//   by shader  each compute shader the node binds (game_shaders.h) is swapped for an empty one (shaders\empty.hlsl) on the
//              frames to skip. No limit, but only compute work is left out: the node's draws still run.
// Volumetric fog is never skipped: by node the game crashes, by shader it looks wrong. Nor are the reflections (SSR), which
// leave short coloured lines on faces, or ambient occlusion, particle light and sun shadows, which lag visibly and save less
// than 1 ms together.
// The game's sharpening (CAS) is not half-rate but off in every frame: its input is copied to where its output would be.
#include <windows.h>
#include <d3d12.h>

#include <RED4ext/RED4ext.hpp>
#include <RED4ext/Api/ApiVersion.hpp>
#include <RED4ext/Api/v1/EMainReason.hpp>
#include <RED4ext/Api/v1/GameState.hpp>
#include <RED4ext/Api/v1/GameStates.hpp>
#include <RED4ext/Api/v1/PluginHandle.hpp>
#include <RED4ext/Api/v1/PluginInfo.hpp>
#include <RED4ext/Api/v1/Runtime.hpp>
#include <RED4ext/Api/v1/Sdk.hpp>
#include <RED4ext/Api/v1/SemVer.hpp>
#include <RED4ext/Api/v1/Version.hpp>
#include <RED4ext/CString.hpp>
#include <RED4ext/GameStates.hpp>
#include <RED4ext/RTTISystem.hpp>
#include <RED4ext/Scripting/Functions.hpp>
#include <RED4ext/Scripting/Natives/ScriptGameInstance.hpp>
#include <RED4ext/Scripting/Natives/physicsTraceResult.hpp>
#include <RED4ext/Scripting/Stack.hpp>

#include <rg_host.h>

#include "../../src/common/effects_api.h"
#include "../../src/common/version.h"
#include "empty_nothing.h"
#include "empty_sharpening.h"
#include "puddles_cs.h"
#include "ground_under.h"
#include "roof_look.h"
#include "water_rest.h"
#include "pool_roof.h"
#include "pool_field.h"
#include "pool_mask.h"
#include "pool_vs.h"
#include "pool_ps.h"
#include "pud_look.h"
#include "pud_floorTrace.h"
#include "pud_floorBlend.h"
#include "people_down.h"
#include "people_blur.h"
#include "people_person.h"
#include "light_bright.h"
#include "light_main.h"
#include "vrs_map_cs.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "table.h"
#include "game_shaders.h"
#include "skipping.h"
#include "control.h"
#include "timing.h"
#include "gpu_tools.h"
#include "water.h"
#include "capture.h"
#include "people.h"
#include "water_passes.h"
#include "coarse.h"
#include "hooks.h"
#include "report.h"
#include "game_thread.h"

// What libxess.dll calls: src\common\effects_api.h.
#define EFFECTS_API extern "C" __declspec(dllexport)

// everyOther: bit i, in kEffects' order: effect i runs every other frame. paused: all of them run in every frame.
EFFECTS_API void Apply(uint32_t everyOther, uint32_t paused) {
    if (!g_loaded.load(std::memory_order_acquire)) return;
    everyOther &= (1u << kEffectCount) - 1u;
    std::lock_guard<std::mutex> lock(g_ctrlMtx);
    const bool changed = everyOther != g_want || (paused != 0) != g_paused;
    g_want = everyOther;
    g_paused = paused != 0;
    recomputeEnabledLocked();
    if (changed) logControlLocked("menu");
}

// The game said the camera cut. Everything runs full for `frames` frames, so no
// effect shows what it made before the cut. Called from npu-fsr4's render thread.
EFFECTS_API void Hold(uint32_t frames) {
    if (!g_loaded.load(std::memory_order_acquire) || frames == 0) return;
    frames = std::min<uint32_t>(frames, 600u);
    uint32_t cur = g_holdReq.load(std::memory_order_relaxed);
    while (cur < frames && !g_holdReq.compare_exchange_weak(cur, frames, std::memory_order_acq_rel)) {}
    g_cuts.fetch_add(1, std::memory_order_relaxed);
}

// npu-fsr4's photo key asks for the game's buffers (capture.h). 1 = asked, 0 = one is still being saved or no capture.
EFFECTS_API uint32_t Capture() {
    if (!g_aoCapViews.load(std::memory_order_acquire)) return 0;
    for (CapPoint* cp : g_capPoints) if (cp->state.load(std::memory_order_acquire) != 0) return 0;
    {
        std::lock_guard<std::mutex> lock(g_capDirMtx);
        g_capDir = capFolder();
    }
    for (CapPoint* cp : g_capPoints) if (cp->wrap > 0) cp->state.store(1, std::memory_order_release);
    logInfo("Capture asked (the photo key).");
    return 1;
}

// where the people are, for npu-fsr4's scene colour: an ID3D12Resource (R8G8, half the picture: x skin and hair, y the
// whole person) with a reference the caller releases, ready to be read by compute shaders and to be left so. Null: none now.
EFFECTS_API void* PeopleMask() {
    if (!g_loaded.load(std::memory_order_acquire) || !g_people.load(std::memory_order_acquire)) return nullptr;
    std::lock_guard<std::mutex> lock(g_ppl.mtx);
    if (!g_ppl.out.res || GetTickCount64() - g_ppl.tick.load(std::memory_order_acquire) > 250) return nullptr;
    g_ppl.out.res->AddRef();
    g_ppl.taken.fetch_add(1, std::memory_order_relaxed);
    return g_ppl.out.res;
}

// the way the camera looks in the picture being drawn now, and the game's last ticks, oldest first (count: room for
// how many, then how many came). For npu-fsr4 when XeSS is asked for the picture. 1: known.
EFFECTS_API uint32_t Camera(float* forward, GameTick* ticks, uint32_t* count, uint32_t tickSize) {
    if (!forward || !ticks || !count || tickSize != sizeof(GameTick) || !g_loaded.load(std::memory_order_acquire) || !g_host) return 0;
    float cb[48] = {};
    uint32_t size = 0;
    if (!g_host->engine_block(RG_ENGINE_CB12, cb, sizeof cb, &size) || size < sizeof cb) return 0;
    float axes[12];
    cameraAxes(cb, axes);
    std::memcpy(forward, axes + 8, 3 * sizeof(float));
    if (std::abs(axes[8] * axes[8] + axes[9] * axes[9] + axes[10] * axes[10] - 1.0f) > 0.02f) return 0;
    std::lock_guard<std::mutex> lock(g_tickMtx);
    const uint32_t n = std::min({*count, g_tickCount, static_cast<uint32_t>(kTicks)});
    for (uint32_t i = 0; i < n; ++i) ticks[i] = g_ticks[(g_tickCount - n + i) % kTicks];
    *count = n;
    return 1;
}

EFFECTS_API void SetGpuFrequency(uint64_t freq) {
    if (freq == 0) return;
    const uint64_t prev = g_gpuFreq.exchange(freq, std::memory_order_relaxed);
    if (prev != freq && g_loaded.load(std::memory_order_acquire)) {
        char buf[128];
        std::snprintf(buf, sizeof buf, "GPU timestamp frequency set: %llu Hz",
                      static_cast<unsigned long long>(freq));
        logInfo(buf);
    }
}

EFFECTS_API uint32_t GetCoarseParts(effects::CoarseParts* out) {
    if (!out || !g_loaded.load(std::memory_order_acquire)) return 0;
    const auto part = [](size_t i) { return g_pubPart[i].load(std::memory_order_relaxed); };
    *out = {part(kPartSurfaces), part(kPartMoving), part(kPartDecals), part(kPartLight),
            g_pubLightMap.load(std::memory_order_relaxed), g_pubNearMap.load(std::memory_order_relaxed)};
    return 1;
}

EFFECTS_API uint32_t GetWaterParts(effects::WaterParts* out) {
    if (!out || !g_loaded.load(std::memory_order_acquire)) return 0;
    *out = {g_pubPudMs.load(std::memory_order_relaxed), g_pubFloorMs.load(std::memory_order_relaxed)};
    return 1;
}

EFFECTS_API void GetStatus(effects::Status* out) {
    if (!out || out->size != sizeof(effects::Status) || out->version != effects::kStatusVersion) return;
    effects::Status s;
    if (g_loaded.load(std::memory_order_acquire) && g_hostActive.load(std::memory_order_acquire)) {
        s.active = 1;
        s.paused = g_pubPaused.load(std::memory_order_acquire);
        s.ready = g_okMask.load(std::memory_order_acquire);
        s.coarse = g_coarseCan.load(std::memory_order_acquire) != 0;     // not asked yet: hope for the best
        for (size_t i = 0; i < kEffectCount; ++i) s.cost[i] = g_pubEma[i].load(std::memory_order_relaxed);
        s.coarseSaves = g_pubCoarseNet.load(std::memory_order_relaxed);
        s.coarseMeasured = g_pubCoarseBursts.load(std::memory_order_relaxed);
    }
    *out = s;
}
static_assert(std::size(effects::Status{}.cost) == kEffectCount);

BOOL APIENTRY DllMain(HMODULE mod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(mod);
    return TRUE;
}

RED4EXT_C_EXPORT bool RED4EXT_CALL Main(RED4ext::v1::PluginHandle handle, RED4ext::v1::EMainReason reason,
                                        const RED4ext::v1::Sdk* sdk) {
    if (reason == RED4ext::v1::EMainReason::Load) {
        g_handle = handle;
        g_sdk = sdk;
        LARGE_INTEGER freq{};
        if (QueryPerformanceFrequency(&freq)) g_qpcFreq = freq.QuadPart;
        initIniPath();
        pollSettingsIni(true);
        g_loaded.store(true, std::memory_order_release);
        if (rg_host_when_ready(&initHost, nullptr) < 0) {
            logWarn("REDGraph host not found: the effects are off.");
        }
        RED4ext::v1::GameState state{};
        state.OnUpdate = &onUpdate;
        if (!sdk->gameStates->Add(handle, RED4ext::EGameStateType::Running, &state)) {
            g_loaded.store(false, std::memory_order_release);
            logWarn("Failed to register Running game state.");
            return false;
        }
        logInfo((std::string("npu-fsr4 effects ") + kVersion + " loaded.").c_str());
    } else if (reason == RED4ext::v1::EMainReason::Unload) {
        g_loaded.store(false, std::memory_order_release);
        g_hostActive.store(0u, std::memory_order_release);
        restoreAllNodes();
        logInfo("Unloaded.");
    }
    return true;
}

RED4EXT_C_EXPORT void RED4EXT_CALL Query(RED4ext::v1::PluginInfo* info) {
    info->name = L"npu-fsr4-effects";
    info->author = L"npu-fsr4";
    info->version = RED4EXT_V1_SEMVER(kVersionMajor, kVersionMinor, kVersionPatch);
    info->runtime = RED4EXT_V1_FILEVER(3, 0, 88, 65183);
    info->sdk = RED4EXT_V1_SDK_VERSION_CURRENT;
}

RED4EXT_C_EXPORT uint32_t RED4EXT_CALL Supports() { return RED4EXT_API_VERSION_1; }
