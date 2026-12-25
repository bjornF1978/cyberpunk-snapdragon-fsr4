// the game's threads that wait.
//
// Cyberpunk 2077 cuts its work into some 2,600 small jobs a picture for 11 worker threads; one job takes 25 millionths
// of a second. Two things around that cost the processor much and give nothing:
//  1. The main thread waits for jobs more than half of its time, and asks Windows for messages all the while, as fast as
//     the core can go. Here it sleeps instead, and the worker that does the last job wakes it.
//  2. A job that is handed out while any worker sleeps always goes to a sleeping one, through Windows: 44,000 times a
//     second. A worker that has just finished and looks for more never gets it. Here whoever is awake takes it, one
//     stands by for a moment, and the others are only woken when nobody is looking.
// The game asks Windows for both through its import table, so we can answer in Windows' place. The game's own counting
// stays as it is: a worker that has gone to wait comes back for exactly one job handed out.
#include "rest.h"
#include <intrin.h>
#include <algorithm>
#include <climits>
#pragma warning(disable: 4324)                 // apart on purpose: each in cache lines of its own

namespace rest {

Ways ways;

constexpr int kMost = 64;                      // workers
constexpr DWORD kLookAgain = 250;              // ms: a sleeper looks for itself now and then, should a wake ever be lost
struct alignas(128) Worker {
	HANDLE bed = nullptr, thread = nullptr;    // the event it sleeps on: a wake costs 4 to 5 us, with WaitOnAddress 7 to 9
	long long atOnce = 0, standing = 0, woken = 0, forNothing = 0, kept = 0, sleeps = 0, stoodBy = 0;      // its own counts
};
static Worker workers[kMost];
static std::atomic<int> known{0};
alignas(128) static std::atomic<int> jobs{0};              // handed out, not yet taken
alignas(128) static std::atomic<int> looking{0};           // awake and looking, or on their way
alignas(128) static std::atomic<unsigned long long> sleepers{0};     // a bit each
alignas(128) static std::atomic<long long> handedOut{0};
static thread_local int self = -1, keeps = -1;            // which worker; how many jobs it has handed out since keep()

static long long ticks() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
static long long perSecond() { static const long long f = [] { LARGE_INTEGER t; QueryPerformanceFrequency(&t); return t.QuadPart; }(); return f; }
static HANDLE thisThread() { HANDLE h = nullptr; DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h, 0,
	FALSE, DUPLICATE_SAME_ACCESS); return h; }

static bool take()
{
	int n = jobs.load(std::memory_order_relaxed);
	while (n > 0)
		if (jobs.compare_exchange_weak(n, n - 1)) return true;
	return false;
}

// Whoever takes a sleeper's bit away must wake it: one bit, one SetEvent.
static void wakeOne(unsigned long who)
{
	looking.fetch_add(1);
	SetEvent(workers[who].bed);
}
// Enough of them awake for the jobs that lie there? They wake the next ones themselves when they have arrived.
static void wake(int kept = 0)
{
	for (;;) {
		const int on = looking.load();
		if (jobs.load() - kept <= on || on >= ways.waking.load(std::memory_order_relaxed)) return;
		const unsigned long long all = sleepers.load();
		unsigned long who;
		if (!_BitScanForward64(&who, all)) return;             // all are at work: the first to finish takes it
		if (sleepers.fetch_and(~(1ull << who)) & (1ull << who)) wakeOne(who);
	}
}

void handOut(int n)
{
	handedOut.fetch_add(n, std::memory_order_relaxed);
	jobs.fetch_add(n);
	if (keeps < 0) wake();
	else keeps += n;
}

// Often a worker ends the last job of a group, hands out the next one and is free itself a moment later: it takes it.
void keep() { if (self >= 0 && self < kMost && ways.own.load(std::memory_order_relaxed)) keeps = 0; }
void handedOn()
{
	if (keeps < 0) return;
	const int n = keeps;
	keeps = -1;
	if (!n) return;
	++workers[self].kept;
	wake(1);
}

// Awake for a moment, as one of those who look (counted by the caller).
static bool standBy(Worker &me)
{
	const long long start = ticks(), end = start + perSecond() * ways.spin.load(std::memory_order_relaxed) / 1000000;
	long long now = start;
	bool got = false;
	do {
		for (int i = 0; i < 24 && !got; ++i) {
			if (jobs.load(std::memory_order_relaxed) > 0 && take()) got = true;
			else _mm_pause();
		}
		now = ticks();
	} while (!got && now < end);
	me.stoodBy += now - start;
	return got;
}

static void ours(Worker &me, unsigned long long mine, HANDLE games)
{
	if (take()) {
		++me.atOnce;
		return;
	}
	const int standing = ways.standing.load(std::memory_order_relaxed);
	const bool may = ways.spin.load(std::memory_order_relaxed) > 0;
	bool counted = false;                                      // among those who look
	if (may && looking.load() < standing) {
		looking.fetch_add(1);
		counted = true;
	}
	for (bool first = true;; first = false) {
		if (counted) {
			const bool lying = !first && take();
			const bool got = lying || (may && looking.load() <= std::max(standing, 1) && standBy(me));
			looking.fetch_sub(1);
			if (got) {
				++(first || !lying ? me.standing : me.woken);
				wake();                                            // more of them lie there?
				return;
			}
			if (!first) ++me.forNothing;
		}
		sleepers.fetch_or(mine);
		++me.sleeps;
		for (bool late = false;; late = true) {
			const bool there = jobs.load() > 0;                                          // one that came while we lay down, or a wake that was lost
			const bool real = late && !there && WaitForSingleObject(games, 0) == WAIT_OBJECT_0;      // from a place we do not know
			if (there || real) {
				if (sleepers.fetch_and(~mine) & mine) {              // nobody is waking us: up by ourselves
					if (real) return;
					looking.fetch_add(1);
					break;
				}
				if (real) ReleaseSemaphore(games, 1, nullptr);       // a job waits for us as well: this one is the next one's
			}
			if (WaitForSingleObject(me.bed, kLookAgain) == WAIT_OBJECT_0) break;      // woken, and counted by the one who did it
		}
		counted = true;
	}
}
void workerWaits(HANDLE games)
{
	if (self < 0) {
		self = known.fetch_add(1);
		if (self < kMost) {
			workers[self].bed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
			workers[self].thread = thisThread();
		}
	}
	if (self >= kMost || !workers[self].bed) {                 // never seen: the game has 11
		while (!take() && WaitForSingleObject(games, 1) != WAIT_OBJECT_0);
		return;
	}
	ours(workers[self], 1ull << self, games);
}

