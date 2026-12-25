// "Mouse response" in the corner, measuring only: from the game's reading of the mouse until the picture is shown. Two parts:
// the hand's, from the mouse to XeSS being asked for the picture, known only while the mouse turns the camera (input_delay.h), so
// it is a mean that is kept, also to the next time; and the picture's, from there until the card has done everything before that
// picture is shown, known for each one. Without "No picture delay" the one shown is the one before, and with pictures in between
// the real one is held back until the one in between has been shown: both are counted. The screen and the mouse themselves are not.
#include "mod.h"
#include "final_scaler.h"
#include "input_delay.h"
#include "upscaler.h"
#include <algorithm>
#include <cmath>
#include <deque>
#include <mutex>
#include <vector>

namespace response {

constexpr UINT kSlots = 16, kModes = 6;
constexpr size_t kRecent = 40;
static std::mutex mutex;                             // for everything below
struct Asked { ID3D12CommandList *list; double at; };
static Asked asked[4];
static unsigned nextAsked;
static double lastAsked, sent;                       // when XeSS was asked for the picture before, and for the one last sent to the card
struct Pair { double at; int left, all; UINT64 picture; };
static std::deque<Pair> pairs;                       // the game's pictures that AMD's swap chain has got: each is shown after one in between
static ULONGLONG pairedAt;
static bool pairsOurs;

static ComPtr<ID3D12Device> device;
static ComPtr<ID3D12CommandQueue> queue;
static ComPtr<ID3D12Fence> fence;
static ComPtr<ID3D12QueryHeap> heap;
static ComPtr<ID3D12Resource> readback;
static const UINT64 *stamps;
static UINT64 fenced, frequency, cardThen, processorThen;
static ULONGLONG calibrated;
static struct Slot { ComPtr<ID3D12CommandAllocator> memory; ComPtr<ID3D12GraphicsCommandList> list; UINT64 value; double at; int mode; } slots[kSlots];
static UINT nextSlot;
static bool failed;

static std::vector<double> recent;                   // ms, the last ones shown in this mode
static size_t nextRecent;
static int recentMode = -1;
static SteadyResponse steady;                        // the same pictures, for the corner
static ULONGLONG recentAt, reported;
static struct Sum { double ms = 0; unsigned n = 0; } sums[kModes];
static std::atomic<float> hand{0};

static double inMs(UINT64 t)
{
	static const double each = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1000.0 / double(f.QuadPart); }();
	return double(t) * each;
}
static double now()
{
	LARGE_INTEGER t;
	QueryPerformanceCounter(&t);
	return inMs(UINT64(t.QuadPart));
}

void drawing(ID3D12CommandList *list)
{
	const double at = now();
	const auto status = upscaler::status();
	const bool late = status.fsr4 && !settings::noDelay;     // what this list writes is then the picture before
	std::lock_guard lock(mutex);
	asked[nextAsked++ % std::size(asked)] = {list, late && lastAsked && at - lastAsked < 500 ? lastAsked : at};
	lastAsked = at;
}

void sending(UINT count, ID3D12CommandList *const *lists)
{
	std::lock_guard lock(mutex);
	for (Asked &a : asked)
		for (UINT i = 0; a.list && i < count; ++i)
			if (lists[i] == a.list) sent = a.at, a.list = nullptr;
}

Now shownNow()
{
	std::lock_guard lock(mutex);
	if (pairs.empty() || !pairedAt || GetTickCount64() - pairedAt > 500) return {};
	return {pairs.front().picture, pairs.front().all == 2 && pairs.front().left == 2};
}

void between(bool ours, unsigned pictures)
{
	const UINT64 picture = upscaler::lastSent();     // before the lock
	std::lock_guard lock(mutex);
	if (pairs.size() > 2) pairs.clear();             // one was never shown: begin the counting anew
	pairs.push_back({std::exchange(sent, 0.0), int(pictures) + 1, int(pictures) + 1, picture});
	pairedAt = GetTickCount64();
	pairsOurs = ours;
}

static HRESULT makeError;
static bool good(HRESULT result) { return SUCCEEDED(makeError = result); }
static bool make(ID3D12CommandQueue *shown)
{
	if (fence && fenced && SUCCEEDED(device->GetDeviceRemovedReason()))      // another swap chain: the old lists may still be on their way
		for (const ULONGLONG since = GetTickCount64(); fence->GetCompletedValue() < fenced && GetTickCount64() - since < 1000;) Sleep(1);
	for (Slot &s : slots) s = {};
	stamps = nullptr;
	fenced = 0;
	nextSlot = 0;
	queue = shown;
	calibrated = 0;
	if (!good(shown->GetDevice(IID_PPV_ARGS(device.ReleaseAndGetAddressOf()))) || !good(shown->GetTimestampFrequency(&frequency)) || !frequency) return false;
	const auto type = shown->GetDesc().Type;
	const D3D12_QUERY_HEAP_DESC q{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kSlots};
	const D3D12_HEAP_PROPERTIES h{D3D12_HEAP_TYPE_READBACK};
	const D3D12_RESOURCE_DESC b{D3D12_RESOURCE_DIMENSION_BUFFER, 0, kSlots * 8, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
		D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE};
	if (!good(device->CreateQueryHeap(&q, IID_PPV_ARGS(heap.ReleaseAndGetAddressOf()))) ||
		!good(device->CreateCommittedResource(&h, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
			IID_PPV_ARGS(readback.ReleaseAndGetAddressOf()))) ||
		!good(readback->Map(0, nullptr, reinterpret_cast<void **>(const_cast<UINT64 **>(&stamps)))) ||
		!good(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence.ReleaseAndGetAddressOf())))) return false;
	for (UINT i = 0; i < kSlots; ++i) {              // each always writes the same, so it is recorded only once
		Slot &s = slots[i];
		if (!good(device->CreateCommandAllocator(type, IID_PPV_ARGS(&s.memory))) || !good(device->CreateCommandList(0, type,
			s.memory.Get(), nullptr, IID_PPV_ARGS(&s.list)))) return false;
		s.list->EndQuery(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, i);
		s.list->ResolveQueryData(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, i, 1, readback.Get(), i * 8ull);
		if (!good(s.list->Close())) return false;
	}
	return true;
}

