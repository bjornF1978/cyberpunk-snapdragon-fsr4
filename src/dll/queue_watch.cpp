// Measuring only: the game's work on the graphics card's queues. Each picture: how many sends, signals and waits
// each kind of queue gets, the game's and ours apart. And in 60 pictures every ten seconds, how long the card stands idle
// between the sends on the queue that shows the pictures, from a time stamp before and after each send, and why: the
// game sent the next work only after the card had finished the last (the processor was late), a wait for other work came
// between, the picture changed, or only the seam between two sends. In the benchmark the card was 90-98 %
// busy and nothing explained the rest. Offline a seam costs 3-5 us and a wait for work
// still running about 45 us: Windows schedules the card itself here, as its hardware scheduling is off.
// Also how much the pictures alternate on the card (the half-rate effects take turns).
// The "delay" line: how long each step from the hand to the finished picture takes (when it is on the screen Windows tells wrongly here),
// how long the game's work lies waiting for
// the card, and how much later the game could begin on each picture without the card ever having to wait.
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <intrin.h>
#include <mutex>
#include <utility>
#include <vector>
#include "input_delay.h"
#include "effects.h"

namespace qwatch {

using QueueCall = HRESULT(STDMETHODCALLTYPE *)(ID3D12CommandQueue *, ID3D12Fence *, UINT64);
static QueueCall signalOriginal, waitOriginal;
static Execute executeOriginal;
static uintptr_t ourStart, ourEnd;                   // where npu-fsr4 lies in memory: calls from there are ours

bool fromUs(const void *address)
{
	const auto a = reinterpret_cast<uintptr_t>(address);
	return a >= ourStart && a < ourEnd;
}

static std::mutex mutex;                             // for everything below

// The counts, of every queue.
enum Kind { kDirect, kCompute, kCopy, kOther, kKinds };
static const char *const kKindNames[kKinds] = {"direct", "compute", "copy", "other"};
struct Counts { double sends, lists, signals, waits, open; };
static Counts counts[kKinds][2];                     // [kind][the game's, ours]
static struct Known { ID3D12CommandQueue *queue; Kind kind; } known[32];
static int knownCount;
static unsigned pictures;                            // shown since the last line of counts
static double presentTime;                           // ms in the game's Present, over those pictures
static ULONGLONG countsSince;

static Kind kindOf(ID3D12CommandQueue *queue)
{
	for (int i = 0; i < knownCount; ++i)
		if (known[i].queue == queue) return known[i].kind;
	const D3D12_COMMAND_LIST_TYPE t = queue->GetDesc().Type;
	const Kind k = t == D3D12_COMMAND_LIST_TYPE_DIRECT ? kDirect : t == D3D12_COMMAND_LIST_TYPE_COMPUTE ? kCompute : t == D3D12_COMMAND_LIST_TYPE_COPY ? kCopy : kOther;
	if (knownCount < int(std::size(known))) known[knownCount++] = {queue, k};
	return k;
}

// The sample: a list with a time stamp before and one after each send to the queue that shows the pictures.
constexpr UINT kSamplePictures = 60, kStamps = 16384, kPairs = 64;
enum : unsigned { kAfterPicture = 1, kAfterOpenWait = 2, kAfterWait = 4, kAfterSignal = 8, kOurs = 16 };
struct Send { UINT slot; LONGLONG cpu; unsigned flags; };
static ID3D12CommandQueue *shown;                    // the queue looked at: the one the game draws on
// with the game's frame generation on, AMD shows the pictures from a queue of its own, nearly empty: looking at that one
// made it seem that the card waited all the time. XeSS's list tells which queue the game draws on.
static ID3D12CommandQueue *drawnOn, *shownOn;        // XeSS's, and the one that shows the pictures
static ComPtr<ID3D12QueryHeap> heap;
static ComPtr<ID3D12Resource> readback;
static const UINT64 *stamps;
static ComPtr<ID3D12CommandAllocator> allocator;
static ComPtr<ID3D12GraphicsCommandList> pairs[kPairs][2], resolveList;
static ComPtr<ID3D12Fence> fence;
static UINT64 fenceValue;
static std::vector<Send> sends;
static unsigned between;                             // what came on the shown queue since its last send
static enum class Stage { idle, sampling, resolving, off } stage = Stage::idle;
static UINT used, nextPair, samplePictures;
static UINT64 gpuCalibration, cpuCalibration, gpuFrequency;
static ULONGLONG sampleSince;

// the sample's pictures, in the order they are sent. Which picture XeSS is asked for is told by its list.
struct Drawn { LONGLONG at = 0, tick = 0, tickBefore = 0; };    // XeSS asked for; the game's tick that first had its camera, and the one before
struct Shown { Drawn drawn; LONGLONG present = 0; };
static std::vector<Shown> shownPictures;
static struct Asked { ID3D12CommandList *list; Drawn drawn; } asked[4];
static unsigned nextAsked;
static std::mutex handMutex;                         // for the next two: the mouse is read on the game's own thread
static MouseFit hand;
static unsigned mouseReads, mousePlaces;             // moves, and places (remote desktop, tablets), which cannot be fitted

static double inMs(LONGLONG t)
{
	static const double each = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1000.0 / double(f.QuadPart); }();
	return double(t) * each;
}
static LONGLONG timeNow()
{
	LARGE_INTEGER t;
	QueryPerformanceCounter(&t);
	return t.QuadPart;
}

