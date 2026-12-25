// Tests our window and final scaler together with AMD's frame generation, as the game starts it: the game's swap chain is
// thrown away and the generator makes one of its own, which makes a second one inside Windows. With Steam's overlay
// loaded, this once ended in functions calling each other for ever.
#include "test.h"
#include "../third_party/ffx/ffx_api.h"
#include "../third_party/ffx/ffx_api_dx12.h"
#include "../third_party/ffx/ffx_framegeneration_dx12.h"
#include "../third_party/ffx/ffx_framegeneration.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <deque>
#include <map>
#include <mutex>
#include <vector>
#include <atomic>
#include <string>
#include <thread>
#include <tlhelp32.h>

static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM w, LPARAM l) { return DefWindowProcW(window, message, w, l); }
static LONG CALLBACK crashed(EXCEPTION_POINTERS *e)
{
	const DWORD code = e->ExceptionRecord->ExceptionCode;
	if (code == 0xE06D7363 || code < 0x80000003) return EXCEPTION_CONTINUE_SEARCH;
	HMODULE m = nullptr; char n[MAX_PATH]{}, t[400]; GetModuleHandleExA(6, static_cast<LPCSTR>(e->ExceptionRecord->ExceptionAddress), &m); GetModuleFileNameA(m, n, MAX_PATH);
	DWORD wr; WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), t, DWORD(snprintf(t, sizeof t, "exception %08lx at %s+%llx\n", code, n, (unsigned long long)((char *)e->ExceptionRecord->ExceptionAddress - (char *)m))), &wr, nullptr);
	if (code != EXCEPTION_STACK_OVERFLOW && code != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
	static const char text[] = "WRONG  crashed\n";       // there may be no stack left to print with
	DWORD written;
	WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, sizeof text - 1, &written, nullptr);
	TerminateProcess(GetCurrentProcess(), 100);
	return EXCEPTION_CONTINUE_SEARCH;
}
static bool show(IDXGISwapChain *chain, int count, UINT sync)
{
	while (count--) {
		for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) {
			TranslateMessage(&m);
			DispatchMessageW(&m);
		}
		if (FAILED(chain->Present(sync, 0))) return false;
	}
	return true;
}

