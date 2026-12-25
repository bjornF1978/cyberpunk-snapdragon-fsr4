// The game's window covers the whole screen while the game still believes in its own size; mouse positions are converted
// both ways. Nothing lies on top of the game, so Alt-Tab works as for any window. Only the game's own table of Windows
// functions and its window procedure are changed, in this process. When our scaler is not needed, the game's window and
// pictures behave as if we were not here.
#include <cstdio>
#include <mutex>
#include "final_scaler.h"
#include "mod.h"
#include <intrin.h>
#include "rest.h"
#include <windowsx.h>

namespace window {

static constexpr UINT kDecideAgain = WM_APP + 0x2F2;
static constexpr LONG_PTR kFrame = WS_CAPTION | WS_THICKFRAME;

static HWND hwnd = nullptr;
static WNDPROC gameProcedure = nullptr;
static std::recursive_mutex mutex;
static std::atomic<bool> active{false};          // the window covers the screen and sizes are converted
static RECT covered{};                           // the screen it covers
static Size game{};                              // the size the game believes in
static RECT wantedRect{};                        // where the game wants its window
static LONG_PTR gameStyle = 0;
static std::atomic<bool> wantsScaling{false};    // our setting applies to this game
static bool trueFullscreen = false;              // the game's real full screen mode, which is left alone
static bool moved = false, frameRemoved = false;
static Size told{};                              // the size the game was last told
static thread_local bool updating = false, inside = false;

InsideWindows::InsideWindows() : before(inside) { inside = true; }
InsideWindows::~InsideWindows() { inside = before; }
bool insideWindows() { return inside; }
struct OutsideWindows {                          // Windows may call the game from inside its own code
	bool before = inside;
	OutsideWindows() { inside = false; }
	~OutsideWindows() { inside = before; }
};

HWND handle() { return hwnd; }
bool framed() { return (gameStyle & WS_CAPTION) == WS_CAPTION; }
bool scalingWanted() { return wantsScaling; }
bool realFullscreen() { return trueFullscreen; }
void setRealFullscreen(bool on)
{
	trueFullscreen = on;
	update(on ? 0 : SWP_FRAMECHANGED);
}
bool covering(Size *size)
{
	if (active && size) *size = game;
	return active;
}
bool isMainWindow(HWND w, Size size) { return w && GetAncestor(w, GA_ROOT) == w && size.w >= 640 && size.h >= 360; }

static RECT monitor()
{
	MONITORINFO info{sizeof info};
	GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &info);
	return info.rcMonitor;
}
Size screen()
{
	static const Size test = [] {                // only in our tests: real pictures bigger than the screen
		char text[32];
		Size s{};
		if (!testMode() || !GetEnvironmentVariableA("NPU_FSR4_SCREEN", text, sizeof text) || sscanf_s(text, "%dx%d", &s.w, &s.h) != 2) return Size{};
		return s;
	}();
	return test.w ? test : sizeOf(monitor());
}

bool shouldScale(Size size, Size to)
{
	if (!(wantsScaling || scaler.running) || trueFullscreen || size.w >= to.w || size.h >= to.h || size.w < 640 || size.h < 360) return false;
	return scaler.fakeFullscreen || ((testMode() || size == resolution::engine.load()) && size.w >= 960 && sameShape(size, to));
}

void readSettings()
{
	const int share = resolution::usedMaximum();
	const bool possible = testMode() || resolution::installed();
	const bool wants = possible && (share != settings::kOff || resolution::reduced()) && !settings::gameIsFramedWindow();
	if (wants == wantsScaling.exchange(wants)) return;
	logLine("window: our maximum %s", wants ? "applies" : "does not apply");
	if (hwnd) PostMessageW(hwnd, kDecideAgain, 0, 0);
}

static int rounded(double v) { return int(v < 0 ? v - .5 : v + .5); }
static int scaled(int v, int from, int to) { return rounded(double(v) * to / from); }
static POINT toGame(POINT p) { const Size s = sizeOf(covered); return {covered.left + scaled(p.x - covered.left, s.w, game.w),
	covered.top + scaled(p.y - covered.top, s.h, game.h)}; }
static POINT toScreen(POINT p) { const Size s = sizeOf(covered); return {covered.left + scaled(p.x - covered.left, game.w, s.w),
	covered.top + scaled(p.y - covered.top, game.h, s.h)}; }

