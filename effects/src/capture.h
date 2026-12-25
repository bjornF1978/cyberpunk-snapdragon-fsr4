// npu-fsr4 effects: the photo key's capture: the game's own buffers saved as files.
#pragma once

namespace {

// the capture, for npu-fsr4's photo key (Capture). Once per key, at two places of one
// frame: after the game's light step (RenderLightsIntegrate) has read them, its AO, depth, normals, three G-buffers and
// the reflection step's two results; and after the reflection step (ScreenSpaceReflections) the picture it reflects
// and the motion vectors. Each is copied to a readback buffer on the node's own list; two seconds later, when the GPU
// has surely run it, a thread writes them as raw files in its folder ao\<time>\ beside info*.txt (size, DXGI
// format, row pitch), and the engine's shared constants (cb12) as cb12.bin.
struct AoCapTex { const char* name; uint32_t hash; rg_handle flow = 0; };
struct CapPoint {
    const char* node;
    const char* info;
    std::vector<AoCapTex> tex;
    std::atomic<int> state{0};   // 0 nothing, 1 wanted, 2 copied and being saved
    rg_handle wrap = 0;
};
CapPoint g_capLight{"CRenderNode_RenderLightsIntegrate", "info.txt",
    {{"ao", 0xa887cbdaU}, {"depth", 0xdebf0c27U}, {"normals", 0x0ec6c7f3U}, {"gbuffer0", 0x63bcf380U},
     {"gbuffer1", 0x64bcf513U}, {"gbuffer2", 0x65bcf6a6U}, {"ssr0", 0x8316ec92U}, {"ssr1", 0xa482540dU}}};
CapPoint g_capSsr{"CRenderNode_ScreenSpaceReflections", "info_ssr.txt",
    {{"ssr_colour", 0x36dc3767U}, {"velocity", 0x15eab19cU}, {"ssr_quarter", 0x3a4a52abU}}};
// the sun's shadow mask, right after the game makes it (for contact shadows)
CapPoint g_capShadow{"CRenderNode_RenderShadowmask", "info_shadow.txt",
    {{"shadowmask", 0x2af2fcfdU}, {"shadowmask_half", 0x9971ba23U}, {"vrs_image", 0x62882db4U}}};   // the game's own shading-rate image
CapPoint* const g_capPoints[] = {&g_capLight, &g_capSsr, &g_capShadow};
std::mutex g_capDirMtx;
std::wstring g_capDir;
std::atomic<uint32_t> g_aoCapViews{0};
struct AoCapOut {
    ID3D12Resource* buf = nullptr;
    D3D12_RESOURCE_DESC desc{};
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    uint32_t rows = 0;
};

std::wstring capFolder() {
    wchar_t dir[MAX_PATH] = {};
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&capFolder), &self);
    const DWORD len = GetModuleFileNameW(self, dir, MAX_PATH);
    std::wstring path = len ? std::wstring(dir, len) : std::wstring(L".");
    path = path.substr(0, path.find_last_of(L'\\'));
    path += L"\\ao";
    CreateDirectoryW(path.c_str(), nullptr);
    SYSTEMTIME t{};
    GetLocalTime(&t);
    wchar_t stamp[64];
    swprintf_s(stamp, L"\\%04u-%02u-%02u %02u-%02u-%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return path + stamp;
}

void writeFile(const std::wstring& file, const void* data, size_t bytes) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, file.c_str(), L"wb") == 0 && f) {
        std::fwrite(data, 1, bytes, f);
        std::fclose(f);
    }
}

void capSave(CapPoint* cp, std::vector<AoCapOut> outs, std::wstring dir) {
    Sleep(2000);
    CreateDirectoryW(dir.c_str(), nullptr);
    std::string info = "name\twidth\theight\tdxgi_format\trow_pitch\trows\n";
    uint32_t saved = 0;
    for (size_t i = 0; i < outs.size(); ++i) {
        AoCapOut& o = outs[i];
        if (!o.buf) continue;
        void* p = nullptr;
        D3D12_RANGE r{0, static_cast<SIZE_T>(o.buf->GetDesc().Width)};   // the whole buffer (its last row is not padded)
        if (SUCCEEDED(o.buf->Map(0, &r, &p)) && p) {
            const char* nm = cp->tex[i].name;
            writeFile(dir + L"\\" + std::wstring(nm, nm + std::strlen(nm)) + L".raw", p, r.End);
            ++saved;
            D3D12_RANGE none{0, 0};
            o.buf->Unmap(0, &none);
            char line[160];
            std::snprintf(line, sizeof line, "%s\t%llu\t%u\t%u\t%u\t%u\n", nm,
                          static_cast<unsigned long long>(o.desc.Width), o.desc.Height,
                          static_cast<unsigned>(o.desc.Format), o.fp.Footprint.RowPitch, o.rows);
            info += line;
        }
        if (g_host) g_host->retire(o.buf);
    }
    const std::string infoName(cp->info);
    writeFile(dir + L"\\" + std::wstring(infoName.begin(), infoName.end()), info.data(), info.size());
    char buf[512];
    std::snprintf(buf, sizeof buf, "Capture at %s: %u of %zu textures saved in %ls", cp->node, saved, outs.size(), dir.c_str());
    logInfo(buf);
    cp->state.store(0, std::memory_order_release);
}

