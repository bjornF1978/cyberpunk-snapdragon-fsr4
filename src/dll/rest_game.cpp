// where the game waits for its jobs and hands them out; what is done there is in rest.cpp.
// Everything is checked against the game's code first: in another version of the game nothing is touched.
#include "mod.h"
#include "frames.h"
#include "rest.h"
#include <intrin.h>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <cstdlib>
#include <utility>

extern "C" {
void *restWaitingPlace = nullptr;                          // where the main thread's question for messages returns to
void *restPeekMessage = nullptr;                           // our usual peekMessageW
BOOL WINAPI restMainWaits(const rest::Group *group);
}

namespace rest {

// Places in Cyberpunk2077.exe, counted from its beginning.
constexpr DWORD kWaitingReturn = 0x381071D, kWorkerReturn = 0x38117B5, kHandReturn = 0x3810031, kHandBackReturn = 0x3811CB7;
constexpr DWORD kCountdown = 0x380FD20, kCountdownCalls[] = {0x380FC2A, 0x380C75D};
constexpr DWORD kJobSystem = 0x4FD3CF8, kSpare = 0x4C0, kRounds = 0x500;
struct Known { DWORD at; unsigned char bytes[16]; int count; };
static const Known known[] = {
	// the main thread's question, then the group's count
	{0x3810711, {0x48, 0x8d, 0x4d, 0xe7, 0x33, 0xd2, 0xff, 0x15, 0x83, 0xf4, 0xa4, 0x00, 0x41, 0x8b, 0x47, 0x18}, 16},
	{0x38117A3, {0x48, 0x8b, 0x8b, 0x88, 0x04, 0x00, 0x00, 0xba, 0xff, 0xff, 0xff, 0xff, 0xff, 0x15, 0x4b, 0xdf}, 16},      // a worker goes to wait
	{0x3810018, {0x49, 0x8b, 0x8e, 0x88, 0x04, 0x00, 0x00, 0xf7, 0xd8, 0x3b, 0xc5, 0x0f, 0x4c, 0xe8, 0x45, 0x33}, 16},      // a job handed out
	{0x381002B, {0xff, 0x15, 0xc7, 0xf6, 0xa4, 0x00}, 6},
	{0x3811CB1, {0xff, 0x15}, 2},                                                                                          // one handed back
	{0x380FD20, {0x4c, 0x8b, 0xdc, 0x57, 0x41, 0x56, 0x48, 0x83, 0xec, 0x78, 0x48, 0x8b, 0xfa, 0x4c, 0x8b, 0xf1}, 16},      // a group's count goes down
	{0x380FC27, {0x48, 0x8b, 0xce, 0xe8, 0xf1, 0x00, 0x00, 0x00}, 8},
	{0x380C75D, {0xe8, 0xbe, 0x35, 0x00, 0x00}, 5},
	// the function that runs a job, and its place on the stack
	{0x380FB40, {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x18, 0x56, 0x57, 0x41, 0x54, 0x41, 0x56}, 16},
	{0x380FB50, {0x41, 0x57, 0x48, 0x81, 0xec, 0xc0, 0x00, 0x00, 0x00}, 9},
	// the worker's loop has the worker in rbx
	{0x3812DA6, {0x48, 0x8b, 0x4b, 0x40}, 4},
	{0x3812CB0, {0x44, 0x8b, 0x83, 0x94, 0x00, 0x00, 0x00}, 7},
	{0x3812DE7, {0xe8, 0x54, 0xcd, 0xff, 0xff}, 5}};

static unsigned char *exe;
static bool on = false;
bool installed() { return on; }

using Countdown = void(__fastcall *)(void *, Group *);
static Countdown countdownOriginal;
static void __fastcall countdown(void *system, Group *group)
{
	countdownOriginal(system, group);
	countedDown();
}
// The same after a job. Is this a worker that goes straight on to look for the next one? Then the function that ran the job
// (0x380FB40: five registers and 0xC0 bytes on the stack) returns to the worker's own loop, and the worker (rbx there, kept
// beside that return address) has no jobs of its own set aside.
constexpr DWORD kWorkerLoop = 0x3812DEC, kSetAside = 0x94;
static void __fastcall countdownAfterJob(void *system, Group *group)
{
	const auto *frame = reinterpret_cast<unsigned char *const *>(static_cast<unsigned char *>(_AddressOfReturnAddress()) + 8 + 0xE8);
	const bool straightOn = frame[0] == exe + kWorkerLoop && *reinterpret_cast<const int *>(frame[1] + kSetAside) == 0;
	if (straightOn) keep();
	countdownOriginal(system, group);
	countedDown();
	if (straightOn) handedOn();
}

static void ownRounds(int rounds)                          // how often the game looks itself before a worker comes to us
{
	if (auto *system = *reinterpret_cast<unsigned char **>(exe + kJobSystem)) *reinterpret_cast<volatile int *>(system + kRounds) = rounds;
}

DWORD WINAPI waitForSingleObject(HANDLE h, DWORD milliseconds)
{
	if (_ReturnAddress() != exe + kWorkerReturn || !on || !ways.workers) return WaitForSingleObject(h, milliseconds);
	static bool told = false;
	if (!told && *reinterpret_cast<unsigned char **>(exe + kJobSystem)) {
		told = true;
		ownRounds(0);
	}
	workerWaits(h);
	return WAIT_OBJECT_0;
}
BOOL WINAPI releaseSemaphore(HANDLE h, LONG jobs, LPLONG before)
{
	const void *from = _ReturnAddress();
	if ((from != exe + kHandReturn && from != exe + kHandBackReturn) || !on || !ways.workers) return ReleaseSemaphore(h, jobs, before);
	handOut(jobs);
	return TRUE;
}

void shown() { ++pictures; }

// A few bytes of code near the game's, which a call there can reach.
unsigned char *near4K(unsigned char *place)
{
	SYSTEM_INFO info;
	GetSystemInfo(&info);
	for (unsigned char *p = place; p < place + 0x70000000;) {
		MEMORY_BASIC_INFORMATION m;
		if (!VirtualQuery(p, &m, sizeof m)) return nullptr;
		if (m.State == MEM_FREE) {
			auto *start = reinterpret_cast<unsigned char *>((reinterpret_cast<ULONG_PTR>(m.BaseAddress) + info.dwAllocationGranularity - 1) & ~ULONG_PTR(info.dwAllocationGranularity - 1));
			if (start + 4096 <= static_cast<unsigned char *>(m.BaseAddress) + m.RegionSize)
				if (void *got = VirtualAlloc(start, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)) return static_cast<unsigned char *>(got);
		}
		p = static_cast<unsigned char *>(m.BaseAddress) + m.RegionSize;
	}
	return nullptr;
}

void install()
{
	if (testMode() || (!ways.main && !ways.workers)) return;
	exe = reinterpret_cast<unsigned char *>(GetModuleHandleW(nullptr));
	const auto *headers = reinterpret_cast<IMAGE_NT_HEADERS64 *>(exe + reinterpret_cast<IMAGE_DOS_HEADER *>(exe)->e_lfanew);
	bool same = headers->OptionalHeader.SizeOfImage > kJobSystem + 8;
	for (const Known &k : known) same = same && !memcmp(exe + k.at, k.bytes, k.count);
	if (!same) {
		logLine("waiting threads: this is not the game's version 2.51, left as they are");
		return;
	}
	if (ways.main) {
		unsigned char *stub = near4K(exe + headers->OptionalHeader.SizeOfImage);
		if (!stub) {
			logLine("waiting threads: no room near the game, left as they are");
			return;
		}
		countdownOriginal = reinterpret_cast<Countdown>(exe + kCountdown);
		const unsigned char jump[] = {0xff, 0x25, 0, 0, 0, 0};     // to the address that follows
		const Countdown to[] = {&countdownAfterJob, &countdown};   // in the order of kCountdownCalls
		for (int i = 0; i < 2; ++i) {
			memcpy(stub + 16 * i, jump, sizeof jump);
			memcpy(stub + 16 * i + sizeof jump, &to[i], sizeof to[i]);
		}
		DWORD before;
		VirtualProtect(stub, 4096, PAGE_EXECUTE_READ, &before);
		FlushInstructionCache(GetCurrentProcess(), stub, 4096);
		for (int i = 0; i < 2; ++i) {
			const DWORD call = kCountdownCalls[i];
			const int distance = int(stub + 16 * i - (exe + call + 5));
			if (!VirtualProtect(exe + call, 5, PAGE_EXECUTE_READWRITE, &before)) continue;
			memcpy(exe + call + 1, &distance, sizeof distance);
			VirtualProtect(exe + call, 5, before, &before);
			FlushInstructionCache(GetCurrentProcess(), exe + call, 5);
		}
		restWaitingPlace = exe + kWaitingReturn;
	}
	on = true;
	logLine("waiting threads: the main thread %s, the workers %s (%d us, %d standing by, %d on their way)",
		ways.main ? "sleeps" : "as before", ways.workers ? "ours" : "as before", int(ways.spin), int(ways.standing), int(ways.waking));
}

static const volatile long *spareOfTheGame()
{
	static const volatile long *found;
	if (!found && exe)
		if (auto *system = *reinterpret_cast<unsigned char **>(exe + kJobSystem)) found = reinterpret_cast<const volatile long *>(system + kSpare);
	return found;
}

// For the log, every ten seconds.
std::atomic<unsigned> pictures{0};
void report()
{
	static Counts a;
	static unsigned picturesBefore = 0;
	static ULONGLONG at = 0;
	if (!on) return;
	const Counts b = counts();
	const unsigned now = pictures;
	const ULONGLONG time = GetTickCount64();
	const double n = now - picturesBefore, s = double(time - at) / 1000;
	if (at && n >= 10 && s > 1) {
		const auto each = [n](long long before, long long after) { return double(after - before) / n; };
		logLine("waiting threads, a picture (%.1f a second): the workers: %.0f waits: %.0f got a job at once, %.0f standing by, %.0f woken,"
			" %.0f woken for nothing, %.0f times went on by itself, stood by %.2f ms | the main thread: %.0f waits, asleep %.1f ms in %.0f sleeps,"
			" awake %.2f ms, woken %.1f times when its wait was over and %.1f to help, %.1f times late to help, on its way again %.0f us after the last job, %.2f times slept on",
			n / s, each(a.atOnce + a.standing + a.woken, b.atOnce + b.standing + b.woken), each(a.atOnce, b.atOnce), each(a.standing,
				b.standing), each(a.woken, b.woken), each(a.forNothing, b.forNothing), each(a.kept, b.kept), (b.stoodBy - a.stoodBy) / n,
			each(a.mainWaits, b.mainWaits), (b.mainAsleep - a.mainAsleep) / n, each(a.mainSleeps, b.mainSleeps),
				(b.mainAwake - a.mainAwake) / n, each(a.early, b.early), each(a.toHelp, b.toHelp), each(a.mainLate, b.mainLate),
				b.ends > a.ends ? (b.lateBy - a.lateBy) * 1000 / double(b.ends - a.ends) : 0., each(a.missed, b.missed));
	}
	a = b;
	picturesBefore = now;
	at = time;
}

}

extern "C" BOOL WINAPI restMainWaits(const rest::Group *group)
{
	MSG m;
	const BOOL result = PeekMessageW(&m, nullptr, 0, 0, PM_QS_SENDMESSAGE | PM_NOYIELD);      // as the game asks: what other threads have sent it
	rest::look(rest::spareOfTheGame());
	if (rest::ways.main.load(std::memory_order_relaxed)) rest::mainWaits(group);
	return result;
}
