// npu-fsr4 effects: which effects run in which frame, and the settings that decide it.
#pragma once

namespace {

uint8_t hexNibble(char c) {
    return static_cast<uint8_t>(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
}

// Even/odd frame time accumulator (game thread only)
int64_t g_qpcFreq = 0;
int64_t g_prevQpc = 0;
double g_evenSum = 0.0;
double g_oddSum = 0.0;
uint64_t g_evenCnt = 0;
uint64_t g_oddCnt = 0;

// Snapshot state
uint64_t g_lastTick = 0;
uint64_t g_prevRead = 0;
uint32_t g_snap = 0;
bool g_warnedMissing = false;
bool g_loggedReady = false;
bool g_disabled = false;
bool g_loggedKinds = false;
RED4ext::CBaseFunction* g_fnGpuTiming = nullptr;
std::unordered_map<std::string, uint64_t> g_prevFrames;

void setRemove(size_t idx, bool want) {
    const rg_handle h = g_rem[idx];
    if (h <= 0 || !g_host || want == g_lastSkip[idx]) return;
    g_host->node_remove_set(h, want ? 1u : 0u);
    g_lastSkip[idx] = want;
}

void restoreAllNodes() {
    for (size_t i = 0; i < kEffectCount; ++i) setRemove(i, false);
    restorePatches();
}

// Splits the active effects between even and odd frames: every split is tried (6 effects = 64) and the one
// where both frames skip about the same GPU time wins; on a tie, the one that moves the fewest effects from the
// split in force, so a change does not reshuffle the others.
uint32_t splitEvenOdd(uint32_t active, uint32_t before, float* evenOut, float* oddOut) {
    std::array<size_t, kEffectCount> idx{};
    std::array<float, kEffectCount> w{};
    size_t n = 0;
    for (size_t i = 0; i < kEffectCount; ++i) {
        if (active & (1u << i)) {
            idx[n] = i;
            w[n] = effectWeight(i);
            ++n;
        }
    }
    uint32_t best = 0;
    float bestDiff = 1e9f;
    int bestMoves = 99;
    float bestEven = 0.0f, bestOdd = 0.0f;
    for (uint32_t pick = 0; pick < (1u << n); ++pick) {
        float even = 0.0f, odd = 0.0f;
        uint32_t mask = 0;
        for (size_t k = 0; k < n; ++k) {
            if (pick & (1u << k)) {
                odd += w[k];
                mask |= 1u << idx[k];
            } else {
                even += w[k];
            }
        }
        const float diff = even > odd ? even - odd : odd - even;
        int moves = 0;
        for (size_t k = 0; k < n; ++k) moves += ((mask ^ before) >> idx[k]) & 1u;
        if (diff < bestDiff - 0.02f || (diff <= bestDiff + 0.02f && moves < bestMoves)) {
            best = mask;
            bestDiff = diff;
            bestMoves = moves;
            bestEven = even;
            bestOdd = odd;
        }
    }
    if (evenOut) *evenOut = bestEven;
    if (oddOut) *oddOut = bestOdd;
    return best;
}

float g_splitEven = 0.0f;   // the GPU time (ms) the last split skips on even / odd frames
float g_splitOdd = 0.0f;

// What the effects of `active` that run on even frames and those that run on odd frames take, split by `oddMask`.
void splitLoads(uint32_t active, uint32_t oddMask, float* evenRun, float* oddRun) {
    float even = 0.0f, odd = 0.0f;
    for (size_t i = 0; i < kEffectCount; ++i) {
        if (!(active & (1u << i))) continue;
        const float w = effectWeight(i);
        ((oddMask >> i) & 1u ? odd : even) += w;
    }
    *evenRun = even;
    *oddRun = odd;
}

// the split made again in a scene, from what the effects cost now (snapshot, game thread, g_ctrlMtx held). Only
// when that evens the frames by kResplitGain or more and they are kResplitMin or more apart. With hold, every effect
// runs full for 2 frames first - set before the render thread can see the new split - so none skips twice in a row.
constexpr float kResplitGain = 0.20f;
constexpr float kResplitMin = 0.30f;
constexpr uint32_t kResplitSnaps = 2;   // snapshots (5 s each) between two changes at least
uint32_t g_snapsSinceSplit = 0;
uint32_t g_resplits = 0;
float g_modelGap = 0.0f;   // even-run minus odd-run cost of the split in force, with the latest costs (for the GPU line)

bool resplitLocked(bool hold) {
    const uint32_t active = g_activeMask.load(std::memory_order_acquire) & kHalfMask;
    if (!active || g_paused) return false;
    const uint32_t cur = g_oddMask.load(std::memory_order_acquire);
    float curEven = 0.0f, curOdd = 0.0f;
    splitLoads(active, cur, &curEven, &curOdd);
    g_modelGap = curEven - curOdd;
    float even = 0.0f, odd = 0.0f;
    const uint32_t best = splitEvenOdd(active, cur, &even, &odd);
    const float gapNow = std::fabs(curEven - curOdd), gapBest = std::fabs(even - odd);
    if ((best & active) == (cur & active) || gapNow < kResplitMin || gapNow - gapBest < kResplitGain) {
        g_splitEven = curEven;
        g_splitOdd = curOdd;
        return false;
    }
    if (hold) {
        g_holding.store(true, std::memory_order_release);
        g_holdLeft = std::max<uint32_t>(g_holdLeft, 2u);
    }
    g_oddMask.store(best, std::memory_order_release);
    g_splitEven = even;
    g_splitOdd = odd;
    g_modelGap = even - odd;
    ++g_resplits;
    const std::string sEven = formatMask(active & ~best), sOdd = formatMask(active & best);
    char buf[320];
    std::snprintf(buf, sizeof buf, "SPLIT (costs now): half even=[%s] odd=[%s] skips %.2f/%.2f ms - the one before: %.2f/%.2f ms",
                  sEven.c_str(), sOdd.c_str(), even, odd, curEven, curOdd);
    logInfo(buf);
    return true;
}

uint32_t g_pendingMask = 0;   // chosen, but REDGraph refused it: every handle taken by others, or a wrap or shader not accepted

void recomputeEnabledLocked() {
    const uint32_t ok = g_okMask.load(std::memory_order_acquire);
    const uint32_t active = g_paused ? 0u : g_want & ok;

    const uint32_t oddMask = splitEvenOdd(active & kHalfMask, g_oddMask.load(std::memory_order_acquire), &g_splitEven, &g_splitOdd);
    g_modelGap = g_splitEven - g_splitOdd;

    g_oddMask.store(oddMask, std::memory_order_release);
    g_activeMask.store(active, std::memory_order_release);
    g_pendingMask = g_want & ~ok;
    g_pubPaused.store(g_paused ? 1u : 0u, std::memory_order_release);
}

void logControlLocked(const char* src) {
    const uint32_t active = g_activeMask.load(std::memory_order_acquire);
    const uint32_t odd = g_oddMask.load(std::memory_order_acquire);
    const std::string sEven = formatMask(active & kHalfMask & ~odd);
    const std::string sOdd = formatMask(active & kHalfMask & odd);
    const std::string sPend = formatMask(g_pendingMask);
    const std::string sWant = formatMask(g_want);
    char buf[640];
    std::snprintf(buf, sizeof buf,
                  "OPTIMISATIONS (%s): want=[%s] | half even=[%s] odd=[%s] skips %.2f/%.2f ms%s%s%s%s",
                  src, sWant.c_str(), sEven.c_str(), sOdd.c_str(), g_splitEven, g_splitOdd,
                  (active & kCasBit) ? " | CAS off" : "",
                  g_pendingMask ? " | NOT LOADED=[" : "", g_pendingMask ? (sPend + "]").c_str() : "",
                  g_paused ? " [PAUSED]" : "");
    logInfo(buf);
}

void initIniPath() {
    const DWORD len = GetModuleFileNameW(nullptr, g_iniPath, MAX_PATH);
    if (len == 0 || len >= MAX_PATH - 32) {
        g_iniPath[0] = 0;
        return;
    }
    wchar_t* slash = wcsrchr(g_iniPath, L'\\');
    if (slash) slash[1] = 0;
    wcscat_s(g_iniPath, L"npu-fsr4\\settings.ini");
}

// how often the shading rate was set, and could not be
std::atomic<uint64_t> g_vrsSet{0}, g_vrsNoList5{0};
// "Less detail" on the ground, walls and things: by the distance, in metres for a picture 720 high.
constexpr uint32_t kCoarseLevels = 5;
constexpr struct { const char* name; float to2x2, to2x1, to4x4; } kCoarseNear[kCoarseLevels] = {
    {"off", 0, 0, 0}, {"a little less", 3, 6, 0}, {"less", 5, 10, 0}, {"much less", 8, 15, 0}, {"least", 15, 30, 3}};
// Coarse shading needs a graphics card that takes a map of shading rates (tier 2) with a rate for each 8x8 points.
// -1: not asked yet, since there is no device before REDGraph is ready.
std::atomic<int> g_coarseCan{-1};
bool coarsePossible() {
    int can = g_coarseCan.load(std::memory_order_acquire);
    if (can >= 0) return can != 0;
    auto* dev = g_host ? static_cast<ID3D12Device*>(g_host->device()) : nullptr;
    if (!dev) return false;
    D3D12_FEATURE_DATA_D3D12_OPTIONS6 o{};
    const bool known = SUCCEEDED(dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS6, &o, sizeof o));
    can = known && o.VariableShadingRateTier >= D3D12_VARIABLE_SHADING_RATE_TIER_2 && o.ShadingRateImageTileSize == 8 ? 1 : 0;
    if (g_coarseCan.exchange(can, std::memory_order_acq_rel) < 0) {
        char line[160];
        std::snprintf(line, sizeof line, "Coarse shading: %s (tier %d, %u points a tile).",
            can ? "possible on this graphics card" : "NOT possible on this graphics card",
                      static_cast<int>(o.VariableShadingRateTier), o.ShadingRateImageTileSize);
        logInfo(line);
    }
    return can != 0;
}

std::atomic<uint32_t> g_coarse{0};                       // less_detail: a place in kCoarseNear
std::atomic<uint32_t> g_coarsePeople{0};                 // less_detail_people: 0 no, 1 people and all that moves, 2 only cars
std::atomic<uint32_t> g_coarseLight{0}, g_coarseDecals{0};   // less_detail_light (0 off, 1 light, 2 strong), less_detail_decals
// What it saves is measured by a peek now and then (see onFrameMark): two full frames in a row, which FSR 4's memory evens
// out, among coarse ones; what each part of the picture's surfaces and light takes is compared with the frames round it. Two,
// so that both halves of the half-rate split are there. Longer turns were seen: patterns and edges pulsed. Each draw is marked
// as it is recorded, so nothing lands on the wrong kind.
constexpr uint64_t kPeekFirst = 96, kPeekLater = 240;    // a peek every so many frames, until the first figures and after
constexpr uint64_t kPeekWindow = 18, kPeekAt = 8;        // frames compared; the full ones are the 9th and 10th
constexpr double kPeekNeed = 12, kPeekKeep = 24;         // full frames before a figure is shown; how many it is the mean of
std::atomic<bool> g_abKnown{false};
std::atomic<uint32_t> g_abOn{1};                         // less_detail_measure
std::atomic<bool> g_abBurst{false}, g_abFull{false};     // the frame being recorded: in a peek's window / full
std::atomic<bool> g_abReset{false};                      // a setting changed: what was measured is no longer it
double g_lightMapMs = 0;                                 // the light's map with the brightness it needs
double g_mapMs = 0;                                      // the map's last mean time (0: no map)
std::atomic<float> g_pubPudMs{0}, g_pubFloorMs{0}, g_pubCoarseNet{0}, g_pubCoarseBursts{0};
// what each part of the coarse shading saves, from the bursts: [part][0 full, 1 coarse]
enum CoarsePart : size_t { kPartSurfaces, kPartMoving, kPartDecals, kPartLight, kPartCount };
double g_partSum[kPartCount][2] = {}, g_partN[kPartCount][2] = {};   // the snapshot thread only
std::atomic<float> g_pubPart[kPartCount]{}, g_pubLightMap{0}, g_pubNearMap{0};
std::atomic<ID3D12Resource*> g_vrsCarsLive{nullptr};   // the same for people and cars, full where people are
std::atomic<ID3D12Resource*> g_vrsMapLive{nullptr};   // the map the next G-buffer uses (in SHADING_RATE_SOURCE), or none
extern std::atomic<uint32_t> g_puddlesOn, g_poolMost, g_poolsOn, g_ripplesOn, g_floors, g_people;   // in water.h

void pollSettingsIni(bool initial) {
    if (!g_iniPath[0]) return;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(g_iniPath, GetFileExInfoStandard, &fad)) {
        if (initial) {   // npu-fsr4 itself, which has the menu, is not installed: everything stays as the game has it
            std::lock_guard<std::mutex> lock(g_ctrlMtx);
            recomputeEnabledLocked();
        }
        return;
    }
    if (!initial && g_iniValid &&
        CompareFileTime(&fad.ftLastWriteTime, &g_iniMtime) == 0 &&
        fad.nFileSizeLow == g_iniSize) {
        return;
    }
    g_iniMtime = fad.ftLastWriteTime;
    g_iniSize = fad.nFileSizeLow;
    g_iniValid = true;

