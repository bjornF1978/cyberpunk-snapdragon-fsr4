// FSR 4 live in the game with the network on the NPU, one picture later: on the game's command list for picture N we
// finish picture N-1 and prepare N. The NPU works while the game draws N+1.
#include "upscaler.h"
#include "final_scaler.h"
#include <cstdio>
#include <intrin.h>
#include <mutex>
#include <algorithm>
#include <utility>
#include <vector>
#include "fsr4_gpu.h"
#include "effects.h"
#include "scene_colour.h"
#include "../common/shared.h"

namespace upscaler {

std::atomic<bool> enabled{true};
std::atomic<ULONGLONG> npuPictures{0};
std::atomic<double> npuMilliseconds{0}, npuFaces{0};
std::atomic<unsigned long> helperId{0};
std::atomic<unsigned long long> triedAgainAt{0};
std::atomic<int> testProblem{-1};
std::atomic<float> gpuMilliseconds{0}, npuNow{0}, npuBest{0};

enum class State { idle, starting, ready, failed };
static std::atomic<State> state{State::idle};
static std::atomic<bool> npuTrouble{false};          // the helper stopped or did not get going, and it is not running again yet
static ComPtr<ID3D12Device> device;
static ComPtr<ID3D12Fence> gpuFence, npuFence;       // "the input to picture N is ready" and "so is the answer"
static ComPtr<ID3D12Fence> faceFence;                // the same as gpuFence for the jobs of faces.cpp
static HANDLE faceMemory;
static std::atomic<UINT64> run{0};                   // which helper this is: 1, and one more each time it has to be started again
static shared::Header *header;
static unsigned char *networkInput;                  // the network's input as the processor sees it
static HANDLE helper;
static Fsr4Gpu gpu;

static std::atomic<Size> lastInput{}, lastOutput{};
static std::atomic<bool> lastFsr4{false}, lastPossible{true};
static std::atomic<ULONGLONG> lastTime{0};
Status status()
{
	if (const int p = testProblem; p >= 0 && testMode()) return {Size{1280, 720}, Size{2560, 1440}, true, enabled && !p, enabled ? Problem(p) : Problem::none};
	const bool running = lastTime && GetTickCount64() - lastTime < 1000;
	Problem problem = Problem::none;
	if (state == State::failed) problem = npuTrouble ? Problem::npuGone : Problem::stopped;
	else if (running && enabled && !lastFsr4) problem = !lastPossible ? Problem::notPossible : npuTrouble ? Problem::npuTryingAgain : Problem::gettingReady;
	return {lastInput, lastOutput, running, lastFsr4, problem};
}
bool bigNetwork()
{
	const Status s = status();
	return s.running && enabled && s.problem != Problem::notPossible && (s.output.w > 2560 || s.output.h > 1440);
}

static double qpcMilliseconds(double ticks)
{
	static const double frequency = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return double(f.QuadPart); }();
	return ticks * 1000 / frequency;
}

