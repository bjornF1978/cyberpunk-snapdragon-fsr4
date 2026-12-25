// The waiting threads (src/dll/rest.cpp) against a copy of the game's own way of handing out jobs: the same steps as in
// the game's code, a load like the benchmark's (2,600 jobs a picture, 25 us each), first as the game does it, then ours.
#include "../src/dll/rest.h"
#include <pdh.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <thread>
#include <vector>
#pragma comment(lib, "pdh.lib")
#pragma comment(lib, "winmm.lib")
#include <mmsystem.h>
#pragma warning(disable: 4324)                 // apart on purpose: each in cache lines of its own
#include <intrin.h>

static double us() { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return double(t.QuadPart) / double(f.QuadPart) * 1e6; }
struct Job { void (*run)(void *); void *data; rest::Group *group; };
static struct {
	alignas(128) std::atomic<unsigned long long> pushed{0};
	alignas(128) std::atomic<unsigned long long> ready{0};
	alignas(128) std::atomic<unsigned long long> head{0};
	alignas(128) volatile long count = 0;
	HANDLE semaphore = nullptr;
	int rounds = 0x2800;
	Job ring[16384];
} q;
static bool oursWorkers, oursMain;
static std::atomic<bool> quit{false};
static std::atomic<long long> ran{0}, releases{0};
// A group, and what comes when it is done: a job to hand out (before[0] is 1), or another group that waits for it (2), whose count
// the game takes down within the same call. blind: only looking at the group counted down first, which is not enough.
struct Pass : rest::Group { Job next; rest::Group *waits; };
static bool blind;
static rest::Group *volatile waited;                           // by the main thread
static void push(const Job &j);
static void finish(rest::Group *g, bool worker = false)
{
	if (!g) return;
	const int what = g->before[0];
	const Job next = what == 1 ? static_cast<Pass *>(g)->next : Job{};
	rest::Group *const waits = what == 2 ? static_cast<Pass *>(g)->waits : nullptr;
	if (worker) rest::keep();
	if (!InterlockedDecrement(&g->left)) {
		if (what == 1) push(next);
		if (waits) InterlockedDecrement(&waits->left);
	}
	if (oursMain && (!blind || g == waited)) rest::countedDown();
	if (worker) rest::handedOn();
}
static void push(const Job &j)
{
	const unsigned long long t = q.pushed++;
	q.ring[t & 16383] = j;
	for (int spin = 0; q.ready != t;) if (++spin > 0x2800) spin = 0, SwitchToThread();
	++q.ready;
	if (InterlockedIncrement(&q.count) - 1 < 0) {
		if (oursWorkers) rest::handOut(1);
		else ++releases, ReleaseSemaphore(q.semaphore, 1, nullptr);
	}
}
static void get(Job &j) { for (;;) { unsigned long long h = q.head; if (h >= q.ready) continue; j = q.ring[h & 16383]; if (q.head.compare_exchange_strong(h, h + 1)) return; } }
static void fetch(Job &j)
{
	for (int left = q.rounds;; --left) {
		const long c = q.count;
		if (c > 0 && InterlockedCompareExchange(&q.count, c - 1, c) == c) return get(j);
		if (left <= 0) break;
	}
	if (InterlockedDecrement(&q.count) + 1 < 1) { if (oursWorkers) rest::workerWaits(q.semaphore); else WaitForSingleObject(q.semaphore, INFINITE); }
	get(j);
}
static bool tryFetch(Job &j)
{
	const long c = q.count;
	if (c <= 0 || InterlockedCompareExchange(&q.count, c - 1, c) != c) return false;
	get(j);
	return true;
}
static void waitFor(rest::Group *g)
{
	MSG m;
	waited = g;
	while (g->left) {
		Job j;
		if (tryFetch(j)) { j.run(j.data); finish(j.group); ++ran; continue; }
		LARGE_INTEGER t;
		QueryPerformanceCounter(&t);
		PeekMessageW(&m, nullptr, 0, 0, PM_QS_SENDMESSAGE | PM_NOYIELD);
		if (oursMain) rest::mainWaits(g);
	}
}
static double rounds = 95;                                     // of the loop in a microsecond, on a fast core
static void work(double microseconds) { volatile double x = 1; for (int i = int(microseconds * rounds); i > 0; --i) x = x * 1.0000001 + 0.0000001; }       // so much work, however fast the core is
static void some(void *p) { work(double(reinterpret_cast<uintptr_t>(p)) / 16); }
static void *length(double microseconds) { return reinterpret_cast<void *>(uintptr_t(microseconds * 16)); }

