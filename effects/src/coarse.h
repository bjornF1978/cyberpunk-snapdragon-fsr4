// npu-fsr4 effects: coarse shading: the map by distance, and the light's map.
#pragma once

namespace {

// every 8th map copied to the processor, its rates counted (read 8 maps later). For any map of ours.
struct RateCount {
    ID3D12Resource* hist = nullptr;
    const uint8_t* histMap = nullptr;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT histFp{};
    uint32_t histW = 0, histH = 0;
    bool histPending = false;
    uint64_t runs = 0;              // the recording thread only
    std::mutex histMtx;
    uint64_t rates[16] = {};
};
void rateCount(RateCount& c, ID3D12GraphicsCommandList* cl, ID3D12Device* dev, OwnTex& map, uint32_t tw, uint32_t th) {
    if (c.runs++ % 8 != 0) return;
    if (c.histPending && c.histMap && c.histW == tw && c.histH == th) {
        uint64_t r[16] = {};
        for (uint32_t y = 0; y < th; ++y) {
            const uint8_t* row = c.histMap + c.histFp.Offset + static_cast<size_t>(y) * c.histFp.Footprint.RowPitch;
            for (uint32_t x = 0; x < tw; ++x) ++r[row[x] & 15u];
        }
        std::lock_guard<std::mutex> lock(c.histMtx);
        for (int i = 0; i < 16; ++i) c.rates[i] += r[i];
    }
    c.histPending = false;
    if (!c.hist || c.histW != tw || c.histH != th) {
        if (c.hist) g_host->retire(c.hist);
        c.hist = nullptr;
        c.histMap = nullptr;
        const D3D12_RESOURCE_DESC md = map.res->GetDesc();
        UINT64 total = 0;
        dev->GetCopyableFootprints(&md, 0, 1, 0, &c.histFp, nullptr, nullptr, &total);
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = total;
        rd.Height = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        void* p = nullptr;
        if (total && SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                            IID_PPV_ARGS(&c.hist))) &&
            SUCCEEDED(c.hist->Map(0, nullptr, &p)) && p) {
            c.histMap = static_cast<const uint8_t*>(p);
            c.histW = tw;
            c.histH = th;
        } else if (c.hist) {
            g_host->retire(c.hist);
            c.hist = nullptr;
        }
    }
    if (c.histMap) {
        ownTransition(cl, map, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
        dst.pResource = c.hist;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = c.histFp;
        src.pResource = map.res;
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src.SubresourceIndex = 0;
        cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        c.histPending = true;
    }
}
std::array<double, 5> rateShares(RateCount& c) {   // per cent since the last look: 1x1 (and 1x2), 2x1, 2x2, 4x2 and 2x4, 4x4
    uint64_t r[16] = {}, all = 0;
    {
        std::lock_guard<std::mutex> lock(c.histMtx);
        std::memcpy(r, c.rates, sizeof r);
        std::memset(c.rates, 0, sizeof c.rates);
    }
    for (uint64_t v : r) all += v;
    const auto pc = [&](uint64_t v) { return all ? 100.0 * static_cast<double>(v) / static_cast<double>(all) : 0.0; };
    return {pc(r[0x0]), pc(r[0x4] + r[0x1]), pc(r[0x5]), pc(r[0x6] + r[0x9]), pc(r[0xA])};
}

// the coarse shading map by distance (vrs_map.hlsl), after the sun's shadow mask on the direct list
struct VrsMap {
    std::mutex initMtx;
    std::atomic<bool> ready{false}, failed{false};
    ID3D12RootSignature* rs = nullptr;
    ID3D12PipelineState* pso = nullptr;
    OwnTex map;
    uint32_t tw = 0, th = 0;
    rg_handle flowDepth = 0, flowVel = 0, wrap = 0;   // the motion vectors
    RateCount count;
    OwnTex cars;                    // for the moving group, full where people are
    std::atomic<float> scale{1};    // of the distances
    std::atomic<bool> looks{false}; // lit signs and print are looked for
    std::atomic<uint64_t> ran{0}, skipped{0};
    std::atomic<int> lastWhy{0};
};
VrsMap g_vmap;
const char* const kVmapWhy[] = {"ran", "no depth", "no camera", "memory", "state", "descriptors", "setup", "not a direct list"};

