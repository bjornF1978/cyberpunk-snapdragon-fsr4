// npu-fsr4 effects: how an effect's work is left out of a frame: its node removed, or its shaders replaced. The game goes on
// with what the effect made the last time.
#pragma once

namespace {

// Frame stagger & loading-screen gap state (game thread only, except the atomics)
uint64_t g_frameTick = 0;
std::atomic<uint64_t> g_tickNow{0};        // g_frameTick for the render threads
std::atomic<bool> g_staggerLive{false};    // not in a gap or the warmup: effects may skip
uint64_t g_lastSceneTot = 0;
uint32_t g_staleTicks = 0;
bool g_inGap = true;
uint32_t g_warmup = kWarmupFrames;
// npu-fsr4 tells camera cuts (Hold, from its render thread); the game thread then runs the
// half-rate effects full for that many frames. Unlike the warmup after a loading screen, CAS stays off: the game's
// sharpening must not come and go with every cut.
std::atomic<uint32_t> g_holdReq{0};
uint32_t g_holdLeft = 0;                   // frames still to run full (game thread)
std::atomic<bool> g_holding{false};        // g_holdLeft > 0, for the render threads
std::atomic<uint32_t> g_cuts{0};           // cuts told since the last snapshot
uint64_t g_fullFrames = 0;                 // frames run full in a warmup or hold since the last snapshot (game thread)

// Should effect i skip its work in the frame whose counter is `tick`? CAS: always.
bool skipAt(size_t i, uint64_t tick) {
    const uint32_t act = g_activeMask.load(std::memory_order_acquire);
    if (!(act & (1u << i))) return false;
    if (i == kEffCas) return true;
    if (g_holding.load(std::memory_order_acquire)) return false;   // after a camera cut
    const bool odd = (tick & 1ULL) != 0;
    const bool runsOdd = (g_oddMask.load(std::memory_order_acquire) & (1u << i)) != 0;
    return runsOdd ? !odd : odd;
}

// Phase: the removals are latched on the game thread, the patch effects decide on the render threads, where
// g_tickNow may already be one frame on. Wraps after the nodes compare what was removed with what
// skipAt(g_tickNow) says there; when they disagree more often than not, the patch effects use the other parity.
std::atomic<uint64_t> g_phaseAgree{0};
std::atomic<uint64_t> g_phaseDisagree{0};
std::atomic<uint32_t> g_phaseFlip{0};

struct PhaseProbe {
    size_t idx = 0;
    std::atomic<uint64_t> prevRem{0};
    std::atomic<uint64_t> prevRan{0};
};
std::array<PhaseProbe, kEffectCount> g_probe{};

uint32_t onPhaseAfter(void* user, const rg_node_info*) {
    auto* p = static_cast<PhaseProbe*>(user);
    if (!p || !g_host || g_rem[p->idx] <= 0) return 0;
    rg_remove_stats st{};
    g_host->node_remove_stats(g_rem[p->idx], &st);
    const uint64_t dRem = st.removed - p->prevRem.exchange(st.removed, std::memory_order_acq_rel);
    const uint64_t dRan = st.ran - p->prevRan.exchange(st.ran, std::memory_order_acq_rel);
    if (!g_staggerLive.load(std::memory_order_acquire) || (dRem == 0) == (dRan == 0)) return 0;
    if (!(g_activeMask.load(std::memory_order_acquire) & (1u << p->idx))) return 0;
    const bool removed = dRem != 0;
    const bool expect = skipAt(p->idx, g_tickNow.load(std::memory_order_acquire));
    (removed == expect ? g_phaseAgree : g_phaseDisagree).fetch_add(1, std::memory_order_relaxed);
    return 0;
}

// The shader way: every compute shader of the node with its variant (do-nothing, or CAS's copy), selected in a before-wrap
// of the node.
struct PatchEffect {
    size_t idx = 0;
    std::vector<rg_handle> patches;
    rg_handle wrap = 0;
    std::atomic<int32_t> selected{-1};
    std::atomic<uint64_t> skipped{0};
    std::atomic<uint64_t> ran{0};
    uint64_t snapSkipped = 0;
    uint64_t snapRan = 0;
    uint64_t snapSwaps = 0;
    uint64_t snapHits = 0;

    void select(int32_t v) {
        if (selected.exchange(v, std::memory_order_acq_rel) == v) return;
        for (rg_handle p : patches) g_host->patch_select(p, v);
    }
};
std::array<PatchEffect, kEffectCount> g_patch{};

uint32_t onPatchBefore(void* user, const rg_node_info*) {
    auto* e = static_cast<PatchEffect*>(user);
    if (!e || !g_host) return 0;
    const bool skip = g_staggerLive.load(std::memory_order_acquire) &&
                      skipAt(e->idx, g_tickNow.load(std::memory_order_acquire) ^ g_phaseFlip.load(std::memory_order_acquire));
    e->select(skip ? 0 : -1);
    (skip ? e->skipped : e->ran).fetch_add(1, std::memory_order_relaxed);
    return 0;
}

void restorePatches() {
    for (size_t i = 0; i < kEffectCount; ++i) {
        if (!g_patch[i].patches.empty()) g_patch[i].select(-1);
    }
}

}  // namespace
