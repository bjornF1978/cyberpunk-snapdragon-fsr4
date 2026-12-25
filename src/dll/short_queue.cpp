// a shorter queue (what others call anti-lag). The game works two pictures ahead of the card, so each one lies waiting and
// is some hundredths of a second old before the card begins on it. Here the game's main thread begins on its next picture a
// little later, just before it reads the mouse, as long as the card always has work waiting anyway: start_pacer.h decides.
// How long the work lies waiting is measured on every picture: a time stamp in front of each send to the queue the game draws on.
#include "mod.h"
#include "start_pacer.h"
#include <algorithm>
#include <cstring>
#include <intrin.h>
#include <mutex>
#include <vector>

namespace shortQueue {

constexpr UINT kPictures = 8, kSends = 32, kEach = 3;   // every third picture is measured
static std::mutex mutex;                             // for everything below; taken after the queue watch's and response's
static ID3D12CommandQueue *queue;
static ComPtr<ID3D12QueryHeap> heap;
static ComPtr<ID3D12Resource> readback;
static const UINT64 *stamps;
static ComPtr<ID3D12CommandAllocator> stampMemory;
static ComPtr<ID3D12GraphicsCommandList> stampLists[kPictures * kSends];
static ComPtr<ID3D12Fence> fence;
static UINT64 fenced;
static struct Picture {
	ComPtr<ID3D12CommandAllocator> memory;
	ComPtr<ID3D12GraphicsCommandList> resolve;
	double sent[kSends];
	long long number;
	UINT count;
	UINT64 value;
	bool waiting;
} pictures[kPictures];
static UINT current, oldest;
static long long number;                             // of the pictures on this queue
static bool open, failed;
static UINT64 frequency, cardThen, processorThen;
static double calibrated, drawnAt = -1e9;
static StartPacer pacer;

static double inMs(UINT64 t)
{
	static const double each = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1000.0 / double(f.QuadPart); }();
	return double(t) * each;
}
static double now() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return inMs(UINT64(t.QuadPart)); }

// For the log.
struct Sum { double wait = 0, first = 0, last = 0, shown = 0; long long from = 0, pictures = 0; unsigned ticks = 0, measured = 0,
	shownCount = 0; std::vector<double> spares; };
static Sum sum;
static double reported;

static bool make(ID3D12CommandQueue *q)
{
	ComPtr<ID3D12Device> device;
	const D3D12_COMMAND_LIST_TYPE type = q->GetDesc().Type;
	if (FAILED(q->GetDevice(IID_PPV_ARGS(&device))) || FAILED(q->GetTimestampFrequency(&frequency)) || !frequency
		|| FAILED(q->GetClockCalibration(&cardThen, &processorThen))) return false;
	calibrated = now();
	const D3D12_QUERY_HEAP_DESC h{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kPictures * kSends};
	const D3D12_HEAP_PROPERTIES p{D3D12_HEAP_TYPE_READBACK};
	const D3D12_RESOURCE_DESC b{D3D12_RESOURCE_DIMENSION_BUFFER, 0, kPictures * kSends * 8, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
		D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE};
	if (FAILED(device->CreateQueryHeap(&h, IID_PPV_ARGS(&heap))) || FAILED(device->CreateCommittedResource(&p, D3D12_HEAP_FLAG_NONE, &b,
		D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))) ||
		FAILED(readback->Map(0, nullptr, reinterpret_cast<void **>(const_cast<UINT64 **>(&stamps)))) || FAILED(device->CreateFence(0,
			D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))) ||
		FAILED(device->CreateCommandAllocator(type, IID_PPV_ARGS(&stampMemory)))) return false;
	for (UINT i = 0; i < kPictures * kSends; ++i) {  // each always writes the same place, so it is recorded only once
		if (FAILED(device->CreateCommandList(0, type, stampMemory.Get(), nullptr, IID_PPV_ARGS(&stampLists[i])))) return false;
		stampLists[i]->EndQuery(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, i);
		if (FAILED(stampLists[i]->Close())) return false;
	}
	for (Picture &x : pictures)
		if (FAILED(device->CreateCommandAllocator(type, IID_PPV_ARGS(&x.memory))) || FAILED(device->CreateCommandList(0, type,
			x.memory.Get(), nullptr, IID_PPV_ARGS(&x.resolve))) || FAILED(x.resolve->Close())) return false;
	queue = q;
	return true;
}

static void collect()                                // the pictures the card has got to the end of
{
	if (!fence) return;
	const UINT64 done = fence->GetCompletedValue();
	if (done == UINT64_MAX) return;
	const double at = now();
	for (; pictures[oldest % kPictures].waiting && pictures[oldest % kPictures].value <= done; ++oldest) {
		Picture &p = pictures[oldest % kPictures];
		p.waiting = false;
		double begun = 0, spare = 1e9;
		bool good = p.count > 0;
		for (UINT i = 0; i < p.count; ++i) {
			const double t = inMs(processorThen) + double(INT64(stamps[oldest % kPictures * kSends + i] - cardThen)) * 1000 / double(frequency);
			good = good && t > p.sent[i] - 2 && t < at + 2;
			if (!i) begun = t;
			spare = std::min(spare, t - p.sent[i]);
		}
		if (!good) continue;
		pacer.picture(at, p.number, begun, std::max(spare, 0.));
		sum.spares.push_back(spare);
		if (!sum.measured++) sum.first = begun, sum.from = p.number;
		sum.last = begun;
		sum.pictures = p.number - sum.from;
	}
	if (at - calibrated > 5000 && SUCCEEDED(queue->GetClockCalibration(&cardThen, &processorThen))) calibrated = at;
}

