// Tests the window, the mouse, the swap chain and the final scaler with a made-up game. It draws smaller than the screen
// and must never notice that its window covers everything. Covers the screen and moves the mouse for about a minute.
// The last real picture with the menu is saved as menu.bmp in the test folder, to look at.
#include "test.h"
#include <windowsx.h>

// Windows' own functions. The plain ones are, as in the game, the mod's.
namespace real {
#define REAL(name) static const auto name = reinterpret_cast<decltype(&::name)>(GetProcAddress(GetModuleHandleW(L"user32.dll"), #name))
REAL(GetWindowRect);
REAL(GetCursorPos);
REAL(SetCursorPos);
REAL(GetWindowLongPtrW);
}

constexpr UINT kBuffers = 3;
constexpr DXGI_FORMAT kFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr float kColours[4][4] = {{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}, {1, 1, 1, 1}};


static int W, H;                                         // the screen, asked before the mod answers for it
static int w, h;                                         // the game's size
static ID3D12Resource *(*realPicture)(unsigned);         // the swap chain's own picture, or null when our scaler does not run
static HWND hwnd;
static POINT mouse{-1, -1};                              // where the game was last told the mouse is
static SIZE told{};                                      // the size it was last told
static ComPtr<ID3D12Device> device;
static ComPtr<ID3D12CommandQueue> queue;
static ComPtr<IDXGIFactory4> factory;
static ComPtr<IDXGISwapChain3> chain;
static ComPtr<ID3D12Resource> pictures[kBuffers], readback;
static ComPtr<ID3D12DescriptorHeap> targets;
static ComPtr<ID3D12CommandAllocator> allocators[kBuffers];
static ComPtr<ID3D12GraphicsCommandList> list;
static ComPtr<ID3D12Fence> fence;
static HANDLE event;
static UINT64 signals = 0, signalOf[kBuffers]{};
static int drawn = 0;
static bool srgb = false;
static DXGI_SWAP_CHAIN_DESC1 description{};

static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
	if (message == WM_MOUSEMOVE) mouse = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
	if (message == WM_SIZE && wp != SIZE_MINIMIZED) told = {LOWORD(lp), HIWORD(lp)};
	return DefWindowProcW(window, message, wp, lp);
}
static void handleMessages()
{
	for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) {
		TranslateMessage(&m);
		DispatchMessageW(&m);
	}
}
static void waitFor(UINT64 value)
{
	if (fence->GetCompletedValue() >= value) return;
	HR(fence->SetEventOnCompletion(value, event));
	WaitForSingleObject(event, 5000);
}
static void waitForAll()
{
	HR(queue->Signal(fence.Get(), ++signals));
	waitFor(signals);
}

static D3D12_CPU_DESCRIPTOR_HANDLE target(UINT i)
{
	auto t = targets->GetCPUDescriptorHandleForHeapStart();
	t.ptr += SIZE_T(i) * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
	return t;
}
static void getPictures()
{
	for (UINT i = 0; i < kBuffers; ++i) {
		HR(chain->GetBuffer(i, IID_PPV_ARGS(&pictures[i])));
		D3D12_RENDER_TARGET_VIEW_DESC v{};
		v.Format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : kFormat;
		v.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
		device->CreateRenderTargetView(pictures[i].Get(), &v, target(i));
		signalOf[i] = 0;
	}
}
static void letGoOfPictures()
{
	waitForAll();
	for (auto &p : pictures) p.Reset();
}
static void resize(int width, int height)
{
	HR(chain->ResizeBuffers(kBuffers, width, height, DXGI_FORMAT_UNKNOWN, description.Flags));
	getPictures();
}
static void newChain(bool oldWay)
{
	chain.Reset();
	if (oldWay) {
		DXGI_SWAP_CHAIN_DESC d{};
		d.BufferDesc = {UINT(w), UINT(h), {}, kFormat};
		d.SampleDesc.Count = 1;
		d.BufferUsage = description.BufferUsage;
		d.BufferCount = kBuffers;
		d.OutputWindow = hwnd;
		d.Windowed = TRUE;
		d.SwapEffect = description.SwapEffect;
		d.Flags = description.Flags;
		ComPtr<IDXGISwapChain> c;
		HR(factory->CreateSwapChain(queue.Get(), &d, &c));
		HR(c.As(&chain));
	}
	else {
		ComPtr<IDXGISwapChain1> c;
		HR(factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &description, nullptr, nullptr, &c));
		HR(c.As(&chain));
	}
	factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
	getPictures();
}

