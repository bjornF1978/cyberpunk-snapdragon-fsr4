// Tests, without the game, the people in scene colour, the photo key and the record key. A picture of the game is the finished
// picture, and its depth (a .npy file of 16-bit numbers) is what FSR 4 gets. Nothing moves. The game's own colours before its
// tone mapping are not in the saved pictures: FSR 4 gets the picture made linear again, where everything burned out to white is
// taken to be four times as bright, as a light would be. The left half of the picture is said to be skin.
//   people_test.exe <picture.rgba> <width> <height> <depth.npy> <result folder>      (see test.ps1)
#include "test.h"
#include <DirectXPackedVector.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include "../third_party/xess/xess.h"
#include "../third_party/xess/xess_d3d12.h"

constexpr UINT kBuffers = 3, kInputW = 1280, kInputH = 720;
constexpr DXGI_FORMAT kFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
using Pixels = std::vector<unsigned char>;

static int w, h, outW, outH;
static ID3D12Resource *(*realPicture)(unsigned);
static HMODULE mod;
static ComPtr<ID3D12Device> device;
static ComPtr<ID3D12CommandQueue> queue;
static ComPtr<IDXGISwapChain3> chain;
static ComPtr<ID3D12Resource> picture, upload, readback, colour, shaken, motion, depth, shakenDepth, output;
// shaken: a pixel off, as the game's own picture every other time
static ComPtr<ID3D12CommandAllocator> allocators[kBuffers];
static ComPtr<ID3D12GraphicsCommandList> list;
static ComPtr<ID3D12Fence> fence;
static HANDLE event;
static UINT64 signals = 0, signalOf[kBuffers]{};
static xess_context_handle_t context;
#define MOD(type, name) reinterpret_cast<type>(GetProcAddress(mod, name))
#define XESS(name) MOD(decltype(&name), #name)

