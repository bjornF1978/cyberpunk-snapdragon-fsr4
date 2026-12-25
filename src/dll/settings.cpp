// The log, our settings file, and the few things we read from the game's own settings file, which is never written.
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <iterator>
#include <mutex>
#include <type_traits>
#include <utility>
#include "../common/shared.h"
#include "mod.h"
#include "rest.h"

std::wstring modPath(const wchar_t *name)
{
	static const std::wstring folder = [] {
		HMODULE self = nullptr;
		wchar_t path[MAX_PATH];
		GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&modPath), &self);
		GetModuleFileNameW(self, path, MAX_PATH);
		const std::wstring s = path;
		return s.substr(0, s.find_last_of(L'\\') + 1) + L"npu-fsr4\\";
	}();
	return folder + name;
}

static std::wstring testFolder()
{
	wchar_t folder[MAX_PATH];
	return GetEnvironmentVariableW(L"NPU_FSR4_TEST", folder, MAX_PATH) ? folder : L"";
}
bool testMode() { static const bool test = !testFolder().empty(); return test; }

void logLine(const char *format, ...)
{
	static std::mutex mutex;
	static const std::wstring file = modPath(L"log.txt");
	char line[1200];
	SYSTEMTIME t;
	GetLocalTime(&t);
	const int start = snprintf(line, sizeof line, "%04d-%02d-%02d %02d:%02d:%02d.%03d ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
		t.wSecond, t.wMilliseconds);
	va_list arguments;
	va_start(arguments, format);
	const int length = vsnprintf(line + start, sizeof line - start - 2, format, arguments);
	va_end(arguments);
	if (length < 0) return;
	int end = std::min(start + length, int(sizeof line) - 3);
	line[end++] = '\r';
	line[end++] = '\n';

	std::lock_guard lock(mutex);
	static const bool renewed = [] {     // the log is started again when it has grown big
		WIN32_FILE_ATTRIBUTE_DATA d{};
		if (GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &d) && d.nFileSizeLow > (2u << 20))
			MoveFileExW(file.c_str(), modPath(L"log_previous.txt").c_str(), MOVEFILE_REPLACE_EXISTING);
		return true;
	}();
	HANDLE f = CreateFileW(file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr);
	if (f == INVALID_HANDLE_VALUE) return;
	DWORD written;
	WriteFile(f, line, end, &written, nullptr);
	CloseHandle(f);
}

void replacePointer(void **place, void *value)
{
	DWORD before;
	if (!VirtualProtect(place, sizeof(void *), PAGE_READWRITE, &before)) return;
	InterlockedExchangePointer(place, value);
	VirtualProtect(place, sizeof(void *), before, &before);
}

