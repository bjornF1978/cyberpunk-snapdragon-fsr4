// npu-fsr4 effects: puddles: what they need of the game, and the steps that decide where water lies.
#pragma once

namespace {

// PUDDLES (puddles.hlsl), switched by own_puddles in npu-fsr4's settings.ini. Late in each frame (after
// CRenderNode_PrepareFeedbackSSRBuffer_PostAA has read it) the lit scene is copied; in the next frame, right after the
// game's reflections (CRenderNode_ScreenSpaceReflections' after), wet ground gets a mirror ray through the depth and the colour it finds
// there.
constexpr uint32_t kHashScene = 0x3d7e6258U, kHashFlatNormals = 0x0ec6c7f3U, kHashVelocity = 0x15eab19cU;
constexpr float kPuddleMaxDist = 60.0f, kFloorRough = 0.45f;   // metres; the roughest floor that gets glossier
std::atomic<uint32_t> g_puddlesOn{0};

// PUDDLES OUTSIDE (pools.hlsl). What the game's scripts say (asked on the game thread, askWeather) and the roof map.
constexpr uint32_t kRoofSize = 256, kRoofBytes = 64 + kRoofSize * kRoofSize * 4;
constexpr float kRoofCell = 0.25f;
// no ripples in the G-buffer: its normals have steps of 0.002, and the small waves became squares
constexpr float kLeanTimes = 0.0f;
constexpr const char* kHashRainData = "e3198b7e15b68036d730bdda1842675d";   // m_rainDataCompute: once a picture, reads t48 and b13
constexpr uint32_t kHashG0 = 0x63bcf380U, kHashG1 = 0x64bcf513U, kHashG2 = 0x65bcf6a6U;
std::atomic<uint32_t> g_floors{0}, g_people{0};
std::atomic<uint32_t> g_poolMost{2};    // 0 little, 1 medium, 2 a lot
std::atomic<uint32_t> g_poolsOn{0}, g_ripplesOn{0};
std::atomic<float> g_rainNow{0}, g_rainMoist{0}, g_rainPools{0}, g_feet{0}, g_ground{-1e9f}, g_playerX{0}, g_playerY{0};
std::atomic<uint32_t> g_rainKnown{0};                  // bit 0 intensity, 1 moisture, 2 puddles
std::atomic<float> g_rainShare{-1};                    // how much of the roof map round the camera has anything in it, 0..1; less than 0: not known
std::atomic<float> g_poolShare{1};                     // how much of the water there is for that reason, 0..1
std::atomic<uint64_t> g_feetTick{0};
std::atomic<uint64_t> g_groundTick{0};
// the height of the ground under the player (askCeilings), or without rays the player's own
float groundLevel() {
    return GetTickCount64() - g_groundTick.load(std::memory_order_acquire) < 1500 ? g_ground.load(std::memory_order_relaxed) : g_feet.load(std::memory_order_relaxed);
}
// is there a ceiling close above? One ray straight up for every square metre round the player, nearest first.
constexpr int kCeilSize = 128, kCeilRadius = 40;
struct Ceilings {
    ID3D12Resource* buf = nullptr;                       // an upload buffer the shaders read as it is
    std::atomic<uint32_t*> map{nullptr};
    std::array<float, kCeilSize * kCeilSize> level{};    // the player's height when the ray was cast
    std::array<uint64_t, kCeilSize * kCeilSize> tick{};
    std::vector<std::pair<int, int>> order;
    std::array<uint32_t, kCeilSize * kCeilSize> tag{};   // what the buffer holds: reading that memory back is slow
    std::array<float, kCeilSize * kCeilSize> height{};
    std::array<SecondLook, kCeilSize * kCeilSize> second{};
    std::array<uint8_t, kCeilSize * kCeilSize> how{};    // 1 one answer for 2 x 2 m, from far away; 2 the ground was found; 4 open, but the rain map was not asked
    // can one see out from here? For every 2 x 2 m, and far away for every 4 x 4
    struct Sky {
        std::array<uint32_t, kCeilSize * kCeilSize / 4> tag{};     // the block's place + 1: out, 2: shut in
        std::array<float, kCeilSize * kCeilSize / 4> level{};
        std::array<uint64_t, kCeilSize * kCeilSize / 4> tick{};
    } sky[2];
    int phase = 0;                                       // 0 what lies ahead, 1 the rest
    float fx = 1, fy = 0;                                // the way the camera looked when it began
    uint32_t rightGround = 0, wrongGround = 0;           // is the ground under the player where their feet are?
    // answers that changed: outside or not, the height; fell: ground not found again, the old kept. ahead: how many times all that lies
    // ahead was done
    std::atomic<uint32_t> ground{0}, noGround{0}, ahead{0}, turned{0}, moved{0}, fell{0}, higher{0}, doubted{0};
    uint32_t goodWays = 0;                                          // the directions free at the last block: tried first
    uint64_t looked = 0;
    std::atomic<uint32_t> unseen{0};                                // places with a roof on the rain map that no ray meets
    std::atomic<uint32_t> shut{0}, here{0};                         // here: bits 0-7 the free directions, 8-15 the height above, metres (255 none)
    size_t next = 0;
    int cx = INT32_MIN, cy = INT32_MIN;
    float feet = -1e9f;
    uint64_t begun = 0;
    std::atomic<uint32_t> rays{0}, open{0}, covered{0}, state{0};   // state 1 works, 2 not possible
    std::atomic<uint32_t> microseconds{0}, frames{0};
};
Ceilings g_ceil;
// the roof map as the processor sees it, renewed every 16 pictures; two, so that one is still while the other is written
RoofLook g_roofLook[2];
std::atomic<int> g_roofLookAt{-1};
std::atomic<int> g_gameInside{-1};                       // what the game itself says of where the player is: 1 inside, 0 outside, -1 no answer
std::atomic<float> g_lookX{1}, g_lookY{0};               // the camera's way along the ground
struct Pools {
    std::mutex initMtx;
    std::atomic<bool> ready{false}, failed{false};
    ID3D12RootSignature* rs = nullptr;
    ID3D12PipelineState *fieldPso = nullptr, *maskPso = nullptr, *drawPso = nullptr;
    ID3D12DescriptorHeap* rtv = nullptr;
    OwnTex field, mask;                                  // mask is also read by the reflections (maskLive, made at maskTick)
    ID3D12Resource* cells = nullptr;                     // what the ground is like, per place in the world
    std::atomic<ID3D12Resource*> maskLive{nullptr};
    std::atomic<uint64_t> maskTick{0};
                                     // field: one point for every 4x4, the slow part
    ID3D12Resource *roof = nullptr, *back = nullptr;     // the roof map; its header and middle read back for the log
    const uint32_t* backMap = nullptr;
    rg_handle companion = 0, centre = 0, view = 0, lease = 0, sub = 0;
    rg_handle flowDepth = 0, flowG[3] = {}, wrapMask = 0, wrapDraw = 0;
    std::atomic<uint64_t> flattens{0}, copies{0}, refused{0}, masks{0}, draws{0}, notMade{0};
    std::atomic<uint32_t> viewSet{0};
    std::atomic<void*> pending{nullptr};                 // the list the mask was made on: the draw follows on the same one
    std::atomic<int> lastWhy{0};
    std::atomic<uint64_t> backAt{0};
};
Pools g_pool;
OwnTimer g_poolMaskTime, g_poolDrawTime, g_floorTime;   // g_floorTime, the glossier floors' rays by themselves
constexpr uint64_t kCellBytes = 256ull * 256 * 32 * 2;   // as in pools.hlsl: two sizes of places, eight words each
const char* const kPoolWhy[] = {"ran", "off or dry", "the player's place is not known", "setup", "no texture", "no camera", "memory",
	"state", "descriptors", "not a direct list", "formats"};

float poolAmount() {   // 0 = no puddles outside now
    const uint32_t on = g_poolsOn.load(std::memory_order_acquire);
    static constexpr float kMost[] = {0.6f, 0.82f, 1.05f};
    const float most = kMost[std::min(g_poolMost.load(std::memory_order_acquire), 2u)];
    if (on == 2) return most;
    if (on == 1) return most * std::clamp(std::max(g_rainPools.load(), g_rainMoist.load() * 0.6f), 0.0f, 1.0f);
    return 0.0f;
}
bool pudWanted() { return g_puddlesOn.load(std::memory_order_acquire) || g_floors.load(std::memory_order_acquire); }   // the reflections
bool roofWanted() {
    if (g_floors.load(std::memory_order_acquire)) return true;
    return g_poolsOn.load(std::memory_order_acquire) || (g_puddlesOn.load(std::memory_order_acquire) && g_ripplesOn.load(std::memory_order_acquire));
}
// the camera's axes in the world and its place: cb12 rows 9-11 and row 0
void cameraAxes(const float* cb, float out[12]) {
    for (int r = 0; r < 3; ++r) {
        for (int k = 0; k < 3; ++k) out[r * 4 + k] = cb[36 + r * 4 + k];
        out[r * 4 + 3] = cb[r];
    }
}
struct Puddles {
    std::mutex initMtx;
    std::atomic<bool> ready{false}, failed{false};
    ID3D12RootSignature* rs = nullptr;
    ID3D12PipelineState* pso = nullptr;
    ID3D12PipelineState *floorTrace = nullptr, *floorBlend = nullptr;
    OwnTex scene, colCopy, sureCopy, floor;
    ULONGLONG sceneTick = 0;
    rg_handle flowScene = 0, flowDepth = 0, flowNormals = 0, flowVel = 0, flowCol = 0, flowSure = 0, wrapCopy = 0, wrapRun = 0;
    ID3D12QueryHeap* q = nullptr;
    ID3D12Resource* qrb = nullptr;
    const uint64_t* qmap = nullptr;
    std::array<std::atomic<uint64_t>, kOwnRing> qid{};
    uint64_t runs = 0;
    std::atomic<uint64_t> ran{0}, skipped{0}, copies{0};
    std::mutex statMtx;
    double msSum = 0;
    uint64_t msN = 0;
    std::atomic<int> lastWhy{0};
};
Puddles g_pud;
const char* const kPudWhy[] = {"ran", "no texture", "not writable", "no camera", "no last picture", "memory", "state", "descriptors", "setup"};

bool pudSetup(ID3D12Device* dev) {
    if (g_pud.ready.load(std::memory_order_acquire)) return true;
    if (g_pud.failed.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lock(g_pud.initMtx);
    if (g_pud.ready.load(std::memory_order_relaxed)) return true;
    bool ok = SUCCEEDED(dev->CreateRootSignature(0, kPuddles, sizeof(kPuddles), IID_PPV_ARGS(&g_pud.rs)));
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
    pd.pRootSignature = g_pud.rs;
    pd.CS = {kPuddles, sizeof(kPuddles)};
    ok = ok && SUCCEEDED(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&g_pud.pso)));
    pd.CS = {kPud_floorTrace, sizeof(kPud_floorTrace)};
    ok = ok && SUCCEEDED(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&g_pud.floorTrace)));
    pd.CS = {kPud_floorBlend, sizeof(kPud_floorBlend)};
    ok = ok && SUCCEEDED(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&g_pud.floorBlend)));
    D3D12_QUERY_HEAP_DESC qd{};
    qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qd.Count = kOwnRing * 2;
    ok = ok && SUCCEEDED(dev->CreateQueryHeap(&qd, IID_PPV_ARGS(&g_pud.q)));
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = kOwnRing * 2 * sizeof(uint64_t);
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    void* p = nullptr;
    ok = ok && SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                      IID_PPV_ARGS(&g_pud.qrb))) && SUCCEEDED(g_pud.qrb->Map(0, nullptr, &p));
    if (!ok) {
        g_pud.failed.store(true, std::memory_order_release);
        logWarn("Puddles: the pipeline could not be made; they stay the game's.");
        return false;
    }
    g_pud.qmap = static_cast<const uint64_t*>(p);
    g_pud.ready.store(true, std::memory_order_release);
    logInfo("Puddles: pipeline ready.");
    return true;
}