std::string vrsMapNote() {
    const std::array<double, 5> r = rateShares(g_vmap.count);
    uint64_t n = 0;
    const double ms = timerTake(g_vmapTime, &n);
    if (n) {
        g_mapMs = ms;
        g_pubNearMap.store(static_cast<float>(ms), std::memory_order_relaxed);
    }
    char b[360];
    std::snprintf(b, sizeof b,
        " | map made %llu, not %llu (last: %s), %ux%u tiles, %.3f ms on the card (%llu timed) | tiles 1x1 %.0f%%, 2x1 %.0f%%, 2x2 %.0f%%, 4x2/2x4 %.0f%%, 4x4 %.0f%% | signs and print %s | distances x%.2f",
                  static_cast<unsigned long long>(g_vmap.ran.exchange(0)), static_cast<unsigned long long>(g_vmap.skipped.exchange(0)),
                  kVmapWhy[g_vmap.lastWhy.load()], g_vmap.tw, g_vmap.th, ms, static_cast<unsigned long long>(n),
                  r[0], r[1], r[2], r[3], r[4], g_vmap.looks.load(std::memory_order_relaxed) ? "kept sharp" : "not seen",
                      g_vmap.scale.load(std::memory_order_relaxed));
    return b;
}

int vmapRun(ID3D12GraphicsCommandList* cl) {
    if (cl->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return 7;   // SHADING_RATE_SOURCE needs a direct list
    auto* dev = static_cast<ID3D12Device*>(g_host->device());
    if (!dev) return 6;
    if (!g_vmap.ready.load(std::memory_order_acquire)) {
        if (g_vmap.failed.load()) return 6;
        std::lock_guard<std::mutex> lock(g_vmap.initMtx);
        if (!g_vmap.ready.load()) {
            bool ok = SUCCEEDED(dev->CreateRootSignature(0, kVrsMap, sizeof(kVrsMap), IID_PPV_ARGS(&g_vmap.rs)));
            D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
            pd.pRootSignature = g_vmap.rs;
            pd.CS = {kVrsMap, sizeof(kVrsMap)};
            ok = ok && SUCCEEDED(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&g_vmap.pso)));
            if (!ok) { g_vmap.failed.store(true); return 6; }
            g_vmap.ready.store(true, std::memory_order_release);
        }
    }
    uint32_t gid = 0;
    auto* depth = static_cast<ID3D12Resource*>(g_host->flow_texture(g_vmap.flowDepth, &gid));
    if (!depth) return 1;
    float cb[700] = {};
    uint32_t cbSize = 0;
    if (!g_host->engine_block(RG_ENGINE_CB12, cb, sizeof cb, &cbSize) || cbSize < 432) return 2;
    const float nearZ = cb[424 / 4];
    if (!(nearZ > 0.001f && nearZ < 1.0f)) return 2;
    const D3D12_RESOURCE_DESC dd = depth->GetDesc();
    const uint32_t tw = static_cast<uint32_t>((dd.Width + 7) / 8), th = (dd.Height + 7) / 8;
    if (!g_vmap.map.res || tw != g_vmap.tw || th != g_vmap.th) {
        if (g_vmap.map.res) {
            g_vrsMapLive.store(nullptr, std::memory_order_release);
            g_host->retire(g_vmap.map.res);
            g_vmap.map.res = nullptr;
            g_vrsCarsLive.store(nullptr, std::memory_order_release);
            if (g_vmap.cars.res) g_host->retire(g_vmap.cars.res);
            g_vmap.cars.res = nullptr;
        }
        D3D12_RESOURCE_DESC like = dd;
        like.Width = tw;
        like.Height = th;
        if (!ownMake(dev, g_vmap.map, like, DXGI_FORMAT_R8_UINT, true)) { g_vmap.map.res = nullptr; return 3; }
        if (!ownMake(dev, g_vmap.cars, like, DXGI_FORMAT_R8_UINT, true)) { g_vmap.cars.res = nullptr; return 3; }
        g_vmap.tw = tw;
        g_vmap.th = th;
    }
    timerBegin(g_vmapTime, cl);   // with the barriers for the depth and the motion vectors
    if (!g_host->flow_transition(g_vmap.flowDepth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)) { timerEnd(g_vmapTime, cl); return 4; }
    rg_descriptors ds{};
    if (!g_host->gpu_descriptors(7, &ds) || ds.count < 7) { timerEnd(g_vmapTime, cl); return 5; }
    // the material and the colour, to keep lit signs, screens and print sharp
    ID3D12Resource* look[2] = {static_cast<ID3D12Resource*>(g_host->flow_texture(g_pool.flowG[0], &gid)),
        static_cast<ID3D12Resource*>(g_host->flow_texture(g_pool.flowG[2], &gid))};
    bool looks = g_coarse.load(std::memory_order_relaxed) != 0;
    for (int i = 0; i < 2 && looks; ++i) {
        looks = look[i] != nullptr;
        if (!looks) break;
        const D3D12_RESOURCE_DESC gd = look[i]->GetDesc();
        looks = typedOf(gd.Format) == (i ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R10G10B10A2_UNORM) && gd.Width == dd.Width
            && gd.Height == dd.Height && gd.SampleDesc.Count == 1;
    }
    looks = looks && g_host->flow_transition(g_pool.flowG[0], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
        && g_host->flow_transition(g_pool.flowG[2], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    g_vmap.looks.store(looks, std::memory_order_relaxed);
    ID3D12Resource* people = nullptr;   // this very picture's mask, made while the game drew its surfaces
    if (carsOnly()) {
        std::lock_guard<std::mutex> lock(g_ppl.mtx);
        if (g_ppl.out.res && GetTickCount64() - g_ppl.tick.load(std::memory_order_acquire) < 100) people = g_ppl.out.res;
    }
    const auto at = [&](uint32_t i) { return D3D12_CPU_DESCRIPTOR_HANDLE{static_cast<SIZE_T>(ds.cpu + uint64_t(i) * ds.increment)}; };
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    sv.Format = typedOf(dd.Format);
    dev->CreateShaderResourceView(depth, &sv, at(0));
    dev->CreateShaderResourceView(nullptr, &sv, at(1));   // the motion vectors were here
    D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
    uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    uv.Format = DXGI_FORMAT_R8_UINT;
    dev->CreateUnorderedAccessView(g_vmap.map.res, nullptr, &uv, at(5));
    dev->CreateUnorderedAccessView(g_vmap.cars.res, nullptr, &uv, at(6));
    sv.Format = DXGI_FORMAT_R8G8_UNORM;
    dev->CreateShaderResourceView(people, &sv, at(2));
    for (uint32_t i = 0; i < 2; ++i) {
        sv.Format = i ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R10G10B10A2_UNORM;
        dev->CreateShaderResourceView(looks ? look[i] : nullptr, &sv, at(3 + i));
    }
    ownTransition(cl, g_vmap.map, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (people) ownTransition(cl, g_vmap.cars, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const auto& near_ = kCoarseNear[g_coarse.load(std::memory_order_relaxed)];
    // a point of a picture half as high covers twice as much of the screen: the distances follow the height
    const float scale = std::clamp(static_cast<float>(dd.Height) / 720.0f, 0.5f, 2.0f);
    g_vmap.scale.store(scale, std::memory_order_relaxed);
    const float consts[10] = {static_cast<float>(dd.Width), static_cast<float>(dd.Height), nearZ, near_.to2x2 * scale, near_.to2x1 * scale,
                              static_cast<float>(tw), static_cast<float>(th), near_.to4x4 * scale, people ? 1.0f : 0.0f, looks ? 1.0f : 0.0f};
    cl->SetComputeRootSignature(g_vmap.rs);
    cl->SetComputeRoot32BitConstants(0, 10, consts, 0);
    cl->SetComputeRootDescriptorTable(1, D3D12_GPU_DESCRIPTOR_HANDLE{ds.gpu});
    cl->SetPipelineState(g_vmap.pso);
    cl->Dispatch((tw + 7) / 8, (th + 7) / 8, 1);
    rateCount(g_vmap.count, cl, dev, g_vmap.map, tw, th);
    ownTransition(cl, g_vmap.map, D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE);
    timerEnd(g_vmapTime, cl);
    g_vrsMapLive.store(g_vmap.map.res, std::memory_order_release);
    if (people) ownTransition(cl, g_vmap.cars, D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE);
    g_vrsCarsLive.store(people ? g_vmap.cars.res : nullptr, std::memory_order_release);   // no mask: the moving group stays full
    return 0;
}

// THE LIGHT COARSE WHERE IT DOES NOT SHOW (light_map.hlsl). RenderLightsIntegrate runs twice a picture, right after the
// reflections on the same list: first the global illumination (a chequered draw: never coarse), then the draw that puts the
// light together. The map for it is made just before, from this picture's own G-buffer and how light the last one was.
struct LightMap {
    std::mutex initMtx, brightMtx;
    std::atomic<bool> ready{false}, failed{false};
    ID3D12RootSignature* rs = nullptr;
    ID3D12PipelineState *brightPso = nullptr, *mapPso = nullptr;
    OwnTex bright, map;
    std::atomic<uint32_t> brightRuns{0};    // since bright was made
    std::atomic<uint64_t> brightTick{0};
    uint32_t tw = 0, th = 0;
    std::atomic<ID3D12Resource*> live{nullptr};          // this picture's map
    std::atomic<uint32_t> calls{0}, callsThen{0};        // the light step's runs since the reflections; in the picture before
    RateCount count;
    std::atomic<uint64_t> ran{0}, skipped{0}, coarse{0};
    std::atomic<int> lastWhy{0};
};
LightMap g_light;
OwnTimer g_brightTime, g_lightMapTime, g_lightTime[3];   // the light's own draw: 0 full and 1 coarse in a burst, 2 else
thread_local int tls_light = 0;                          // the open light step: 1 timed, 2 also coarse; tls_lightKind which timer
thread_local int tls_lightKind = 0;
const char* const kLightWhy[] = {"ran", "no depth or G-buffer", "the G-buffer's kind", "memory", "state", "descriptors", "setup", "not a direct list"};

bool lightSetup(ID3D12Device* dev) {
    if (g_light.ready.load(std::memory_order_acquire)) return true;
    if (g_light.failed.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lock(g_light.initMtx);
    if (g_light.ready.load()) return true;
    if (g_light.failed.load()) return false;
    bool ok = SUCCEEDED(dev->CreateRootSignature(0, kLight_main, sizeof(kLight_main), IID_PPV_ARGS(&g_light.rs)));
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
    pd.pRootSignature = g_light.rs;
    pd.CS = {kLight_main, sizeof(kLight_main)};
    ok = ok && SUCCEEDED(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&g_light.mapPso)));
    pd.CS = {kLight_bright, sizeof(kLight_bright)};
    ok = ok && SUCCEEDED(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&g_light.brightPso)));
    if (!ok) {
        g_light.failed.store(true, std::memory_order_release);
        logWarn("Coarse light: the pipelines could not be made; the light stays full.");
        return false;
    }
    g_light.ready.store(true, std::memory_order_release);
    logInfo("Coarse light: pipelines ready.");
    return true;
}