// Time stamps on the graphics card, read back some pictures later, for a line in the log every ten seconds.
namespace timing {
constexpr int kRing = 8, kStamps = 4;                // per picture: before and after finish(), before and after prepare()
static ComPtr<ID3D12QueryHeap> queries;
static ComPtr<ID3D12Resource> readback;
static const UINT64 *results;
static bool measured[kRing];
static UINT64 previousStart;
static std::mutex mutex;                             // for everything below
static UINT64 frequency, gpuCalibration, cpuCalibration;
static struct { int pictures, late; double picture, finish, prepare, margin, between; } sum;     // between: the copy of the colours
static float livePicture = 0, liveLate = 0;          // the same, as running means

static bool start()
{
	const D3D12_QUERY_HEAP_DESC q{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kStamps * kRing};
	const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_READBACK};
	const auto b = Fsr4Gpu::buffer(8 * kStamps * kRing, D3D12_RESOURCE_FLAG_NONE);
	return SUCCEEDED(device->CreateQueryHeap(&q, IID_PPV_ARGS(&queries))) &&
		SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))) &&
		SUCCEEDED(readback->Map(0, nullptr, reinterpret_cast<void **>(const_cast<UINT64 **>(&results))));
}
static void calibrate(ID3D12CommandQueue *queue)
{
	std::lock_guard lock(mutex);
	queue->GetTimestampFrequency(&frequency);
	queue->GetClockCalibration(&gpuCalibration, &cpuCalibration);
}
static void stamp(ID3D12GraphicsCommandList *list, UINT64 id, int which)
{
	const UINT first = UINT(id % kRing) * kStamps;
	list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, first + which);
	if (which == kStamps - 1) list->ResolveQueryData(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, first, kStamps, readback.Get(), first * 8);
}
static void reset()
{
	for (bool &m : measured) m = false;
	std::lock_guard lock(mutex);
	previousStart = 0;
}
static void collect(UINT64 id, bool measure)         // the picture that used the same place last time
{
	bool &was = measured[id % kRing];
	if (was && id > kRing && gpuFence->GetCompletedValue() >= id - kRing) {
		std::lock_guard lock(mutex);
		const UINT64 *t = results + id % kRing * kStamps;
		if (frequency && t[3] > t[0]) {
			const double ms = 1000.0 / frequency;
			const LONGLONG answered = shared::loadAcquire(header->answerTime[(id - kRing - 1) % shared::kHistory]);
			const double margin = double(LONGLONG(t[0] - gpuCalibration)) * ms + qpcMilliseconds(double(LONGLONG(cpuCalibration) - answered));
			if (previousStart && t[0] > previousStart && margin > -5 && margin < 500) {
				++sum.pictures;
				sum.late += margin < 1;
				liveLate += .02f * (float(margin < 1) - liveLate);
				livePicture += .05f * (float((t[0] - previousStart) * ms) - livePicture);
				sum.picture += (t[0] - previousStart) * ms;
				sum.finish += (t[1] - t[0]) * ms;
				sum.prepare += (t[3] - t[2]) * ms;
				sum.between += (t[2] - t[1]) * ms;
				sum.margin += margin;
				const float card = float((t[1] - t[0] + t[3] - t[2]) * ms), usual = shared::loadAcquire(header->cardTime);
				const float next = usual > 0 ? usual + .05f * (std::min(card, 2 * usual) - usual) : card;
				shared::storeRelease(header->cardTime, next);
				upscaler::gpuMilliseconds = next;
			}
			previousStart = t[0];
		}
	}
	was = measure;
}
static void report(double npu)
{
	std::lock_guard lock(mutex);
	if (const int n = sum.pictures)
		logLine("FSR 4: %.1f ms per picture | card: prepare %.2f"
#ifdef BLINK_WATCH
			" (with the blink watch)"
#endif
			", finish %.2f ms, copy %.2f | NPU %.1f ms, ready %.1f ms before it was needed, late for %d %% of the pictures",
			sum.picture / n, sum.prepare / n, sum.finish / n, sum.between / n, npu, sum.margin / n, sum.late * 100 / n);
	sum = {};
}
}
#ifdef BLINK_WATCH
// The blink watch: for each picture FSR 4 makes, how light it and its input are, and points that cannot be (see
// blink_watch.hlsl). Broken points and a picture much darker than both its neighbours go to the log at once, a few at the
// most; the rest every ten seconds.
namespace watch {
struct Seen {
	UINT64 id;
	float before, after, mostBefore, mostAfter;
	UINT brokenBefore, brokenAfter, lighter;
	float exposure, left, top, right, bottom;           // where the far lighter points lie, in per cent of the picture
	UINT mendedBroken, mendedLines, sudden;              // points mended before FSR 4 (sparkle_calm.hlsl)
	float suddenMost;                                    // the lightest sudden spot, times white
	Size size;                                           // of the picture before FSR 4
	UINT edges;                                          // points of sparks where something ends
};
static Size sizes[Fsr4Gpu::kWatchPlaces][2];          // of the picture before and after FSR 4
static bool waiting[Fsr4Gpu::kWatchPlaces];
static Seen last[3];
static int told, toldLighter, toldSudden;           // lines at once, in these ten seconds
static struct {
	int pictures, broken, lighter, darkBefore, darkAfter;
	float farthest;
	double before, after, exposure;
	UINT64 mendedBroken, mendedLines, sudden, edges;
	int suddenPictures;
	float suddenMost;
	Size size;
} sum;

static float asFloat(UINT u) { float f; memcpy(&f, &u, sizeof f); return f; }
static void judge(const Seen &s)
{
	std::lock_guard lock(timing::mutex);
	++sum.pictures;
	sum.before += s.before;
	sum.after += s.after;
	sum.exposure += s.exposure;
	sum.mendedBroken += s.mendedBroken;
	sum.mendedLines += s.mendedLines;
	sum.edges += s.edges;
	sum.size = s.size;
	if (s.sudden) {
		sum.sudden += s.sudden;
		++sum.suddenPictures;
		sum.suddenMost = std::max(sum.suddenMost, s.suddenMost);
		if (toldSudden++ < 10) logLine("watch: picture %llu (%dx%d), a sudden spot mended before FSR 4: %u points, the lightest %.0f times white", s.id, s.size.w, s.size.h, s.sudden, s.suddenMost);
	}
	if (s.brokenBefore || s.brokenAfter) {
		++sum.broken;
		if (told++ < 5) logLine("watch: picture %llu, points that are not numbers or endless: %u before FSR 4, %u after", s.id, s.brokenBefore, s.brokenAfter);
	}
	if (s.lighter) {
		++sum.lighter;
		const float times = s.mostBefore > 0 ? s.mostAfter / s.mostBefore : 0;
		sum.farthest = std::max(sum.farthest, times);
		// the light of the picture before, too: a picture that fades out leaves FSR 4's history lighter than it for a while
		if (toldLighter++ < 20)
			logLine("watch: picture %llu, %u points far lighter than the input, up to %.1f times its lightest, at x %.0f-%.0f %%, y %.0f-%.0f %%"
				" (from the top left) | light before FSR 4 %.3f, the picture before %.3f",
				s.id, s.lighter, times, s.left, s.right, s.top, s.bottom, s.before, last[2].before);
	}
	last[0] = last[1];
	last[1] = last[2];
	last[2] = s;
	if (last[1].id + 1 != s.id || last[0].id + 2 != s.id) return;
	const auto dark = [](float a, float b, float c) { const float around = std::min(a, c); return around > .02f && b < .5f * around; };
	const bool before = dark(last[0].before, last[1].before, s.before), after = dark(last[0].after, last[1].after, s.after);
	sum.darkBefore += before;
	sum.darkAfter += after;
	if ((before || after) && told++ < 5)
		logLine("watch: picture %llu much darker than the ones around it: before FSR 4 %.3f %.3f %.3f, after %.3f %.3f %.3f, FSR 4's exposure %.3g %.3g %.3g", last[1].id,
			last[0].before, last[1].before, s.before, last[0].after, last[1].after, s.after, last[0].exposure, last[1].exposure, s.exposure);
}
// Like timing::collect: reads the picture that used the same place last time, once the card is past it.
static void collect(UINT64 id, bool watched, Size in, Size out)
{
	const UINT place = UINT(id % Fsr4Gpu::kWatchPlaces);
	bool &was = waiting[place];
	if (was && id >= Fsr4Gpu::kWatchPlaces && gpuFence->GetCompletedValue() >= id - Fsr4Gpu::kWatchPlaces) {
		const UINT *v = gpu.watched(place);
		const Size *z = sizes[place];
		const auto mean = [](UINT total, Size s) { return s.w > 0 && s.h > 0 ? float(double(total) / (255.0 * s.w * s.h)) : 0.f; };
		const auto share = [](UINT at, int side) { return side > 0 ? 100.f * float(at) / float(side) : 0.f; };
		judge({id - Fsr4Gpu::kWatchPlaces, mean(v[2], z[0]), mean(v[6], z[1]), asFloat(v[1]), asFloat(v[5]), v[0], v[4], v[8], asFloat(v[9]),
			share(~v[10], z[1].w), share(~v[11], z[1].h), share(v[12] + 1, z[1].w), share(v[13] + 1, z[1].h), v[3], v[7], v[14], asFloat(v[15]), z[0], v[16]});
	}
	was = watched;
	sizes[place][0] = in;
	sizes[place][1] = out;
}
static void report()
{
	std::lock_guard lock(timing::mutex);
	if (sum.pictures)
		logLine("watch: %d pictures, light %.3f before FSR 4 and %.3f after, its exposure %.3g | broken points in %d"
			" | far lighter than the input in %d (at most %.1f times) | single dark pictures: before FSR 4 %d, after %d",
			sum.pictures, sum.before / sum.pictures, sum.after / sum.pictures, sum.exposure / sum.pictures, sum.broken, sum.lighter,
				sum.farthest, sum.darkBefore, sum.darkAfter);
	if (sum.pictures)                                // with the sizes in whole blocks of 8, are these still needed?
		logLine("mended before FSR 4 in %d pictures (%dx%d): broken points %llu, points in broken lines %llu,"
			" sudden spots %llu points in %d pictures (the lightest %.0f times white), sparks at edges %llu points",
			sum.pictures, sum.size.w, sum.size.h, sum.mendedBroken, sum.mendedLines, sum.sudden, sum.suddenPictures, sum.suddenMost, sum.edges);
	sum = {};
	told = toldLighter = toldSudden = 0;
}
}
#endif

