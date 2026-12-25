// npu-fsr4 effects: where the people are in the picture.
#pragma once

namespace {

// where the people are (people.hlsl). Between two lists the finished one is always ready to be read by compute shaders:
// npu-fsr4 copies it on its own list when it draws the same picture.
struct People {
    std::mutex mtx;                                      // out, as npu-fsr4 takes it from another thread
    std::atomic<bool> ready{false}, failed{false};
    ID3D12RootSignature* rs = nullptr;
    ID3D12PipelineState *down = nullptr, *blur = nullptr, *person = nullptr;
    OwnTex smallA, smallB, out;
    ID3D12Resource *counter = nullptr, *back = nullptr;
    const uint32_t* backMap = nullptr;
    std::atomic<uint64_t> tick{0}, made{0}, taken{0}, notMade{0};
    uint64_t runs = 0;                                   // the recording thread only
    std::atomic<int> lastWhy{0};
};
People g_ppl;
OwnTimer g_peopleTime;

bool peopleSetup(ID3D12Device* dev) {
    if (g_ppl.ready.load(std::memory_order_acquire)) return true;
    if (g_ppl.failed.load(std::memory_order_acquire)) return false;
    bool ok = SUCCEEDED(dev->CreateRootSignature(0, kPeople_down, sizeof(kPeople_down), IID_PPV_ARGS(&g_ppl.rs)));
    const auto make = [&](const void* code, size_t bytes, ID3D12PipelineState** pso) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
        d.pRootSignature = g_ppl.rs;
        d.CS = {code, bytes};
        ok = ok && SUCCEEDED(dev->CreateComputePipelineState(&d, IID_PPV_ARGS(pso)));
    };
    make(kPeople_down, sizeof(kPeople_down), &g_ppl.down);
    make(kPeople_blur, sizeof(kPeople_blur), &g_ppl.blur);
    make(kPeople_person, sizeof(kPeople_person), &g_ppl.person);
    g_ppl.counter = ownBuffer(dev, 16, false);
    g_ppl.back = ownBuffer(dev, 16, true);
    void* p = nullptr;
    ok = ok && g_ppl.counter && g_ppl.back && SUCCEEDED(g_ppl.back->Map(0, nullptr, &p));
    g_ppl.backMap = static_cast<const uint32_t*>(p);
    if (!ok) {
        g_ppl.failed.store(true, std::memory_order_release);
        logWarn("Where the people are: the pipelines could not be made.");
        return false;
    }
    g_ppl.ready.store(true, std::memory_order_release);
    return true;
}