void mouse(const RAWINPUT &input)
{
	if (input.header.dwType != RIM_TYPEMOUSE) return;
	std::lock_guard lock(handMutex);
	if (input.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) ++mousePlaces;
	else if (input.data.mouse.lLastX) {
		++mouseReads;
		hand.mouse(inMs(timeNow()), input.data.mouse.lLastX);
	}
}

// The effects know the camera the engine draws with, and the game's last ticks, oldest first.
static bool askEffects(float forward[3], effects::GameTick *ticks, uint32_t &count)
{
	const auto camera = effects::function<effects::Camera>("Camera");
	return camera && camera(forward, ticks, &count, uint32_t(sizeof *ticks)) != 0;
}

void drawing(ID3D12GraphicsCommandList *list)
{
	Drawn d{timeNow()};
	float forward[3];
	effects::GameTick ticks[8];
	uint32_t count = uint32_t(std::size(ticks));
	if (askEffects(forward, ticks, count)) {
		{
			std::lock_guard lock(handMutex);
			hand.picture(inMs(d.at), forward);
		}
		if (const int i = tickOf(ticks, int(count), forward); i > 0) d.tick = ticks[i].at, d.tickBefore = ticks[i - 1].at;
	}
	std::lock_guard lock(mutex);
	asked[nextAsked++ % std::size(asked)] = {list, d};
}

static bool make()
{
	ComPtr<ID3D12Device> device;
	if (FAILED(shown->GetDevice(IID_PPV_ARGS(&device)))) return false;
	const D3D12_QUERY_HEAP_DESC q{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kStamps};
	const D3D12_HEAP_PROPERTIES h{D3D12_HEAP_TYPE_READBACK};
	const D3D12_RESOURCE_DESC b{D3D12_RESOURCE_DIMENSION_BUFFER, 0, kStamps * 8, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
		D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE};
	bool ok = SUCCEEDED(device->CreateQueryHeap(&q, IID_PPV_ARGS(&heap))) &&
		SUCCEEDED(device->CreateCommittedResource(&h, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))) &&
		SUCCEEDED(readback->Map(0, nullptr, reinterpret_cast<void **>(const_cast<UINT64 **>(&stamps)))) &&
		SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) &&
		SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
	for (auto &pair : pairs)
		for (auto &l : pair)
			ok = ok && SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&l)))
				&& SUCCEEDED(l->Close());
	return ok && SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&resolveList))) &&
		SUCCEEDED(resolveList->Close());
}

static bool stamp(ID3D12GraphicsCommandList *list, UINT slot)
{
	if (FAILED(list->Reset(allocator.Get(), nullptr))) return false;
	list->EndQuery(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot);
	return SUCCEEDED(list->Close());
}

static void finishSample()
{
	stage = Stage::off;
	if (FAILED(resolveList->Reset(allocator.Get(), nullptr))) return;
	if (used) resolveList->ResolveQueryData(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, used, readback.Get(), 0);
	if (FAILED(resolveList->Close())) return;
	ID3D12CommandList *l = resolveList.Get();
	executeOriginal(shown, 1, &l);
	if (SUCCEEDED(signalOriginal(shown, fence.Get(), ++fenceValue))) stage = Stage::resolving;
}