static LRESULT CALLBACK procedure(HWND w, UINT message, WPARAM wp, LPARAM lp)
{
	OutsideWindows outside;
	if (overlay::swallows(message, lp)) return DefWindowProcW(w, message, wp, lp);
	if (message == kDecideAgain) {
		update(SWP_FRAMECHANGED);
		return 0;
	}
	if (message == WM_DISPLAYCHANGE) {           // another screen or size, for instance remote desktop
		const LRESULT result = CallWindowProcW(gameProcedure, w, message, wp, lp);
		update();
		return result;
	}
	const Size s = sizeOf(covered);
	if (active) switch (message) {
	case WM_SIZE:
		if (wp != SIZE_MINIMIZED) lp = MAKELPARAM(game.w, game.h);
		break;
	case WM_WINDOWPOSCHANGING: {                 // DXGI also tries to change the size
		auto *p = reinterpret_cast<WINDOWPOS *>(lp);
		if (IsIconic(w) || p->x <= -30000) break;
		p->x = covered.left;
		p->y = covered.top;
		p->cx = s.w;
		p->cy = s.h;
		break;
	}
	case WM_WINDOWPOSCHANGED: {
		auto p = *reinterpret_cast<WINDOWPOS *>(lp);
		if (!IsIconic(w)) {
			p.cx = game.w;
			p.cy = game.h;
		}
		return CallWindowProcW(gameProcedure, w, message, wp, reinterpret_cast<LPARAM>(&p));
	}
	case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: {
		const POINT p = toGame({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
		lp = MAKELPARAM(p.x, p.y);
		break;
	}
	default:
		if (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST) lp = MAKELPARAM(scaled(GET_X_LPARAM(lp), s.w, game.w), scaled(GET_Y_LPARAM(lp), s.h, game.h));
	}
	if (message == WM_SIZE && wp != SIZE_MINIMIZED) told = {LOWORD(lp), HIWORD(lp)};
	return CallWindowProcW(gameProcedure, w, message, wp, lp);
}

// Decides from the size and style the game last asked for. The answer holds at once; the window itself is only touched
// on its own thread, so that two threads never wait for each other.
void update(UINT flags)
{
	if (!hwnd) return;
	if (updating) {
		PostMessageW(hwnd, kDecideAgain, 0, 0);
		return;
	}
	bool cover, changed;
	{
		std::lock_guard lock(mutex);
		const RECT m = monitor();
		if (IsRectEmpty(&m)) return;             // the window is gone
		const Size s = sizeOf(m), size = scaler.fakeFullscreen ? scaler.game : sizeOf(wantedRect);
		const bool same = scaler.running && size == s;     // moved to a screen of the game's own size while our scaler runs
		cover = scaler.fakeFullscreen || (!trueFullscreen && !framed() && (scaler.running || !scaler.neverStretched) && (shouldScale(size, s) || same));
		changed = cover != active || (cover && (!(game == size) || !EqualRect(&covered, &m)));
		if (cover) {
			covered = m;
			game = size;
		}
		active = cover;
	}
	if (changed && cover) logLine("window: the game draws %dx%d, the window covers %dx%d", game.w, game.h, sizeOf(covered).w, sizeOf(covered).h);
	if (changed && !cover) logLine("window: as the game wants it");
	if (GetWindowThreadProcessId(hwnd, nullptr) != GetCurrentThreadId()) {
		PostMessageW(hwnd, kDecideAgain, 0, 0);
		return;
	}

	updating = true;
	const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
	if (scaler.fakeFullscreen && (style & kFrame)) {     // DXGI also takes the frame away in full screen
		frameRemoved = true;
		SetWindowLongPtrW(hwnd, GWL_STYLE, (style & ~kFrame) | WS_POPUP);
		flags |= SWP_FRAMECHANGED;
	}
	else if (!scaler.fakeFullscreen && frameRemoved) {
		constexpr LONG_PTR kKept = WS_VISIBLE | WS_MINIMIZE;
		frameRemoved = false;
		SetWindowLongPtrW(hwnd, GWL_STYLE, (gameStyle & ~kKept) | (style & kKept));
		flags |= SWP_FRAMECHANGED;
	}
	if (cover) {
		moved = true;
		SetWindowPos(hwnd, nullptr, covered.left, covered.top, sizeOf(covered).w, sizeOf(covered).h,
			SWP_NOZORDER | SWP_NOACTIVATE | (flags & SWP_FRAMECHANGED));
	}
	else if (moved) {
		moved = false;
		SetWindowPos(hwnd, nullptr, wantedRect.left, wantedRect.top, sizeOf(wantedRect).w, sizeOf(wantedRect).h,
			SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
	}
	updating = false;

	if ((changed || scaler.fakeFullscreen) && !IsIconic(hwnd) && IsWindowVisible(hwnd)) {     // Windows says nothing when the real size stays the same
		RECT r;
		GetClientRect(hwnd, &r);
		const Size size = cover ? game : sizeOf(r);
		if (!(size == told)) SendMessageW(hwnd, WM_SIZE, SIZE_RESTORED, MAKELPARAM(size.w, size.h));
	}
}

void follow(HWND w)
{
	if (hwnd == w) return;
	if (hwnd && IsWindow(hwnd) && reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hwnd, GWLP_WNDPROC)) == &procedure)
		SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(gameProcedure));
	active = false;
	moved = frameRemoved = false;
	gameStyle = GetWindowLongPtrW(w, GWL_STYLE);
	GetWindowRect(w, &wantedRect);
	RECT r;
	GetClientRect(w, &r);
	told = sizeOf(r);
	gameProcedure = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(w, GWLP_WNDPROC));
	hwnd = w;
	gameProcedure = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(w, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&procedure)));
	logLine("window: follows %p, %dx%d", w, sizeOf(wantedRect).w, sizeOf(wantedRect).h);
}