int peopleRun(ID3D12GraphicsCommandList* cl) {           // 0 or a place in kPoolWhy
    if (cl->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return 9;
    auto* dev = static_cast<ID3D12Device*>(g_host->device());
    if (!dev || !peopleSetup(dev)) return 3;
    uint32_t gid = 0;
    auto* depth = static_cast<ID3D12Resource*>(g_host->flow_texture(g_pool.flowDepth, &gid));
    auto* g0 = static_cast<ID3D12Resource*>(g_host->flow_texture(g_pool.flowG[0], &gid));
    auto* g1 = static_cast<ID3D12Resource*>(g_host->flow_texture(g_pool.flowG[1], &gid));
    if (!depth || !g0 || !g1) return 4;
    const D3D12_RESOURCE_DESC dd = depth->GetDesc();
    if (typedOf(g0->GetDesc().Format) != DXGI_FORMAT_R10G10B10A2_UNORM || typedOf(g1->GetDesc().Format) != DXGI_FORMAT_R10G10B10A2_UNORM ||
        g0->GetDesc().Width != dd.Width || g0->GetDesc().Height != dd.Height || dd.SampleDesc.Count != 1) return 10;
    const int w = static_cast<int>(dd.Width), h = static_cast<int>(dd.Height), sw = (w + 7) / 8, sh = (h + 7) / 8;
    std::lock_guard<std::mutex> lock(g_ppl.mtx);
    if (g_ppl.out.res && (g_ppl.out.res->GetDesc().Width != static_cast<UINT64>((w + 1) / 2)
        || g_ppl.out.res->GetDesc().Height != static_cast<UINT>((h + 1) / 2) ||
                          g_ppl.smallA.res->GetDesc().Width != static_cast<UINT64>(sw) || g_ppl.smallA.res->GetDesc().Height != static_cast<UINT>(sh))) {
        for (OwnTex* t : {&g_ppl.smallA, &g_ppl.smallB, &g_ppl.out}) {
            if (t->res) g_host->retire(t->res);
            t->res = nullptr;
        }
        g_ppl.tick.store(0, std::memory_order_release);
    }
    if (!g_ppl.out.res) {
        D3D12_RESOURCE_DESC like = dd;
        like.Width = static_cast<UINT64>(sw);
        like.Height = static_cast<UINT>(sh);
        bool ok = ownMake(dev, g_ppl.smallA, like, DXGI_FORMAT_R16G16_FLOAT, true) && ownMake(dev, g_ppl.smallB, like, DXGI_FORMAT_R16G16_FLOAT, true);
        like.Width = static_cast<UINT64>((w + 1) / 2);
        like.Height = static_cast<UINT>((h + 1) / 2);
        ok = ok && ownMake(dev, g_ppl.out, like, DXGI_FORMAT_R8G8_UNORM, true);
        if (!ok) {
            for (OwnTex* t : {&g_ppl.smallA, &g_ppl.smallB, &g_ppl.out}) {
                if (t->res) t->res->Release();
                t->res = nullptr;
            }
            return 6;
        }
    }
    timerBegin(g_peopleTime, cl);
    const bool moved = g_host->flow_transition(g_pool.flowDepth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) &&
                       g_host->flow_transition(g_pool.flowG[0], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) &&
                       g_host->flow_transition(g_pool.flowG[1], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    rg_descriptors ds{};
    if (!moved || !g_host->gpu_descriptors(20, &ds) || ds.count < 20) { timerEnd(g_peopleTime, cl); return moved ? 8 : 7; }
    ID3D12Resource* const from[4] = {nullptr, g_ppl.smallA.res, g_ppl.smallB.res, g_ppl.smallA.res};
    ID3D12Resource* const to[4] = {g_ppl.smallA.res, g_ppl.smallB.res, g_ppl.smallA.res, g_ppl.out.res};
    for (uint32_t s = 0; s < 4; ++s) {
        const auto at = [&](uint32_t i) { return D3D12_CPU_DESCRIPTOR_HANDLE{static_cast<SIZE_T>(ds.cpu + uint64_t(s * 5 + i) * ds.increment)}; };
        D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sv.Texture2D.MipLevels = 1;
        sv.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
        dev->CreateShaderResourceView(g0, &sv, at(0));
        dev->CreateShaderResourceView(g1, &sv, at(1));
        sv.Format = typedOf(dd.Format);
        dev->CreateShaderResourceView(depth, &sv, at(2));
        sv.Format = DXGI_FORMAT_R16G16_FLOAT;
        dev->CreateShaderResourceView(from[s], &sv, at(3));
        D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
        uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        uv.Format = s == 3 ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R16G16_FLOAT;
        dev->CreateUnorderedAccessView(to[s], nullptr, &uv, at(4));
    }
    const bool count = g_ppl.runs++ % 64 == 0;
    cl->SetComputeRootSignature(g_ppl.rs);
    cl->SetComputeRootUnorderedAccessView(2, g_ppl.counter->GetGPUVirtualAddress());
    constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    for (uint32_t s = 0; s < 4; ++s) {
        const int32_t c[8] = {w, h, sw, sh, s == 1 ? 1 : 0, s == 2 ? 1 : 0, s == 0 && count ? 1 : 0, 0};
        ownTransition(cl, g_ppl.smallA, s == 0 || s == 2 ? kWrite : kRead);
        ownTransition(cl, g_ppl.smallB, s == 1 ? kWrite : kRead);
        if (s == 3) ownTransition(cl, g_ppl.out, kWrite);
        cl->SetPipelineState(s == 0 ? g_ppl.down : s == 3 ? g_ppl.person : g_ppl.blur);
        cl->SetComputeRoot32BitConstants(0, 8, c, 0);
        cl->SetComputeRootDescriptorTable(1, D3D12_GPU_DESCRIPTOR_HANDLE{ds.gpu + uint64_t(s * 5) * ds.increment});
        const UINT gx = static_cast<UINT>(s == 3 ? (w + 15) / 16 : (sw + 7) / 8), gy = static_cast<UINT>(s == 3 ? (h + 15) / 16 : (sh + 7) / 8);
        cl->Dispatch(gx, gy, 1);
    }
    ownTransition(cl, g_ppl.out, kRead);
    // back as the game draws to them: with the puddles off nothing else does that before its own next step
    g_host->flow_transition(g_pool.flowG[0], D3D12_RESOURCE_STATE_RENDER_TARGET);
    g_host->flow_transition(g_pool.flowG[1], D3D12_RESOURCE_STATE_RENDER_TARGET);
    timerEnd(g_peopleTime, cl);
    if (count) {                                         // the skin's points so far, for the log
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = {g_ppl.counter, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE};
        cl->ResourceBarrier(1, &b);
        cl->CopyBufferRegion(g_ppl.back, 0, g_ppl.counter, 0, 4);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        cl->ResourceBarrier(1, &b);
    }
    g_ppl.made.fetch_add(1, std::memory_order_relaxed);
    g_ppl.tick.store(GetTickCount64(), std::memory_order_release);
    return 0;
}

void logPeople() {
    uint64_t n = 0;
    const double ms = timerTake(g_peopleTime, &n);
    const uint64_t made = g_ppl.made.exchange(0), taken = g_ppl.taken.exchange(0), notMade = g_ppl.notMade.exchange(0);
    if (!made && !notMade) return;
    static uint32_t before = 0;
    const uint32_t now = g_ppl.backMap ? *g_ppl.backMap : 0;
    char line[260];
    std::snprintf(line, sizeof line,
        "  PEOPLE made %llu, not %llu (last: %s), taken by npu-fsr4 %llu | %.3f ms on the card (%llu timed) | skin about %.0f points a picture",
                  static_cast<unsigned long long>(made), static_cast<unsigned long long>(notMade), kPoolWhy[g_ppl.lastWhy.load()],
                      static_cast<unsigned long long>(taken),
                  ms, static_cast<unsigned long long>(n), static_cast<double>(now - before) / std::max<double>(1.0, static_cast<double>(made) / 64.0));
    before = now;
    logInfo(line);
}

}  // namespace
