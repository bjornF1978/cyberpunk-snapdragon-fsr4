// How busy the processor, the graphics card and the NPU are, and how warm the chip is. Read once a second on a thread of
// its own, and only while the status or the menu is shown; the heat also every 10 seconds for the log.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include <initguid.h>
#include <dxcore.h>
#include "final_scaler.h"
#include "mod.h"
#include "frames.h"
#include "npu_events.h"
#include "rest.h"
#include <pdh.h>
#include <pdhmsg.h>
#include <tlhelp32.h>
#pragma comment(lib, "pdh.lib")

namespace usage {

std::atomic<int> cpu{-1}, gpu{-1}, npu{-1}, hottest{-1}, heatLimit{100}, heatReasons{0}, cpuClock{-1};
std::atomic<int> zoneLimit{100}, zoneTemp{-1}, zoneReasons{0};

static int percent(double v) { return int(std::clamp(v, 0.0, 100.0) + .5); }

static void readCpu(bool first)
{
	static ULONGLONG idleBefore, allBefore;
	const auto number = [](const FILETIME &f) { return ULONGLONG(f.dwHighDateTime) << 32 | f.dwLowDateTime; };
	FILETIME idle, kernel, user;
	if (!GetSystemTimes(&idle, &kernel, &user)) return;
	const ULONGLONG i = number(idle), all = number(kernel) + number(user);
	if (!first && all > allBefore) cpu = percent(100 - 100.0 * double(i - idleBefore) / double(all - allBefore));
	idleBefore = i;
	allBefore = all;
}

// the NPU's load is the whole of it: what our own networks work, and what Windows says the other programs use. Windows'
// figure for our own helper is not used: after each network the NPU is kept awake for the next one, about 10 ms, and Windows
// counts that as work (measured: 81 % where the networks worked 24).
static std::atomic<int> npuOthers{-1};                   // per cent, -1 = Windows does not tell
static double npuOwn = -1;
int others() { return npuOthers; }
static void readNpu(bool first)                          // the time for one picture times the pictures, and the faces
{
	static ULONGLONG picturesBefore, timeBefore;
	static double facesBefore;
	const double faceTime = upscaler::npuFaces;
	const ULONGLONG pictures = upscaler::npuPictures, now = GetTickCount64();
	if (!first && pictures >= picturesBefore
		&& now > timeBefore) npuOwn = (upscaler::npuMilliseconds * double(pictures - picturesBefore) + std::max(0.,
		faceTime - facesBefore)) / double(now - timeBefore) * 100;
	picturesBefore = pictures;
	facesBefore = faceTime;
	timeBefore = now;
}

// the NPU is a card of its own to Windows, one that cannot draw. Its load stands among the cards' (all programs').
static bool findNpu(LUID &id)
{
	const HMODULE module = LoadLibraryExW(L"dxcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	const auto create = module ? reinterpret_cast<HRESULT(WINAPI *)(REFIID, void **)>(reinterpret_cast<void *>(GetProcAddress(module,
		"DXCoreCreateAdapterFactory"))) : nullptr;
	ComPtr<IDXCoreAdapterFactory> factory;
	ComPtr<IDXCoreAdapterList> list;
	const GUID kind = DXCORE_ADAPTER_ATTRIBUTE_D3D12_GENERIC_ML;
	if (!create || FAILED(create(IID_PPV_ARGS(&factory))) || FAILED(factory->CreateAdapterList(1, &kind, IID_PPV_ARGS(&list)))) return false;
	for (uint32_t i = 0; i < list->GetAdapterCount(); ++i) {
		ComPtr<IDXCoreAdapter> a;
		bool hardware = false;
		if (FAILED(list->GetAdapter(i, IID_PPV_ARGS(&a))) || a->IsAttributeSupported(DXCORE_ADAPTER_ATTRIBUTE_D3D12_GRAPHICS)) continue;
		if (SUCCEEDED(a->GetProperty(DXCoreAdapterProperty::IsHardware, sizeof hardware, &hardware)) && hardware &&
			SUCCEEDED(a->GetProperty(DXCoreAdapterProperty::InstanceLuid, sizeof id, &id))) return true;
	}
	return false;
}