static void waitFor(UINT64 value)
{
	if (fence->GetCompletedValue() >= value) return;
	HR(fence->SetEventOnCompletion(value, event));
	WaitForSingleObject(event, 5000);
}
static void begin(UINT i)
{
	waitFor(signalOf[i]);
	HR(allocators[i]->Reset());
	HR(list->Reset(allocators[i].Get(), nullptr));
}
static void send(UINT i)
{
	HR(list->Close());
	ID3D12CommandList *lists[] = {list.Get()};
	queue->ExecuteCommandLists(1, lists);
	HR(queue->Signal(fence.Get(), signalOf[i] = ++signals));
}
static void change(ID3D12Resource *r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
	const auto b = transition(r, from, to);
	list->ResourceBarrier(1, &b);
}
static ComPtr<ID3D12Resource> filled(UINT width, UINT height, DXGI_FORMAT format, UINT bytes, const void *pixels, bool one, D3D12_RESOURCE_STATES state)
{
	auto r = makeTexture(device.Get(), width, height, format, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
	unsigned char *memory;
	HR(upload->Map(0, nullptr, reinterpret_cast<void **>(&memory)));
	for (UINT y = 0; y < height; ++y)
		for (UINT x = 0; x < width; ++x) memcpy(memory + size_t(y) * rowBytes(width * bytes) + size_t(x) * bytes, static_cast<const unsigned char *>(pixels) + (one ? 0 : (size_t(y) * width + x) * bytes), bytes);
	upload->Unmap(0, nullptr);
	begin(0);
	D3D12_TEXTURE_COPY_LOCATION from{upload.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
	from.PlacedFootprint.Footprint = {format, width, height, 1, rowBytes(width * bytes)};
	const D3D12_TEXTURE_COPY_LOCATION to{r.Get()};
	list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
	change(r.Get(), D3D12_RESOURCE_STATE_COPY_DEST, state);
	send(0);
	waitFor(signals);
	return r;
}

static void showOne(double milliseconds)
{
	static LARGE_INTEGER last{}, frequency{};
	if (!frequency.QuadPart) QueryPerformanceFrequency(&frequency);
	for (LARGE_INTEGER now;; YieldProcessor()) {
		QueryPerformanceCounter(&now);
		if (double(now.QuadPart - last.QuadPart) * 1000 / frequency.QuadPart >= milliseconds) {
			last = now;
			break;
		}
	}
	for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&m);
	const UINT i = chain->GetCurrentBackBufferIndex();
	begin(i);
	xess_d3d12_execute_params_t p{};
	static int number = 0;
	const bool odd = number++ % 2;
	p.pColorTexture = (odd ? shaken : colour).Get();
	p.pVelocityTexture = motion.Get();
	p.pDepthTexture = (odd ? shakenDepth : depth).Get();
	p.pOutputTexture = output.Get();
	p.exposureScale = 1;
	p.inputWidth = kInputW;
	p.inputHeight = kInputH;
	static const auto execute = XESS(xessD3D12Execute);
	if (execute(context, list.Get(), &p)) { check(false, "xessD3D12Execute"); finish(); }
	ComPtr<ID3D12Resource> buffer;
	HR(chain->GetBuffer(i, IID_PPV_ARGS(&buffer)));
	change(buffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
	const D3D12_TEXTURE_COPY_LOCATION to{buffer.Get()}, from{picture.Get()};
	list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
	change(buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
	send(i);
	HR(chain->Present(0, 0));
}
static Pixels shown()
{
	const UINT i = (chain->GetCurrentBackBufferIndex() + kBuffers - 1) % kBuffers;
	ComPtr<ID3D12Resource> buffer = realPicture(i);
	if (!buffer) HR(chain->GetBuffer(i, IID_PPV_ARGS(&buffer)));
	begin(i);
	change(buffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
	D3D12_TEXTURE_COPY_LOCATION to{readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
	const D3D12_TEXTURE_COPY_LOCATION from{buffer.Get()};
	to.PlacedFootprint.Footprint = {kFormat, UINT(outW), UINT(outH), 1, rowBytes(outW * 4)};
	list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
	change(buffer.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
	send(i);
	waitFor(signals);
	const unsigned char *memory;
	Pixels pixels(size_t(outW) * outH * 4);
	HR(readback->Map(0, nullptr, reinterpret_cast<void **>(const_cast<unsigned char **>(&memory))));
	for (int y = 0; y < outH; ++y) memcpy(pixels.data() + size_t(y) * outW * 4, memory + size_t(y) * rowBytes(outW * 4), size_t(outW) * 4);
	readback->Unmap(0, nullptr);
	return pixels;
}

static std::string results;
static void save(const std::string &name, const Pixels &p)
{
	FILE *f = nullptr;
	if (fopen_s(&f, (results + "\\" + name).c_str(), "wb")) return;
	fwrite(p.data(), 1, p.size(), f);
	fclose(f);
}

// The depth as the test mod saved it: numpy's own format, 16-bit numbers, rows of the picture
static std::vector<float> readDepth(const char *file, int &dw, int &dh)
{
	std::vector<float> d;
	FILE *f = nullptr;
	if (fopen_s(&f, file, "rb")) return d;
	char head[10];
	fread(head, 1, 10, f);
	const int length = (unsigned char)head[8] | (unsigned char)head[9] << 8;
	std::string header(size_t(length), ' ');
	fread(header.data(), 1, header.size(), f);
	if (header.find("<f2") == std::string::npos || sscanf_s(header.c_str() + header.find("'shape': (") + 10, "%d, %d", &dh, &dw) != 2) { fclose(f); return d; }
	std::vector<uint16_t> half(size_t(dw) * dh);
	fread(half.data(), 2, half.size(), f);
	fclose(f);
	for (auto v : half) d.push_back(DirectX::PackedVector::XMConvertHalfToFloat(v));
	return d;
}

int main(int count, char **arguments)
{
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	if (count != 6) { printf("start it with test.ps1\n"); return 100; }
	giveWayToTheGame();
	w = atoi(arguments[2]);
	h = atoi(arguments[3]);
	results = arguments[5];
	Pixels whole(size_t(w) * h * 4);
	FILE *f = nullptr;
	if (fopen_s(&f, arguments[1], "rb") || fread(whole.data(), 1, whole.size(), f) != whole.size()) { check(false, "cannot read %s", arguments[1]); finish(); }
	fclose(f);
	int dw = 0, dh = 0;
	const auto shot = readDepth(arguments[4], dw, dh);
	if (shot.empty()) { check(false, "cannot read the depth %s", arguments[4]); finish(); }
	std::vector<float> depths(size_t(kInputW) * kInputH);
	for (UINT y = 0; y < kInputH; ++y)
		for (UINT x = 0; x < kInputW; ++x) depths[size_t(y) * kInputW + x] = shot[size_t(y * dh / kInputH) * dw + x * dw / kInputW];
	writeSettings(1);
	mod = LoadLibraryW(L"libxess.dll");
	if (!mod) { check(false, "libxess.dll cannot be loaded"); finish(); }
	Sleep(300);
	WNDCLASSW type{};
	type.lpfnWndProc = DefWindowProcW;
	type.hInstance = GetModuleHandleW(nullptr);
	type.lpszClassName = L"people_test";
	RegisterClassW(&type);
	const HWND hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"people_test", L"people_test", WS_POPUP, 0, 0, w, h, nullptr, nullptr, type.hInstance, nullptr);
	HR(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
	const D3D12_COMMAND_QUEUE_DESC q{};
	HR(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)));
	HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
	event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	for (auto &a : allocators) HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)));
	HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[0].Get(), nullptr, IID_PPV_ARGS(&list)));
	list->Close();
	const UINT64 bytes = UINT64(rowBytes(std::max(w, 4096) * 4)) * std::max(h, 2304);
	upload = makeBuffer(device.Get(), D3D12_HEAP_TYPE_UPLOAD, bytes);
	readback = makeBuffer(device.Get(), D3D12_HEAP_TYPE_READBACK, bytes);
	realPicture = MOD(ID3D12Resource *(*)(unsigned), "npuFsr4RealPicture");
	using DirectX::PackedVector::XMConvertFloatToHalf;
	constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	picture = filled(w, h, kFormat, 4, whole.data(), false, D3D12_RESOURCE_STATE_COPY_SOURCE);
	std::vector<uint16_t> linear(size_t(kInputW) * kInputH * 4);
	for (UINT y = 0; y < kInputH; ++y)
		for (UINT x = 0; x < kInputW; ++x) {
			const unsigned char *c = whole.data() + (size_t(y * h / kInputH) * w + x * w / kInputW) * 4;
			const float burned = std::max({c[0], c[1], c[2]}) >= 250 ? 4.f : 1.f;
			for (int k = 0; k < 4; ++k) linear[(size_t(y) * kInputW + x) * 4 + k] = XMConvertFloatToHalf(k < 3 ? std::pow(c[k] / 255.f, 2.2f) * burned : 1.f);
		}
	std::vector<uint16_t> moved(linear.size());
	for (UINT y = 0; y < kInputH; ++y)
		for (UINT x = 0; x < kInputW; ++x) memcpy(&moved[(size_t(y) * kInputW + x) * 4], &linear[(size_t(std::min(y + 1, kInputH - 1)) * kInputW + std::min(x + 1, kInputW - 1)) * 4], 8);
	const uint16_t still[2] = {};
	colour = filled(kInputW, kInputH, DXGI_FORMAT_R16G16B16A16_FLOAT, 8, linear.data(), false, kRead);
	shaken = filled(kInputW, kInputH, DXGI_FORMAT_R16G16B16A16_FLOAT, 8, moved.data(), false, kRead);
	motion = filled(kInputW, kInputH, DXGI_FORMAT_R16G16_FLOAT, 4, still, true, kRead);
	depth = filled(kInputW, kInputH, DXGI_FORMAT_R32_TYPELESS, 4, depths.data(), false, kRead);
	std::vector<float> movedDepths(depths.size());
	for (UINT y = 0; y < kInputH; ++y)
		for (UINT x = 0; x < kInputW; ++x) movedDepths[size_t(y) * kInputW + x] = depths[size_t(std::min(y + 1, kInputH - 1)) * kInputW + std::min(x + 1, kInputW - 1)];
	shakenDepth = filled(kInputW, kInputH, DXGI_FORMAT_R32_TYPELESS, 4, movedDepths.data(), false, kRead);
	output = makeTexture(device.Get(), 2560, 1440, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	if (XESS(xessD3D12CreateContext)(device.Get(), &context)) { check(false, "xessD3D12CreateContext"); finish(); }
	xess_d3d12_init_params_t p{};
	p.outputResolution = {2560, 1440};
	p.qualitySetting = XESS_QUALITY_SETTING_BALANCED;
	p.initFlags = XESS_INIT_FLAG_INVERTED_DEPTH | XESS_INIT_FLAG_USE_NDC_VELOCITY;
	if (XESS(xessD3D12Init)(context, &p)) { check(false, "xessD3D12Init"); finish(); }
	XESS(xessSetVelocityScale)(context, 2, -2);
	const DXGI_SWAP_CHAIN_DESC1 d{UINT(w), UINT(h), kFormat, FALSE, {1, 0}, DXGI_USAGE_RENDER_TARGET_OUTPUT, kBuffers, DXGI_SCALING_STRETCH, DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL};
	ComPtr<IDXGIFactory4> factory;
	ComPtr<IDXGISwapChain1> c;
	HR(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
	HR(factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &d, nullptr, nullptr, &c));
	HR(c.As(&chain));
	ComPtr<ID3D12Resource> first = realPicture(0);
	if (!first) HR(chain->GetBuffer(0, IID_PPV_ARGS(&first)));
	outW = int(first->GetDesc().Width);
	outH = int(first->GetDesc().Height);
	for (int i = 0; i < 600 && MOD(int (*)(), "npuFsr4State")() != 2; ++i) showOne(16);
	check(MOD(int (*)(), "npuFsr4State")() == 2, "FSR 4 runs");

	{                                                    // people in scene colour
		const auto setScene = MOD(void (*)(int), "npuFsr4SceneColour");
		const auto setPeople = MOD(void (*)(int, ID3D12Resource *), "npuFsr4People");
		constexpr UINT mw = kInputW / 2, mh = kInputH / 2;
		std::vector<unsigned char> marks(size_t(mw) * mh * 2, 0);
		for (UINT y = 0; y < mh; ++y) for (UINT x = 0; x < mw / 2; ++x) marks[(size_t(y) * mw + x) * 2] = marks[(size_t(y) * mw + x) * 2 + 1] = 255;
		const auto mask = filled(mw, mh, DXGI_FORMAT_R8G8_UNORM, 2, marks.data(), false, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
		const auto look = [&](int scene, int people, ID3D12Resource *where, int pictures) { setScene(scene); setPeople(people, where); for (int i = 0; i < pictures; ++i) showOne(16); return shown(); };
		const auto light = [](const Pixels &p, size_t i) { return .2126 * p[i * 4] + .7152 * p[i * 4 + 1] + .0722 * p[i * 4 + 2]; };
		const auto mean = [&](const Pixels &p, bool left) { double s = 0; size_t n = 0; for (size_t i = 0; i < p.size() / 4; ++i) if (const int x = int(i % outW); left ? x < outW / 2 - 8 : x > outW / 2 + 8) s += light(p, i), ++n; return s / n; };
		const Pixels game = look(0, 0, mask.Get(), 60), all = look(3, 0, mask.Get(), 400), half = look(3, 1, mask.Get(), 60), kept = look(3, 2, mask.Get(), 60), none = look(3, 2, nullptr, 60);
		save("people_game.rgba", game); save("people_0.rgba", all); save("people_1.rgba", half); save("people_2.rgba", kept);
		size_t darker = 0, touched = 0;
		for (size_t i = 0; i < game.size() / 4; ++i) {
			const int x = int(i % outW);
			if (x < outW / 2 - 8) darker += light(kept, i) + 1.6 < light(game, i) && std::max({kept[i * 4], kept[i * 4 + 1], kept[i * 4 + 2]}) < 255;     // what is full already cannot be lighter
			else if (x > outW / 2 + 8) touched += std::abs(light(kept, i) - light(all, i)) > 1.6;
		}
		check(mean(all, true) < .97 * mean(game, true), "scene colour alone makes the left half darker: %.1f to %.1f", mean(game, true), mean(all, true));
		// in nearly black a few points end up two steps of 255 below, which nobody sees
		check(darker < game.size() / 4 / 100000 && mean(kept, true) < 1.03 * mean(game, true), "never darker: %.1f, and %zu points below the game's", mean(kept, true), darker);
		check(std::abs(mean(half, true) - (mean(kept, true) + mean(all, true)) / 2) < .15 * (mean(kept, true) - mean(all, true)) + .3, "half way lies between: %.1f", mean(half, true));
		check(touched < game.size() / 4 / 2000, "the right half is as scene colour made it (%zu points differ)", touched);
		check(std::abs(mean(none, true) - mean(all, true)) < .3, "without word of the people: all alike again, %.1f", mean(none, true));
	}
	// some of our layers on, or there is nothing for the photo to compare
	MOD(void (*)(int), "npuFsr4SceneColour")(2);
	for (int n = 0; n < 60; ++n) showOne(25);
	// the photo key: the game's picture before FSR 4, and the picture without and with our layers, side by side in one PNG
	// file, here beside the test's settings
	{
		char folder[MAX_PATH] = {};
		GetEnvironmentVariableA("NPU_FSR4_TEST", folder, MAX_PATH);
		const std::string photos = std::string(folder) + "\\photos\\";
		WIN32_FIND_DATAA found;
		for (HANDLE old = FindFirstFileA((photos + "*.png").c_str(), &found); old != INVALID_HANDLE_VALUE; old = FindNextFileA(old, &found) ? old : (FindClose(old), INVALID_HANDLE_VALUE))
			DeleteFileA((photos + found.cFileName).c_str());
		MOD(void (*)(), "npuFsr4Photo")();
		for (int i = 0; i < 120; ++i) showOne(25);   // it is written on a thread of its own
		unsigned char header[24] = {};
		std::string name;
		HANDLE look = FindFirstFileA((photos + "*.png").c_str(), &found);
		if (look != INVALID_HANDLE_VALUE) {
			name = found.cFileName;
			FindClose(look);
			FILE *png = nullptr;
			if (!fopen_s(&png, (photos + name).c_str(), "rb") && png) {
				fread(header, 1, sizeof header, png);
				fclose(png);
			}
		}
		const unsigned pw = unsigned(header[16]) << 24 | header[17] << 16 | header[18] << 8 | header[19], ph = unsigned(header[20]) << 24 | header[21] << 16 | header[22] << 8 | header[23];
		check(!memcmp(header + 1, "PNG", 3) && pw == unsigned(3 * outW) && ph == unsigned(outH), "the photo key: %s, %ux%u, all three pictures side by side", name.empty() ? "no file" : name.c_str(), pw, ph);
	}
	// the record key: the game's picture before FSR 4 for 3 seconds, a PNG file for each and film.txt, in a folder of its own
	{
		namespace fs = std::filesystem;
		char folder[MAX_PATH] = {};
		GetEnvironmentVariableA("NPU_FSR4_TEST", folder, MAX_PATH);
		const fs::path photos = fs::path(folder) / "photos";
		std::error_code e;
		std::vector<fs::path> old;
		for (const auto &entry : fs::directory_iterator(photos, e))
			if (entry.is_directory() && entry.path().filename().string().rfind("npu-fsr4 film", 0) == 0) old.push_back(entry.path());
		for (const auto &stale : old) fs::remove_all(stale, e);
		const bool started = MOD(int (*)(), "npuFsr4Record")() != 0, again = MOD(int (*)(), "npuFsr4Record")() != 0;
		for (int i = 0; i < 160; ++i) showOne(25);   // 3 seconds and a little more
		size_t pngs = 0, lines = 0, unread = 0, withMotion = 0;
		unsigned pw = 0, ph = 0;
		for (int wait = 0; wait < 900 && !(pngs && lines == pngs + 1); ++wait) {        // written on a thread of its own, film.txt last; 26 s on the charger, 86 s on the battery
			showOne(25);
			Sleep(200);
			pngs = lines = unread = withMotion = 0;
			for (const auto &film : fs::directory_iterator(photos, e)) {
				if (!film.is_directory()) continue;
				for (const auto &frame : fs::directory_iterator(film.path(), e)) {
					if (frame.path().extension() == ".motion") withMotion += fs::file_size(frame.path(), e) == size_t(kInputW) * kInputH * 6;
					if (frame.path().extension() != ".png") continue;
					if (!pngs++) {
						unsigned char header[24] = {};
						std::ifstream(frame.path(), std::ios::binary).read(reinterpret_cast<char *>(header), sizeof header);
						pw = unsigned(header[16]) << 24 | header[17] << 16 | header[18] << 8 | header[19];
						ph = unsigned(header[20]) << 24 | header[21] << 16 | header[22] << 8 | header[23];
					}
				}
				std::ifstream notes(film.path() / "film.txt");
				for (std::string line; std::getline(notes, line);) ++lines, unread += line.find("could not") != std::string::npos;
			}
		}
		check(started && !again && pngs >= 40 && lines == pngs + 1 && !unread && pw == kInputW && ph == kInputH,
			"the record key: %zu pictures before FSR 4 in 3 s, %ux%u, film.txt with %zu lines%s", pngs, pw, ph, lines, again ? ", but a second one began at once" : "");
		check(withMotion == 30, "the record key: motion and depth with %zu of them", withMotion);
	}
	check(device->GetDeviceRemovedReason() == S_OK, "the graphics card is well");
	finish();
}
