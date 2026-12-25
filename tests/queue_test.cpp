// Tests the "delay" line of the log with a little game of its own, on the real card: it reads a made-up mouse, turns
// a made-up camera by it, works a while on the processor, sends the picture in three parts and may be one or two pictures
// ahead of the card. What the log says is compared with what the game knows of itself. Then the game begins on each picture
// as much later as the log says it can: it should keep its speed, and the queue should be gone. The window is not shown.
// Run with: test.ps1 queue. Built twice: with FAKE_EFFECTS it is an npu-fsr4-effects.dll that only knows the camera.
#include <windows.h>
#include <cmath>
#include "../src/dll/input_delay.h"

#ifdef FAKE_EFFECTS
static GameTick ticks[8];
static float picturesWay[3];
static unsigned count = 0;
extern "C" __declspec(dllexport) void Fake_Tick(double yaw)
{
	for (int i = 0; i < 7; ++i) ticks[i] = ticks[i + 1];
	LARGE_INTEGER t;
	QueryPerformanceCounter(&t);
	ticks[7] = {t.QuadPart, {float(std::cos(yaw)), float(std::sin(yaw)), 0}, ++count};
}
extern "C" __declspec(dllexport) void Fake_Picture(double yaw)
{
	picturesWay[0] = float(std::cos(yaw));
	picturesWay[1] = float(std::sin(yaw));
}
extern "C" __declspec(dllexport) uint32_t Camera(float *forward, GameTick *out, uint32_t *room, uint32_t size)
{
	if (size != sizeof(GameTick) || *room < 8 || count < 8) return 0;
	for (int i = 0; i < 3; ++i) forward[i] = picturesWay[i];
	for (int i = 0; i < 8; ++i) out[i] = ticks[i];
	*room = 8;
	return 1;
}
#else
#include "test.h"
#include <condition_variable>
#include <fstream>
#include <mutex>
#include <thread>
#include <random>
#include "../third_party/xess/xess.h"
#include "../third_party/xess/xess_d3d12.h"

constexpr UINT kBuffers = 3, kInputW = 1280, kInputH = 720, kParts = 3;
static HMODULE mod, fake;
#define MOD(type, name) reinterpret_cast<type>(GetProcAddress(mod, name))
#define XESS(name) MOD(decltype(&name), #name)
static ComPtr<ID3D12Device> device;
static ComPtr<ID3D12CommandQueue> queue;
static ComPtr<IDXGISwapChain3> chain;
static ComPtr<ID3D12CommandAllocator> allocators[kBuffers];
static ComPtr<ID3D12GraphicsCommandList> lists[kParts];
static ComPtr<ID3D12Resource> heavy[2], colour, motion, depth, output;
static ComPtr<ID3D12Fence> fence;
static HANDLE event;
static UINT64 sent = 0;                              // pictures; the fence says how many the card has done
static xess_context_handle_t context;
static int copies = 40;                              // in each part: what the card has to do

static double now()
{
	static const double each = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1000.0 / double(f.QuadPart); }();
	LARGE_INTEGER t;
	QueryPerformanceCounter(&t);
	return double(t.QuadPart) * each;
}
static void work(double milliseconds) { for (const double until = now() + milliseconds; now() < until;) YieldProcessor(); }
static void waitFor(UINT64 value)
{
	if (fence->GetCompletedValue() >= value) return;
	HR(fence->SetEventOnCompletion(value, event));
	WaitForSingleObject(event, 5000);
}
static void change(ID3D12GraphicsCommandList *list, ID3D12Resource *r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
	const auto b = transition(r, from, to);
	list->ResourceBarrier(1, &b);
}