static void readGpu()                                    // the busiest part of the game's card, as in Task Manager, and what others use of the NPU
{
	static PDH_HQUERY query;
	static PDH_HCOUNTER counter;
	static bool opened = false;
	if (!opened) {
		opened = true;
		if (PdhOpenQueryW(nullptr, 0, &query) || PdhAddEnglishCounterW(query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &counter)) counter = nullptr;
	}
	const ComPtr<ID3D12Device> device = scaler.device;
	if (!counter || PdhCollectQueryData(query) || !device) return;
	DWORD bytes = 0, count = 0;
	if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &bytes, &count, nullptr) != PDH_MORE_DATA) return;
	std::vector<char> memory(bytes);
	auto *items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W *>(memory.data());
	if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &bytes, &count, items)) return;

	const LUID id = device->GetAdapterLuid();
	wchar_t card[48], npuCard[48];
	swprintf_s(card, L"luid_0x%08x_0x%08x_", unsigned(id.HighPart), unsigned(id.LowPart));
	static LUID npuId{};
	static const bool npuFound = findNpu(npuId);
	swprintf_s(npuCard, L"luid_0x%08x_0x%08x_", unsigned(npuId.HighPart), unsigned(npuId.LowPart));
	double npuEngines[32]{};
	bool npuSeen = false;
	double engines[32]{}, game[32]{};
	static std::wstring kinds[32];
	wchar_t ourPid[24];
	swprintf_s(ourPid, L"pid_%lu_", GetCurrentProcessId());
	for (DWORD i = 0; i < count; ++i) {
		wchar_t name[160];
		wcsncpy_s(name, items[i].szName, _TRUNCATE);
		_wcslwr_s(name);
		const wchar_t *engine = wcsstr(name, L"_eng_");
		const int number = engine ? _wtoi(engine + 5) : -1;
		if (number < 0 || number >= 32) continue;
		if (npuFound && wcsstr(name, npuCard)) {
			npuSeen = true;
			if (const unsigned long helper = upscaler::helperId; wcsncmp(name, L"pid_", 4) || wcstoul(name + 4, nullptr,
				10) != helper) npuEngines[number] += items[i].FmtValue.doubleValue;
			continue;
		}
		if (!wcsstr(name, card)) continue;
		engines[number] += items[i].FmtValue.doubleValue;
		if (wcsncmp(name, ourPid, wcslen(ourPid)) == 0) game[number] += items[i].FmtValue.doubleValue;
		if (const wchar_t *kind = wcsstr(name, L"engtype_"); kind && kinds[number].empty()) kinds[number] = kind[8] ? kind + 8 : L"?";
	}
	const double busiest = *std::max_element(std::begin(engines), std::end(engines));
	gpu = percent(busiest);
	if (npuSeen != (npuOthers >= 0)) logLine(npuSeen ? "the NPU's load: our own networks and what other programs use" : "the NPU's load: only our own networks, Windows does not tell the rest");
	npuOthers = npuSeen ? percent(*std::max_element(std::begin(npuEngines), std::end(npuEngines))) : -1;
	cardTime::busyPercent(std::clamp(busiest, 0.0, 100.0));

	// measuring only: each part of the card, all programs and the game alone, as a mean of ten readings in the log
	static double allSum[32], gameSum[32];
	static int readings = 0;
	for (int e = 0; e < 32; ++e) {
		allSum[e] += engines[e];
		gameSum[e] += game[e];
	}
	if (++readings < 10) return;
	char line[768];
	int at = std::snprintf(line, sizeof line, "card parts (mean of %d s):", readings);
	for (int e = 0; e < 32 && at < int(sizeof line) - 64; ++e)
		if (allSum[e] / readings >= .5)
			at += std::snprintf(line + at, sizeof line - at, " %d %.24ls %.1f %% (the game %.1f %%),", e, kinds[e].c_str(),
				allSum[e] / readings, gameSum[e] / readings);
	logLine("%s", line);
	for (int e = 0; e < 32; ++e) allSum[e] = gameSum[e] = 0;
	readings = 0;
}