uint32_t onCapAfter(void* user, const rg_node_info* info) {
    auto* cp = static_cast<CapPoint*>(user);
    if (!cp || cp->state.load(std::memory_order_acquire) != 1 || !info || !info->cmdlist || !g_host || info->view != 0) return 0;     // not a small picture beside the main one
    int expect = 1;
    if (!cp->state.compare_exchange_strong(expect, 2, std::memory_order_acq_rel)) return 0;
    auto* cl = static_cast<ID3D12GraphicsCommandList*>(info->cmdlist);
    auto* dev = static_cast<ID3D12Device*>(g_host->device());
    std::vector<AoCapOut> outs(cp->tex.size());
    std::string missing;
    for (size_t i = 0; i < cp->tex.size(); ++i) {
        uint32_t gid = 0;
        const AoCapTex& c = cp->tex[i];
        auto* tex = c.flow > 0 ? static_cast<ID3D12Resource*>(g_host->flow_texture(c.flow, &gid)) : nullptr;
        if (!tex || !dev) { missing += std::string(" ") + c.name; continue; }
        AoCapOut& o = outs[i];
        o.desc = tex->GetDesc();
        if (o.desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || o.desc.SampleDesc.Count != 1) {
            missing += std::string(" ") + c.name + "(kind)";
            continue;
        }
        UINT64 rowBytes = 0, total = 0;
        dev->GetCopyableFootprints(&o.desc, 0, 1, 0, &o.fp, &o.rows, &rowBytes, &total);
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC bd{};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = total;
        bd.Height = 1;
        bd.DepthOrArraySize = 1;
        bd.MipLevels = 1;
        bd.SampleDesc.Count = 1;
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                IID_PPV_ARGS(&o.buf))) || !o.buf) {
            o.buf = nullptr;
            missing += std::string(" ") + c.name + "(memory)";
            continue;
        }
        if (!g_host->flow_transition(c.flow, D3D12_RESOURCE_STATE_COPY_SOURCE)) {
            g_host->retire(o.buf);
            o.buf = nullptr;
            missing += std::string(" ") + c.name + "(state)";
            continue;
        }
        D3D12_TEXTURE_COPY_LOCATION dst{};
        dst.pResource = o.buf;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = o.fp;
        D3D12_TEXTURE_COPY_LOCATION srcLoc{};
        srcLoc.pResource = tex;
        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        srcLoc.SubresourceIndex = 0;   // mip 0
        cl->CopyTextureRegion(&dst, 0, 0, 0, &srcLoc, nullptr);
    }
    std::wstring dir;
    {
        std::lock_guard<std::mutex> lock(g_capDirMtx);
        dir = g_capDir;
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    if (cp == &g_capLight) {   // the camera and the rest of the frame's shared constants, as the engine wrote them last
        std::vector<uint8_t> cb(8192);
        uint32_t size = 0;
        const uint64_t n = g_host->engine_block(RG_ENGINE_CB12, cb.data(), static_cast<uint32_t>(cb.size()), &size);
        if (n && size) writeFile(dir + L"\\cb12.bin", cb.data(), std::min<size_t>(size, cb.size()));
        // what the water knows of roofs: the rain map as copied, and the answers of the rays (what was found, then the ground's height)
        const int look = g_roofLookAt.load(std::memory_order_acquire);
        if (look >= 0) writeFile(dir + L"\\roof.bin", g_roofLook[look].words.data(), g_roofLook[look].words.size() * 4);
        std::vector<uint32_t> rays(g_ceil.tag.begin(), g_ceil.tag.end());
        rays.resize(rays.size() * 2);
        std::memcpy(rays.data() + g_ceil.tag.size(), g_ceil.height.data(), g_ceil.height.size() * 4);
        writeFile(dir + L"\\ceil.bin", rays.data(), rays.size() * 4);
        // the fog's and the clouds' constants (the sun's direction, the shadow cascades), for contact shadows
        const struct { uint32_t which; const wchar_t* file; } blocks[] = {
            {RG_ENGINE_FOG_B6, L"\\fog_b6.bin"}, {RG_ENGINE_CLOUD_BAKE_B6, L"\\cloud_bake_b6.bin"}, {RG_ENGINE_CLOUD_WORLD_B6, L"\\cloud_world_b6.bin"}};
        for (const auto& b : blocks) {
            uint32_t bs = 0;
            if (g_host->engine_block(b.which, cb.data(), static_cast<uint32_t>(cb.size()), &bs) && bs)
                writeFile(dir + b.file, cb.data(), std::min<size_t>(bs, cb.size()));
        }
    }
    char buf[320];
    std::snprintf(buf, sizeof buf, "Capture at %s: copied in view %u on a %s list%s%s", cp->node, info->view,
                  cl->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT ? "direct" : "compute",
                  missing.empty() ? "" : ", not:", missing.c_str());
    logInfo(buf);
    std::thread(capSave, cp, std::move(outs), std::move(dir)).detach();
    return 0;
}

}  // namespace
