// Runs the FSR 4 network on the NPU for the game. Waits for the graphics card's signal, runs the network straight
// from and to the shared memory, and signals back. An ARM64 program of its own, since the game itself is emulated x64.
//   npu_helper.exe <the game's process id> <run>      (started by libxess.dll, in a job that ends with the game)
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdio>
#include <string>
#include "../../third_party/onnxruntime/onnxruntime_c_api.h"
#include "../common/shared.h"
#include "face_network.h"
using Microsoft::WRL::ComPtr;

static const OrtApi *ort;

[[noreturn]] static void fail(const char *what, const char *why)
{
	printf("ERROR %s: %s\n", what, why);
	fflush(stdout);
	ExitProcess(1);
}
static void check(OrtStatus *status, const char *what) { if (status) fail(what, ort->GetErrorMessage(status)); }
static void check(HRESULT result, const char *what)
{
	char code[16];
	snprintf(code, sizeof code, "0x%08lx", result);
	if (FAILED(result)) fail(what, code);
}
#define ORT(call) check(ort->call, #call)
#define HR(call) check(call, #call)

static std::wstring folder()
{
	wchar_t path[MAX_PATH];
	GetModuleFileNameW(nullptr, path, MAX_PATH);
	std::wstring s = path;
	return s.substr(0, s.find_last_of(L'\\') + 1);
}
static std::string utf8(const std::wstring &s)
{
	std::string r(WideCharToMultiByte(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0, nullptr, nullptr), 0);
	WideCharToMultiByte(CP_UTF8, 0, s.c_str(), int(s.size()), r.data(), int(r.size()), nullptr, nullptr);
	return r;
}

static uint64_t fileStamp(const std::wstring &path)
{
	WIN32_FILE_ATTRIBUTE_DATA data{};
	if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return 0;
	if (!data.nFileSizeHigh && !data.nFileSizeLow) return 0;
	return (uint64_t(data.ftLastWriteTime.dwHighDateTime) << 32) | data.ftLastWriteTime.dwLowDateTime;
}

