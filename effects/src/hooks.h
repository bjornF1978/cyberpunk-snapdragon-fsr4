// npu-fsr4 effects: everything is connected to REDGraph here, once, when it is ready.
#pragma once

namespace {

uint32_t onPuddleCopy(void*, const rg_node_info* info) {
    const uint32_t touched = lightBright(info);
    return puddleCopy(info) | touched;
}

uint32_t onPuddleRun(void*, const rg_node_info* info) {
    // the coarse shading map is made here: after the game's reflections, on the direct list, every frame
    uint32_t mapState = onVrsMap(nullptr, info);
    mapState |= onLightMap(info);
    if (!info || !info->cmdlist || !g_host || info->view != 0) return mapState;
    if (!roofWanted()) {
        waterOff();
        return mapState;
    }
    auto* cl = static_cast<ID3D12GraphicsCommandList*>(info->cmdlist);
    const int why = pudRun(cl);
    roofBack(cl);
    if (why == 0) g_pud.ran.fetch_add(1, std::memory_order_relaxed);
    else g_pud.skipped.fetch_add(1, std::memory_order_relaxed);
    if (g_pud.lastWhy.exchange(why, std::memory_order_relaxed) != why) {
        char buf[160];
        std::snprintf(buf, sizeof buf, "Puddles: %s (on a %s list).", kPudWhy[why],
                      cl->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT ? "direct" : "compute");
        logInfo(buf);
    }
    return RG_PASS_TOUCHED_STATE;
}

void initHost(const rg_host* host, void*) {
    g_host = host;

    uint32_t ok = 0, handles = 0;
    std::string refused;
    const auto refuse = [&refused](const std::string& what, rg_handle answer) { refused += " " + what + "=" + std::to_string(static_cast<int>(answer)); };
    // By node: REDGraph has 4 handles for all plugins together, and three are asked for here.
    for (size_t i = 0; i < kEffectCount; ++i) {
        if (!kEffects[i].byNode) continue;
        const rg_handle h = host->node_remove(kEffects[i].cls, 0u);
        if (h <= 0) { refuse(kEffects[i].shortName, h); continue; }
        g_rem[i] = h;
        ok |= 1u << i;
        ++handles;
        if (!kEffects[i].singleInstance) continue;
        g_probe[i].idx = i;                         // one instance per frame: a phase probe
        host->node_wrap(kEffects[i].cls, nullptr, &onPhaseAfter, &g_probe[i]);
    }

    // The shader way: every compute shader of the node can be swapped for an empty one, only inside that node.
    uint32_t patches = 0;
    std::array<uint32_t, kEffectCount> patchCount{};
    static const rg_blob nothing{kNothing, sizeof kNothing}, sharpening{kSharpening, sizeof kSharpening};
    for (const GameShader& s : kGameShaders) {
        const size_t i = s.effect;
        rg_patch_desc d{};
        char name[112];
        std::snprintf(name, sizeof name, "npu-fsr4: %s %s %.8s", kEffects[i].shortName,
                      i == kEffCas ? "off" : "half-rate", s.hash);
        d.name = _strdup(name);   // must live for the process
        d.stage = RG_STAGE_CS;
        for (size_t b = 0; b < 16; ++b) {
            d.hash[b] = static_cast<uint8_t>((hexNibble(s.hash[2 * b]) << 4) | hexNibble(s.hash[2 * b + 1]));
        }
        d.variants = i == kEffCas ? &sharpening : &nothing;
        d.variant_count = 1;
        d.initial_variant = -1;
        d.priority = 0;
        const rg_handle p = host->patch_register(&d);
        if (p > 0) {
            host->patch_scope(p, kEffects[i].cls);
            g_patch[i].patches.push_back(p);
            ++patches;
            ++patchCount[i];
        } else {
            refuse(std::string(kEffects[i].shortName) + ":" + std::string(s.hash, 8), p);
        }
    }
    for (size_t i = 0; i < kEffectCount; ++i) {
        if (g_patch[i].patches.empty()) continue;
        g_patch[i].idx = i;
        g_patch[i].wrap = host->node_wrap(kEffects[i].cls, &onPatchBefore, nullptr, &g_patch[i]);
        if (g_patch[i].wrap > 0) ok |= 1u << i;
        else refuse(std::string(kEffects[i].shortName) + "(wrap)", g_patch[i].wrap);
    }

    // Register RenderElements + 8 parent group wraps for GPU time breakdown.
    const rg_handle wElem = host->node_wrap("CRenderNode_RenderElements", &onElemBefore, &onElemAfter, nullptr);
    int grpOk = 0;
    for (size_t g = 0; g < kGrpCount; ++g) {
        if (host->node_wrap(kGroups[g].name, &onGroupBefore, &onGroupAfter,
                            reinterpret_cast<void*>(static_cast<uintptr_t>(g))) > 0) {
            ++grpOk;
        }
    }
    if (wElem <= 0) {
        g_tsFailed.store(true, std::memory_order_release);
    }
    g_frWrap = host->node_wrap(kFrameMarkNode, &onFrameMark, nullptr, nullptr);   // the GPU's frame time
    host->node_wrap("CRenderNode_RenderShadowCascade", &onCascadeBefore, &onCascadeAfter, nullptr);   // per cascade
    for (CapPoint* cp : g_capPoints) {
        for (AoCapTex& c : cp->tex) {
            char name[48];
            std::snprintf(name, sizeof name, "npu_fsr4_cap_%s", c.name);
            c.flow = host->flow_register(_strdup(name), c.hash);
        }
        cp->wrap = cp == &g_capLight ? host->node_wrap(cp->node, &onLightBefore, &onLightAfter, cp)   // the coarse light in the same wrap
                                     : host->node_wrap(cp->node, nullptr, &onCapAfter, cp);
    }
    g_aoCapViews.store(g_capLight.wrap > 0 ? 1u : 0u, std::memory_order_release);
    g_pud.flowScene = host->flow_register("npu_fsr4_pud_scene", kHashScene);
    g_pud.flowDepth = host->flow_register("npu_fsr4_pud_depth", kHashAoDepth);
    g_pud.flowNormals = host->flow_register("npu_fsr4_pud_normals", kHashFlatNormals);
    g_pud.flowVel = host->flow_register("npu_fsr4_pud_velocity", kHashVelocity);
    g_pud.flowCol = host->flow_register("npu_fsr4_pud_ssr_colour", kHashSsrOut1);
    g_pud.flowSure = host->flow_register("npu_fsr4_pud_ssr_sure", kHashSsrOut0);
    g_pud.wrapCopy = host->node_wrap("CRenderNode_PrepareFeedbackSSRBuffer_PostAA", nullptr, &onPuddleCopy, nullptr);
    g_pud.wrapRun = host->node_wrap("CRenderNode_ScreenSpaceReflections", nullptr, &onPuddleRun, nullptr);
    {   // puddles outside
        uint8_t hash[16];
        for (size_t b = 0; b < 16; ++b) hash[b] = static_cast<uint8_t>((hexNibble(kHashRainData[2 * b]) << 4) | hexNibble(kHashRainData[2 * b + 1]));
        g_pool.companion = host->companion_register("npu-fsr4: the roof map", hash, rg_blob{kPoolRoof, sizeof(kPoolRoof)});
        const float none[4] = {};
        g_pool.centre = host->cbuffer_create(256, 4, nullptr);
        if (g_pool.centre > 0) host->cbuffer_write(g_pool.centre, 0, none, sizeof none);
        g_pool.view = host->view_create(RG_KIND_UAV, 0, 1);
        const rg_handle owner[1] = {g_pool.companion};
        rg_lease_desc ld{};
        ld.stage = RG_STAGE_CS;
        ld.companions = owner;
        ld.companion_count = 1;
        ld.name = "npu_fsr4_roof_centre";
        ld.kind = RG_KIND_CBV;
        ld.reg = 11;
        ld.cbuffer = g_pool.centre;
        const rg_handle l1 = host->lease_register(&ld);
        ld.name = "npu_fsr4_roof_map";
        ld.kind = RG_KIND_UAV;
        ld.reg = 5;
        ld.cbuffer = 0;
        ld.view = g_pool.view;
        g_pool.lease = host->lease_register(&ld);
        g_pool.sub = host->dispatch_subscribe("npu-fsr4: the game's rain data", hash, &onFlatten, nullptr);
        g_pool.flowDepth = host->flow_register("npu_fsr4_pool_depth", kHashAoDepth);
        g_pool.flowG[0] = host->flow_register("npu_fsr4_pool_g0", kHashG0);
        g_pool.flowG[1] = host->flow_register("npu_fsr4_pool_g1", kHashG1);
        g_pool.flowG[2] = host->flow_register("npu_fsr4_pool_g2", kHashG2);
        g_pool.wrapMask = host->node_wrap("CRenderNode_ScreenSpaceRain", nullptr, &onAfterRain, nullptr);
        g_pool.wrapDraw = host->node_wrap("CRenderNode_EndRenderTargetsGBuffer", &onGbufferEnd, nullptr, nullptr);
        char pb[240];
        std::snprintf(pb, sizeof pb, "Puddles outside: companion %d, constants %d (lease %d), map view %d (lease %d), subscription %d, wraps %d and %d.",
                      g_pool.companion, g_pool.centre, l1, g_pool.view, g_pool.lease, g_pool.sub, g_pool.wrapMask, g_pool.wrapDraw);
        logInfo(pb);
        if (g_pool.companion <= 0 || g_pool.lease <= 0 || l1 <= 0) g_pool.companion = 0;   // never asked for then
    }
    g_vmap.flowDepth = host->flow_register("npu_fsr4_vrs_depth", kHashAoDepth);
    g_vmap.flowVel = host->flow_register("npu_fsr4_vrs_velocity", kHashVelocity);
    {   // made in onPuddleRun (the SSR node's after)
        char vb[120];
        std::snprintf(vb, sizeof vb, "Coarse shading map: made after the game's reflections (puddle wrap %d).", static_cast<int>(g_pud.wrapRun));
        logInfo(vb);
    }

    g_okMask.store(ok, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(g_ctrlMtx);
        recomputeEnabledLocked();
        logControlLocked("host-ready");
    }
    g_hostActive.store(1u, std::memory_order_release);

    const std::string sOk = formatMask(ok);
    std::string sPatch;
    for (size_t i = 0; i < kEffectCount; ++i) {
        if (!patchCount[i]) continue;
        if (!sPatch.empty()) sPatch.push_back(' ');
        sPatch += kEffects[i].shortName;
        sPatch += "=" + std::to_string(patchCount[i]);
    }
    char buf[768];
    std::snprintf(
        buf, sizeof buf,
        "ready=[%s] | node handles=%u shader variants=%u [%s] (%s) | wrap Elem=%d groups=%d/%zu mark=%d%s%s",
        sOk.c_str(), handles, patches, sPatch.c_str(), g_iniValid ? "settings.ini" : "defaults",
        wElem, grpOk, kGrpCount, static_cast<int>(g_frWrap), refused.empty() ? "" : " | REFUSED:", refused.c_str());
    logInfo(buf);
    host->log(RG_LOG_INFO, buf);
}

}  // namespace