static std::vector<std::pair<std::wstring, double>> namedValues(PDH_HCOUNTER counter)
{
	DWORD bytes = 0, count = 0;
	if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &bytes, &count, nullptr) != PDH_MORE_DATA) return {};
	std::vector<char> memory(bytes);
	auto *items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W *>(memory.data());
	if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &bytes, &count, items)) return {};
	std::vector<std::pair<std::wstring, double>> v;
	v.reserve(count);
	for (DWORD i = 0; i < count; ++i)
		if (items[i].szName) v.emplace_back(items[i].szName, items[i].FmtValue.doubleValue);
	return v;
}

// The thermal zones as Windows sees them, matched by instance name so a cooler chassis/skin sensor holding back is not
// mixed with the hottest chip sensor's temperature ("% Passive Limit", 100 = not at all). Zones within 10 C of the hottest
// count as the chip; cooler zones are kept separately. The graphics card's own clock cannot be read here.
static int warmestLog = -1, chipLowLog = 100, chipWhyLog = 0;     // since the last line in the log
static int zoneLowLog = 100, zoneTempLog = -1, zoneWhyLog = 0;
static std::wstring zoneNameLog;
static void readHeat()
{
	static PDH_HQUERY query;
	static PDH_HCOUNTER temperature, limit, reasons, clock;
	static bool opened = false;
	if (!opened) {
		opened = true;
		if (PdhOpenQueryW(nullptr, 0, &query) || PdhAddEnglishCounterW(query, L"\\Thermal Zone Information(*)\\Temperature", 0, &temperature) ||
			PdhAddEnglishCounterW(query, L"\\Thermal Zone Information(*)\\% Passive Limit", 0, &limit) ||
			PdhAddEnglishCounterW(query, L"\\Thermal Zone Information(*)\\Throttle Reasons", 0, &reasons) ||
			PdhAddEnglishCounterW(query, L"\\Processor Information(_Total)\\% of Maximum Frequency", 0, &clock)) query = nullptr;
	}
	if (!query || PdhCollectQueryData(query)) return;
	PDH_FMT_COUNTERVALUE c{};
	if (!PdhGetFormattedCounterValue(clock, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, nullptr, &c)) cpuClock = int(c.doubleValue + .5);
	struct Zone { int celsius = -1, limit = 100, reasons = 0; };
	std::map<std::wstring, Zone> zones;
	int warmest = -1;
	for (const auto &[name, kelvin] : namedValues(temperature)) {     // zones without a sensor say 0
		if (kelvin < 200) continue;
		const int deg = int(kelvin - 273.15 + .5);
		zones[name].celsius = deg;
		warmest = std::max(warmest, deg);
	}
	if (warmest < 0) return;
	for (const auto &[name, p] : namedValues(limit))
		if (auto it = zones.find(name); it != zones.end()) it->second.limit = percent(p);
	for (const auto &[name, bits] : namedValues(reasons))
		if (auto it = zones.find(name); it != zones.end()) it->second.reasons = int(bits);
	int chipLow = 100, chipWhy = 0, otherLow = 100, otherT = -1, otherWhy = 0;
	std::wstring otherName;
	for (const auto &[name, z] : zones) {
		if (z.celsius >= warmest - 10) {
			chipLow = std::min(chipLow, z.limit);
			chipWhy |= z.reasons;
		}
		else if (z.limit < 100 || z.reasons) {
			const bool worse = otherName.empty() || z.limit < otherLow || (z.limit == otherLow && z.celsius > otherT);
			if (worse) { otherLow = z.limit; otherT = z.celsius; otherName = name; }
			otherWhy |= z.reasons;
		}
	}
	heatLimit = chipLow;
	heatReasons = chipWhy;
	zoneLimit = otherLow;
	zoneTemp = otherT;
	zoneReasons = otherWhy;
	hottest = warmest;
	warmestLog = std::max(warmestLog, warmest);
	chipLowLog = std::min(chipLowLog, chipLow);
	chipWhyLog |= chipWhy;
	if (!otherName.empty()) {
		if (zoneNameLog.empty() || otherLow < zoneLowLog || (otherLow == zoneLowLog && otherT > zoneTempLog)) {
			zoneLowLog = otherLow;
			zoneTempLog = otherT;
			zoneNameLog = otherName;
		}
		zoneWhyLog |= otherWhy;
	}
}