static double middle()
{
	if (recent.size() < 10) return 0;
	std::vector<double> v = recent;
	std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
	return v[v.size() / 2];
}

static void collect()                                // what the card has done since the last time
{
	const UINT64 done = fence->GetCompletedValue();
	if (done == UINT64_MAX) return;                  // the card has stopped
	for (UINT i = 0; i < kSlots; ++i) {
		Slot &s = slots[i];
		if (!s.at || s.value > done) continue;
		const double ms = inMs(processorThen) + double(INT64(stamps[i] - cardThen)) * 1000 / double(frequency) - s.at;
		s.at = 0;
		if (ms <= 0 || ms > 1000) continue;
		if (s.mode != recentMode) recentMode = s.mode, recent.clear(), nextRecent = 0, steady.clear();
		if (recent.size() < kRecent) recent.push_back(ms);
		else recent[nextRecent++ % kRecent] = ms;
		recentAt = GetTickCount64();
		steady.add(now(), ms);
		shortQueue::shown(ms);
		sums[s.mode].ms += ms;
		++sums[s.mode].n;
	}
}

// Just before a picture is shown, after everything of ours, on the queue that shows it.
void showing(ID3D12CommandQueue *shown)
{
	std::string line;
	{
		std::lock_guard lock(mutex);
		if (failed || !shown) return;
		if (shown != queue.Get() && !make(shown)) {
			failed = true;
			char t[160];
			snprintf(t, sizeof t, "mouse response: no time stamps on this queue (type %d, 0x%08lx, the card 0x%08lx), not measured",
				int(shown->GetDesc().Type), makeError, device ? device->GetDeviceRemovedReason() : 0);
			line = t;
		}
		else {
			const ULONGLONG tick = GetTickCount64();
			collect();
			if (!calibrated || tick - calibrated > 5000) {
				bool free = true;                    // the old ones are counted from the old calibration
				for (const Slot &s : slots) free = free && !s.at;
				if (free || tick - calibrated > 10000) {
					if (FAILED(shown->GetClockCalibration(&cardThen, &processorThen))) return;
					calibrated = tick;
				}
			}
			const bool paired = pairedAt && tick - pairedAt < 500;
			double at = 0;
			if (paired) {
				if (!pairs.empty() && --pairs.front().left <= 0) at = pairs.front().at, pairs.pop_front();
			}
			else {
				pairs.clear();
				at = std::exchange(sent, 0.0);
			}
			Slot &s = slots[nextSlot % kSlots];
			if (at && !s.at && fence->GetCompletedValue() >= s.value) {
				ID3D12CommandList *lists[] = {s.list.Get()};
				shown->ExecuteCommandLists(1, lists);
				if (SUCCEEDED(shown->Signal(fence.Get(), fenced + 1))) s.value = ++fenced, s.at = at,
					s.mode = (paired ? pairsOurs ? 1 : 2 : 0) * 2 + (settings::noDelay ? 1 : 0);
				++nextSlot;
			}
			if (const double m = middle(); m > 0 && tick - reported > 10000 && tick - recentAt < 2000) {
				reported = tick;
				static const char *names[] = {"no pictures in between", "our own in between", "AMD's in between"};
				char t[700];
				const float h = hand;
				int n = h > 0 ? snprintf(t, sizeof t,
					"mouse response: %.1f ms = %.1f from the mouse to the picture asked for (mean) + %.1f until it is shown", h + m, h, m)
					: snprintf(t, sizeof t, "mouse response: the mouse's part not known yet + %.1f ms from the picture asked for until it is shown", m);
				n += snprintf(t + n, sizeof t - n, " | now %s, no picture delay %s | that last part so far:", names[recentMode / 2],
					recentMode % 2 ? "on" : "off");
				for (int k = 0; k < int(kModes); ++k)
					if (sums[k].n) n += snprintf(t + n, sizeof t - n, " %s, no delay %s: %.1f (%u pictures);", names[k / 2],
						k % 2 ? "on" : "off", sums[k].ms / sums[k].n, sums[k].n);
				line = t;
			}
		}
	}
	if (!line.empty()) logLine("%s", line.c_str());
}

void handFound(double milliseconds)
{
	const float before = hand, is = before > 0 ? before + .4f * (float(milliseconds) - before) : float(milliseconds);
	hand = is;
	if (std::lround(is) != std::lround(before)) settings::keepHand(int(std::lround(is)));
}
void handKept(int milliseconds) { hand = float(milliseconds); }

static float testPart = 0;
void test(float picture, float hands) { testPart = picture; hand = hands; }
Parts parts()
{
	std::lock_guard lock(mutex);
	if (testPart > 0) return {hand, testPart};
	return {hand, GetTickCount64() - recentAt < 2000 ? float(middle()) : 0};
}

Parts corner()
{
	std::lock_guard lock(mutex);
	if (testPart > 0) return {hand, testPart};
	const auto s = steady.shown(now(), hand);
	return {float(s.hand), float(s.picture)};
}

}
