// What we draw on top of the finished picture: a menu (End) and a status in the corner that can be left on. A thread of
// its own watches the keys and draws the text with GDI; Present only copies the finished block into the picture.
// Nothing at all is drawn when neither is shown, unless FSR 4 cannot use the NPU: then a line says so.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include "frames.h"
#include "faces.h"
#include "final_scaler.h"
#include "overlay_vs.h"                     // the shaders, made by build.ps1
#include "overlay_ps.h"
#include "fps_meter.h"
#include "effects.h"
#include "mod.h"

namespace overlay {

static std::atomic<uint64_t> cardFrequency{0};       // of its time stamps
static uint64_t sentFrequency = 0;

// The tests have no effects loaded: made-up figures.
static effects::Status testStatus;
static effects::CoarseParts testParts;
static effects::WaterParts testWater;
static double testFps = 0;

static effects::Status effectsStatus()
{
	if (testMode()) return testStatus;
	effects::Status s;
	if (const auto get = effects::function<effects::GetStatus>("GetStatus")) get(&s);
	return s;
}
static bool effectsInstalled()                       // loaded by RED4ext, or at least there to be loaded
{
	if (testMode() || GetModuleHandleW(effects::kFile)) return true;
	static const bool there = [] {
		wchar_t game[MAX_PATH];
		GetModuleFileNameW(nullptr, game, MAX_PATH);
		std::wstring path = game;                    // ...\bin\x64\Cyberpunk2077.exe
		for (int i = 0; i < 3; ++i) path.erase(std::min(path.find_last_of(L'\\'), path.size()));
		return GetFileAttributesW((path + L"\\red4ext\\plugins\\npu-fsr4-effects\\" + effects::kFile).c_str()) != INVALID_FILE_ATTRIBUTES;
	}();
	return there;
}
static const wchar_t *effectsNote(const effects::Status &s)     // beside what needs them
{
	return s.active ? L"" : effectsInstalled() ? L"   (graphics effects not started: RED4ext or REDGraph is missing)" : L"   (graphics effects not installed)";
}
static void sendWays()
{
	const auto apply = effects::function<effects::Apply>("Apply");
	if (!apply) return;
	apply(settings::opts, settings::halfRateOff ? 1u : 0u);
	const uint64_t frequency = cardFrequency.load(std::memory_order_relaxed);
	if (const auto set = effects::function<effects::SetGpuFrequency>("SetGpuFrequency"); set && frequency && frequency != sentFrequency) {
		set(frequency);
		sentFrequency = frequency;
	}
}
static bool captureBuffers()                         // the photo key also has the game's ambient occlusion, depth and normals saved
{
	const auto capture = effects::function<effects::Capture>("Capture");
	return capture && capture();
}
static effects::CoarseParts coarseParts()
{
	if (testMode()) return testParts;
	effects::CoarseParts p;
	if (const auto get = effects::function<effects::GetCoarseParts>("GetCoarseParts")) get(&p);
	return p;
}
static effects::WaterParts waterParts()
{
	if (testMode()) return testWater;
	effects::WaterParts p;
	if (const auto get = effects::function<effects::GetWaterParts>("GetWaterParts")) get(&p);
	return p;
}

static std::atomic<bool> menu{false};
static FpsMeter meter;
static double milliseconds()
{
	static const double perSecond = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return double(f.QuadPart); }();
	LARGE_INTEGER t;
	QueryPerformanceCounter(&t);
	return double(t.QuadPart) * 1000 / perSecond;
}
static std::atomic<int> pictureHeight{0};
bool menuOpen() { return menu; }

bool swallows(UINT message, LPARAM l)
{
	if (!menu) return false;
	switch (message) {
	case WM_KEYDOWN: case WM_CHAR: case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MOUSEWHEEL: return true;
	case WM_INPUT: break;
	default: return false;
	}
	RAWINPUT raw;
	UINT bytes = sizeof raw;
	if (GetRawInputData(reinterpret_cast<HRAWINPUT>(l), RID_INPUT, &raw, &bytes, sizeof(RAWINPUTHEADER)) == UINT(-1)) return false;
	constexpr USHORT kReleases = RI_MOUSE_LEFT_BUTTON_UP | RI_MOUSE_RIGHT_BUTTON_UP | RI_MOUSE_MIDDLE_BUTTON_UP | RI_MOUSE_BUTTON_4_UP | RI_MOUSE_BUTTON_5_UP;
	if (raw.header.dwType == RIM_TYPEKEYBOARD) return !(raw.data.keyboard.Flags & RI_KEY_BREAK);
	return raw.header.dwType == RIM_TYPEMOUSE && !(raw.data.mouse.usButtonFlags & kReleases);
}

// The block of text, drawn by our thread and copied by the game's.
static struct Block {
	std::mutex mutex;
	std::vector<uint32_t> pixels;
	UINT width = 0, height = 0, version = 0;
	bool through = false;                            // the pixels are colours times their alpha, and the alpha
	std::atomic<bool> visible{false};
} block;

enum Colour { kGreen = RGB(120, 215, 130), kYellow = RGB(240, 215, 90), kWhite = RGB(240, 242, 245), kGrey = RGB(170, 176, 186),
	kOrange = RGB(255, 170, 60), kBackground = RGB(16, 18, 22), kSelected = RGB(40, 66, 110), kTab = RGB(30, 37, 50),
	kClosed = RGB(112, 119, 132), kHeading = RGB(125, 185, 255), kHelp = RGB(205, 212, 222) };
struct Line {
	std::wstring text;
	COLORREF colour = kWhite;
	bool selected = false, gap = false;              // gap: some space above
	std::wstring right;                              // in grey at the right edge: where it runs and what it costs or gives
	COLORREF rightColour = kGrey;
	std::wstring value;                              // in the menu: the present choice, in a column of its own
	int page = 0;
};

static std::wstring text(const wchar_t *format, ...)
{
	wchar_t buffer[200];
	va_list arguments;
	va_start(arguments, format);
	_vsnwprintf_s(buffer, _TRUNCATE, format, arguments);
	va_end(arguments);
	return buffer;
}
static std::wstring pictures(std::initializer_list<Size> sizes)
{
	std::wstring s;
	for (const Size &z : sizes) s += text(L"%ls%dx%d", s.empty() ? L"" : L"  →  ", z.w, z.h);
	return s;
}
static const wchar_t *maximumName(int share)
{
	static const wchar_t *names[] = {L"the game's size", L"3/4 of the screen", L"2/3 of the screen", L"1/2 of the screen"};
	return names[std::clamp(share, 0, settings::kShares - 1)];
}
static std::wstring maximumWithSize(int share)
{
	const Size s = resolution::engineFor(share);
	return s.w ? text(L"%ls (%dx%d)", maximumName(share), s.w, s.h) : std::wstring(maximumName(share));
}

static double picturesPerSecond()
{
	return testFps > 0 ? testFps : meter.fps(milliseconds());
}

// Does the game draw its world? Its own menus run at hundreds of FPS, where a tenth of a millisecond is tens of FPS, and
// the figures of the parts are left over from before.
static bool playing() { return testFps > 0 || upscaler::status().running; }
// How many pictures are shown for each one the game draws.
static int shownForEach() { return frames::running() ? 2 : 1; }
// The FPS that milliseconds saved on the card mean now (below 0: spent), while the card is what holds the game back.
static double fpsFor(double saved) { return playing() ? fpsGained(picturesPerSecond(), shownForEach(), saved) : 0; }
static std::wstring fpsText(double saved)
{
	if (!playing()) return {};
	const double f = fpsFor(saved);
	return std::abs(f) < .05 ? std::wstring(L"0 FPS") : text(L"%ls%.1f FPS", f > 0 ? L"+" : L"\u2212", std::abs(f));
}
// Does the game's processor side hold the pictures back? Then the card waits for its work (queue_watch.cpp), and what the
// card saves is mostly waited away.
static bool processorLimits()
{
	const ULONGLONG at = qwatch::cardWaitsAt;
	return at && GetTickCount64() - at < 25000 && qwatch::cardWaits >= 1;
}

// The speed, and how near each part of the computer is to its ceiling.
static std::wstring speedLine()
{
	std::wstring s = text(L"%.0f FPS", picturesPerSecond());
	if (const auto r = response::corner(); playing() && r.picture > 0)
		s += r.hand > 0 ? text(L"    Mouse resp %.0f ms", r.hand + r.picture) : std::wstring(L"    Mouse resp \u2013");     // the mouse has not turned the camera yet
	const std::pair<const wchar_t *, int> parts[] = {{L"CPU", usage::cpu}, {L"GPU", usage::gpu}, {L"NPU", usage::npu}};
	for (const auto &[name, percent] : parts)
		if (percent >= 0) s += text(L"    %ls %d %%", name, percent);
	return s;
}

// How much of the graphics card's time our work takes, in per cent of a picture's time: it adds up with the GPU's per cent in
// the corner (clearer than FPS, which holds only while the card is what holds the game back).
static std::wstring gpuShare(const wchar_t *part, float milliseconds)
{
	const float picture = cardTime::picture;
	if (picture <= 0) return part;
	const float percent = std::min(100 * std::max(milliseconds, 0.f) / picture, 100.f);     // 0: it does nothing just now
	return percent <= 0 ? text(L"%ls  0 %%", part) : percent < .5f ? text(L"%ls  < 1 %%", part) : text(L"%ls  %.0f %%", part, percent);
}
// The NPU works beside the card, also in per cent of its time.
static std::wstring npuShare(float percent)
{
	return text(L"NPU  %.0f %%", std::clamp(percent, 0.f, 100.f));     // 0: no face to work on just now
}

// FSR 4 is on, off, loading or paused, and what the game draws with meanwhile (its own XeSS) is not named.
static std::atomic<bool> xessChosen{false};          // in the game's own settings, which is how FSR 4 is chosen
static const wchar_t *tryingAgain(const wchar_t *before)
{
	static thread_local std::wstring s;
	const ULONGLONG at = upscaler::triedAgainAt, now = GetTickCount64();
	s = std::wstring(before) + (at > now + 2000 ? text(L"Trying again in %llu s", (at - now + 999) / 1000) : std::wstring(L"Trying again..."));
	return s.c_str();
}