// The photo key (see takePhoto in mod.h). photoState: 0 nothing, 1 wanted, 2 copied into photoCopied.
static std::atomic<int> photoState{0};
static std::atomic<ULONGLONG> photoAsked{0};
static photo::Input photoCopied;

// The record key: while it records, each picture FSR 4 draws from is copied as for the photo. The first picture after the
// time is up hands them to photo::saveFilm, or the first one shown when FSR 4 has stopped drawing.
static constexpr double kRecordSeconds = 3;
static constexpr size_t kMostRecorded = 240, kMostRecordedBytes = size_t(1200) << 20;
static constexpr size_t kMostMoved = 30;             // so many of them with motion and depth, to try pictures in between outside the game
static std::atomic<bool> recording{false};
static std::mutex recordMutex;                       // for what follows
static photo::Film film;
static LARGE_INTEGER recordStart;
static size_t recordedBytes = 0;

static double sinceRecordStart()
{
	LARGE_INTEGER now, rate;
	QueryPerformanceCounter(&now);
	QueryPerformanceFrequency(&rate);
	return double(now.QuadPart - recordStart.QuadPart) / double(rate.QuadPart);
}

static void recordDone()                             // with recordMutex held
{
	recording = false;
	logLine("record: %zu pictures before FSR 4 in %.2f s, %zu MB", film.pictures.size(), film.seconds.empty() ? 0. : film.seconds.back(), recordedBytes >> 20);
	if (!film.pictures.empty()) photo::saveFilm(std::move(film));
	film = {};
	recordedBytes = 0;
}

void takePhoto()
{
	const Status s = status();
	if (s.running && s.fsr4 && enabled) {
		photoAsked = GetTickCount64();
		photoState = 1;
	}
	else scaler.takePhoto();
}

void photoWaiting()
{
	int wanted = 1;
	if (GetTickCount64() - photoAsked > 500 && photoState.compare_exchange_strong(wanted, 0)) scaler.takePhoto();
	if (recording) {
		std::lock_guard lock(recordMutex);
		if (recording && sinceRecordStart() > kRecordSeconds + .5) recordDone();
	}
}

bool record()
{
	const Status s = status();
	if (!s.running || !s.fsr4 || !enabled) return false;
	std::lock_guard lock(recordMutex);
	if (recording) return false;
	film = {};
	recordedBytes = 0;
	QueryPerformanceCounter(&recordStart);
	recording = true;
	return true;
}

bool photoInput(photo::Input &input)
{
	int copied = 2;
	if (!photoState.compare_exchange_strong(copied, 0)) return false;
	input = std::move(photoCopied);
	photoCopied = {};
	return true;
}

Load load()
{
	std::lock_guard lock(timing::mutex);
	return {timing::livePicture, float(npuMilliseconds.load()), timing::liveLate};
}

// The queue. Before the list we wrote on it waits for the NPU's answer to the previous picture (unless already ready),
// and after it the NPU gets the new one. Tracked in a small pointer table instead of per-list COM GetPrivateData calls.
struct Tag { UINT64 picture, run; };
struct Tagged { ID3D12CommandList *list; Tag tag; };
static constexpr size_t kMaxTagged = 64;
static Tagged tagged[kMaxTagged];
static size_t taggedCount = 0;
static std::mutex tagMutex;
static std::atomic<int> taggedLists{0};
static std::mutex queueMutex;
static UINT64 sentPicture = 0;
static ID3D12CommandQueue *sentQueue;                // only compared, never used
using ExecuteLists = void(STDMETHODCALLTYPE *)(ID3D12CommandQueue *, UINT, ID3D12CommandList *const *);
static ExecuteLists executeLists;

static void tagList(ID3D12CommandList *list, const Tag &tag)
{
	std::lock_guard lock(tagMutex);
	for (size_t i = 0; i < taggedCount; ++i)
		if (tagged[i].list == list) { tagged[i].tag = tag; return; }
	if (taggedCount < kMaxTagged) {
		tagged[taggedCount++] = {list, tag};
		taggedLists.store(int(taggedCount), std::memory_order_release);
		return;
	}
	size_t oldest = 0;
	for (size_t i = 1; i < kMaxTagged; ++i)
		if (tagged[i].tag.run < tagged[oldest].tag.run || (tagged[i].tag.run == tagged[oldest].tag.run
			&& tagged[i].tag.picture < tagged[oldest].tag.picture)) oldest = i;
	tagged[oldest] = {list, tag};
}

static bool takeTag(UINT count, ID3D12CommandList *const *lists, UINT &index, Tag &tag)
{
	if (taggedLists.load(std::memory_order_acquire) == 0) return false;
	std::lock_guard lock(tagMutex);
	for (UINT i = 0; i < count; ++i)
		for (size_t t = 0; t < taggedCount; ++t)
			if (tagged[t].list == lists[i]) {
				index = i;
				tag = tagged[t].tag;
				tagged[t] = tagged[--taggedCount];
				taggedLists.store(int(taggedCount), std::memory_order_release);
				return true;
			}
	return false;
}