// a texture of ours like `like` (no UAV), remade when its size or format changes
bool pudCopyOf(ID3D12Device* dev, OwnTex& t, const D3D12_RESOURCE_DESC& like) {
    if (t.res) {
        const D3D12_RESOURCE_DESC d = t.res->GetDesc();
        if (d.Width == like.Width && d.Height == like.Height && d.Format == like.Format) return true;
        g_host->retire(t.res);
        t.res = nullptr;
    }
    return ownMake(dev, t, like, like.Format, false);
}

uint32_t puddleCopy(const rg_node_info* info) {
    if (!pudWanted() || !info || !info->cmdlist || !g_host || info->view != 0) return 0;
    auto* cl = static_cast<ID3D12GraphicsCommandList*>(info->cmdlist);
    auto* dev = static_cast<ID3D12Device*>(g_host->device());
    uint32_t gid = 0;
    auto* sc = static_cast<ID3D12Resource*>(g_host->flow_texture(g_pud.flowScene, &gid));
    if (!dev || !sc) return 0;
    const D3D12_RESOURCE_DESC d = sc->GetDesc();
    if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || d.SampleDesc.Count != 1 || d.MipLevels != 1) return 0;
    if (!pudCopyOf(dev, g_pud.scene, d)) return 0;
    timerBegin(g_pudCopyTime, cl);   // the copy's own time (with the barriers around it)
    if (!g_host->flow_transition(g_pud.flowScene, D3D12_RESOURCE_STATE_COPY_SOURCE)) { timerEnd(g_pudCopyTime, cl); return 0; }
    ownTransition(cl, g_pud.scene, D3D12_RESOURCE_STATE_COPY_DEST);
    cl->CopyResource(g_pud.scene.res, sc);
    ownTransition(cl, g_pud.scene, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    timerEnd(g_pudCopyTime, cl);
    g_pud.sceneTick = GetTickCount64();
    if (g_pud.copies.fetch_add(1, std::memory_order_relaxed) == 0) {
        char buf[160];
        std::snprintf(buf, sizeof buf, "Puddles: the lit scene copied, %llux%u format %u.",
                      static_cast<unsigned long long>(d.Width), d.Height, static_cast<unsigned>(d.Format));
        logInfo(buf);
    }
    return 0;
}

