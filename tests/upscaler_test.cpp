#include <cstring>
// Tests FSR 4 on the NPU without the game: plays a short made-up scene through libxess.dll the way the game does it (the
// upscaler's list in the middle of several, three pictures on their way at once), and compares what comes out with how
// the scene really looks. Then it changes sizes and stops the helper, and the same scene must give the same picture.
#include "test.h"
#include <DirectXPackedVector.h>
#include <algorithm>
#include <cmath>
#include "../third_party/xess/xess.h"
#include "../third_party/xess/xess_d3d12.h"

using DirectX::PackedVector::XMConvertFloatToHalf;
using DirectX::PackedVector::XMConvertHalfToFloat;

constexpr int kPictures = 24, kOnTheWay = 3;

#ifndef OWN_SCENE                                        // delay_test.cpp has its own, and uses the rest
// The scene: a pattern that glides past, with a round thing standing still in front of it. Places go from 0 to 1.
constexpr float kSpeed = .0021f;                                         // of the width, per picture
static bool inFront(float u, float v) { return hypotf((u - .5f) * 16 / 9, v - .5f) < .2f; }
static void colourAt(float u, float v, int picture, float *rgb)
{
	if (!inFront(u, v)) u -= kSpeed * picture;
	const bool front = inFront(u + (inFront(u, v) ? 0 : 9), v);
	const float wave = .5f + .25f * sinf(u * 190) + .25f * sinf(v * 130 + u * 40), bar = fmodf(u * 30 + 60, 1) < .12f ? .6f : 0;
	rgb[0] = front ? .7f + .2f * wave : .15f + .3f * wave;
	rgb[1] = front ? .3f * wave : .2f + bar;
	rgb[2] = front ? .1f : .5f - .3f * wave;
}
static void movedAt(float u, float v, int, float *to) { to[0] = inFront(u, v) ? 0 : -kSpeed; to[1] = 0; }     // to where it was in the last picture
static float depthAt(float u, float v, int) { return inFront(u, v) ? .5f : .01f; }                            // near is bigger, as in the game
#endif
static float halton(int i, int base)
{
	float f = 1, r = 0;
	for (; i; i /= base) r += (f /= base) * (i % base);
	return r;
}

struct Mode {
	UINT w, h, outW, outH;
	xess_quality_settings_t quality;
	int network;
};

static HMODULE mod;
static ComPtr<ID3D12Device> device;
static ComPtr<ID3D12CommandQueue> queue;
static ComPtr<ID3D12CommandAllocator> allocators[kOnTheWay][3];
static ComPtr<ID3D12GraphicsCommandList> lists[3];
static ComPtr<ID3D12Fence> fence;
static HANDLE event;
static UINT64 shown = 0;
static xess_context_handle_t context;
static Mode mode;
static ComPtr<ID3D12Resource> inputs[3], output, upload, readback;       // inputs: colour, motion, depth
static UINT64 offsets[3], pictureBytes;
static UINT rows[3];
static bool rubbish = false;                             // as the game leaves in the last columns when the width is not whole blocks of 8

static int state() { static const auto f = reinterpret_cast<int (*)()>(GetProcAddress(mod, "npuFsr4State")); return f(); }
static int network() { static const auto f = reinterpret_cast<int (*)()>(GetProcAddress(mod, "npuFsr4Network")); return f(); }
static double npuMs() { static const auto f = reinterpret_cast<double (*)()>(GetProcAddress(mod, "npuFsr4Milliseconds")); return f(); }
static double cardMs() { static const auto f = reinterpret_cast<double (*)()>(GetProcAddress(mod, "npuFsr4CardMilliseconds")); return f(); }
static int problem() { static const auto f = reinterpret_cast<int (*)()>(GetProcAddress(mod, "npuFsr4Problem")); return f(); }     // what the player is told: 0 nothing, 3 the NPU cannot be used, trying again, 4 given up
#define XESS(name) reinterpret_cast<decltype(&name)>(GetProcAddress(mod, #name))