struct Game { int ahead; double later; bool begins = false; double tick = 3; };     // how many pictures may be on their way; ms to wait before each one; the mod decides when each begins
struct Known { double each = 0, handToDone = 0; };
static Known play(const Game &g, double seconds)
{
	static std::mt19937 dice(3);
	static double yaw = 1, speed = 0;
	static const auto mouse = MOD(void (*)(int), "npuFsr4Mouse");
	static const auto tick = reinterpret_cast<void (*)(double)>(GetProcAddress(fake, "Fake_Tick"));
	static const auto way = reinterpret_cast<void (*)(double)>(GetProcAddress(fake, "Fake_Picture"));
	static const auto execute = XESS(xessD3D12Execute);
	const double start = now();
	std::vector<double> hands, tails;
	int pictures = 0;
	std::vector<std::pair<UINT64, double>> waiting;
	while (now() - start < seconds * 1000) {
		static const auto begin = MOD(void (*)(), "npuFsr4Begin");
		if (sent >= UINT64(g.ahead)) waitFor(sent - g.ahead + 1);
		if (g.begins) begin();
		for (const double at = now(); !waiting.empty() && fence->GetCompletedValue() >= waiting.front().first; waiting.erase(waiting.begin()))
			if (g.ahead == 1 && fence->GetCompletedValue() == waiting.front().first) tails.push_back(at - waiting.front().second);
		if (g.later > 0) work(g.later);
		if (pictures % 10 == 0) speed = std::uniform_real_distribution<double>(-60, 60)(dice);
		const int moved = int(speed + std::uniform_real_distribution<double>(-9, 9)(dice));
		const double hand = now();
		if (moved) mouse(moved);
		yaw -= moved * .0011;
		tick(yaw);
		work(g.tick);                                // the game's own work before it sends anything
		way(yaw);
		const UINT i = UINT(sent % kBuffers);
		waitFor(sent >= kBuffers ? sent - kBuffers + 1 : 0);
		HR(allocators[i]->Reset());
		for (UINT part = 0; part < kParts; ++part) {
			auto *list = lists[part].Get();
			HR(list->Reset(allocators[i].Get(), nullptr));
			for (int k = 0; k < copies * 2; ++k) {
				list->CopyResource(heavy[k % 2].Get(), heavy[1 - k % 2].Get());
				for (int m = 0; m < 2; ++m) change(list, heavy[m].Get(), k % 2 == m ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COPY_SOURCE, k % 2 == m ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_COPY_DEST);
			}
			if (part + 1 == kParts) {
				xess_d3d12_execute_params_t p{};
				p.pColorTexture = colour.Get();
				p.pVelocityTexture = motion.Get();
				p.pDepthTexture = depth.Get();
				p.pOutputTexture = output.Get();
				p.exposureScale = 1;
				p.inputWidth = kInputW;
				p.inputHeight = kInputH;
				if (execute(context, list, &p)) { check(false, "xessD3D12Execute"); finish(); }
			}
			HR(list->Close());
			ID3D12CommandList *one[] = {list};
			queue->ExecuteCommandLists(1, one);
			work(1);
		}
		HR(queue->Signal(fence.Get(), ++sent));
		HR(chain->Present(0, 0));
		waiting.push_back({sent, hand});
		++pictures;
	}
	const double each = (now() - start) / pictures;
	waitFor(sent);
	std::sort(tails.begin(), tails.end());
	return {each, tails.empty() ? 0 : tails[tails.size() / 2]};
}