ID3D12Resource* ownBuffer(ID3D12Device* dev, uint64_t bytes, bool readback) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = readback ? D3D12_HEAP_TYPE_READBACK : D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = bytes;
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = readback ? D3D12_RESOURCE_FLAG_NONE : D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    ID3D12Resource* res = nullptr;
    dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, readback ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COMMON,
        nullptr, IID_PPV_ARGS(&res));
    return res;
}

// The roof map's buffer (new ones are all 0: header word 3 = 0, "nothing known"). A buffer needs no states between lists.
bool roofBuffer(ID3D12Device* dev) {
    std::lock_guard<std::mutex> lock(g_pool.initMtx);
    if (!g_pool.roof) g_pool.roof = ownBuffer(dev, kRoofBytes, false);
    if (!g_pool.back) {                                  // for the processor (RoofLook) and the log
        void* p = nullptr;
        g_pool.back = ownBuffer(dev, kRoofBytes, true);
        if (g_pool.back && SUCCEEDED(g_pool.back->Map(0, nullptr, &p))) g_pool.backMap = static_cast<const uint32_t*>(p);
    }
    if (g_pool.roof && !g_pool.viewSet.load(std::memory_order_relaxed) && g_pool.view > 0) {
        g_host->view_set_resource(g_pool.view, g_pool.roof, kRoofBytes);
        g_pool.viewSet.store(1, std::memory_order_release);
    }
    if (!g_ceil.buf) {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = kCeilSize * kCeilSize * 4 * 2;   // and how high the ground is
        rd.Height = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        void* p = nullptr;
        if (SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&g_ceil.buf))) &&
            SUCCEEDED(g_ceil.buf->Map(0, nullptr, &p))) {
            std::memset(p, 0, kCeilSize * kCeilSize * 4 * 2);
            g_ceil.map.store(static_cast<uint32_t*>(p), std::memory_order_release);
        }
    }
    return g_pool.roof != nullptr && g_ceil.map.load(std::memory_order_acquire) != nullptr;
}

