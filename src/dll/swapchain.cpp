// The swap chain's functions as the game sees them. With the final scaler running, the game gets its own small pictures
// and is told its own size; everything else goes straight on to Windows.
#include "final_scaler.h"
#include "mod.h"
#include "rest.h"
#include <mutex>

namespace swapchain {

using window::InsideWindows;

// Declares the original function and begins ours, which has the same parameters.
#define HOOK(name, ...) \
	static HRESULT(STDMETHODCALLTYPE *name##Original)(__VA_ARGS__); \
	static HRESULT STDMETHODCALLTYPE name(__VA_ARGS__)

// menus drew 270 pictures a second and took 25 W, which the processor then lacked in play. A menu is told by two things
// at once: the upscaler rests, and the game sends little to draw (9 to 18 lists a picture; in play 55, 31 with frame generation).
static void restInMenus()
{
	static LARGE_INTEGER frequency;
	static HANDLE timer;
	static LONGLONG next = 0;
	static unsigned long long listsBefore = 0;
	static double lists = 100;                       // a running mean; begins as play
	static bool resting = false;
	static unsigned rested = 0;
	static ULONGLONG since = 0;
	static const int asked = [] { char v[8]; return GetEnvironmentVariableA("NPU_FSR4_MENU_FPS", v, sizeof v) ? atoi(v) : 0; }();
	const int most = testMode() ? asked : int(settings::menuFps);     // the tests' own little games would all be menus
	const unsigned long long sent = qwatch::listsSent();
	lists += (double(sent - listsBefore) - lists) / 16;
	listsBefore = sent;
	if (!frequency.QuadPart) {
		QueryPerformanceFrequency(&frequency);
		timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
	}
	const bool menu = most > 0 && timer && lists < 22 && !upscaler::status().running;
	if (menu != resting) {
		if (menu) since = GetTickCount64(), rested = 0;
		else if (rested) logLine("menus: %u pictures in %.0f s, at most %d a second", rested, double(GetTickCount64() - since) / 1000, most);
		resting = menu;
	}
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	if (!menu) { next = 0; return; }
	++rested;
	const LONGLONG step = frequency.QuadPart / most;
	if (next > now.QuadPart && next - now.QuadPart <= step) {
		LARGE_INTEGER wait;
		wait.QuadPart = -((next - now.QuadPart) * 10000000 / frequency.QuadPart);
		if (wait.QuadPart < 0 && SetWaitableTimer(timer, &wait, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 50);
		next += step;
	}
	else next = now.QuadPart + step;
}

static bool gamesChain(void *chain) { return !window::insideWindows() && chain == scaler.chain; }
static void finishPicture(IDXGISwapChain *chain, UINT flags)
{
	if (!gamesChain(chain) || (flags & DXGI_PRESENT_TEST)) return;
	rest::shown();
	restInMenus();
	scaler.draw();
	overlay::draw(chain);
	response::showing(scaler.queue.Get());
	cardTime::presented();
}

// the queue watch hears of each picture shown, and how long the game's Present took
template <class Call> static HRESULT timed(bool game, UINT flags, Call call)      // game: checked before InsideWindows
{
	if (!game || (flags & DXGI_PRESENT_TEST) || !scaler.queue) return call();
	LARGE_INTEGER a, b, f;
	QueryPerformanceCounter(&a);
	const HRESULT result = call();
	QueryPerformanceCounter(&b);
	QueryPerformanceFrequency(&f);
	qwatch::presented(scaler.queue.Get(), double(b.QuadPart - a.QuadPart) * 1000.0 / double(f.QuadPart));
	return result;
}
HOOK(present, IDXGISwapChain *chain, UINT sync, UINT flags)
{
	finishPicture(chain, flags);
	const bool game = gamesChain(chain);
	InsideWindows inside;
	return timed(game, flags, [&] { return presentOriginal(chain, sync, flags); });
}
HOOK(present1, IDXGISwapChain1 *chain, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS *parameters)
{
	static const DXGI_PRESENT_PARAMETERS whole{};     // the parts the game says it changed are counted in its own size
	if (gamesChain(chain) && scaler.running) parameters = &whole;
	finishPicture(chain, flags);
	const bool game = gamesChain(chain);
	InsideWindows inside;
	return timed(game, flags, [&] { return present1Original(chain, sync, flags, parameters); });
}
HOOK(getBuffer, IDXGISwapChain *chain, UINT i, REFIID type, void **result)
{
	if (gamesChain(chain) && scaler.running && i < scaler.buffers) return scaler.gamePictures[i]->QueryInterface(type, result);
	InsideWindows inside;
	return getBufferOriginal(chain, i, type, result);
}
HOOK(getDesc, IDXGISwapChain *chain, DXGI_SWAP_CHAIN_DESC *d)
{
	const bool ours = gamesChain(chain);
	InsideWindows inside;
	const HRESULT result = getDescOriginal(chain, d);
	if (!ours || FAILED(result)) return result;
	if (scaler.running) {
		d->BufferDesc.Width = scaler.game.w;
		d->BufferDesc.Height = scaler.game.h;
	}
	if (scaler.fakeFullscreen) d->Windowed = FALSE;
	return result;
}
HOOK(getDesc1, IDXGISwapChain1 *chain, DXGI_SWAP_CHAIN_DESC1 *d)
{
	const bool ours = gamesChain(chain);
	InsideWindows inside;
	const HRESULT result = getDesc1Original(chain, d);
	if (ours && scaler.running && SUCCEEDED(result)) {
		d->Width = scaler.game.w;
		d->Height = scaler.game.h;
	}
	return result;
}
HOOK(getFullscreenDesc, IDXGISwapChain1 *chain, DXGI_SWAP_CHAIN_FULLSCREEN_DESC *d)
{
	const bool ours = gamesChain(chain);
	InsideWindows inside;
	const HRESULT result = getFullscreenDescOriginal(chain, d);
	if (ours && scaler.fakeFullscreen && SUCCEEDED(result)) d->Windowed = FALSE;
	return result;
}
HOOK(getFullscreenState, IDXGISwapChain *chain, BOOL *fullscreen, IDXGIOutput **output)
{
	if (gamesChain(chain) && scaler.fakeFullscreen) {
		if (fullscreen) *fullscreen = TRUE;
		return output ? chain->GetContainingOutput(output) : S_OK;
	}
	InsideWindows inside;
	return getFullscreenStateOriginal(chain, fullscreen, output);
}

// Full screen: the game is told yes, but the screen keeps its own mode and the window covers it.
HOOK(setFullscreenState, IDXGISwapChain *chain, BOOL fullscreen, IDXGIOutput *output)
{
	if (window::insideWindows()) return setFullscreenStateOriginal(chain, fullscreen, output);
	const Size engine = resolution::engine, game = engine.w ? engine : scaler.game;
	const bool canFake = fullscreen && (window::scalingWanted() || scaler.running) && sameShape(game, window::screen());
	if (chain == scaler.chain && !window::realFullscreen() && (scaler.fakeFullscreen || canFake)) {
		if (scaler.fakeFullscreen != (fullscreen != FALSE)) {
			scaler.fakeFullscreen = fullscreen != FALSE;
			logLine("window: the game %s full screen, as a window over the whole screen", fullscreen ? "gets its" : "leaves");
			window::update(SWP_FRAMECHANGED);
		}
		return S_OK;
	}
	if (fullscreen) window::setRealFullscreen(true);
	HRESULT result;
	{
		InsideWindows inside;
		result = setFullscreenStateOriginal(chain, fullscreen, output);
	}
	if (fullscreen && FAILED(result)) logLine("window: full screen was refused, 0x%08lx", result);
	if (!fullscreen || FAILED(result)) window::setRealFullscreen(false);
	return result;
}
HOOK(resizeTarget, IDXGISwapChain *chain, const DXGI_MODE_DESC *mode)     // another screen mode, or in a window another window size
{
	if (mode && gamesChain(chain) && (scaler.fakeFullscreen || scaler.running)) {
		window::resizeTarget({int(mode->Width), int(mode->Height)});
		return S_OK;
	}
	InsideWindows inside;
	return resizeTargetOriginal(chain, mode);
}

// The game has let go of its pictures and wants new ones.
template <class Resize> static HRESULT resize(UINT width, UINT height, Resize original)
{
	Size game{int(width), int(height)}, covered;
	if (!game.w || !game.h) {
		RECT r;
		GetClientRect(window::handle(), &r);
		const Size client = window::covering(&covered) ? covered : sizeOf(r);
		if (!game.w) game.w = client.w;
		if (!game.h) game.h = client.h;
	}
	const Size screen = window::screen();
	const bool scale = !scaler.failed && (scaler.fakeFullscreen || !window::framed()) && window::shouldScale(game, screen);
	scaler.release();
	scaler.game = game;
	HRESULT result = E_FAIL;
	if (scale) {
		{
			InsideWindows inside;
			result = original(screen.w, screen.h);
		}
		if (SUCCEEDED(result) && !scaler.build(game, screen)) {
			scaler.release();
			scaler.failed = true;
			result = E_FAIL;
			logLine("final scaler: could not start, Windows stretches the picture instead");
		}
	}
	if (FAILED(result)) {
		InsideWindows inside;
		result = original(game.w, game.h);
	}
	logLine("window: the game's pictures are %dx%d now -> 0x%08lx%s", game.w, game.h, result, scaler.running ? ", with our final scaler" : "");
	window::update();
	return result;
}
HOOK(resizeBuffers, IDXGISwapChain *chain, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags)
{
	const auto original = [&](UINT w, UINT h) { return resizeBuffersOriginal(chain, count, w, h, format, flags); };
	if (gamesChain(chain)) return resize(width, height, original);
	InsideWindows inside;
	return original(width, height);
}
HOOK(resizeBuffers1, IDXGISwapChain3 *chain, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags, const UINT *nodes, IUnknown *const *queues)
{
	const auto original = [&](UINT w, UINT h) { return resizeBuffers1Original(chain, count, w, h, format, flags, nodes, queues); };
	if (gamesChain(chain)) return resize(width, height, original);
	InsideWindows inside;
	return original(width, height);
}

// All swap chains share one function table; these are the places in it.
#define ENTRY(index, name) {index, reinterpret_cast<void **>(&name##Original), reinterpret_cast<void *>(&name), false}
static struct Entry {
	int index;
	void **original, *ours;
	bool away;
} entries[] = {
	ENTRY(9, getBuffer), ENTRY(10, setFullscreenState), ENTRY(11, getFullscreenState), ENTRY(12, getDesc), ENTRY(13, resizeBuffers), ENTRY(14, resizeTarget),
	ENTRY(18, getDesc1), ENTRY(19, getFullscreenDesc), ENTRY(22, present1), ENTRY(39, resizeBuffers1), ENTRY(8, present)};
static void **chainTable = nullptr;

static void hookChain(IDXGISwapChain *chain)
{
	if (chainTable) return;
	void **table = *reinterpret_cast<void ***>(chain);
	for (auto &e : entries) *e.original = table[e.index];
	for (auto &e : entries) replacePointer(table + e.index, e.ours);
	chainTable = table;
}

// Steam's overlay looks at the functions of every new swap chain and hooks what it finds. If it finds ours, it and we
// call each other for ever (frame generation makes a second swap chain). So ours are away while one is made.
struct HooksAway {
	HooksAway()
	{
		if (chainTable)
			for (auto &e : entries)
				if (chainTable[e.index] == e.ours) {
					replacePointer(chainTable + e.index, *e.original);
					e.away = true;
				}
	}
	~HooksAway()
	{
		if (chainTable)
			for (auto &e : entries)
				if (e.away) {
					*e.original = chainTable[e.index];
					replacePointer(chainTable + e.index, e.ours);
					e.away = false;
				}
	}
};

// A new swap chain. make(size, may be stretched, full screen, result) makes it.
template <class Make> static HRESULT newChain(IUnknown *queue, HWND hwnd, Size game, bool fullscreen, Make make)
{
	RECT r{};
	GetClientRect(hwnd, &r);
	Size client = sizeOf(r), covered;
	if (hwnd == window::handle() && window::covering(&covered)) client = covered;
	if (!game.w) game.w = client.w;
	if (!game.h) game.h = client.h;
	if (!window::isMainWindow(hwnd, game)) {
		InsideWindows inside;
		HooksAway away;
		return make(game, false, fullscreen, nullptr);
	}

	ComPtr<ID3D12CommandQueue> commandQueue;
	if (queue) queue->QueryInterface(IID_PPV_ARGS(&commandQueue));
	const bool wanted = window::scalingWanted();
	if (scaler.chain && (scaler.window == hwnd || wanted)) scaler.forget();
	window::follow(hwnd);
	const Size screen = window::screen();
	const bool ours = commandQueue && !scaler.chain;
	if (ours) {
		scaler.game = game;
		scaler.fakeFullscreen = fullscreen && wanted && sameShape(game, screen);
		if (scaler.fakeFullscreen) fullscreen = false;
	}
	if (fullscreen) window::setRealFullscreen(true);

	const bool scale = ours && wanted && window::shouldScale(game, screen);
	IDXGISwapChain *chain = nullptr;
	HRESULT result;
	{
		InsideWindows inside;
		HooksAway away;
		result = make(scale ? screen : game, wanted, fullscreen, &chain);
		if (FAILED(result) && scale) result = make(game, wanted, fullscreen, &chain);
	}
	if (SUCCEEDED(result) && chain) {
		hookChain(chain);
		ComPtr<IDXGISwapChain3> chain3;
		if (ours && SUCCEEDED(chain->QueryInterface(IID_PPV_ARGS(&chain3)))) {
			scaler.chain = chain3.Get();
			scaler.window = hwnd;
			scaler.queue = commandQueue;
			commandQueue->GetDevice(IID_PPV_ARGS(scaler.device.ReleaseAndGetAddressOf()));
			DXGI_SWAP_CHAIN_DESC1 d{};
			{
				InsideWindows inside;
				chain3->GetDesc1(&d);
			}
			scaler.neverStretched = d.Scaling == DXGI_SCALING_NONE;
			if (scale && int(d.Width) == screen.w && !(scaler.device && scaler.build(game, screen))) {
				scaler.release();
				scaler.failed = true;
				logLine("final scaler: could not start, Windows stretches the picture instead");
				InsideWindows inside;
				resizeBuffersOriginal(chain, 0, game.w, game.h, DXGI_FORMAT_UNKNOWN, d.Flags);
			}
		}
	}
	window::update();
	return result;
}

HOOK(createForWindow, IDXGIFactory2 *factory, IUnknown *queue, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1 *d,
	const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *f, IDXGIOutput *output, IDXGISwapChain1 **result)
{
	if (window::insideWindows() || !d || !result) return createForWindowOriginal(factory, queue, hwnd, d, f, output, result);
	const bool asked = f && !f->Windowed;
	logLine("window: new swap chain %ux%u, format %d, %u buffers, full screen %d", d->Width, d->Height, int(d->Format), d->BufferCount, int(asked));
	return newChain(queue, hwnd, {int(d->Width), int(d->Height)}, asked, [&](Size size, bool stretch, bool fullscreen, IDXGISwapChain **chain) {
		auto changed = *d;
		changed.Width = size.w;
		changed.Height = size.h;
		if (stretch) changed.Scaling = DXGI_SCALING_STRETCH;
		const HRESULT r = createForWindowOriginal(factory, queue, hwnd, &changed, fullscreen || !asked ? f : nullptr, output, result);
		if (chain && SUCCEEDED(r)) *chain = *result;
		return r;
	});
}
HOOK(create, IDXGIFactory *factory, IUnknown *queue, DXGI_SWAP_CHAIN_DESC *d, IDXGISwapChain **result)
{
	if (window::insideWindows() || !d || !result) return createOriginal(factory, queue, d, result);
	logLine("window: new swap chain (old way) %ux%u, format %d, %u buffers, full screen %d", d->BufferDesc.Width, d->BufferDesc.Height,
		int(d->BufferDesc.Format), d->BufferCount, int(!d->Windowed));
	return newChain(queue, d->OutputWindow, {int(d->BufferDesc.Width), int(d->BufferDesc.Height)}, !d->Windowed, [&](Size size, bool,
		bool fullscreen, IDXGISwapChain **chain) {
		auto changed = *d;
		changed.BufferDesc.Width = size.w;
		changed.BufferDesc.Height = size.h;
		changed.Windowed = !fullscreen;
		const HRESULT r = createOriginal(factory, queue, &changed, result);
		if (chain && SUCCEEDED(r)) *chain = *result;
		return r;
	});
}

// What the game can learn about the screen: with a hidden maximum it is no bigger than the engine's picture.
static bool screenHidden() { return resolution::hidden() && !window::insideWindows(); }
template <class Mode> static void limitModes(HRESULT result, const UINT *count, Mode *modes)
{
	if (FAILED(result) || !count || !modes || !screenHidden()) return;
	const Size e = resolution::engine;
	for (UINT i = 0; i < *count; ++i)
		if (int(modes[i].Width) > e.w || int(modes[i].Height) > e.h) {
			modes[i].Width = e.w;
			modes[i].Height = e.h;
		}
}
static void limitDesktop(HRESULT result, RECT &r)
{
	if (FAILED(result) || !screenHidden()) return;
	const Size e = resolution::engine, s = sizeOf(r);
	if (s.w > e.w || s.h > e.h) r = {r.left, r.top, r.left + e.w, r.top + e.h};
}
HOOK(outputDesc, IDXGIOutput *output, DXGI_OUTPUT_DESC *d)
{
	const HRESULT result = outputDescOriginal(output, d);
	if (d) limitDesktop(result, d->DesktopCoordinates);
	return result;
}
HOOK(outputDesc1, IDXGIOutput6 *output, DXGI_OUTPUT_DESC1 *d)
{
	const HRESULT result = outputDesc1Original(output, d);
	if (d) limitDesktop(result, d->DesktopCoordinates);
	return result;
}
HOOK(modeList, IDXGIOutput *output, DXGI_FORMAT format, UINT flags, UINT *count, DXGI_MODE_DESC *modes)
{
	const HRESULT result = modeListOriginal(output, format, flags, count, modes);
	limitModes(result, count, modes);
	return result;
}
HOOK(modeList1, IDXGIOutput1 *output, DXGI_FORMAT format, UINT flags, UINT *count, DXGI_MODE_DESC1 *modes)
{
	const HRESULT result = modeList1Original(output, format, flags, count, modes);
	limitModes(result, count, modes);
	return result;
}

template <class Function> static void hook(void **table, int index, Function &original, Function ours)
{
	original = reinterpret_cast<Function>(table[index]);
	replacePointer(table + index, reinterpret_cast<void *>(ours));
}
template <class T> static void **tableOf(const ComPtr<T> &object) { return *reinterpret_cast<void ***>(object.Get()); }

// Windows' own dxgi.dll is used by its full path, since other mods may put one of their own in the game's folder. That
// one is loaded first, as it is without us.
void install()
{
	static std::mutex mutex;
	static bool done = false;
	std::lock_guard lock(mutex);
	if (done) return;
	done = true;
	LoadLibraryW(L"dxgi.dll");
	wchar_t path[MAX_PATH];
	const UINT length = GetSystemDirectoryW(path, MAX_PATH);
	const HMODULE dxgi = length && length < MAX_PATH ? LoadLibraryW((path + std::wstring(L"\\dxgi.dll")).c_str()) : nullptr;
	auto createFactory = dxgi ? reinterpret_cast<HRESULT(WINAPI *)(UINT, REFIID, void **)>(GetProcAddress(dxgi, "CreateDXGIFactory2")) : nullptr;
	ComPtr<IDXGIFactory2> factory;
	if (!createFactory || FAILED(createFactory(0, IID_PPV_ARGS(&factory)))) {
		logLine("window: no DXGI");
		return;
	}
	hook(tableOf(factory), 10, createOriginal, &create);
	hook(tableOf(factory), 15, createForWindowOriginal, &createForWindow);

	ComPtr<IDXGIAdapter> adapter;
	ComPtr<IDXGIOutput> output;
	for (UINT i = 0; !output && SUCCEEDED(factory->EnumAdapters(i, adapter.ReleaseAndGetAddressOf())); ++i) adapter->EnumOutputs(0, &output);
	if (output) {
		ComPtr<IDXGIOutput1> output1;
		ComPtr<IDXGIOutput6> output6;
		hook(tableOf(output), 7, outputDescOriginal, &outputDesc);
		hook(tableOf(output), 8, modeListOriginal, &modeList);
		if (SUCCEEDED(output.As(&output1))) hook(tableOf(output1), 19, modeList1Original, &modeList1);
		if (SUCCEEDED(output.As(&output6))) hook(tableOf(output6), 27, outputDesc1Original, &outputDesc1);
	}
	logLine("window: connected to the swap chain");
}

}
