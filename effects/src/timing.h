// npu-fsr4 effects: times on the graphics card: groups of draws, frames, shadow cascades; and the coarse shading of the G-buffer's draws.
#pragma once

namespace {

bool ensureTsTimer() {
    if (g_tsReady.load(std::memory_order_acquire)) return true;
    if (g_tsFailed.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lock(g_tsInitMtx);
    if (g_tsReady.load(std::memory_order_relaxed)) return true;
    if (g_tsFailed.load(std::memory_order_relaxed)) return false;
    if (!g_host) return false;
    auto* dev = static_cast<ID3D12Device*>(g_host->device());
    if (!dev) return false;

    D3D12_QUERY_HEAP_DESC qd{};
    qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qd.Count = kTsRings * kTsMaxPairs * 2u;
    qd.NodeMask = 0;
    if (FAILED(dev->CreateQueryHeap(&qd, IID_PPV_ARGS(&g_tsHeap))) || !g_tsHeap) {
        g_tsFailed.store(true, std::memory_order_release);
        logWarn("RenderElements timestamp QueryHeap creation failed; group timing disabled.");
        return false;
    }

    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = static_cast<uint64_t>(qd.Count) * sizeof(uint64_t);
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
                                            D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                            IID_PPV_ARGS(&g_tsReadback))) || !g_tsReadback) {
        g_host->retire(g_tsHeap);
        g_tsHeap = nullptr;
        g_tsFailed.store(true, std::memory_order_release);
        logWarn("RenderElements timestamp readback alloc failed; group timing disabled.");
        return false;
    }

    void* ptr = nullptr;
    if (FAILED(g_tsReadback->Map(0, nullptr, &ptr)) || !ptr) {
        g_host->retire(g_tsReadback);
        g_host->retire(g_tsHeap);
        g_tsReadback = nullptr;
        g_tsHeap = nullptr;
        g_tsFailed.store(true, std::memory_order_release);
        logWarn("RenderElements timestamp readback Map failed; group timing disabled.");
        return false;
    }
    g_tsMapped = static_cast<const uint64_t*>(ptr);
    g_tsReady.store(true, std::memory_order_release);
    logInfo("RenderElements group timestamp timer initialized (16 rings x 64 pairs).");
    return true;
}

void advanceTsRing() {
    const uint64_t cur = g_tsFrame.load(std::memory_order_relaxed);
    const uint64_t next = cur + 1;
    const uint32_t nextSlot = static_cast<uint32_t>(next % kTsRings);

    if (next >= kTsRings && g_tsReady.load(std::memory_order_acquire) && g_tsMapped) {
        const uint32_t cnt = std::min(g_tsCount[nextSlot].load(std::memory_order_acquire), kTsMaxPairs);
        const uint64_t freq = g_gpuFreq.load(std::memory_order_relaxed);
        if (cnt > 0 && freq > 0) {
            const double scale = 1000.0 / static_cast<double>(freq);
            uint64_t valid = 0;
            double part[kPartCount][2] = {};
            for (uint32_t p = 0; p < cnt; ++p) {
                if (!g_tsDone[nextSlot][p].load(std::memory_order_acquire)) continue;
                const uint32_t base = (nextSlot * kTsMaxPairs + p) * 2u;
                const uint64_t t0 = g_tsMapped[base];
                const uint64_t t1 = g_tsMapped[base + 1u];
                if (t1 > t0) {
                    const double ms = static_cast<double>(t1 - t0) * scale;
                    if (ms <= 50.0) {
                        const uint8_t grp = g_tsGroup[nextSlot][p];
                        g_grpSum[grp <= kGrpCount ? grp : kGrpCount] += ms;
                        const uint8_t kind = g_tsKind[nextSlot][p];
                        const size_t which = grp == 1 ? kPartSurfaces : grp == 3 ? kPartMoving : grp == 5 ? kPartDecals : kPartCount;
                        if (kind < 2 && which < kPartCount) part[which][kind] += ms;
                        ++valid;
                    }
                }
            }
            for (size_t i = 0; i < kPartCount; ++i) for (int k = 0; k < 2; ++k) {
                if (part[i][k] > 0 && part[i][1 - k] == 0) { g_partSum[i][k] += part[i][k]; g_partN[i][k] += 1; }   // not the frame between two kinds
            }
            if (valid > 0) {
                ++g_grpFrames;
                g_grpCalls += valid;
            }
        }
    }
    for (uint32_t p = 0; p < kTsMaxPairs; ++p) {
        g_tsDone[nextSlot][p].store(0, std::memory_order_relaxed);
    }
    g_tsCount[nextSlot].store(0, std::memory_order_relaxed);
    g_tsFrame.store(next, std::memory_order_release);
}