// After the game's own look at its rain map (once a picture): every fourth time the roof map is copied round the camera.
void onFlatten(void*, const rg_dispatch_info*) {
    if (!roofWanted() || g_pool.companion <= 0 || !g_host) return;
    auto* dev = static_cast<ID3D12Device*>(g_host->device());
    if (!dev || !roofBuffer(dev)) return;
    const uint64_t k = g_pool.flattens.fetch_add(1, std::memory_order_relaxed);
    float cb[3] = {};
    uint32_t size = 0;
    if (k % 4 == 2) {   // one ahead: what is written here reaches the next dispatch
        if (!g_host->engine_block(RG_ENGINE_CB12, cb, sizeof cb, &size) || size < 12) return;
        const float c[4] = {std::floor(cb[0] / kRoofCell) * kRoofCell, std::floor(cb[1] / kRoofCell) * kRoofCell, groundLevel(),
                            GetTickCount64() - g_feetTick.load(std::memory_order_acquire) < 1000 ? 1.0f : 0.0f};
        g_host->cbuffer_write(g_pool.centre, 0, c, sizeof c);
    }
    if (k % 4 != 3) return;
    if (g_host->companion_request(g_pool.companion, kRoofSize / 8, kRoofSize / 8, 1)) g_pool.copies.fetch_add(1, std::memory_order_release);
    else g_pool.refused.fetch_add(1, std::memory_order_relaxed);
}

