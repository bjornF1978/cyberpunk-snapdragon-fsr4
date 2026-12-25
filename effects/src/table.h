// npu-fsr4 effects: the effects that can run every other frame, the state they share, and the log.
#pragma once

namespace {

constexpr uint64_t kIntervalMs = 5000;
constexpr uint64_t kIniPollMs = 500;
constexpr double kMinMs = 0.05;
constexpr size_t kMaxLines = 30;
constexpr uint32_t kGapTicks = 4;
constexpr uint32_t kWarmupFrames = 4;

enum EffectIdx : size_t { kEffGi, kEffLocalSh, kEffClouds, kEffProbes, kEffWater, kEffRipples, kEffCas, kEffectCount };
constexpr uint32_t kHalfMask = (1u << kEffCas) - 1u;   // the half-rate effects; CAS, the game's sharpening, is off in every frame
constexpr uint32_t kCasBit = 1u << kEffCas;

struct EffectDef {
    const char* cls;        // the node: removed, or wrapped for the shader way; timed
    const char* shortName;
    const wchar_t* iniKey;  // 0 every frame, 1 every other
    float weightMs;         // full cost of a frame it runs in, until measured
    float frameShare;       // how much of its GPU time lands in the frame time (async work hides partly behind others)
    bool byNode;            // how it is left out: its whole node, else its shaders (main.cpp)
    bool singleInstance;    // runs once per frame: usable as a phase probe
};

// In the menu's order: kOpt in src\dll\mod.h.
constexpr std::array<EffectDef, kEffectCount> kEffects = {{
    {"CRenderNode_GlobalIllumination", "GI", L"opt_gi", 0.80f, 1.0f, true, true},
    {"CRenderNode_RenderLocalShadowMaps", "LocalSh", L"opt_local_shadows", 0.60f, 1.0f, true, false},
    // only their light: the clouds are drawn every frame, with the light of the frame before
    {"CRenderNode_RenderVolumetricCloudsLighting", "Clouds", L"opt_clouds", 0.30f, 1.0f, false, true},
    {"CRenderNode_ReflectionProbes", "Probes", L"opt_probes", 0.26f, 1.0f, true, true},
    {"CRenderNode_ComputeWaterFFT", "Water", L"opt_water", 2.20f, 0.25f, false, true},
    {"CRenderNode_ComputeWaterImpulse", "Ripples", L"opt_water_ripples", 1.00f, 0.25f, false, true},
    {"CRenderNode_ApplyContrastAdaptiveSharpening", "CAS", L"opt_cas", 0.0f, 1.0f, false, false},
}};

// Measured full cost per effect (ms, every frame), 0 = not measured yet. Written by the snapshot (game thread),
// read when the even/odd split is made. The cost of a frame the effect runs in (without the shader way's rest).
std::array<std::atomic<float>, kEffectCount> g_fullEst{};
// what a shader-way effect still costs on the frames it skips (its empty dispatches, the node's draws), learned
// from RG_GpuTiming's last-frame value when that was a skipped frame. By node nothing is left.
std::array<std::atomic<float>, kEffectCount> g_skipRest{};
constexpr float kDefaultSkipRest = 0.10f;

// the game's reflections, which its light step reads: how sure, and the colour
constexpr uint32_t kHashSsrOut0 = 0x8316ec92U, kHashSsrOut1 = 0xa482540dU;

// RenderElements group breakdown (timed via D3D12 DIRECT timestamp queries)
constexpr size_t kGrpCount = 8;
struct GroupDef {
    const char* name;
    const char* tag;
};
constexpr std::array<GroupDef, kGrpCount> kGroups = {{
    {"DepthPrepass",               "depth"},
    {"GBuffer_Solid",              "gbuf"},
    {"GBuffer_Discard",            "disc"},
    {"GBufferVelocity_Solid",      "vel"},
    {"GBufferVelocity_Discard",    "vdisc"},
    {"DeferredDecals",             "decal"},
    {"HologramDepth_and_Distortion","holo"},
    {"Transparents",               "trans"},
}};

constexpr uint32_t kTsRings = 16;
constexpr uint32_t kTsMaxPairs = 64;

RED4ext::v1::PluginHandle g_handle = nullptr;
const RED4ext::v1::Sdk* g_sdk = nullptr;
const rg_host* g_host = nullptr;
std::atomic<bool> g_loaded{false};
std::atomic<uint32_t> g_hostActive{0};
std::atomic<uint32_t> g_okMask{0};       // bit i: effect i can be left out: REDGraph gave a handle for its node, or took its shaders
std::atomic<uint32_t> g_activeMask{0};   // bit i: effect i skips now
std::atomic<uint32_t> g_oddMask{0};  // bit i = 1: runs on odd frames (skips even); 0: runs on even (skips odd)
std::atomic<uint32_t> g_pubPaused{0};
std::atomic<uint64_t> g_gpuFreq{0};

std::array<std::atomic<float>, kEffectCount> g_pubEma{};

// Shared control state (guarded by g_ctrlMtx)
std::mutex g_ctrlMtx;
uint32_t g_want = 0;   // bit i: effect i is chosen to skip
bool g_paused = false;

// REDGraph node_remove handles & snapshot counters
std::array<rg_handle, kEffectCount> g_rem{};
std::array<bool, kEffectCount> g_lastSkip{};
std::array<uint64_t, kEffectCount> g_sPrevRem{};
std::array<uint64_t, kEffectCount> g_sPrevRan{};

// npu-fsr4 settings.ini watcher
wchar_t g_iniPath[MAX_PATH]{};
FILETIME g_iniMtime{};
DWORD g_iniSize = 0;
bool g_iniValid = false;
uint64_t g_lastIniPoll = 0;

// RenderElements timestamp ring
std::mutex g_tsInitMtx;
std::atomic<bool> g_tsReady{false};
std::atomic<bool> g_tsFailed{false};
ID3D12QueryHeap* g_tsHeap = nullptr;
ID3D12Resource* g_tsReadback = nullptr;
const uint64_t* g_tsMapped = nullptr;
std::atomic<uint64_t> g_tsFrame{0};
std::array<std::atomic<uint32_t>, kTsRings> g_tsCount{};
uint8_t g_tsGroup[kTsRings][kTsMaxPairs]{};
uint8_t g_tsKind[kTsRings][kTsMaxPairs]{};   // in a burst, 0 full, 1 coarse; 2 neither
std::atomic<uint8_t> g_tsDone[kTsRings][kTsMaxPairs]{};
std::array<double, kGrpCount + 1> g_grpSum{};
uint64_t g_grpFrames = 0;
uint64_t g_grpCalls = 0;

thread_local uint8_t tls_grpStack[8]{};
thread_local uint32_t tls_grpDepth = 0;
struct TsPending {
    uint32_t slot;
    uint32_t pair;
    void* cl;
};
thread_local TsPending tls_tsStack[4]{};
thread_local uint32_t tls_tsDepth = 0;

void logInfo(const char* msg) {
    if (g_sdk && g_sdk->logger && g_handle) g_sdk->logger->Info(g_handle, msg);
}

void logWarn(const char* msg) {
    if (g_sdk && g_sdk->logger && g_handle) g_sdk->logger->Warn(g_handle, msg);
}

std::string formatMask(uint32_t mask) {
    if (!mask) return "none";
    std::string s;
    for (size_t i = 0; i < kEffectCount; ++i) {
        if (mask & (1u << i)) {
            if (!s.empty()) s.push_back('+');
            s += kEffects[i].shortName;
        }
    }
    return s;
}

// What running the effect every other frame takes off the frames it skips, as far as the frame time feels it (ms).
float effectWeight(size_t i) {
    const float measured = g_fullEst[i].load(std::memory_order_relaxed);
    float saving = measured > 0.0f ? measured : kEffects[i].weightMs;
    if (!kEffects[i].byNode) {
        const float rest = g_skipRest[i].load(std::memory_order_relaxed);
        saving -= rest > 0.0f ? rest : kDefaultSkipRest;
    }
    return std::max(saving, 0.0f) * kEffects[i].frameShare;
}

}  // namespace