// a game more like the real one: the main thread begins and works, a thread of its own sends, a little behind, and is held
// when so many pictures are on their way.
static ID3D12CommandQueue *showsOn;                   // another queue that shows the pictures: it waits for each, as AMD's does
static double play2(const Game &g, double seconds)
{
	static const auto begin = MOD(void (*)(), "npuFsr4Begin");
	static const auto execute = XESS(xessD3D12Execute);
	std::mutex m;
	std::condition_variable cv;
	int ready = 0, taken = 0;
	bool over = false;
	const double start = now();
	int pictures = 0;
	std::thread sender([&] {
		for (;;) {
			{
				std::unique_lock lock(m);
				cv.wait(lock, [&] { return ready > taken || over; });
				if (ready == taken) return;
			}
			const UINT i = UINT(sent % kBuffers);
			if (sent >= UINT64(g.ahead)) waitFor(sent - g.ahead + 1);
			HR(allocators[i]->Reset());
			for (UINT part = 0; part < kParts; ++part) {
				auto *list = lists[part].Get();
				HR(list->Reset(allocators[i].Get(), nullptr));
				for (int k = 0; k < copies * 2; ++k) {
					list->CopyResource(heavy[k % 2].Get(), heavy[1 - k % 2].Get());
					for (int x = 0; x < 2; ++x) change(list, heavy[x].Get(), k % 2 == x ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COPY_SOURCE, k % 2 == x ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_COPY_DEST);
				}
				if (part + 1 == kParts) {
					xess_d3d12_execute_params_t p{};
					p.pColorTexture = colour.Get(), p.pVelocityTexture = motion.Get(), p.pDepthTexture = depth.Get(), p.pOutputTexture = output.Get();
					p.exposureScale = 1, p.inputWidth = kInputW, p.inputHeight = kInputH;
					execute(context, list, &p);
				}
				HR(list->Close());
				ID3D12CommandList *one[] = {list};
				queue->ExecuteCommandLists(1, one);
				work(2.5);
			}
			HR(queue->Signal(fence.Get(), ++sent));
			if (showsOn) HR(showsOn->Wait(fence.Get(), sent));
			HR(chain->Present(0, 0));
			{ std::lock_guard lock(m); ++taken; }
			cv.notify_all();
		}
	});
	while (now() - start < seconds * 1000) {
		{
			std::unique_lock lock(m);
			cv.wait(lock, [&] { return ready - taken < 2; });     // one is sent while the next is worked on
		}
		if (g.begins) begin();
		work(g.tick);
		{ std::lock_guard lock(m); ++ready; }
		cv.notify_all();
		++pictures;
	}
	{ std::lock_guard lock(m); over = true; }
	cv.notify_all();
	sender.join();
	waitFor(sent);
	return (now() - start) / pictures;
}

static std::string lastLine(const char *beginning)   // of the mod's log
{
	std::ifstream log(testFolder() + "\\..\\npu-fsr4\\log.txt");
	std::string found;
	for (std::string line; std::getline(log, line);)
		if (line.find(beginning) != std::string::npos) found = line;
	return found;
}
static double number(const std::string &line, const char *before)     // the one that follows these words
{
	const size_t at = line.find(before);
	return at == std::string::npos ? -1 : atof(line.c_str() + at + strlen(before));
}

// pictures with so many small lists and no upscaler, as menus or as another upscaler's play
static double quick(int count, double seconds)
{
	static ComPtr<ID3D12CommandAllocator> room;
	static ComPtr<ID3D12GraphicsCommandList> littleOnes[40];
	if (!room) {
		HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&room)));
		for (auto &l : littleOnes) {
			HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, room.Get(), nullptr, IID_PPV_ARGS(&l)));
			HR(l->Close());
		}
	}
	const double start = now();
	int pictures = 0;
	for (; now() - start < seconds * 1000; ++pictures) {
		waitFor(sent);
		for (int i = 0; i < count; ++i) {
			ID3D12CommandList *one[] = {littleOnes[i].Get()};
			queue->ExecuteCommandLists(1, one);
		}
		HR(queue->Signal(fence.Get(), ++sent));
		HR(chain->Present(0, 0));
	}
	return pictures / seconds;
}