// What the player should know even when the status is not shown, or null. While it is tried again it stays; that it has
// given up is said for a while, and then only in the menu and the status.
static bool aboveTwoK(Size s) { return s.w > 2560 || s.h > 1440; }     // FSR 4 uses its 4K network, and the faces rest
static bool aboveFourK(Size s) { return s.w > 3840 || s.h > 2160; }    // FSR 4's networks make 4K at the most
static const wchar_t *trouble(const upscaler::Status &status)
{
	switch (status.problem) {
	case upscaler::Problem::notPossible:
		return aboveFourK(status.output) ? L"FSR 4 is off: it does not work above 4K. A smaller FSR 4 output size helps (End)." : nullptr;
	case upscaler::Problem::npuTryingAgain: return tryingAgain(L"FSR 4 is paused: the NPU does not answer. ");
	case upscaler::Problem::npuGone: return L"FSR 4 is off: it cannot use the NPU. Restart the game to use it again.";
	case upscaler::Problem::stopped: return L"FSR 4 is off: it has stopped. Restart the game to use it again.";
	default: return nullptr;
	}
}
static std::mutex sayMutex;                          // the photo's thread says things too
static std::wstring said;                            // after Page Up or Page Down, for a moment
static ULONGLONG saidUntil = 0;
void say(const std::wstring &line, ULONGLONG milliseconds)
{
	std::lock_guard lock(sayMutex);
	said = line;
	saidUntil = GetTickCount64() + milliseconds;
}
static std::wstring saidNow()
{
	std::lock_guard lock(sayMutex);
	return GetTickCount64() < saidUntil ? said : std::wstring();
}
static std::wstring notice()
{
	if (std::wstring s = saidNow(); !s.empty()) return s;
	if (settings::layersOff && settings::halfRateOff) return L"The mod's layers and half-rate are off";
	if (settings::othersOff()) return L"Only FSR 4: the rest is off";
	if (settings::layersOff) return L"The mod's layers are off";     // so that it is not forgotten
	if (settings::halfRateOff) return L"Half-rate is off";
	constexpr ULONGLONG kLong = 20000;
	static ULONGLONG shown = 0, last = 0;
	const auto status = upscaler::status();
	const ULONGLONG now = GetTickCount64(), passed = now - last;
	last = now;
	if (!upscaler::enabled || !status.running) return {};
	if (status.problem != upscaler::Problem::npuGone && status.problem != upscaler::Problem::stopped
		&& status.problem != upscaler::Problem::notPossible) shown = 0;
	else if ((shown += std::min<ULONGLONG>(passed, 1000)) > kLong) return {};
	const wchar_t *t = trouble(status);
	return t ? t : L"";
}

static const wchar_t *lookName(int look)
{
	static const wchar_t *names[shared::Faces::kLooks] = {L"off", L"full detail", L"half detail"};
	return names[std::clamp(look, 0, shared::Faces::kLooks - 1)];
}
// As they stand in the menu: off, half detail (128), full detail (160).
static int faceStep(int look) { return look == shared::Faces::kOff ? 0 : look == shared::Faces::kClearSmall ? 1 : 2; }
static int faceLook(int step) { return step <= 0 ? shared::Faces::kOff : step == 1 ? shared::Faces::kClearSmall : shared::Faces::kClear; }
static void setFaces(int look)
{
	settings::faces = look;
	if (look) settings::lastFaces = look;
}

// The rows as they stand in the menu, a group's own row first.
enum Item { kPages, kUpscaler, kMaximum, kBetween, kSharpness, kGlintFix,
	kCorner, kThrough, kPageUpItem, kPageDownItem,
	kSceneItem, kScene, kPeople, kFloors, kVistas, kVistasHues,
	kFacesItem, kFaces, kEveryOther, kCount, kDistance, kSharpFaces, kEyes,
	kWaterItem, kPools, kPoolMost, kPuddles, kRipples,
	kPerformanceItem, kOpt0, kOptLast = kOpt0 + settings::kOptEffects - 1,
	kCoarse, kCoarsePeople, kCoarseDecals, kCoarseLight, kItems };
static constexpr struct { int first, last; } kGroupRows[settings::kGroups] = {     // in settings::Group's order
	{kPerformanceItem, kCoarseLight}, {kFacesItem, kEyes}, {kSceneItem, kVistasHues}, {kWaterItem, kRipples}};
static int groupOf(int item)                         // the group a row belongs to, or -1
{
	for (int g = 0; g < settings::kGroups; ++g) if (item >= kGroupRows[g].first && item <= kGroupRows[g].last) return g;
	return -1;
}
static int groupItem(int group) { return kGroupRows[std::clamp(group, 0, settings::kGroups - 1)].first; }
static bool groupRow(int item) { return groupOf(item) >= 0 && item == groupItem(groupOf(item)); }
// The menu has three pages of one size, so that nothing moves when a group is opened or another row is chosen.
constexpr int kPageCount = 3;
static const wchar_t *const kPageNames[kPageCount] = {L"FSR 4", L"Extra effects", L"Performance tweaks"};
static int page = 0;
static int pageOf(int item) { return item < kSceneItem ? 0 : item < kPerformanceItem ? 1 : 2; }
static bool open(int item) { return groupOf(item) < 0 || groupRow(item) || settings::groupChoice(groupOf(item)) == settings::kGroupCustom; }
static const wchar_t *groupName(int group)
{
	static const wchar_t *names[] = {L"Performance tweaks", L"Improved NPC faces", L"General scene effects", L"Water puddle effects"};
	return names[std::clamp(group, 0, settings::kGroups - 1)];
}
static const wchar_t *choiceName(int group)
{
	static const wchar_t *names[] = {L"Off", L"Recommended", L"Custom", L"High"};
	const int choice = settings::groupChoice(group);
	return group == settings::kPerformance && choice == settings::kGroupMedium ? L"Medium" : names[std::clamp(choice, 0, 3)];
}
static int selected = kUpscaler;

// Page Up and Page Down: each does one of these, chosen in the menu. In settings::Key's order: the name, and the help.
static constexpr struct { const wchar_t *name, *what; } kKeyTexts[] = {
	{L"nothing", L"nothing: the key is left to the game."},
	{L"all the mod's layers on/off", L"all the mod's layers: faces, eyes, colours off and on, to compare. Not saved."},
	{L"all but FSR 4 on/off", L"all groups below FSR 4 (both other pages): off, and those that were on back."},
	{L"FSR 4 on/off", L"FSR 4: off and on, to compare. Not saved."},
	{L"Performance tweaks on/off", L"all of Performance tweaks: off, and back to the choice before."},
	{L"Improved NPC faces on/off", L"the whole group Improved NPC faces: off, and back to the choice before."},
	{L"General scene effects on/off", L"the whole group General scene effects: off, and back to the choice before."},
	{L"Water puddle effects on/off", L"the whole group Water puddle effects: off, and back to the choice before."},
	{L"lifelike skin and light on/off", L"lifelike skin and light: off, and back to the detail chosen above."},
	{L"livelier eyes on/off", L"livelier eyes: off and on."},
	{L"photo look on/off", L"photo look: off, and back to the strength chosen in the menu."},
	{L"people in dark places on/off", L"people in dark places: darker too, and back (the \"on\" chosen in the menu), to compare."},
	{L"glossier floors on/off", L"glossier floors: off and on, to compare."},
	{L"less detail on ground, walls, things on/off", L"ground, walls, things: high detail, and back (the \"on\" chosen in the menu), to compare. FPS is in the corner."},
	{L"less detail in the light on/off", L"light: high detail, and back (the \"on\" chosen in the menu), to compare."},
	{L"half rate on/off, to compare", L"half-rate: all enabled half-rate effects off and on, to compare. Not saved."},
	{L"photo", L"photo: before FSR 4, without and with the mod's layers side by side, in Pictures\\npu-fsr4. With the graphics effects also the game's AO, depth and normals."},
	{L"record 3 s before FSR 4", L"record: the game's picture before FSR 4 for the next 3 seconds, as PNG files in Pictures\\npu-fsr4. Record the screen too, to compare."},
	{L"only FPS and load on/off", L"only FPS and load in the corner: on, and back to what the corner showed before."},
};
static_assert(std::size(kKeyTexts) == settings::kKeyActions);
static const wchar_t *coarseName(int level)
{
	static const wchar_t *names[] = {L"always high detail", L"a little less detail", L"less detail", L"much less detail", L"least detail"};
	return names[std::clamp(level, 0, 4)];
}
static std::wstring keyNote(int action)              // beside a setting that a key changes
{
	return settings::pageUp == action ? L"      Page Up" : settings::pageDown == action ? L"      Page Down" : L"";
}
static void turnUpscaler()                           // not saved: the game always starts with FSR 4
{
	upscaler::enabled = !upscaler::enabled;
	logLine("FSR 4: turned %s", upscaler::enabled ? "on" : "off");
}
static void offOrBack(std::atomic<int> &setting, int &lastOn)     // to the "on" chosen in the menu
{
	if (setting) lastOn = setting;
	setting = setting ? 0 : lastOn;
	settings::save();
}
static void act(int action)
{
	switch (action) {
	case settings::kAllLayers:
		settings::layersOff = !settings::layersOff;
		logLine("layers: %s", settings::layersOff ? "all off" : "on again");
		say(settings::layersOff ? L"All the mod's layers off, to compare" : L"The mod's layers on again");
		break;
	case settings::kFacesKey:
		setFaces(settings::faces ? 0 : int(settings::lastFaces));
		settings::save();
		say(std::wstring(L"Lifelike faces: ") + lookName(settings::faces));
		break;
	case settings::kEyesKey:
		settings::eyes = !settings::eyes;
		settings::save();
		say(settings::eyes ? L"Livelier eyes: on" : L"Livelier eyes: off");
		break;
	case settings::kPhoto:
		say(captureBuffers() ? L"Photo... (and the game's AO, depth and normals)" : L"Photo...", 3000);
		upscaler::takePhoto();
		break;
	case settings::kRecord:
		say(upscaler::record() ? L"Recording the game's picture before FSR 4 for 3 seconds..." : L"Record: only while FSR 4 draws, and one recording at a time", 3000);
		break;
	case settings::kUpscalerKey:
		turnUpscaler();
		say(upscaler::enabled ? L"FSR 4 is on" : L"FSR 4 is off");
		break;
	case settings::kPeopleKey: {
		static int lastOn = 1;
		offOrBack(settings::people, lastOn);
		say(!settings::sceneColour ? L"People in dark places: Colour and contrast is off" : settings::people == 1 ? L"People in dark places: a little darker"
			: settings::people ? L"People in dark places: as in the game" : L"People in dark places: darker too");
		break;
	}
	case settings::kFloorsKey:
		settings::floors = !settings::floors;
		settings::save();
		say(settings::floors ? L"Glossier floors: on" : L"Glossier floors: off");
		break;
	case settings::kVistasKey: {
		static int lastOn = 1;
		offOrBack(settings::vistas, lastOn);
		say(settings::vistas ? L"Photo look: on" : L"Photo look: off");
		break;
	}
	case settings::kCoarseLightKey: {
		static int lastOn = 1;
		offOrBack(settings::coarseLight, lastOn);
		say(settings::coarseLight == 2 ? L"Light: less detail in more places" : settings::coarseLight ? L"Light: less detail where it does not show" : L"Light: always high detail");
		break;
	}
	case settings::kCoarseKey: {
		static int lastOn = 2;
		offOrBack(settings::coarseShading, lastOn);
		say(std::wstring(L"Ground, walls, things: ") + coarseName(settings::coarseShading));
		break;
	}
	case settings::kPerformanceKey: case settings::kFacesGroupKey: case settings::kSceneKey: case settings::kWaterKey: {
		const int g = action - settings::kPerformanceKey;
		settings::toggleGroup(g);
		if (!open(selected)) selected = groupItem(g);
		settings::save();
		if (g == settings::kPerformance) sendWays();
		say(text(L"%ls: %ls", groupName(g), choiceName(g)));
		break;
	}
	case settings::kOnlyLoadKey:
		if (settings::corner == settings::kCornerLoads) settings::corner = int(settings::cornerWas);
		else {
			settings::cornerWas = int(settings::corner);
			settings::corner = settings::kCornerLoads;
		}
		settings::save();
		break;
	case settings::kOnlyFsrKey: {
		settings::toggleOthers();
		if (!open(selected)) selected = groupItem(groupOf(selected));
		settings::save();
		sendWays();
		logLine("all but FSR 4: %s", settings::othersOff() ? "off" : "on again");
		say(settings::othersOff() ? L"Only FSR 4: all the rest is off" : L"All the rest is on again");
		break;
	}
	case settings::kHalfRateKey:
		settings::halfRateOff = !settings::halfRateOff;
		sendWays();
		logLine("half-rate: %s", settings::halfRateOff ? "paused" : "on again");
		say(settings::halfRateOff ? L"Half-rate off, to compare" : L"Half-rate on again");
		break;
	}
}