    const auto read = [](const wchar_t* key, uint32_t other, uint32_t most) {
        return std::min<uint32_t>(GetPrivateProfileIntW(L"npu-fsr4", key, static_cast<int>(other), g_iniPath), most);
    };
    const auto news = [](std::atomic<uint32_t>& setting, uint32_t now) { return setting.exchange(now, std::memory_order_acq_rel) != now; };
    char line[256];

    const uint32_t puddles = read(L"own_puddles", 0, 1), ripples = read(L"own_ripples", 0, 1), pools = read(L"own_pools", 0, 2),
                   most = read(L"own_pool_amount", 2, 2), floors = read(L"own_floors", 0, 1);
    const uint32_t people = read(L"scene_colour", 0, 3) != 0 && read(L"scene_people", 1, 2) != 0 ? 1u : 0u;
    if (news(g_puddlesOn, puddles) | news(g_ripplesOn, ripples) | news(g_poolsOn, pools) | news(g_poolMost, most) | initial) {
        std::snprintf(line, sizeof line, "Puddles: reflections %s; more of them outside %s, amount %s; waves %s.", puddles ? "on" : "off",
                      pools == 2 ? "always" : pools ? "after rain" : "off", most == 2 ? "a lot" : most ? "medium" : "little", ripples ? "on" : "off");
        logInfo(line);
    }
    if (news(g_floors, floors) | news(g_people, people) | initial) {
        std::snprintf(line, sizeof line, "Glossier floors: %s. Where the people are: %s.", floors ? "on" : "off", people ? "made for scene colour" : "not needed");
        logInfo(line);
    }