// The drawing: passes after one another, each some jobs; the last job of a pass hands out the next.
struct Drawing { rest::Group all; Pass piece; int pass = 0, passes = 0; std::mt19937 dice; };
static double jobTime(std::mt19937 &d) { return std::min(-std::log(std::uniform_real_distribution<>(1e-4, 1)(d)) * 22, 400.); }
static void drawPass(void *p)                                 // all is counted down once, by the last pass
{
	Drawing *d = static_cast<Drawing *>(p);
	if (++d->pass > d->passes) return finish(&d->all);
	const int n = d->pass % 3 == 0 ? 1 : int(std::exp(std::uniform_real_distribution<>(0, 5)(d->dice)));      // often only one job follows another
	d->piece.before[0] = 1;
	d->piece.next = {drawPass, d, nullptr};
	d->piece.left = n;
	for (int i = 0; i < n; ++i) push({some, length(jobTime(d->dice)), &d->piece});
}
static int workers = 11;
static void workerThread() { while (!quit) { Job j; fetch(j); if (j.run) j.run(j.data); finish(j.group, true); ++ran; } }

// The card: the main thread waits for the picture before the last to be shown, through a group as in the game.
static struct { std::atomic<rest::Group *> next{nullptr}; double at = 0; HANDLE go = CreateEventW(nullptr, FALSE, FALSE, nullptr); } card;
static void cardThread()
{
	const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
	while (WaitForSingleObject(card.go, INFINITE) == WAIT_OBJECT_0 && !quit) {
		rest::Group *g = card.next.exchange(nullptr);
		if (!g) continue;
		const double wait = card.at - us();
		if (wait > 50) { LARGE_INTEGER t; t.QuadPart = -LONGLONG(wait * 10); SetWaitableTimer(timer, &t, 0, nullptr, nullptr, FALSE); WaitForSingleObject(timer, 100); }
		finish(g);
	}
	CloseHandle(timer);
}

struct Result { double ms, processor, watts, slept; long long wakes; };
static double processorMs() { FILETIME a, b, k, u; GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u); const auto n = [](FILETIME f) { return double((ULONGLONG(f.dwHighDateTime) << 32) + f.dwLowDateTime) / 1e4; }; return n(k) + n(u); }
static PDH_HQUERY query;
static PDH_HCOUNTER counter[2];
static double watts() { PdhCollectQueryData(query); double w = 0; for (auto c : counter) { PDH_FMT_COUNTERVALUE v{}; PdhGetFormattedCounterValue(c, PDH_FMT_DOUBLE, nullptr, &v); w += v.doubleValue / 1000; } return w; }

static Result play(double seconds, double least, unsigned seed)      // least: a picture takes at least so long, as when the card is the limit
{
	std::mt19937 dice(seed);
	Drawing two[2];
	for (auto &d : two) d.all.left = 0, d.dice.seed(seed + 7), d.passes = 95;
	watts();
	const double start = us(), before = processorMs();
	const long long wakes = releases + rest::counts().woken + rest::counts().forNothing;
	double picture = start;
	int n = 0;
	for (; us() - start < seconds * 1e6; ++n) {
		Drawing &d = two[n & 1];
		waitFor(&d.all);                                         // two pictures ago
		d.pass = 0;
		d.all.left = 1;
		push({drawPass, &d, nullptr});
		for (int k = 0; k < 22; ++k) {
			work(110);
			rest::Group g{};
			Pass inner{};
			g.left = 1;
			inner.before[0] = 2;
			inner.waits = &g;
			const int jobs = k % 7 == 3 ? 1 : int(std::exp(std::uniform_real_distribution<>(0, 4.8)(dice)));
			inner.left = jobs;
			for (int i = 0; i < jobs; ++i) push({some, length(jobTime(dice) * (jobs == 1 ? 12 : 1)), &inner});
			waitFor(&g);
		}
		if (least) {
			picture = std::max(picture + least * 1000, us() - 2000);
			rest::Group shown{};
			shown.left = 1;
			card.at = picture;
			card.next = &shown;
			SetEvent(card.go);
			waitFor(&shown);
		}
	}
	for (auto &d : two) waitFor(&d.all);
	const double took = (us() - start) / 1000;
	return {took / n, (processorMs() - before) / n, watts(), 0, (releases + rest::counts().woken + rest::counts().forNothing - wakes) / n};
}

