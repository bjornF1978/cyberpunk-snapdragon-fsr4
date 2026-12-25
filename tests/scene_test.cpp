// Tests scene colour in a window of its own, with and without our scaler: what it may change and what it must leave alone.
// With arguments it shows a real picture instead and saves what came out, to look at and to take the time of:
//   scene_test.exe <picture.rgba> <width> <height> <result.rgba> <level 0-3> <seconds>
#include "test.h"
#include <algorithm>
#include <cmath>

constexpr UINT kBuffers = 3;
constexpr DXGI_FORMAT kFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
using Pixels = std::vector<unsigned char>;

static int w = 1280, h = 720, outW, outH;                // the game's picture, and the one on the screen
static ID3D12Resource *(*realPicture)(unsigned);
static void (*setLevel)(int);
static HWND hwnd;
static ComPtr<ID3D12Device> device;
static ComPtr<ID3D12CommandQueue> queue;
static ComPtr<IDXGISwapChain3> chain;
static ComPtr<ID3D12Resource> upload, readback;
static ComPtr<ID3D12CommandAllocator> allocators[kBuffers];
static ComPtr<ID3D12GraphicsCommandList> list;
static ComPtr<ID3D12Fence> fence;
static HANDLE event;
static UINT64 signals = 0, signalOf[kBuffers]{};

static void waitFor(UINT64 value)
{
	if (fence->GetCompletedValue() >= value) return;
	HR(fence->SetEventOnCompletion(value, event));
	WaitForSingleObject(event, 5000);
}
static void send(UINT i)
{
	HR(list->Close());
	ID3D12CommandList *lists[] = {list.Get()};
	queue->ExecuteCommandLists(1, lists);
	HR(queue->Signal(fence.Get(), signalOf[i] = ++signals));
}
static void copyPicture(ID3D12Resource *picture, bool in, int width, int height)
{
	const auto during = in ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COPY_SOURCE;
	const auto before = transition(picture, D3D12_RESOURCE_STATE_PRESENT, during), after = transition(picture, during, D3D12_RESOURCE_STATE_PRESENT);
	D3D12_TEXTURE_COPY_LOCATION texture{picture}, buffer{(in ? upload : readback).Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
	buffer.PlacedFootprint.Footprint = {kFormat, UINT(width), UINT(height), 1, rowBytes(width * 4)};
	list->ResourceBarrier(1, &before);
	list->CopyTextureRegion(in ? &texture : &buffer, 0, 0, 0, in ? &buffer : &texture, nullptr);
	list->ResourceBarrier(1, &after);
}
static void setPicture(const Pixels &pixels)
{
	unsigned char *memory;
	waitFor(signals);
	HR(upload->Map(0, nullptr, reinterpret_cast<void **>(&memory)));
	for (int y = 0; y < h; ++y) memcpy(memory + size_t(y) * rowBytes(w * 4), pixels.data() + size_t(y) * w * 4, size_t(w) * 4);
	upload->Unmap(0, nullptr);
}
static void show(double seconds, UINT sync = 1)          // the picture is drawn anew each time, as in a game
{
	const ULONGLONG end = GetTickCount64() + ULONGLONG(seconds * 1000);
	do {
		for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&m);
		const UINT i = chain->GetCurrentBackBufferIndex();
		ComPtr<ID3D12Resource> picture;
		HR(chain->GetBuffer(i, IID_PPV_ARGS(&picture)));
		waitFor(signalOf[i]);
		HR(allocators[i]->Reset());
		HR(list->Reset(allocators[i].Get(), nullptr));
		copyPicture(picture.Get(), true, w, h);
		send(i);
		HR(chain->Present(sync, 0));
	} while (GetTickCount64() < end);
}
static Pixels shown()                                    // the last picture as it went to the screen
{
	const UINT i = (chain->GetCurrentBackBufferIndex() + kBuffers - 1) % kBuffers;
	ComPtr<ID3D12Resource> picture = realPicture(i);
	if (!picture) HR(chain->GetBuffer(i, IID_PPV_ARGS(&picture)));
	waitFor(signals);
	HR(allocators[i]->Reset());
	HR(list->Reset(allocators[i].Get(), nullptr));
	copyPicture(picture.Get(), false, outW, outH);
	send(i);
	waitFor(signals);
	const unsigned char *memory;
	Pixels pixels(size_t(outW) * outH * 4);
	HR(readback->Map(0, nullptr, reinterpret_cast<void **>(const_cast<unsigned char **>(&memory))));
	for (int y = 0; y < outH; ++y) memcpy(pixels.data() + size_t(y) * outW * 4, memory + size_t(y) * rowBytes(outW * 4), size_t(outW) * 4);
	readback->Unmap(0, nullptr);
	return pixels;
}

