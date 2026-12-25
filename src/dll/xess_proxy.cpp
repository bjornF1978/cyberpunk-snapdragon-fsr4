// libxess.dll as the game sees it. Every call goes straight on to Intel's own file, libxess_original.dll (the list is in
// xess_exports.h), except two: the start, which is logged, and the one that draws a picture. There FSR 4 may take over.
#include "final_scaler.h"
#include "frames.h"
#include "mod.h"
#include "scene_colour.h"
#include "upscaler.h"
#include "vistas.h"
#include "xess_exports.h"
#include <algorithm>

static FARPROC intels(const char *name)
{
	static const HMODULE library = [] {
		std::wstring path = modPath(L"");                                // ...\npu-fsr4\, the file is one folder up
		path.resize(path.find_last_of(L'\\', path.size() - 2) + 1);
		return LoadLibraryW((path + L"libxess_original.dll").c_str());
	}();
	const FARPROC f = library ? GetProcAddress(library, name) : nullptr;
	if (!f) logLine("libxess_original.dll: %s is missing", name);
	return f;
}
#define INTEL(name) \
	static const auto original = reinterpret_cast<decltype(&name)>(intels(#name)); \
	if (!original) return XESS_RESULT_ERROR_CANT_LOAD_LIBRARY

extern "C" {
// What XeSS tells the game to draw in, written in the log. Answering other sizes was tried:
// the game drew 960x540 although told 960x544, so it works its size out itself, at least there.
static void toldSize(const char *call, const xess_2d_t &shown, int quality, const xess_2d_t &now, const xess_2d_t &least, const xess_2d_t &most)
{
	static std::atomic<int> told{0};
	if (told++ < 40) logLine("XeSS: %s for %ux%u, quality %d: %ux%u (it allows %ux%u to %ux%u)", call, shown.x, shown.y, quality, now.x,
		now.y, least.x, least.y, most.x, most.y);
}

xess_result_t xessGetOptimalInputResolution(xess_context_handle_t context, const xess_2d_t *output, xess_quality_settings_t quality,
	xess_2d_t *optimal, xess_2d_t *least, xess_2d_t *most)
{
	INTEL(xessGetOptimalInputResolution);
	const xess_result_t result = original(context, output, quality, optimal, least, most);
	if (result == XESS_RESULT_SUCCESS && output && optimal) {
		toldSize("the game's size", *output, int(quality), *optimal, least ? *least : xess_2d_t{}, most ? *most : xess_2d_t{});
	}
	return result;
}

xess_result_t xessGetInputResolution(xess_context_handle_t context, const xess_2d_t *output, xess_quality_settings_t quality, xess_2d_t *input)
{
	INTEL(xessGetInputResolution);
	const xess_result_t result = original(context, output, quality, input);
	if (result == XESS_RESULT_SUCCESS && output && input) {
		toldSize("the game's size (old call)", *output, int(quality), *input, xess_2d_t{}, xess_2d_t{});
	}
	return result;
}

xess_result_t xessD3D12Init(xess_context_handle_t context, const xess_d3d12_init_params_t *parameters)
{
	INTEL(xessD3D12Init);
	const xess_result_t result = original(context, parameters);
	if (parameters) logLine("XeSS: output %ux%u, quality %d -> %d", parameters->outputResolution.x, parameters->outputResolution.y,
		int(parameters->qualitySetting), int(result));
	return result;
}
xess_result_t xessD3D12Execute(xess_context_handle_t context, ID3D12GraphicsCommandList *list, const xess_d3d12_execute_params_t *parameters)
{
	INTEL(xessD3D12Execute);
	qwatch::drawing(list);
	response::drawing(list);
	return upscaler::draw(list, parameters, [&](bool forget) {
		if (!forget || !parameters) return original(context, list, parameters);
		auto p = *parameters;
		p.resetHistory = 1;
		return original(context, list, &p);
	});
}
// for the tests
__declspec(dllexport) int npuFsr4State() { return upscaler::testState(); }
__declspec(dllexport) int npuFsr4Network() { return upscaler::testNetwork(); }
__declspec(dllexport) double npuFsr4Milliseconds() { return upscaler::npuMilliseconds; }     // the NPU's and the card's part of FSR 4
__declspec(dllexport) double npuFsr4CardMilliseconds() { return upscaler::gpuMilliseconds; }
__declspec(dllexport) int npuFsr4Problem() { return int(upscaler::status().problem); }
__declspec(dllexport) ID3D12Resource *npuFsr4RealPicture(unsigned i) { return scaler.realPicture(i); }
__declspec(dllexport) void npuFsr4Corner(int which) { if (testMode()) settings::corner = which; }
__declspec(dllexport) void npuFsr4Through(int quarters) { if (testMode()) settings::cornerThrough = quarters; }
__declspec(dllexport) int npuFsr4Load(int part) { return part == 0 ? int(usage::cpu) : part == 1 ? int(usage::gpu) : part == 2 ? int(usage::npu) : usage::others(); }
__declspec(dllexport) void npuFsr4SetLoads(int cpu, int gpu, int npu) { if (testMode()) usage::cpu = cpu, usage::gpu = gpu, usage::npu = npu; }
__declspec(dllexport) void npuFsr4SetProblem(int problem, int seconds) { if (testMode()) upscaler::testProblem = problem,
	upscaler::triedAgainAt = seconds ? GetTickCount64() + seconds * 1000ull : 0; }
__declspec(dllexport) void npuFsr4Faces(int level) { if (testMode()) settings::faces = level; }
__declspec(dllexport) void npuFsr4FaceDistance(int level) { if (testMode()) settings::faceDistance = level; }
__declspec(dllexport) void npuFsr4Eyes(int on) { if (testMode()) settings::eyes = on != 0; }
__declspec(dllexport) float npuFsr4FaceMilliseconds() { return faces.milliseconds(); }
__declspec(dllexport) void npuFsr4SharpFaces(int on) { if (testMode()) settings::sharpFaces = on != 0; }
__declspec(dllexport) void npuFsr4EveryOther(int on) { if (testMode()) settings::everyOther = on != 0; }
__declspec(dllexport) void npuFsr4FaceCount(int count) { if (testMode()) settings::faceCount = count; }
__declspec(dllexport) int npuFsr4FaceNumbers(float *numbers) { return faces.numbers(numbers); }
__declspec(dllexport) void npuFsr4People(int choice, ID3D12Resource *mask) { if (testMode()) { settings::people = choice; upscaler::testPeople = mask; } }
__declspec(dllexport) void npuFsr4SceneColour(int level) { if (testMode()) settings::sceneColour = level; }
__declspec(dllexport) void npuFsr4Vistas(int level, int hues) { if (testMode()) { settings::vistas = level; settings::vistasHues = hues != 0; } }
__declspec(dllexport) void npuFsr4VistasStays(int on) { if (testMode()) vistas.stays = on != 0; }
__declspec(dllexport) long long npuFsr4VistasMade() { return vistas.made(); }
__declspec(dllexport) void npuFsr4NoDelay(int on) { if (testMode()) settings::noDelay = on != 0; }
__declspec(dllexport) void npuFsr4ShortQueue(int on) { if (testMode()) settings::shortQueue = on != 0; }
__declspec(dllexport) void npuFsr4Begin() { if (testMode()) shortQueue::begin(); }
__declspec(dllexport) void npuFsr4Between() { if (testMode()) response::between(true, 1); }
__declspec(dllexport) void npuFsr4FramesRest(int how) { if (testMode()) frames::rest(how); }
__declspec(dllexport) float npuFsr4CardWaits() { return testMode() && qwatch::cardWaitsAt ? float(qwatch::cardWaits) : -1; }
__declspec(dllexport) void npuFsr4OwnFrames(int on) { if (testMode()) settings::ownFrames = on != 0; }
__declspec(dllexport) unsigned long long npuFsr4FramesMade() { return frames::made; }
__declspec(dllexport) void npuFsr4Drawing(ID3D12GraphicsCommandList *list) { if (testMode()) response::drawing(list); }
// without FSR 4 the sends are not watched
__declspec(dllexport) void npuFsr4Sending(ID3D12CommandList *list) { if (testMode()) response::sending(1, &list); }
__declspec(dllexport) float npuFsr4Response(int part) { const auto p = response::parts(); return part ? p.picture : p.hand; }
__declspec(dllexport) void npuFsr4Menu(int key, const float *ema, double fps, float late) { if (testMode()) overlay::testMenu(key, ema, fps, late); }
__declspec(dllexport) int npuFsr4MenuRow() { return overlay::testMenuRow(); }
__declspec(dllexport) int npuFsr4MenuPicture(const wchar_t *file) { return testMode() && overlay::testMenuPicture(file); }
__declspec(dllexport) void npuFsr4Photo() { if (testMode()) upscaler::takePhoto(); }
__declspec(dllexport) void npuFsr4Mouse(int across)
{
	RAWINPUT r{};
	r.header.dwType = RIM_TYPEMOUSE;
	r.data.mouse.lLastX = across;
	if (testMode()) qwatch::mouse(r);
}
__declspec(dllexport) int npuFsr4Record() { return testMode() && upscaler::record(); }
}

BOOL APIENTRY DllMain(HMODULE self, DWORD reason, LPVOID)
{
	if (reason != DLL_PROCESS_ATTACH) return TRUE;
	DisableThreadLibraryCalls(self);
	logLine("---- npu-fsr4 %s, process %lu", kVersion, GetCurrentProcessId());
	settings::load();
	if (!testMode()) resolution::install();
	frames::hook(GetModuleHandleW(nullptr));
	window::install();
	overlay::start();
	usage::start();
	return TRUE;
}