// Late in each picture: how light each 16x16 points of it are, for the next one.
uint32_t lightBright(const rg_node_info* info) {
    if (!g_coarseLight.load(std::memory_order_acquire) || !coarsePossible() || !info || !info->cmdlist || !g_host || info->view != 0) return 0;
    auto* cl = static_cast<ID3D12GraphicsCommandList*>(info->cmdlist);
    auto* dev = static_cast<ID3D12Device*>(g_host->device());
    uint32_t gid = 0;
    auto* sc = static_cast<ID3D12Resource*>(g_host->flow_texture(g_pud.flowScene, &gid));
    if (!dev || !sc || !lightSetup(dev)) return 0;
    const D3D12_RESOURCE_DESC d = sc->GetDesc();
    if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || d.SampleDesc.Count != 1) return 0;
    const uint32_t bw = static_cast<uint32_t>((d.Width + 15) / 16), bh = (d.Height + 15) / 16;
    std::lock_guard<std::mutex> lock(g_light.brightMtx);
    if (g_light.bright.res) {
        const D3D12_RESOURCE_DESC b = g_light.bright.res->GetDesc();
        if (b.Width != bw || b.Height != bh) {
            g_host->retire(g_light.bright.res);
            g_light.bright.res = nullptr;
        }
    }
    if (!g_light.bright.res) {
        D3D12_RESOURCE_DESC like = d;
        like.Width = bw;
        like.Height = bh;
        g_light.brightRuns.store(0, std::memory_order_release);
        if (!ownMake(dev, g_light.bright, like, DXGI_FORMAT_R16_FLOAT, true)) { g_light.bright.res = nullptr; return 0; }
    }
    if (!g_host->flow_transition(g_pud.flowScene, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)) return 0;
    rg_descriptors ds{};
    if (!g_host->gpu_descriptors(9, &ds) || ds.count < 9) return RG_PASS_TOUCHED_STATE;
    const auto at = [&](uint32_t i) { return D3D12_CPU_DESCRIPTOR_HANDLE{static_cast<SIZE_T>(ds.cpu + uint64_t(i) * ds.increment)}; };
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    sv.Format = typedOf(d.Format);
    for (uint32_t i = 0; i < 7; ++i) dev->CreateShaderResourceView(i == 1 ? sc : nullptr, &sv, at(i));
    D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
    uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    uv.Format = DXGI_FORMAT_R8_UINT;
    dev->CreateUnorderedAccessView(nullptr, nullptr, &uv, at(7));
    uv.Format = DXGI_FORMAT_R16_FLOAT;
    dev->CreateUnorderedAccessView(g_light.bright.res, nullptr, &uv, at(8));
    timerBegin(g_brightTime, cl);
    ownTransition(cl, g_light.bright, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const float c[10] = {static_cast<float>(d.Width), static_cast<float>(d.Height), static_cast<float>(bw), static_cast<float>(bh)};
    cl->SetComputeRootSignature(g_light.rs);
    cl->SetPipelineState(g_light.brightPso);
    cl->SetComputeRoot32BitConstants(0, 10, c, 0);
    cl->SetComputeRootDescriptorTable(1, D3D12_GPU_DESCRIPTOR_HANDLE{ds.gpu});
    cl->Dispatch((bw + 7) / 8, (bh + 7) / 8, 1);
    ownTransition(cl, g_light.bright, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);   // always left so: the map reads it from another thread
    timerEnd(g_brightTime, cl);
    g_light.brightRuns.fetch_add(1, std::memory_order_release);
    g_light.brightTick.store(GetTickCount64(), std::memory_order_release);
    return RG_PASS_TOUCHED_STATE;
}