bool poolSetup(ID3D12Device* dev) {
    if (g_pool.ready.load(std::memory_order_acquire)) return true;
    if (g_pool.failed.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lock(g_pool.initMtx);
    if (g_pool.ready.load(std::memory_order_relaxed)) return true;
    bool ok = SUCCEEDED(dev->CreateRootSignature(0, kPool_mask, sizeof(kPool_mask), IID_PPV_ARGS(&g_pool.rs)));
    D3D12_COMPUTE_PIPELINE_STATE_DESC cd{};
    cd.pRootSignature = g_pool.rs;
    cd.CS = {kPool_field, sizeof(kPool_field)};
    ok = ok && SUCCEEDED(dev->CreateComputePipelineState(&cd, IID_PPV_ARGS(&g_pool.fieldPso)));
    cd.CS = {kPool_mask, sizeof(kPool_mask)};
    ok = ok && SUCCEEDED(dev->CreateComputePipelineState(&cd, IID_PPV_ARGS(&g_pool.maskPso)));
    D3D12_GRAPHICS_PIPELINE_STATE_DESC gd{};
    gd.pRootSignature = g_pool.rs;
    gd.VS = {kPool_vs, sizeof(kPool_vs)};
    gd.PS = {kPool_ps, sizeof(kPool_ps)};
    gd.BlendState.IndependentBlendEnable = TRUE;
    for (UINT i = 0; i < 3; ++i) {
        auto& b = gd.BlendState.RenderTarget[i];
        b.BlendEnable = TRUE;
        b.SrcBlend = D3D12_BLEND_SRC_ALPHA;
        b.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
        b.SrcBlendAlpha = D3D12_BLEND_ZERO;
        b.DestBlendAlpha = D3D12_BLEND_ONE;
        b.BlendOp = b.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        b.LogicOp = D3D12_LOGIC_OP_NOOP;
        b.RenderTargetWriteMask = i == 2 ? D3D12_COLOR_WRITE_ENABLE_GREEN
                                         : D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE;
    }
    gd.SampleMask = ~0u;
    gd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    gd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    gd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    gd.NumRenderTargets = 3;
    gd.RTVFormats[0] = gd.RTVFormats[1] = DXGI_FORMAT_R10G10B10A2_UNORM;
    gd.RTVFormats[2] = DXGI_FORMAT_R8G8B8A8_UNORM;
    gd.SampleDesc.Count = 1;
    ok = ok && SUCCEEDED(dev->CreateGraphicsPipelineState(&gd, IID_PPV_ARGS(&g_pool.drawPso)));
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    hd.NumDescriptors = 3;
    ok = ok && SUCCEEDED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_pool.rtv)));
    if (!ok) {
        g_pool.failed.store(true, std::memory_order_release);
        logWarn("Puddles outside: the pipelines could not be made; none are drawn.");
        return false;
    }
    g_pool.ready.store(true, std::memory_order_release);
    logInfo("Puddles outside: pipelines ready.");
    return true;
}