// how much of a core each of the game's busiest threads used since the last line (100 % = never at rest: what the
// picture waits for when the game sends its work late), beside the whole process and the whole computer. For the log.
struct Thread {
	HANDLE handle = nullptr;
	ULONGLONG used = 0;      // 100 ns
	unsigned seen = 0;
	std::string name;
};
static std::string threadName(HANDLE thread)
{
	std::string name;
	PWSTR text = nullptr;
	if (SUCCEEDED(GetThreadDescription(thread, &text)) && text) {
		for (const wchar_t *c = text; *c && name.size() < 40; ++c) name += *c >= 32 && *c < 127 ? char(*c) : '?';
		LocalFree(text);
	}
	if (!name.empty()) return name;
	// no name: the module it started in, and where
	using Query = LONG(NTAPI *)(HANDLE, int, PVOID, ULONG, PULONG);
	static const auto query = reinterpret_cast<Query>(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread")));
	void *start = nullptr;
	HMODULE module = nullptr;
	if (!query || query(thread, 9, &start, sizeof start, nullptr) < 0 || !start ||
		!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			static_cast<LPCWSTR>(start), &module)) return "?";
	char path[MAX_PATH]{};
	GetModuleFileNameA(module, path, MAX_PATH - 1);
	const char *file = std::strrchr(path, '\\');
	char out[96];
	std::snprintf(out, sizeof out, "%.40s+%llx", file ? file + 1 : path,
		static_cast<unsigned long long>(static_cast<const char *>(start) - reinterpret_cast<const char *>(module)));
	return out;
}
static void logThreads()
{
	static std::map<DWORD, Thread> threads;
	static ULONGLONG timeBefore = 0, processBefore = 0, idleBefore = 0, allBefore = 0;
	static unsigned round = 0;
	const auto number = [](const FILETIME &f) { return ULONGLONG(f.dwHighDateTime) << 32 | f.dwLowDateTime; };
	const HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
	if (list == INVALID_HANDLE_VALUE) return;
	++round;
	FILETIME now, made, gone, kernel, user, idle;
	GetSystemTimePreciseAsFileTime(&now);
	const double wall = double(number(now) - timeBefore);
	const bool first = timeBefore == 0;
	timeBefore = number(now);
	std::vector<std::pair<double, const std::string *>> busy;
	int workers = 0;
	double workersSum = 0, workersMost = 0;
	THREADENTRY32 e{sizeof e};
	for (BOOL more = Thread32First(list, &e); more; more = Thread32Next(list, &e)) {
		if (e.th32OwnerProcessID != GetCurrentProcessId()) continue;
		Thread &t = threads[e.th32ThreadID];
		const bool fresh = !t.handle;
		if (fresh && !(t.handle = OpenThread(THREAD_QUERY_INFORMATION, FALSE, e.th32ThreadID))) continue;
		t.seen = round;
		if (!GetThreadTimes(t.handle, &made, &gone, &kernel, &user)) continue;
		const ULONGLONG used = number(kernel) + number(user);
		const double share = fresh ? 0 : 100.0 * double(used - t.used) / wall;
		t.used = used;
		if (share < 8) continue;
		if (t.name.empty()) t.name = threadName(t.handle);
		if (t.name.starts_with("redDispatcher")) {     // the game's workers together, or they fill the line
			++workers;
			workersSum += share;
			workersMost = std::max(workersMost, share);
			continue;
		}
		busy.emplace_back(share, &t.name);
	}
	CloseHandle(list);
	for (auto it = threads.begin(); it != threads.end();)
		if (it->second.seen != round) {
			if (it->second.handle) CloseHandle(it->second.handle);
			it = threads.erase(it);
		}
		else ++it;
	double process = 0, computer = 0;
	if (GetProcessTimes(GetCurrentProcess(), &made, &gone, &kernel, &user)) {
		const ULONGLONG used = number(kernel) + number(user);
		process = double(used - processBefore) / wall;
		processBefore = used;
	}
	if (GetSystemTimes(&idle, &kernel, &user)) {
		const ULONGLONG i = number(idle), all = number(kernel) + number(user);
		if (all > allBefore) computer = 100 - 100.0 * double(i - idleBefore) / double(all - allBefore);
		idleBefore = i;
		allBefore = all;
	}
	if (first || busy.empty()) return;
	std::sort(busy.begin(), busy.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
	std::string line;
	for (size_t i = 0; i < busy.size() && i < 10; ++i) {
		char one[80];
		std::snprintf(one, sizeof one, "%s%.56s %.0f %%", i ? ", " : "", busy[i].second->c_str(), busy[i].first);
		line += one;
	}
	if (workers) {
		char all[96];
		std::snprintf(all, sizeof all, ", %d redDispatcher %.0f %% on average, %.0f %% at most", workers, workersSum / workers, workersMost);
		line += all;
	}
	logLine("threads: %s | the game in all %.1f cores, the computer %.0f %% busy", line.c_str(), process, computer);
}

// when the NPU itself crashes: Windows' own line, and what the chip and the NPU did in the minute before, to find out why
struct Second { ULONGLONG at, pictures; double faces; float ms; int heat, clock; };
static Second lately[64];                                // a ring, one a second
static unsigned seconds = 0;
static void keepSecond()
{
	const int heat = hottest;
	lately[seconds++ % 64] = {GetTickCount64(), upscaler::npuPictures, upscaler::npuFaces, upscaler::npuNow, heat, cpuClock};
}
static void logNpuEvents(npuEvents::Listener &windows)
{
	auto news = windows.take();
	if (testMode() && seconds == 15) {                   // the tests cannot order a crash
		npuEvents::Event made;
		GetLocalTime(&made.at);
		made.text = "CDSP subsystem Crashed (made up for the test)";
		news.push_back(made);
	}
	for (const auto &e : news) {
		logLine("the NPU, from Windows' log: %02d:%02d:%02d.%03d %s", e.at.wHour, e.at.wMinute, e.at.wSecond, e.at.wMilliseconds, e.text.c_str());
		if (!npuEvents::isCrash(e)) continue;
		std::string heat, work;
		const ULONGLONG now = GetTickCount64();
		const unsigned have = std::min(seconds, 61u);
		for (unsigned i = have; i > 1; --i) {            // from the oldest on
			const Second &a = lately[(seconds - i) % 64], &b = lately[(seconds - i + 1) % 64];
			char one[96];
			if ((i - 1) % 10 == 0) {
				std::snprintf(one, sizeof one, "%s%.0f s ago %d C, CPU %d %%", heat.empty() ? "" : "; ", double(now - b.at) / 1000, b.heat, b.clock);
				heat += one;
			}
			if (i > 13) continue;
			const bool again = b.pictures < a.pictures || b.faces < a.faces;      // the helper began anew
			std::snprintf(one, sizeof one, "%s%lld x %.1f + faces %.0f", work.empty() ? "" : "; ",
				again ? -1ll : static_cast<long long>(b.pictures - a.pictures), double(b.ms), again ? -1. : b.faces - a.faces);
			work += one;
		}
		logLine("the NPU crashed: the chip before it: %s | hardware errors in Windows' log in the last minute: %d", heat.c_str(),
			npuEvents::hardwareErrors(60));
		logLine("the NPU crashed: its work in the last 12 seconds, a second at a time (pictures x ms each + ms for the faces; -1 = the helper began anew): %s", work.c_str());
	}
}

// the power the chip's parts take, and how fast the processor really runs: "utility" is its work, "time" how long it is
// busy, so their quotient is its speed (its clock's counter says 4 GHz even at half speed). For the log, every ten seconds.
static void logPower()
{
	static PDH_HQUERY query;
	static PDH_HCOUNTER power, utility, time;
	static bool opened = false;
	if (!opened) {
		opened = true;
		if (PdhOpenQueryW(nullptr, 0, &query)) query = nullptr;
		else if (PdhAddEnglishCounterW(query, L"\\Energy Meter(*)\\Power", 0, &power) || PdhAddEnglishCounterW(query,
			L"\\Processor Information(_Total)\\% Processor Utility", 0, &utility) ||
			PdhAddEnglishCounterW(query, L"\\Processor Information(_Total)\\% Processor Time", 0, &time)) {
			PdhCloseQuery(query);
			query = nullptr;
			logLine("power: Windows does not tell on this computer");
		}
		if (query) PdhCollectQueryData(query);
		return;
	}
	if (!query || PdhCollectQueryData(query)) return;
	double chip = -1, slow = 0, fast = 0, card = 0, npuPower = 0;
	for (const auto &[name, milliwatts] : namedValues(power)) {
		const double w = milliwatts / 1000;
		if (!_wcsicmp(name.c_str(), L"soc")) chip = w;
		else if (!_wcsicmp(name.c_str(), L"cpu_cluster_0")) slow = w;
		else if (!_wcsicmp(name.c_str(), L"cpu_cluster_1")) fast = w;
		else if (!_wcsicmp(name.c_str(), L"gpu")) card = w;
		else if (!_wcsicmp(name.c_str(), L"npu")) npuPower = w;
	}
	PDH_FMT_COUNTERVALUE u{}, t{};
	if (chip < 0 || PdhGetFormattedCounterValue(utility, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, nullptr, &u)
		|| PdhGetFormattedCounterValue(time, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, nullptr, &t)) return;
	logLine("power: the chip %.1f W: the processor %.1f (slow cores %.1f, fast %.1f), the card %.1f, the NPU %.1f | the processor runs at %.0f %% of its speed, busy %.0f %%",
		chip, slow + fast, slow, fast, card, npuPower, t.doubleValue > 1 ? 100 * u.doubleValue / t.doubleValue : 0, t.doubleValue);
}

static DWORD WINAPI watch(LPVOID)
{
	bool first = true;
	static npuEvents::Listener windows;
	if (!windows.start()) logLine("Windows' log cannot be listened to (%lu): a crash of the NPU will not be told", GetLastError());
	for (unsigned second = 0;; Sleep(1000), ++second) {
		const bool shown = overlay::menuOpen() || settings::corner;
		if (shown || second % 10 == 0) readHeat();
		if (second % 5 == 0) frames::moveThreads(), logThreads();
		if (second % 10 == 0) logPower(), rest::report();
		keepSecond();
		logNpuEvents(windows);
		if (second % 10 == 0 && warmestLog >= 0) {
			char held[192] = "no heat limit";
			if (chipLowLog < 100 || chipWhyLog) std::snprintf(held, sizeof held, "held back for heat to %d %% (reasons %d)", chipLowLog, chipWhyLog);
			else if (zoneLowLog < 100) std::snprintf(held, sizeof held, "HELD BACK for heat (zone %.64ls %d C at %d %%, reasons %d)",
				zoneNameLog.c_str(), zoneTempLog, zoneLowLog, zoneWhyLog);
			else if (zoneWhyLog) std::snprintf(held, sizeof held, "no chip limit (zone %.64ls %d C, reasons %d)", zoneNameLog.c_str(), zoneTempLog, zoneWhyLog);
			logLine("chip: %d C at the warmest, %s | CPU clock %d %% | NPU %.1f ms per picture, fastest %.1f", warmestLog, held,
				int(cpuClock), double(upscaler::npuNow), double(upscaler::npuBest));
			warmestLog = -1;
			chipLowLog = 100;
			chipWhyLog = 0;
			zoneLowLog = 100;
			zoneTempLog = -1;
			zoneWhyLog = 0;
			zoneNameLog.clear();
		}
		if (!shown) {
			cpu = gpu = npu = -1;
			npuOwn = -1;
			cardTime::busyPercent(-1);
			first = true;
			continue;
		}
		readCpu(first);
		readNpu(first);
		readGpu();
		if (npuOwn >= 0) npu = percent(npuOwn + std::max(0, int(npuOthers)));
		first = false;
	}
}
void start()
{
	if (HANDLE thread = CreateThread(nullptr, 0, watch, nullptr, 0, nullptr)) CloseHandle(thread);
}

}