// What the selected setting does, and what its present choice means.
static std::vector<std::wstring> help()
{
	const auto pick = [](int i, std::initializer_list<const wchar_t *> l) { return std::wstring(l.begin()[std::clamp(i, 0, int(l.size()) - 1)]); };
	const int level = selected == kSharpness ? settings::sharpness & 3 : settings::sceneColour & 3;
	switch (selected) {
	case kPages:
		return {pick(page, {L"FSR 4 itself, what the corner shows, and what the keys do.",
			L"What the mod adds to the game's picture: colours, faces and water. It costs some FPS or NPU time.",
			L"Less work for the graphics card and the processor, for more FPS."}), L"Left and Right change the page. So does Tab, from any row."};
	case kPerformanceItem: case kFacesItem: case kSceneItem: case kWaterItem: {
		static const wchar_t *what[] = {
			L"Less work for the graphics card: parts of the game's picture are made every other time, and what is near you in less detail. On the right the FPS it gives now; grey: the processor holds the game back, so less of it shows.",
			L"More lifelike faces and eyes, by networks on the NPU. On the right how much of the NPU they use.",
			L"Colours and glossier floors on top of the game's own. On the right the FPS it costs, with the mod's scaling to the screen: Colour and contrast is made in the same step.",
			L"Puddles and wet streets: more puddles under the open sky, sharp reflections in them, and waves. On the right the FPS it costs. Inside, with no open ground in sight, all of it rests and costs nothing."};
		const int g = groupOf(selected);
		if (g == settings::kPerformance)
			return {what[g], pick(settings::groupChoice(g), {L"Off: the game's own quality. Your own choices are kept under Custom.",
				L"Medium: half rate, and less detail where it hardly shows.", L"Custom: your own choices, in the rows below, which can be changed now.",
				L"High: half rate, and less detail in more places: also dirt and posters. It can show."})};
		return {what[g], pick(settings::groupChoice(g), {L"Off: as the game does it. Your own choices are kept under Custom.",
			L"Recommended: the mod's choice of settings. Your own are kept under Custom.", L"Custom: your own choices, in the rows below, which can be changed now."})};
	}
	case kUpscaler:
		return {L"Makes the game's smaller picture large and sharp, on the NPU. Not saved: the game starts with it on.",
			upscaler::enabled ? L"on: sharper and steadier. The faces need it." : L"off: the picture is as without the mod. The faces wait."};
	case kMaximum: {
		const int share = settings::maxInternal;
		const Size s = resolution::engineFor(share), screen = window::screen();
		const float times = s.h > 0 ? float(screen.h) / s.h : 1;
		static const wchar_t *what[] = {L"", L"More FPS, a little softer.", L"An even step, more FPS.", L"The evenest step, the most FPS."};
		const wchar_t *about = L"FSR 4 makes the picture this large, and the mod's scaler then fills the screen. Smaller gives more FPS. Restart the game after a change.";
		if (share == settings::kOff)                 // the game's own size, and our scaler is not in it
			return {about, aboveFourK(s) ? text(L"%d x %d, as set in the game. FSR 4 does not work above 4K.", s.w, s.h)
				: aboveTwoK(s) ? text(L"%d x %d, as set in the game. Above 2K FSR 4 needs all of the NPU: faces and eyes rest.", s.w, s.h)
				: times < 1.01f ? text(L"%d x %d, as set in the game: FSR 4 fills the screen by itself.", s.w, s.h)
				: text(L"%d x %d, as set in the game. The mod's scaler is not used: the screen enlarges it.", s.w, s.h)};
		return {about, text(L"%ls: %d x %d, enlarged %.2f times by the mod's scaler. %ls", maximumName(share), s.w, s.h, times, what[std::clamp(share, 0, 3)])};
	}
	case kGlintFix:
		return {L"Keeps FSR 4's memory of earlier pictures from making points lighter than the game's.",
			pick(settings::glintFix, {L"off: as AMD made it.", L"on: the memory may not overshoot at sharp edges when the view moves.",
				L"calm: also small spots above white in the game's picture are softened. Far lamps glow less."})};
	case kSharpness:
		return {scaler.running ? L"The mod's own sharpening on the way to the screen." : L"The mod's own sharpening: only when its scaler runs.",
			pick(level, {L"off: only FSR 4's own sharpness.", L"low: a little crisper.", L"medium: crisper.", L"high: the crispest."})};
	case kBetween: {
		wchar_t text[200];
		const frames::Cost c = frames::cost();
		swprintf_s(text, settings::ownFrames ? L"this mod: much less work for the graphics card than AMD's." : L"AMD: made by AMD's own code.");
		std::wstring now = text;
		if (c.ours) swprintf_s(text, L" The mod's takes %.1f ms.", c.ours), now += text;
		if (c.amds) swprintf_s(text, L" AMD's takes %.1f ms.", c.amds), now += text;
		return {L"With the game's own FSR frame generation on, every other picture is made from the two around it. This is who makes it; AMD still decides when it is shown.", now};
	}
	case kScene:
		return {L"Deeper blacks, more contrast and truer colours, part by part of the picture. Made in the same step as the mod's scaling to the screen, so the FPS on the right is for both.",
			pick(level, {L"off: the game's own colours.", L"low: a light touch.", L"medium: clearly deeper blacks.", L"high: the deepest blacks."})};
	case kPeople:
		return {L"Colour and contrast makes dark places darker. This is what it does with the people in them.",
			pick(settings::people, {L"darker too: like everything round them.", L"a little darker: half way, so they fit in with the dark round them.",
				L"as in the game: people keep the light the game gave them."})};
	case kPools:
		return {L"Puddles of the mod's own on streets and squares under the open sky, never inside.",
			pick(settings::ownPools, {L"off: only the game's own puddles.", L"after rain: they come and dry up with the game's weather.", L"always: also in dry weather."})};
	case kPoolMost:
		return {L"How much of the ground the extra puddles cover.",
			pick(settings::poolMost, {L"little: here and there.", L"medium: clearly wet streets.", L"a lot: most of the ground."})};
	case kPuddles:
		return {L"Sharp reflections in puddles and on wet ground, close to what ray tracing gives but far cheaper. They follow what is on the screen, so things outside it are not seen in them. Floors inside stay the game's.",
			settings::ownPuddles ? L"on: like a mirror." : L"off: the game's own reflections."};
	case kRipples:
		return {L"Small waves on the puddles outside, and rings in them when it rains.",
			settings::ownRipples ? L"on: the reflections in them move." : L"off: still water, like a mirror."};
	case kFloors:
		return {L"Floors inside that are a little smooth already get glossier, polished but worn, with softer mirror reflections in them. "
			L"Carpets and rough ground stay as they are, and so does everything outside.",
			settings::floors ? L"on: a dull shine." : L"off: the game's own floors."};
	case kVistas:
		return {L"A network on the NPU that has seen photos of real streets gives the whole picture their light and colours. Nothing gets softer. "
			L"Before Colour and contrast, which works on top of it.",
			pick(settings::vistas, {L"off: the game's own look.", L"low: half of it.", L"medium: as the network wants it.", L"high: more than that."})};
	case kVistasHues:
		return {L"What the photo look may do with the colours.",
			settings::vistasHues ? L"as in photos: also other hues, so the game's green and turquoise tint fades." : L"the game's hues: only the light, and how strong the colours are."};
	case kFaces:
		return {L"A network on the NPU gives the nearest faces lifelike skin and light.",
			pick(faceStep(settings::faces), {L"off: the game's own faces.", L"half detail: 128 x 128 pixels for each face. Lighter, a little softer.",
				L"full detail: 160 x 160 pixels for each face. Sharper skin and hair, more NPU work."})};
	case kEveryOther:
		return {L"How often a face gets a new look. With several faces, the nearest gets more turns in less-often mode.",
			settings::everyOther ? L"less often: at most every other picture total, half the NPU work." : L"often: every picture, twice the NPU work."};
	case kCount:
		return {L"How many faces at once, the nearest first. Each costs about as much NPU time as the first.", pick(settings::faceCount - 1, {L"1: only the nearest face.", L"2: the two nearest faces.", L"3: the three nearest faces."})};
	case kDistance:
		return {L"How far away a face may be and still get the network. Also for the eyes.",
			pick(settings::faceDistance, {L"near: only faces close to you.", L"medium: talking distance and a little beyond.",
				L"far: further too. Small faces gain less."})};
	case kCoarse:
		return {L"Colour and pattern of surfaces worked out once for 2, 4 or 16 pixels, by how far away they are: near, where it hardly shows. "
			L"Edges, light, signs and print stay sharp. The distances are for a game picture 720 high and grow with it. On the right what it "
			L"saves, measured now and then (below 0: it costs).",
			pick(settings::coarseShading, {L"always high detail: every pixel worked out.",
				L"a little less detail: 2x2 nearer than 3 m, 2x1 nearer than 6 m, the rest full.",
				L"less detail: 2x2 nearer than 5 m, 2x1 nearer than 10 m, the rest full.",
				L"much less detail: 2x2 nearer than 8 m, 2x1 nearer than 15 m, the rest full.",
				L"least detail: 4x4 nearer than 3 m, 2x2 nearer than 15 m, 2x1 nearer than 30 m, the rest full."})};
	case kCoarsePeople:
		return {L"People, faces, clothes and moving cars (the game draws them apart) with less detail too, or always with all of it. "
			L"Seldom gives any FPS, so Medium and High leave it alone.", pick(settings::coarsePeople, {L"always high detail: every pixel.",
				L"less detail: like the ground and walls.",
				L"less detail on cars only: moving cars like the rest, people always every pixel (they are found by the game's own mark for skin)."})};
	case kCoarseDecals:
		return {L"What the game lays on top of its ground and walls: dirt, cracks, road marks, posters and graffiti. "
			L"Only near you, as Ground, walls, things: a little softer there, for a little more FPS.",
			pick(settings::coarseDecals, {L"always high detail.", L"less detail: like the ground and walls."})};
	case kCoarseLight:
		return {L"The last step of the light, where the game adds all light on each pixel together: once for 2x2 pixels where that does not show, "
			L"that is on even surfaces and in the dark. Never on people. Works by itself too.",
			pick(settings::coarseLight, {L"always high detail: every pixel worked out.",
				L"less where it does not show: only where you should see nothing at all.", L"less in more places: also where it hardly shows."})};
	case kSharpFaces:
		return {L"A small network on the NPU that enlarges pictures sharpens the same faces: clearer eyes, brows, hair and edges. Reaches farther than the model above, whatever the range, and works without it too.",
			settings::sharpFaces ? L"on: sharper, about 4 ms more of the NPU for each new look." : L"off: as sharp as the rest of the picture."};
	case kEyes:
		return {L"Clearer, livelier eyes, matched to the skin. Light on the NPU, also without the faces.",
			settings::eyes ? L"on." : L"off: the game's own eyes."};
	case kOpt0 + 0: case kOpt0 + 1: case kOpt0 + 2: case kOpt0 + 3: case kOpt0 + 4: case kOpt0 + 5: case kOpt0 + 6: {
		static_assert(settings::kOptEffects == 7, "one case per row");
		const int e = selected - kOpt0;
		static const wchar_t *what[settings::kOptEffects] = {
			L"Indirect bounce light (GI).",
			L"Shadows from nearby lamps and headlights.",
			L"The light on the clouds. The clouds themselves are drawn every picture, with the light of the one before.",
			L"The surroundings as shiny things reflect them. They change slowly.",
			L"Water waves (FFT). Only near pools, rivers and the sea.",
			L"Ripples around things moving in water.",
			L"The game's own sharpening, after FSR 4. This one is off in every picture, not every other.",
		};
		const bool cas = e == settings::kOptCas, on = settings::opt(e);
		return {what[e], cas ? (on ? L"off: only the mod's own, chosen under FSR 4." : L"on: as the game does it.")
			: on ? L"every other: made in every other picture, and kept for the one after." : L"every picture: as the game does it."};
	}
	case kPageUpItem: case kPageDownItem:
		return {L"What the key does in the game, also with the menu closed.", kKeyTexts[selected == kPageUpItem ? settings::pageUp : settings::pageDown].what};
	case kThrough:
		return {L"How much of the game is seen through the box in the corner. The text stays as it is, with a dark edge around the letters. This menu is not changed.", L""};
	default:
		return {L"Lines in the corner: the picture sizes, FPS, how busy CPU, GPU and NPU are, and the chip's heat.",
			pick(settings::corner, {L"no: hidden. Problems are still shown.",
				L"only FPS and load: one line with FPS, CPU, GPU and NPU. The NPU's load is all of it, other programs too.", L"yes: shown.",
				L"yes + FPS: also what each group gives (+) or costs (\u2212) while you play.", L"yes + FPS of each part: also the parts of the groups."})};
	}
}