static void start(ID3D12GraphicsCommandList *l, UINT i)
{
	HR(allocators[i]->Reset());
	HR(l->Reset(allocators[i].Get(), nullptr));
}
static void send()
{
	HR(list->Close());
	ID3D12CommandList *lists[] = {list.Get()};
	queue->ExecuteCommandLists(1, lists);
}
// Grey, with a square in the bottom right corner that has a new colour in every picture.
static void draw(int count, UINT sync = 1)
{
	while (count--) {
		handleMessages();
		const UINT i = chain->GetCurrentBackBufferIndex();
		waitFor(signalOf[i]);
		start(list.Get(), i);
		const auto before = transition(pictures[i].Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET), after = transition(pictures[i].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
		const float grey[4] = {.3f, .3f, .3f, 1};
		const D3D12_RECT corner{w - 96, h - 96, w, h};
		list->ResourceBarrier(1, &before);
		list->ClearRenderTargetView(target(i), grey, 0, nullptr);
		list->ClearRenderTargetView(target(i), kColours[++drawn & 3], 1, &corner);
		list->ResourceBarrier(1, &after);
		send();
		HR(chain->Present(sync, 0));
		HR(queue->Signal(fence.Get(), signalOf[i] = ++signals));
	}
}

static void save(const char *name, const unsigned char *pixels, UINT row)
{
	const BITMAPINFOHEADER info{sizeof info, W, -H, 1, 32, BI_RGB};
	const DWORD bytes = DWORD(W) * H * 4;
	const struct { char type[2]; unsigned char size[4], nothing[4], offset[4]; } head{{'B', 'M'}, {}, {}, {54, 0, 0, 0}};
	std::string all(reinterpret_cast<const char *>(&head), sizeof head);
	all.append(reinterpret_cast<const char *>(&info), sizeof info);
	all.reserve(all.size() + bytes);
	for (int y = 0; y < H; ++y)
		for (int x = 0; x < W; ++x) {
			const unsigned char *p = pixels + size_t(y) * row + x * 4;
			const char bgr[4] = {char(p[2]), char(p[1]), char(p[0]), 0};
			all.append(bgr, 4);
		}
	writeFile(name, all);
}
// Is the picture we drew last in the real picture that was shown last, in the right place?
static bool lastPictureArrived(const char *saveAs = nullptr)
{
	ID3D12Resource *picture = realPicture((chain->GetCurrentBackBufferIndex() + kBuffers - 1) % kBuffers);
	if (!picture) return false;
	waitForAll();
	const auto d = picture->GetDesc();
	if (int(d.Width) != W || int(d.Height) != H) return false;
	const UINT row = rowBytes(W * 4);
	start(list.Get(), 0);
	const auto before = transition(picture, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE), after = transition(picture, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
	D3D12_TEXTURE_COPY_LOCATION to{readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
	const D3D12_TEXTURE_COPY_LOCATION from{picture};
	to.PlacedFootprint.Footprint = {kFormat, UINT(W), UINT(H), 1, row};
	list->ResourceBarrier(1, &before);
	list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
	list->ResourceBarrier(1, &after);
	send();
	waitForAll();

	const unsigned char *pixels;
	HR(readback->Map(0, nullptr, reinterpret_cast<void **>(const_cast<unsigned char **>(&pixels))));
	const auto is = [&](int x, int y, const float *colour) {
		const unsigned char *p = pixels + size_t(y) * row + x * 4;
		return p[0] == colour[0] * 255 && p[1] == colour[1] * 255 && p[2] == colour[2] * 255;
	};
	const float *now = kColours[drawn & 3];
	const int left = W - 96 * W / w, top = H - 96 * H / h;       // where the square begins on the real screen
	const bool right = is(W - 3, H - 3, now) && is(left + 5, top + 5, now) && !is(left - 5, H - 3, now) && !is(W - 3, top - 5, now);
	if (saveAs) save(saveAs, pixels, row);
	readback->Unmap(0, nullptr);
	return right;
}

static void bringToFront()
{
	SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
	const DWORD other = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
	AttachThreadInput(other, GetCurrentThreadId(), TRUE);
	SetForegroundWindow(hwnd);
	AttachThreadInput(other, GetCurrentThreadId(), FALSE);
}
static bool mouseIsRight(POINT p)                        // the game puts the mouse there: is it where it should be, for both?
{
	for (int attempt = 0; attempt < 3; ++attempt) {      // somebody may be moving the real mouse, or it is far away
		real::SetCursorPos(10, 10);
		draw(2);
		POINT s = p, seen, actual;
		ClientToScreen(hwnd, &s);
		SetCursorPos(s.x, s.y);
		draw(4 + attempt * 10);
		real::GetCursorPos(&actual);
		GetCursorPos(&seen);
		ScreenToClient(hwnd, &seen);
		const auto close = [](POINT a, LONG x, LONG y, int most) { return abs(a.x - x) <= most && abs(a.y - y) <= most; };
		if (close(actual, p.x * W / w, p.y * H / h, 2) && close(seen, p.x, p.y, 1) && close(mouse, p.x, p.y, 1)) return true;
	}
	return false;
}

// Everything the game can see must be as if it had its own size, and everything on the real screen as if it had the screen's.
static void checkScaled(const char *when, bool fullscreen)
{
	draw(30);
	RECT window, client;
	real::GetWindowRect(hwnd, &window);
	GetClientRect(hwnd, &client);
	check(window.left == 0 && window.top == 0 && window.right == W && window.bottom == H, "%s: the window covers the screen", when);
	check(client.right == w && client.bottom == h && told.cx == w && told.cy == h, "  the game believes in its own size (asked %ldx%ld, told %ldx%ld)", client.right, client.bottom, told.cx, told.cy);

	DXGI_SWAP_CHAIN_DESC1 d1;
	DXGI_SWAP_CHAIN_DESC d;
	BOOL full = FALSE;
	ComPtr<IDXGIOutput> output;
	HR(chain->GetDesc1(&d1));
	HR(chain->GetDesc(&d));
	HR(chain->GetFullscreenState(&full, &output));
	check(int(d1.Width) == w && int(d.BufferDesc.Height) == h && int(pictures[0]->GetDesc().Width) == w, "  and so do its pictures");
	check((full != FALSE) == fullscreen && (d.Windowed == FALSE) == fullscreen && (!fullscreen || output), "  it %s full screen", fullscreen ? "thinks it has" : "does not have");
	DEVMODEW mode{};
	mode.dmSize = sizeof mode;
	EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &mode);
	check(int(mode.dmPelsWidth) == W && int(mode.dmPelsHeight) == H, "  the screen keeps its own mode");

	bool arrived = true;
	for (int i = 0; i < 5; ++i) {
		draw(1);
		arrived = lastPictureArrived() && arrived;
	}
	check(arrived, "  five pictures in a row arrive on the real screen at once");
	check(mouseIsRight({100, 100}) && mouseIsRight({w - 10, h - 10}), "  the mouse is in the right place");
}
static void press(BYTE key)
{
	keybd_event(key, 0, 0, 0);
	draw(8);
	keybd_event(key, 0, KEYEVENTF_KEYUP, 0);
	draw(8);
}

int main()
{
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	W = GetSystemMetrics(SM_CXSCREEN);
	H = GetSystemMetrics(SM_CYSCREEN);
	w = (W * 4 / 5 + 7) & ~7;
	h = int(double(w) * H / W + .5);
	printf("the screen is %dx%d, the game %dx%d\n", W, H, w, h);
	giveWayToTheGame();
	writeSettings(1);
	const HMODULE mod = LoadLibraryW(L"libxess.dll");
	if (!mod) { check(false, "libxess.dll cannot be loaded"); finish(); }
	realPicture = reinterpret_cast<ID3D12Resource *(*)(unsigned)>(GetProcAddress(mod, "npuFsr4RealPicture"));
	Sleep(300);
	const HWND before = GetForegroundWindow();
	POINT mouseBefore;
	real::GetCursorPos(&mouseBefore);

	WNDCLASSW type{};
	type.lpfnWndProc = procedure;
	type.hInstance = GetModuleHandleW(nullptr);
	type.lpszClassName = L"window_test";
	type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	RegisterClassW(&type);
	hwnd = CreateWindowExA(0, "window_test", "window_test", WS_POPUP, 0, 0, w, h, nullptr, nullptr, type.hInstance, nullptr);

	HR(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
	const D3D12_COMMAND_QUEUE_DESC q{};
	const D3D12_DESCRIPTOR_HEAP_DESC heap{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kBuffers};
	HR(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)));
	HR(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&targets)));
	HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
	event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	for (auto &a : allocators) HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)));
	HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[0].Get(), nullptr, IID_PPV_ARGS(&list)));
	list->Close();
	readback = makeBuffer(device.Get(), D3D12_HEAP_TYPE_READBACK, UINT64(rowBytes(W * 4)) * H);
	HR(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
	description = {UINT(w), UINT(h), kFormat, FALSE, {1, 0}, DXGI_USAGE_RENDER_TARGET_OUTPUT, kBuffers, DXGI_SCALING_STRETCH, DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL, DXGI_ALPHA_MODE_UNSPECIFIED, DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH};
	newChain(false);
	SetWindowPos(hwnd, HWND_TOP, 0, 0, w, h, SWP_SHOWWINDOW);
	bringToFront();

	checkScaled("borderless window", false);
	letGoOfPictures();
	resize(0, 0);
	checkScaled("new size 0x0, which means the window's", false);
	letGoOfPictures();
	HR(chain->SetFullscreenState(TRUE, nullptr));
	resize(w, h);
	checkScaled("full screen", true);
	letGoOfPictures();
	HR(chain->SetFullscreenState(FALSE, nullptr));
	resize(w, h);
	checkScaled("out of full screen", false);

	letGoOfPictures();
	DXGI_MODE_DESC m{UINT(w), UINT(h), {60, 1}, kFormat};
	HR(chain->ResizeTarget(&m));
	HR(chain->SetFullscreenState(TRUE, nullptr));
	m.RefreshRate = {};
	HR(chain->ResizeTarget(&m));
	resize(w, h);
	checkScaled("full screen in the order Microsoft recommends", true);

	letGoOfPictures();
	m.Width = W;
	m.Height = H;
	HR(chain->ResizeTarget(&m));
	resize(W, H);
	handleMessages();
	RECT r;
	GetClientRect(hwnd, &r);
	check(!realPicture(0) && int(pictures[0]->GetDesc().Width) == W && r.right == W && told.cx == W, "the game chooses the screen's own size: our scaler stops, and the game is told");
	letGoOfPictures();
	resize(w, h);
	checkScaled("back to the small size", true);

	letGoOfPictures();
	HR(chain->SetFullscreenState(FALSE, nullptr));
	SetWindowLongPtrW(hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
	RECT outer{0, 0, w, h};
	AdjustWindowRect(&outer, WS_OVERLAPPEDWINDOW, FALSE);
	SetWindowPos(hwnd, nullptr, 50, 20, outer.right - outer.left, outer.bottom - outer.top, SWP_FRAMECHANGED | SWP_NOZORDER);
	resize(w, h);
	draw(20);
	const auto framed = [&] {
		real::GetWindowRect(hwnd, &r);
		return !realPicture(0) && (real::GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CAPTION) == WS_CAPTION && r.left == 50 && r.right - r.left == outer.right - outer.left;
	};
	check(framed(), "framed window: left alone");
	letGoOfPictures();
	HR(chain->SetFullscreenState(TRUE, nullptr));
	resize(w, h);
	draw(20);
	check(!(real::GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CAPTION) && (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CAPTION), "full screen from there: the frame is gone, but not for the game");
	checkScaled("full screen from a framed window", true);
	letGoOfPictures();
	HR(chain->SetFullscreenState(FALSE, nullptr));
	resize(w, h);
	draw(20);
	check(framed(), "out again: the frame and the place are back");
	letGoOfPictures();
	SetWindowLongPtrW(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
	SetWindowPos(hwnd, nullptr, 0, 0, w, h, SWP_FRAMECHANGED | SWP_NOZORDER);
	resize(w, h);

	SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
	const HWND other = CreateWindowExW(0, L"window_test", L"another program", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 300, 200, 500, 300, nullptr, nullptr, type.hInstance, nullptr);
	bool changes = true;
	for (int i = 0; i < 3; ++i)
		for (const HWND one : {other, hwnd}) {
			SetForegroundWindow(one);
			draw(15);
			changes = changes && GetForegroundWindow() == one && WindowFromPoint({500, 350}) == one;
		}
	check(changes, "Alt-Tab to another window and back, three times");
	DestroyWindow(other);
	ShowWindow(hwnd, SW_MINIMIZE);
	draw(10, 0);
	check(IsIconic(hwnd), "minimised");
	ShowWindow(hwnd, SW_RESTORE);
	bringToFront();
	checkScaled("up again", false);

	letGoOfPictures();
	newChain(false);
	checkScaled("a new swap chain in the same window", false);
	letGoOfPictures();
	newChain(true);
	checkScaled("a new swap chain the old way", false);
	letGoOfPictures();
	srgb = true;
	getPictures();
	checkScaled("the game draws in sRGB", false);

	press(VK_END);
	draw(60);
	lastPictureArrived("menu.bmp");
	press(VK_DOWN);
	press(VK_DOWN);
	press(VK_DOWN);
	press(VK_RIGHT);
	press(VK_DOWN);
	press(VK_RIGHT);
	press(VK_END);
	const std::string ini = testFolder() + "\\settings.ini";
	const auto saved = [&](const char *key) { return GetPrivateProfileIntA("npu-fsr4", key, -1, ini.c_str()); };
	check(saved("sharpness") == 2 && saved("glint_fix") == 2 && saved("internal_share") == 1, "the menu: End, Down three times, Right makes the sharpness medium, Down, Right the Glint fix calm, and they are saved");

	check(device->GetDeviceRemovedReason() == S_OK, "the graphics card is well");
	real::SetCursorPos(mouseBefore.x, mouseBefore.y);
	if (before) SetForegroundWindow(before);
	finish();
}