// A dull, foggy scene between two black bars: grey above, then a brownish and a bluish band that make grey together, from
// almost black on the left to white. "warm" gives all of it a tint.
static Pixels foggy(float warm = 0)
{
	Pixels p(size_t(w) * h * 4, 255);
	for (int y = 0; y < h; ++y)
		for (int x = 0; x < w; ++x) {
			unsigned char *c = &p[(size_t(y) * w + x) * 4];
			const bool bar = y < h / 9 || y >= h - h / 9, subtitle = y > h - h / 18 && y < h - h / 30 && x > w * 2 / 5 && x < w * 3 / 5;
			const float light = 14 + 238.f * x / (w - 1), tint = y < h / 2 ? 0 : y < h * 7 / 10 ? .12f : -.12f;
			c[0] = bar ? (subtitle ? 255 : 0) : (unsigned char)(std::lround(light * (1 - std::max(0.f, -2 * tint))));
			c[1] = bar ? c[0] : (unsigned char)(std::lround(light * (1 - std::abs(tint)) * (1 - warm)));
			c[2] = bar ? c[0] : (unsigned char)(std::lround(light * (1 - std::max(0.f, 2 * tint)) * (1 - 2 * warm)));
		}
	return p;
}
// The mean of a block in the middle of the column at x (0 to 1), grey or brownish half.
struct Colour { double r, g, b; };
static Colour at(const Pixels &p, double x, bool brown)
{
	Colour c{};
	const int left = int(x * (outW - 8)), top = int(outH * (brown ? .55 : .3)), rows = outH / 10;
	for (int y = top; y < top + rows; ++y)
		for (int i = left; i < left + 8; ++i) {
			const unsigned char *q = &p[(size_t(y) * outW + i) * 4];
			c.r += q[0]; c.g += q[1]; c.b += q[2];
		}
	const double n = rows * 8;
	return {c.r / n, c.g / n, c.b / n};
}

static void makeChain(int width, int height)
{
	chain.Reset();
	ComPtr<IDXGIFactory4> factory;
	ComPtr<IDXGISwapChain1> c;
	HR(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
	const DXGI_SWAP_CHAIN_DESC1 d{UINT(width), UINT(height), kFormat, FALSE, {1, 0}, DXGI_USAGE_RENDER_TARGET_OUTPUT, kBuffers, DXGI_SCALING_STRETCH, DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL};
	HR(factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &d, nullptr, nullptr, &c));
	HR(c.As(&chain));
	w = width;
	h = height;
	show(0);
	ComPtr<ID3D12Resource> picture = realPicture(0);
	if (!picture) HR(chain->GetBuffer(0, IID_PPV_ARGS(&picture)));
	outW = int(picture->GetDesc().Width);
	outH = int(picture->GetDesc().Height);
}

static void checkScene(const char *when)
{
	const Pixels original = foggy();
	setPicture(original);
	setLevel(0);
	show(.3);
	const Pixels off = shown();
	if (outW == w) check(off == original, "%s: off changes nothing at all", when);
	else printf("%s, %dx%d to %dx%d\n", when, w, h, outW, outH);

	double darkBefore = at(off, .02, false).g;
	for (int level = 1; level <= 3; ++level) {
		setLevel(level);
		show(level == 1 ? 5 : 2);
		const Pixels p = shown();
		const double dark = at(p, .02, false).g;
		check(dark < darkBefore - 1 && dark > .5, "  level %d: the darkest part goes on down, %.1f to %.1f of 255, and is not all black", level, darkBefore, dark);
		darkBefore = dark;

		bool rising = true, gentle = true;
		double before = -1;
		for (double x = .01; x < .99; x += .01) {
			const Colour now = at(p, x, false), then = at(off, x, false);
			rising = rising && now.g > before;
			gentle = gentle && (then.g < 130 || std::abs(now.g - then.g) < .6);
			before = now.g;
		}
		check(rising && gentle, "  level %d: from dark to light without folds, and the light half is left alone", level);
		const Colour then = at(off, .5, true), now = at(p, .5, true);
		check(now.r - now.b > then.r - then.b + level && now.r - now.b < 2 * (then.r - then.b), "  level %d: the dull brown gets more colour, %.0f to %.0f", level, then.r - then.b, now.r - now.b);

		bool black = true;
		for (int y = 0; y < outH / 12; ++y)
			for (int x = 0; x < outW * 4; ++x) black = black && (x % 4 == 3 || p[size_t(y) * outW * 4 + x] == 0);
		check(black, "  level %d: the black bar is still black", level);
	}

	setPicture(foggy(.06f));
	setLevel(0);
	show(.3);
	const Colour tinted = at(shown(), .6, false);
	setLevel(3);
	show(6);
	const Colour less = at(shown(), .6, false);
	check(less.r - less.b < .75 * (tinted.r - tinted.b) && less.r > less.b, "  a light scene with a tint: about half of it goes, %.0f to %.0f", tinted.r - tinted.b, less.r - less.b);

	Pixels night(original);                              // a scene whose darks are black already needs nothing
	for (int y = h / 9; y < h - h / 9; ++y)
		for (int x = 0; x < w / 4; ++x) for (int k = 0; k < 3; ++k) night[(size_t(y) * w + x) * 4 + k] = 0;
	setPicture(night);
	show(6);
	const Pixels p = shown();
	check(std::abs(at(p, .3, false).g - at(off, .3, false).g) < 1, "  another scene, with real blacks: the darks come back, %.1f and were %.1f", at(p, .3, false).g, at(off, .3, false).g);
	setPicture(original);
	setLevel(0);
	show(.3);
	check(shown() == off, "  off again: exactly as before");
}