// From the queue watch, in the order the card gets things. A picture has ended on this queue:
void ended(ID3D12CommandQueue *q, qwatch::Execute execute, HRESULT(STDMETHODCALLTYPE *signal)(ID3D12CommandQueue *, ID3D12Fence *, UINT64))
{
	std::lock_guard lock(mutex);
	if (failed) return;
	const bool wanted = settings::shortQueue && now() - drawnAt < 250;
	if (open) {
		Picture &p = pictures[current % kPictures];
		open = false;
		if (p.count && q == queue && SUCCEEDED(p.memory->Reset()) && SUCCEEDED(p.resolve->Reset(p.memory.Get(), nullptr))) {
			p.resolve->ResolveQueryData(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, current % kPictures * kSends, p.count, readback.Get(),
				current % kPictures * kSends * 8ull);
			ID3D12CommandList *l[] = {p.resolve.Get()};
			if (SUCCEEDED(p.resolve->Close())) {
				execute(q, 1, l);
				if (SUCCEEDED(signal(q, fence.Get(), fenced + 1))) p.value = ++fenced, p.waiting = true, ++current;
			}
		}
	}
	collect();
	if (++number % kEach || !wanted) return;
	if (!queue && !make(q)) {
		failed = true;
		logLine("shorter queue: no time stamps on this queue, not used");
		return;
	}
	if (q != queue) {                                // the game made another one; the lists belong to the device, so they may go on when it is the same
		ComPtr<ID3D12Device> a, b;
		q->GetDevice(IID_PPV_ARGS(&a));
		queue->GetDevice(IID_PPV_ARGS(&b));
		if (a != b || q->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) {
			failed = true;
			logLine("shorter queue: the game changed its queue, not used any more");
			return;
		}
		if (pictures[(current + kPictures - 1) % kPictures].waiting) return;     // first what is on its way on the old one
		queue = q;
		pacer.clear();
	}
	Picture &p = pictures[current % kPictures];
	if (p.waiting) return;                           // the card is far behind: this picture is not measured
	p.count = 0;
	p.number = number;
	open = true;
}
void drawn() { std::lock_guard lock(mutex); drawnAt = now(); }     // the send that has FSR 4 in it

// The time stamp to put in front of this send, or null.
ID3D12CommandList *stamp(ID3D12CommandQueue *q)
{
	std::lock_guard lock(mutex);
	if (!open || q != queue) return nullptr;
	Picture &p = pictures[current % kPictures];
	if (p.count == kSends) return nullptr;
	const UINT i = p.count++;
	p.sent[i] = now();
	return stampLists[current % kPictures * kSends + i].Get();
}

void shown(double ms)                                // from XeSS being asked for a picture until it was shown (response.cpp)
{
	std::lock_guard lock(mutex);
	sum.shown += ms;
	++sum.shownCount;
}

static void report(double at)
{
	if (at - reported < 10000) return;
	if (reported && sum.pictures > 20 && sum.ticks) {
		std::sort(sum.spares.begin(), sum.spares.end());
		logLine("shorter queue: the game began %.1f ms later on each of %u pictures | the card's work lay waiting at least %.1f ms (one picture in ten: %.1f) | %.2f ms a picture, %.1f until it is shown",
			sum.wait / sum.ticks, sum.ticks, sum.spares[sum.spares.size() / 2],
				sum.spares[sum.spares.size() / 10], (sum.last - sum.first) / double(sum.pictures), sum.shownCount ? sum.shown / sum.shownCount : 0);
	}
	sum = {};
	reported = at;
}

// The game is about to begin on a picture, on its main thread, before it has read the mouse.
void begin()
{
	static const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
	double at, until;
	{
		std::lock_guard lock(mutex);
		at = until = now();
		if (!settings::shortQueue || failed || !timer) return;
		collect();
		if (at - drawnAt > 250) pacer.clear();       // a menu, a loading screen, or FSR 4 is not in use
		else until = pacer.begin(at);
		sum.wait += until - at;
		++sum.ticks;
		report(at);
	}
	if (const double left = until - now(); left > .2) {
		LARGE_INTEGER t;
		t.QuadPart = -LONGLONG(left * 10000);
		if (SetWaitableTimer(timer, &t, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 50);
	}
}

// Where the game's main loop asks for messages first in each round, before anything of the next picture.
static const void *place;
bool here(const void *returns) { return returns == place && place; }
void install()
{
	constexpr DWORD kAt = 0x289100;
	static const unsigned char known[] = {0x45, 0x33, 0xc9, 0xc7, 0x44, 0x24, 0x20, 0x01, 0, 0, 0, 0x45, 0x33, 0xc0, 0x48, 0x8d, 0x4c,
		0x24, 0x50, 0x33, 0xd2, 0xff, 0x15};
	const auto *exe = reinterpret_cast<const unsigned char *>(GetModuleHandleW(nullptr));
	const auto *headers = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(exe + reinterpret_cast<const IMAGE_DOS_HEADER *>(exe)->e_lfanew);
	if (testMode()) return;
	if (headers->OptionalHeader.SizeOfImage > kAt + 64 && !memcmp(exe + kAt, known, sizeof known)) place = exe + 0x28911B;
	logLine(place ? "shorter queue: ready (%s)" : "shorter queue: this is not the game's version 2.51, not used", settings::shortQueue ? "on" : "off");
}

}
