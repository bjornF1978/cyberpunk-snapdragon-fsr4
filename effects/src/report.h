// npu-fsr4 effects: every five seconds: the figures for the log and for npu-fsr4's menu.
#pragma once

namespace {

bool safeExecute(RED4ext::CBaseFunction* fn, RED4ext::CStack* stack, DWORD* code) {
    __try {
        return fn->Execute(stack);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = GetExceptionCode();
        return false;
    }
}

struct Row {
    std::string name;
    double ema = 0.0;
    double last = 0.0;
    uint32_t calls = 0;
    uint64_t dFrames = 0;
};

void splitTab(const char* start, const char* end, std::vector<std::string>& out) {
    out.clear();
    const char* cur = start;
    while (cur <= end) {
        const char* tab = static_cast<const char*>(std::memchr(cur, '\t', static_cast<size_t>(end - cur)));
        if (!tab) {
            out.emplace_back(cur, end);
            break;
        }
        out.emplace_back(cur, tab);
        cur = tab + 1;
    }
}

void readRemDelta(size_t idx, uint64_t& dRem, uint64_t& dRan) {
    dRem = dRan = 0;
    const rg_handle h = g_rem[idx];
    if (!g_host || h <= 0) return;
    rg_remove_stats st{};
    g_host->node_remove_stats(h, &st);
    dRem = st.removed >= g_sPrevRem[idx] ? (st.removed - g_sPrevRem[idx]) : st.removed;
    dRan = st.ran >= g_sPrevRan[idx] ? (st.ran - g_sPrevRan[idx]) : st.ran;
    g_sPrevRem[idx] = st.removed;
    g_sPrevRan[idx] = st.ran;
}

void snapshot(uint64_t dtMs) {
    const FrameStats gpu = takeFrameStats();
    const double evenAvg = (g_evenCnt >= 4) ? (g_evenSum / static_cast<double>(g_evenCnt)) : 0.0;
    const double oddAvg  = (g_oddCnt >= 4) ? (g_oddSum / static_cast<double>(g_oddCnt)) : 0.0;
    g_evenSum = g_oddSum = 0.0;
    g_evenCnt = g_oddCnt = 0;

    std::array<double, kGrpCount + 1> grpAvg{};
    const uint64_t grpFrames = g_grpFrames;
    const double grpCallsPerFrame = (grpFrames > 0) ? (static_cast<double>(g_grpCalls) / static_cast<double>(grpFrames)) : 0.0;
    if (grpFrames > 0) {
        for (size_t g = 0; g <= kGrpCount; ++g) grpAvg[g] = g_grpSum[g] / static_cast<double>(grpFrames);
    }
    g_grpSum.fill(0.0);
    g_grpFrames = 0;
    g_grpCalls = 0;

    if (g_disabled) return;
    if (!g_fnGpuTiming) {
        auto* rtti = RED4ext::CRTTISystem::Get();
        if (!rtti) return;
        g_fnGpuTiming = rtti->GetFunction("RG_GpuTiming");
        if (!g_fnGpuTiming) {
            if (!g_warnedMissing) {
                g_warnedMissing = true;
                logWarn("RG_GpuTiming not found (is REDGraph 0.7.x loaded?).");
            }
            return;
        }
        if (!g_loggedReady) {
            g_loggedReady = true;
            logInfo("Found RG_GpuTiming; logging active GPU nodes every 5 s.");
        }
    }
    if (!g_fnGpuTiming->returnType || !g_fnGpuTiming->returnType->type) return;

    RED4ext::CString out;
    RED4ext::CStackType ret(g_fnGpuTiming->returnType->type, &out);
    RED4ext::CStack stack(nullptr, nullptr, 0, &ret);
    DWORD seh = 0;
    if (!safeExecute(g_fnGpuTiming, &stack, &seh)) {
        if (seh != 0) {
            g_disabled = true;
            char msg[128];
            std::snprintf(msg, sizeof msg, "RG_GpuTiming raised exception 0x%08lx; profiler disabled.",
                          static_cast<unsigned long>(seh));
            logWarn(msg);
        }
        return;
    }
    const char* text = out.c_str();
    if (!text || !*text) return;

    uint64_t framesRead = 0, late = 0, overflow = 0;
    double overhead = 0.0;
    std::vector<std::string> cols;
    cols.reserve(12);
    std::unordered_map<std::string, uint32_t> occ;
    std::unordered_map<std::string, uint32_t> kinds;
    std::vector<Row> active;
    active.reserve(128);
    double sumEma = 0.0;
    std::array<double, kEffectCount> effEma{};
    std::array<double, kEffectCount> effLast{};   // the last frame's value, for the shader way's rest
    bool hasScene = false, hasBlank = false;

    const char* p = text;
    while (*p) {
        const char* nl = std::strchr(p, '\n');
        const char* end = nl ? nl : (p + std::strlen(p));
        if (end > p && *(end - 1) == '\r') --end;
        if (end > p) {
            splitTab(p, end, cols);
            if (cols.size() >= 6 && cols[0] == "gpu") {
                framesRead = std::strtoull(cols[1].c_str(), nullptr, 10);
                late = std::strtoull(cols[2].c_str(), nullptr, 10);
                overflow = std::strtoull(cols[3].c_str(), nullptr, 10);
                overhead = std::strtod(cols[4].c_str(), nullptr);
            } else if (cols.size() >= 8 && cols[0] == "item") {
                if (!g_loggedKinds) ++kinds[cols[1] + "/" + cols[2]];
                if (cols[1] == "node") {
                    const std::string& name = cols[3];
                    const double ema = std::strtod(cols[4].c_str(), nullptr);
                    const double last = std::strtod(cols[5].c_str(), nullptr);
                    const uint32_t calls = static_cast<uint32_t>(std::strtoul(cols[6].c_str(), nullptr, 10));
                    const uint64_t frames = std::strtoull(cols[7].c_str(), nullptr, 10);
                    const uint32_t idx = occ[name]++;
                    std::string key = name;
                    if (idx > 0) { key.push_back('#'); key += std::to_string(idx); }
                    const uint64_t prev = g_prevFrames.count(key) ? g_prevFrames[key] : 0;
                    g_prevFrames[key] = frames;
                    const uint64_t df = frames >= prev ? (frames - prev) : frames;
                    if (df > 0) {
                        sumEma += ema;
                        for (size_t i = 0; i < kEffectCount; ++i) {
                            if (name == kEffects[i].cls) {
                                effEma[i] += ema;
                                effLast[i] += last;
                            }
                        }
                        if (name == "CRenderNode_RenderElements" || name == "CRenderNode_ApplyXESS") hasScene = true;
                        if (name == "CRenderNode_PrepareBlankRendering") hasBlank = true;
                        if (ema >= kMinMs || last >= kMinMs) active.push_back({name, ema, last, calls, df});
                    }
                }
            }
        }
        p = nl ? (nl + 1) : end;
    }

    if (!g_loggedKinds && hasScene && !kinds.empty()) {
        g_loggedKinds = true;
        std::string ks = "RG_GpuTiming item kinds:";
        for (const auto& kv : kinds) {
            ks += " " + kv.first + "=" + std::to_string(kv.second);
        }
        logInfo(ks.c_str());
    }

    const uint64_t dTotal = framesRead >= g_prevRead ? (framesRead - g_prevRead) : framesRead;
    g_prevRead = framesRead;
    if (dTotal == 0) return;

    if (hasScene) {
        const uint32_t actNow = g_activeMask.load(std::memory_order_acquire);
        for (size_t i = 0; i < kEffectCount; ++i) {
            g_pubEma[i].store(static_cast<float>(effEma[i]), std::memory_order_relaxed);
            // The cost of a frame the effect runs in: the node's mean per frame, doubled while it runs every other
            // frame, less what the shader way leaves on the frames it skips (learned from the last frame's value when
            // that was one of them: below the mean). Smoothed; the split follows it (resplitLocked), also down
            // to nothing where the effect has nothing to do (no water). CAS is not split.
            const uint32_t bit = 1u << i;
            if (g_inGap || i == kEffCas || !(effEma[i] > 0.01 || (actNow & bit))) continue;
            const bool half = (actNow & bit) != 0;
            const bool sh = half && !kEffects[i].byNode;
            float rest = g_skipRest[i].load(std::memory_order_relaxed);
            if (sh && effEma[i] > 0.01 && effLast[i] < effEma[i]) {
                const float l = static_cast<float>(effLast[i]);
                rest = rest > 0.0f ? rest + (l - rest) * 0.3f : std::max(l, 0.001f);
                g_skipRest[i].store(rest, std::memory_order_relaxed);
            }
            const float full = half ? std::max(static_cast<float>(effEma[i] * 2.0) - (sh ? (rest > 0.0f ? rest : kDefaultSkipRest) : 0.0f), 0.0f)
                                    : static_cast<float>(effEma[i]);
            const float prev = g_fullEst[i].load(std::memory_order_relaxed);
            g_fullEst[i].store(prev > 0.0f ? std::max(prev + (full - prev) * 0.5f, 0.001f) : std::max(full, 0.001f),
                               std::memory_order_relaxed);
        }
        if (!hasBlank && !g_inGap && g_warmup == 0) {
            std::lock_guard<std::mutex> lock(g_ctrlMtx);
            if (++g_snapsSinceSplit >= kResplitSnaps && resplitLocked(true)) g_snapsSinceSplit = 0;
        }
    } else {
        for (size_t i = 0; i < kEffectCount; ++i) g_pubEma[i].store(0.0f, std::memory_order_relaxed);
    }

    const double dtSec = static_cast<double>(dtMs) / 1000.0;
    const double fps = static_cast<double>(dTotal) / dtSec;
    const double frameMs = 1000.0 / fps;
    const char* mode = (hasScene && hasBlank) ? "mixed" : hasScene ? "scene" : "menu/2d";

    std::sort(active.begin(), active.end(), [](const Row& a, const Row& b) {
        return (a.ema != b.ema) ? (a.ema > b.ema) : (a.last > b.last);
    });

    const uint32_t act = g_activeMask.load(std::memory_order_acquire);
    std::string remStr;
    for (size_t i = 0; i < kEffectCount; ++i) {
        uint64_t dRem = 0, dRan = 0;
        char part[96];
        if (g_rem[i] > 0) readRemDelta(i, dRem, dRan);   // keep the counters current, also while it does not skip
        if (!(act & (1u << i))) {
            if (g_patch[i].wrap > 0) {
                g_patch[i].snapSkipped = g_patch[i].skipped.load();
                g_patch[i].snapRan = g_patch[i].ran.load();
            }
            continue;
        }
        if (!kEffects[i].byNode) {
            // skipped / ran frames by the wrap, and binds where the do-nothing variant went in / all binds
            PatchEffect& e = g_patch[i];
            const uint64_t s = e.skipped.load(std::memory_order_relaxed);
            const uint64_t r = e.ran.load(std::memory_order_relaxed);
            dRem = s - e.snapSkipped;
            dRan = r - e.snapRan;
            e.snapSkipped = s;
            e.snapRan = r;
            uint64_t swaps = 0, hits = 0;
            for (rg_handle ph : e.patches) {
                rg_patch_stats ps{};
                g_host->patch_stats(ph, &ps);
                swaps += ps.swaps;
                hits += ps.engine_hits;
            }
            const uint64_t dSw = swaps - e.snapSwaps;
            const uint64_t dHit = hits - e.snapHits;
            e.snapSwaps = swaps;
            e.snapHits = hits;
            std::snprintf(part, sizeof part, "%s:sh=%llu/%llu(sw %llu/%llu)", kEffects[i].shortName,
                          static_cast<unsigned long long>(dRem), static_cast<unsigned long long>(dRan),
                          static_cast<unsigned long long>(dSw), static_cast<unsigned long long>(dHit));
        } else {
            std::snprintf(part, sizeof part, "%s:node=%llu/%llu", kEffects[i].shortName,
                          static_cast<unsigned long long>(dRem), static_cast<unsigned long long>(dRan));
        }
        if (!remStr.empty()) remStr.push_back(' ');
        remStr += part;
    }

    // Phase between the game thread's removals and the render thread's patches (see onPhaseAfter).
    const uint64_t agree = g_phaseAgree.exchange(0, std::memory_order_acq_rel);
    const uint64_t disagree = g_phaseDisagree.exchange(0, std::memory_order_acq_rel);
    if (agree + disagree >= 20) {
        // removals that disagree with g_tickNow's parity mean the render thread sees the other parity
        const uint32_t flip = disagree > agree ? 1u : 0u;
        if (flip != g_phaseFlip.exchange(flip, std::memory_order_acq_rel)) {
            char pb[160];
            std::snprintf(pb, sizeof pb, "phase: removals agree %llu / disagree %llu with the render thread's frame "
                          "count - patch effects now use %s parity",
                          static_cast<unsigned long long>(agree), static_cast<unsigned long long>(disagree),
                          flip ? "the other" : "the same");
            logInfo(pb);
        }
    }

    const std::string sAct = formatMask(act);
    char buf[768];
    std::snprintf(
        buf, sizeof buf,
        "SNAP %u | dt=%.2f s | frames=%llu (%.1f fps, %.2f ms, eo=%.2f/%.2f) | mode=%s | gpu_sum=%.3f ms | "
        "hr=[%s]%s (%s) | cuts=%u full=%llu | phase %llu/%llu%s | late=%llu ovf=%llu ovh=%.4f",
        ++g_snap, dtSec, static_cast<unsigned long long>(dTotal), fps, frameMs, evenAvg, oddAvg, mode, sumEma,
        sAct.c_str(), g_pubPaused.load() ? "P" : "", remStr.c_str(),
        g_cuts.exchange(0, std::memory_order_acq_rel), static_cast<unsigned long long>(std::exchange(g_fullFrames, 0)),
        static_cast<unsigned long long>(agree), static_cast<unsigned long long>(disagree),
        g_phaseFlip.load() ? " flip" : "",
        static_cast<unsigned long long>(late), static_cast<unsigned long long>(overflow), overhead);
    logInfo(buf);

    const uint64_t gpuFrames = gpu.nNumber[0] + gpu.nNumber[1];
    if (hasScene && gpuFrames > 0) {
        const auto mean = [](double s, uint64_t n) { return n ? s / static_cast<double>(n) : 0.0; };
        std::snprintf(
            buf, sizeof buf,
            "  GPU frames=%llu mean %.2f ms | by frame number %.2f/%.2f | by the half that ran: even %.2f (%llu) odd %.2f (%llu) "
            "= %+.2f, the costs say %+.2f | mixed %llu, not known %llu | splits %u | outside the steps %.2f ms",
            static_cast<unsigned long long>(gpuFrames), mean(gpu.byNumber[0] + gpu.byNumber[1], gpuFrames),
            mean(gpu.byNumber[0], gpu.nNumber[0]), mean(gpu.byNumber[1], gpu.nNumber[1]),
            mean(gpu.byHalf[0], gpu.nHalf[0]), static_cast<unsigned long long>(gpu.nHalf[0]),
            mean(gpu.byHalf[1], gpu.nHalf[1]), static_cast<unsigned long long>(gpu.nHalf[1]),
            (gpu.nHalf[0] && gpu.nHalf[1]) ? mean(gpu.byHalf[0], gpu.nHalf[0]) - mean(gpu.byHalf[1], gpu.nHalf[1]) : 0.0,
            static_cast<double>(g_modelGap), static_cast<unsigned long long>(gpu.mixed),
            static_cast<unsigned long long>(gpu.unknown), std::exchange(g_resplits, 0u),
            mean(gpu.byNumber[0] + gpu.byNumber[1], gpuFrames) - sumEma);
        logInfo(buf);
    }
    {   // the sun's shadow cascades, one by one
        double sum[3]{};
        uint64_t n[3]{}, calls = 0, extra = 0;
        {
            std::lock_guard<std::mutex> lock(g_cas.statMtx);
            for (int i = 0; i < 3; ++i) { sum[i] = g_cas.sum[i]; n[i] = g_cas.n[i]; g_cas.sum[i] = 0; g_cas.n[i] = 0; }
            calls = g_cas.calls; extra = g_cas.extra;
            g_cas.calls = 0; g_cas.extra = 0;
        }
        if (n[0] || n[1] || n[2]) {
            char line[220];
            std::snprintf(line, sizeof line,
                "  SUN SHADOW CASCADES in the order drawn: %.3f / %.3f / %.3f ms on the card (%llu/%llu/%llu timed; %llu calls, %llu past 3)",
                          n[0] ? sum[0] / n[0] : 0.0, n[1] ? sum[1] / n[1] : 0.0, n[2] ? sum[2] / n[2] : 0.0,
                          static_cast<unsigned long long>(n[0]), static_cast<unsigned long long>(n[1]), static_cast<unsigned long long>(n[2]),
                          static_cast<unsigned long long>(calls), static_cast<unsigned long long>(extra));
            logInfo(line);
        }
    }
    {   // puddles
        const uint64_t ran = g_pud.ran.exchange(0), skipped = g_pud.skipped.exchange(0), rested = g_pud.rested.exchange(0), copies = g_pud.copies.exchange(1);
        uint64_t cn = 0, n = 0, ln = 0;
        const double copyMs = timerTake(g_pudCopyTime, &cn), pudMs = timerTake(g_pudTime, &n), lookMs = timerTake(g_lookTime, &ln);
        if (ran || skipped) {
            char line[320];
            std::snprintf(line, sizeof line,
                "  PUDDLES ran %llu, %llu of them at rest, not %llu (last: %s), scene copies %llu | %.3f ms on the card (%llu timed) + the copy %.3f ms (%llu timed) + the look for open ground %.3f ms (%llu timed)",
                          static_cast<unsigned long long>(ran), static_cast<unsigned long long>(rested), static_cast<unsigned long long>(skipped),
                          kPudWhy[g_pud.lastWhy.load()], static_cast<unsigned long long>(copies ? copies - 1 : 0),
                          pudMs, static_cast<unsigned long long>(n), copyMs, static_cast<unsigned long long>(cn), lookMs, static_cast<unsigned long long>(ln));
            logInfo(line);
        }
        uint64_t fn = 0;
        const double floorMs = timerTake(g_floorTime, &fn);
        if (fn) {
            char line[120];
            std::snprintf(line, sizeof line, "  FLOORS' rays %.3f ms on the card (%llu timed)", floorMs, static_cast<unsigned long long>(fn));
            logInfo(line);
        }
        logPeople();
        uint64_t mn = 0, dn = 0;   // outside
        const double maskMs = timerTake(g_poolMaskTime, &mn), drawMs = timerTake(g_poolDrawTime, &dn);
        const uint64_t masks = g_pool.masks.exchange(0), draws = g_pool.draws.exchange(0), notMade = g_pool.notMade.exchange(0);
        if (roofWanted()) {
            const uint32_t known = g_rainKnown.load();
            char line[420];
            std::snprintf(line, sizeof line,
                "  PUDDLES OUTSIDE mask %llu, drawn %llu, not %llu (last: %s) | %.3f + %.3f ms | the game says rain %.2f, moisture %.2f, puddles %.2f (known %u) | "
                          "feet %.2f at %.1f %.1f | roof map copied %llu, refused %llu",
                          static_cast<unsigned long long>(masks), static_cast<unsigned long long>(draws),
                              static_cast<unsigned long long>(notMade), kPoolWhy[g_pool.lastWhy.load()],
                          maskMs, drawMs, g_rainNow.load(), g_rainMoist.load(), g_rainPools.load(), known, g_feet.load(), g_playerX.load(), g_playerY.load(),
                          static_cast<unsigned long long>(g_pool.copies.load()), static_cast<unsigned long long>(g_pool.refused.load()));
            logInfo(line);
            const uint32_t fr = std::max(1u, g_ceil.frames.exchange(0));
            const uint32_t here = g_ceil.here.load();
            int waysHere = 0;
            for (int k = 0; k < 8; ++k) waysHere += (here >> k) & 1u;
            std::snprintf(line, sizeof line,
                "  CEILINGS %s: %u rays | places %u outside, %u not (%u of them high but shut in, %u with a roof no ray meets) | the game says %s | %.3f ms a frame on the game thread | above the player %u m (255: nothing), %d of 8 ways out",
                          g_ceil.state.load() == 1 ? "asked" : g_ceil.state.load() == 2 ? "not possible" : "not begun",
                              g_ceil.rays.exchange(0), g_ceil.open.exchange(0),
                          g_ceil.covered.exchange(0), g_ceil.shut.exchange(0), g_ceil.unseen.exchange(0),
                              g_gameInside.load() == 1 ? "inside" : g_gameInside.load() == 0 ? "outside" : "nothing", g_ceil.microseconds.exchange(0) / 1000.0 / fr, here >> 8, waysHere);
            logInfo(line);
            std::snprintf(line, sizeof line,
                "  GROUND found at %u places, not at %u; under the player right %u times, wrong %u"
                " | all that lies ahead was known %u times | the ground %.2f | answers changed: outside or not %u, height %u, kept %u, doubted at first %u | found higher up %u",
                          g_ceil.ground.exchange(0), g_ceil.noGround.exchange(0), g_ceil.rightGround, g_ceil.wrongGround, g_ceil.ahead.exchange(0),
                          groundLevel(), g_ceil.turned.exchange(0), g_ceil.moved.exchange(0), g_ceil.fell.exchange(0),
                          g_ceil.doubted.exchange(0), g_ceil.higher.exchange(0));
            logInfo(line);
            if (g_pool.backMap && g_pool.backAt.load() > 1) {
                uint32_t b[16];
                std::memcpy(b, g_pool.backMap, sizeof b);
                float f[16];
                std::memcpy(f, b, sizeof f);
                std::snprintf(line, sizeof line,
                    "  ROOF MAP from %.2f %.2f, known %u, the game's %ux%u, copy %u | area %.5f %.5f %.3f %.3f | fits the player's height as it is %u, turned %u | highest at the camera %.2f m (or minus that) | it has something in %.1f %% of the places, water %.2f",
                              f[0], f[1], b[3], b[12], b[13], b[15], f[4], f[5], f[6], f[7], b[8], b[9], f[14], g_rainShare.load() * 100, g_poolShare.load());
                logInfo(line);
            }
        }
        // For the menu, ms of every picture, also those a step was not made in. What both need (the scene's copy, the mask) stands
        // with the puddles when they want it, but with the floors while the water rests.
        const double pictures = static_cast<double>(std::max<uint64_t>({ran + skipped, masks + notMade, 1}));
        const auto each = [&](double ms, uint64_t times) { return ms * std::min(static_cast<double>(times) / pictures, 1.0); };
        const bool water = g_puddlesOn.load() != 0, outside = poolAmount() >= 0.02f, floors = g_floors.load() != 0;
        const double copyEach = each(copyMs, cn), poolEach = each(maskMs, mn) + each(drawMs, dn);
        const double up = floors ? 1.0 - std::min(static_cast<double>(rested) / pictures, 1.0) : 1.0;
        const double shared = ((water ? copyEach : 0.0) + (outside ? poolEach : 0.0)) * up;
        g_pubPudMs.store(static_cast<float>(each(pudMs, n) + each(lookMs, ln) + shared), std::memory_order_relaxed);
        g_pubFloorMs.store(floors ? static_cast<float>(each(floorMs, fn) + copyEach + poolEach - shared) : 0.0f, std::memory_order_relaxed);
    }

    if (g_abReset.exchange(false, std::memory_order_acq_rel)) {   // a setting changed, measure anew
        g_mapMs = 0;
        std::memset(g_partSum, 0, sizeof g_partSum);
        std::memset(g_partN, 0, sizeof g_partN);
        for (auto& v : g_pubPart) v.store(0.0f, std::memory_order_relaxed);
        g_abKnown.store(false, std::memory_order_relaxed);
        g_pubCoarseNet.store(0.0f, std::memory_order_relaxed);
        g_pubCoarseBursts.store(0.0f, std::memory_order_relaxed);
    }
    if (hasScene) coarseParts();
    if (hasScene) logLight();
    if (g_coarse.load() && hasScene && grpFrames > 0) {
        char vl[560];
        std::snprintf(vl, sizeof vl, "  COARSE SHADING %s: G-buffer %.2f ms on the card | %.1f fps | rate set %llu times, no list5 %llu%s",
                      kCoarseNear[g_coarse.load()].name, grpAvg[1] + grpAvg[2] + grpAvg[3] + grpAvg[4], fps,
                      static_cast<unsigned long long>(g_vrsSet.exchange(0)), static_cast<unsigned long long>(g_vrsNoList5.exchange(0)),
                      vrsMapNote().c_str());
        logInfo(vl);
    }
    if (hasScene && grpFrames > 0) {
        double elemSum = 0.0;
        for (size_t g = 0; g <= kGrpCount; ++g) elemSum += grpAvg[g];
        std::snprintf(
            buf, sizeof buf,
            "  ELEM sum=%.2f (%.1f calls/f, n=%llu): depth=%.2f gbuf=%.2f disc=%.2f vel=%.2f vdisc=%.2f decal=%.2f holo=%.2f trans=%.2f other=%.2f",
            elemSum, grpCallsPerFrame, static_cast<unsigned long long>(grpFrames),
            grpAvg[0], grpAvg[1], grpAvg[2], grpAvg[3], grpAvg[4], grpAvg[5], grpAvg[6], grpAvg[7], grpAvg[8]);
        logInfo(buf);
    }

    const size_t limit = std::min(active.size(), kMaxLines);
    for (size_t i = 0; i < limit; ++i) {
        const Row& row = active[i];
        std::snprintf(buf, sizeof buf, "  %s\t%.4f\t%.4f\t%u\t%llu",
                      row.name.c_str(), row.ema, row.last, row.calls, static_cast<unsigned long long>(row.dFrames));
        logInfo(buf);
    }
}

}  // namespace
