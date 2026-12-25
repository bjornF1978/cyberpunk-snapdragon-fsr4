// npu-fsr4 effects: textures, buffers and timers of our own on the graphics card.
#pragma once

namespace {

constexpr uint32_t kHashAoDepth = 0xdebf0c27U;
constexpr float kWeaponZ = 0.5f;                         // nearer than this: the player's own arms and weapon
constexpr uint32_t kOwnRing = 8, kOwnLag = 4;
struct OwnTex {
    ID3D12Resource* res = nullptr;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
};
void ownTransition(ID3D12GraphicsCommandList* cl, OwnTex& t, D3D12_RESOURCE_STATES to) {
    if (t.state == to) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = t.res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = t.state;
    b.Transition.StateAfter = to;
    cl->ResourceBarrier(1, &b);
    t.state = to;
}

// two stamps around a piece of our own work on the card, read kOwnLag runs later
struct OwnTimer {
    std::mutex initMtx;
    std::atomic<bool> ready{false}, failed{false};
    ID3D12QueryHeap* q = nullptr;
    ID3D12Resource* rb = nullptr;
    const uint64_t* map = nullptr;
    std::array<std::atomic<uint64_t>, kOwnRing> id{};
    uint64_t runs = 0;              // the recording thread only
    uint32_t slot = 0;
    bool open = false;
    std::mutex statMtx;
    double sum = 0;
    uint64_t n = 0;
};
bool timerSetup(OwnTimer& t, ID3D12Device* dev) {
    if (t.ready.load(std::memory_order_acquire)) return true;
    if (t.failed.load(std::memory_order_acquire) || !dev) return false;
    std::lock_guard<std::mutex> lock(t.initMtx);
    if (t.ready.load(std::memory_order_relaxed)) return true;
    D3D12_QUERY_HEAP_DESC qd{};
    qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qd.Count = kOwnRing * 2;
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
    const bool ok = SUCCEEDED(dev->CreateQueryHeap(&qd, IID_PPV_ARGS(&t.q))) &&
                    SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                           IID_PPV_ARGS(&t.rb))) &&
                    SUCCEEDED(t.rb->Map(0, nullptr, &p)) && p;
    if (!ok) {
        t.failed.store(true, std::memory_order_release);
        return false;
    }
    t.map = static_cast<const uint64_t*>(p);
    t.ready.store(true, std::memory_order_release);
    return true;
}
void timerBegin(OwnTimer& t, ID3D12GraphicsCommandList* cl) {
    t.open = false;
    if (!timerSetup(t, static_cast<ID3D12Device*>(g_host->device()))) return;
    t.slot = static_cast<uint32_t>(t.runs % kOwnRing);
    t.id[t.slot].store(0, std::memory_order_release);
    cl->EndQuery(t.q, D3D12_QUERY_TYPE_TIMESTAMP, t.slot * 2);
    t.open = true;
}
void timerEnd(OwnTimer& t, ID3D12GraphicsCommandList* cl) {
    if (!t.open) return;
    t.open = false;
    cl->EndQuery(t.q, D3D12_QUERY_TYPE_TIMESTAMP, t.slot * 2 + 1);
    cl->ResolveQueryData(t.q, D3D12_QUERY_TYPE_TIMESTAMP, t.slot * 2, 2, t.rb, t.slot * 2 * sizeof(uint64_t));
    const uint64_t k = t.runs++;
    t.id[t.slot].store(k + 1, std::memory_order_release);
    if (k < kOwnLag) return;
    const uint64_t j = k - kOwnLag;
    const uint32_t s2 = static_cast<uint32_t>(j % kOwnRing);
    const uint64_t freq = g_gpuFreq.load(std::memory_order_relaxed);
    if (t.id[s2].load(std::memory_order_acquire) != j + 1 || !freq) return;
    const uint64_t t0 = t.map[s2 * 2], t1 = t.map[s2 * 2 + 1];
    if (t1 <= t0) return;
    const double ms = static_cast<double>(t1 - t0) * 1000.0 / static_cast<double>(freq);
    if (ms >= 50.0) return;
    std::lock_guard<std::mutex> lock(t.statMtx);
    t.sum += ms;
    ++t.n;
}
double timerTake(OwnTimer& t, uint64_t* count = nullptr) {   // the mean since the last take, ms
    std::lock_guard<std::mutex> lock(t.statMtx);
    const double m = t.n ? t.sum / static_cast<double>(t.n) : 0.0;
    if (count) *count = t.n;
    t.sum = 0;
    t.n = 0;
    return m;
}
OwnTimer g_pudCopyTime, g_vmapTime;

bool ownMake(ID3D12Device* dev, OwnTex& t, const D3D12_RESOURCE_DESC& like, DXGI_FORMAT f, bool uav) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = like.Width;
    rd.Height = like.Height;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Format = f;
    rd.Flags = uav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
    t.state = uav ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_COPY_DEST;
    return SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, t.state, nullptr, IID_PPV_ARGS(&t.res)));
}

DXGI_FORMAT typedOf(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R32_TYPELESS: return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R8_TYPELESS: return DXGI_FORMAT_R8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    default: return f;
    }
}

}  // namespace