uint32_t onGroupBefore(void* user, const rg_node_info*) {
    if (tls_grpDepth < std::size(tls_grpStack)) {
        tls_grpStack[tls_grpDepth++] = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(user));
    }
    return 0;
}

uint32_t onGroupAfter(void*, const rg_node_info*) {
    if (tls_grpDepth > 0) --tls_grpDepth;
    return 0;
}

thread_local bool tls_vrsStack[16];
thread_local uint32_t tls_vrsDepth = 0;
// the G-buffer drawn by our map (each 8x8 tile its own rate), or back to none
bool vrsImage(const rg_node_info* info, ID3D12Resource* map) {
    auto* base = static_cast<ID3D12GraphicsCommandList*>(info->cmdlist);
    if (base->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return false;
    ID3D12GraphicsCommandList5* l5 = nullptr;
    if (FAILED(base->QueryInterface(IID_PPV_ARGS(&l5))) || !l5) { g_vrsNoList5.fetch_add(1, std::memory_order_relaxed); return false; }
    const D3D12_SHADING_RATE_COMBINER comb[2] = {D3D12_SHADING_RATE_COMBINER_PASSTHROUGH,
                                                 map ? D3D12_SHADING_RATE_COMBINER_OVERRIDE : D3D12_SHADING_RATE_COMBINER_PASSTHROUGH};
    l5->RSSetShadingRate(D3D12_SHADING_RATE_1X1, comb);
    l5->RSSetShadingRateImage(map);
    l5->Release();
    if (map) g_vrsSet.fetch_add(1, std::memory_order_relaxed);
    return map != nullptr;
}

uint32_t onElemBefore(void*, const rg_node_info* info) {
    uint8_t kind = 2;
    {   // coarse shading
        bool set = false;
        const uint32_t coarse = g_coarse.load(std::memory_order_relaxed);
        if (info && info->cmdlist && coarse && coarsePossible()) {
            const uint8_t g = (tls_grpDepth > 0) ? tls_grpStack[tls_grpDepth - 1] : static_cast<uint8_t>(kGrpCount);
            // GBuffer_Solid (1) always; GBufferVelocity_Solid (3: people, moving cars) if chosen, with people sharp by a map of
            // its own; decals (5) if chosen. Never the groups with holes (2, 4: alpha test, decided per point in the depth
            // pass, per coarse block here: black dots), nor smoke and glass (7: see-through clothes drawn as a pattern vanish).
            const uint32_t people = g_coarsePeople.load(std::memory_order_relaxed);
            const bool group = g == 1 || (g == 3 && people) || (g == 5 && g_coarseDecals.load(std::memory_order_relaxed));
            if (group) {
                if (g_abFull.load(std::memory_order_relaxed)) {
                    kind = 0;
                } else {
                    set = vrsImage(info, (g == 3 && people == 2 ? g_vrsCarsLive : g_vrsMapLive).load(std::memory_order_acquire));
                    if (set && g_abBurst.load(std::memory_order_relaxed)) kind = 1;
                }
            }
        }
        if (tls_vrsDepth < std::size(tls_vrsStack)) tls_vrsStack[tls_vrsDepth] = set;
        ++tls_vrsDepth;
    }
    if (!info || !info->cmdlist || g_tsFailed.load(std::memory_order_relaxed)) return 0;
    if (tls_tsDepth >= std::size(tls_tsStack)) return 0;
    auto* cl = static_cast<ID3D12GraphicsCommandList*>(info->cmdlist);
    if (cl->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return 0;
    if (!ensureTsTimer()) return 0;

    const uint32_t slot = static_cast<uint32_t>(g_tsFrame.load(std::memory_order_acquire) % kTsRings);
    const uint32_t pair = g_tsCount[slot].fetch_add(1, std::memory_order_relaxed);
    if (pair >= kTsMaxPairs) return 0;

    const uint8_t grp = (tls_grpDepth > 0) ? tls_grpStack[tls_grpDepth - 1] : static_cast<uint8_t>(kGrpCount);
    g_tsGroup[slot][pair] = grp;
    g_tsKind[slot][pair] = kind;
    const uint32_t base = (slot * kTsMaxPairs + pair) * 2u;
    cl->EndQuery(g_tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, base);
    tls_tsStack[tls_tsDepth++] = {slot, pair, info->cmdlist};
    return 0;
}

uint32_t onElemAfter(void*, const rg_node_info* info) {
    if (tls_vrsDepth > 0) {   // back to full shading after a coarse one
        --tls_vrsDepth;
        if (tls_vrsDepth < std::size(tls_vrsStack) && tls_vrsStack[tls_vrsDepth] && info && info->cmdlist) {
            vrsImage(info, nullptr);   // rate 1x1, no map, both combiners passthrough
        }
    }
    if (tls_tsDepth == 0) return 0;
    const TsPending pend = tls_tsStack[--tls_tsDepth];
    if (!info || info->cmdlist != pend.cl || !g_tsHeap || !g_tsReadback) return 0;
    auto* cl = static_cast<ID3D12GraphicsCommandList*>(info->cmdlist);
    const uint32_t base = (pend.slot * kTsMaxPairs + pend.pair) * 2u;
    cl->EndQuery(g_tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, base + 1u);
    cl->ResolveQueryData(g_tsHeap, D3D12_QUERY_TYPE_TIMESTAMP, base, 2u, g_tsReadback,
                         static_cast<uint64_t>(base) * sizeof(uint64_t));
    g_tsDone[pend.slot][pend.pair].store(1, std::memory_order_release);
    return 0;
}

// the GPU's own frame time, by parity. A time stamp at the start of every frame's tone mapping (direct queue, once
// a scene frame, after every half-rate effect of the frame): from one stamp to the next is the GPU's frame time while
// the GPU is the bottleneck, and the half-rate work of a frame lies between its stamp and the one before. Each frame
// is tagged with the half of the split that ran in it, from the removal and skip counts since the stamp before.
constexpr const char* kFrameMarkNode = "CRenderNode_ApplyBloomAndTonemapping";
constexpr uint32_t kFrRing = 64;    // frames of stamps in flight
constexpr uint64_t kFrLag = 8;      // a stamp is read this many frames after it was recorded
constexpr int32_t kTagUnknown = -1; // in a warmup or hold, or no effect ran
constexpr int32_t kTagMixed = -2;   // the effects disagree, or a count spans two frames
std::mutex g_frInitMtx;
std::atomic<bool> g_frReady{false};
std::atomic<bool> g_frFailed{false};
rg_handle g_frWrap = 0;
ID3D12QueryHeap* g_frHeap = nullptr;
ID3D12Resource* g_frReadback = nullptr;
const uint64_t* g_frMapped = nullptr;
std::atomic<uint64_t> g_frCount{0};
std::array<std::atomic<uint64_t>, kFrRing> g_frId{};   // frame number + 1 of the stamp in that slot
std::array<std::atomic<int32_t>, kFrRing> g_frTag{};   // 0: the even half ran, 1: the odd half, < 0: see kTag*
struct FrPrev { uint64_t nodeRem = 0, nodeRan = 0, patchSkip = 0, patchRan = 0; };
std::array<FrPrev, kEffectCount> g_frPrev{};           // counts at the stamp before (one stamp at a time)

struct FrameStats {
    double byNumber[2]{};   // frame time sums by the frame number's parity
    uint64_t nNumber[2]{};
    double byHalf[2]{};     // by the half of the split that ran
    uint64_t nHalf[2]{};
    uint64_t mixed = 0, unknown = 0;
};
std::mutex g_frStatMtx;
FrameStats g_frStats;

bool ensureFrTimer() {
    if (g_frReady.load(std::memory_order_acquire)) return true;
    if (g_frFailed.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lock(g_frInitMtx);
    if (g_frReady.load(std::memory_order_relaxed)) return true;
    if (g_frFailed.load(std::memory_order_relaxed) || !g_host) return false;
    auto* dev = static_cast<ID3D12Device*>(g_host->device());
    if (!dev) return false;
    D3D12_QUERY_HEAP_DESC qd{};
    qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qd.Count = kFrRing;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = static_cast<uint64_t>(kFrRing) * sizeof(uint64_t);
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    void* ptr = nullptr;
    if (FAILED(dev->CreateQueryHeap(&qd, IID_PPV_ARGS(&g_frHeap))) || !g_frHeap ||
        FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                            IID_PPV_ARGS(&g_frReadback))) || !g_frReadback ||
        FAILED(g_frReadback->Map(0, nullptr, &ptr)) || !ptr) {
        if (g_frReadback) g_host->retire(g_frReadback);
        if (g_frHeap) g_host->retire(g_frHeap);
        g_frReadback = nullptr;
        g_frHeap = nullptr;
        g_frFailed.store(true, std::memory_order_release);
        logWarn("GPU frame time stamps could not be set up; no GPU line.");
        return false;
    }
    g_frMapped = static_cast<const uint64_t*>(ptr);
    g_frReady.store(true, std::memory_order_release);
    logInfo("GPU frame time stamps ready (at the start of the tone mapping).");
    return true;
}

// The half of the split that ran in the frame now recorded. Every effect's counts are taken, so the next frame starts
// from here, also in a warmup or hold.
int32_t frameTag() {
    const uint32_t act = g_activeMask.load(std::memory_order_acquire) & kHalfMask;
    const uint32_t oddMask = g_oddMask.load(std::memory_order_acquire);
    uint32_t votes[2] = {0, 0};
    bool spans = false;
    for (size_t i = 0; i < kEffectCount; ++i) {
        FrPrev now{};
        if (g_rem[i] > 0) {
            rg_remove_stats st{};
            g_host->node_remove_stats(g_rem[i], &st);
            now.nodeRem = st.removed;
            now.nodeRan = st.ran;
        }
        if (g_patch[i].wrap > 0) {
            now.patchSkip = g_patch[i].skipped.load(std::memory_order_relaxed);
            now.patchRan = g_patch[i].ran.load(std::memory_order_relaxed);
        }
        const FrPrev before = g_frPrev[i];
        g_frPrev[i] = now;
        const uint32_t bit = 1u << i;
        if (!(act & bit)) continue;
        const bool node = kEffects[i].byNode;
        const uint64_t dSkip = node ? now.nodeRem - before.nodeRem : now.patchSkip - before.patchSkip;
        const uint64_t dRan = node ? now.nodeRan - before.nodeRan : now.patchRan - before.patchRan;
        if (dSkip == 0 && dRan == 0) continue;   // not in this frame (no water here)
        if (dSkip != 0 && dRan != 0) { spans = true; continue; }
        const bool ran = dRan != 0;
        const bool runsOdd = (oddMask & bit) != 0;
        ++votes[ran == runsOdd ? 1 : 0];
    }
    if (!g_staggerLive.load(std::memory_order_acquire) || g_holding.load(std::memory_order_acquire)) return kTagUnknown;
    if (spans || (votes[0] && votes[1])) return kTagMixed;
    if (!votes[0] && !votes[1]) return kTagUnknown;
    return votes[1] ? 1 : 0;
}

// Frame j's time: its stamp less the one before, once both are on the CPU.
void readFrame(uint64_t j) {
    const uint32_t s1 = static_cast<uint32_t>(j % kFrRing), s0 = static_cast<uint32_t>((j - 1) % kFrRing);
    if (g_frId[s1].load(std::memory_order_acquire) != j + 1 || g_frId[s0].load(std::memory_order_acquire) != j) return;
    const uint64_t freq = g_gpuFreq.load(std::memory_order_relaxed);
    const uint64_t t0 = g_frMapped[s0], t1 = g_frMapped[s1];
    if (!freq || t1 <= t0) return;
    const double ms = static_cast<double>(t1 - t0) * 1000.0 / static_cast<double>(freq);
    if (ms < 1.0 || ms > 100.0) return;   // not written yet, or a pause between the two
    const int32_t tag = g_frTag[s1].load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(g_frStatMtx);
    g_frStats.byNumber[j & 1u] += ms;
    ++g_frStats.nNumber[j & 1u];
    if (tag >= 0) {
        g_frStats.byHalf[tag] += ms;
        ++g_frStats.nHalf[tag];
    } else if (tag == kTagMixed) {
        ++g_frStats.mixed;
    } else {
        ++g_frStats.unknown;
    }
}

// what each of the sun's three shadow cascades costs on the card (by the order they are recorded in a frame).
struct CascadeTime {
    std::mutex initMtx;
    std::atomic<bool> ready{false}, failed{false};
    ID3D12QueryHeap* q = nullptr;
    ID3D12Resource* rb = nullptr;
    const uint64_t* map = nullptr;
    static constexpr uint32_t kRing = 8;
    std::atomic<uint32_t> next{0};               // the instance in this frame
    std::atomic<uint64_t> frame{0};              // counted at the frame mark
    std::array<std::atomic<uint64_t>, kRing * 3> id{};
    std::array<int, kRing * 3> slotOf{};
    std::mutex statMtx;
    double sum[3]{};
    uint64_t n[3]{}, calls = 0, extra = 0;
};
CascadeTime g_cas;

bool casSetup(ID3D12Device* dev) {
    if (g_cas.ready.load(std::memory_order_acquire)) return true;
    if (g_cas.failed.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lock(g_cas.initMtx);
    if (g_cas.ready.load(std::memory_order_relaxed)) return true;
    D3D12_QUERY_HEAP_DESC qd{};
    qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qd.Count = CascadeTime::kRing * 6;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = CascadeTime::kRing * 6 * sizeof(uint64_t);
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    void* p = nullptr;
    const bool ok = SUCCEEDED(dev->CreateQueryHeap(&qd, IID_PPV_ARGS(&g_cas.q))) &&
                    SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                           IID_PPV_ARGS(&g_cas.rb))) &&
                    SUCCEEDED(g_cas.rb->Map(0, nullptr, &p));
    if (!ok) { g_cas.failed.store(true); return false; }
    g_cas.map = static_cast<const uint64_t*>(p);
    g_cas.ready.store(true, std::memory_order_release);
    return true;
}