static std::vector<Line> gainLines;                  // what each group and part gives or costs, for the corner; bold ones are groups (gap)
static std::wstring menuTitle, menuNote, menuAlert;  // the selected row and what stands beside it, for the help; and what is off for now
static std::vector<Line> menuLines()
{
	gainLines.clear();
	static const wchar_t *levels[] = {L"off", L"low", L"medium", L"high"};
	static const wchar_t *indent = L"      ";
	const auto status = upscaler::status();
	const bool restart = resolution::restartNeeded();
	std::vector<Line> lines;
	int on = 0;                                      // the page the rows go to
	menuTitle = kPageNames[page];
	menuNote.clear();
	menuAlert = settings::othersOff() ? L"Only FSR 4: the groups on the other pages are off." + keyNote(settings::kOnlyFsrKey)
		: settings::layersOff ? L"All the mod's layers are off for now, to compare." + keyNote(settings::kAllLayers)
		: settings::halfRateOff ? L"Half rate is off for now, to compare." + keyNote(settings::kHalfRateKey)
		: std::wstring();
	// The right column holds what a part costs, in per cent of the card's or the NPU's time, beside the heading when the whole
	// group shares it and beside a setting when it has a cost of its own. 0 %: it does nothing just now.
	const auto heading = [&](const wchar_t *name, const std::wstring &cost = L"") { lines.push_back({name, kHeading, false, true, cost, kGrey, L"", on}); };
	const auto info = [&](const std::wstring &t, COLORREF colour = kGrey) { lines.push_back({indent + t, colour, false, false, L"", kGrey, L"", on}); };
	std::wstring where;                              // the right column of the next item
	COLORREF whereColour = kGrey;
	bool worth = false;                              // where holds FPS worth showing in the corner
	std::wstring figure;                             // and only the FPS, without a note after them: they stand in a column there
	const auto recommended = [](int which) {         // has it the value we recommend? Performance recommends none
		const void *setting = nullptr;
		switch (which) {
		case kScene: setting = &settings::sceneColour; break;
		case kPeople: setting = &settings::people; break;
		case kFloors: setting = &settings::floors; break;
		case kVistas: setting = &settings::vistas; break;
		case kVistasHues: setting = &settings::vistasHues; break;
		case kFaces: setting = &settings::faces; break;
		case kEveryOther: setting = &settings::everyOther; break;
		case kCount: setting = &settings::faceCount; break;
		case kDistance: setting = &settings::faceDistance; break;
		case kSharpFaces: setting = &settings::sharpFaces; break;
		case kEyes: setting = &settings::eyes; break;
		case kPuddles: setting = &settings::ownPuddles; break;
		case kPools: setting = &settings::ownPools; break;
		case kPoolMost: setting = &settings::poolMost; break;
		case kRipples: setting = &settings::ownRipples; break;
		}
		return setting && settings::isRecommended(setting);
	};
	const auto item = [&](Item which, const wchar_t *name, const wchar_t *value, const std::wstring &note, COLORREF colour = kWhite) {
		const bool closed = !open(which);              // of a group that is not Custom: seen, but not to be changed
		lines.push_back({std::wstring(indent) + name, closed ? COLORREF(kClosed) : colour, selected == which, false, where, whereColour,
			(closed ? std::wstring(L"  ") + value : text(L"‹ %ls%ls ›", value, recommended(which) ? L" rec." : L"")) + note, on});
		if (selected == which) menuTitle = std::wstring(name) + L":  " + value, menuNote = note;
		if (worth) gainLines.push_back({std::wstring(L"   ") + name, whereColour, false, false, figure, whereColour});
		worth = false;
		where.clear();
		whereColour = kGrey;
	};
	const bool waits = processorLimits();
	const auto gives = [&](double saved) {           // ms saved on the card, below 0 spent
		where = figure = fpsText(saved);
		worth = std::abs(fpsFor(saved)) >= .05;
		whereColour = waits || std::abs(fpsFor(saved)) < .05 ? kGrey : saved > 0 ? kGreen : kYellow;
	};
	const auto could = [&](double saved) { if (fpsFor(saved) >= .05) where = L"(" + fpsText(saved) + L")"; };     // what it would give
	const auto group = [&](Item which, const std::wstring &note = L"", bool restart = false) {     // its own row, a heading that can be changed
		const int g = groupOf(which);
		const std::wstring beside = (settings::groupChanged(g) ? L"   (one part changed by a key)" : L"") + note + keyNote(settings::groupKey(g));
		lines.push_back({groupName(g), restart ? COLORREF(kOrange) : COLORREF(kHeading), selected == which, true, where, whereColour,
			text(L"‹ %ls ›", choiceName(g)) + beside, on});
		if (selected == which) menuTitle = std::wstring(groupName(g)) + L":  " + choiceName(g), menuNote = beside;
		if (worth) gainLines.push_back({groupName(g), whereColour, false, true, figure, whereColour});
		worth = false;
		where.clear();
		whereColour = kGrey;
	};
	const bool fsr4Runs = status.running && status.fsr4;
	const float picture = cardTime::picture;

	heading(L"FSR 4",
		fsr4Runs ? npuShare(picture > 0 ? float(upscaler::npuMilliseconds.load()) / picture * 100 : 0) + L"    " + gpuShare(L"GPU",
		upscaler::gpuMilliseconds) : L"");
	const auto sizes = [&] { return scaler.running ? pictures({status.input, status.output, scaler.screen}) : pictures({status.input, status.output}); };
	if (status.running) info(text(L"The game  %ls  (%ls)", sizes().c_str(), !status.fsr4 ? L"without FSR 4" : scaler.running ? L"FSR 4, then the mod's scaler" : L"FSR 4"));
	else info(!upscaler::enabled ? L"FSR 4 is off." : xessChosen ? L"FSR 4 overrides XeSS. It starts when a save is loaded."
		: L"FSR 4 overrides XeSS: choose XeSS in the game's settings to use it.");
	const bool alarm = trouble(status) != nullptr;
	static const wchar_t *problems[] = {L"", L"   (loading...)", L"   (not with these sizes)",
		L"", L"   CANNOT USE THE NPU, RESTART THE GAME", L"   STOPPED, RESTART THE GAME"};
	const bool tooBig = status.problem == upscaler::Problem::notPossible && aboveFourK(status.output);
	const wchar_t *upscalerNote = tooBig ? L"   DOES NOT WORK ABOVE 4K"
		: status.problem == upscaler::Problem::npuTryingAgain ? tryingAgain(L"   PAUSED: THE NPU DOES NOT ANSWER. ")
		: upscaler::bigNetwork() ? L"   (4K network: faces and eyes rest)" : problems[int(status.problem)];
	item(kUpscaler, L"FSR 4", upscaler::enabled ? L"on" : L"off", upscalerNote + keyNote(settings::kUpscalerKey),
		alarm ? kOrange : upscaler::enabled ? kWhite : kGrey);
	const bool offTooBig = settings::maxInternal == settings::kOff && aboveFourK(resolution::engineFor(settings::kOff));
	if (resolution::installed() || testMode()) item(kMaximum, L"FSR 4 output size", maximumWithSize(settings::maxInternal).c_str(),
		restart ? L"   RESTART THE GAME" : offTooBig ? L"   (not supported above 4K)" : L"", restart || offTooBig ? kOrange : kWhite);
	else item(kMaximum, L"FSR 4 output size", L"-", L"   (not for this version of the game)");
	item(kBetween, L"Frame generation", settings::ownFrames ? L"this mod (faster)" : L"AMD",
		frames::running() ? L"" : L"   (off in the game's settings)");
	item(kSharpness, L"Sharpness", levels[settings::sharpness & 3], scaler.running ? L"" : L"   (only with the mod's scaler)");
	static const wchar_t *glintNames[] = {L"off", L"on", L"calm"};
	item(kGlintFix, L"Glint fix", glintNames[std::clamp(int(settings::glintFix), 0, 2)], L"");

	heading(L"MENU AND KEYS");
	static const wchar_t *cornerNames[settings::kCorners] = {L"no", L"only FPS and load", L"yes", L"yes + FPS", L"yes + FPS of each part"};
	item(kCorner, L"Show status in the corner", cornerNames[settings::corner], L"");
	static const wchar_t *throughNames[] = {L"off", L"25 %", L"50 %", L"75 %"};
	item(kThrough, L"Corner transparency", throughNames[std::clamp(int(settings::cornerThrough), 0, 3)], L"");
	item(kPageUpItem, L"Page Up", kKeyTexts[settings::pageUp].name, L"");
	item(kPageDownItem, L"Page Down", kKeyTexts[settings::pageDown].name, L"");

	on = 2;
	const effects::Status fx = effectsStatus();
	// what every part saves on the card, in ms of a picture, shown as FPS. Half-rate saves what the effect still costs
	// on average (it runs in half of the pictures), less what is left of it in the pictures it skips.
	// The water's two steps run beside the game's other work: only about a quarter of their time is in the picture's.
	const auto lands = [](int e) { return e == settings::kOptWater || e == settings::kOptRipples ? .25 : 1.; };
	const auto works = [&](int e) { return !fx.active || !settings::opt(e) || ((fx.ready >> e) & 1u); };     // chosen, and refused by REDGraph?
	if (fx.active && fx.cost[settings::kOptCas] > .005f && !settings::opt(settings::kOptCas))
		settings::casCost = int(fx.cost[settings::kOptCas] * 1000);     // only seen while the game does it
	const bool halves = fx.active && !fx.paused && !settings::halfRateOff;
	const auto saves = [&](int e) {                  // below 0: not known
		if (!settings::opt(e) || !halves || !works(e)) return 0.;
		if (e == settings::kOptCas) return settings::casCost ? settings::casCost / 1000. : -1.;
		return std::max(0.f, fx.cost[e] - settings::kOpt[e].rest) * lands(e);
	};
	const auto wouldSave = [&](int e) {
		if (!fx.active) return 0.;
		if (e == settings::kOptCas) return settings::casCost / 1000.;
		return std::max(0.f, fx.cost[e] - settings::kOpt[e].rest) / 2 * lands(e);
	};
	const bool coarse = settings::coarseShading || settings::coarseLight;
	const effects::CoarseParts parts = coarseParts();      // the light and the decals stand on rows of their own
	const double lightSaves = settings::coarseLight && parts.light != 0 ? parts.light - parts.lightMap : 0,
		decalsSave = settings::coarseDecals ? parts.decals : 0;
	double saved = 0;
	for (int e = 0; e < settings::kOptEffects; ++e) saved += std::max(0., saves(e));
	const bool measured = fx.coarseMeasured >= 1, nearCoarse = settings::coarseShading != 0 && fx.coarse;
	if (fx.active && settings::groupChoice(settings::kPerformance) != settings::kGroupOff) {
		gives(saved + (fx.coarse && coarse && measured ? double(fx.coarseSaves) : 0));
		if (!playing()) where = L"FPS shown in play";
		else if (waits) where += L"   CPU limits now";
	}
	group(kPerformanceItem, effectsNote(fx));
	info(L"Game effects at half rate");
	for (int e = 0; e < settings::kOptEffects; ++e) {
		const bool cas = e == settings::kOptCas, half = settings::opt(e), good = works(e);
		std::wstring value = cas ? (half ? L"off" : L"on") : half ? L"every other" : L"every picture";
		if (!half || !halves) could(wouldSave(e));
		else if (fx.active && good) {
			if (const double ms = saves(e); ms < 0) where = L"not measured";
			else gives(ms);
		}
		item(Item(kOpt0 + e), settings::kOpt[e].label, value.c_str(), !good ? L"   (not possible: REDGraph refused it)" : e == 0 ? keyNote(settings::kHalfRateKey) : L"",
			good ? (half ? kWhite : kGrey) : kOrange);
	}

	info(std::wstring(L"Less detail near you") + (fx.active && !fx.coarse ? L"   (not possible on this graphics card)" : L""));
	if (fx.active && nearCoarse) {                  // from the effects' own comparison: all of it but the rows below
		if (!measured) where = L"measuring ...";
		else gives(fx.coarseSaves - lightSaves - decalsSave);
	}
	item(kCoarse, L"Ground, walls, things", coarseName(settings::coarseShading), keyNote(settings::kCoarseKey),
		settings::coarseShading ? kWhite : kGrey);
	static const wchar_t *coarseWho[] = {L"always high detail", L"less detail", L"less detail on cars only"};
	item(kCoarsePeople, L"People and cars", coarseWho[std::clamp(int(settings::coarsePeople), 0, 2)], L"", settings::coarseShading ? kWhite : kGrey);
	static const wchar_t *lightNames[] = {L"always high detail", L"less where it does not show", L"less in more places"};
	if (fx.active && nearCoarse && settings::coarseDecals) {
		if (!measured) where = L"measuring ...";
		else gives(decalsSave);
	}
	item(kCoarseDecals, L"Dirt and posters", settings::coarseDecals ? L"less detail" : L"always high detail",
		settings::coarseDecals && !nearCoarse ? L"   (only with less detail on the ground)" : L"", nearCoarse && settings::coarseDecals ? kWhite : kGrey);
	if (fx.active && settings::coarseLight) {
		if (!measured || parts.light == 0) where = L"measuring ...";
		else gives(lightSaves);
	}
	item(kCoarseLight, L"Light", lightNames[std::clamp(int(settings::coarseLight), 0, 2)], keyNote(settings::kCoarseLightKey),
		settings::coarseLight ? kWhite : kGrey);

	on = 1;
	static const wchar_t *faceNotes[] = {L"", L"   (getting ready)", L"   (only with FSR 4)", L"   (not possible on this computer)",
		L"   (not for HDR pictures)", L"   (rests: FSR 4 needs all of the NPU above 2K)", L"   (network files not installed)"};
	const effects::WaterParts water = waterParts();
	const double floorCost = fx.active && settings::floors ? double(water.floors) : 0;
	const double scalerCost = settings::sceneColour ? double(costs::finalScaler) * shownForEach() : 0;     // it works on every picture shown
	if (settings::groupChoice(settings::kScene) != settings::kGroupOff) gives(-(scalerCost + floorCost));
	group(kSceneItem);
	if (settings::sceneColour) gives(-scalerCost);
	item(kScene, L"Colour and contrast", levels[settings::sceneColour & 3], scaler.noSceneColour ? L"   (not for HDR pictures)" : L"");
	static const wchar_t *peopleNames[] = {L"darker too", L"a little darker", L"as in the game"};
	item(kPeople, L"People in dark places", peopleNames[std::clamp(int(settings::people), 0, 2)],
		std::wstring(!fx.active ? effectsNote(fx) : !settings::sceneColour ? L"   (Colour and contrast is off)" : L"") + keyNote(settings::kPeopleKey),
		settings::sceneColour && settings::people ? kWhite : kGrey);
	if (fx.active && settings::floors) gives(-floorCost);
	item(kFloors, L"Glossier floors inside", settings::floors ? L"on" : L"off", std::wstring(effectsNote(fx)) + keyNote(settings::kFloorsKey),
		settings::floors ? kWhite : kGrey);
	if (settings::vistas && fsr4Runs) where = npuShare(costs::vistasNpu);
	item(kVistas, L"Photo look", levels[settings::vistas & 3],
		std::wstring(faceNotes[int(faces.vistasNote())]) + keyNote(settings::kVistasKey), settings::vistas ? kWhite : kGrey);
	item(kVistasHues, L"Photo look colours", settings::vistasHues ? L"as in photos" : L"the game's hues", L"", settings::vistas ? kWhite : kGrey);

	static const wchar_t *models[] = {L"off", L"half detail (light)", L"full detail (medium)"};
	static const wchar_t *counts[] = {L"1 (light)", L"2 (medium)", L"3 (heavy)"};
	static const wchar_t *ranges[] = {L"near (light)", L"medium", L"far (heavy)"};
	const bool any = settings::faces || settings::eyes || settings::sharpFaces;
	if (any && fsr4Runs) where = npuShare(costs::facesNpu);     // the faces and the eyes together
	group(kFacesItem);
	item(kFaces, L"Lifelike skin and light", models[faceStep(settings::faces)], std::wstring(faceNotes[int(faces.note())]) + keyNote(settings::kFacesKey));
	item(kEveryOther, L"Update rate", settings::everyOther ? L"less often (light)" : L"often (heavy)", L"");
	item(kCount, L"Number of faces", counts[std::clamp(int(settings::faceCount), 1, 3) - 1], any ? L"" : L"   (for the faces and the eyes)");
	item(kDistance, L"How far away", ranges[std::clamp(int(settings::faceDistance), 0, 2)], any ? L"" : L"   (for the faces and the eyes)");
	item(kSharpFaces, L"Sharper faces", settings::sharpFaces ? L"on (medium)" : L"off", settings::sharpFaces ? faceNotes[int(faces.sharpNote())] : L"");
	item(kEyes, L"Livelier eyes", settings::eyes ? L"on (light)" : L"off",
		std::wstring(settings::eyes && !settings::faces ? faceNotes[int(faces.note())] : L"") + keyNote(settings::kEyesKey));
	const auto load = faces.load();
	static const wchar_t *loads[] = {L"low", L"OK", L"high", L"too high"};
	static const COLORREF loadColours[] = {kGreen, kWhite, kYellow, kOrange};
	const std::wstring fewer = text(L"only %d faces at once for now", faces.allowed());
	const wchar_t *helps[] = {L"room for more", L"a good balance", settings::faceCount > faces.allowed() ? fewer.c_str() : L"new looks less often than chosen",
		L"FSR 4 is delayed: lighter settings help"};
	info(any ? text(L"NPU load: %ls   %ls", loads[int(load)], helps[int(load)]) : std::wstring(L"NPU load: none"), any ? loadColours[int(load)] : COLORREF(kClosed));

	if (fx.active && (settings::ownPuddles || settings::ownPools)) gives(-water.puddles);
	group(kWaterItem, effectsNote(fx));
	static const wchar_t *poolNames[] = {L"off", L"after rain", L"always"}, *amounts[] = {L"little", L"medium", L"a lot"};
	item(kPools, L"Extra water puddles", poolNames[std::clamp(int(settings::ownPools), 0, 2)], L"", settings::ownPools ? kWhite : kGrey);
	item(kPoolMost, L"Amount of extra water", amounts[std::clamp(int(settings::poolMost), 0, 2)], L"", settings::ownPools ? kWhite : kGrey);
	item(kPuddles, L"Fake ray tracing (reflections)", settings::ownPuddles ? L"on" : L"off", L"", settings::ownPuddles ? kWhite : kGrey);
	item(kRipples, L"Waves on the puddles", settings::ownRipples ? L"on" : L"off",
		settings::ownRipples && !settings::ownPuddles ? L"   (only with the reflections)" : L"", settings::ownRipples && settings::ownPuddles ? kWhite : kGrey);

	return lines;
}