static void step(LONGLONG at)                        // a picture has ended on the queue looked at
{
	const ULONGLONG now = GetTickCount64();
	if (stage == Stage::idle) {
		if (now - sampleSince < 10000) return;
		stage = Stage::off;
		if (!heap && !make()) return;
		if (FAILED(allocator->Reset())) return;      // the last sample's lists are done: it was read
		sends.clear();
		shownPictures.clear();
		used = nextPair = samplePictures = 0;
		shown->GetTimestampFrequency(&gpuFrequency);
		shown->GetClockCalibration(&gpuCalibration, &cpuCalibration);
		sampleSince = now;
		if (gpuFrequency) stage = Stage::sampling;
	}
	else if (stage == Stage::sampling) {
		if (!shownPictures.empty()) shownPictures.back().present = at;
		if (++samplePictures >= kSamplePictures || used + 512 > kStamps) finishSample();
	}
}

static std::atomic<unsigned long long> gamesLists{0};
unsigned long long listsSent() { return gamesLists; }
UINT wrap(ID3D12CommandQueue *queue, UINT count, ID3D12CommandList *const *lists, bool ours, ID3D12CommandList **room)
{
	if (!ours) response::sending(count, lists), gamesLists += count;
	std::lock_guard lock(mutex);
	Counts &c = counts[kindOf(queue)][ours];
	++c.sends;
	c.lists += count;
	bool hasDrawn = false;
	Drawn drawn;
	for (Asked &a : asked)
		for (UINT i = 0; a.list && i < count; ++i)
			if (lists[i] == a.list) drawn = a.drawn, hasDrawn = true, drawnOn = queue, a.list = nullptr;
	if (queue != shown || !count) return 0;
	const bool apart = hasDrawn && shownOn && queue != shownOn;     // no Present here: a picture ends with XeSS
	struct Turn { bool on; ~Turn() { if (on) between |= kAfterPicture, step(timeNow()); } } turn{apart};
	const unsigned flags = between | (ours ? kOurs : 0);
	between = 0;
	if (flags & kAfterPicture) shortQueue::ended(queue, executeOriginal, signalOriginal);
	if (hasDrawn) shortQueue::drawn();
	UINT n = 0;
	if (auto *first = shortQueue::stamp(queue)) room[n++] = first;
	const auto asTheyAre = [&]() -> UINT { if (!n) return 0; std::copy(lists, lists + count, room + n); return n + count; };
	if (stage != Stage::sampling || used + 2 > kStamps) return asTheyAre();
	if (flags & kAfterPicture) shownPictures.push_back({});
	if (hasDrawn && !shownPictures.empty()) shownPictures.back().drawn = drawn;
	auto &pair = pairs[nextPair++ % kPairs];        // a pair is used again only 64 sends later, long after it was sent
	if (!stamp(pair[0].Get(), used) || !stamp(pair[1].Get(), used + 1)) {
		stage = Stage::off;
		return asTheyAre();
	}
	room[n++] = pair[0].Get();
	std::copy(lists, lists + count, room + n);
	n += count;
	room[n++] = pair[1].Get();
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	sends.push_back({used, now.QuadPart, flags});
	used += 2;
	return n;
}

static HRESULT STDMETHODCALLTYPE ourSignal(ID3D12CommandQueue *queue, ID3D12Fence *f, UINT64 value)
{
	const bool ours = fromUs(_ReturnAddress());
	{
		std::lock_guard lock(mutex);
		++counts[kindOf(queue)][ours].signals;
		if (queue == shown) between |= kAfterSignal;
	}
	return signalOriginal(queue, f, value);
}

static HRESULT STDMETHODCALLTYPE ourWait(ID3D12CommandQueue *queue, ID3D12Fence *f, UINT64 value)
{
	const bool ours = fromUs(_ReturnAddress());
	const bool open = f && f->GetCompletedValue() < value;     // not reached yet when the wait is sent
	{
		std::lock_guard lock(mutex);
		Counts &c = counts[kindOf(queue)][ours];
		++c.waits;
		c.open += open;
		if (queue == shown) between |= open ? kAfterOpenWait : kAfterWait;
	}
	return waitOriginal(queue, f, value);
}

