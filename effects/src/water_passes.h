// npu-fsr4 effects: the puddles' own places in the frame: after the rain map, before the G-buffer is read, and after the reflections.
#pragma once

namespace {

bool carsOnly() {   // coarse shading on cars but not on people: their mask is needed
    return g_coarsePeople.load(std::memory_order_relaxed) == 2 && g_coarse.load(std::memory_order_relaxed) != 0;
}

uint32_t onAfterRain(void*, const rg_node_info* info) {
    if (!info || !info->cmdlist || !g_host || info->view != 0) return 0;
    g_pool.pending.store(nullptr, std::memory_order_release);
    uint32_t touched = 0;
    if (g_people.load(std::memory_order_acquire) || carsOnly() || g_coarseLight.load(std::memory_order_relaxed)) {
        const int w = peopleRun(static_cast<ID3D12GraphicsCommandList*>(info->cmdlist));
        if (w) g_ppl.notMade.fetch_add(1, std::memory_order_relaxed);
        if (g_ppl.lastWhy.exchange(w, std::memory_order_relaxed) != w) {
            char buf[120];
            std::snprintf(buf, sizeof buf, "Where the people are: %s.", kPoolWhy[w]);
            logInfo(buf);
        }
        if (w == 0 || w == 7 || w == 8) touched = RG_PASS_TOUCHED_STATE;
    }
    if (!g_floors.load(std::memory_order_acquire) && !g_poolsOn.load(std::memory_order_acquire)) return touched;
    const int why = poolMask(static_cast<ID3D12GraphicsCommandList*>(info->cmdlist));
    if (why) g_pool.notMade.fetch_add(1, std::memory_order_relaxed);
    if (g_pool.lastWhy.exchange(why, std::memory_order_relaxed) != why) {
        char buf[120];
        std::snprintf(buf, sizeof buf, "Puddles outside: %s.", kPoolWhy[why]);
        logInfo(buf);
    }
    return why == 1 || why == 2 || why == 9 ? touched : RG_PASS_TOUCHED_STATE;
}

// The draw, just before the game takes the G-buffer from its render targets for the last time (the member of the same
// group that follows): the game sets targets, viewport and scissors anew for what comes after.
uint32_t onGbufferEnd(void*, const rg_node_info* info) {
    if (!info || !info->cmdlist || !g_host || info->view != 0) return 0;
    void* expect = info->cmdlist;
    if (!g_pool.pending.compare_exchange_strong(expect, nullptr, std::memory_order_acq_rel)) return 0;
    auto* cl = static_cast<ID3D12GraphicsCommandList*>(info->cmdlist);
    auto* dev = static_cast<ID3D12Device*>(g_host->device());
    if (!dev || !g_pool.mask.res) return 0;
    ID3D12Resource* g[3];
    uint32_t gid = 0;
    for (int i = 0; i < 3; ++i) if ((g[i] = static_cast<ID3D12Resource*>(g_host->flow_texture(g_pool.flowG[i], &gid))) == nullptr) return 0;
    for (int i = 0; i < 3; ++i) if (!g_host->flow_transition(g_pool.flowG[i], D3D12_RESOURCE_STATE_RENDER_TARGET)) return 0;
    rg_descriptors ds{};
    if (!g_host->gpu_descriptors(5, &ds) || ds.count < 5) return RG_PASS_TOUCHED_STATE;
    const D3D12_RESOURCE_DESC md = g_pool.mask.res->GetDesc();
    const UINT inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    const D3D12_CPU_DESCRIPTOR_HANDLE first = g_pool.rtv->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < 3; ++i) {
        D3D12_RENDER_TARGET_VIEW_DESC rv{};
        rv.Format = i == 2 ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R10G10B10A2_UNORM;
        rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        dev->CreateRenderTargetView(g[i], &rv, {first.ptr + SIZE_T(i) * inc});
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    sv.Format = DXGI_FORMAT_R16G16B16A16_UNORM;
    for (uint32_t i = 0; i < 4; ++i) dev->CreateShaderResourceView(g_pool.mask.res, &sv, {static_cast<SIZE_T>(ds.cpu + uint64_t(i) * ds.increment)});
    D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
    uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    uv.Format = DXGI_FORMAT_R8_UNORM;
    dev->CreateUnorderedAccessView(nullptr, nullptr, &uv, {static_cast<SIZE_T>(ds.cpu + uint64_t(4) * ds.increment)});
    timerBegin(g_poolDrawTime, cl);
    const D3D12_VIEWPORT vp{0, 0, static_cast<float>(md.Width), static_cast<float>(md.Height), 0, 1};
    const D3D12_RECT sc{0, 0, static_cast<LONG>(md.Width), static_cast<LONG>(md.Height)};
    cl->OMSetRenderTargets(3, &first, TRUE, nullptr);
    cl->RSSetViewports(1, &vp);
    cl->RSSetScissorRects(1, &sc);
    cl->SetGraphicsRootSignature(g_pool.rs);
    cl->SetPipelineState(g_pool.drawPso);
    cl->SetGraphicsRootDescriptorTable(1, D3D12_GPU_DESCRIPTOR_HANDLE{ds.gpu});
    cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cl->DrawInstanced(3, 1, 0, 0);
    timerEnd(g_poolDrawTime, cl);
    g_pool.draws.fetch_add(1, std::memory_order_relaxed);
    return RG_PASS_TOUCHED_STATE;
}

// The game's camera, and what else puddles.hlsl's steps are told; false: no camera now.
bool pudConstants(const D3D12_RESOURCE_DESC& dd, float (&c)[36]) {
    float cb[700] = {};
    uint32_t cbSize = 0;
    if (!g_host->engine_block(RG_ENGINE_CB12, cb, sizeof cb, &cbSize) || cbSize < 432) return false;
    const float px = cb[208 / 4], py = cb[228 / 4], nearZ = cb[424 / 4];
    if (!(px > 0.2f && px < 20.0f && py > 0.2f && py < 40.0f && nearZ > 0.001f && nearZ < 1.0f)) return false;
    static uint32_t picture = 0;                         // this thread of the work only
    const bool roofReady = g_pool.copies.load(std::memory_order_acquire) > 0;
    const float w = static_cast<float>(dd.Width), h = static_cast<float>(dd.Height);
    const float first[14] = {w, h, 1.0f / w, 1.0f / h, px, py, cb[240 / 4], cb[244 / 4], nearZ, kWeaponZ, kPuddleMaxDist, 1.0f, w, h};
    std::copy(first, first + 14, c);
    cameraAxes(cb, c + 16);
    c[28] = roofReady && g_puddlesOn.load(std::memory_order_relaxed) && g_ripplesOn.load(std::memory_order_relaxed) ? 1.0f : 0.0f;
    c[29] = std::clamp(g_rainNow.load(std::memory_order_relaxed), 0.0f, 1.0f);
    c[30] = static_cast<float>(static_cast<double>(GetTickCount64() % 1300000ULL) / 1000.0);
    c[31] = roofReady && poolAmount() > 0 ? 1.0f : 0.0f;
    c[32] = g_floors.load(std::memory_order_relaxed) ? kFloorRough : 0.0f;
    c[33] = roofReady ? g_pud.rest.inside : 0.0f;
    c[34] = g_pud.rest.awake;
    c[35] = static_cast<float>(++picture & 0xffffffu);
    return true;
}

void pudSrv(ID3D12Device* dev, const rg_descriptors& ds, uint32_t i, ID3D12Resource* r, DXGI_FORMAT f) {
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    sv.Format = f;
    dev->CreateShaderResourceView(r, &sv, {static_cast<SIZE_T>(ds.cpu + uint64_t(i) * ds.increment)});
}
void pudUav(ID3D12Device* dev, const rg_descriptors& ds, uint32_t i, ID3D12Resource* r, DXGI_FORMAT f) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
    uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    uv.Format = f;
    dev->CreateUnorderedAccessView(r, nullptr, &uv, {static_cast<SIZE_T>(ds.cpu + uint64_t(i) * ds.increment)});
}
constexpr uint32_t kPudViews = 9;                        // of one step: six textures read, two written, the mask