static std::vector<Line> statusLines()
{
	if (settings::corner == settings::kCornerLoads) {            // nothing else, but what "no" also shows: problems and what a key did
		std::vector<Line> lines{{speedLine()}};
		if (const std::wstring s = notice(); !s.empty()) lines.push_back({s, kOrange});
		return lines;
	}
	const auto status = upscaler::status();
	const wchar_t *name = status.fsr4 ? L"FSR 4   " : !upscaler::enabled ? L"FSR 4 is off   "
		: status.problem == upscaler::Problem::gettingReady ? L"FSR 4 is loading...   "
		: status.problem == upscaler::Problem::npuTryingAgain ? L"FSR 4 is paused   " : L"FSR 4 is not used now   ";
	std::vector<Line> lines;
	if (status.running)
		lines.push_back({name + (scaler.running ? pictures({status.input, status.output, scaler.screen}) : pictures({status.input, status.output}))});
	else
		lines.push_back({std::wstring(upscaler::enabled ? L"FSR 4 waits for the game   " : L"FSR 4 is off   ")
			+ (scaler.running ? pictures({scaler.game, scaler.screen}) : pictures({scaler.game}))});
	lines.push_back({speedLine()});
	if (settings::corner >= settings::kCornerGroups && playing()) {     // also while playing, when the menu is closed
		menuLines();
		for (const Line &l : gainLines)
			if (l.gap || settings::corner == settings::kCornerParts) {
				lines.push_back(l);
				lines.back().gap = false;
			}
		if (processorLimits()) lines.push_back({L"CPU limits now: less of this shows", kGrey});
	}
	if (const int warm = usage::hottest; warm >= 0) {     // whether Windows holds the chip back for heat; the card's own clock is not known
		const int limit = usage::heatLimit, other = usage::zoneLimit, otherTemp = usage::zoneTemp;
		const bool chipHeld = limit < 100 || usage::heatReasons;
		const bool otherHeld = other < 100 || usage::zoneReasons;
		std::wstring s = limit < 100 ? text(L"Chip  %d °C, held back to %d %%", warm, limit)
			: chipHeld ? text(L"Chip  %d °C, held back for heat", warm)
			: other < 100 && otherTemp >= 0 ? text(L"Chip  %d °C, no chip limit (%d °C zone at %d %%)", warm, otherTemp, other)
			: otherHeld && otherTemp >= 0 ? text(L"Chip  %d °C, no chip limit (%d °C zone held back)", warm, otherTemp)
			: text(L"Chip  %d °C, no heat limit", warm);
		if (const int clock = usage::cpuClock; clock >= 0) s += text(L"    CPU clock %d %%", clock);
		// the network does the same work each time: slower than its fastest means a slower NPU, or faces beside it
		if (const float now = upscaler::npuNow, best = upscaler::npuBest; now > 0 && best > 0)
			s += text(L"    NPU %.1f ms (fastest %.1f)", now, best);
		lines.push_back({s, COLORREF(chipHeld ? kOrange : other < 100 ? kYellow : kWhite)});
	}
	if (const effects::Status fx = effectsStatus(); fx.active && (fx.paused || settings::halfRateOff)) lines.push_back({L"Half-rate is off, to compare", kOrange});
	if (const wchar_t *t = trouble(status)) lines.push_back({t, kOrange});
	if (std::wstring s = saidNow(); !s.empty()) lines.push_back({s});
	else if (settings::othersOff()) lines.push_back({L"Only FSR 4: the rest is off", kOrange});
	else if (settings::layersOff) lines.push_back({L"The mod's layers are off", kOrange});
	if (resolution::restartNeeded()) lines.push_back({L"Restart the game: FSR 4 output size becomes " + maximumWithSize(settings::maxInternal), kOrange});
	return lines;
}