void resizeTarget(Size client)
{
	RECT r{0, 0, client.w, client.h};
	AdjustWindowRectEx(&r, DWORD(gameStyle), FALSE, DWORD(GetWindowLongPtrW(hwnd, GWL_EXSTYLE)));
	const Size size = sizeOf(r);
	{
		std::lock_guard lock(mutex);
		wantedRect.right = wantedRect.left + size.w;
		wantedRect.bottom = wantedRect.top + size.h;
	}
	update();
	if (!active && !scaler.fakeFullscreen) SetWindowPos(hwnd, nullptr, 0, 0, size.w, size.h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
}

// What the game gets instead of Windows' own functions.
namespace hooks {

static HWND WINAPI createWindowExW(DWORD ex, LPCWSTR type, LPCWSTR title, DWORD style, int x, int y, int w, int h, HWND parent, HMENU menu,
	HINSTANCE instance, LPVOID data)
{
	const HWND made = CreateWindowExW(ex, type, title, style, x, y, w, h, parent, menu, instance, data);
	if (!made || parent || (style & WS_CHILD)) return made;
	swapchain::install();
	RECT r;
	GetWindowRect(made, &r);
	if ((style & WS_VISIBLE) && isMainWindow(made, sizeOf(r))) {
		follow(made);
		update();
	}
	return made;
}
static HWND WINAPI createWindowExA(DWORD ex, LPCSTR type, LPCSTR title, DWORD style, int x, int y, int w, int h, HWND parent, HMENU menu,
	HINSTANCE instance, LPVOID data)
{
	if (!parent && !(style & WS_CHILD)) swapchain::install();
	return CreateWindowExA(ex, type, title, style, x, y, w, h, parent, menu, instance, data);
}
static BOOL WINAPI setWindowPos(HWND w, HWND after, int x, int y, int cx, int cy, UINT flags)
{
	if (w != hwnd && !(flags & SWP_NOSIZE) && isMainWindow(w, {cx, cy})) follow(w);
	if (w != hwnd || updating) return SetWindowPos(w, after, x, y, cx, cy, flags);
	if (!(flags & SWP_NOMOVE)) OffsetRect(&wantedRect, x - wantedRect.left, y - wantedRect.top);
	if (!(flags & SWP_NOSIZE)) {
		wantedRect.right = wantedRect.left + cx;
		wantedRect.bottom = wantedRect.top + cy;
	}
	update(flags);
	if (active) flags |= SWP_NOMOVE | SWP_NOSIZE;
	return SetWindowPos(w, after, x, y, cx, cy, flags);
}
static LONG_PTR WINAPI setWindowLongPtrW(HWND w, int index, LONG_PTR value)
{
	if (w != hwnd) return SetWindowLongPtrW(w, index, value);
	if (index == GWLP_WNDPROC) {
		const auto before = gameProcedure;
		gameProcedure = reinterpret_cast<WNDPROC>(value);
		return reinterpret_cast<LONG_PTR>(before);
	}
	if (index != GWL_STYLE) return SetWindowLongPtrW(w, index, value);
	if (frameRemoved) {
		const LONG_PTR before = gameStyle;
		gameStyle = value;
		SetWindowLongPtrW(w, index, (value & ~kFrame) | WS_POPUP);
		return before;
	}
	const LONG_PTR before = SetWindowLongPtrW(w, index, value);
	gameStyle = value;
	update(SWP_FRAMECHANGED);
	return before;
}
static LONG_PTR WINAPI getWindowLongPtrW(HWND w, int index)
{
	if (w == hwnd && index == GWLP_WNDPROC) return reinterpret_cast<LONG_PTR>(gameProcedure);
	const LONG_PTR value = GetWindowLongPtrW(w, index);
	constexpr LONG_PTR kOurs = kFrame | WS_POPUP;
	return w == hwnd && index == GWL_STYLE && frameRemoved ? (value & ~kOurs) | (gameStyle & kOurs) : value;
}

static bool converts(HWND w) { return active && w == hwnd; }
static BOOL WINAPI getClientRect(HWND w, LPRECT r)
{
	if (!converts(w) || !r || IsIconic(w)) return GetClientRect(w, r);
	*r = {0, 0, game.w, game.h};
	return TRUE;
}
static BOOL WINAPI getWindowRect(HWND w, LPRECT r)
{
	if (!converts(w) || !r || IsIconic(w)) return GetWindowRect(w, r);
	*r = {covered.left, covered.top, covered.left + game.w, covered.top + game.h};
	return TRUE;
}
static BOOL WINAPI getCursorPos(LPPOINT p)
{
	const BOOL result = GetCursorPos(p);
	if (result && active) *p = toGame(*p);
	return result;
}
static BOOL WINAPI setCursorPos(int x, int y)
{
	const POINT p = active ? toScreen({x, y}) : POINT{x, y};
	return SetCursorPos(p.x, p.y);
}
static DWORD WINAPI getMessagePos()              // this is how the game follows the mouse in its menus
{
	const DWORD position = GetMessagePos();
	if (!active) return position;
	const POINT p = toGame({GET_X_LPARAM(position), GET_Y_LPARAM(position)});
	return DWORD(MAKELONG(p.x, p.y));
}
static BOOL WINAPI screenToClient(HWND w, LPPOINT p)
{
	if (!converts(w) || !p) return ScreenToClient(w, p);
	p->x -= covered.left;
	p->y -= covered.top;
	return TRUE;
}
static BOOL WINAPI clientToScreen(HWND w, LPPOINT p)
{
	if (!converts(w) || !p) return ClientToScreen(w, p);
	p->x += covered.left;
	p->y += covered.top;
	return TRUE;
}
static BOOL WINAPI clipCursor(const RECT *r)
{
	if (!active || !r) return ClipCursor(r);
	const POINT a = toScreen({r->left, r->top}), b = toScreen({r->right, r->bottom});
	const RECT real{a.x, a.y, b.x, b.y};
	return ClipCursor(&real);
}

// The keys and the mouse while our menu is open: the game may only see that keys are let go.
static UINT WINAPI getRawInputData(HRAWINPUT input, UINT command, LPVOID data, PUINT bytes, UINT headerBytes)
{
	const UINT result = GetRawInputData(input, command, data, bytes, headerBytes);
	if (command == RID_INPUT && data && result != UINT(-1) && result >= sizeof(RAWINPUTHEADER)
		&& !overlay::menuOpen()) qwatch::mouse(*static_cast<RAWINPUT *>(data));
	if (!overlay::menuOpen() || command != RID_INPUT || !data || result == UINT(-1) || result < sizeof(RAWINPUTHEADER)) return result;
	auto *raw = static_cast<RAWINPUT *>(data);
	if (raw->header.dwType == RIM_TYPEKEYBOARD && !(raw->data.keyboard.Flags & RI_KEY_BREAK)) {
		raw->data.keyboard.MakeCode = 0;
		raw->data.keyboard.VKey = 255;
		raw->data.keyboard.Flags = RI_KEY_BREAK;
		raw->data.keyboard.Message = WM_KEYUP;
	}
	else if (raw->header.dwType == RIM_TYPEMOUSE) {
		if (!(raw->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) raw->data.mouse.lLastX = raw->data.mouse.lLastY = 0;
		raw->data.mouse.usButtonFlags &= RI_MOUSE_LEFT_BUTTON_UP | RI_MOUSE_RIGHT_BUTTON_UP | RI_MOUSE_MIDDLE_BUTTON_UP | RI_MOUSE_BUTTON_4_UP | RI_MOUSE_BUTTON_5_UP;
	}
	return result;
}
static SHORT WINAPI getKeyState(int key) { return overlay::menuOpen() ? 0 : GetKeyState(key); }
static BOOL WINAPI getKeyboardState(PBYTE keys)
{
	const BOOL result = GetKeyboardState(keys);
	if (result && overlay::menuOpen()) memset(keys, 0, 256);
	return result;
}
static BOOL WINAPI peekMessageW(LPMSG message, HWND w, UINT first, UINT last, UINT remove)
{
	if (shortQueue::here(_ReturnAddress())) shortQueue::begin();
	const BOOL result = PeekMessageW(message, w, first, last, remove);
	if (result && (remove & PM_REMOVE) && message->message != WM_INPUT && overlay::swallows(message->message, message->lParam)) message->message = WM_NULL;
	return result;
}

// With a hidden maximum, the game's whole world is a screen of the engine's size.
static void limit(Size &s)
{
	const Size e = resolution::engine;
	if (s.w > e.w || s.h > e.h) s = e;
}
static void limit(RECT &r)
{
	Size s = sizeOf(r);
	limit(s);
	r.right = r.left + s.w;
	r.bottom = r.top + s.h;
}
static BOOL WINAPI enumDisplaySettingsW(LPCWSTR device, DWORD mode, DEVMODEW *d)
{
	const BOOL result = EnumDisplaySettingsW(device, mode, d);
	if (!result || !resolution::hidden()) return result;
	Size s{int(d->dmPelsWidth), int(d->dmPelsHeight)};
	limit(s);
	d->dmPelsWidth = s.w;
	d->dmPelsHeight = s.h;
	return result;
}
static BOOL WINAPI getMonitorInfoW(HMONITOR m, LPMONITORINFO info)
{
	const BOOL result = GetMonitorInfoW(m, info);
	if (result && resolution::hidden()) {
		limit(info->rcMonitor);
		limit(info->rcWork);
	}
	return result;
}
static int WINAPI getSystemMetrics(int index)
{
	if ((index != SM_CXSCREEN && index != SM_CYSCREEN) || !resolution::hidden()) return GetSystemMetrics(index);
	Size s{GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
	limit(s);
	return index == SM_CXSCREEN ? s.w : s.h;
}
static BOOL WINAPI enumDisplayMonitors(HDC dc, LPCRECT clip, MONITORENUMPROC function, LPARAM data)
{
	if (!resolution::hidden() || dc || !function) return EnumDisplayMonitors(dc, clip, function, data);
	struct Call { MONITORENUMPROC function; LPARAM data; } call{function, data};
	return EnumDisplayMonitors(dc, clip, [](HMONITOR m, HDC h, LPRECT r, LPARAM p) -> BOOL {
		const auto *c = reinterpret_cast<Call *>(p);
		RECT limited{};
		if (r) {
			limited = *r;
			limit(limited);
		}
		return c->function(m, h, r ? &limited : nullptr, c->data);
	}, reinterpret_cast<LPARAM>(&call));
}

// The game's first step towards the graphics card: our hooks must be in place before it.
static HRESULT(WINAPI *createFactoryOriginal)(REFIID, void **);
static HRESULT(WINAPI *createFactory1Original)(REFIID, void **);
static HRESULT(WINAPI *createFactory2Original)(UINT, REFIID, void **);
static HRESULT WINAPI createFactory(REFIID type, void **result) { swapchain::install(); return createFactoryOriginal(type, result); }
static HRESULT WINAPI createFactory1(REFIID type, void **result) { swapchain::install(); return createFactory1Original(type, result); }
static HRESULT WINAPI createFactory2(UINT flags, REFIID type, void **result) { swapchain::install(); return createFactory2Original(flags, type, result); }

#define CODE(f) reinterpret_cast<void *>(&f)
#define PLACE(f) reinterpret_cast<void **>(&f)
struct Import { const char *name; void *ours, **original; };
static const Import user32[] = {
	{"CreateWindowExW", CODE(createWindowExW)}, {"CreateWindowExA", CODE(createWindowExA)}, {"SetWindowPos", CODE(setWindowPos)},
	{"SetWindowLongPtrW", CODE(setWindowLongPtrW)}, {"GetWindowLongPtrW", CODE(getWindowLongPtrW)}, {"GetClientRect", CODE(getClientRect)},
	{"GetWindowRect", CODE(getWindowRect)}, {"GetCursorPos", CODE(getCursorPos)}, {"SetCursorPos", CODE(setCursorPos)}, {"GetMessagePos", CODE(getMessagePos)},
	{"ScreenToClient", CODE(screenToClient)}, {"ClientToScreen", CODE(clientToScreen)}, {"ClipCursor", CODE(clipCursor)},
	{"GetRawInputData", CODE(getRawInputData)}, {"GetKeyState", CODE(getKeyState)}, {"GetKeyboardState", CODE(getKeyboardState)},
		{"PeekMessageW", CODE(restPeekStub)},
	{"EnumDisplaySettingsW", CODE(enumDisplaySettingsW)}, {"GetMonitorInfoW", CODE(getMonitorInfoW)}, {"GetSystemMetrics",
		CODE(getSystemMetrics)}, {"EnumDisplayMonitors", CODE(enumDisplayMonitors)}};
static const Import kernel32[] = {{"WaitForSingleObject", CODE(rest::waitForSingleObject)}, {"ReleaseSemaphore", CODE(rest::releaseSemaphore)}};
static const Import dxgi[] = {
	{"CreateDXGIFactory", CODE(createFactory), PLACE(createFactoryOriginal)}, {"CreateDXGIFactory1", CODE(createFactory1), PLACE(createFactory1Original)},
	{"CreateDXGIFactory2", CODE(createFactory2), PLACE(createFactory2Original)}};

}

// Puts our functions in the game's own import table.
template <size_t N> static int connect(const char *library, const hooks::Import (&imports)[N])
{
	auto *base = reinterpret_cast<unsigned char *>(GetModuleHandleW(nullptr));
	const auto *headers = reinterpret_cast<IMAGE_NT_HEADERS64 *>(base + reinterpret_cast<IMAGE_DOS_HEADER *>(base)->e_lfanew);
	const DWORD address = headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
	int count = 0;
	if (!address) return count;
	for (auto *d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR *>(base + address); d->Name; ++d) {
		if (_stricmp(reinterpret_cast<char *>(base + d->Name), library) || !d->OriginalFirstThunk) continue;
		const auto *name = reinterpret_cast<IMAGE_THUNK_DATA64 *>(base + d->OriginalFirstThunk);
		auto **place = reinterpret_cast<void **>(base + d->FirstThunk);
		for (; name->u1.AddressOfData; ++name, ++place) {
			if (name->u1.Ordinal & IMAGE_ORDINAL_FLAG64) continue;
			for (const auto &i : imports) {
				if (strcmp(reinterpret_cast<IMAGE_IMPORT_BY_NAME *>(base + name->u1.AddressOfData)->Name, i.name) || (i.original && *i.original)) continue;
				if (i.original) *i.original = *place;
				replacePointer(place, i.ours);
				++count;
			}
		}
	}
	return count;
}

void install()
{
	readSettings();
	restPeekMessage = CODE(hooks::peekMessageW);
	rest::install();
	shortQueue::install();
	const int count = connect("user32.dll", hooks::user32);
	if (rest::installed()) connect("kernel32.dll", hooks::kernel32);
	connect("sl.interposer.dll", hooks::dxgi);     // Nvidia's Streamline, which the game uses on every card
	connect("dxgi.dll", hooks::dxgi);
	logLine("window: %d functions connected", count);
}

}