namespace settings {

// As they are when the settings file does not name them. Without a file, at the first start, all is as
// recommended, and the performance tweaks are off.
std::atomic<int> maxInternal{kOff}, sharpness{1}, glintFix{1};
std::atomic<bool> ownFrames{true}, noDelay{true}, shortQueue{true};
std::atomic<int> sceneColour{0}, people{1}, vistas{0};
std::atomic<bool> floors{false}, vistasHues{true};
std::atomic<int> faces{shared::Faces::kOff}, lastFaces{shared::Faces::kClear}, faceCount{2}, faceDistance{1};
std::atomic<bool> everyOther{false}, eyes{false}, sharpFaces{false};
std::atomic<bool> ownPuddles{false}, ownRipples{false};
std::atomic<int> ownPools{0}, poolMost{2};
std::atomic<int> coarseShading{0}, coarsePeople{0}, coarseLight{0};
std::atomic<bool> coarseDecals{false};
std::atomic<uint32_t> opts{0};
std::atomic<int> casCost{0};
std::atomic<int> corner{kCornerOff}, cornerThrough{0}, pageUp{kNothing}, pageDown{kNothing};
std::atomic<int> menuFps{60}, framesRest{14};
int npuMode = 1;
bool slowCores = true;

static const wchar_t kSection[] = L"npu-fsr4", kCustomSection[] = L"npu-fsr4 custom";     // the second: the groups' own values, while another choice is used
static std::wstring ownFile() { return testMode() ? testFolder() + L"\\settings.ini" : modPath(L"settings.ini"); }

// The settings that stand in a group. off, recommended, high: what those choices make of them; kKeep: they leave the setting as it is.
constexpr int kKeep = -1, kSame = -2;                        // kSame: high is as recommended, which Performance calls medium
struct Field {
	const wchar_t *key;                                      // in the settings file
	const void *setting;
	int (*get)();
	void (*set)(int);
	int least, most, off, recommended, high;
	int in(int choice) const { return choice == kGroupOff ? off : choice == kGroupHigh ? high : recommended; }
};
template <auto &value> static constexpr Field field(const wchar_t *key, int least, int most, int off, int recommended, int high = kSame)
{
	return {key, &value, [] { return int(value.load()); }, [](int v) { value = static_cast<decltype(value.load())>(v); }, least, most, off, recommended,
		high == kSame ? recommended : high};
}
template <int i> static constexpr Field optField()
{
	return {kOpt[i].key, nullptr, [] { return int(opt(i)); }, [](int on) { setOpt(i, on != 0); }, 0, 1, 0, 1, 1};
}
static const std::vector<Field> kFields[kGroups] = {
	{optField<0>(), optField<1>(), optField<2>(), optField<3>(), optField<4>(), optField<5>(), optField<6>(),
		field<coarseShading>(L"less_detail", 0, 4, 0, 2, 3), field<coarsePeople>(L"less_detail_people", 0, 2, kKeep, 0),
		field<coarseDecals>(L"less_detail_decals", 0, 1, 0, 0, 1), field<coarseLight>(L"less_detail_light", 0, 2, 0, 1)},
	{field<faces>(L"look", shared::Faces::kOff, shared::Faces::kLooks - 1, shared::Faces::kOff, shared::Faces::kClearSmall),
		field<everyOther>(L"every_other", 0, 1, kKeep, 1), field<faceCount>(L"face_count", 1, 3, kKeep, 3), field<faceDistance>(L"face_distance", 0, 2, kKeep, 1),
		field<eyes>(L"eyes", 0, 1, 0, 1), field<sharpFaces>(L"sharp_faces", 0, 1, 0, 1)},
	{field<sceneColour>(L"scene_colour", 0, 3, 0, 3), field<people>(L"scene_people", 0, 2, 0, 1), field<floors>(L"own_floors", 0, 1, 0, 1),
		field<vistas>(L"vistas", 0, 3, 0, 1), field<vistasHues>(L"vistas_hues", 0, 1, kKeep, 0)},
	{field<ownPuddles>(L"own_puddles", 0, 1, 0, 1), field<ownPools>(L"own_pools", 0, 2, 0, 2), field<poolMost>(L"own_pool_amount", 0, 2, kKeep, 1),
		field<ownRipples>(L"own_ripples", 0, 1, 0, 0)},
};
static_assert(kOptEffects == 7, "one field for each");
static const wchar_t *const kGroupNames[kGroups] = {L"performance", L"faces", L"scene", L"water"};
static const wchar_t *const kKeyNames[kKeyActions] = {L"nothing", L"all_layers", L"all_but_fsr4", L"fsr4", L"performance", L"faces", L"scene", L"water",
	L"skin", L"eyes", L"photo_look", L"people", L"floors", L"ground", L"light", L"half_rate", L"photo", L"record", L"only_load"};
static std::atomic<int> groupChoices[kGroups], groupBefore[kGroups];     // before: what a key that turned the group off goes back to
static std::vector<int> custom[kGroups];                     // empty: custom has not been used yet
static std::atomic<int> groupsWere{0};                       // a bit for each group that was on when a key turned them all off; in the file too, as the game may be closed meanwhile

int groupChoice(int g) { return groupChoices[g]; }
bool isRecommended(const void *setting)
{
	for (const auto &group : kFields)
		for (const Field &f : group) if (f.setting == setting) return f.get() == f.recommended;
	return false;
}
static bool groupIs(int g, int choice)
{
	for (const Field &f : kFields[g])
		if (const int v = f.in(choice); v != kKeep && f.get() != v) return false;
	return true;
}
bool groupChanged(int g) { return groupChoices[g] != kGroupCustom && !groupIs(g, groupChoices[g]); }
static void setTo(int g, int choice) { for (const Field &f : kFields[g]) if (const int v = f.in(choice); v != kKeep) f.set(v); }
static void keepCustom(int g)
{
	custom[g].clear();
	for (const Field &f : kFields[g]) custom[g].push_back(f.get());
}
void chooseGroup(int g, int choice)
{
	const int now = groupChoices[g];
	if (choice == now) return;
	if (now == kGroupCustom) keepCustom(g);
	if (now != kGroupOff) groupBefore[g] = now;
	if (choice != kGroupCustom) setTo(g, choice);
	else if (!custom[g].empty()) { for (size_t i = 0; i < custom[g].size(); ++i) kFields[g][i].set(custom[g][i]); }
	else setTo(g, now == kGroupOff ? int(kGroupRecommended) : now);     // custom begins with what was chosen before it
	if (g == kFacesGroup && faces) lastFaces = int(faces);
	groupChoices[g] = choice;
}
void stepGroup(int g, int direction)
{
	static constexpr int order[] = {kGroupOff, kGroupRecommended, kGroupHigh, kGroupCustom};
	int at = int(std::find(std::begin(order), std::end(order), int(groupChoices[g])) - std::begin(order)) + direction;
	if (g != kPerformance && at >= 0 && at < int(std::size(order)) && order[at] == kGroupHigh) at += direction;
	if (at >= 0 && at < int(std::size(order))) chooseGroup(g, order[at]);
}
void toggleGroup(int g) { chooseGroup(g, groupChoices[g] == kGroupOff ? int(groupBefore[g]) : int(kGroupOff)); }
static bool anyGroupOn() { return std::any_of(std::begin(groupChoices), std::end(groupChoices), [](int choice) { return choice != kGroupOff; }); }
bool othersOff() { return groupsWere && !anyGroupOn(); }
void toggleOthers()
{
	if (anyGroupOn()) {
		int were = 0;
		for (int g = 0; g < kGroups; ++g) if (groupChoices[g] != kGroupOff) { were |= 1 << g; chooseGroup(g, kGroupOff); }
		groupsWere = were;
		return;
	}
	const int were = groupsWere ? int(groupsWere) : ((1 << kGroups) - 1) & ~(1 << kPerformance);     // each turned off by hand: all but the performance tweaks
	for (int g = 0; g < kGroups; ++g) if (were >> g & 1) chooseGroup(g, groupBefore[g]);
	groupsWere = 0;
}

void load()
{
	const std::wstring file = ownFile();
	const auto number = [&](const std::wstring &key, int other, int least, int most, const wchar_t *section = kSection) {
		return std::clamp(int(GetPrivateProfileIntW(section, key.c_str(), other, file.c_str())), least, most);
	};
	const auto read = [&](const wchar_t *key, auto &value, int least, int most) { value = static_cast<std::decay_t<decltype(value + 0)>>(number(key, int(value), least, most)); };
	const bool isNew = GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES;     // the first start

	maxInternal = number(L"internal_share", isNew ? kThreeQuarters : kOff, 0, kShares - 1);
	read(L"sharpness", sharpness, 0, 3);
	read(L"glint_fix", glintFix, 0, 2);
	read(L"own_frames", ownFrames, 0, 1);
	read(L"corner", corner, 0, kCorners - 1);
	read(L"corner_was", cornerWas, 0, kCorners - 1);
	read(L"corner_through", cornerThrough, 0, 3);
	read(L"last_look", lastFaces, shared::Faces::kClear, shared::Faces::kLooks - 1);
	read(L"cas_cost", casCost, 0, 5000);
	for (const auto &[key, action] : {std::pair{L"page_up", &pageUp}, {L"page_down", &pageDown}}) {
		wchar_t name[40];
		GetPrivateProfileStringW(kSection, key, L"", name, DWORD(std::size(name)), file.c_str());
		for (int k = 0; k < kKeyActions; ++k) if (!_wcsicmp(name, kKeyNames[k])) *action = k;
	}

	groupsWere = number(L"groups_were", 0, 0, (1 << kGroups) - 1);
	for (int g = 0; g < kGroups; ++g) {
		for (const Field &f : kFields[g]) f.set(number(f.key, f.get(), f.least, f.most));
		custom[g].clear();
		if (GetPrivateProfileIntW(kCustomSection, kFields[g][0].key, -1, file.c_str()) != UINT(-1))
			for (const Field &f : kFields[g]) custom[g].push_back(number(f.key, f.recommended, f.least, f.most, kCustomSection));
		const int last = g == kPerformance ? kGroupHigh : kGroupCustom;
		int fits = kGroupCustom;
		for (const int choice : {int(kGroupHigh), int(kGroupOff), int(kGroupRecommended)}) if (choice <= last && groupIs(g, choice)) fits = choice;
		if (isNew) fits = g == kPerformance ? kGroupOff : kGroupRecommended;
		groupChoices[g] = number(std::wstring(L"group_") + kGroupNames[g], fits, kGroupOff, last);
		groupBefore[g] = number(std::wstring(L"group_before_") + kGroupNames[g], kGroupRecommended, kGroupRecommended, last);
		if (g == kPerformance) {                             // until 1.50 less detail was a group of its own
			const int other = number(L"group_less_detail", -1, -1, kGroupCustom);
			if (other >= 0 && other != groupChoices[g]) groupChoices[g] = kGroupCustom;
		}
		if (groupChoices[g] == kGroupRecommended || groupChoices[g] == kGroupHigh) setTo(g, groupChoices[g]);     // by this version: the file may be from an older one
	}
	if (faces) lastFaces = int(faces);

	// These stand only in the file: for finding faults, and for measuring.
	noDelay = !number(L"picture_delay", 0, 0, 1);
	shortQueue = !number(L"long_queue", 0, 0, 1);
	read(L"menu_fps", menuFps, 0, 1000);
	if (menuFps) menuFps = std::max(int(menuFps), 30);
	read(L"npu_mode", npuMode, 0, 3);
	slowCores = number(L"slow_cores", 1, 0, 1) != 0;
	read(L"rest_main", rest::ways.main, 0, 1);
	read(L"rest_workers", rest::ways.workers, 0, 1);
	read(L"rest_own", rest::ways.own, 0, 1);
	read(L"frames_rest", framesRest, 0, 255);
	response::handKept(number(L"mouse_ms", 0, 0, 200));
	if (isNew) save();                                       // or the next start finds a file without them, and takes everything for off
}

void keepHand(int milliseconds) { WritePrivateProfileStringW(kSection, L"mouse_ms", std::to_wstring(milliseconds).c_str(), ownFile().c_str()); }

void save()
{
	const std::wstring file = ownFile();
	std::string log;
	const auto put = [&](const std::wstring &key, int value) {
		WritePrivateProfileStringW(kSection, key.c_str(), std::to_wstring(value).c_str(), file.c_str());
		log += log.empty() ? "" : ", ";
		for (const wchar_t c : key) log += char(c);          // plain letters
		log += ' ' + std::to_string(value);
	};
	put(L"internal_share", maxInternal);
	put(L"sharpness", sharpness);
	put(L"glint_fix", glintFix);
	put(L"own_frames", ownFrames);
	put(L"corner", corner);
	put(L"corner_was", cornerWas);
	put(L"corner_through", cornerThrough);
	put(L"last_look", lastFaces);
	if (casCost) put(L"cas_cost", casCost);
	WritePrivateProfileStringW(kSection, L"page_up", kKeyNames[pageUp], file.c_str());
	WritePrivateProfileStringW(kSection, L"page_down", kKeyNames[pageDown], file.c_str());

	if (anyGroupOn()) groupsWere = 0;                        // one is on again by hand: the key starts afresh
	WritePrivateProfileStringW(kSection, L"groups_were", groupsWere ? std::to_wstring(int(groupsWere)).c_str() : nullptr, file.c_str());
	std::wstring own;                                        // key=value, each ended by a zero
	for (int g = 0; g < kGroups; ++g) {
		put(std::wstring(L"group_") + kGroupNames[g], groupChoices[g]);
		put(std::wstring(L"group_before_") + kGroupNames[g], groupBefore[g]);
		for (const Field &f : kFields[g]) put(f.key, f.get());
		if (groupChoices[g] == kGroupCustom) keepCustom(g);
		for (size_t i = 0; i < custom[g].size(); ++i) (own += std::wstring(kFields[g][i].key) + L"=" + std::to_wstring(custom[g][i])) += L'\0';
	}
	for (const wchar_t *old : {L"group_less_detail", L"group_before_less_detail"}) WritePrivateProfileStringW(kSection, old, nullptr, file.c_str());
	if (!own.empty()) WritePrivateProfileSectionW(kCustomSection, own.c_str(), file.c_str());
	logLine("settings: %s", log.c_str());
}

static const std::wstring &gameFile()
{
	static const std::wstring file = [] {
		if (testMode()) return testFolder() + L"\\UserSettings.json";
		wchar_t path[MAX_PATH];
		ExpandEnvironmentStringsW(L"%LOCALAPPDATA%\\CD Projekt Red\\Cyberpunk 2077\\UserSettings.json", path, MAX_PATH);
		return std::wstring(path);
	}();
	return file;
}

static std::string gameFileText()
{
	std::string text;
	HANDLE f = CreateFileW(gameFile().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
	if (f == INVALID_HANDLE_VALUE) return text;
	DWORD read = 0;
	const DWORD size = GetFileSize(f, nullptr);
	if (size != INVALID_FILE_SIZE && size < (4u << 20)) {
		text.resize(size);
		if (!ReadFile(f, text.data(), size, &read, nullptr)) read = 0;
		text.resize(read);
	}
	CloseHandle(f);
	return text;
}
bool gameFileIsWhole() { return gameFileText().find("\"ResolutionScaling\"") != std::string::npos; }

// Is the setting's value this text? The value stands after the setting's name and before the next name.
static bool gameSettingIs(const char *name, const char *value)
{
	const std::string text = gameFileText();
	const size_t start = text.find('"' + std::string(name) + '"');
	if (start == std::string::npos) return false;
	const size_t found = text.find(std::string("\"value\": \"") + value + '"', start), next = text.find("\"name\"", start);
	return found != std::string::npos && (next == std::string::npos || found < next);
}

bool gameIsFramedWindow() { return gameSettingIs("WindowMode", "Windowed"); }
bool gameUsesXess() { return gameSettingIs("ResolutionScaling", "XeSS"); }

ULONGLONG gameFileStamp()
{
	WIN32_FILE_ATTRIBUTE_DATA d{};
	GetFileAttributesExW(gameFile().c_str(), GetFileExInfoStandard, &d);
	return (ULONGLONG(d.ftLastWriteTime.dwHighDateTime) << 32 | d.ftLastWriteTime.dwLowDateTime) ^ d.nFileSizeLow;
}

}