int lightMapRun(ID3D12GraphicsCommandList* cl) {
    if (cl->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return 7;
    auto* dev = static_cast<ID3D12Device*>(g_host->device());
    if (!dev || !lightSetup(dev)) return 6;
    uint32_t gid = 0;
    const rg_handle flows[5] = {g_vmap.flowDepth, g_pool.flowG[0], g_pool.flowG[1], g_pool.flowG[2], g_vmap.flowVel};
    ID3D12Resource* tex[5];
    for (int i = 0; i < 5; ++i) if ((tex[i] = static_cast<ID3D12Resource*>(g_host->flow_texture(flows[i], &gid))) == nullptr) return 1;
    const D3D12_RESOURCE_DESC dd = tex[0]->GetDesc();
    for (int i = 1; i < 4; ++i) {
        const D3D12_RESOURCE_DESC g = tex[i]->GetDesc();
        if (typedOf(g.Format) != (i == 3 ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R10G10B10A2_UNORM) || g.Width != dd.Width || g.Height != dd.Height ||
            g.SampleDesc.Count != 1) return 2;
    }
    float cb[700] = {};                                  // the camera's scale, for what people wear
    uint32_t cbSize = 0;
    const bool camera = g_host->engine_block(RG_ENGINE_CB12, cb, sizeof cb, &cbSize) && cbSize >= 432;
    const float nearZ = camera && cb[424 / 4] > 0.001f && cb[424 / 4] < 1.0f ? cb[424 / 4] : 1.0f;
    const float py = camera && cb[228 / 4] > 0.2f && cb[228 / 4] < 40.0f && nearZ < 1.0f ? cb[228 / 4] : 0.0f;   // 0: only the mask itself
    const uint32_t tw = static_cast<uint32_t>((dd.Width + 7) / 8), th = (dd.Height + 7) / 8;
    if (!g_light.map.res || tw != g_light.tw || th != g_light.th) {
        if (g_light.map.res) g_host->retire(g_light.map.res);
        g_light.map.res = nullptr;
        D3D12_RESOURCE_DESC like = dd;
        like.Width = tw;
        like.Height = th;
        if (!ownMake(dev, g_light.map, like, DXGI_FORMAT_R8_UINT, true)) { g_light.map.res = nullptr; return 3; }
        g_light.tw = tw;
        g_light.th = th;
    }
    ID3D12Resource* bright = nullptr;
    {   // made in an earlier picture (this one's comes later on the card), and of the same size
        std::lock_guard<std::mutex> lock(g_light.brightMtx);
        if (g_light.bright.res && g_light.brightRuns.load(std::memory_order_acquire) >= 2
            && GetTickCount64() - g_light.brightTick.load(std::memory_order_acquire) < 500 &&
            g_light.bright.res->GetDesc().Width == (tw + 1) / 2 && g_light.bright.res->GetDesc().Height == (th + 1) / 2) bright = g_light.bright.res;
    }
    timerBegin(g_lightMapTime, cl);
    bool moved = true;
    for (int i = 0; i < 5; ++i) moved = moved && g_host->flow_transition(flows[i], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    rg_descriptors ds{};
    ID3D12Resource* people = nullptr;                    // this very picture's mask
    {
        std::lock_guard<std::mutex> lock(g_ppl.mtx);
        if (g_ppl.out.res && GetTickCount64() - g_ppl.tick.load(std::memory_order_acquire) < 100) people = g_ppl.out.res;
    }
    if (!moved || !g_host->gpu_descriptors(9, &ds) || ds.count < 9) { timerEnd(g_lightMapTime, cl); return moved ? 5 : 4; }
    const auto at = [&](uint32_t i) { return D3D12_CPU_DESCRIPTOR_HANDLE{static_cast<SIZE_T>(ds.cpu + uint64_t(i) * ds.increment)}; };
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    for (uint32_t i = 0; i < 4; ++i) {
        sv.Format = typedOf(tex[i]->GetDesc().Format);
        dev->CreateShaderResourceView(tex[i], &sv, at(i));
    }
    sv.Format = typedOf(tex[4]->GetDesc().Format);
    dev->CreateShaderResourceView(tex[4], &sv, at(5));
    sv.Format = DXGI_FORMAT_R16_FLOAT;
    dev->CreateShaderResourceView(bright, &sv, at(4));
    sv.Format = DXGI_FORMAT_R8G8_UNORM;
    dev->CreateShaderResourceView(people, &sv, at(6));
    D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
    uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    uv.Format = DXGI_FORMAT_R8_UINT;
    dev->CreateUnorderedAccessView(g_light.map.res, nullptr, &uv, at(7));
    uv.Format = DXGI_FORMAT_R16_FLOAT;
    dev->CreateUnorderedAccessView(nullptr, nullptr, &uv, at(8));
    ownTransition(cl, g_light.map, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const bool strong = g_coarseLight.load(std::memory_order_relaxed) == 2;
    const float c[10] = {static_cast<float>(dd.Width), static_cast<float>(dd.Height), static_cast<float>(tw), static_cast<float>(th),
                        strong ? 12.0f : 4.0f, strong ? 3.0f : 4.0f, bright ? 1.0f : 0.0f, nearZ, py * static_cast<float>(dd.Height) * 0.5f, 0};
    cl->SetComputeRootSignature(g_light.rs);
    cl->SetPipelineState(g_light.mapPso);
    cl->SetComputeRoot32BitConstants(0, 10, c, 0);
    cl->SetComputeRootDescriptorTable(1, D3D12_GPU_DESCRIPTOR_HANDLE{ds.gpu});
    cl->Dispatch((tw + 7) / 8, (th + 7) / 8, 1);
    rateCount(g_light.count, cl, dev, g_light.map, tw, th);
    ownTransition(cl, g_light.map, D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE);
    timerEnd(g_lightMapTime, cl);
    g_light.live.store(g_light.map.res, std::memory_order_release);
    return 0;
}

// Right after the reflections, so just before the light step: a new picture's count, and its map.
uint32_t onLightMap(const rg_node_info* info) {
    if (!info || !info->cmdlist || !g_host || info->view != 0) return 0;
    g_light.live.store(nullptr, std::memory_order_release);
    g_light.callsThen.store(g_light.calls.exchange(0, std::memory_order_acq_rel), std::memory_order_release);
    if (!g_coarseLight.load(std::memory_order_acquire) || !coarsePossible()) return 0;
    const int why = lightMapRun(static_cast<ID3D12GraphicsCommandList*>(info->cmdlist));
    (why == 0 ? g_light.ran : g_light.skipped).fetch_add(1, std::memory_order_relaxed);
    if (g_light.lastWhy.exchange(why, std::memory_order_relaxed) != why) {
        char buf[120];
        std::snprintf(buf, sizeof buf, "Coarse light's map: %s.", kLightWhy[why]);
        logInfo(buf);
    }
    return why == 0 || why == 4 || why == 5 ? RG_PASS_TOUCHED_STATE : 0;
}

uint32_t onLightBefore(void*, const rg_node_info* info) {
    tls_light = 0;
    if (!info || !info->cmdlist || !g_host || info->view != 0) return 0;
    // only the second of exactly two: were the game to run it some other way, the light stays as it is
    if (g_light.calls.fetch_add(1, std::memory_order_acq_rel) != 1 || g_light.callsThen.load(std::memory_order_acquire) != 2) return 0;
    auto* cl = static_cast<ID3D12GraphicsCommandList*>(info->cmdlist);
    if (cl->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return 0;
    const bool burst = g_abBurst.load(std::memory_order_relaxed);
    ID3D12Resource* map = g_light.live.load(std::memory_order_acquire);
    tls_light = 1;
    tls_lightKind = 2;
    if (map && g_coarseLight.load(std::memory_order_relaxed)) {
        if (g_abFull.load(std::memory_order_relaxed)) {
            tls_lightKind = 0;
        } else if (vrsImage(info, map)) {
            g_light.coarse.fetch_add(1, std::memory_order_relaxed);
            tls_light = 2;
            if (burst) tls_lightKind = 1;
        }
    }
    timerBegin(g_lightTime[tls_lightKind], cl);
    return 0;
}

uint32_t onLightAfter(void* user, const rg_node_info* info) {
    if (tls_light && info && info->cmdlist) {
        timerEnd(g_lightTime[tls_lightKind], static_cast<ID3D12GraphicsCommandList*>(info->cmdlist));
        if (tls_light == 2) vrsImage(info, nullptr);
    }
    tls_light = 0;
    return onCapAfter(user, info);
}

void logLight() {
    uint64_t n[3] = {}, mn = 0, bn = 0;
    double ms[3];
    for (int i = 0; i < 3; ++i) ms[i] = timerTake(g_lightTime[i], &n[i]);
    const double mapMs = timerTake(g_lightMapTime, &mn), brightMs = timerTake(g_brightTime, &bn);
    for (int k = 0; k < 2; ++k) {   // the burst's, for what it saves
        g_partSum[kPartLight][k] += ms[k] * static_cast<double>(n[k]);
        g_partN[kPartLight][k] += static_cast<double>(n[k]);
    }
    const uint64_t ran = g_light.ran.exchange(0), skipped = g_light.skipped.exchange(0), coarse = g_light.coarse.exchange(0);
    if (!g_coarseLight.load()) {
        g_lightMapMs = 0;
        g_pubLightMap.store(0, std::memory_order_relaxed);
        if (n[2]) {
            char off[120];
            std::snprintf(off, sizeof off, "  THE LIGHT'S LAST DRAW %.3f ms (%llu timed), never coarse", ms[2], static_cast<unsigned long long>(n[2]));
            logInfo(off);
        }
        return;
    }
    if (!ran && !skipped) return;
    if (mn) {
        g_lightMapMs = mapMs + (bn ? brightMs : 0.0);
        g_pubLightMap.store(static_cast<float>(g_lightMapMs), std::memory_order_relaxed);
    }
    const std::array<double, 5> r = rateShares(g_light.count);
    char line[420];
    std::snprintf(line, sizeof line,
        "  COARSE LIGHT (%s) map made %llu, not %llu (last: %s), used %llu, the light step ran %u times a picture"
        " | the light's draw %.3f ms (%llu timed)%s | map %.3f + brightness %.3f ms | tiles 1x1 %.0f%%, 2x1 %.0f%%, 2x2 %.0f%%",
                  g_coarseLight.load() == 2 ? "strong" : "light", static_cast<unsigned long long>(ran),
                      static_cast<unsigned long long>(skipped), kLightWhy[g_light.lastWhy.load()],
                  static_cast<unsigned long long>(coarse), g_light.callsThen.load(), n[2] ? ms[2] : ms[1], static_cast<unsigned long long>(n[2] ? n[2] : n[1]),
                  n[0] ? (", in full " + std::to_string(ms[0]).substr(0, 5)).c_str() : "", mapMs, brightMs, r[0], r[1], r[2]);
    logInfo(line);
}


// what each part of the coarse shading saves, from the peeks (see kPeekFirst); once for each snapshot.
void coarseParts() {
    static const char* const kNames[kPartCount] = {"surfaces", "people and cars", "decals", "light"};
    std::string line = "  COARSE PARTS, the step's own time full > coarse, before the maps:";
    double saved = 0;
    bool any = false;
    for (size_t i = 0; i < kPartCount; ++i) {
        double *sum = g_partSum[i], *n = g_partN[i];
        if (n[0] < kPeekNeed || n[1] < kPeekNeed) continue;
        const double f = sum[0] / n[0], c = sum[1] / n[1];
        g_pubPart[i].store(static_cast<float>(f - c), std::memory_order_relaxed);
        saved += f - c;
        any = true;
        char one[110];
        std::snprintf(one, sizeof one, " %s %.2f > %.2f (%+.2f, %.0f and %.0f) |", kNames[i], f, c, f - c, n[0], n[1]);
        line += one;
        if (n[0] > kPeekKeep) {   // the older ones count less and less
            const double keep = kPeekKeep / n[0];
            for (int k = 0; k < 2; ++k) { sum[k] *= keep; n[k] *= keep; }
        }
    }
    if (!any) return;
    const double net = saved - g_mapMs - g_lightMapMs;
    g_pubCoarseNet.store(static_cast<float>(net), std::memory_order_relaxed);
    g_pubCoarseBursts.store(1.0f, std::memory_order_relaxed);
    g_abKnown.store(true, std::memory_order_relaxed);
    char end[90];
    std::snprintf(end, sizeof end, " the maps %.2f = COARSE NET saves %+.2f ms", g_mapMs + g_lightMapMs, net);
    logInfo((line + end).c_str());
}

uint32_t onVrsMap(void*, const rg_node_info* info) {
    const uint32_t co = g_coarse.load(std::memory_order_acquire);
    if (co < 3 || !coarsePossible() || !info || !info->cmdlist || !g_host || info->view != 0) return 0;
    auto* cl = static_cast<ID3D12GraphicsCommandList*>(info->cmdlist);
    const int why = vmapRun(cl);
    (why == 0 ? g_vmap.ran : g_vmap.skipped).fetch_add(1, std::memory_order_relaxed);
    if (g_vmap.lastWhy.exchange(why, std::memory_order_relaxed) != why) {
        char buf[120];
        std::snprintf(buf, sizeof buf, "Coarse shading map: %s.", kVmapWhy[why]);
        logInfo(buf);
    }
    return why == 0 || why == 4 ? RG_PASS_TOUCHED_STATE : 0;
}

}  // namespace