// Every send to the card passes here, so the queue watch counts it, and stamps it while it takes a sample.
static void send(ID3D12CommandQueue *queue, UINT count, ID3D12CommandList *const *lists, bool ours)
{
	ID3D12CommandList *room[66];
	std::vector<ID3D12CommandList *> more;
	ID3D12CommandList **to = room;
	if (count + qwatch::kRoom > std::size(room)) {
		more.resize(count + qwatch::kRoom);
		to = more.data();
	}
	if (const UINT all = qwatch::wrap(queue, count, lists, ours, to)) executeLists(queue, all, to);
	else executeLists(queue, count, lists);
}

static void executeAll(ID3D12CommandQueue *queue, UINT count, ID3D12CommandList *const *lists, bool ours)
{
	UINT i = 0;
	Tag tag{};
	if (takeTag(count, lists, i, tag)) {
		bool calibrate = false;
		{
			std::lock_guard lock(queueMutex);
			const bool current = tag.run == run;     // not written for a helper that has stopped since
			const bool needWait = current && sentPicture && npuFence->GetCompletedValue() < sentPicture;
			if (needWait) {
				if (i) send(queue, i, lists, ours);
				queue->Wait(npuFence.Get(), sentPicture);
				send(queue, 1, lists + i, ours);
			}
			else {
				if (current && sentPicture) std::atomic_thread_fence(std::memory_order_acquire);
				send(queue, i + 1, lists, ours);
			}
			const bool fresh = current && tag.picture > sentPicture;
			if (fresh) {
				queue->Signal(gpuFence.Get(), tag.picture);
				sentPicture = tag.picture;
				sentQueue = queue;
			}
			calibrate = current && tag.picture % 64 == 1;
		}
		if (calibrate) timing::calibrate(queue);
		if (i + 1 < count) executeAll(queue, count - i - 1, lists + i + 1, ours);
		return;
	}
	send(queue, count, lists, ours);
}

static void STDMETHODCALLTYPE ourExecuteLists(ID3D12CommandQueue *queue, UINT count, ID3D12CommandList *const *lists)
{
	executeAll(queue, count, lists, qwatch::fromUs(_ReturnAddress()));
}

// Returns when the helper has stopped or does not answer. The graphics card would then wait for ever, so it is let go.
static void watchHelper()
{
	constexpr ULONGLONG kPatience = 1500;            // stay under Windows' 2 s TDR window if the helper stalls
	UINT64 answered = 0;
	ULONGLONG waitingSince = GetTickCount64(), reported = waitingSince;
	const ULONGLONG began = waitingSince;
	ULONGLONG lastAnswer = began, woke = began;      // for the log of a stop: when the NPU last had a rest of over half a second
	int rests = 0;
	double work = 0, secondWork = 0;
	int pictures = 0, secondPictures = 0;
	ULONGLONG second = waitingSince;
	static float best[shared::kNetworks];             // the fastest second with each network: the NPU at its full speed, more or less
	for (;; Sleep(10)) {
		const UINT64 asked = gpuFence->GetCompletedValue(), answer = npuFence->GetCompletedValue();
		const ULONGLONG now = GetTickCount64();
		const bool gone = asked == UINT64_MAX || answer == UINT64_MAX;     // Windows does this when a process that uses the fence ends
		if (answer != answered && !gone) {
			if (now - lastAnswer > 500) woke = now, ++rests;
			lastAnswer = now;
			const double ms = qpcMilliseconds(double(shared::loadAcquire(header->workTime[answer % shared::kHistory])));
			npuPictures = answer;
			npuMilliseconds = ms;
			npuFaces = shared::loadAcquire(header->faces.busy);
			work += ms;
			++pictures;
			secondWork += ms;
			++secondPictures;
			if (answered && now - waitingSince > 200) logLine("FSR 4: the NPU was late, %llu ms", now - waitingSince);
		}
		if (asked <= answer || answer != answered) waitingSince = now;
		answered = answer;
		if (now - second >= 1000) {                  // the same work each time, so a slower second is a slower NPU (or faces beside it)
			const int network = shared::loadAcquire(header->loadedNetwork);
			const float mean = secondPictures >= 10 ? float(secondWork / secondPictures) : 0;
			npuNow = mean;
			if (mean > 0 && network >= 0 && network < shared::kNetworks) {
				if (best[network] <= 0 || mean < best[network]) best[network] = mean;
				npuBest = best[network];
			}
			second = now;
			secondWork = 0;
			secondPictures = 0;
		}
		if (now - reported > 10000) {
			if (pictures) timing::report(work / pictures);
#ifdef BLINK_WATCH
			watch::report();
#endif
			work = 0;
			pictures = 0;
			reported = now;
		}
		const bool ended = WaitForSingleObject(helper, gone ? 50 : 0) == WAIT_OBJECT_0;
		if (!ended && !gone && now - waitingSince < kPatience) continue;
		state = State::starting;                     // from now on XeSS draws
		TerminateProcess(helper, 1);
		if (npuFence->GetCompletedValue() != UINT64_MAX) npuFence->Signal(1ull << 62);     // unblock the GPU queue before waiting on process exit
		WaitForSingleObject(helper, 2000);
		logLine("FSR 4: the helper %s, back to XeSS (graphics card: 0x%08lx) | asked for picture %llu, answered %llu,"
			" %llu ms ago; network %d of %d; faces look %d state %d | it ran %.1f s, %d rests, the last one ended %.1f s ago, the last answer %.2f s ago",
			ended ? "ended" : "does not answer", device->GetDeviceRemovedReason(), asked, answered, now - waitingSince,
			shared::loadAcquire(header->loadedNetwork), shared::loadAcquire(header->wantedNetwork),
			shared::loadAcquire(header->faces.wanted), shared::loadAcquire(header->faces.state),     // what it was doing
			(now - began) / 1000., rests, (now - woke) / 1000., (now - lastAnswer) / 1000.);
		return;
	}
}