int main(int argc, char **argv)
{
	const double seconds = argc > 1 ? atof(argv[1]) : 2;
	const int only = argc > 2 ? atoi(argv[2]) : -1;
	if (argc > 3) rest::ways.spin = atoi(argv[3]);
	if (argc > 4) rest::ways.standing = atoi(argv[4]);
	if (argc > 5) rest::ways.waking = atoi(argv[5]);
	timeBeginPeriod(1);
	setvbuf(stdout, nullptr, _IONBF, 0);
	PdhOpenQueryW(nullptr, 0, &query);
	PdhAddEnglishCounterW(query, L"\\Energy Meter(cpu_cluster_0)\\Power", 0, &counter[0]);
	PdhAddEnglishCounterW(query, L"\\Energy Meter(cpu_cluster_1)\\Power", 0, &counter[1]);
	q.semaphore = CreateSemaphoreW(nullptr, 0, 0x7fffffff, nullptr);
	rest::look(&q.count);
	{
		double best = 1e9;
		SetThreadAffinityMask(GetCurrentThread(), 0xFC0);
		for (int i = 0; i < 30; ++i) { const double a = us(); work(1000); best = std::min(best, us() - a); }
		SetThreadAffinityMask(GetCurrentThread(), 0xFFF);
		rounds *= 1000 / best;
		printf("%.0f rounds a microsecond\n", rounds);
	}
	const char *names[] = {"as the game does it", "the workers ours", "the main thread ours", "both ours", "ours, own not kept", "the link not seen"};
	int wrong = 0;
	Result base[2]{};
	for (int mode = 0; mode < 6; ++mode) {
		if (only >= 0 && mode != only) continue;
		oursWorkers = mode == 1 || mode >= 3;
		oursMain = mode >= 2;
		rest::ways.own = mode != 4;
		rest::ways.early = mode == 5 ? 0 : 1;
		blind = mode == 5;
		rest::ways.help = mode == 5 ? 0 : 4;
		q.rounds = oursWorkers ? 0 : 0x2800;
		quit = false;
		std::vector<std::thread> all;
		for (int i = 0; i < workers; ++i) all.emplace_back(workerThread);
		all.emplace_back(cardThread);
		Sleep(200);
		play(0.5, 0, 1);
		for (int limited = 0; limited < 2; ++limited) {
			const rest::Counts a = rest::counts();
			const long long jobsBefore = ran;
			const Result r = play(seconds, limited ? 19 : 0, 2);
			const rest::Counts b = rest::counts();
			if (!mode) base[limited] = r;
			const double n = seconds * 1000 / r.ms;
			printf("%-22s %-15s %6.2f ms a picture, processor %6.1f ms, %4.1f W, %4lld wakes, %5.0f jobs", names[mode], limited ? "(52 a second)" : "(all it can)", r.ms, r.processor, r.watts, r.wakes, double(ran - jobsBefore) / n);
			if (oursWorkers) printf(" | at once %.0f, standing by %.0f, woken %.0f, for nothing %.0f, on by itself %.0f, stood by %.1f ms", double(b.atOnce - a.atOnce) / n, double(b.standing - a.standing) / n, double(b.woken - a.woken) / n, double(b.forNothing - a.forNothing) / n, double(b.kept - a.kept) / n, (b.stoodBy - a.stoodBy) / n);
			if (oursMain) printf(" | main: %.0f waits, %.0f sleeps, asleep %.1f ms, awake %.1f, late %.1f, over %.1f, to help %.1f, on again %.0f us after, slept on %.2f", double(b.mainWaits - a.mainWaits) / n, double(b.mainSleeps - a.mainSleeps) / n, (b.mainAsleep - a.mainAsleep) / n, (b.mainAwake - a.mainAwake) / n, double(b.mainLate - a.mainLate) / n, double(b.early - a.early) / n, double(b.toHelp - a.toHelp) / n, b.ends > a.ends ? (b.lateBy - a.lateBy) * 1000 / double(b.ends - a.ends) : 0., double(b.missed - a.missed) / n);
			if (oursMain && (mode == 5 ? limited && double(b.missed - a.missed) / n < 1 : double(b.missed - a.missed) / n > .3)) printf(mode == 5 ? "\nWRONG: the test does not see it when the main thread sleeps on" : "\nWRONG: the main thread sleeps on when its wait is over"), ++wrong;
			printf("\n");
		}
		quit = true;
		for (int i = 0; i < workers; ++i) push({nullptr, nullptr, nullptr});
		SetEvent(card.go);
		for (auto &t : all) t.join();
		if (q.count != 0 || q.head != q.pushed) printf("WRONG: %ld left in the count, %llu jobs never run\n", q.count, q.pushed - q.head), ++wrong;
	}
	printf(wrong ? "%d WRONG\n" : "all right\n", wrong);
	return wrong ? 1 : 0;
}