void pudBind(ID3D12GraphicsCommandList* cl, const rg_descriptors& ds, const float (&consts)[36]) {
    cl->SetComputeRootSignature(g_pud.rs);
    cl->SetComputeRoot32BitConstants(0, 36, consts, 0);
    cl->SetComputeRootDescriptorTable(1, D3D12_GPU_DESCRIPTOR_HANDLE{ds.gpu});
    cl->SetComputeRootShaderResourceView(2, g_pool.roof->GetGPUVirtualAddress());
    cl->SetComputeRootShaderResourceView(3, g_ceil.buf->GetGPUVirtualAddress());
    cl->SetComputeRootUnorderedAccessView(4, g_pud.seen->GetGPUVirtualAddress());
}

// Is there open ground in the picture? The answer is read a few pictures later.
int pudLook(ID3D12GraphicsCommandList* cl, ID3D12Device* dev, ID3D12Resource* depth, ID3D12Resource* nrm, const float (&consts)[36]) {
    if (!g_host->flow_transition(g_pud.flowDepth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) ||
        !g_host->flow_transition(g_pud.flowNormals, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)) return 6;
    rg_descriptors ds{};
    if (!g_host->gpu_descriptors(kPudViews, &ds) || ds.count < kPudViews) return 7;
    const D3D12_RESOURCE_DESC dd = depth->GetDesc();
    pudSrv(dev, ds, 0, depth, typedOf(dd.Format));
    pudSrv(dev, ds, 1, nrm, typedOf(nrm->GetDesc().Format));
    for (uint32_t i : {2u, 3u, 4u, 5u, 8u}) pudSrv(dev, ds, i, nullptr, DXGI_FORMAT_R8G8B8A8_UNORM);     // not used by this step
    for (uint32_t i : {6u, 7u}) pudUav(dev, ds, i, nullptr, DXGI_FORMAT_R8G8B8A8_UNORM);
    timerBegin(g_lookTime, cl);
    pudBind(cl, ds, consts);
    cl->SetPipelineState(g_pud.look);
    cl->Dispatch(static_cast<UINT>((dd.Width + 63) / 64), (dd.Height + 63) / 64, 1);
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {g_pud.seen, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE};
    cl->ResourceBarrier(1, &b);
    cl->CopyBufferRegion(g_pud.seenBack, 0, g_pud.seen, 0, 8);
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    cl->ResourceBarrier(1, &b);
    timerEnd(g_lookTime, cl);
    return 0;
}