void hook(void **table, Execute execute)
{
	static bool hooked = false;
	if (hooked) return;
	hooked = true;
	HMODULE self = nullptr;
	if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&fromUs), &self)) {
		const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(self);
		const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(reinterpret_cast<const char *>(self) + dos->e_lfanew);
		ourStart = reinterpret_cast<uintptr_t>(self);
		ourEnd = ourStart + nt->OptionalHeader.SizeOfImage;
	}
	executeOriginal = execute;
	signalOriginal = reinterpret_cast<QueueCall>(table[14]);
	waitOriginal = reinterpret_cast<QueueCall>(table[15]);
	replacePointer(table + 14, reinterpret_cast<void *>(&ourSignal));
	replacePointer(table + 15, reinterpret_cast<void *>(&ourWait));
	countsSince = GetTickCount64();
	logLine("queues: counting the sends, signals and waits of every queue, and a sample of the card's time every ten seconds (measuring only)");
}

struct Line {
	char text[1024];
	int at = 0;
	void add(const char *format, ...)
	{
		if (at >= int(sizeof text) - 1) return;
		va_list a;
		va_start(a, format);
		const int n = std::vsnprintf(text + at, sizeof text - at, format, a);
		va_end(a);
		if (n > 0) at = std::min(at + n, int(sizeof text) - 1);
	}
};

// The idle time between the sends of the sample, sorted by what came between them.
static void analyse(Line &line)
{
	LARGE_INTEGER f;
	QueryPerformanceFrequency(&f);
	const double tickMs = 1000.0 / double(gpuFrequency), qpcPerTick = double(f.QuadPart) / double(gpuFrequency), qpcMs = 1000.0 / double(f.QuadPart);
	enum { kLateNew, kLateWithin, kWaits, kChange, kSeams, kGaps };
	double gap[kGaps] = {}, work = 0, ourWork = 0;
	unsigned n[kGaps] = {}, edges = 0, good = 0, bad = 0;
	UINT64 first = 0, last = 0;
	const Send *before = nullptr;
	std::vector<std::pair<unsigned, UINT64>> starts;   // each picture's number and when its first send started
	unsigned picture = 0;
	for (const Send &s : sends) {
		picture += (s.flags & kAfterPicture) != 0;
		const UINT64 a = stamps[s.slot], b = stamps[s.slot + 1];
		if (a < gpuCalibration || b < a || double(b - a) * tickMs > 100) {     // not written in this sample
			++bad;
			before = nullptr;
			continue;
		}
		++good;
		if (s.flags & kAfterPicture) starts.push_back({picture, a});
		work += double(b - a) * tickMs;
		if (s.flags & kOurs) ourWork += double(b - a) * tickMs;
		if (!first) first = a;
		last = std::max(last, b);
		if (before) {
			const UINT64 done = stamps[before->slot + 1];
			const double g = a > done ? double(a - done) * tickMs : 0;
			const double doneCpu = double(LONGLONG(cpuCalibration)) + double(LONGLONG(done - gpuCalibration)) * qpcPerTick;
			const double late = std::clamp((double(s.cpu) - doneCpu) * qpcMs, 0.0, g);     // the card was done before the game sent this
			const bool newPicture = (s.flags & kAfterPicture) != 0;
			edges += newPicture;
			if (late > 0) {
				gap[newPicture ? kLateNew : kLateWithin] += late;
				++n[newPicture ? kLateNew : kLateWithin];
			}
			const int kind = s.flags & kAfterOpenWait ? kWaits : newPicture ? kChange : kSeams;
			gap[kind] += g - late;
			++n[kind];
		}
		before = &s;
	}
	if (!edges || !good) {
		line.add("queues: the sample had no usable time stamps (%u good, %u not)", good, bad);
		return;
	}
	const double p = edges;
	double idle = 0;
	for (double g : gap) idle += g;
	cardWaits = float((gap[kLateNew] + gap[kLateWithin]) / p);
	cardWaitsAt = GetTickCount64();
	line.add("card on the game's queue, %u pictures of %.1f ms: work %.2f ms a picture (ours %.2f), idle %.2f ms: the game sent late %.2f at a new picture "
		"(%.0f %% of them) and %.2f within one (%.1f times), waits %.2f (%.1f a picture), the change of picture %.2f, seams %.2f (%.1f a picture)%s",
		edges, double(last - first) * tickMs / p, work / p, ourWork / p, idle / p, gap[kLateNew] / p, 100.0 * n[kLateNew] / p, gap[kLateWithin] / p,
		n[kLateWithin] / p, gap[kWaits] / p, n[kWaits] / p, gap[kChange] / p, gap[kSeams] / p, n[kSeams] / p, bad ? " (some sends not stamped)" : "");
	// a picture's time on the card is from its first send's start to the next one's. Every other picture against
	// the rest, and the change from one picture to the next.
	double sum[2] = {}, steps = 0, previous = -1;
	unsigned count[2] = {}, stepCount = 0;
	for (size_t i = 1; i < starts.size(); ++i) {
		if (starts[i].first != starts[i - 1].first + 1) {
			previous = -1;
			continue;
		}
		const double t = double(starts[i].second - starts[i - 1].second) * tickMs;
		sum[starts[i - 1].first & 1u] += t;
		++count[starts[i - 1].first & 1u];
		if (previous >= 0) {
			steps += std::fabs(t - previous);
			++stepCount;
		}
		previous = t;
	}
	if (count[0] && count[1])
		line.add(" | pictures alternate %.2f ms, one to the next %.2f ms", std::fabs(sum[0] / count[0] - sum[1] / count[1]),
			stepCount ? steps / stepCount : 0.0);
}