uint32_t onCascadeBefore(void*, const rg_node_info* info) {
    if (!info || !info->cmdlist || !g_host) return 0;
    auto* dev = static_cast<ID3D12Device*>(g_host->device());
    if (!dev || !casSetup(dev)) return 0;
    const uint32_t i = g_cas.next.fetch_add(1, std::memory_order_relaxed);
    if (i >= 3) {
        std::lock_guard<std::mutex> lock(g_cas.statMtx);
        ++g_cas.extra;
        return 0;
    }
    const uint64_t f = g_cas.frame.load(std::memory_order_relaxed);
    const uint32_t slot = static_cast<uint32_t>(f % CascadeTime::kRing) * 3 + i;
    g_cas.id[slot].store(0, std::memory_order_release);
    static_cast<ID3D12GraphicsCommandList*>(info->cmdlist)->EndQuery(g_cas.q, D3D12_QUERY_TYPE_TIMESTAMP, slot * 2);
    return 0;
}

uint32_t onCascadeAfter(void*, const rg_node_info* info) {
    if (!info || !info->cmdlist || !g_cas.ready.load(std::memory_order_acquire)) return 0;
    const uint32_t i = g_cas.next.load(std::memory_order_relaxed) - 1;
    if (i >= 3) return 0;
    const uint64_t f = g_cas.frame.load(std::memory_order_relaxed);
    const uint32_t slot = static_cast<uint32_t>(f % CascadeTime::kRing) * 3 + i;
    auto* cl = static_cast<ID3D12GraphicsCommandList*>(info->cmdlist);
    cl->EndQuery(g_cas.q, D3D12_QUERY_TYPE_TIMESTAMP, slot * 2 + 1);
    cl->ResolveQueryData(g_cas.q, D3D12_QUERY_TYPE_TIMESTAMP, slot * 2, 2, g_cas.rb, slot * 2 * sizeof(uint64_t));
    g_cas.id[slot].store(f + 1, std::memory_order_release);
    return 0;
}