// In rooms the game keeps apart from the city its rain map is empty: no water there, also further off than the shader's own look
// (notInRain) goes. It dries up and comes back in a second.
float poolShare() {
    static float share = 1;                              // this thread of the work only
    static bool dry = false;
    static uint64_t last = GetTickCount64();
    const uint64_t now = GetTickCount64();
    const float known = g_rainShare.load(std::memory_order_relaxed), step = std::min(static_cast<float>(now - last) / 1000.0f, 0.2f);
    last = now;
    dry = known >= 0 && known < (dry ? 0.03f : 0.015f);
    share = std::clamp(share + (dry ? -step : step), 0.0f, 1.0f);
    g_poolShare.store(share, std::memory_order_relaxed);
    return share;
}

// The mask, after the game's own rain step (also when it does not rain): where water lies.
int poolMask(ID3D12GraphicsCommandList* cl) {
    const float amount = poolAmount() * poolShare();
    const uint32_t floors = g_floors.load(std::memory_order_acquire);
    if ((amount < 0.02f && !floors) || !g_pool.copies.load(std::memory_order_acquire)) return 1;
    if (GetTickCount64() - g_feetTick.load(std::memory_order_acquire) > 2000) return 2;
    if (cl->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return 9;
    auto* dev = static_cast<ID3D12Device*>(g_host->device());
    if (!dev || !roofBuffer(dev) || !poolSetup(dev)) return 3;
    uint32_t gid = 0;
    auto* depth = static_cast<ID3D12Resource*>(g_host->flow_texture(g_pool.flowDepth, &gid));
    ID3D12Resource* g[3];
    for (int i = 0; i < 3; ++i) if ((g[i] = static_cast<ID3D12Resource*>(g_host->flow_texture(g_pool.flowG[i], &gid))) == nullptr) return 4;
    if (!depth) return 4;
    const D3D12_RESOURCE_DESC dd = depth->GetDesc();
    const DXGI_FORMAT f1 = typedOf(g[1]->GetDesc().Format), f2 = typedOf(g[2]->GetDesc().Format);
    if (typedOf(g[0]->GetDesc().Format) != DXGI_FORMAT_R10G10B10A2_UNORM || f1 != DXGI_FORMAT_R10G10B10A2_UNORM || f2 != DXGI_FORMAT_R8G8B8A8_UNORM ||
        g[0]->GetDesc().Width != dd.Width || g[0]->GetDesc().Height != dd.Height || dd.SampleDesc.Count != 1) return 10;
    float cb[700] = {};
    uint32_t cbSize = 0;
    if (!g_host->engine_block(RG_ENGINE_CB12, cb, sizeof cb, &cbSize) || cbSize < 432) return 5;
    const float px = cb[208 / 4], py = cb[228 / 4], jx = cb[240 / 4], jy = cb[244 / 4], nearZ = cb[424 / 4];
    if (!(px > 0.2f && px < 20.0f && py > 0.2f && py < 40.0f && nearZ > 0.001f && nearZ < 1.0f)) return 5;
    if (g_pool.mask.res && (g_pool.mask.res->GetDesc().Width != dd.Width || g_pool.mask.res->GetDesc().Height != dd.Height)) {
        g_pool.maskLive.store(nullptr, std::memory_order_release);
        g_host->retire(g_pool.mask.res);
        g_pool.mask.res = nullptr;
        if (g_pool.field.res) g_host->retire(g_pool.field.res);
        g_pool.field.res = nullptr;
    }
    if (!g_pool.mask.res && !ownMake(dev, g_pool.mask, dd, DXGI_FORMAT_R16G16B16A16_UNORM, true)) { g_pool.mask.res = nullptr; return 6; }
    if (!g_pool.cells && (g_pool.cells = ownBuffer(dev, kCellBytes, false)) == nullptr) return 6;
    D3D12_RESOURCE_DESC fd = dd;
    fd.Width = (dd.Width + 3) / 4;
    fd.Height = (dd.Height + 3) / 4;
    if (!g_pool.field.res && !ownMake(dev, g_pool.field, fd, DXGI_FORMAT_R16G16B16A16_FLOAT, true)) { g_pool.field.res = nullptr; return 6; }
    timerBegin(g_poolMaskTime, cl);
    const bool moved = g_host->flow_transition(g_pool.flowDepth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) &&
                       g_host->flow_transition(g_pool.flowG[1], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) &&
                       g_host->flow_transition(g_pool.flowG[2], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    rg_descriptors ds{};
    if (!moved || !g_host->gpu_descriptors(10, &ds) || ds.count < 10) { timerEnd(g_poolMaskTime, cl); return moved ? 8 : 7; }
    const auto at = [&](uint32_t i) { return D3D12_CPU_DESCRIPTOR_HANDLE{static_cast<SIZE_T>(ds.cpu + uint64_t(i) * ds.increment)}; };
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
    uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    for (uint32_t s = 0; s < 2; ++s) {                   // five for the field, five for the mask
        sv.Format = typedOf(dd.Format);
        dev->CreateShaderResourceView(depth, &sv, at(s * 5));
        sv.Format = f1;
        dev->CreateShaderResourceView(g[1], &sv, at(s * 5 + 1));
        sv.Format = f2;
        dev->CreateShaderResourceView(g[2], &sv, at(s * 5 + 2));
        sv.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        dev->CreateShaderResourceView(s ? g_pool.field.res : nullptr, &sv, at(s * 5 + 3));
        uv.Format = s ? DXGI_FORMAT_R16G16B16A16_UNORM : DXGI_FORMAT_R16G16B16A16_FLOAT;
        dev->CreateUnorderedAccessView(s ? g_pool.mask.res : g_pool.field.res, nullptr, &uv, at(s * 5 + 4));
    }
    ownTransition(cl, g_pool.mask, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ownTransition(cl, g_pool.field, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const float w = static_cast<float>(dd.Width), h = static_cast<float>(dd.Height);
    float c[32] = {w, h, 1.0f / w, 1.0f / h, px, py, jx, jy, nearZ, kWeaponZ, amount, groundLevel()};
    if (amount < 0.02f) c[10] = 0;   // no water, only floors
    cameraAxes(cb, c + 12);
    g_lookX.store(c[20], std::memory_order_relaxed);
    g_lookY.store(c[21], std::memory_order_relaxed);
    c[24] = static_cast<float>(floors);
    static uint32_t picture = 0;                         // this thread of the work only
    c[25] = static_cast<float>(++picture & 0xffffffu);
    c[26] = kLeanTimes;
    c[27] = static_cast<float>(static_cast<double>(GetTickCount64() % 1300000ULL) / 1000.0);
    c[28] = std::clamp(g_rainNow.load(std::memory_order_relaxed), 0.0f, 1.0f);
    cl->SetComputeRootSignature(g_pool.rs);
    cl->SetPipelineState(g_pool.fieldPso);
    cl->SetComputeRoot32BitConstants(0, 32, c, 0);
    cl->SetComputeRootDescriptorTable(1, D3D12_GPU_DESCRIPTOR_HANDLE{ds.gpu});
    cl->SetComputeRootShaderResourceView(2, g_pool.roof->GetGPUVirtualAddress());
    cl->SetComputeRootShaderResourceView(3, g_ceil.buf->GetGPUVirtualAddress());
    cl->SetComputeRootUnorderedAccessView(4, g_pool.cells->GetGPUVirtualAddress());
    cl->Dispatch(static_cast<UINT>((fd.Width + 7) / 8), (fd.Height + 7) / 8, 1);
    D3D12_RESOURCE_BARRIER seen{};                       // the mask reads what the field has just written there
    seen.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    seen.UAV.pResource = g_pool.cells;
    cl->ResourceBarrier(1, &seen);
    ownTransition(cl, g_pool.field, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    cl->SetPipelineState(g_pool.maskPso);
    cl->SetComputeRootDescriptorTable(1, D3D12_GPU_DESCRIPTOR_HANDLE{ds.gpu + uint64_t(5) * ds.increment});
    cl->Dispatch(static_cast<UINT>((dd.Width + 7) / 8), (dd.Height + 7) / 8, 1);
    // left so for the draw and for the reflections, which another thread may be recording: they change no state
    ownTransition(cl, g_pool.mask, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    timerEnd(g_poolMaskTime, cl);
    g_pool.maskLive.store(g_pool.mask.res, std::memory_order_release);
    g_pool.maskTick.store(GetTickCount64(), std::memory_order_release);
    g_pool.masks.fetch_add(1, std::memory_order_relaxed);
    g_pool.pending.store(cl, std::memory_order_release);
    return 0;
}

}  // namespace