static bool startProcess()
{
	SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
	// the last helper's log is kept as helper_log_before.txt (a stalled helper is ended and started again, and its
	// log was lost with it)
	MoveFileExW(modPath(L"helper_log.txt").c_str(), modPath(L"helper_log_before.txt").c_str(), MOVEFILE_REPLACE_EXISTING);
	HANDLE output = CreateFileW(modPath(L"helper_log.txt").c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, CREATE_ALWAYS, 0, nullptr);
	STARTUPINFOW startup{sizeof startup};
	startup.dwFlags = STARTF_USESTDHANDLES;
	startup.hStdOutput = startup.hStdError = output;
	std::wstring command = L"\"" + modPath(L"npu_helper.exe") + L"\" " + std::to_wstring(GetCurrentProcessId()) + L" " + std::to_wstring(run)
		+ (settings::slowCores ? L" 1 " : L" 0 ") + std::to_wstring(settings::npuMode);
	PROCESS_INFORMATION process{};
	const BOOL started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
		modPath(L"").c_str(), &startup, &process);
	if (output != INVALID_HANDLE_VALUE) CloseHandle(output);
	if (!started) return false;
	if (helper) CloseHandle(helper);
	helper = process.hProcess;
	helperId = process.dwProcessId;

	// the job is never closed here, so Windows ends the helper when the game ends, however that happens
	static const HANDLE job = [] {
		const HANDLE j = CreateJobObjectW(nullptr, nullptr);
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
		limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		SetInformationJobObject(j, JobObjectExtendedLimitInformation, &limits, sizeof limits);
		return j;
	}();
	const bool joined = AssignProcessToJobObject(job, helper);
	if (joined) ResumeThread(process.hThread);
	CloseHandle(process.hThread);
	return joined;
}

// A new helper with fences of its own, also after one that stopped. Gives what went wrong, or null.
static const char *startHelper()
{
	const shared::Names names(GetCurrentProcessId(), ULONG(run + 1));
	ComPtr<ID3D12Fence> fences[3];
	const wchar_t *fenceNames[3] = {names.gpuFence, names.npuFence, names.faceFence};
	for (int i = 0; i < 3; ++i) {
		HANDLE shared;                               // never closed: the helper opens it by name
		if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fences[i])))
			|| FAILED(device->CreateSharedHandle(fences[i].Get(), nullptr, GENERIC_ALL, fenceNames[i], &shared))) return "the fences";
	}
	{
		static std::vector<ComPtr<ID3D12Fence>> old; // kept, since the game's threads and the card may still be using them
		std::lock_guard lock(queueMutex);
		old.push_back(gpuFence);
		old.push_back(npuFence);
		gpuFence = fences[0];
		npuFence = fences[1];
		old.push_back(faceFence);
		faceFence = fences[2];
		memset(static_cast<void *>(&header->faces), 0, sizeof header->faces);
		sentPicture = 0;
		++run;
	}
	shared::storeRelease(header->ready, 0);
	shared::storeRelease(header->loadedNetwork, -1);
	if (!startProcess()) return "npu_helper.exe";
	for (int i = 0; !shared::loadAcquire(header->ready); ++i)
		if (WaitForSingleObject(helper, 50) == WAIT_OBJECT_0 || i > 1200) return "the network (see helper_log.txt)";
	return nullptr;
}

static const char *start(int network)                // the first time; gives what went wrong, or null
{
	const shared::Names names(GetCurrentProcessId(), 0);
	HANDLE memory = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, shared::kMemoryBytes, names.memory);
	HANDLE head = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 4096, names.header);
	networkInput = memory ? static_cast<unsigned char *>(MapViewOfFile(memory, FILE_MAP_ALL_ACCESS, 0, 0, 0)) : nullptr;
	header = head ? static_cast<shared::Header *>(MapViewOfFile(head, FILE_MAP_ALL_ACCESS, 0, 0, 0)) : nullptr;
	if (!networkInput || !header) return "the shared memory";
	faceMemory = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, shared::kFaceMemoryBytes, names.faces);
	if (!faceMemory) return "the shared memory";
	header->wantedNetwork = network;
	header->graphicsCard = device->GetAdapterLuid();
	if (!gpu.start(device.Get(), memory)) return gpu.failedStep();
	if (!timing::start()) return "the time stamps";

	// every queue shares the same function table, so one queue of our own shows where it is
	ComPtr<ID3D12CommandQueue> queue;
	const D3D12_COMMAND_QUEUE_DESC d{};
	if (FAILED(device->CreateCommandQueue(&d, IID_PPV_ARGS(&queue)))) return "the queue";
	void **table = *reinterpret_cast<void ***>(queue.Get());
	executeLists = reinterpret_cast<ExecuteLists>(table[10]);
	replacePointer(table + 10, reinterpret_cast<void *>(&ourExecuteLists));
	if (table[10] != reinterpret_cast<void *>(&ourExecuteLists)) return "the queue's table";
	qwatch::hook(table, executeLists);
	return nullptr;
}

// Starts FSR 4, watches the helper, and starts it again if it stops or does not get going: the NPU may be busy with
// something else. XeSS draws meanwhile. It never gives up on the NPU, as Windows starts a crashed NPU again by itself
// (once FSR 4 gave up 20 s before that). But each stop holds the picture for 1.5 s, so after three in a row the
// rests get longer: half a minute, one, two, then five.
static DWORD WINAPI helperThread(LPVOID network)
{
	constexpr int kTries = 3;
	constexpr ULONGLONG kShort = 5 * 60 * 1000;
	const auto longer = [](int over) -> DWORD {
		static constexpr DWORD rests[] = {30000, 60000, 120000, 300000};
		return rests[std::clamp(over - 1, 0, 3)] / (testMode() ? 3 : 1);
	};
	const char *problem = start(int(reinterpret_cast<INT_PTR>(network)));
	for (int stops = 0, failedStarts = 0; !problem;) {
		const ULONGLONG begin = GetTickCount64();
		const char *trouble = startHelper();
		npuTrouble = trouble != nullptr;
		const ULONGLONG since = GetTickCount64();
		DWORD pause = 1000;
		if (trouble) {
			if (helper) TerminateProcess(helper, 1);
			logLine("FSR 4 did not get going: %s", trouble);
			++failedStarts;
			pause = failedStarts > kTries ? longer(failedStarts - kTries) : 10000 * failedStarts;
		}
		else {
			logLine("FSR 4 is ready after %.1f s", (since - begin) / 1000.0);
			failedStarts = 0;
			state = State::ready;
			watchHelper();
			npuTrouble = true;
			stops = GetTickCount64() - since > kShort ? 1 : stops + 1;
			if (stops > kTries) pause = longer(stops - kTries);
		}
		if (FAILED(device->GetDeviceRemovedReason())) {
			problem = "the graphics card has stopped";
			npuTrouble = false;
		}
		if (!problem && pause > 10000) logLine("FSR 4: tried again in %lu s (stops in a row %d, failed starts %d)", pause / 1000, stops, failedStarts);
		if (!problem) {
			triedAgainAt = GetTickCount64() + pause;
			Sleep(pause);
			triedAgainAt = 0;
		}
	}
	if (helper) TerminateProcess(helper, 1);
	state = State::failed;
	logLine("FSR 4 cannot run, XeSS is used instead: %s (graphics card: 0x%08lx)", problem,
		FAILED(gpu.error()) ? gpu.error() : device->GetDeviceRemovedReason());
	return 0;
}