static double middle(std::vector<double> &v, double part = .5)      // the value that this part of them lie below
{
	if (v.empty()) return 0;
	std::sort(v.begin(), v.end());
	return v[size_t(part * double(v.size() - 1))];
}

// From the hand to the finished picture, over the sample's whole pictures. Medians: one slow picture does not change them.
static void analyseDelay(Line &line, const MouseFit::Found &fit, unsigned moves, unsigned places)
{
	const double tickMs = 1000.0 / double(gpuFrequency);
	const auto cardTime = [&](UINT64 t) { return inMs(LONGLONG(cpuCalibration)) + double(LONGLONG(t - gpuCalibration)) * tickMs; };
	struct One { double sent = 0, begun = 0, done = 0, spare = 1e9; bool whole = true; };
	std::vector<One> all(shownPictures.size());
	size_t at = size_t(-1);
	for (const Send &s : sends) {
		if (s.flags & kAfterPicture) ++at;
		if (at >= all.size()) continue;              // before the first change of picture
		One &o = all[at];
		const UINT64 a = stamps[s.slot], b = stamps[s.slot + 1];
		if (a < gpuCalibration || b < a || double(b - a) * tickMs > 100) {
			o.whole = false;
			continue;
		}
		const double sent = inMs(s.cpu), begun = cardTime(a);
		if (!o.sent) o.sent = sent, o.begun = begun;
		o.done = std::max(o.done, cardTime(b));
		o.spare = std::min(o.spare, begun - sent);
	}
	std::vector<double> before, wait, card, spare, ahead, tick, tickBefore, tail;
	for (size_t i = 0; i + 1 < all.size(); ++i) {    // the last one may be cut short
		const One &o = all[i];
		const Shown &p = shownPictures[i];
		if (!o.whole || !o.sent) continue;
		wait.push_back(o.begun - o.sent);
		card.push_back(o.done - o.begun);
		spare.push_back(std::max(o.spare, 0.0));
		int n = 0;
		for (size_t j = 0; j < i; ++j) n += all[j].whole && all[j].done > o.sent;
		if (i >= 4) ahead.push_back(n);
		if (p.present) tail.push_back(inMs(p.present) - o.sent);
		if (p.drawn.at && fit.good) before.push_back(o.sent - (inMs(p.drawn.at) - fit.delay));
		if (p.drawn.tick) tick.push_back(o.sent - inMs(p.drawn.tick)), tickBefore.push_back(o.sent - inMs(p.drawn.tickBefore));
	}
	if (wait.size() < 10) {
		line.add("delay: too few whole pictures in the sample (%zu)", wait.size());
		return;
	}
	const double w = middle(wait), c = middle(card), b = middle(before);
	line.add("delay, medians of %zu pictures:", wait.size());
	if (!before.empty()) line.add(" the game reads the mouse, %.1f ms later it sends the picture's first work,", b);
	else line.add(" the game sends the picture's first work,");
	line.add(" %.1f ms later the card begins on it, %.1f ms later it is done", w, c);
	line.add(": %.1f ms in all%s | the game could begin %.1f ms later without the card waiting (one picture in ten: %.1f or less) | %.1f pictures ahead in the queue, "
		"the game sends for %.1f ms",
		b + w + c, before.empty() ? ", the mouse not counted" : "", middle(spare), middle(spare, .1),
		[&] { double sum = 0; for (double a : ahead) sum += a; return ahead.empty() ? 0.0 : sum / double(ahead.size()); }(), middle(tail));
	if (fit.turned >= 40) line.add(" | mouse against camera: %.2f alike in %d turned pictures, read %.1f ms before XeSS", fit.likeness, fit.turned, fit.delay);
	else line.add(" | the mouse turned the camera in %d pictures, too few (%u moves, %u places)", fit.turned, moves, places);
	if (!tick.empty()) line.add(" | the camera first seen in the game's tick %.1f ms before the first work, not yet in the one %.1f before (%zu pictures)", middle(tick), middle(tickBefore), tick.size());
}