static void publish(const void *bits, int width, int height, bool through)
{
	{
		std::lock_guard lock(block.mutex);
		const auto *p = static_cast<const uint32_t *>(bits);
		block.pixels.assign(p, p + size_t(width) * height);
		block.width = width;
		block.height = height;
		block.through = through;
		++block.version;
	}
	block.visible = true;
}

static std::vector<std::wstring> wrapped(HDC dc, std::wstring rest, int width)
{
	std::vector<std::wstring> lines;
	while (!rest.empty()) {
		int fits = 0;
		SIZE s;
		GetTextExtentExPointW(dc, rest.c_str(), int(rest.size()), width, &fits, nullptr, &s);
		size_t cut = std::max(fits, 1);
		if (cut < rest.size())
			if (const size_t space = rest.rfind(L' ', cut); space != std::wstring::npos && space > 0) cut = space;
		lines.push_back(rest.substr(0, cut));
		rest.erase(0, cut);
		rest.erase(0, rest.find_first_not_of(L' '));
	}
	return lines;
}

// From the top: the pages, the speed, the chosen page's rows, and a box in the selected row's colour that tells about it. All
// of it has the same size whatever is shown, in letters: the page with the most rows, and the longest help, decide it.
constexpr int kPageRows = 19, kPageGaps = 3, kHelpRows = 7, kMenuWidth = 44, kValueColumn = 16;
static bool menuFits = true;                         // for the tests
static void drawMenu()
{
	const std::vector<Line> lines = menuLines();
	const int rows = pictureHeight ? int(pictureHeight) : 1080;
	const auto stepOf = [](int letter) { return letter * 3 / 2; };
	const auto heightOf = [&](int letter) { return (kPageRows + kHelpRows + 5) * stepOf(letter) + kPageGaps * (letter / 2) + 3 * letter; };
	int letter = std::max(12, rows * 15 / 1080);
	while (letter > 9 && heightOf(letter) > rows - 24) --letter;
	const int step = stepOf(letter), gap = letter / 2, border = letter, width = kMenuWidth * letter, height = heightOf(letter);

	HDC dc = CreateCompatibleDC(nullptr);
	const auto fontOf = [&](int weight) { return CreateFontW(-letter, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI"); };
	const HFONT usual = fontOf(FW_NORMAL), bold = fontOf(FW_SEMIBOLD);
	const HGDIOBJ fontBefore = SelectObject(dc, usual);
	BITMAPINFO info{};
	info.bmiHeader = {sizeof info.bmiHeader, width, -height, 1, 32, BI_RGB};
	void *bits = nullptr;
	if (HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0)) {
		const HGDIOBJ bitmapBefore = SelectObject(dc, bitmap);
		const auto fill = [&](RECT r, COLORREF colour) {
			HBRUSH brush = CreateSolidBrush(colour);
			FillRect(dc, &r, brush);
			DeleteObject(brush);
		};
		const auto widthOf = [&](const std::wstring &s) {
			SIZE z;
			GetTextExtentPoint32W(dc, s.c_str(), int(s.size()), &z);
			return int(z.cx);
		};
		const auto write = [&](int x, int y, int right, const std::wstring &s, COLORREF colour) {     // cut with dots at the right
			SetTextColor(dc, colour);
			RECT r{x, y, right, y + step};
			DrawTextW(dc, s.c_str(), int(s.size()), &r, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
		};
		fill({0, 0, width, height}, kBackground);
		SetBkMode(dc, TRANSPARENT);

		int y = border, x = border;
		SelectObject(dc, bold);
		for (int i = 0; i < kPageCount; ++i) {
			const int wide = widthOf(kPageNames[i]) + 2 * letter;
			if (i == page) fill({x, y - letter / 3, x + wide, y + step}, selected == kPages ? COLORREF(kSelected) : COLORREF(kTab));
			if (i == page) fill({x, y + step, x + wide, y + step + std::max(2, letter / 8)}, kHeading);
			write(x + letter, y, width, kPageNames[i], i == page ? kWhite : kGrey);
			x += wide + letter / 2;
		}
		SelectObject(dc, usual);
		y += step + letter / 2 + step / 4;
		write(border, y, width - border, speedLine(), kWhite);
		y += step;
		write(border, y, width - border, menuAlert, kOrange);
		y += step;

		const int top = y;
		for (const Line &l : lines) {
			if (l.page != page) continue;
			if (l.gap) y += gap;
			if (l.selected) fill({border / 2, y - letter / 5, width - border / 2, y + step - letter / 4}, kSelected);
			const int figure = l.right.empty() ? 0 : std::max(widthOf(l.right), 5 * letter), right = width - border - (figure ? figure + letter / 2 : 0);
			if (l.gap) SelectObject(dc, bold);
			write(border, y, l.value.empty() ? right : kValueColumn * letter, l.text, l.colour);
			SelectObject(dc, usual);
			if (!l.value.empty()) write(kValueColumn * letter, y, right, l.value, l.colour);
			if (figure) write(width - border - figure, y, width, l.right, l.rightColour);
			y += step;
		}
		menuFits = y <= top + kPageRows * step + kPageGaps * gap;

		y = top + kPageRows * step + kPageGaps * gap + letter / 2;
		fill({border / 2, y, width - border / 2, y + kHelpRows * step + letter / 2}, kSelected);
		y += letter / 4;
		SelectObject(dc, bold);
		write(border, y, width - border, menuTitle, kWhite);
		SelectObject(dc, usual);
		int left = kHelpRows - 1;
		const auto tell = [&](const std::wstring &s, COLORREF colour) {
			for (const std::wstring &line : wrapped(dc, s, width - 2 * border)) {
				if (left-- <= 0) { menuFits = false; return; }
				write(border, y += step, width, line, colour);
			}
		};
		const std::vector<std::wstring> about = help();
		for (size_t i = 0; i < about.size(); ++i) tell(about[i], i ? COLORREF(kWhite) : COLORREF(kHelp));
		if (const size_t at = menuNote.find_first_not_of(L' '); at != std::wstring::npos) tell(menuNote.substr(at), kYellow);
		write(border, height - border - step + letter / 4, width - border, L"Up/Down selects     Left/Right changes     Tab next page     End closes", kGrey);
		GdiFlush();
		publish(bits, width, height, false);
		SelectObject(dc, bitmapBefore);
		DeleteObject(bitmap);
	}
	SelectObject(dc, fontBefore);
	DeleteObject(usual);
	DeleteObject(bold);
	DeleteDC(dc);
}

static void drawText()
{
	const bool big = menu;
	const std::wstring message = notice();
	if (!big && !settings::corner && message.empty()) {
		block.visible = false;
		return;
	}
	if (big) return drawMenu();
	const std::vector<Line> lines = settings::corner ? statusLines() : std::vector<Line>{{message, kOrange}};
	const int rows = pictureHeight ? int(pictureHeight) : 1080, letter = std::max(12, rows * 13 / 1080);

	HDC dc = CreateCompatibleDC(nullptr);
	HFONT font = CreateFontW(-letter, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
	const HGDIOBJ fontBefore = SelectObject(dc, font);
	std::vector<SIZE> sizes;
	int width = 0;
	int column = 0, names = 0;                       // the widest text on the right; in the corner the widest name beside a figure
	for (const Line &l : lines) {
		SIZE s, r{};
		GetTextExtentPoint32W(dc, l.text.c_str(), int(l.text.size()), &s);
		if (!l.right.empty()) GetTextExtentPoint32W(dc, l.right.c_str(), int(l.right.size()), &r);
		sizes.push_back(s);
		column = std::max(column, int(r.cx));
		if (r.cx) names = std::max(names, int(s.cx));
		width = std::max(width, int(s.cx) + (r.cx ? int(r.cx) + 3 * letter : 0));
	}
	width = std::max(width, names + column + letter);
	const int border = letter / 2, step = sizes.back().cy;
	width += 2 * border;
	const int height = int(lines.size()) * step + 2 * border;

	BITMAPINFO info{};
	info.bmiHeader = {sizeof info.bmiHeader, width, -height, 1, 32, BI_RGB};
	void *bits = nullptr;
	if (HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0)) {
		const HGDIOBJ bitmapBefore = SelectObject(dc, bitmap);
		// see-through: painted twice, first white on black to learn how much of each pixel is letter
		const int through = std::clamp(int(settings::cornerThrough), 0, 3);
		std::vector<uint32_t> letters;
		for (int pass = through ? 0 : 1; pass < 2; ++pass) {
			const bool mask = !pass;
			const auto fill = [&](RECT r, COLORREF colour) {
				HBRUSH brush = CreateSolidBrush(colour);
				FillRect(dc, &r, brush);
				DeleteObject(brush);
			};
			fill({0, 0, width, height}, mask ? RGB(0, 0, 0) : COLORREF(kBackground));
			SetBkMode(dc, TRANSPARENT);
			int y = border;
			for (size_t i = 0; i < lines.size(); ++i, y += step) {
				SetTextColor(dc, mask ? RGB(255, 255, 255) : lines[i].colour);
				const bool row = !lines[i].right.empty();      // a name and its FPS: the names under each other, the figures too
				TextOutW(dc, row ? width - border - column - letter - names : width - border - sizes[i].cx, y,
					lines[i].text.c_str(), int(lines[i].text.size()));
				if (row) {
					SetTextColor(dc, mask ? RGB(255, 255, 255) : lines[i].rightColour);
					SIZE r{};
					GetTextExtentPoint32W(dc, lines[i].right.c_str(), int(lines[i].right.size()), &r);
					TextOutW(dc, width - border - int(r.cx), y, lines[i].right.c_str(), int(lines[i].right.size()));
				}
			}
			GdiFlush();
			if (mask) letters.assign(static_cast<const uint32_t *>(bits), static_cast<const uint32_t *>(bits) + size_t(width) * height);
		}
		if (through) {
			auto *p = static_cast<uint32_t *>(bits);
			const auto letterAt = [&](int x, int y) { return x < 0 || y < 0 || x >= width || y >= height ? 0u : letters[size_t(y) * width + x] >> 8 & 255; };
			for (int y = 0; y < height; ++y)
				for (int x = 0; x < width; ++x) {
					unsigned beside = 0;                 // a letter within a pixel: darker there, so that white text is seen on a white sky
					for (int k = 0; k < 9; ++k) beside = std::max(beside, letterAt(x + k % 3 - 1, y + k / 3 - 1));
					const float ink = float(letterAt(x, y)) / 255, box = std::max(1 - .25f * float(through), .8f * float(beside) / 255),
						rest = (1 - ink) * (1 - box);
					uint32_t &pixel = p[size_t(y) * width + x], to = uint32_t(std::lround(255 * (1 - rest))) << 24;
					// blue first, as in the bitmap
					const float back[] = {float(kBackground >> 16 & 255), float(kBackground >> 8 & 255), float(kBackground & 255)};
					for (int k = 0; k < 3; ++k) to |= uint32_t(std::clamp(std::lround(float(pixel >> (8 * k) & 255) - back[k] * rest), 0l, 255l)) << (8 * k);
					pixel = to;
				}
		}
		publish(bits, width, height, through != 0);
		SelectObject(dc, bitmapBefore);
		DeleteObject(bitmap);
	}
	SelectObject(dc, fontBefore);
	DeleteObject(font);
	DeleteDC(dc);
}

static void turnPage(int direction)
{
	page = (page + kPageCount + direction) % kPageCount;
	if (selected == kPages) return;
	static constexpr int first[kPageCount] = {kUpscaler, kSceneItem, kPerformanceItem};
	selected = first[page];
}

static void changeSelected(int direction)            // -1 or 1
{
	switch (selected) {
	case kPages: return turnPage(direction);
	case kPerformanceItem: case kFacesItem: case kSceneItem: case kWaterItem: {
		const int g = groupOf(selected);
		settings::stepGroup(g, direction);
		settings::save();
		if (g == settings::kPerformance) sendWays();
		return;
	}
	case kMaximum: settings::maxInternal = (settings::maxInternal + settings::kShares + direction) % settings::kShares; break;
	case kPageUpItem: settings::pageUp = (settings::pageUp + settings::kKeyActions + direction) % settings::kKeyActions; break;
	case kPageDownItem: settings::pageDown = (settings::pageDown + settings::kKeyActions + direction) % settings::kKeyActions; break;
	case kUpscaler: return turnUpscaler();
	case kGlintFix: settings::glintFix = std::clamp(settings::glintFix + direction, 0, 2); break;
	case kBetween: settings::ownFrames = !settings::ownFrames; break;
	case kSharpness: settings::sharpness = std::clamp(settings::sharpness + direction, 0, 3); break;
	case kScene: settings::sceneColour = std::clamp(settings::sceneColour + direction, 0, 3); break;
	case kPeople: settings::people = std::clamp(settings::people + direction, 0, 2); break;
	case kFloors: settings::floors = direction > 0; break;
	case kVistas: settings::vistas = std::clamp(settings::vistas + direction, 0, 3); break;
	case kVistasHues: settings::vistasHues = !settings::vistasHues; break;
	case kPools: settings::ownPools = std::clamp(settings::ownPools + direction, 0, 2); break;
	case kPoolMost: settings::poolMost = std::clamp(settings::poolMost + direction, 0, 2); break;
	case kPuddles: settings::ownPuddles = direction > 0; break;
	case kRipples: settings::ownRipples = direction > 0; break;
	case kEyes: settings::eyes = !settings::eyes; break;
	case kSharpFaces: settings::sharpFaces = !settings::sharpFaces; break;
	case kCoarse: settings::coarseShading = std::clamp(settings::coarseShading + direction, 0, 4); break;
	case kCoarsePeople: settings::coarsePeople = std::clamp(settings::coarsePeople + direction, 0, 2); break;
	case kCoarseDecals: settings::coarseDecals = direction > 0; break;
	case kCoarseLight: settings::coarseLight = std::clamp(settings::coarseLight + direction, 0, 2); break;
	case kFaces: setFaces(faceLook(std::clamp(faceStep(settings::faces) + direction, 0, 2))); break;
	case kEveryOther: settings::everyOther = direction < 0; break;
	case kCount: settings::faceCount = std::clamp(settings::faceCount + direction, 1, 3); break;
	case kDistance: settings::faceDistance = std::clamp(settings::faceDistance + direction, 0, 2); break;
	case kOpt0 + 0: case kOpt0 + 1: case kOpt0 + 2: case kOpt0 + 3: case kOpt0 + 4: case kOpt0 + 5: case kOpt0 + 6: {
		settings::setOpt(selected - kOpt0, direction > 0);
		settings::save();
		sendWays();
		return;
	}
	case kThrough: settings::cornerThrough = std::clamp(settings::cornerThrough + direction, 0, 3); break;
	case kCorner: settings::corner = std::clamp(settings::corner + direction, 0, settings::kCorners - 1); break;
	}
	settings::save();
}

static void move(int direction)                      // past the rows of closed groups
{
	do selected = (selected + kItems + direction) % kItems;
	while (selected != kPages && (pageOf(selected) != page || !open(selected)));
}

static bool readKeys()                               // true when something changed
{
	static constexpr int keys[] = {VK_END, VK_NEXT, VK_PRIOR, VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT, VK_TAB};
	static bool held[std::size(keys)];
	const bool inFront = window::handle() && GetForegroundWindow() == window::handle();
	bool changed = false;
	for (size_t i = 0; i < std::size(keys); ++i) {
		const SHORT state = GetAsyncKeyState(keys[i]);
		const bool now = (state & 0x8000) != 0, pressed = inFront && !held[i] && (now || (state & 1));
		held[i] = now;
		if (!pressed || (i > 2 && !menu)) continue;
		changed = true;
		switch (keys[i]) {
		case VK_END: menu = !menu; break;
		case VK_NEXT: act(settings::pageDown); break;
		case VK_PRIOR: act(settings::pageUp); break;
		case VK_UP: move(-1); break;
		case VK_DOWN: move(1); break;
		case VK_LEFT: changeSelected(-1); break;
		case VK_RIGHT: changeSelected(1); break;
		case VK_TAB: if (!(GetAsyncKeyState(VK_MENU) & 0x8000)) turnPage(1); break;     // not Alt+Tab
		}
	}
	return changed;
}

// For the tests: a key with the menu open, and the menu as a bitmap file. Made-up figures stand in for the game's.
void testMenu(int key, const float *ema, double fps, float late)
{
	menu = true;
	if (ema) {
		testStatus.active = 1;
		testStatus.ready = 0b1111111;
		std::copy(ema, ema + std::size(testStatus.cost), testStatus.cost);
		testStatus.coarseSaves = .93f, testStatus.coarseMeasured = 8;
		testParts.decals = .12f, testParts.light = .43f, testParts.lightMap = .02f;
		testWater = {.25f, .31f};
		testFps = fps;
		response::test(28, 25);
		qwatch::cardWaits = late;
		qwatch::cardWaitsAt = GetTickCount64();
	}
	if (key == VK_UP || key == VK_DOWN) move(key == VK_UP ? -1 : 1);
	if (key == VK_LEFT || key == VK_RIGHT) changeSelected(key == VK_LEFT ? -1 : 1);
	if (key == VK_TAB) turnPage(1);
	if (key == VK_NEXT) act(settings::pageDown);
	if (key == VK_PRIOR) act(settings::pageUp);
	if (key == VK_END) menu = false;                 // the corner instead
}
int testMenuRow() { return selected; }
bool testMenuPicture(const wchar_t *file)
{
	drawText();
	std::lock_guard lock(block.mutex);
	BITMAPFILEHEADER head{0x4D42, 0, 0, 0, sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER)};
	BITMAPINFOHEADER info{sizeof info, LONG(block.width), -LONG(block.height), 1, 32, BI_RGB};
	HANDLE f = CreateFileW(file, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
	if (f == INVALID_HANDLE_VALUE) return false;
	DWORD n;
	const bool good = WriteFile(f, &head, sizeof head, &n, nullptr) && WriteFile(f, &info, sizeof info, &n, nullptr)
		&& WriteFile(f, block.pixels.data(), DWORD(block.pixels.size() * 4), &n, nullptr);
	CloseHandle(f);
	return good && (!menu || menuFits);
}

static DWORD WINAPI watch(LPVOID)
{
	swapchain::install();
	ULONGLONG seen = 0;
	bool sentOnce = false;
	for (unsigned turn = 0;; ++turn, Sleep(50)) {
		if (turn % 10 == 0 && (!sentOnce || (cardFrequency.load(std::memory_order_relaxed) != sentFrequency)) && effectsStatus().active) {
			sendWays();
			sentOnce = true;
		}
		if (readKeys() || turn % 10 == 0) drawText();
		if (turn % 200 == 199)                       // the dips, which a mean over seconds hides
			if (const FpsMeter::Slow s = meter.slowest(); s.mean > 0)
				logLine("pictures: %.1f FPS on average, %.1f in the slowest second, the slowest picture %.0f ms", s.mean, s.second, s.picture);
		if (turn % 8) continue;
		const ULONGLONG stamp = settings::gameFileStamp();     // has the game saved its settings?
		if (stamp == seen) continue;
		Sleep(100);
		if (!settings::gameFileIsWhole()) continue;
		seen = stamp;
		xessChosen = settings::gameUsesXess();
		window::readSettings();
	}
}
void start()
{
	if (HANDLE thread = CreateThread(nullptr, 0, watch, nullptr, 0, nullptr)) CloseHandle(thread);
}

// The copy into the game's picture.
static class Painter {
public:
	void draw(IDXGISwapChain *chain)
	{
		window::InsideWindows inside;
		const UINT i = scaler.chain->GetCurrentBackBufferIndex();
		ComPtr<ID3D12Resource> picture;
		if (i >= FinalScaler::kMaxBuffers || !prepare() || FAILED(chain->GetBuffer(i, IID_PPV_ARGS(&picture)))) return;
		const auto d = picture->GetDesc();
		pictureHeight = int(d.Height);
		Buffer &b = buffers_[i];
		if (fence_->GetCompletedValue() < b.signal) {
			fence_->SetEventOnCompletion(b.signal, event_);
			WaitForSingleObject(event_, 2000);
		}
		if (!fill(b, d) || FAILED(b.allocator->Reset()) || FAILED(list_->Reset(b.allocator.Get(), nullptr))) return;

		const bool through = b.through && blending(d);
		D3D12_RESOURCE_BARRIER change{};
		change.Transition = {picture.Get(), 0, D3D12_RESOURCE_STATE_PRESENT, through ? D3D12_RESOURCE_STATE_RENDER_TARGET : D3D12_RESOURCE_STATE_COPY_DEST};
		list_->ResourceBarrier(1, &change);
		if (through) blend(b, picture.Get(), UINT(d.Width) - b.width - kMargin);
		else {
			D3D12_TEXTURE_COPY_LOCATION to{picture.Get()}, from{b.upload.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
			from.PlacedFootprint.Footprint = {b.format, b.width, b.height, 1, rowBytes(b.width)};
			list_->CopyTextureRegion(&to, UINT(d.Width) - b.width - kMargin, kMargin, 0, &from, nullptr);     // top right: the game's menus are on the left
		}
		std::swap(change.Transition.StateBefore, change.Transition.StateAfter);
		list_->ResourceBarrier(1, &change);
		if (FAILED(list_->Close())) return;
		ID3D12CommandList *lists[] = {list_.Get()};
		scaler.queue->ExecuteCommandLists(1, lists);
		scaler.queue->Signal(fence_.Get(), b.signal = ++lastSignal_);
	}

private:
	static constexpr UINT kMargin = 6;
	struct Buffer {                                  // one for each picture of the swap chain
		ComPtr<ID3D12CommandAllocator> allocator;
		ComPtr<ID3D12Resource> upload;
		UINT64 bytes = 0, signal = 0;
		UINT version = 0, width = 0, height = 0;
		DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
		bool through = false;
	};
	bool blending(const D3D12_RESOURCE_DESC &d)      // makes what is needed to draw it see-through on pictures like this
	{
		if (!(d.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)) return false;
		if (blendFormat_ == d.Format) return pipeline_ != nullptr;
		blendFormat_ = d.Format;
		pipeline_.Reset();                           // the format changes only with new pictures, when the game has waited for the card
		const D3D12_DESCRIPTOR_HEAP_DESC h{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, FinalScaler::kMaxBuffers};
		D3D12_GRAPHICS_PIPELINE_STATE_DESC p{};
		p.VS = {overlay_vs, sizeof overlay_vs};
		p.PS = {overlay_ps, sizeof overlay_ps};
		p.BlendState.RenderTarget[0] = {TRUE, FALSE, D3D12_BLEND_ONE, D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_OP_ADD, D3D12_BLEND_ZERO,
			D3D12_BLEND_ONE, D3D12_BLEND_OP_ADD, D3D12_LOGIC_OP_NOOP, D3D12_COLOR_WRITE_ENABLE_ALL};
		p.SampleMask = ~0u;
		p.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
		p.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
		p.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		p.NumRenderTargets = 1;
		p.RTVFormats[0] = d.Format;
		p.SampleDesc.Count = 1;
		const bool good = SUCCEEDED(device_->CreateRootSignature(0, overlay_vs, sizeof overlay_vs, IID_PPV_ARGS(signature_.ReleaseAndGetAddressOf()))) &&
			SUCCEEDED(device_->CreateDescriptorHeap(&h, IID_PPV_ARGS(views_.ReleaseAndGetAddressOf()))) &&
			(p.pRootSignature = signature_.Get(), SUCCEEDED(device_->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&pipeline_))));
		if (!good) pipeline_.Reset(), logLine("overlay: the corner cannot be see-through");
		return good;
	}
	void blend(const Buffer &b, ID3D12Resource *picture, UINT left)
	{
		auto view = views_->GetCPUDescriptorHandleForHeapStart();
		view.ptr += size_t(&b - buffers_) * device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
		device_->CreateRenderTargetView(picture, nullptr, view);
		const D3D12_VIEWPORT port{float(left), float(kMargin), float(b.width), float(b.height), 0, 1};
		const D3D12_RECT part{LONG(left), LONG(kMargin), LONG(left + b.width), LONG(kMargin + b.height)};
		const UINT constants[] = {left, kMargin, rowBytes(b.width)};
		list_->SetPipelineState(pipeline_.Get());
		list_->SetGraphicsRootSignature(signature_.Get());
		list_->SetGraphicsRootShaderResourceView(0, b.upload->GetGPUVirtualAddress());
		list_->SetGraphicsRoot32BitConstants(1, UINT(std::size(constants)), constants, 0);
		list_->OMSetRenderTargets(1, &view, FALSE, nullptr);
		list_->RSSetViewports(1, &port);
		list_->RSSetScissorRects(1, &part);
		list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		list_->DrawInstanced(3, 1, 0, 0);
	}
	static UINT rowBytes(UINT width) { return (width * 4 + 255) & ~255u; }
	static uint32_t throughPixel(uint32_t c) { return (c & 0xFF00FF00) | (c >> 16 & 255) | (c & 255) << 16; }      // red first; the card makes the format
	static uint32_t convert(uint32_t colour, DXGI_FORMAT f)
	{
		const uint32_t r = colour >> 16 & 255, g = colour >> 8 & 255, b = colour & 255;
		if (f == DXGI_FORMAT_R10G10B10A2_UNORM) return r * 1023 / 255 | g * 1023 / 255 << 10 | b * 1023 / 255 << 20 | 3u << 30;
		return 255u << 24 | (f == DXGI_FORMAT_B8G8R8A8_UNORM ? colour & 0xFFFFFF : r | g << 8 | b << 16);
	}
	bool prepare()                                   // makes everything again when the game has changed device
	{
		if (device_ == scaler.device) return list_ != nullptr;
		if (fence_ && fence_->GetCompletedValue() < lastSignal_) {
			fence_->SetEventOnCompletion(lastSignal_, event_);
			WaitForSingleObject(event_, 2000);
		}
		for (auto &b : buffers_) b = {};
		pipeline_.Reset();
		blendFormat_ = DXGI_FORMAT_UNKNOWN;
		list_.Reset();
		fence_.Reset();
		lastSignal_ = 0;
		if (!event_) event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		device_ = scaler.device;
		if (scaler.queue) {
			UINT64 freq = 0;
			if (SUCCEEDED(scaler.queue->GetTimestampFrequency(&freq)) && freq) cardFrequency.store(freq, std::memory_order_relaxed);
		}
		if (FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) return false;
		for (auto &b : buffers_)
			if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&b.allocator)))) return false;
		if (FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, buffers_[0].allocator.Get(), nullptr, IID_PPV_ARGS(&list_)))) return false;
		list_->Close();
		return true;
	}
	bool fill(Buffer &b, const D3D12_RESOURCE_DESC &picture)     // the newest text, in the picture's format
	{
		const DXGI_FORMAT f = picture.Format;
		if (f != DXGI_FORMAT_R8G8B8A8_UNORM && f != DXGI_FORMAT_B8G8R8A8_UNORM && f != DXGI_FORMAT_R10G10B10A2_UNORM) return false;
		std::lock_guard lock(block.mutex);
		const UINT w = block.width, h = block.height, row = rowBytes(w);
		if (!w || !h || w + 16 > picture.Width || h + 16 > picture.Height) return false;
		if (b.bytes < UINT64(row) * h) {
			const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_UPLOAD};
			D3D12_RESOURCE_DESC d{};
			d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
			d.Width = UINT64(row) * h;
			d.Height = d.DepthOrArraySize = d.MipLevels = 1;
			d.SampleDesc.Count = 1;
			d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
			b.bytes = b.version = 0;
			if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
				IID_PPV_ARGS(b.upload.ReleaseAndGetAddressOf())))) return false;
			b.bytes = d.Width;
		}
		if (b.version == block.version && b.format == f) return true;
		unsigned char *memory;
		if (FAILED(b.upload->Map(0, nullptr, reinterpret_cast<void **>(&memory)))) return false;
		for (UINT y = 0; y < h; ++y) {
			const uint32_t *from = block.pixels.data() + size_t(y) * w;
			auto *to = reinterpret_cast<uint32_t *>(memory + size_t(y) * row);
			for (UINT x = 0; x < w; ++x) to[x] = block.through ? throughPixel(from[x]) : convert(from[x], f);
		}
		b.upload->Unmap(0, nullptr);
		b.version = block.version;
		b.through = block.through;
		b.format = f;
		b.width = w;
		b.height = h;
		return true;
	}

	ComPtr<ID3D12Device> device_;
	ComPtr<ID3D12Fence> fence_;
	ComPtr<ID3D12GraphicsCommandList> list_;
	HANDLE event_ = nullptr;
	UINT64 lastSignal_ = 0;
	Buffer buffers_[FinalScaler::kMaxBuffers];
	ComPtr<ID3D12RootSignature> signature_;
	ComPtr<ID3D12DescriptorHeap> views_;
	ComPtr<ID3D12PipelineState> pipeline_;
	DXGI_FORMAT blendFormat_ = DXGI_FORMAT_UNKNOWN;
} painter;

void draw(IDXGISwapChain *chain)
{
	meter.picture(milliseconds());
	if (block.visible && scaler.device && scaler.queue) painter.draw(chain);
}

}