// The main thread ----------------------------------------------------------------------------------------------------

alignas(128) static std::atomic<const Group *> waitsFor{nullptr};      // asleep, for this group
static std::atomic<long> wakeAt{0};                            // woken when so many of its jobs are left
static std::atomic<long long> doneAt{0}, wokenEarly{0}, wokenToHelp{0};
static HANDLE mainBed, mainThread;
static const volatile long *spareJobs;                         // above 0: more jobs than waiting workers, the main thread helps
static struct { long long waits, sleeps, late, asleep, awake, ends, lateBy, missed; const Group *last; long long at; bool nothing; } mine;

void look(const volatile long *spare) { spareJobs = spare; }
static bool toHelp() { return spareJobs && *spareJobs > 0; }

void mainWaits(const Group *group)
{
	if (!mainBed) {
		mainThread = thisThread();
		mainBed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		if (!mainBed) return;
	}
	const long long start = ticks();
	const bool again = group == mine.last && start - mine.at < perSecond() / 5000;
	if (!again) ++mine.waits;
	mine.last = group;
	// Awake for a moment first; not after a sleep in which nothing happened, it only let the game look at its messages.
	const long long end = again && mine.nothing ? start : start + perSecond() * ways.spin.load(std::memory_order_relaxed) / 1000000;
	mine.nothing = false;
	long long now = start;
	bool done = false;
	do {
		for (int i = 0; i < 24 && !done; ++i) {
			done = group->left <= 0 || toHelp();
			if (!done) _mm_pause();
		}
		now = ticks();
	} while (!done && now < end);
	mine.awake += now - start;
	mine.at = now;
	if (done) return;

	const long left = group->left;
	if (left <= 0) return;
	wakeAt.store(std::min<long>(ways.early.load(std::memory_order_relaxed), left - 1));
	doneAt.store(0);
	waitsFor.store(group);
	if (group->left > wakeAt.load() && !toHelp()) {
		++mine.sleeps;
		mine.nothing = WaitForSingleObject(mainBed, 1) != WAIT_OBJECT_0;
		if (mine.nothing && toHelp()) ++mine.late;
	}
	waitsFor.store(nullptr);
	mine.at = ticks();
	mine.asleep += mine.at - now;
	if (group->left <= 0) {                                        // how long after the last job?
		const long long at = doneAt.load();
		++mine.ends;
		if (at) mine.lateBy += mine.at - at;
		if (mine.nothing && !at) ++mine.missed;                      // done, and no count-down told us: must not happen
	}
}

static long leftOf(const Group *group)                         // it may be gone the moment the main thread has seen it
{
	__try { return group->left; }
	__except (EXCEPTION_EXECUTE_HANDLER) { return LONG_MAX; }
}

// After each count-down of any group. It is the group the main thread waits for that is looked at, not the one just counted down:
// when a group is done the game goes on within the same call to those that wait for it, and the main thread's is always such a
// one; otherwise it would sleep on for up to a millisecond when its wait is over.
// It is also woken when jobs lie there that no worker has time for: awake, as the game has it, it would have taken one.
// One wake too many does no harm: the main thread looks for itself.
void countedDown()
{
	const Group *const sleeps = waitsFor.load();
	if (!sleeps) return;
	const long left = leftOf(sleeps);
	if (left <= 0) {
		long long none = 0;
		doneAt.compare_exchange_strong(none, ticks());
	}
	const bool done = left <= wakeAt.load();
	if (!done) {
		const int many = ways.help.load(std::memory_order_relaxed);
		if (many <= 0 || !spareJobs || *spareJobs < many) return;
	}
	if (!waitsFor.exchange(nullptr)) return;                       // another one does it
	SetEvent(mainBed);
	(done ? wokenEarly : wokenToHelp).fetch_add(1, std::memory_order_relaxed);
}

Counts counts()
{
	Counts c{};
	const double ms = 1000.0 / double(perSecond());
	c.handed = handedOut.load(std::memory_order_relaxed);
	for (const Worker &w : workers) c.atOnce += w.atOnce, c.standing += w.standing, c.woken += w.woken, c.forNothing += w.forNothing,
		c.kept += w.kept, c.sleeps += w.sleeps, c.stoodBy += double(w.stoodBy) * ms;
	c.early = wokenEarly, c.toHelp = wokenToHelp, c.ends = mine.ends, c.missed = mine.missed, c.lateBy = double(mine.lateBy) * ms;
	c.mainWaits = mine.waits, c.mainSleeps = mine.sleeps, c.mainLate = mine.late;
	c.mainAsleep = double(mine.asleep) * ms, c.mainAwake = double(mine.awake) * ms;
	return c;
}

}