static DXGI_FORMAT depthViewFormat(DXGI_FORMAT f)
{
	switch (f) {
	case DXGI_FORMAT_R32G8X24_TYPELESS: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
	case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT: case DXGI_FORMAT_R32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
	default: return DXGI_FORMAT_UNKNOWN;
	}
}

// Can we do what the game asks for? Fills in the sizes and formats whenever there are pictures at all.
static bool supported(const xess_d3d12_execute_params_t *p, Fsr4Gpu::Format &format)
{
	if (!p || !p->pColorTexture || !p->pOutputTexture || !p->inputWidth || !p->inputHeight) return false;
	const auto colour = p->pColorTexture->GetDesc(), output = p->pOutputTexture->GetDesc();
	format = {p->inputWidth, p->inputHeight, UINT(output.Width), output.Height, colour.Format, output.Format};
	if (!p->pVelocityTexture || !p->pDepthTexture) return false;
	for (const auto &corner : {p->inputColorBase, p->inputMotionVectorBase, p->inputDepthBase, p->outputColorBase})
		if (corner.x || corner.y) return false;
	const auto motion = p->pVelocityTexture->GetDesc(), depth = p->pDepthTexture->GetDesc();
	const auto wholeInput = [&](const D3D12_RESOURCE_DESC &d) { return d.Width == p->inputWidth && d.Height == p->inputHeight; };
	// the second one is the game's lower colour precision
	const auto colourFormat = [](DXGI_FORMAT f) { return f == DXGI_FORMAT_R16G16B16A16_FLOAT || f == DXGI_FORMAT_R11G11B10_FLOAT; };
	const auto ratio = [](float r) { return r > 1.49f && r < 3.02f; };
	return format.supported() && ratio(float(format.outputWidth) / format.inputWidth) && ratio(float(format.outputHeight) / format.inputHeight) &&
		wholeInput(colour) && wholeInput(motion) && wholeInput(depth) && colourFormat(colour.Format) && colourFormat(output.Format) &&
		(motion.Format == DXGI_FORMAT_R16G16_FLOAT || motion.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) &&
		depthViewFormat(depth.Format) != DXGI_FORMAT_UNKNOWN && (output.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
}

static bool networkReady(int wanted)
{
	static bool changing = false;
	if (shared::loadAcquire(header->wantedNetwork) != wanted) {
		shared::storeRelease(header->wantedNetwork, wanted);
		changing = true;
		logLine("FSR 4: loading network %d (%s, %s)", wanted, wanted & shared::kUltraPerformance ? "ultra performance" : "normal",
			wanted & shared::k1080p ? "1080p" : wanted & shared::k2160p ? "2160p" : "1440p");
	}
	const bool ready = shared::loadAcquire(header->loadedNetwork) == wanted;
	if (ready && changing) {
		changing = false;
		logLine("FSR 4: the network is loaded");
	}
	return ready;
}

// How the last pictures moved and how far away everything was, for the faces.
static constexpr size_t kMotions = 8;
static struct Motion { Fsr4Gpu::Texture texture; UINT width, height; UINT64 picture,
	run; bool sameScene; Fsr4Gpu::Texture people; ULONGLONG peopleAt; } motions[kMotions];
static std::mutex motionMutex;

// where the people are in this picture. The effects find them while the game draws its surfaces, and make it anew for the next
// picture; ours is shown one later, so it is copied. testPeople: the tests' own.
ComPtr<ID3D12Resource> testPeople;
static ComPtr<ID3D12Resource> peopleMask()
{
	if (testMode()) return testPeople;
	ComPtr<ID3D12Resource> mask;
	if (const auto find = effects::function<effects::PeopleMask>("PeopleMask")) mask.Attach(static_cast<ID3D12Resource *>(find()));
	return mask;
}
static void keepPeople(ID3D12GraphicsCommandList *list, Motion &m)
{
	m.peopleAt = 0;
	const ComPtr<ID3D12Resource> mask = settings::peopleNow() ? peopleMask() : nullptr;
	if (!mask) {
		gpu.retire(m.people);
		return;
	}
	const auto d = mask->GetDesc();
	if (m.people.resource) {
		const auto had = m.people.resource->GetDesc();
		if (had.Width != d.Width || had.Height != d.Height || had.Format != d.Format) gpu.retire(m.people);
	}
	if (!m.people.resource && !gpu.makeTexture(m.people, UINT(d.Width), d.Height, d.Format)) return;
	D3D12_RESOURCE_BARRIER b{};
	b.Transition = {mask.Get(), 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE};
	list->ResourceBarrier(1, &b);
	Fsr4Gpu::change(list, m.people, D3D12_RESOURCE_STATE_COPY_DEST);
	list->CopyResource(m.people.resource.Get(), mask.Get());
	Fsr4Gpu::change(list, m.people, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
	list->ResourceBarrier(1, &b);
	m.peopleAt = GetTickCount64();
}

static void keepMotion(ID3D12GraphicsCommandList *list, const xess_d3d12_execute_params_t *p, ID3D12Resource *colour, UINT64 picture,
	UINT64 thisRun, bool sameScene)
{
	std::lock_guard lock(motionMutex);
	Motion &m = motions[picture % kMotions];
	m.picture = 0;
	// scene colour: to tell the menus from the scene
	if (!recording && !settings::noDelay && !settings::facesNow() && !settings::eyesNow() && !settings::sharpNow()
		&& !settings::vistasNow() && !settings::sceneNow()) {
		gpu.retire(m.texture);
		gpu.retire(m.people);
		m.peopleAt = 0;
		return;
	}
	if (!m.texture.resource || m.width != p->inputWidth || m.height != p->inputHeight) {
		gpu.retire(m.texture);
		m.width = p->inputWidth;
		m.height = p->inputHeight;
		if (!gpu.makeTexture(m.texture, m.width, m.height, DXGI_FORMAT_R16G16B16A16_FLOAT)) return;
	}
	gpu.keepMotion(list, colour, p->pVelocityTexture, p->pDepthTexture, depthViewFormat(p->pDepthTexture->GetDesc().Format), m.texture);
	keepPeople(list, m);
	m.picture = picture;
	m.run = thisRun;
	m.sameScene = sameScene;
}

// picture N's list shows N-1 (the NPU works on N meanwhile), or with "No picture delay" N-1 moved to where everything
// is in N, which then has N's motion and depth.
static std::atomic<bool> movedToNow[kMotions]{};

UINT64 lastSent()
{
	std::lock_guard lock(queueMutex);
	return sentPicture;
}
std::atomic<unsigned> otherThanGuessed{0};

bool faceLink(ID3D12CommandQueue *queue, FaceLink &l)
{
	if (state != State::ready || !enabled || !lastFsr4) return false;
	const response::Now now = response::shownNow();  // before the lock
	l.between = now.between;
	{
		std::lock_guard lock(queueMutex);
		if (sentPicture < 2) return false;
		l.shared = &header->faces;
		l.memory = faceMemory;
		l.fence = faceFence;
		l.run = run;
		// with the game's frame generation on, AMD shows the pictures from a queue of its own, one or two pictures after
		// the game has sent them. The last one sent is then the NEXT picture, and waiting for it held AMD's queue, and through
		// AMD's Present the game, for about a picture: 51 pictures became 38. The one shown is the
		// last the card is done with.
		const bool elsewhere = queue && sentQueue && queue != sentQueue;
		UINT64 n = sentPicture;
		if (elsewhere && !(settings::framesRest & 1))
			if (const UINT64 done = gpuFence->GetCompletedValue(); done >= 2 && done < n && n - done < kMotions - 2) n = done;
		// with pictures in between it is known: the one that was the last sent when AMD was asked for them
		if (elsewhere && now.picture >= 2 && now.picture <= sentPicture && sentPicture - now.picture < kMotions - 2) {
			if (now.picture != n) ++otherThanGuessed;
			n = now.picture;
		}
		l.picture = movedToNow[n % kMotions] ? n : n - 1;
		l.drawn = queue == sentQueue ? nullptr : gpuFence;
		l.drawnPicture = n;
	}
	if (static std::atomic<bool> told{false}; l.drawn && queue
		&& !told.exchange(true)) logLine("our layers: the pictures are shown from another queue than the one they are drawn on, so the last one the card is done with is taken");
	std::lock_guard lock(motionMutex);
	const Motion &m = motions[l.picture % kMotions];
	const bool known = m.picture == l.picture && m.run == l.run;
	l.motion = known ? m.texture.resource : nullptr;
	l.sameScene = known && m.sameScene;
	l.people = known && m.peopleAt && GetTickCount64() - m.peopleAt < 500 ? m.people.resource : nullptr;     // no longer than that: another picture may be up
	return true;
}

// the game says the camera cut (XeSS's resetHistory), e.g. a new camera in a talk or a film. The
// effects then run every half-rate one in full for a while, so none shows what it made before the cut while the new
// picture settles. The picture of the cut itself is already drawn when we hear of it, so it is not covered.
static constexpr uint32_t kCutFullFrames = 30;      // about half a second
static void cameraCut()
{
	if (const auto hold = effects::function<effects::Hold>("Hold")) hold(kCutFullFrames);
}

xess_result_t draw(ID3D12GraphicsCommandList *list, const xess_d3d12_execute_params_t *p, const std::function<xess_result_t(bool)> &xess)
{
	static Fsr4Gpu::Texture colourCopy;     // of the previous picture: the game reuses its own
	static Fsr4Gpu::Constants constants;
	static Fsr4Gpu::Format refused;
	static UINT64 picture = 0, drawnRun = 0;
	static bool havePrevious = false, drewFsr4 = false, emptyInput = false;
	if (p && p->resetHistory && (settings::opts & ~(1u << settings::kOptCas))) cameraCut();     // only while something is half rate (CAS is not)

	Fsr4Gpu::Format format;
	const bool possible = list && supported(p, format);
	if (possible && state == State::idle && SUCCEEDED(p->pColorTexture->GetDevice(IID_PPV_ARGS(&device)))) {
		state = State::starting;
		if (HANDLE thread = CreateThread(nullptr, 0, helperThread, reinterpret_cast<void *>(INT_PTR(format.network())), 0, nullptr)) CloseHandle(thread);
	}
	if (!possible && format.inputWidth && format != refused) {
		refused = format;
		logLine("FSR 4 cannot do %ux%u (format %d) to %ux%u (format %d), XeSS is used instead", format.inputWidth, format.inputHeight,
			int(format.input), format.outputWidth, format.outputHeight, int(format.output));
	}
	const bool ready = possible && state == State::ready && networkReady(format.network());
	if (format.inputWidth) {
		lastInput = Size{int(format.inputWidth), int(format.inputHeight)};
		lastOutput = Size{int(format.outputWidth), int(format.outputHeight)};
		lastFsr4 = ready && enabled;
		lastPossible = possible;
		lastTime = GetTickCount64();
	}
	if (!ready || !enabled) {
		havePrevious = false;
		const bool forget = drewFsr4;
		drewFsr4 = false;
		return xess(forget);
	}

	if (format != gpu.format()) {
		gpu.retire(colourCopy);                      // keep alive while earlier frames finish
		if (!gpu.setFormat(format) || !gpu.makeTexture(colourCopy, format.inputWidth, format.inputHeight, format.input)) {
			logLine("FSR 4: out of memory for %ux%u", format.outputWidth, format.outputHeight);
			state = State::failed;
			return xess(true);
		}
		havePrevious = false;
		emptyInput = true;
		logLine("FSR 4: %ux%u to %ux%u, network %d, colours with %d bits", format.inputWidth, format.inputHeight, format.outputWidth,
			format.outputHeight, format.network(), format.input == DXGI_FORMAT_R11G11B10_FLOAT ? 11 : 16);
	}

	const UINT64 thisRun = run;
	if (drawnRun != thisRun) {                       // a new helper counts from the beginning
		drawnRun = thisRun;
		picture = 0;
		havePrevious = false;
		timing::reset();
#ifdef BLINK_WATCH
		for (bool &w : watch::waiting) w = false;
#endif
	}
	const UINT64 id = picture + 1;
	timing::collect(id, havePrevious);
#ifdef BLINK_WATCH
	watch::collect(id, havePrevious, Size{int(format.inputWidth), int(format.inputHeight)}, Size{int(format.outputWidth), int(format.outputHeight)});
	const UINT finishWatch = UINT(id % Fsr4Gpu::kWatchPlaces);
	const UINT watchPlace = UINT((id + 1) % Fsr4Gpu::kWatchPlaces);     // the next finish() adds what it makes of it
#else
	const UINT finishWatch = Fsr4Gpu::kNoPlace, watchPlace = Fsr4Gpu::kNoPlace;
#endif
	timing::stamp(list, id, 0);
	xess_result_t result = XESS_RESULT_SUCCESS;
	const bool now = havePrevious && settings::noDelay;     // the screen gets the last picture moved to this one's place, see prepare()
	movedToNow[id % kMotions] = now;
	constants.showNow = now;
	if (havePrevious) gpu.finish(list, colourCopy.resource.Get(), p->pOutputTexture, constants, finishWatch);
	else result = xess(false);                       // nothing to show from before, so XeSS draws this one
	drewFsr4 = true;
	const auto photoInput = [&] {                    // the game's picture of what the screen will show
		photo::Input in;
		if (gpu.readBack(list, colourCopy, in.pixels, in.pitch)) {
			in.fence = gpuFence;
			in.signal = id;
			in.width = format.inputWidth;
			in.height = format.inputHeight;
			in.format = format.input;
			in.calm = settings::glintFix >= 2;
			photoCopied = std::move(in);
		}
		else logLine("photo: no room for the game's picture before FSR 4");
		photoState = photoCopied.pixels ? 2 : 0;
		scaler.takePhoto();
	};
	if (havePrevious && !now && photoState == 1) photoInput();     // the one FSR 4 has just drawn from
	if (recording && havePrevious) {                 // the record key: the same picture, each time
		std::lock_guard lock(recordMutex);
		const double at = sinceRecordStart();
		if (recording && at < kRecordSeconds && film.pictures.size() < kMostRecorded && recordedBytes < kMostRecordedBytes) {
			photo::Input in;
			if (gpu.readBack(list, colourCopy, in.pixels, in.pitch)) {
				in.fence = gpuFence;
				in.signal = id;
				in.width = format.inputWidth;
				in.height = format.inputHeight;
				in.format = format.input;
				in.calm = settings::glintFix >= 2;
				recordedBytes += size_t(in.pitch) * in.height;
				in.jitter[0] = constants.jitter[0], in.jitter[1] = constants.jitter[1];     // still the last picture's, as colourCopy
				if (id > 1 && std::count_if(film.pictures.begin(), film.pictures.end(),
					[](const photo::Input &i) { return i.moved != nullptr; }) < ptrdiff_t(kMostMoved)) {
					std::lock_guard motionLock(motionMutex);
					Motion &m = motions[(id - 1) % kMotions];
					if (m.picture == id - 1 && m.run == thisRun && m.width == in.width && m.height == in.height && m.texture.resource) {
						if (gpu.readBack(list, m.texture, in.moved, in.movedPitch)) recordedBytes += size_t(in.movedPitch) * in.height;
						else in.moved = nullptr;
					}
				}
				film.pictures.push_back(std::move(in));
				film.seconds.push_back(at);
			}
		}
		else if (recording) recordDone();
	}
	timing::stamp(list, id, 1);

	constants = gpu.constants(p->jitterOffsetX, p->jitterOffsetY, !havePrevious || p->resetHistory, !havePrevious);
	constants.glintFix = UINT(settings::glintFix.load());
	// a copy with the game's broken points mended, and the small spots above white brought down with Glint fix "calm"
	gpu.copy(list, p->pColorTexture, p->pVelocityTexture, colourCopy, settings::glintFix >= 2 && havePrevious, watchPlace, constants,
		p->pDepthTexture, depthViewFormat(p->pDepthTexture->GetDesc().Format));
	timing::stamp(list, id, 2);

	if (emptyInput) {                                // what an earlier size left there would be seen at the edge; 0x80 is zero to the network
		emptyInput = false;
		memset(networkInput, 0x80, shared::kTensorBytes);
	}
#ifdef BLINK_WATCH
	gpu.watchBefore(list, colourCopy.resource.Get(), watchPlace);
#endif
	if (now && photoState == 1) photoInput();        // this one: its places are the ones shown
	ComPtr<ID3D12Resource> depthBefore;
	if (now) {
		std::lock_guard lock(motionMutex);
		const Motion &m = motions[(id - 1) % kMotions];
		if (m.picture == id - 1 && m.run == thisRun && m.width == p->inputWidth && m.height == p->inputHeight) depthBefore = m.texture.resource;
	}
	gpu.prepare(list, colourCopy.resource.Get(), p->pVelocityTexture, p->pDepthTexture, depthViewFormat(p->pDepthTexture->GetDesc().Format), constants,
		now ? p->pOutputTexture : nullptr, depthBefore.Get());
	keepMotion(list, p, colourCopy.resource.Get(), id, thisRun, havePrevious && !p->resetHistory);
	havePrevious = true;
	timing::stamp(list, id, 3);
	picture = id;
	const Tag tag{id, thisRun};
	tagList(list, tag);
	return result;
}

int testState() { return int(state.load()); }
int testNetwork() { return header
	&& shared::loadAcquire(header->loadedNetwork) == shared::loadAcquire(header->wantedNetwork) ? shared::loadAcquire(header->loadedNetwork) : -1; }

}