static void describeCounts(Line &line)
{
	const double p = std::max(pictures, 1u);
	line.add("queues per picture (%u pictures):", pictures);
	for (int k = 0; k < kKinds; ++k) {
		const Counts &g = counts[k][0], &o = counts[k][1];
		if (!g.sends && !g.signals && !g.waits && !o.sends && !o.signals && !o.waits) continue;
		int queues = 0;
		for (int i = 0; i < knownCount; ++i) queues += known[i].kind == k;
		line.add(" %s (%d): the game %.1f sends (%.1f lists), %.1f signals, %.1f waits (%.1f open); ours %.1f sends, %.1f signals, %.1f waits (%.1f open) |",
			kKindNames[k], queues, g.sends / p, g.lists / p, g.signals / p, g.waits / p, g.open / p, o.sends / p, o.signals / p, o.waits / p, o.open / p);
	}
	line.add(" the game's Present took %.2f ms", presentTime / p);
	for (auto &kind : counts)
		for (Counts &c : kind) c = {};
	pictures = 0;
	presentTime = 0;
}

void presented(ID3D12CommandQueue *queue, double milliseconds)
{
	Line lines[3];
	int count = 0;
	bool delay = false;
	const LONGLONG presentedAt = timeNow();
	{
		std::lock_guard lock(mutex);
		if (!executeOriginal) return;                // not hooked yet
		shownOn = queue;
		ID3D12CommandQueue *const wanted = drawnOn ? drawnOn : queue;
		if (!shown) shown = wanted;
		else if (wanted != shown && stage == Stage::idle) {
			ComPtr<ID3D12Device> a, b;
			wanted->GetDevice(IID_PPV_ARGS(&a));
			if (heap) heap->GetDevice(IID_PPV_ARGS(&b));
			if (b && a != b) {                       // another device: the stamps belong to the old one
				stage = Stage::off;
				lines[count++].add("queues: the game's queue changed, no more samples of the card's time");
			}
			else shown = wanted, between = 0;
		}
		++pictures;
		presentTime += milliseconds;
		if (queue == shown) between |= kAfterPicture;     // else a picture ends with XeSS (wrap), or each was counted two or three times
		const ULONGLONG now = GetTickCount64();
		if (queue == shown) step(presentedAt);
		else if (stage == Stage::sampling && now - sampleSince > 5000) finishSample();     // the game draws no more pictures
		if (stage == Stage::resolving && fence->GetCompletedValue() >= fenceValue) {
			analyse(lines[count++]);
			delay = true;
		}
		if (now - countsSince >= 10000) {
			describeCounts(lines[count++]);
			countsSince = now;
		}
	}
	static ULONGLONG handAt = GetTickCount64();      // the mouse is looked at also when no sample can be taken (frame generation)
	if (delay || GetTickCount64() - handAt > 15000) {     // the stage stays until the sample is used, so nothing changes it meanwhile
		MouseFit moved;
		unsigned moves, places;
		{
			std::lock_guard lock(handMutex);
			std::swap(moved, hand);
			moves = std::exchange(mouseReads, 0u);
			places = std::exchange(mousePlaces, 0u);
		}
		handAt = GetTickCount64();
		const MouseFit::Found fit = moved.find();
		if (fit.good) response::handFound(fit.delay);
		if (delay) {
		std::lock_guard lock(mutex);
		analyseDelay(lines[count++], fit, moves, places);
		stage = Stage::idle;
		}
	}
	for (int i = 0; i < count; ++i) logLine("%s", lines[i].text);
}

}