int main()
{
	SetEnvironmentVariableA("NPU_FSR4_MENU_FPS", "60");
	giveWayToTheGame();
	writeSettings(0);
	mod = LoadLibraryW(L"libxess.dll");
	fake = LoadLibraryW(L"npu-fsr4-effects.dll");
	if (!mod || !fake) { check(false, "the DLLs cannot be loaded"); finish(); }
	Sleep(300);
	WNDCLASSW type{};
	type.lpfnWndProc = DefWindowProcW;
	type.hInstance = GetModuleHandleW(nullptr);
	type.lpszClassName = L"queue_test";
	RegisterClassW(&type);
	const HWND hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"queue_test", L"queue_test", WS_POPUP, 0, 0, 2560, 1440, nullptr, nullptr, type.hInstance, nullptr);
	HR(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
	const D3D12_COMMAND_QUEUE_DESC q{};
	HR(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)));
	HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
	event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	for (auto &a : allocators) HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)));
	for (auto &l : lists) {
		HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[0].Get(), nullptr, IID_PPV_ARGS(&l)));
		l->Close();
	}
	constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	colour = makeTexture(device.Get(), kInputW, kInputH, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, kRead);
	motion = makeTexture(device.Get(), kInputW, kInputH, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_NONE, kRead);
	depth = makeTexture(device.Get(), kInputW, kInputH, DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_NONE, kRead);
	output = makeTexture(device.Get(), 2560, 1440, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	for (int i = 0; i < 2; ++i) heavy[i] = makeTexture(device.Get(), 1024, 512, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, i ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_COPY_DEST);
	if (XESS(xessD3D12CreateContext)(device.Get(), &context)) { check(false, "xessD3D12CreateContext"); finish(); }
	xess_d3d12_init_params_t p{};
	p.outputResolution = {2560, 1440};
	p.qualitySetting = XESS_QUALITY_SETTING_BALANCED;
	p.initFlags = XESS_INIT_FLAG_INVERTED_DEPTH | XESS_INIT_FLAG_USE_NDC_VELOCITY;
	if (XESS(xessD3D12Init)(context, &p)) { check(false, "xessD3D12Init"); finish(); }
	const DXGI_SWAP_CHAIN_DESC1 d{2560, 1440, DXGI_FORMAT_R8G8B8A8_UNORM, FALSE, {1, 0}, DXGI_USAGE_RENDER_TARGET_OUTPUT, kBuffers, DXGI_SCALING_STRETCH, DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL};
	ComPtr<IDXGIFactory4> factory;
	ComPtr<IDXGISwapChain1> c;
	HR(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
	HR(factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &d, nullptr, nullptr, &c));
	HR(c.As(&chain));
	for (int i = 0; i < 40 && MOD(int (*)(), "npuFsr4State")() != 2; ++i) play({1, 0}, .25);
	check(MOD(int (*)(), "npuFsr4State")() == 2, "FSR 4 runs");
	char t[16]{};
	if (GetEnvironmentVariableA("NPU_FSR4_SOAK", t, sizeof t)) {       // does the NPU stop? Play and rests by turns, for so many seconds
		std::mt19937 dice(7);
		int rests = 0;
		const std::string before = lastLine("the helper ");
		for (const double begin = now(); now() - begin < atof(t) * 1000; ++rests) {
			play({2, 0}, std::uniform_real_distribution<double>(1, 8)(dice));
			Sleep(DWORD(std::uniform_real_distribution<double>(300, 3000)(dice)));
		}
		const std::string stop = lastLine("the helper ");
		check(stop == before, "%d rests in %s s without a stop of the NPU %s", rests, t, stop == before ? "" : stop.c_str());
		finish();
	}
	for (int i = 0; i < 4; ++i) copies = std::clamp(int(copies * 18 / std::max(play({2, 0}, .7).each, 1.0)), 4, 1000);      // about 18 ms of work for the card
	printf("       (%d copies in each part)\n", copies);

	if (GetEnvironmentVariableA("NPU_FSR4_SHORT", t, sizeof t)) {      // the shorter queue, off and on by turns, while the card warms up
		const auto response = MOD(float (*)(int), "npuFsr4Response");
		MOD(void (*)(int), "npuFsr4NoDelay")(1);
		const auto turns = [&](const char *what, bool two, const Game &g, bool gains) {
			double each[2]{}, late[2]{};
			for (int i = 0; i < 6; ++i) {
				const bool on = (i + 1) / 2 % 2;     // off on on off off on
				Game now = g;
				now.begins = on;
				const auto one = [&](double s) { return two ? play2(now, s) : play(now, s).each; };
				one(.8);
				each[on] += one(2.6) / 3, late[on] += response(1) / 3;
			}
			printf("       %s: off %.2f ms a picture, %.1f from XeSS until it is shown; on %.2f and %.1f\n", what, each[0], late[0], each[1], late[1]);
			check(each[1] < each[0] * 1.015, "%s: it keeps its speed (%+.2f %%)", what, (each[1] / each[0] - 1) * 100);
			if (gains) check(late[1] < late[0] - 4, "%s: the picture is %.1f ms newer", what, late[0] - late[1]);
			else check(late[1] < late[0] + 1, "%s: no older (%+.1f ms)", what, late[1] - late[0]);
		};
		if (atoi(t) == 4) {                          // what do the time stamps cost, and a game that waits by itself nearly as long as it can?
			const auto stamps = MOD(void (*)(int), "npuFsr4ShortQueue");
			play({2, 0}, 12);                          // the card is slower when warm
			for (const double later : {0., 0., 0.}) {
				double each[2]{};
				for (int i = 0; i < 10; ++i) {
					const int on = (i + 1) / 2 % 2;
					stamps(on);
					play({2, later}, .5);
					const double e = play({2, later}, 1.4).each;
					printf(" %s%.2f", on ? "+" : "-", e);
					each[on] += e / 5;
				}
				printf("       begun %.1f ms later by itself: %.3f ms a picture without the stamps, %.3f with\n", later, each[0], each[1]);
				check(each[1] < each[0] * 1.01, "the stamps cost next to nothing (%+.2f %%)", (each[1] / each[0] - 1) * 100);
			}
			finish();
		}
		if (atoi(t) & 1) {
			turns("held at the start", false, {2, 0}, true);
			turns("one picture at a time", false, {1, 0}, false);
			turns("a slow processor", false, {2, 0, false, 26}, false);
		}
		if (atoi(t) & 2) {
			turns("two threads", true, {2, 0, false, 10}, true);
			ComPtr<ID3D12CommandQueue> second;       // as with pictures in between
			HR(device->CreateCommandQueue(&q, IID_PPV_ARGS(&second)));
			chain.Reset();
			c.Reset();
			HR(factory->CreateSwapChainForHwnd(second.Get(), hwnd, &d, nullptr, nullptr, &c));
			HR(c.As(&chain));
			showsOn = second.Get();
			turns("two threads, shown from another queue", true, {2, 0, false, 10}, true);
		}
		printf("       %s\n", lastLine(" shorter queue").c_str());
		check(MOD(int (*)(), "npuFsr4State")() == 2 && device->GetDeviceRemovedReason() == S_OK, "FSR 4 still runs, the card is well");
		finish();
	}
	// the log's line comes every ten seconds, over the 60 pictures before it
	const auto measure = [&](const char *what, const Game &g, Known &k) {
		play(g, 1);
		const std::string before = lastLine(" delay, medians");
		k = play(g, 13.5);
		const std::string line = lastLine(" delay, medians");
		printf("       %s: %.1f ms a picture\n       %s\n", what, k.each, line.size() > 24 ? line.c_str() + 24 : "no line");
		if (line == before) check(false, "no new line in the log");
		return line;
	};
	Known one, two, held;
	const auto noDelay = MOD(void (*)(int), "npuFsr4NoDelay");
	const auto response = MOD(float (*)(int), "npuFsr4Response");
	noDelay(1);
	const std::string a = measure("one picture at a time", {1, 0}, one);
	const double first = number(a, "reads the mouse, "), all = number(a, "it is done: ");
	check(std::abs(first - 3) < 1.5, "the mouse was read %.1f ms before the first work (3 in truth)", first);
	check(std::abs(all - one.handToDone) < 2, "from the hand until the card is done: %.1f ms in the log, %.1f by the game's own clock", all, one.handToDone);
	check(number(a, "could begin ") < 1.5, "no queue: nothing to gain (%.1f ms)", number(a, "could begin "));
	const double corner = response(0) + response(1);
	check(response(0) > 0 && std::abs(corner - one.handToDone) < 3, "Mouse response in the corner: %.1f ms (%.1f + %.1f), %.1f by the game's own clock", corner, response(0), response(1), one.handToDone);
	const std::string b = measure("two pictures at a time", {2, 0}, two);
	const double spare = number(b, "could begin "), least = number(b, "one picture in ten: ");
	check(std::abs(number(b, "reads the mouse, ") - 3) < 1.5, "the mouse again %.1f ms before the first work", number(b, "reads the mouse, "));
	check(spare > 5, "a queue: the game could begin %.1f ms later", spare);
	const double queued = response(1);
	check(queued > corner - response(0) + spare * .7, "it sees the queue: the picture's part is %.1f ms now", queued);
	noDelay(0);
	const Known late = play({2, 0}, 3);
	check(std::abs(response(1) - queued - late.each) < 3, "and a picture shown one late: %.1f ms more, a picture is %.1f ms", response(1) - queued, late.each);
	noDelay(1);
	const double later = std::min(least * .8, two.each - 9);     // its own work must have room as well: at 11.6 of 18.2 ms it was slower also without the mod's time stamps
	const std::string s = measure("two at a time, but each begun later", {2, later}, held);
	Known again;                                         // the card's own speed drifts with its heat: before and after
	measure("two pictures at a time again", {2, 0}, again);
	const double usual = (two.each + again.each) / 2;
	check(std::abs(held.each - usual) < usual * .02 + std::abs(two.each - again.each) / 2, "it keeps its speed: %.2f ms a picture, %.2f before and %.2f after", held.each, two.each, again.each);
	const double less = number(b, "it is done: ") - number(s, "it is done: ");
	check(less > later - 2.5, "the picture is %.1f ms younger, having begun %.1f ms later", less, later);

	// the same game, shown from another queue: the card is as busy and hardly waits, with 6 ms more work before each picture it does
	const auto waits = MOD(float (*)(), "npuFsr4CardWaits");
	const double busy = number(lastLine("card on the game's queue"), ": work ");
	ComPtr<ID3D12CommandQueue> second;               // as AMD does it: the game's swap chain goes, one on a queue of its own comes
	HR(device->CreateCommandQueue(&q, IID_PPV_ARGS(&second)));
	chain.Reset();
	c.Reset();
	HR(factory->CreateSwapChainForHwnd(second.Get(), hwnd, &d, nullptr, nullptr, &c));
	HR(c.As(&chain));
	Known shownApart;
	measure("shown from another queue", {2, 0}, shownApart);
	const double nowBusy = number(lastLine("card on the game's queue"), ": work "), fast = waits();
	check(std::abs(nowBusy - busy) < busy * .15 + 1 && fast < 1, "the card works %.1f ms a picture on the game's queue, %.1f before, and waits %.1f ms for the processor", nowBusy, busy, fast);
	const double counted = number(lastLine("card on the game's queue"), "pictures of ");
	check(std::abs(counted - shownApart.each) < shownApart.each * .1, "each picture is counted once: %.1f ms in the log, %.1f in truth", counted, shownApart.each);
	measure("and one at a time", {1, 6}, shownApart);
	check(waits() > 5, "a slow processor is seen too: the card waits %.1f ms", waits());

	// the limit in menus
	quick(9, 1.3);                                       // the upscaler counts as running for a second more
	const double menu = quick(9, 3), otherPlay = (quick(40, .5), quick(40, 2));
	check(std::abs(menu - 60) < 2, "a menu: %.1f pictures a second, 60 at most", menu);
	check(otherPlay > 90, "play without our upscaler is not held back: %.0f a second", otherPlay);
	// after a rest the card and the NPU need a moment, with or without the limit: the same rest both ways, by turns
	double afterMenu = 0, afterRest = 0;
	for (int i = 0; i < 3; ++i) {
		quick(9, 2);
		const Known m = play({2, 0}, 2);
		waitFor(sent);
		Sleep(2000);
		const Known r = play({2, 0}, 2);
		printf("       the first two seconds of play: %.1f ms a picture after a menu, %.1f after the same rest without one\n", m.each, r.each);
		afterMenu += m.each / 3, afterRest += r.each / 3;
	}
	check(afterMenu < afterRest * 1.06, "nor play after a menu: %.1f ms a picture, %.1f after a rest", afterMenu, afterRest);

	// the loads in the corner. The NPU's is what our own network works, and what other programs use.
	MOD(void (*)(int), "npuFsr4Corner")(1);
	const Known shown = play({2, 0}, 7);
	printf("       %s\n", lastLine(" mouse response").c_str());
	const auto load = MOD(int (*)(int), "npuFsr4Load");
	const double own = 100 * MOD(double (*)(), "npuFsr4Milliseconds")() / shown.each;
	const int cpu = load(0), gpu = load(1), npu = load(2), others = load(3);
	MOD(void (*)(int), "npuFsr4Corner")(0);
	check(others >= 0, "Windows tells what other programs use of the NPU: %d %%", others);
	check(cpu > 0 && gpu > 50 && std::abs(npu - own - others) < 5, "CPU %d %%, GPU %d %%, NPU %d %% (our own network alone %.0f %%)", cpu, gpu, npu, own);
	finish();
}
#endif