// the mouse response with pictures in between: which of the pictures shown are the game's own is told by AMD's callback,
// and when they are shown by a watch of our own on Windows' Present, in the same order.
static std::mutex truthMutex;
static std::deque<std::pair<bool, uint64_t>> coming;                      // generated, number
static std::map<uint64_t, double> askedAt;
static std::vector<double> truth, apart;
static std::vector<double> moments;                                       // every picture shown
static double lastPresent = 0;
static int madeUp = 0;
static double now()
{
	LARGE_INTEGER t, f;
	QueryPerformanceCounter(&t);
	QueryPerformanceFrequency(&f);
	return double(t.QuadPart) * 1000 / double(f.QuadPart);
}
static void presentCalled()
{
	std::lock_guard lock(truthMutex);
	if (coming.empty()) return;
	const auto [generated, number] = coming.front();
	coming.pop_front();
	const double at = now();
	moments.push_back(at);
	if (generated) ++madeUp;
	else if (askedAt.count(number)) truth.push_back(at - askedAt[number]), apart.push_back(at - lastPresent);
	lastPresent = at;
}
static HRESULT(STDMETHODCALLTYPE *presentWas)(IDXGISwapChain *, UINT, UINT);
static HRESULT(STDMETHODCALLTYPE *present1Was)(IDXGISwapChain1 *, UINT, UINT, const DXGI_PRESENT_PARAMETERS *);
static HRESULT STDMETHODCALLTYPE presentSeen(IDXGISwapChain *c, UINT a, UINT b) { presentCalled(); return presentWas(c, a, b); }
static HRESULT STDMETHODCALLTYPE present1Seen(IDXGISwapChain1 *c, UINT a, UINT b, const DXGI_PRESENT_PARAMETERS *p) { presentCalled(); return present1Was(c, a, b, p); }
static void put(void **place, void *what)
{
	DWORD was;
	VirtualProtect(place, sizeof *place, PAGE_READWRITE, &was);
	*place = what;
	VirtualProtect(place, sizeof *place, was, &was);
}
static ffxReturnCode_t compose(ffxCallbackDescFrameGenerationPresent *p, void *)
{
	auto *list = static_cast<ID3D12GraphicsCommandList *>(p->commandList);
	auto *from = static_cast<ID3D12Resource *>(p->currentBackBuffer.resource), *to = static_cast<ID3D12Resource *>(p->outputSwapChainBuffer.resource);
	const auto state = [](uint32_t s) { return s == FFX_API_RESOURCE_STATE_COMPUTE_READ ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : s == FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ ? D3D12_RESOURCE_STATES(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
		: s == FFX_API_RESOURCE_STATE_UNORDERED_ACCESS ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : s == FFX_API_RESOURCE_STATE_COPY_SRC ? D3D12_RESOURCE_STATE_COPY_SOURCE : s == FFX_API_RESOURCE_STATE_RENDER_TARGET ? D3D12_RESOURCE_STATE_RENDER_TARGET : D3D12_RESOURCE_STATE_COMMON; };
	const auto a = state(p->currentBackBuffer.state), b = state(p->outputSwapChainBuffer.state);
	D3D12_RESOURCE_BARRIER go[] = {transition(from, a, D3D12_RESOURCE_STATE_COPY_SOURCE), transition(to, b, D3D12_RESOURCE_STATE_COPY_DEST)};
	D3D12_RESOURCE_BARRIER back[] = {transition(from, D3D12_RESOURCE_STATE_COPY_SOURCE, a), transition(to, D3D12_RESOURCE_STATE_COPY_DEST, b)};
	const UINT first = a == D3D12_RESOURCE_STATE_COPY_SOURCE;
	list->ResourceBarrier(2 - first, go + first);
	list->CopyResource(to, from);
	list->ResourceBarrier(2 - first, back + first);
	std::lock_guard lock(truthMutex);
	coming.push_back({p->isGeneratedFrame, p->frameID});
	return FFX_API_RETURN_OK;
}
static ffxReturnCode_t generate(ffxDispatchDescFrameGeneration *p, void *context) { return ffxDispatch(static_cast<ffxContext *>(context), &p->header); }

// ms of processor time that AMD's threads have used, by name
static std::map<std::string, double> amdsThreads()
{
	std::map<std::string, double> used;
	const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
	THREADENTRY32 e{sizeof e};
	for (BOOL more = Thread32First(all, &e); more; more = Thread32Next(all, &e)) {
		if (e.th32OwnerProcessID != GetCurrentProcessId()) continue;
		const HANDLE t = OpenThread(THREAD_QUERY_INFORMATION, FALSE, e.th32ThreadID);
		PWSTR name = nullptr;
		FILETIME a, b, kernel, user;
		if (t && SUCCEEDED(GetThreadDescription(t, &name)) && name && !wcsncmp(name, L"AMD FSR ", 8) && GetThreadTimes(t, &a, &b, &kernel, &user)) {
			std::string n;
			for (const wchar_t *c = name + 8; *c && *c != ' '; ++c) n += char(*c);
			used[n] += (double(ULONGLONG(kernel.dwHighDateTime) << 32 | kernel.dwLowDateTime) + double(ULONGLONG(user.dwHighDateTime) << 32 | user.dwLowDateTime)) / 1e4;
		}
		if (name) LocalFree(name);
		if (t) CloseHandle(t);
	}
	CloseHandle(all);
	return used;
}

static void responseTest(ID3D12Device *device, ID3D12CommandQueue *queue, IDXGISwapChain4 *chain, void **table, UINT W, UINT H)
{
	const HMODULE mod = GetModuleHandleW(L"libxess.dll");
	const auto drawing = reinterpret_cast<void (*)(ID3D12GraphicsCommandList *)>(GetProcAddress(mod, "npuFsr4Drawing"));
	const auto sending = reinterpret_cast<void (*)(ID3D12CommandList *)>(GetProcAddress(mod, "npuFsr4Sending"));
	const auto response = reinterpret_cast<float (*)(int)>(GetProcAddress(mod, "npuFsr4Response"));
	const auto ownFrames = reinterpret_cast<void (*)(int)>(GetProcAddress(mod, "npuFsr4OwnFrames"));
	const auto made = reinterpret_cast<unsigned long long (*)()>(GetProcAddress(mod, "npuFsr4FramesMade"));
	presentWas = reinterpret_cast<decltype(presentWas)>(table[8]);
	present1Was = reinterpret_cast<decltype(present1Was)>(table[22]);
	put(table + 8, reinterpret_cast<void *>(&presentSeen));
	put(table + 22, reinterpret_cast<void *>(&present1Seen));

	const UINT w = W / 2, h = H / 2;
	ffxCreateBackendDX12Desc backend{};
	backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
	backend.device = device;
	ffxCreateContextDescFrameGeneration c{};
	c.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
	c.header.pNext = &backend.header;
	c.flags = FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED | FFX_FRAMEGENERATION_ENABLE_DEPTH_INFINITE;
	c.displaySize = {W, H};
	c.maxRenderSize = {w, h};
	c.backBufferFormat = ffxApiGetSurfaceFormatDX12(DXGI_FORMAT_R8G8B8A8_UNORM);
	static ffxContext context = nullptr;
	const int created = int(ffxCreateContext(&context, &c.header, nullptr));
	check(!created, "AMD's generator starts (%d)", created);
	if (created) return;
	const auto motion = makeTexture(device, w, h, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	const auto depth = makeTexture(device, w, h, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	ComPtr<ID3D12CommandAllocator> memory[4];
	ComPtr<ID3D12GraphicsCommandList> list;
	ComPtr<ID3D12Fence> fence;
	ComPtr<ID3D12DescriptorHeap> views;
	const D3D12_DESCRIPTOR_HEAP_DESC v{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1};
	HR(device->CreateDescriptorHeap(&v, IID_PPV_ARGS(&views)));
	for (auto &m : memory) HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m)));
	HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, memory[0].Get(), nullptr, IID_PPV_ARGS(&list)));
	HR(list->Close());
	HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
	UINT64 number = 1;
	int wrong = 0;
	const auto middle = [](std::vector<double> x) { std::sort(x.begin(), x.end()); return x.empty() ? 0 : x[x.size() / 2]; };
	double early = 6, late = 20, inPresent = 0;     // ms of the game's work on the processor, and spent in Present
	int copies = 0;                                    // the card's work
	ComPtr<ID3D12Resource> big[2];
	std::vector<ComPtr<ID3D12GraphicsCommandList>> parts;
	std::vector<ComPtr<ID3D12CommandAllocator>> partMemory;
	const auto play = [&](bool on, int pictures) {
		for (int k = 0; k < pictures; ++k, ++number) {
			for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&m);
			while (number > 3 && fence->GetCompletedValue() < number - 3) Sleep(0);
			for (const double until = now() + early; now() < until;) YieldProcessor();
			auto *m = memory[number % 4].Get();
			HR(m->Reset());
			HR(list->Reset(m, nullptr));
			{
				std::lock_guard lock(truthMutex);
				askedAt[number] = now();
			}
			drawing(list.Get());
			if (!parts.empty())                    // as the game: the card gets its work in eight parts while the processor makes them
				for (int i = 0; i < 8; ++i) {
					for (const double until = now() + late / 8; now() < until;) YieldProcessor();
					ID3D12CommandList *part[] = {parts[(number % 4) * 8 + i].Get()};
					queue->ExecuteCommandLists(1, part);
				}
			else for (const double until = now() + late; now() < until;) YieldProcessor();      // the game's own work after it: about 26 ms a picture
			ffxConfigureDescFrameGeneration f{};
			f.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
			f.swapChain = chain;
			f.presentCallback = compose;
			f.frameGenerationCallback = generate;
			f.frameGenerationCallbackUserContext = &context;
			f.frameGenerationEnabled = on;
			f.generationRect = {0, 0, int(W), int(H)};
			f.frameID = number;
			wrong |= int(ffxConfigure(&context, &f.header));
			ffxDispatchDescFrameGenerationPrepareCameraInfo camera{};
			camera.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_CAMERAINFO;
			camera.cameraUp[1] = camera.cameraRight[0] = camera.cameraForward[2] = 1;
			ffxDispatchDescFrameGenerationPrepare p{};
			p.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE;
			p.header.pNext = &camera.header;
			p.frameID = number;
			p.commandList = list.Get();
			p.renderSize = {w, h};
			p.motionVectorScale = {float(w), float(h)};
			p.frameTimeDelta = 26;
			p.cameraNear = FLT_MAX;
			p.cameraFar = .02f;
			p.cameraFovAngleVertical = .9f;
			p.viewSpaceToMetersFactor = 1;
			p.depth = ffxApiGetResourceDX12(depth.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
			p.motionVectors = ffxApiGetResourceDX12(motion.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
			if (on) wrong |= int(ffxDispatch(&context, &p.header));
			for (int i = 0; i < copies; ++i) list->CopyResource(big[1].Get(), big[0].Get());
			ComPtr<ID3D12Resource> picture;
			HR(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&picture)));
			const auto view = views->GetCPUDescriptorHandleForHeapStart();
			device->CreateRenderTargetView(picture.Get(), nullptr, view);
			auto b = transition(picture.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
			list->ResourceBarrier(1, &b);
			const float colour[] = {.2f, .3f + .1f * float(number % 2), .4f, 1};
			list->ClearRenderTargetView(view, colour, 0, nullptr);
			std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
			list->ResourceBarrier(1, &b);
			HR(list->Close());
			ID3D12CommandList *one[] = {list.Get()};
			queue->ExecuteCommandLists(1, one);
			sending(list.Get());
			HR(queue->Signal(fence.Get(), number));
			const double t = now();
			HR(chain->Present(0, 0));
			inPresent += now() - t;
		}
	};
	if (GetEnvironmentVariableA("T_PACE", nullptr, 0)) {
		// a game that is quick enough for the card but waits in AMD's Present. T_PACE = ms on the processor, ms on the card, then the ways (framesRest)
		const auto rest = reinterpret_cast<void (*)(int)>(GetProcAddress(mod, "npuFsr4FramesRest"));
		char text[200]{};
		GetEnvironmentVariableA("T_PACE", text, sizeof text);
		std::vector<int> n;
		for (char *m = text; *m;) n.push_back(int(strtol(m, &m, 10))), m += *m == ',';
		big[0] = makeTexture(device, 3840, 2160, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_SOURCE);
		big[1] = makeTexture(device, 3840, 2160, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
		ownFrames(1);
		early = late = 0;
		double t = 0, one = .1;
		for (int k = 0; k < 4; ++k) {                // until the card, not the processor, decides how long a picture takes
			copies = std::max(1, int(n[1] / one + .5));
			play(false, 10);
			t = now();
			play(false, 25);
			one = (now() - t) / 25 / copies;
		}
		copies = std::max(1, int(n[1] / one + .5));
		early = 1, late = n[0] - 1;
		if (GetEnvironmentVariableA("T_PARTS", nullptr, 0)) {
			for (int i = 0; i < 32; ++i) {
				ComPtr<ID3D12CommandAllocator> m;
				ComPtr<ID3D12GraphicsCommandList> l;
				HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m)));
				HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m.Get(), nullptr, IID_PPV_ARGS(&l)));
				for (int k = 0; k < copies / 8; ++k) l->CopyResource(big[1].Get(), big[0].Get());
				HR(l->Close());
				parts.push_back(l), partMemory.push_back(m);
			}
			copies = 0;
		}
		printf("       a copy takes the card %.2f ms, %d of them a picture\n", one, copies);
		for (size_t k = 1; k < n.size(); ++k) {     // first without pictures in between
			const bool on = k > 1;
			if (on) rest(n[k]);
			play(on, 40);
			{ std::lock_guard lock(truthMutex); moments.clear(), truth.clear(), apart.clear(); }
			inPresent = 0, t = now();
			play(on, 120);
			const double took = (now() - t) / 120;
			std::lock_guard lock(truthMutex);
			std::vector<double> gaps, off;
			for (size_t i = 1; i < moments.size(); ++i) gaps.push_back(moments[i] - moments[i - 1]);
			const double usual = middle(gaps);
			for (double g : gaps) off.push_back(std::abs(g - usual));
			std::sort(off.begin(), off.end());
			printf("       %3d: %5.1f ms a real picture (%4.1f FPS real, %5.1f shown), %4.1f of them in Present; the real one %4.1f ms after the one before it, 9 of 10 within %.1f ms; shown %.1f ms after it was asked for\n", on ? n[k] : -1, took, 1000 / took, 1000 * double(moments.size()) / 120 / took, inPresent / 120, middle(apart), off.empty() ? 0 : off[off.size() * 9 / 10], middle(truth));
			fflush(stdout);
		}
		check(!wrong, "the pace");
		return;
	}
	double each[3] = {};
	for (int turn = 0; turn < 4; ++turn) {           // none, ours, AMD's, none again
		const bool on = turn == 1 || turn == 2;
		ownFrames(turn != 2);
		play(on, 30);
		{
			std::lock_guard lock(truthMutex);
			truth.clear();
			apart.clear();
			madeUp = 0;
		}
		const auto before = made();
		play(on, 90);
		std::lock_guard lock(truthMutex);
		const double is = middle(truth), said = response(1);
		static const char *names[] = {"no pictures in between", "ours in between", "AMD's in between", "none again"};
		if (turn < 3) each[turn] = said;
		// the real clock sees the call to show it, the mod when the card reaches it
		check(!wrong && std::abs(said - is) < 3 && (madeUp > 80) == on && (turn == 1) == (made() > before), "%s: %.1f ms until the game's own picture is shown, %.1f in truth (%zu pictures, %.1f after the one before it, %d made up)", names[turn], said, is, truth.size(), middle(apart), madeUp);
	}
	check(each[1] > each[0] + 6 && each[1] < each[2] + 5 && each[1] > each[2] - 12, "what pictures in between cost: %.1f ms with ours, %.1f with AMD's", each[1] - each[0], each[2] - each[0]);
	// AMD's waiting threads as they are, asleep while they wait, on the slow cores, and both; with as many workers beside
	// them as the game has. How even the pictures come must not suffer.
	const auto rest = reinterpret_cast<void (*)(int)>(GetProcAddress(mod, "npuFsr4FramesRest"));
	ownFrames(1);
	std::atomic<bool> stop{false};
	std::atomic<unsigned long long> work{0};
	std::vector<std::thread> workers;
	const bool load = GetEnvironmentVariableA("T_NOLOAD", nullptr, 0) == 0;
	for (int i = 0; load && i < 8; ++i) workers.emplace_back([&] {
		volatile double x = 1;
		while (!stop) { for (int k = 0; k < 20000; ++k) x = x * 1.0000001 + .1; ++work; }
	});
	double cores[2] = {}, uneven[2] = {}, done[2] = {};
	std::vector<int> only;                            // T_MODES=0,8,12: these (framesRest), to find out what each part does
	char modes[200]{};
	GetEnvironmentVariableA("T_MODES", modes, sizeof modes);
	for (char *m = modes; *m;) only.push_back(int(strtol(m, &m, 10))), m += *m == ',';
	if (only.empty()) only = {0, 14, 0, 14, 0, 14};
	double times[2] = {};
	for (const int mode : only) {
		const int how = mode != 0;
		rest(mode);
		++times[how];
		play(true, 25);
		{ std::lock_guard lock(truthMutex); moments.clear(); }
		const auto before = amdsThreads();
		const auto workBefore = work.load();
		const double from = now();
		play(true, 110);
		const double took = now() - from;
		const auto after = amdsThreads();
		std::vector<double> gaps, off;
		{
			std::lock_guard lock(truthMutex);
			for (size_t i = 1; i < moments.size(); ++i) gaps.push_back(moments[i] - moments[i - 1]);
		}
		const double usual = middle(gaps);
		for (double g : gaps) off.push_back(std::abs(g - usual));
		std::sort(off.begin(), off.end());
		std::string names;
		double sum = 0;
		for (const auto &[name, ms] : after) {
			const double share = 100 * (ms - (before.count(name) ? before.at(name) : 0)) / took;
			sum += share;
			if (share > 1) names += " " + name + " " + std::to_string(int(share + .5)) + " %";
		}
		const double most = off.empty() ? 0 : off[off.size() * 9 / 10], rate = double(work - workBefore) / took;
		printf("       %2d %s: %zu pictures, %.1f ms apart, half within %.1f, 9 of 10 within %.1f ms; AMD's threads %3.0f %% of a core (%s); the workers did %.1f a ms; %.1f FPS\n", mode, how ? "at rest  " : "as AMD's", gaps.size(), usual, middle(off), most, sum, names.c_str(), rate, 110000 / took);
		fflush(stdout);
		cores[how] += sum;
		uneven[how] += most;
		done[how] += rate;
	}
	for (int k = 0; k < 2; ++k) if (times[k] > 0) cores[k] /= times[k], uneven[k] /= times[k], done[k] /= times[k];
	stop = true;
	for (auto &t : workers) t.join();
	check(!wrong && cores[1] < cores[0] * .6, "AMD's threads at rest: %.0f %% of a core instead of %.0f", cores[1], cores[0]);
	check(uneven[1] < uneven[0] + 1.5, "and the pictures come as evenly: 9 of 10 within %.1f ms, were %.1f", uneven[1], uneven[0]);
	if (load) printf("       the workers do %+.1f %%\n", 100 * (done[1] / done[0] - 1));
	put(table + 8, reinterpret_cast<void *>(presentWas));
	put(table + 22, reinterpret_cast<void *>(present1Was));
}