    const uint32_t coarse = read(L"less_detail", 0, kCoarseLevels - 1), light = read(L"less_detail_light", 0, 2), decals = read(L"less_detail_decals", 0, 1),
                   moving = read(L"less_detail_people", 0, 2), measured = read(L"less_detail_measure", 1, 1);
    if (news(g_coarse, coarse) | news(g_coarseLight, light) | news(g_coarseDecals, decals) | news(g_coarsePeople, moving) | news(g_abOn, measured) | initial) {
        g_abReset.store(true, std::memory_order_release);
        std::snprintf(line, sizeof line, "Coarse shading: %s; the light %s; decals %s; people and moving things %s; what it saves is %s.",
                      kCoarseNear[coarse].name, light == 2 ? "strong" : light ? "light" : "off", decals ? "yes" : "no",
                      moving == 2 ? "cars only" : moving ? "yes" : "no", measured ? "measured by two full frames now and then" : "not measured (less_detail_measure=0)");
        logInfo(line);
    }

    uint32_t want = 0;
    for (size_t i = 0; i < kEffectCount; ++i) want |= read(kEffects[i].iniKey, 0, 1) << i;
    std::lock_guard<std::mutex> lock(g_ctrlMtx);
    const bool changed = initial || want != g_want;
    g_want = want;
    recomputeEnabledLocked();
    if (changed) logControlLocked(initial ? "ini-init" : "ini-reload");
}

}  // namespace