// The puddles' reflections and the glossier floors', whichever is wanted now, written over the game's.
int pudMirror(ID3D12GraphicsCommandList* cl, ID3D12Device* dev, ID3D12Resource* depth, ID3D12Resource* nrm, float (&consts)[36], bool pud, bool floors) {
    if (!g_pud.scene.res || GetTickCount64() - g_pud.sceneTick > 100) return 4;
    uint32_t gid = 0;
    auto* vel = static_cast<ID3D12Resource*>(g_host->flow_texture(g_pud.flowVel, &gid));
    auto* col = static_cast<ID3D12Resource*>(g_host->flow_texture(g_pud.flowCol, &gid));
    auto* sure = static_cast<ID3D12Resource*>(g_host->flow_texture(g_pud.flowSure, &gid));
    if (!vel || !col || !sure) return 1;
    const D3D12_RESOURCE_DESC dd = depth->GetDesc(), nd = nrm->GetDesc(), vd = vel->GetDesc(), cd = col->GetDesc(), sd = sure->GetDesc();
    if (!(cd.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) || !(sd.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) return 2;
    if (!pudCopyOf(dev, g_pud.colCopy, cd) || !pudCopyOf(dev, g_pud.sureCopy, sd)) return 5;
    const uint32_t fw = static_cast<uint32_t>((dd.Width + 1) / 2), fh = (dd.Height + 1) / 2;
    if (floors && (!g_pud.floor.res || g_pud.floor.res->GetDesc().Width != fw || g_pud.floor.res->GetDesc().Height != fh)) {
        if (g_pud.floor.res) g_host->retire(g_pud.floor.res);
        D3D12_RESOURCE_DESC like = dd;
        like.Width = fw;
        like.Height = fh;
        g_pud.floor.res = nullptr;
        if (!ownMake(dev, g_pud.floor, like, DXGI_FORMAT_R16G16B16A16_FLOAT, true)) { g_pud.floor.res = nullptr; return 5; }
    }

    timerBegin(pud ? g_pudTime : g_floorTime, cl);
    // the game's reflection as it is now, to blend with
    if (!g_host->flow_transition(g_pud.flowCol, D3D12_RESOURCE_STATE_COPY_SOURCE) ||
        !g_host->flow_transition(g_pud.flowSure, D3D12_RESOURCE_STATE_COPY_SOURCE)) return 6;
    ownTransition(cl, g_pud.colCopy, D3D12_RESOURCE_STATE_COPY_DEST);
    ownTransition(cl, g_pud.sureCopy, D3D12_RESOURCE_STATE_COPY_DEST);
    cl->CopyResource(g_pud.colCopy.res, col);
    cl->CopyResource(g_pud.sureCopy.res, sure);
    ownTransition(cl, g_pud.colCopy, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    ownTransition(cl, g_pud.sureCopy, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (!g_host->flow_transition(g_pud.flowDepth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) ||
        !g_host->flow_transition(g_pud.flowNormals, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) ||
        !g_host->flow_transition(g_pud.flowVel, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) ||
        !g_host->flow_transition(g_pud.flowCol, D3D12_RESOURCE_STATE_UNORDERED_ACCESS) ||
        !g_host->flow_transition(g_pud.flowSure, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)) return 6;

    rg_descriptors ds{};
    const uint32_t views = floors ? 3 * kPudViews : kPudViews;     // the floors' two steps have as many each
    if (!g_host->gpu_descriptors(views, &ds) || ds.count < views) return 7;
    ID3D12Resource* mask = GetTickCount64() - g_pool.maskTick.load(std::memory_order_acquire) < 100 ? g_pool.maskLive.load(std::memory_order_acquire) : nullptr;
    if (mask && (mask->GetDesc().Width != dd.Width || mask->GetDesc().Height != dd.Height)) mask = nullptr;     // none: no puddles of ours, no floors
    for (uint32_t i = 0; i < views; i += kPudViews) {     // the puddles, the floors' rays (into a texture of ours), and what they gather
        pudSrv(dev, ds, i, depth, typedOf(dd.Format));
        pudSrv(dev, ds, i + 1, nrm, typedOf(nd.Format));
        pudSrv(dev, ds, i + 2, vel, typedOf(vd.Format));
        if (i == 2 * kPudViews) pudSrv(dev, ds, i + 3, g_pud.floor.res, DXGI_FORMAT_R16G16B16A16_FLOAT);
        else pudSrv(dev, ds, i + 3, g_pud.scene.res, typedOf(g_pud.scene.res->GetDesc().Format));
        pudSrv(dev, ds, i + 4, g_pud.colCopy.res, typedOf(cd.Format));
        pudSrv(dev, ds, i + 5, g_pud.sureCopy.res, typedOf(sd.Format));
        if (i == kPudViews) pudUav(dev, ds, i + 6, g_pud.floor.res, DXGI_FORMAT_R16G16B16A16_FLOAT);
        else pudUav(dev, ds, i + 6, col, typedOf(cd.Format));
        pudUav(dev, ds, i + 7, sure, typedOf(sd.Format));
        pudSrv(dev, ds, i + 8, mask, DXGI_FORMAT_R16G16B16A16_UNORM);
    }

    consts[12] = static_cast<float>(cd.Width);
    consts[13] = static_cast<float>(cd.Height);
    pudBind(cl, ds, consts);
    if (pud) {
        cl->SetPipelineState(g_pud.pso);
        cl->Dispatch(static_cast<UINT>((dd.Width + 7) / 8), (dd.Height + 7) / 8, 1);
        timerEnd(g_pudTime, cl);
        if (floors) timerBegin(g_floorTime, cl);         // other points than the puddles', so nothing to wait for between them
    }
    if (floors) {
        ownTransition(cl, g_pud.floor, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cl->SetComputeRootDescriptorTable(1, D3D12_GPU_DESCRIPTOR_HANDLE{ds.gpu + uint64_t(kPudViews) * ds.increment});
        cl->SetPipelineState(g_pud.floorTrace);
        cl->Dispatch((fw + 7) / 8, (fh + 7) / 8, 1);
        ownTransition(cl, g_pud.floor, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cl->SetComputeRootDescriptorTable(1, D3D12_GPU_DESCRIPTOR_HANDLE{ds.gpu + uint64_t(2 * kPudViews) * ds.increment});
        cl->SetPipelineState(g_pud.floorBlend);
        cl->Dispatch(static_cast<UINT>((dd.Width + 7) / 8), (dd.Height + 7) / 8, 1);
        timerEnd(g_floorTime, cl);
    }
    D3D12_RESOURCE_BARRIER ub[2]{};
    ub[0].Type = ub[1].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    ub[0].UAV.pResource = col;
    ub[1].UAV.pResource = sure;
    cl->ResourceBarrier(2, ub);
    return 0;
}

// Once a picture, right after the game's reflections: first whether there is anything to do.
int pudRun(ID3D12GraphicsCommandList* cl) {
    auto* dev = static_cast<ID3D12Device*>(g_host->device());
    if (!dev || !pudSetup(dev) || !roofBuffer(dev)) return 8;
    uint32_t counted[2];
    std::memcpy(counted, g_pud.seenMap, sizeof counted);
    WaterRest& rest = g_pud.rest;
    rest.picture(GetTickCount64(), g_gameInside.load(std::memory_order_relaxed), g_rainShare.load(std::memory_order_relaxed), counted[0], counted[1]);
    g_poolShare.store(rest.share, std::memory_order_relaxed);
    g_awake.store(rest.awake, std::memory_order_relaxed);
    if (rest.awake <= 0) g_pud.rested.fetch_add(1, std::memory_order_relaxed);
    const bool puddles = g_puddlesOn.load(std::memory_order_relaxed) != 0, floors = g_floors.load(std::memory_order_relaxed) != 0;
    const bool pud = puddles && rest.awake > 0, look = (puddles || g_poolsOn.load(std::memory_order_relaxed)) && rest.looks();
    if (!pud && !floors && !look) return 0;
    uint32_t gid = 0;
    auto* depth = static_cast<ID3D12Resource*>(g_host->flow_texture(g_pud.flowDepth, &gid));
    auto* nrm = static_cast<ID3D12Resource*>(g_host->flow_texture(g_pud.flowNormals, &gid));
    if (!depth || !nrm) return 1;
    float consts[36] = {};
    if (!pudConstants(depth->GetDesc(), consts)) return 3;
    const int why = look ? pudLook(cl, dev, depth, nrm, consts) : 0;
    return pud || floors ? pudMirror(cl, dev, depth, nrm, consts, pud, floors) : why;
}

// The roof map for the processor (RoofLook) and the log: copied every 16 pictures, and read 12 pictures later.
void roofBack(ID3D12GraphicsCommandList* cl) {
    static uint32_t k = 0;                               // this thread of the work only
    ++k;
    if (g_pool.backMap && k % 16 == 6 && g_pool.backAt.load(std::memory_order_relaxed)) {     // what was copied 12 pictures ago is here by now
        static uint32_t had = 0, of = 0;
        const uint32_t has = g_pool.backMap[10], all = g_pool.backMap[11];
        if (all != of) g_rainShare.store(static_cast<float>(has - had) / static_cast<float>(all - of), std::memory_order_relaxed);
        had = has;
        of = all;
        const int next = g_roofLookAt.load(std::memory_order_relaxed) == 0 ? 1 : 0;
        g_roofLook[next].take(g_pool.backMap);
        g_roofLookAt.store(next, std::memory_order_release);
    }
    if (g_pool.back && g_pool.roof && k % 16 == 10) {    // the roof map, for the processor and the log
        D3D12_RESOURCE_BARRIER cb2{};
        cb2.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        cb2.Transition = {g_pool.roof, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            D3D12_RESOURCE_STATE_COPY_SOURCE};
        cl->ResourceBarrier(1, &cb2);
        cl->CopyBufferRegion(g_pool.back, 0, g_pool.roof, 0, kRoofBytes);
        std::swap(cb2.Transition.StateBefore, cb2.Transition.StateAfter);
        cl->ResourceBarrier(1, &cb2);
        g_pool.backAt.fetch_add(1, std::memory_order_relaxed);
    }
}

// Nothing of all this is on: as if it had never run.
void waterOff() {
    g_pud.rest = {};
    g_rainShare.store(-1, std::memory_order_relaxed);
    g_poolShare.store(1, std::memory_order_relaxed);
    g_awake.store(1, std::memory_order_relaxed);
}

}  // namespace