// at the frame mark: the frame four back is on the CPU by now
void casFrameMark() {
    if (!g_cas.ready.load(std::memory_order_acquire)) return;
    const uint64_t f = g_cas.frame.fetch_add(1, std::memory_order_relaxed);
    const uint32_t calls = g_cas.next.exchange(0, std::memory_order_relaxed);
    const uint64_t freq = g_gpuFreq.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(g_cas.statMtx);
    g_cas.calls += calls;
    if (f < 4 || !freq) return;
    const uint64_t j = f - 4;
    for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t slot = static_cast<uint32_t>(j % CascadeTime::kRing) * 3 + i;
        if (g_cas.id[slot].load(std::memory_order_acquire) != j + 1) continue;
        const uint64_t t0 = g_cas.map[slot * 2], t1 = g_cas.map[slot * 2 + 1];
        if (t1 <= t0) continue;
        const double ms = static_cast<double>(t1 - t0) * 1000.0 / static_cast<double>(freq);
        if (ms < 50) { g_cas.sum[i] += ms; ++g_cas.n[i]; }
    }
}

uint32_t onFrameMark(void*, const rg_node_info* info) {
    if (!info || !info->cmdlist || !g_host) return 0;
    auto* cl = static_cast<ID3D12GraphicsCommandList*>(info->cmdlist);
    if (cl->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return 0;
    if (info->view == 0) casFrameMark();
    if (!ensureFrTimer()) return 0;
    const uint64_t k = g_frCount.fetch_add(1, std::memory_order_relaxed);
    const uint32_t slot = static_cast<uint32_t>(k % kFrRing);
    g_frId[slot].store(0, std::memory_order_release);
    g_frTag[slot].store(frameTag(), std::memory_order_relaxed);
    {   // is the next frame in a peek's window, and is it one of its two full ones
        const bool on = g_abOn.load(std::memory_order_relaxed) &&
                        (g_coarse.load(std::memory_order_relaxed) != 0 || g_coarseLight.load(std::memory_order_relaxed) != 0);
        const uint64_t at = (k + 1) % (g_abKnown.load(std::memory_order_relaxed) ? kPeekLater : kPeekFirst);
        g_abBurst.store(on && at < kPeekWindow, std::memory_order_relaxed);
        g_abFull.store(on && (at == kPeekAt || at == kPeekAt + 1), std::memory_order_relaxed);
    }
    cl->EndQuery(g_frHeap, D3D12_QUERY_TYPE_TIMESTAMP, slot);
    cl->ResolveQueryData(g_frHeap, D3D12_QUERY_TYPE_TIMESTAMP, slot, 1u, g_frReadback,
                         static_cast<uint64_t>(slot) * sizeof(uint64_t));
    g_frId[slot].store(k + 1, std::memory_order_release);
    if (k > kFrLag) readFrame(k - kFrLag);
    return 0;
}

FrameStats takeFrameStats() {
    std::lock_guard<std::mutex> lock(g_frStatMtx);
    return std::exchange(g_frStats, FrameStats{});
}

}  // namespace