class Network {
public:
	Network(const std::wstring &folder, uint8_t *memory) : folder_(folder), memory_(memory)
	{
		const std::wstring runtime = folder + L"runtime\\";
		SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
		AddDllDirectory(runtime.c_str());
		HMODULE library = LoadLibraryExW((runtime + L"onnxruntime.dll").c_str(), nullptr,
			LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
		if (!library) fail("onnxruntime.dll", "not found");
		auto base = reinterpret_cast<const OrtApiBase *(ORT_API_CALL *)()>(GetProcAddress(library, "OrtGetApiBase"));
		if (!base || !(ort = base()->GetApi(ORT_API_VERSION))) fail("onnxruntime.dll", "wrong version");

		OrtThreadingOptions *tp = nullptr;
		ORT(CreateThreadingOptions(&tp));
		ORT(SetGlobalIntraOpNumThreads(tp, 1));
		ORT(SetGlobalInterOpNumThreads(tp, 1));
		ORT(SetGlobalSpinControl(tp, 0));
		ORT(CreateEnvWithGlobalThreadPools(ORT_LOGGING_LEVEL_ERROR, "fsr4", tp, &env_));
		ort->ReleaseThreadingOptions(tp);
		ORT(RegisterExecutionProviderLibrary(env_, "QNNExecutionProvider", (runtime + L"onnxruntime_providers_qnn.dll").c_str()));
		const OrtEpDevice *const *devices;
		const OrtEpDevice *npu = nullptr;
		size_t count;
		ORT(GetEpDevices(env_, &devices, &count));
		for (size_t i = 0; i < count; ++i)
			if (!strcmp(ort->EpDevice_EpName(devices[i]), "QNNExecutionProvider") &&
				ort->HardwareDevice_Type(ort->EpDevice_Device(devices[i])) == OrtHardwareDeviceType_NPU) npu = devices[i];
		if (!npu) fail("NPU", "none found");

		const std::string backend = utf8(runtime + L"QnnHtp.dll");
		const char *keys[] = {"backend_path", "htp_performance_mode", "htp_graph_finalization_optimization_mode", "vtcm_mb"};
		const char *values[] = {backend.c_str(), atWork, "3", "8"};
		ORT(CreateSessionOptions(&options_));
		ORT(SetIntraOpNumThreads(options_, 1));
		ORT(SetInterOpNumThreads(options_, 1));
		ORT(DisablePerSessionThreads(options_));
		ORT(DisableCpuMemArena(options_));
		ORT(AddSessionConfigEntry(options_, "session.intra_op.allow_spinning", "0"));
		ORT(AddSessionConfigEntry(options_, "session.inter_op.allow_spinning", "0"));
		ORT(AddSessionConfigEntry(options_, "session.disable_cpu_ep_fallback", "1"));
		ORT(SessionOptionsAppendExecutionProvider_V2(options_, env_, &npu, 1, keys, values, 4));
		ORT(CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &memoryInfo_));

		// Remove any partial EPContext cache files left behind if a previous helper was terminated mid-compile.
		const std::wstring cacheDir = folder_ + L"models\\cache\\";
		WIN32_FIND_DATAW found{};
		HANDLE search = FindFirstFileW((cacheDir + L"*.tmp.*.onnx").c_str(), &found);
		if (search != INVALID_HANDLE_VALUE) {
			do DeleteFileW((cacheDir + found.cFileName).c_str()); while (FindNextFileW(search, &found));
			FindClose(search);
		}
	}
	void load(int which)
	{
		static const wchar_t *files[shared::kNetworks] = {L"normal_1440p.onnx", L"ultra_1440p.onnx", L"normal_1080p.onnx",
			L"ultra_1080p.onnx", L"normal_2160p.onnx", L"ultra_2160p.onnx"};
		if (which < 0 || which >= shared::kNetworks) fail("network", "unknown number");
		if (session_) {
			ort->ReleaseSession(session_);
			session_ = nullptr;
			ort->ReleaseValue(input_);
			ort->ReleaseValue(output_);
			input_ = output_ = nullptr;
		}
		const int rows = which & shared::k1080p ? 1080 : which & shared::k2160p ? 2160 : 1440;     // and 16:9
		const int64_t shape[4] = {1, rows / 2, rows * 16 / 9 / 4, 32};
		const size_t bytes = size_t(shape[1] * shape[2] * shape[3]);
		ORT(CreateTensorWithDataAsOrtValue(memoryInfo_, memory_, bytes, shape, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8, &input_));
		ORT(CreateTensorWithDataAsOrtValue(memoryInfo_, memory_ + shared::kOutputOffset, bytes, shape, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8, &output_));

		const std::wstring src = folder_ + L"models\\" + files[which];
		const std::wstring cacheDir = folder_ + L"models\\cache\\";
		std::wstring stem = files[which];
		if (stem.size() > 5) stem.erase(stem.size() - 5);
		const std::wstring cached = cacheDir + stem + L"_ctx1.onnx";
		const uint64_t newest = std::max({fileStamp(src), fileStamp(folder_ + L"runtime\\QnnHtp.dll"),
			fileStamp(folder_ + L"runtime\\libQnnHtpV81Skel.so"), fileStamp(folder_ + L"runtime\\libQnnHtpV73Skel.so")});
		const uint64_t cachedStamp = fileStamp(cached);
		if (cachedStamp > 0 && cachedStamp >= newest) {
			if (OrtStatus *s = ort->CreateSession(env_, cached.c_str(), options_, &session_)) {
				printf("cache reload %ls failed (%s), rebuilding\n", files[which], ort->GetErrorMessage(s));
				fflush(stdout);
				ort->ReleaseStatus(s);
				DeleteFileW(cached.c_str());
				session_ = nullptr;
			}
		}
		if (!session_) {
			CreateDirectoryW(cacheDir.c_str(), nullptr);
			const std::wstring tmp = cached + L".tmp." + std::to_wstring(GetCurrentProcessId()) + L".onnx";
			DeleteFileW(tmp.c_str());
			OrtSessionOptions *gen = nullptr;
			if (!ort->CloneSessionOptions(options_, &gen)) {
				const std::string tmpUtf8 = utf8(tmp);
				OrtStatus *s = ort->AddSessionConfigEntry(gen, "ep.context_enable", "1");
				if (!s) s = ort->AddSessionConfigEntry(gen, "ep.context_embed_mode", "1");
				if (!s) s = ort->AddSessionConfigEntry(gen, "ep.context_file_path", tmpUtf8.c_str());
				if (!s) s = ort->CreateSession(env_, src.c_str(), gen, &session_);
				ort->ReleaseSessionOptions(gen);
				if (s) {
					printf("cache build %ls failed (%s), loading directly\n", files[which], ort->GetErrorMessage(s));
					fflush(stdout);
					ort->ReleaseStatus(s);
					DeleteFileW(tmp.c_str());
					session_ = nullptr;
				}
				else if (!MoveFileExW(tmp.c_str(), cached.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(tmp.c_str());
			}
			if (!session_) ORT(CreateSession(env_, src.c_str(), options_, &session_));
		}
		burst_ = true;
		for (int i = 0; i < 5; ++i) run();     // the first runs are slow
	}
	void setBurst(bool on)
	{
		if (burst_ == on || !session_) return;
		const char *key = "ep.dynamic.qnn_htp_performance_mode";
		const char *value = on ? atWork : "power_saver";
		if (OrtStatus *s = ort->SetEpDynamicOptions(session_, &key, &value, 1)) {
			if (!modeWarned_) {
				modeWarned_ = true;
				printf("htp mode %s ignored: %s\n", value, ort->GetErrorMessage(s));
				fflush(stdout);
			}
			ort->ReleaseStatus(s);
		}
		burst_ = on;
	}
	void run()
	{
		const char *inputs[] = {"image_in"}, *outputs[] = {"image_out"};
		ORT(Run(session_, nullptr, inputs, &input_, 1, outputs, 1, &output_));
	}
	FaceNetwork faces(uint8_t *memory, shared::Faces *faces) const { return {ort, env_, options_, folder_ + L"models\\faces\\", memory, faces}; }

private:
	std::wstring folder_;
	uint8_t *memory_;
	OrtEnv *env_ = nullptr;
	OrtSessionOptions *options_ = nullptr;
	OrtMemoryInfo *memoryInfo_ = nullptr;
	OrtSession *session_ = nullptr;
	OrtValue *input_ = nullptr, *output_ = nullptr;
	bool burst_ = true, modeWarned_ = false;
};

static void *map(const wchar_t *name)
{
	HANDLE h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
	void *p = h ? MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, 0) : nullptr;
	if (!p) fail("shared memory", "not found");
	return p;
}
static ComPtr<ID3D12Fence> openFence(ID3D12Device *device, const wchar_t *name)
{
	HANDLE h;
	ComPtr<ID3D12Fence> fence;
	HR(device->OpenSharedHandleByName(name, GENERIC_ALL, &h));
	HR(device->OpenSharedHandle(h, IID_PPV_ARGS(&fence)));
	CloseHandle(h);
	return fence;
}
static long long now()
{
	LARGE_INTEGER t;
	QueryPerformanceCounter(&t);
	return t.QuadPart;
}

int wmain(int argc, wchar_t **argv)
{
	if (argc < 3) fail("usage", "npu_helper.exe <process id> <run>");
	if (argc > 4) {
		const char *const modes[] = {"burst", "sustained_high_performance", "high_performance", "balanced"};
		atWork = modes[std::min<size_t>(wcstoul(argv[4], nullptr, 10), std::size(modes) - 1)];
		printf("the NPU at work: %s\n", atWork);
		fflush(stdout);
	}
	const shared::Names names(wcstoul(argv[1], nullptr, 10), wcstoul(argv[2], nullptr, 10));
	auto *memory = static_cast<uint8_t *>(map(names.memory));
	auto *header = static_cast<shared::Header *>(map(names.header));

	ComPtr<IDXGIFactory4> factory;
	ComPtr<IDXGIAdapter1> adapter;
	ComPtr<ID3D12Device> device;
	HR(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
	HR(factory->EnumAdapterByLuid(header->graphicsCard, IID_PPV_ARGS(&adapter)));
	HR(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
	const auto gpuFence = openFence(device.Get(), names.gpuFence), npuFence = openFence(device.Get(), names.npuFence),
		faceFence = openFence(device.Get(), names.faceFence);

	Network network(folder(), memory);
	const auto load = [&] {
		const int which = shared::loadAcquire(header->wantedNetwork);
		network.load(which);
		shared::storeRelease(header->loadedNetwork, which);
	};
	load();
	FaceNetwork faces = network.faces(static_cast<uint8_t *>(map(names.faces)), &header->faces);
	shared::storeRelease(header->ready, 1);

	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
	if (argc > 3 && wcstoul(argv[3], nullptr, 10)) {     // the fast cores are for the game; the networks were loaded with all of them
		const std::vector<ULONG> slow = shared::slowCores();
		if (!slow.empty() && SetProcessDefaultCpuSets(GetCurrentProcess(), slow.data(), ULONG(slow.size()))) {
			printf("on the %zu slow cores\n", slow.size());
			fflush(stdout);
		}
	}
	const HANDLE events[2] = {CreateEventW(nullptr, FALSE, FALSE, nullptr), CreateEventW(nullptr, FALSE, FALSE, nullptr)};
	LARGE_INTEGER frequency;
	QueryPerformanceFrequency(&frequency);
	const double toMilliseconds = 1000. / frequency.QuadPart;
	double between = 0, own = 0;
	long long anchor = now();
	bool hasAnchor = false;
	uint64_t faceAsked = 0;
	int idleTimeouts = 0;
	for (uint64_t i = 1;; ++i) {
		uint64_t doneGpu = gpuFence->GetCompletedValue();
		if (doneGpu == UINT64_MAX) ExitProcess(0);     // game closed or GPU TDR
		if (doneGpu < i) HR(gpuFence->SetEventOnCompletion(i, events[0]));
		bool ranFace = false, waitedOnGpu = false;
		while ((doneGpu = gpuFence->GetCompletedValue()) < i) {
			faces.loadIfWanted();
			if (idleTimeouts == 0 && hasAnchor && between > 12) {
				// FSR 4 for picture i arrives near anchor + between and is needed near anchor + 2 * between - cardTime.
				// Use at most half of the next picture's slack so frame-time dips and early queue->Wait calls stay on time.
				const float card = shared::loadAcquire(header->cardTime);
				const double slack = std::max(0., .5 * (between - own - (card > 0 ? card : 5.) - 4.));
				const double left = between - double(now() - anchor) * toMilliseconds + slack;
				const uint64_t faceReady = faceFence->GetCompletedValue();
				const long long began = now();
				if (faceReady != UINT64_MAX && faces.step(faceReady, left)) {
					ranFace = true;
					shared::storeRelease(header->faces.busy, shared::loadAcquire(header->faces.busy) + double(now() - began) * toMilliseconds);
					continue;
				}
			}
			const uint64_t nextFace = faces.next();
			if (faceAsked != nextFace && faceFence->GetCompletedValue() != UINT64_MAX) HR(faceFence->SetEventOnCompletion(faceAsked = nextFace, events[1]));
			const DWORD woke = WaitForMultipleObjects(2, events, FALSE, 200);
			if (woke == WAIT_OBJECT_0) waitedOnGpu = true;
			else if (woke == WAIT_TIMEOUT) {
				if (++idleTimeouts >= 2) {
					between = 0;
					hasAnchor = false;
				}
				if (idleTimeouts == 3) {
					network.setBurst(false);
					faces.setBurst(false);
				}
				if (shared::loadAcquire(header->wantedNetwork) != shared::loadAcquire(header->loadedNetwork)) {
					load();
					between = own = 0;
					hasAnchor = false;
					idleTimeouts = 0;
				}
			}
			const uint64_t npuDone = npuFence->GetCompletedValue();
			if (npuDone == UINT64_MAX || npuDone >= (1ull << 62)) ExitProcess(0);
		}
		const uint64_t npuDone = npuFence->GetCompletedValue();
		if (doneGpu == UINT64_MAX || npuDone == UINT64_MAX || npuDone >= (1ull << 62)) ExitProcess(0);
		const long long arrived = now();
		if (!hasAnchor) {
			anchor = arrived;
			hasAnchor = true;
		}
		else {
			const double dt = double(arrived - anchor) * toMilliseconds;
			if (dt > 100.) {
				between = 0;
				anchor = arrived;
			}
			else if (!ranFace || waitedOnGpu) {
				between = between > 0 ? between + .1 * (dt - between) : dt;
				anchor = arrived;
			}
			else {
				// gpuFence completed while a face piece was still running: avoid feeding that overrun back into between.
				const long long period = static_cast<long long>(between / toMilliseconds);
				anchor = std::clamp(anchor + period, arrived - period, arrived);
			}
		}
		idleTimeouts = 0;
		network.setBurst(true);
		faces.setBurst(true);
		const long long start = now();
		network.run();
		const long long end = now();
		const double rawTook = double(end - start) * toMilliseconds;
		if (rawTook > 300.) {                        // a stall, with the time, so it can be put beside the game's log
			SYSTEMTIME t;
			GetLocalTime(&t);
			printf("%02d:%02d:%02d.%03d picture %llu: FSR 4 took %.0f ms (faces %d)\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds,
			       static_cast<unsigned long long>(i), rawTook, shared::loadAcquire(header->faces.state));
			fflush(stdout);
		}
		const double took = std::min(rawTook, 20.);
		own = own > 0 ? own + .1 * (took - own) : took;
		shared::storeRelease(header->answerTime[i % shared::kHistory], end);
		shared::storeRelease(header->workTime[i % shared::kHistory], end - start);
		HR(npuFence->Signal(i));
	}
}