// the corner see-through, on the swap chain's own picture: every picture is one light colour, so what is seen through is known
static void throughTest(ID3D12Device *device, ID3D12CommandQueue *queue, IDXGISwapChain1 *first)
{
	const HMODULE mod = GetModuleHandleW(L"libxess.dll");
	const auto status = reinterpret_cast<void (*)(int)>(GetProcAddress(mod, "npuFsr4Corner")), through = reinterpret_cast<void (*)(int)>(GetProcAddress(mod, "npuFsr4Through"));
	const auto realPicture = reinterpret_cast<ID3D12Resource *(*)(unsigned)>(GetProcAddress(mod, "npuFsr4RealPicture"));
	ComPtr<IDXGISwapChain3> chain;
	HR(first->QueryInterface(IID_PPV_ARGS(&chain)));
	ComPtr<ID3D12CommandAllocator> memory;
	ComPtr<ID3D12GraphicsCommandList> list;
	ComPtr<ID3D12Fence> fence;
	ComPtr<ID3D12DescriptorHeap> views;
	const D3D12_DESCRIPTOR_HEAP_DESC v{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1};
	HR(device->CreateDescriptorHeap(&v, IID_PPV_ARGS(&views)));
	HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&memory)));
	HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, memory.Get(), nullptr, IID_PPV_ARGS(&list)));
	HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
	UINT64 n = 0;
	const auto run = [&] {
		HR(list->Close());
		ID3D12CommandList *l[] = {list.Get()};
		queue->ExecuteCommandLists(1, l);
		HR(queue->Signal(fence.Get(), ++n));
		while (fence->GetCompletedValue() < n) Sleep(0);
		HR(memory->Reset());
		HR(list->Reset(memory.Get(), nullptr));
	};
	const auto present = [&] {
		for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&m);
		ComPtr<ID3D12Resource> picture;
		HR(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&picture)));
		const auto view = views->GetCPUDescriptorHandleForHeapStart();
		device->CreateRenderTargetView(picture.Get(), nullptr, view);
		auto b = transition(picture.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
		list->ResourceBarrier(1, &b);
		const float light[] = {.8f, .7f, .6f, 1};
		list->ClearRenderTargetView(view, light, 0, nullptr);
		std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
		list->ResourceBarrier(1, &b);
		run();
		HR(chain->Present(1, 0));
	};
	status(1);
	for (int quarters = 0; quarters < 4; ++quarters) {
		through(quarters);
		for (int i = 0; i < 80; ++i) present();         // the text is made anew twice a second
		const UINT i = (chain->GetCurrentBackBufferIndex() + 2) % 3;
		ID3D12Resource *picture = realPicture(i);
		if (!picture) { check(false, "our scaler does not run"); break; }
		const auto d = picture->GetDesc();
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT f;
		UINT64 bytes;
		device->GetCopyableFootprints(&d, 0, 1, 0, &f, nullptr, nullptr, &bytes);
		const auto back = makeBuffer(device, D3D12_HEAP_TYPE_READBACK, bytes);
		auto b = transition(picture, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
		list->ResourceBarrier(1, &b);
		const D3D12_TEXTURE_COPY_LOCATION to{back.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {f}}, from{picture};
		list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
		std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
		list->ResourceBarrier(1, &b);
		run();
		const unsigned char *m;
		HR(back->Map(0, nullptr, reinterpret_cast<void **>(const_cast<unsigned char **>(&m))));
		const auto at = [&](UINT x, UINT y) { return m + size_t(y) * f.Footprint.RowPitch + size_t(x) * 4; };
		const unsigned char *box = at(UINT(d.Width) - 8, 8), *outside = at(UINT(d.Width) - 8, 200);
		int most = 0;
		static const int dark[] = {16, 18, 22};
		for (int k = 0; k < 3; ++k) most = std::max(most, std::abs(int(box[k]) - int(std::lround(dark[k] + (outside[k] - dark[k]) * quarters * .25))));
		check(most <= 2, "the corner %d %% see-through: %d %d %d, the picture beside it %d %d %d", quarters * 25, box[0], box[1], box[2], outside[0], outside[1], outside[2]);
		char name[80];
		snprintf(name, sizeof name, "\\corner_through_%d.raw", quarters * 25);
		std::string cut;
		for (UINT y = 0; y < 60; ++y) cut.append(reinterpret_cast<const char *>(at(UINT(d.Width) - 480, y)), 480 * 4);
		writeFile(name + 1, cut);
		back->Unmap(0, nullptr);
	}
	status(0);
	through(0);
}

