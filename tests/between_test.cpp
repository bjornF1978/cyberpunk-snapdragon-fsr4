// The pictures in between (frames.cpp), asked for as the game does it: through AMD's library, linked by name. A made-up scene
// whose true picture in between is known: a street that turns, someone near who walks the other way, and a text that stands still.
#include "test.h"
#include "../third_party/ffx/ffx_api.h"
#include "../third_party/ffx/ffx_api_dx12.h"
#include "../third_party/ffx/ffx_framegeneration.h"
#include <algorithm>
#include <cfloat>
#include <cmath>

constexpr UINT W = 1280, H = 720, w = 640, h = 360;
constexpr float kTurn = 24, kWalk = -14;                     // points a picture
using Pixels = std::vector<unsigned char>;
static ComPtr<ID3D12Device> device;
struct Card { ComPtr<ID3D12CommandQueue> queue; ComPtr<ID3D12CommandAllocator> memory; ComPtr<ID3D12GraphicsCommandList> list; } direct, beside;
static ComPtr<ID3D12Fence> fence;
static UINT64 fenced = 0;

static void open(Card &c, D3D12_COMMAND_LIST_TYPE type)
{
	const D3D12_COMMAND_QUEUE_DESC q{type};
	HR(device->CreateCommandQueue(&q, IID_PPV_ARGS(&c.queue)));
	HR(device->CreateCommandAllocator(type, IID_PPV_ARGS(&c.memory)));
	HR(device->CreateCommandList(0, type, c.memory.Get(), nullptr, IID_PPV_ARGS(&c.list)));
}
static void run(Card &c)
{
	HR(c.list->Close());
	ID3D12CommandList *l = c.list.Get();
	c.queue->ExecuteCommandLists(1, &l);
	HR(c.queue->Signal(fence.Get(), ++fenced));
	while (fence->GetCompletedValue() < fenced) Sleep(0);
	if (FAILED(device->GetDeviceRemovedReason())) { check(false, "the graphics card stopped: 0x%08lx", device->GetDeviceRemovedReason()); finish(); }
	HR(c.memory->Reset());
	HR(c.list->Reset(c.memory.Get(), nullptr));
}
static ComPtr<ID3D12Resource> buffer(UINT64 size, bool up)
{
	const D3D12_HEAP_PROPERTIES p{up ? D3D12_HEAP_TYPE_UPLOAD : D3D12_HEAP_TYPE_READBACK};
	D3D12_RESOURCE_DESC d{D3D12_RESOURCE_DIMENSION_BUFFER, 0, size, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
	ComPtr<ID3D12Resource> r;
	HR(device->CreateCommittedResource(&p, D3D12_HEAP_FLAG_NONE, &d, up ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&r)));
	return r;
}
static ComPtr<ID3D12Resource> texture(UINT width, UINT height, DXGI_FORMAT f, bool written)
{
	const D3D12_HEAP_PROPERTIES p{D3D12_HEAP_TYPE_DEFAULT};
	D3D12_RESOURCE_DESC d{D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, width, height, 1, 1, f, {1, 0}, D3D12_TEXTURE_LAYOUT_UNKNOWN, written ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE};
	ComPtr<ID3D12Resource> r;
	HR(device->CreateCommittedResource(&p, D3D12_HEAP_FLAG_NONE, &d, written ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&r)));
	return r;
}
static void change(ID3D12Resource *r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b)
{
	D3D12_RESOURCE_BARRIER x{};
	x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
	direct.list->ResourceBarrier(1, &x);
}
static void fill(ID3D12Resource *r, const void *data, UINT bytes)
{
	const auto d = r->GetDesc();
	const UINT row = UINT(d.Width) * bytes, pitch = (row + 255) & ~255u;
	const auto up = buffer(UINT64(pitch) * d.Height, true);
	char *m;
	HR(up->Map(0, nullptr, reinterpret_cast<void **>(&m)));
	for (UINT y = 0; y < d.Height; ++y) memcpy(m + size_t(y) * pitch, static_cast<const char *>(data) + size_t(y) * row, row);
	const D3D12_TEXTURE_COPY_LOCATION to{r}, from{up.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {{0, {d.Format, UINT(d.Width), d.Height, 1, pitch}}}};
	change(r, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
	direct.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
	change(r, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	run(direct);
}
static Pixels read(ID3D12Resource *r)
{
	const auto back = buffer(UINT64(W) * 4 * H, false);
	const D3D12_TEXTURE_COPY_LOCATION from{r}, to{back.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {{0, {DXGI_FORMAT_R8G8B8A8_UNORM, W, H, 1, W * 4}}}};
	change(r, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
	direct.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
	change(r, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	run(direct);
	unsigned char *m;
	HR(back->Map(0, nullptr, reinterpret_cast<void **>(&m)));
	return Pixels(m, m + size_t(W) * 4 * H);
}

static bool person(float x, float y, float n) { const float cx = 700 + kWalk * n; return std::fabs(x - cx) < 60 - 20 * std::fabs(std::sin(y / 40)) && y > 220 && y < 640; }
static bool text(UINT x, UINT y) { return x >= 60 && x < 260 && y >= 60 && y < 90 && (x / 6 + y / 6) % 2; }
static Pixels picture(float n, bool texts)
{
	Pixels p(size_t(W) * H * 4);
	for (UINT y = 0; y < H; ++y)
		for (UINT x = 0; x < W; ++x) {
			unsigned char *q = &p[(size_t(y) * W + x) * 4];
			const bool someone = person(x + .5f, y + .5f, n);
			const float u = x + (someone ? -kWalk : kTurn) * n, v = float(y);
			for (int k = 0; k < 3; ++k) q[k] = (unsigned char)std::clamp((someone ? 70 : 140) + 45 * std::sin(u / (9 + 2 * k)) * std::cos(v / 11) + 40 * std::sin((u + v * k) / 37), 0.f, 255.f);
			if (texts && text(x, y)) q[0] = q[1] = 250, q[2] = 40;
			q[3] = 255;
		}
	return p;
}
static double likeness(const Pixels &a, const Pixels &b, bool onlyText)
{
	double sum = 0;
	size_t n = 0;
	for (UINT y = 0; y < H; ++y)
		for (UINT x = onlyText ? 0 : 40; x < (onlyText ? W : W - 40); ++x) {
			if (onlyText && !text(x, y)) continue;
			for (int k = 0; k < 3; ++k, ++n) sum += std::pow(double(a[(size_t(y) * W + x) * 4 + k]) - b[(size_t(y) * W + x) * 4 + k], 2);
		}
	return sum == 0 ? 99 : 10 * std::log10(65025.0 * double(n) / sum);
}

int main()
{
	giveWayToTheGame();
	const HMODULE mod = LoadLibraryW(L"libxess.dll");
	if (!mod) { check(false, "libxess.dll cannot be loaded"); finish(); }
	const auto ownFrames = reinterpret_cast<void (*)(int)>(GetProcAddress(mod, "npuFsr4OwnFrames"));
	const auto made = reinterpret_cast<unsigned long long (*)()>(GetProcAddress(mod, "npuFsr4FramesMade"));
	HR(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
	HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
	open(direct, D3D12_COMMAND_LIST_TYPE_DIRECT);
	open(beside, D3D12_COMMAND_LIST_TYPE_COMPUTE);

	ffxCreateBackendDX12Desc backend{};
	backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
	backend.device = device.Get();
	ffxCreateContextDescFrameGeneration c{};
	c.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
	c.header.pNext = &backend.header;
	c.flags = FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED | FFX_FRAMEGENERATION_ENABLE_DEPTH_INFINITE | FFX_FRAMEGENERATION_ENABLE_ASYNC_WORKLOAD_SUPPORT;
	c.displaySize = {W, H};
	c.maxRenderSize = {w, h};
	c.backBufferFormat = ffxApiGetSurfaceFormatDX12(DXGI_FORMAT_R8G8B8A8_UNORM);
	ffxContext context = nullptr;
	const int created = int(ffxCreateContext(&context, &c.header, nullptr));
	check(!created, "AMD's generator starts (%d)", created);
	if (created) finish();

	ComPtr<ID3D12Resource> colour[2], bare[2], motion = texture(w, h, DXGI_FORMAT_R16G16_FLOAT, false), depth = texture(w, h, DXGI_FORMAT_R32_FLOAT, false), out = texture(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, true);
	for (int i = 0; i < 2; ++i) colour[i] = texture(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, false), bare[i] = texture(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, false);
	UINT64 number = 10;
	int scene = 0;
	const auto half = [](float f) {                          // enough for these: no zero, no tiny ones
		if (f == 0) return uint16_t(0);
		uint32_t u;
		memcpy(&u, &f, 4);
		return uint16_t((u >> 16 & 0x8000) | (((u >> 23 & 255) - 112) << 10) | (u >> 13 & 1023));
	};
	int wrong = 0;
	// one picture of the game; true: the one between it and the one before is in out
	const auto show = [&](Card &card, bool hudless, bool reset, int count) {
		const int i = scene & 1;
		std::vector<uint16_t> m(size_t(w) * h * 2);
		std::vector<float> z(size_t(w) * h);
		for (UINT y = 0; y < h; ++y)
			for (UINT x = 0; x < w; ++x) {
				const bool someone = person(x * 2 + 1.f, y * 2 + 1.f, float(scene));
				m[(size_t(y) * w + x) * 2] = half((someone ? -kWalk : kTurn) / W);     // the game's: a share of the picture
				z[size_t(y) * w + x] = someone ? .05f : .002f;
			}
		fill(motion.Get(), m.data(), 4);
		fill(depth.Get(), z.data(), 4);
		fill(colour[i].Get(), picture(float(scene), true).data(), 4);
		if (hudless) fill(bare[i].Get(), picture(float(scene), false).data(), 4);
		ffxConfigureDescFrameGeneration f{};
		f.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
		f.frameGenerationEnabled = true;
		f.allowAsyncWorkloads = &card == &beside;
		f.flags = FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY;
		f.generationRect = {0, 0, int(W), int(H)};
		f.frameID = number;
		if (hudless) f.HUDLessColor = ffxApiGetResourceDX12(bare[i].Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
		wrong |= int(ffxConfigure(&context, &f.header));
		ffxDispatchDescFrameGenerationPrepareCameraInfo camera{};
		camera.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_CAMERAINFO;
		camera.cameraUp[1] = camera.cameraRight[0] = camera.cameraForward[2] = 1;
		ffxDispatchDescFrameGenerationPrepare p{};
		p.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE;
		p.header.pNext = &camera.header;
		p.frameID = number;
		p.flags = f.flags;
		p.commandList = direct.list.Get();
		p.renderSize = {w, h};
		p.motionVectorScale = {float(w), float(h)};
		p.frameTimeDelta = 25;
		p.cameraNear = FLT_MAX;
		p.cameraFar = .02f;
		p.cameraFovAngleVertical = .9f;
		p.viewSpaceToMetersFactor = 1;
		p.depth = ffxApiGetResourceDX12(depth.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
		p.motionVectors = ffxApiGetResourceDX12(motion.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
		wrong |= int(ffxDispatch(&context, &p.header));
		run(direct);
		ffxDispatchDescFrameGeneration g{};
		g.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION;
		g.commandList = card.list.Get();
		g.presentColor = ffxApiGetResourceDX12(colour[i].Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
		g.outputs[0] = ffxApiGetResourceDX12(out.Get(), FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
		g.numGeneratedFrames = UINT(count);
		g.reset = reset;
		g.backbufferTransferFunction = FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
		g.minMaxLuminance[1] = 300;
		g.generationRect = f.generationRect;
		g.frameID = number++;
		wrong |= int(ffxDispatch(&context, &g.header));
		run(card);
		++scene;
	};
	const auto truth = [&] { return picture(scene - 1.5f, true); };
	const auto several = [&](Card &card, bool hudless) { scene = 0; ++number; for (int i = 0; i < 6; ++i) show(card, hudless, false, 1); return read(out.Get()); };

	ownFrames(0);
	const Pixels amds = several(direct, false);
	check(!made() && !wrong, "AMD's own: %.1f dB from the true picture, its texts %.1f", likeness(amds, truth(), false), likeness(amds, truth(), true));
	const double theirs = likeness(amds, truth(), false);
	ownFrames(1);
	unsigned long long before = made();
	const Pixels ours = several(direct, false);
	check(made() == before + 6 && !wrong, "ours is asked instead, %llu times", made() - before);
	const double own = likeness(ours, truth(), false), letters = likeness(ours, truth(), true);
	check(own > 25 && own > theirs - 2, "ours: %.1f dB from the true picture", own);
	check(letters > 40, "a text that stands still stays as it is: %.1f dB", letters);
	const Pixels without = several(direct, true);
	check(likeness(without, truth(), true) > 40 && likeness(without, truth(), false) > own - 1, "with the game's picture without texts: %.1f dB, the texts %.1f", likeness(without, truth(), false), likeness(without, truth(), true));
	const Pixels apart = several(beside, false);
	check(likeness(apart, ours, false) > 60, "beside the game's other work (a compute queue): the same picture");
	show(direct, false, true, 1);
	check(likeness(read(out.Get()), picture(scene - 1.f, true), false) > 90, "after a cut: the new picture, nothing of the old one");
	show(direct, false, false, 1);
	check(likeness(read(out.Get()), truth(), false) > 25, "and then in between again");
	++number;
	show(direct, false, false, 1);
	check(likeness(read(out.Get()), picture(scene - 1.f, true), false) > 90, "a number left out counts as a cut");
	before = made();
	ownFrames(0);
	for (int i = 0; i < 4; ++i) show(direct, false, false, 1);
	check(made() == before && !wrong && likeness(read(out.Get()), truth(), false) > theirs - 3, "AMD's again: %.1f dB", likeness(read(out.Get()), truth(), false));
	ownFrames(1);
	for (int i = 0; i < 4; ++i) show(direct, false, false, 1);
	check(made() == before + 4 && likeness(read(out.Get()), truth(), false) > own - 1, "and ours again: %.1f dB", likeness(read(out.Get()), truth(), false));
	check(device->GetDeviceRemovedReason() == S_OK, "the graphics card is well");
	finish();
}