int main(int count, char **arguments)
{
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	const int screenW = GetSystemMetrics(SM_CXSCREEN), screenH = GetSystemMetrics(SM_CYSCREEN);
	giveWayToTheGame();
	writeSettings(1);
	const HMODULE mod = LoadLibraryW(L"libxess.dll");
	if (!mod) { check(false, "libxess.dll cannot be loaded"); finish(); }
	realPicture = reinterpret_cast<ID3D12Resource *(*)(unsigned)>(GetProcAddress(mod, "npuFsr4RealPicture"));
	setLevel = reinterpret_cast<void (*)(int)>(GetProcAddress(mod, "npuFsr4SceneColour"));
	Sleep(300);

	WNDCLASSW type{};
	type.lpfnWndProc = DefWindowProcW;
	type.hInstance = GetModuleHandleW(nullptr);
	type.lpszClassName = L"scene_test";
	RegisterClassW(&type);
	hwnd = CreateWindowExW(WS_EX_NOACTIVATE, L"scene_test", L"scene_test", WS_POPUP, 0, 0, w, h, nullptr, nullptr, type.hInstance, nullptr);
	ShowWindow(hwnd, SW_SHOWNOACTIVATE);
	HR(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
	const D3D12_COMMAND_QUEUE_DESC q{};
	HR(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)));
	HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
	event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	for (auto &a : allocators) HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)));
	HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[0].Get(), nullptr, IID_PPV_ARGS(&list)));
	list->Close();
	const UINT64 bytes = UINT64(rowBytes(4096 * 4)) * 2304;
	upload = makeBuffer(device.Get(), D3D12_HEAP_TYPE_UPLOAD, bytes);
	readback = makeBuffer(device.Get(), D3D12_HEAP_TYPE_READBACK, bytes);

	if (count == 7) {
		const int width = atoi(arguments[2]), height = atoi(arguments[3]);
		Pixels pixels(size_t(width) * height * 4);
		FILE *f = nullptr;
		if (fopen_s(&f, arguments[1], "rb") || fread(pixels.data(), 1, pixels.size(), f) != pixels.size()) { check(false, "cannot read %s", arguments[1]); finish(); }
		fclose(f);
		SetWindowPos(hwnd, nullptr, 0, 0, width, height, SWP_NOACTIVATE | SWP_NOZORDER);
		makeChain(width, height);
		setPicture(pixels);
		setLevel(atoi(arguments[5]));
		show(atof(arguments[6]), 0);                     // at full speed, so that the card does not rest
		const Pixels result = shown();
		if (!fopen_s(&f, arguments[4], "wb") && f) {
			fwrite(result.data(), 1, result.size(), f);
			fclose(f);
		}
		printf("%dx%d to %dx%d, level %s\n", width, height, outW, outH, arguments[5]);
		finish();
	}

	SetWindowPos(hwnd, nullptr, 0, 0, screenW, screenH, SWP_NOACTIVATE | SWP_NOZORDER);
	makeChain(screenW, screenH);
	check(realPicture(0) == nullptr, "our scaler does not run");
	checkScene("nothing to scale");
	const int smaller = (screenW * 4 / 5 + 7) & ~7;
	makeChain(smaller, int(double(smaller) * screenH / screenW + .5));
	check(realPicture(0) != nullptr, "our scaler runs");
	checkScene("with our scaler");
	check(device->GetDeviceRemovedReason() == S_OK, "the graphics card is well");
	finish();
}