int main()
{
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	AddVectoredExceptionHandler(1, crashed);
	const int W = GetSystemMetrics(SM_CXSCREEN), H = GetSystemMetrics(SM_CYSCREEN), w = (W * 4 / 5 + 7) & ~7, h = int(double(w) * H / W + .5);
	giveWayToTheGame();
	const auto asked = [](const char *name) { return GetEnvironmentVariableA(name, nullptr, 0) != 0; };
	writeSettings(asked("T_NOSCALER") ? 0 : 2, asked("T_NOSCENE") ? 0 : 2);
	printf("Steam's overlay is %sloaded\n", !asked("T_NOSTEAM") && LoadLibraryW(L"C:\\Program Files (x86)\\Steam\\gameoverlayrenderer64.dll") ? "" : "NOT ");
	if (!asked("T_NOMOD") && !LoadLibraryW(L"libxess.dll")) { check(false, "libxess.dll cannot be loaded"); finish(); }
	Sleep(300);

	WNDCLASSW type{};
	type.lpfnWndProc = procedure;
	type.hInstance = GetModuleHandleW(nullptr);
	type.lpszClassName = L"frames_test";
	RegisterClassW(&type);
	const HWND hwnd = CreateWindowExA(0, "frames_test", "frames_test", WS_POPUP | WS_VISIBLE, 0, 0, w, h, nullptr, nullptr, type.hInstance, nullptr);
	ComPtr<ID3D12Device> device;
	ComPtr<ID3D12CommandQueue> queue;
	ComPtr<IDXGIFactory4> factory;
	const D3D12_COMMAND_QUEUE_DESC q{};
	if (GetEnvironmentVariableA("NPU_FSR4_DEBUG", nullptr, 0)) {      // what Windows itself says about the calls
		ComPtr<ID3D12Debug> debug;
		if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
	}
	HR(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
	ComPtr<ID3D12InfoQueue1> messages;
	DWORD cookie;
	if (SUCCEEDED(device.As(&messages))) messages->RegisterMessageCallback([](D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID, LPCSTR text, void *) {
		static std::atomic<int> told{0};
		if (severity <= D3D12_MESSAGE_SEVERITY_ERROR && ++told < 12) printf("       Windows: %s\n", text), fflush(stdout);
	}, D3D12_MESSAGE_CALLBACK_FLAG_NONE, nullptr, &cookie);
	HR(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)));
	HR(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
	DXGI_SWAP_CHAIN_DESC1 d{UINT(w), UINT(h), DXGI_FORMAT_R8G8B8A8_UNORM, FALSE, {1, 0}, DXGI_USAGE_RENDER_TARGET_OUTPUT, 3, DXGI_SCALING_STRETCH, DXGI_SWAP_EFFECT_FLIP_DISCARD, DXGI_ALPHA_MODE_UNSPECIFIED,
		DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
	ComPtr<IDXGISwapChain1> first;
	HR(factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &d, nullptr, nullptr, &first));
	check(show(first.Get(), 5, 0), "the game's own swap chain shows pictures");
	void **table = *reinterpret_cast<void ***>(first.Get());
	if (!asked("T_NOMOD")) throughTest(device.Get(), queue.Get(), first.Get());
	Sleep(100);
	check(device->GetDeviceRemovedReason() == S_OK, "the card is well after it: 0x%08lx", device->GetDeviceRemovedReason());
	first.Reset();
	Sleep(100);
	check(device->GetDeviceRemovedReason() == S_OK, "and when it is gone: 0x%08lx", device->GetDeviceRemovedReason());

	const HMODULE amd = LoadLibraryW(L"amd_fidelityfx_loader_dx12.dll");
	const auto createContext = amd ? reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(amd, "ffxCreateContext")) : nullptr;
	if (!createContext) { check(false, "AMD's files from the game are missing"); finish(); }
	DXGI_SWAP_CHAIN_FULLSCREEN_DESC windowed{};
	windowed.Windowed = TRUE;
	IDXGISwapChain4 *chain = nullptr;
	ffxCreateContextDescFrameGenerationSwapChainForHwndDX12 c{};
	c.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_FOR_HWND_DX12;
	c.swapchain = &chain;
	c.hwnd = hwnd;
	c.desc = &d;
	c.fullscreenDesc = &windowed;
	c.dxgiFactory = factory.Get();
	c.gameQueue = queue.Get();
	ffxContext context = nullptr;
	const auto made = (asked("T_NOMOD") ? createContext : &ffxCreateContext)(&context, &c.header, nullptr);
	check(!made && chain, "the generator makes its own (%d)", int(made));
	if (!chain) finish();
	check(device->GetDeviceRemovedReason() == S_OK, "the card with the new one: 0x%08lx", device->GetDeviceRemovedReason());
	DXGI_SWAP_CHAIN_DESC1 seen{};
	HR(chain->GetDesc1(&seen));
	check(int(seen.Width) == w && int(seen.Height) == h, "which has the game's size, %ux%u", seen.Width, seen.Height);
	if (asked("T_NOMOD")) check(show(chain, 5, 0), "and shows pictures"), Sleep(1200), [] { for (const auto &[name, ms] : amdsThreads()) printf("       %s: %.0f ms of the last 1200\n", name.c_str(), ms); }();      // without the generator set up AMD's own chain stops this card, with or without the mod
	else responseTest(device.Get(), queue.Get(), chain, table, UINT(w), UINT(h));
	check(device->GetDeviceRemovedReason() == S_OK, "the card after its pictures: 0x%08lx", device->GetDeviceRemovedReason());
	finish();
}