static void waitFor(UINT64 value)
{
	if (fence->GetCompletedValue() >= value) return;
	HR(fence->SetEventOnCompletion(value, event));
	if (WaitForSingleObject(event, 10000)) { check(false, "the graphics card does not answer"); finish(); }
}

static void setMode(const Mode &m)
{
	waitFor(shown);
	mode = m;
	xess_d3d12_init_params_t p{};
	p.outputResolution = {m.outW, m.outH};
	p.qualitySetting = m.quality;
	p.initFlags = XESS_INIT_FLAG_INVERTED_DEPTH | XESS_INIT_FLAG_USE_NDC_VELOCITY;
	if (const auto r = XESS(xessD3D12Init)(context, &p)) check(false, "xessD3D12Init: %d", int(r));
	XESS(xessSetVelocityScale)(context, 2, -2);

	constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	inputs[0] = makeTexture(device.Get(), m.w, m.h, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, kRead);
	inputs[1] = makeTexture(device.Get(), m.w, m.h, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_NONE, kRead);
	inputs[2] = makeTexture(device.Get(), m.w, m.h, DXGI_FORMAT_R32G8X24_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, kRead);
	output = makeTexture(device.Get(), m.outW, m.outH, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	readback = makeBuffer(device.Get(), D3D12_HEAP_TYPE_READBACK, UINT64(rowBytes(m.outW * 8)) * m.outH);

	rows[0] = rowBytes(m.w * 8);
	rows[1] = rows[2] = rowBytes(m.w * 4);
	pictureBytes = 0;
	for (int i = 0; i < 3; ++i) {
		offsets[i] = pictureBytes;
		pictureBytes = (pictureBytes + UINT64(rows[i]) * m.h + 511) & ~511ull;
	}
	upload = makeBuffer(device.Get(), D3D12_HEAP_TYPE_UPLOAD, pictureBytes * kPictures);
	unsigned char *memory;
	HR(upload->Map(0, nullptr, reinterpret_cast<void **>(&memory)));
	for (int n = 0; n < kPictures; ++n, memory += pictureBytes) {
		const float jitterX = halton(n + 1, 2) - .5f, jitterY = halton(n + 1, 3) - .5f;
		for (UINT y = 0; y < m.h; ++y) {
			auto *colour = reinterpret_cast<uint16_t *>(memory + offsets[0] + size_t(y) * rows[0]), *motion = reinterpret_cast<uint16_t *>(memory + offsets[1] + size_t(y) * rows[1]);
			auto *depth = reinterpret_cast<float *>(memory + offsets[2] + size_t(y) * rows[2]);
			for (UINT x = 0; x < m.w; ++x) {
				const float u = (x + .5f - jitterX) / m.w, v = (y + .5f - jitterY) / m.h;     // the jitter moves the picture: the sample is the centre minus it, as XeSS and FSR 4 both take it
				float rgb[3];
				colourAt(u, v, n, rgb);
				if (rubbish && x >= (m.w & ~7u) && y > m.h / 3 && y < m.h * 2 / 3 && (x * 7 + y * 13 + n * 5) % 3 == 0) {
					rgb[0] = rgb[1] = rgb[2] = 0;
					rgb[(x + y + n) % 3] = 40.f * float(1 + (x * 31 + y * 17 + n * 11) % 50);
				}
				for (int c = 0; c < 3; ++c) colour[x * 4 + c] = XMConvertFloatToHalf(rgb[c]);
				colour[x * 4 + 3] = XMConvertFloatToHalf(1);
				float moved[2];
				movedAt(u, v, n, moved);
				motion[x * 2] = XMConvertFloatToHalf(moved[0]);
				motion[x * 2 + 1] = XMConvertFloatToHalf(moved[1]);
				depth[x] = depthAt(u, v, n);
			}
		}
	}
	upload->Unmap(0, nullptr);
}

static void draw(int n, bool keep = false, bool forget = false)
{
	const int ring = int(shown % kOnTheWay);
	if (shown >= kOnTheWay) waitFor(shown + 1 - kOnTheWay);
	for (int i = 0; i < 3; ++i) {
		HR(allocators[ring][i]->Reset());
		HR(lists[i]->Reset(allocators[ring][i].Get(), nullptr));
	}
	constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kTo = D3D12_RESOURCE_STATE_COPY_DEST;
	static constexpr DXGI_FORMAT formats[3] = {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R32_TYPELESS};
	for (int i = 0; i < 3; ++i) {
		const auto before = transition(inputs[i].Get(), kRead, kTo), after = transition(inputs[i].Get(), kTo, kRead);
		const D3D12_TEXTURE_COPY_LOCATION to{inputs[i].Get()};
		D3D12_TEXTURE_COPY_LOCATION from{upload.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
		from.PlacedFootprint = {pictureBytes * n + offsets[i], {formats[i], mode.w, mode.h, 1, rows[i]}};
		lists[0]->ResourceBarrier(1, &before);
		lists[0]->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
		lists[0]->ResourceBarrier(1, &after);
	}

	xess_d3d12_execute_params_t p{};
	p.pColorTexture = inputs[0].Get();
	p.pVelocityTexture = inputs[1].Get();
	p.pDepthTexture = inputs[2].Get();
	p.pOutputTexture = output.Get();
	p.jitterOffsetX = halton(n + 1, 2) - .5f;
	p.jitterOffsetY = halton(n + 1, 3) - .5f;
	p.exposureScale = 1;
	p.resetHistory = forget;
	p.inputWidth = mode.w;
	p.inputHeight = mode.h;
	static const auto execute = XESS(xessD3D12Execute);
	if (const auto r = execute(context, lists[1].Get(), &p)) { check(false, "xessD3D12Execute: %d", int(r)); finish(); }

	if (keep) {
		const auto before = transition(output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE), after = transition(output.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		D3D12_TEXTURE_COPY_LOCATION to{readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
		const D3D12_TEXTURE_COPY_LOCATION from{output.Get()};
		to.PlacedFootprint = {0, {DXGI_FORMAT_R16G16B16A16_FLOAT, mode.outW, mode.outH, 1, rowBytes(mode.outW * 8)}};
		lists[2]->ResourceBarrier(1, &before);
		lists[2]->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
		lists[2]->ResourceBarrier(1, &after);
	}
	ID3D12CommandList *all[3];
	for (int i = 0; i < 3; ++i) {
		HR(lists[i]->Close());
		all[i] = lists[i].Get();
	}
	queue->ExecuteCommandLists(3, all);
	HR(queue->Signal(fence.Get(), ++shown));
}

// Draws the first picture again and again until FSR 4 runs with the right network.
static bool waitUntilReady(ULONGLONG patience = 60000)
{
	for (const ULONGLONG start = GetTickCount64(); state() != 3 && GetTickCount64() - start < patience; Sleep(5)) {
		draw(0);
		if (state() != 2 || network() != mode.network) continue;
		draw(0);                                         // it may have got ready after the last one was drawn
		return true;
	}
	return false;
}

struct Result { std::vector<uint16_t> pixels; double likeness, edge; };     // edge: in those columns only
// The scene from the beginning. FSR 4 shows every picture one later (late 1), or not with "No picture delay" (0).
static Result play(int late = 1)
{
	draw(0);                                             // always from the same start, also when FSR 4 has just begun
	draw(0);
	for (int i = 0; i < kPictures; ++i) draw(i, i == kPictures - 1, i == 0);
	waitFor(shown);
	Result r{std::vector<uint16_t>(size_t(mode.outW) * mode.outH * 4), 0, 0};
	const unsigned char *memory;
	HR(readback->Map(0, nullptr, reinterpret_cast<void **>(const_cast<unsigned char **>(&memory))));
	double sum = 0, edge = 0;
	size_t atEdge = 0;
	const UINT edgeFrom = UINT(UINT64(mode.w & ~7u) * mode.outW / mode.w);
	for (UINT y = 0; y < mode.outH; ++y) {
		uint16_t *row = &r.pixels[size_t(y) * mode.outW * 4];
		memcpy(row, memory + size_t(y) * rowBytes(mode.outW * 8), mode.outW * 8);
		for (UINT x = 0; x < mode.outW; ++x) {
			float rgb[3];
			colourAt((x + .5f) / mode.outW, (y + .5f) / mode.outH, kPictures - 1 - late, rgb);
			double off = 0;
			for (int c = 0; c < 3; ++c) off += pow(std::clamp(XMConvertHalfToFloat(row[x * 4 + c]), 0.f, 1.f) - rgb[c], 2);
			sum += off;
			if (x >= edgeFrom && y > mode.outH / 3 && y < mode.outH * 2 / 3) edge += off, ++atEdge;
		}
	}
	readback->Unmap(0, nullptr);
	r.likeness = -10 * log10(sum / (3.0 * mode.outW * mode.outH));
	r.edge = atEdge ? -10 * log10(edge / (3.0 * double(atEdge))) : 0;
	return r;
}
// The same number before and after a change of the code, on the same computer, means exactly the same picture.
static unsigned numberOf(const Result &r)
{
	unsigned n = 2166136261;
	for (const uint16_t v : r.pixels) n = (n ^ v) * 16777619;
	return n;
}

// Only our own helper, never one that a game has started.
static bool stopHelper(bool freeze)
{
	bool found = false;
	const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	PROCESSENTRY32W e{sizeof e};
	for (BOOL more = Process32FirstW(all, &e); more; more = Process32NextW(all, &e)) {
		if (_wcsicmp(e.szExeFile, L"npu_helper.exe") || e.th32ParentProcessID != GetCurrentProcessId()) continue;
		const HANDLE p = OpenProcess(PROCESS_TERMINATE | PROCESS_SUSPEND_RESUME, FALSE, e.th32ProcessID);
		static const auto suspend = reinterpret_cast<LONG(NTAPI *)(HANDLE)>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtSuspendProcess"));
		if (freeze) suspend(p);
		else TerminateProcess(p, 1);
		CloseHandle(p);
		found = true;
	}
	CloseHandle(all);
	return found;
}
#ifndef OWN_SCENE
static bool waitForXess()                                // and the player is told why
{
	for (const ULONGLONG start = GetTickCount64(); GetTickCount64() - start < 10000; Sleep(5)) {
		draw(0);
		if (state() != 2 && problem() >= 3) return true;
	}
	return false;
}

int main(int argc, char **argv)                          // edge: only the check of the last columns
{
	const bool edgeOnly = argc > 1 && !strcmp(argv[1], "edge");
	giveWayToTheGame();
	writeSettings(0);
	mod = LoadLibraryW(L"libxess.dll");
	if (!mod) { check(false, "libxess.dll cannot be loaded"); finish(); }
	ComPtr<IDXGIFactory6> factory;
	ComPtr<IDXGIAdapter1> adapter;
	HR(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
	HR(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)));
	HR(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
	const D3D12_COMMAND_QUEUE_DESC q{};
	HR(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)));
	HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
	event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	for (auto &ring : allocators)
		for (auto &a : ring) HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)));
	for (int i = 0; i < 3; ++i) {
		HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[0][i].Get(), nullptr, IID_PPV_ARGS(&lists[i])));
		lists[i]->Close();
	}
	if (XESS(xessD3D12CreateContext)(device.Get(), &context)) { check(false, "xessD3D12CreateContext"); finish(); }

	static constexpr Mode modes[] = {
		{1130, 636, 1920, 1080, XESS_QUALITY_SETTING_QUALITY, 2}, {640, 360, 1920, 1080, XESS_QUALITY_SETTING_ULTRA_PERFORMANCE, 3},
		{1280, 720, 2560, 1440, XESS_QUALITY_SETTING_BALANCED, 0}, {853, 480, 2560, 1440, XESS_QUALITY_SETTING_ULTRA_PERFORMANCE, 1},
		{847, 529, 1440, 900, XESS_QUALITY_SETTING_QUALITY, 2}, {1152, 720, 2304, 1440, XESS_QUALITY_SETTING_BALANCED, 0},
		// above 2K the 4K network: the laptop's own screen, and 4K
		{1694, 1059, 2880, 1800, XESS_QUALITY_SETTING_QUALITY, 4}, {1920, 1080, 3840, 2160, XESS_QUALITY_SETTING_BALANCED, 4},
		{1280, 720, 3840, 2160, XESS_QUALITY_SETTING_ULTRA_PERFORMANCE, 5}};
	const auto lastColumns = [&] {
		setMode(modes[4]);
		if (!waitUntilReady()) { check(false, "the last columns: FSR 4 does not get ready"); return; }
		const Result clean = play();
		rubbish = true;
		setMode(modes[4]);
		waitUntilReady();
		const Result r = play();
		rubbish = false;
		check(r.edge > clean.likeness && r.likeness > clean.likeness - .1, "rubbish from the game in the last %u columns: there %.1f dB from the real scene (%.1f without it), the whole picture %.1f (%.1f)",
			modes[4].w & 7, r.edge, clean.edge, r.likeness, clean.likeness);
	};
	if (edgeOnly) { lastColumns(); finish(); }
	setMode(modes[0]);
	bool stopped = false;
	for (int i = 0; i < 2000 && !stopped; ++i, Sleep(5)) {
		draw(0);
		stopped = stopHelper(false);
	}
	check(stopped && waitForXess() && state() == 1, "the helper ends before it gets going: the player is told");
	check(waitUntilReady(40000) && !problem(), "and FSR 4 tries again by itself");
	Result first;
	for (const Mode &m : modes) {
		setMode(m);
		if (!waitUntilReady()) { check(false, "%ux%u to %ux%u: FSR 4 does not get ready", m.w, m.h, m.outW, m.outH); finish(); }
		Result r = play();
		check(r.likeness > 20, "%ux%u to %ux%u: %.1f dB from the real scene, number %08x (NPU %.1f ms, card %.1f ms)", m.w, m.h, m.outW, m.outH, r.likeness, numberOf(r), npuMs(), cardMs());
		if (&m == modes) first = std::move(r);
	}
	lastColumns();
	const auto same = [&](const char *when) {
		const Result r = play();
		size_t other = 0;
		float most = 0;
		for (size_t i = 0; i < r.pixels.size(); ++i) {
			other += r.pixels[i] != first.pixels[i];
			most = std::max(most, fabsf(XMConvertHalfToFloat(r.pixels[i]) - XMConvertHalfToFloat(first.pixels[i])));
		}
		check(!other, "%s: the same picture as the first time (%zu numbers differ, at most %.4f), %.1f dB from the real scene, number %08x", when, other, most, r.likeness, numberOf(r));
	};
	setMode(modes[0]);
	waitUntilReady();
	same("back to the first size");

	{                                                        // no picture delay: what is shown is where it is now, and the memory is the same as without
		static const auto noDelay = reinterpret_cast<void (*)(int)>(GetProcAddress(mod, "npuFsr4NoDelay"));
		noDelay(1);
		const Result now = play(0);
		check(now.likeness > first.likeness - 1.5, "no picture delay: %.1f dB from the scene as it is now (one picture late it is %.1f from its own)", now.likeness, first.likeness);
		noDelay(0);
		same("without it again");
	}
	for (const bool freeze : {false, true, false}) {
		stopHelper(freeze);
		check(waitForXess(), "the helper %s: XeSS takes over and the player is told", freeze ? "freezes" : "ends");
		check(waitUntilReady(20000) && !problem(), "and FSR 4 comes back by itself");
		same("after that");
	}
	stopHelper(false);
	check(waitForXess() && !waitUntilReady(7000) && state() == 1 && problem() == 3, "the fourth time in a row FSR 4 rests longer, and the player is told");
	check(waitUntilReady(20000) && !problem(), "and then comes back by itself");
	same("after that");
	for (int i = 0; i < 60; ++i) draw(i % kPictures);
	waitFor(shown);
	check(device->GetDeviceRemovedReason() == S_OK, "XeSS goes on, the graphics card is well");
	finish();
}
#endif
