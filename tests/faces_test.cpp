// Tests the faces without the game: a picture with a near face is the finished picture, first still and then gliding from
// side to side, while FSR 4 runs beside it with motion vectors that tell how it glides. With 1080 as the last
// number our final scaler runs as well, if the picture is smaller than the screen. The window is never shown.
//   faces_test.exe <picture.rgba> <width> <height> <milliseconds per picture> <result folder or -> <max internal>      (see test.ps1)
#include "test.h"
#include <DirectXPackedVector.h>
#include <algorithm>
#include <cmath>
#include "../src/common/shared.h"
#include "../third_party/xess/xess.h"
#include "../third_party/xess/xess_d3d12.h"

constexpr UINT kBuffers = 3, kInputW = 1280, kInputH = 720;
constexpr DXGI_FORMAT kFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
using Pixels = std::vector<unsigned char>;

static int w, h, outW, outH;                             // the finished picture, and the one on the screen
static ID3D12Resource *(*realPicture)(unsigned);
static double milliseconds;
static HMODULE mod;
static ComPtr<ID3D12Device> device;
static ComPtr<ID3D12CommandQueue> queue;
static ComPtr<IDXGISwapChain3> chain;
static ComPtr<ID3D12Resource> picture, grey, upload, readback, colour, motion[3], depth, halfDepth, output, heavy[2];     // motion: to the left, still, to the right
static ComPtr<ID3D12CommandAllocator> allocators[kBuffers];
static ComPtr<ID3D12GraphicsCommandList> list;
static ComPtr<ID3D12Fence> fence;
static HANDLE event;
static UINT64 signals = 0, signalOf[kBuffers]{};
static xess_context_handle_t context;
#define MOD(type, name) reinterpret_cast<type>(GetProcAddress(mod, name))
#define XESS(name) MOD(decltype(&name), #name)

static void waitFor(UINT64 value)
{
	if (fence->GetCompletedValue() >= value) return;
	HR(fence->SetEventOnCompletion(value, event));
	WaitForSingleObject(event, 5000);
}
static void begin(UINT i)
{
	waitFor(signalOf[i]);
	HR(allocators[i]->Reset());
	HR(list->Reset(allocators[i].Get(), nullptr));
}
static void send(UINT i)
{
	HR(list->Close());
	ID3D12CommandList *lists[] = {list.Get()};
	queue->ExecuteCommandLists(1, lists);
	HR(queue->Signal(fence.Get(), signalOf[i] = ++signals));
}
static void change(ID3D12Resource *r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
	const auto b = transition(r, from, to);
	list->ResourceBarrier(1, &b);
}
static ComPtr<ID3D12Resource> filled(UINT width, UINT height, DXGI_FORMAT format, UINT bytes, const void *pixels, bool one, D3D12_RESOURCE_STATES state)     // one: all pixels are like the first
{
	auto r = makeTexture(device.Get(), width, height, format, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
	unsigned char *memory;
	HR(upload->Map(0, nullptr, reinterpret_cast<void **>(&memory)));
	for (UINT y = 0; y < height; ++y)
		for (UINT x = 0; x < width; ++x) memcpy(memory + size_t(y) * rowBytes(width * bytes) + size_t(x) * bytes, static_cast<const char *>(pixels) + (one ? 0 : (size_t(y) * width + x) * bytes), bytes);
	upload->Unmap(0, nullptr);
	begin(0);
	const D3D12_TEXTURE_COPY_LOCATION to{r.Get()};
	D3D12_TEXTURE_COPY_LOCATION from{upload.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
	from.PlacedFootprint.Footprint = {format == DXGI_FORMAT_R32G8X24_TYPELESS ? DXGI_FORMAT_R32_TYPELESS : format, width, height, 1, rowBytes(width * bytes)};
	list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
	change(r.Get(), D3D12_RESOURCE_STATE_COPY_DEST, state);
	send(0);
	waitFor(signals);
	return r;
}

// The picture glides this many pixels between two pictures, and turns every 24.
static int speed = 0, number = 0, place = 0, placeBefore = 0;
static int shownPlace() { return noDelay() ? place : placeBefore; }     // where the picture on the screen is
static int burden = 0;                                   // extra copies, so that the graphics card is what takes time, as in the game
static ID3D12Resource *source;
static Pixels whole;
static void showOne()
{
	static LARGE_INTEGER last{}, frequency{};
	if (!frequency.QuadPart) QueryPerformanceFrequency(&frequency);
	for (LARGE_INTEGER now;;) {
		QueryPerformanceCounter(&now);
		const double left = (burden ? 0 : milliseconds) - double(now.QuadPart - last.QuadPart) * 1000 / frequency.QuadPart;
		if (left <= 0) {                                 // the card's clock goes up and down, so its extra work must as well
			const double took = std::clamp(double(now.QuadPart - last.QuadPart) * 1000 / frequency.QuadPart / milliseconds, .5, 2.);
			if (burden) burden = std::clamp(int(std::lround(burden * (1 - .02 * (took - 1)) / 2 + (took < 1 ? .5 : 0))) * 2, 2, 4000);
			last = now;
			break;
		}
		YieldProcessor();                                // Sleep is too coarse for this
	}
	for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&m);
	const UINT i = chain->GetCurrentBackBufferIndex();
	begin(i);
	const int step = speed * (number++ / 24 % 2 ? -1 : 1);
	for (int k = 0; k < burden; ++k) {
		list->CopyResource(heavy[k % 2].Get(), heavy[1 - k % 2].Get());
		for (int m = 0; m < 2; ++m) change(heavy[m].Get(), k % 2 == m ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COPY_SOURCE, k % 2 == m ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_COPY_DEST);
	}
	xess_d3d12_execute_params_t p{};
	p.pColorTexture = colour.Get();
	p.pVelocityTexture = motion[step < 0 ? 0 : step ? 2 : 1].Get();
	p.pDepthTexture = (halfDepth ? halfDepth : depth).Get();
	p.pOutputTexture = output.Get();
	p.exposureScale = 1;
	p.inputWidth = kInputW;
	p.inputHeight = kInputH;
	static const auto execute = XESS(xessD3D12Execute);
	if (execute(context, list.Get(), &p)) { check(false, "xessD3D12Execute"); finish(); }
	placeBefore = place;                                 // FSR 4 shows every picture one later
	place += step;
	ComPtr<ID3D12Resource> buffer;
	HR(chain->GetBuffer(i, IID_PPV_ARGS(&buffer)));
	change(buffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
	const D3D12_TEXTURE_COPY_LOCATION to{buffer.Get()}, from{source};
	const int shift = shownPlace();
	const D3D12_BOX box{UINT(std::max(0, -shift)), 0, 0, UINT(std::min(w, w - shift)), UINT(h), 1};
	list->CopyTextureRegion(&to, UINT(std::max(0, shift)), 0, 0, &from, &box);
	change(buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
	send(i);
	HR(chain->Present(0, 0));
}
static Pixels shown()
{
	const UINT i = (chain->GetCurrentBackBufferIndex() + kBuffers - 1) % kBuffers;
	ComPtr<ID3D12Resource> buffer = realPicture(i);
	if (!buffer) HR(chain->GetBuffer(i, IID_PPV_ARGS(&buffer)));
	begin(i);
	change(buffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
	D3D12_TEXTURE_COPY_LOCATION to{readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
	const D3D12_TEXTURE_COPY_LOCATION from{buffer.Get()};
	to.PlacedFootprint.Footprint = {kFormat, UINT(outW), UINT(outH), 1, rowBytes(outW * 4)};
	list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
	change(buffer.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
	send(i);
	waitFor(signals);
	const unsigned char *memory;
	Pixels pixels(size_t(outW) * outH * 4);
	HR(readback->Map(0, nullptr, reinterpret_cast<void **>(const_cast<unsigned char **>(&memory))));
	for (int y = 0; y < outH; ++y) memcpy(pixels.data() + size_t(y) * outW * 4, memory + size_t(y) * rowBytes(outW * 4), size_t(outW) * 4);
	readback->Unmap(0, nullptr);
	return pixels;
}

struct Numbers { float note, fade, x, y, side, have, answers, age, ages, fade2, x2, y2, side2; };
static Numbers numbers()
{
	Numbers n{};
	MOD(int (*)(Numbers *), "npuFsr4FaceNumbers")(&n);
	return n;
}

static HWND hwnd;
static void makeChain()
{
	waitFor(signals);
	chain.Reset();
	ComPtr<IDXGIFactory4> factory;
	ComPtr<IDXGISwapChain1> c;
	HR(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
	const DXGI_SWAP_CHAIN_DESC1 d{UINT(w), UINT(h), kFormat, FALSE, {1, 0}, DXGI_USAGE_RENDER_TARGET_OUTPUT, kBuffers, DXGI_SCALING_STRETCH, DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL};
	HR(factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &d, nullptr, nullptr, &c));
	HR(c.As(&chain));
	ComPtr<ID3D12Resource> buffer = realPicture(0);
	if (!buffer) HR(chain->GetBuffer(0, IID_PPV_ARGS(&buffer)));
	outW = int(buffer->GetDesc().Width);
	outH = int(buffer->GetDesc().Height);
	for (auto &s : signalOf) s = 0;
}

static std::string results;
static int state() { static const auto f = MOD(int (*)(), "npuFsr4State"); return f(); }
static void setFaces(int level) { MOD(void (*)(int), "npuFsr4Faces")(level); }
static void setDistance(int level) { MOD(void (*)(int), "npuFsr4FaceDistance")(level); }
static void setEyes(int on) { MOD(void (*)(int), "npuFsr4Eyes")(on); }
static void setSharp(int on) { MOD(void (*)(int), "npuFsr4SharpFaces")(on); }
static void setEveryOther(int on) { MOD(void (*)(int), "npuFsr4EveryOther")(on); }
static void setFaceCount(int count) { MOD(void (*)(int), "npuFsr4FaceCount")(count); }
static const char *const kLookNames[shared::Faces::kLooks] = {"no faces", "CNN 160", "CNN 128"};
static void save(const std::string &name, const Pixels &p)
{
	FILE *f = nullptr;
	if (results == "-" || fopen_s(&f, (results + "\\" + name).c_str(), "wb") || !f) return;
	fwrite(p.data(), 1, p.size(), f);
	fclose(f);
}
template <class F> static bool until(F done, int seconds)
{
	for (const ULONGLONG end = GetTickCount64() + seconds * 1000; GetTickCount64() < end;) {
		showOne();
		if (done()) return true;
	}
	return false;
}

// with a picture in between, as the game's frame generation shows them: first the one half way, then the game's own. told:
// does the mod know which is which? Is the look where the face is, in both?
static void show(int shift, bool upscale, int step)
{
	const UINT i = chain->GetCurrentBackBufferIndex();
	begin(i);
	if (upscale) {
		for (int k = 0; k < burden; ++k) {
			list->CopyResource(heavy[k % 2].Get(), heavy[1 - k % 2].Get());
			for (int m = 0; m < 2; ++m) change(heavy[m].Get(), k % 2 == m ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COPY_SOURCE, k % 2 == m ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_COPY_DEST);
		}
		xess_d3d12_execute_params_t p{};
		p.pColorTexture = colour.Get(), p.pVelocityTexture = motion[step < 0 ? 0 : step ? 2 : 1].Get(), p.pDepthTexture = depth.Get(), p.pOutputTexture = output.Get();
		p.exposureScale = 1, p.inputWidth = kInputW, p.inputHeight = kInputH;
		static const auto execute = XESS(xessD3D12Execute);
		if (execute(context, list.Get(), &p)) { check(false, "xessD3D12Execute"); finish(); }
	}
	ComPtr<ID3D12Resource> buffer;
	HR(chain->GetBuffer(i, IID_PPV_ARGS(&buffer)));
	change(buffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
	const D3D12_TEXTURE_COPY_LOCATION to{buffer.Get()}, from{source};
	const D3D12_BOX box{UINT(std::max(0, -shift)), 0, 0, UINT(std::min(w, w - shift)), UINT(h), 1};
	list->CopyTextureRegion(&to, UINT(std::max(0, shift)), 0, 0, &from, &box);
	change(buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
	send(i);
}
constexpr int kSpeed = 12;                               // pixels of the finished picture between two pictures
static void play(const std::string &name)
{
	printf("%dx%d to %dx%d\n", w, h, outW, outH);
	speed = place = placeBefore = 0;
	source = picture.Get();
	for (int i = 0; i < 30; ++i) showOne();
	const Pixels original = shown();
	if (outW == w) check(original == whole, "faces off: nothing is changed");
	save(name + "off.rgba", original);

	setFaces(shared::Faces::kClear);
	const float first = numbers().answers;
	const ULONGLONG asked = GetTickCount64();
	const bool got = until([&] { return numbers().answers > first; }, 30);
	check(got, "the first answer comes after %.1f s", (GetTickCount64() - asked) / 1000.0);
	if (!got) finish();
	for (int i = 0; i < 60; ++i) showOne();
	Numbers n = numbers();
	const float scale = float(outW) / w;
	for (float *v : {&n.x, &n.y, &n.side, &n.x2, &n.y2, &n.side2}) *v *= scale;
	if (n.fade2 > 0) printf("       another face at %.0f, %.0f, the square around it %.0f, fade %.2f\n", n.x2, n.y2, n.side2, n.fade2);
	printf("       the face is at %.0f, %.0f, the square around it %.0f, fade %.2f\n", n.x, n.y, n.side, n.fade);
	const Numbers face = n;
	const Pixels still = shown();
	save(name + "still.rgba", still);

	// the same pixels of the face in two pictures, the second one glided
	const int left = std::max(int(400 * scale), int(n.x - n.side / 2)), right = std::min(outW - int(400 * scale), int(n.x + n.side / 2)), top = std::max(0, int(n.y - n.side / 2)), bottom = std::min(outH, int(n.y + n.side / 2));
	struct Difference { double layer, wrong; };
	const auto compare = [&](const Pixels &now, int shift) {
		Difference r{};
		size_t many = 0;
		for (int y = top; y < bottom; ++y)
			for (int x = left; x < right; ++x)
				for (int k = 0; k < 3; ++k) {
					const size_t at = (size_t(y) * outW + x) * 4 + k, there = at + shift * 4;
					const int a = still[at] - original[at], b = now[there] - original[at];
					if (abs(a) < 3) continue;
					r.layer += abs(a);
					r.wrong += abs(a - b);
					++many;
				}
		return Difference{r.layer / many, r.wrong / many};
	};
	int outside = 0;
	for (int y = 0; y < outH; ++y)
		for (int x = 0; x < outW; ++x)
			if ((x < n.x - n.side * .6 || x > n.x + n.side * .6 || y < n.y - n.side * .6 || y > n.y + n.side * .6) &&
				(n.fade2 <= 0 || x < n.x2 - n.side2 * .6 || x > n.x2 + n.side2 * .6 || y < n.y2 - n.side2 * .6 || y > n.y2 + n.side2 * .6))
				for (int k = 0; k < 3; ++k) outside = std::max(outside, abs(still[(size_t(y) * outW + x) * 4 + k] - original[(size_t(y) * outW + x) * 4 + k]));
	Difference r = compare(still, 0);
	check(n.fade > .9f && r.layer > 4, "still: the face is changed by %.1f of 255 on average", r.layer);
	if (n.fade2 > .5f) {
		double layer = 0;
		size_t many = 0;
		for (int y = std::max(0, int(n.y2 - n.side2 / 4)); y < std::min(outH, int(n.y2 + n.side2 / 4)); ++y)
			for (int x = std::max(0, int(n.x2 - n.side2 / 4)); x < std::min(outW, int(n.x2 + n.side2 / 4)); ++x)
				for (int k = 0; k < 3; ++k, ++many) layer += abs(still[(size_t(y) * outW + x) * 4 + k] - original[(size_t(y) * outW + x) * 4 + k]);
		check(layer / many > 2, "the other face is changed as well, by %.1f of 255", layer / many);
	}
	check(outside <= 2, "outside the square by at most %d", outside);
	for (int i = 0; i < 20; ++i) showOne();
	r = compare(shown(), 0);
	check(r.wrong < .15 * r.layer, "some pictures later it looks the same, %.1f apart: it does not flicker", r.wrong);

	const float answersBefore = numbers().answers;
	speed = kSpeed;
	number = 0;
	place = placeBefore = 0;
	LARGE_INTEGER a, b, frequency;
	QueryPerformanceFrequency(&frequency);
	QueryPerformanceCounter(&a);
	constexpr int kMany = 24 * 24 + 16;
	for (int i = 0; i < kMany; ++i) showOne();
	QueryPerformanceCounter(&b);
	n = numbers();
	const float answers = n.answers - answersBefore;
	printf("       %.1f ms per picture: an answer to %.0f %% of them, the last one %.0f pictures late\n", double(b.QuadPart - a.QuadPart) * 1000 / frequency.QuadPart / kMany, answers * 100 / kMany, n.age);
	const Pixels gliding = shown();
	save(name + "gliding.rgba", gliding);
	r = compare(gliding, std::lround(shownPlace() * scale));
	check(r.wrong < std::max(.4 * r.layer, 3.), "gliding %d pixels per picture: the look follows the face, %.1f of %.1f wrong", speed, r.wrong, r.layer);

	// the same when the processor is some pictures ahead of the graphics card, as in the game
	const auto run = [&](int many) {
		waitFor(signals);
		QueryPerformanceCounter(&a);
		for (int i = 0; i < many; ++i) showOne();
		waitFor(signals);
		QueryPerformanceCounter(&b);
		return double(b.QuadPart - a.QuadPart) * 1000 / frequency.QuadPart / many;
	};
	speed = place = placeBefore = 0;
	burden = 40;
	run(300);
	const Numbers start = numbers();
	speed = kSpeed;
	number = 0;
	const double each = run(kMany);
	const Numbers stop = numbers();
	const float come = stop.answers - start.answers;
	const Pixels busy = shown();
	save(name + "busy.rgba", busy);
	r = compare(busy, std::lround(shownPlace() * scale));
	printf("       the graphics card busy, %.1f ms per picture: an answer to %.0f %% of them, %.1f pictures late\n", each, come * 100 / kMany, (stop.ages - start.ages) / come);
	check(come > 0 && r.wrong < std::max(.4 * r.layer, 3.), "the look follows the face then too, %.1f of %.1f wrong", r.wrong, r.layer);
	for (const int look : {int(shared::Faces::kOff), int(shared::Faces::kClear), int(shared::Faces::kClearSmall)}) {
		setFaces(look);
		speed = place = placeBefore = 0;
		run(look ? 200 : 60);                        // long enough to load it
		const Numbers from = numbers();
		const double time = run(kMany);
		const Numbers to = numbers();
		printf("       %s: %.1f ms per picture, an answer to %.0f %% of them, %.1f pictures late\n", kLookNames[look], time, (to.answers - from.answers) * 100 / kMany, (to.ages - from.ages) / std::max(1.f, to.answers - from.answers));
	}
	burden = 0;

	source = grey.Get();
	speed = place = 0;
	showOne();
	double rest = 0;
	const Pixels plain = shown();
	for (int y = top; y < bottom; ++y)
		for (int x = left; x < right; ++x)
			for (int k = 0; k < 3; ++k) rest += abs(plain[(size_t(y) * outW + x) * 4 + k] - 90);
	rest /= double(right - left) * (bottom - top) * 3;
	check(rest < 1, "another picture at once: hardly anything of the face is left in it, %.2f of 255", rest);
	source = picture.Get();
	for (int i = 0; i < 60; ++i) showOne();
	setFaces(shared::Faces::kClearSmall);
	const float before = numbers().answers;
	check(until([&] { return numbers().answers > before; }, 30), "the other network answers");
	for (int i = 0; i < 60; ++i) showOne();
	const Pixels clear = shown();
	save(name + "clear.rgba", clear);
	double change = 0, background = 0;
	size_t many = 0, manyBehind = 0;
	for (int y = top; y < bottom; ++y)
		for (int x = left; x < right; ++x)
			for (int k = 0; k < 3; ++k, ++many) change += abs(clear[(size_t(y) * outW + x) * 4 + k] - original[(size_t(y) * outW + x) * 4 + k]);
	check(change / many > .8, "  and changes the square by %.1f of 255 on average", change / many);

	setEveryOther(1);
	for (const int look : {int(shared::Faces::kClear), int(shared::Faces::kClearSmall)}) {
		setFaces(look);
		for (int i = 0; i < 30; ++i) showOne();
		const Numbers before2 = numbers();
		for (int i = 0; i < 200; ++i) showOne();
		const Numbers after = numbers();
		const float part = (after.answers - before2.answers) / 2;
		check(part > 10 && part < (face.fade2 > 0 ? 101 : 55), "%s every other picture: an answer to %.0f %% of the pictures, %.1f pictures late", kLookNames[look], part, (after.ages - before2.ages) / (after.answers - before2.answers));
	}
	setEveryOther(0);
	if (face.fade2 > 0) {
		setFaceCount(1);
		for (int i = 0; i < 60; ++i) showOne();
		const Numbers one = numbers();
		check(std::min(one.fade, one.fade2) < .05f && std::max(one.fade, one.fade2) > .5f, "one face at a time: the looks %.2f and %.2f", one.fade, one.fade2);
		setFaceCount(2);
		for (int i = 0; i < 60; ++i) showOne();
	}

	setFaces(0);
	setEyes(1);
	for (int i = 0; i < 90; ++i) showOne();
	const Pixels eyes = shown();
	save(name + "eyes.rgba", eyes);
	size_t changed = 0, farAway = 0;
	for (int y = 0; y < outH; ++y)
		for (int x = 0; x < outW; ++x) {
			const size_t at = (size_t(y) * outW + x) * 4;
			int most = 0;                                // a difference of one is only the noise that hides the colour steps
			for (int k = 0; k < 3; ++k) most = std::max(most, abs(eyes[at + k] - original[at + k]));
			if (most > 1) {
				++changed;
				const auto out = [&](float cx, float cy, float side) { return std::abs(x - cx) > side * .3f || y < cy - side * .25f || y > cy + side * .15f; };
				farAway += out(face.x, face.y, face.side) && (face.fade2 <= 0 || out(face.x2, face.y2, face.side2));
			}
		}
	check(changed > 200 && changed < size_t(outW) * outH / 50 && !farAway, "only the eyes: %zu points of the picture change, %zu of them far from any eye", changed, farAway);
	setEyes(0);

	// sharper faces: alone, then with the CNN, then what they cost and if they follow the face
	setSharp(1);
	const float beforeSharp = numbers().answers;
	check(until([&] { return numbers().answers > beforeSharp + 100; }, 30), "sharper faces, no model: answers come");
	for (int i = 0; i < 90; ++i) showOne();
	const Pixels sharp = shown();
	save(name + "sharp.rgba", sharp);
	const auto detail = [&](const Pixels &p) {           // how much neighbours differ, in the face itself
		double sum = 0;
		size_t many = 0;
		for (int y = std::max(1, int(face.y - face.side / 4)); y < std::min(outH - 1, int(face.y + face.side / 4)); ++y)
			for (int x = std::max(1, int(face.x - face.side / 4)); x < std::min(outW - 1, int(face.x + face.side / 4)); ++x, ++many)
				for (const size_t next : {size_t(4), size_t(outW) * 4}) sum += abs(p[(size_t(y) * outW + x) * 4 + 1] - p[(size_t(y) * outW + x) * 4 + 1 + next]);
		return sum / many;
	};
	int sharpOutside = 0;
	for (int y = 0; y < outH; ++y)
		for (int x = 0; x < outW; ++x)
			if ((std::abs(x - face.x) > face.side * .6 || std::abs(y - face.y) > face.side * .6) && (face.fade2 <= 0 || std::abs(x - face.x2) > face.side2 * .6 || std::abs(y - face.y2) > face.side2 * .6))
				for (int k = 0; k < 3; ++k) sharpOutside = std::max(sharpOutside, abs(sharp[(size_t(y) * outW + x) * 4 + k] - original[(size_t(y) * outW + x) * 4 + k]));
	check(detail(sharp) > 1.04 * detail(original), "  the face has more detail, %.2f against %.2f", detail(sharp), detail(original));
	check(sharpOutside <= 2, "  outside the squares by at most %d", sharpOutside);
	burden = 40;
	run(200);
	for (const int look : {0, int(shared::Faces::kClearSmall)}) {
		setFaces(look);
		setEveryOther(look != 0);                        // with the CNN as recommended
		for (const int on : {0, 1}) {
			if (!look && !on) setEyes(1);                // so that there is something to do
			setSharp(on);
			speed = place = placeBefore = 0;
			run(200);
			const Numbers from = numbers();
			speed = on ? kSpeed : 0;
			number = 0;
			const double time = run(kMany / 2);
			const Numbers to = numbers();
			if (!look && !on) setEyes(0);
			printf("       %s%s: %.1f ms per picture, an answer to %.0f %% of them, %.1f pictures late, NPU %.1f ms a look\n", look ? "CNN 128, every other picture" : "eyes or nothing", on ? " + sharper" : "", time,
				(to.answers - from.answers) * 200 / kMany, (to.ages - from.ages) / std::max(1.f, to.answers - from.answers), MOD(float (*)(), "npuFsr4FaceMilliseconds")());
		}
	}
	burden = 0;
	speed = place = placeBefore = 0;
	for (int i = 0; i < 60; ++i) showOne();
	const Pixels bothOn = shown();
	save(name + "sharp_cnn.rgba", bothOn);
	check(detail(bothOn) > 1.02 * detail(original), "  with the CNN too, %.2f", detail(bothOn));
	setSharp(0);
	setEveryOther(0);
	setFaces(0);
	for (int i = 0; i < 30; ++i) showOne();
	check(shown() == original, "  off again: exactly as before");

	// the same picture must give each distance what its limits say: the share of the look for a face of this height
	setFaces(shared::Faces::kClear);
	static const float limits[][2] = {{.18f, .26f}, {.12f, .18f}, {.07f, .11f}};
	for (int d = 0; d < 3; ++d) {
		setDistance(d);
		for (int i = 0; i < 60; ++i) showOne();
		const Numbers at = numbers();
		const float part = at.side / 1.6f / outH, t = std::clamp((part - limits[d][0]) / (limits[d][1] - limits[d][0]), 0.f, 1.f), expected = t * t * (3 - 2 * t);
		check(std::abs(at.fade - expected) < .1f, "distance %d, a face of %.1f %% of the height: %.2f of its look", d, part * 100, at.fade);
	}
	setDistance(1);
	setFaces(0);

	// everything to the left of the face's middle third is now a metre and more behind it
	setFaces(shared::Faces::kClear);
	std::vector<float> depths(size_t(kInputW) * kInputH);
	const float edge = (face.x - .13f * face.side) / outW;
	for (size_t i = 0; i < depths.size(); ++i) depths[i] = i % kInputW < edge * kInputW ? .002f : .01f;
	halfDepth = filled(kInputW, kInputH, DXGI_FORMAT_R32_TYPELESS, 4, depths.data(), false, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	for (int i = 0; i < 60; ++i) showOne();
	const Pixels half = shown();
	save(name + "behind.rgba", half);
	for (int y = top; y < bottom; ++y)
		for (int x = left; x < int(edge * outW) - 12; ++x)
			for (int k = 0; k < 3; ++k, ++manyBehind) background += abs(half[(size_t(y) * outW + x) * 4 + k] - original[(size_t(y) * outW + x) * 4 + k]);
	check(background / manyBehind < .3 && compare(half, 0).wrong < .7 * compare(half, 0).layer, "what is behind the face is left alone, %.2f of 255, the face is not", background / manyBehind);
	setFaces(0);
	for (int i = 0; i < 5; ++i) showOne();
	check(shown() == original, "off again: exactly as before");
	waitFor(signals);
	halfDepth.Reset();
}

// A face too far away for the model (between 6 and 12 % of the height): only sharpened.
static void playFar()
{
	speed = place = placeBefore = 0;
	source = picture.Get();
	setFaces(shared::Faces::kClearSmall);
	setDistance(1);
	for (int i = 0; i < 300; ++i) showOne();
	const Pixels original = shown();
	int most = 0;                                        // one is only the noise that hides the colour steps
	for (size_t i = 0; i < whole.size(); ++i) most = std::max(most, abs(original[i] - whole[i]));
	check(most <= 1, "a far face, only the CNN: nothing is changed, at most %d", most);
	setSharp(1);
	const float before = numbers().answers;
	check(until([&] { return numbers().answers > before + 100; }, 30), "sharper faces too: answers come");
	for (int i = 0; i < 60; ++i) showOne();
	const Numbers n = numbers();
	const Pixels sharp = shown();
	save("far_off.rgba", original);
	save("far_sharp.rgba", sharp);
	double change = 0;
	int many = 0, outside = 0;
	for (int y = 0; y < h; ++y)
		for (int x = 0; x < w; ++x)
			for (int k = 0; k < 3; ++k) {
				const int d = abs(sharp[(size_t(y) * w + x) * 4 + k] - original[(size_t(y) * w + x) * 4 + k]);
				if (std::abs(x - n.x) < n.side * .3f && std::abs(y - n.y) < n.side * .3f) change += d, ++many;
				else if (std::abs(x - n.x) > n.side * .6f || std::abs(y - n.y) > n.side * .6f) outside = std::max(outside, d);
			}
	const float npu = MOD(float (*)(), "npuFsr4FaceMilliseconds")();
	check(n.fade == 0 && change / many > 1, "the face, %.1f %% of the height at %.0f, %.0f: sharpened by %.1f of 255, no look", n.side / 1.6f / h * 100, n.x, n.y, change / many);
	check(outside <= 2, "outside the square by at most %d", outside);
	check(npu < 7, "the NPU works %.1f ms on it: the CNN rests", npu);
	speed = 6;
	number = 0;
	const float from = numbers().answers;
	for (int i = 0; i < 240; ++i) showOne();
	check(numbers().answers - from > 150, "gliding: an answer to %.0f %% of the pictures", (numbers().answers - from) / 2.4f);
	speed = place = placeBefore = 0;
	setSharp(0);
	for (int i = 0; i < 60; ++i) showOne();
	check(shown() == original, "off again: exactly as before");
	setFaces(0);
}

// test.ps1 vistas: the photo look, over the whole picture. The pictures it saves are compared with what the network's own
// maker says they should be.
static void setVistas(int level, int hues = 1) { MOD(void (*)(int, int), "npuFsr4Vistas")(level, hues); }
static long long vistasMade() { static const auto f = MOD(long long (*)(), "npuFsr4VistasMade"); return f(); }
static double apart(const Pixels &a, const Pixels &b, int shift = 0)
{
	double sum = 0;
	size_t many = 0;
	for (int y = 0; y < outH; ++y)
		for (int x = 400; x < outW - 400; ++x)
			for (int k = 0; k < 3; ++k, ++many) sum += abs(a[(size_t(y) * outW + x) * 4 + k] - b[(size_t(y) * outW + x + shift) * 4 + k]);
	return sum / many;
}
static void playVistas(const std::string &name)
{
	printf("%dx%d to %dx%d\n", w, h, outW, outH);
	const auto setScene = [](int level) { MOD(void (*)(int), "npuFsr4SceneColour")(level); };
	speed = place = placeBefore = 0;
	source = picture.Get();
	const auto some = [](int pictures) { while (pictures--) showOne(); };
	const auto rest = [](double seconds = 3) { for (const ULONGLONG from = GetTickCount64(); GetTickCount64() - from < seconds * 1000;) showOne(); };     // the look glides to where it should be by the time
	some(30);
	const Pixels original = shown();
	if (outW == w) check(original == whole, "off: nothing is changed");
	save(name + "off.rgba", original);
	const ULONGLONG asked = GetTickCount64();
	setVistas(2);
	const bool got = until([] { return vistasMade() > 0; }, 40);
	check(got, "the first answer comes after %.1f s", (GetTickCount64() - asked) / 1000.0);
	if (!got) finish();
	rest();
	const Pixels medium = shown();
	save(name + "medium.rgba", medium);
	const long long from = vistasMade();
	rest(4);
	const double rate = (vistasMade() - from) / 4.;
	check(rate > 3 && rate < 4.6, "%.1f answers a second", rate);
	const Pixels later = shown();
	check(apart(medium, later) < .1, "still: it stands still, %.3f of 255", apart(medium, later));
	setVistas(1);
	some(40);
	const double low = apart(shown(), original);
	setVistas(3);
	some(40);
	const double high = apart(shown(), original), middle = apart(medium, original);
	check(low > 1 && middle > low * 1.5 && high > middle * 1.2, "low, medium and high change the picture by %.1f, %.1f and %.1f of 255", low, middle, high);
	setVistas(2, 0);
	some(40);
	save(name + "own_hues.rgba", shown());
	setVistas(2);
	some(40);

	// Gliding, the answers are some pictures late: against the same place when it has stood still for a while.
	const auto late = [&](const char *keep = nullptr) {
		speed = kSpeed;
		number = 0;
		Pixels glided[3];                            // three moments: the answer is fresher in some pictures than in others
		int there[3];
		for (int i = 0; i < 3; ++i) {
			some(i ? 4 + i : 24 + 12);
			glided[i] = shown();
			there[i] = shownPlace();
		}
		speed = 0;
		rest();
		double wrong = 0;
		for (int i = 0; i < 3; ++i) wrong += apart(shown(), glided[i], (there[i] - shownPlace()) * outW / w) / 3;
		if (keep) {
			save(name + keep + "_glided.rgba", glided[2]);
			save(name + keep + "_still.rgba", shown());
			printf("       %s: the picture is shifted by %d\n", keep, (there[2] - shownPlace()) * outW / w);
		}
		place = placeBefore = 0;
		rest();
		return wrong;
	};
	MOD(void (*)(int), "npuFsr4VistasStays")(1);
	const double stays = late("stays");
	MOD(void (*)(int), "npuFsr4VistasStays")(0);
	some(20);
	const double alone = late("alone");
	printf("       not moved with the picture: %.2f of %.1f wrong\n", stays, middle);
	// Standing still in two places, the network itself does not answer quite the same: less than that cannot be asked for.
	place = placeBefore = 96;
	rest();
	const Pixels aside = shown();
	const int asideAt = shownPlace();
	place = placeBefore = 0;
	rest();
	printf("       standing still 96 pixels aside: %.2f of %.1f apart\n", apart(shown(), aside, (asideAt - shownPlace()) * outW / w), middle);
	const bool onlyGlide = GetEnvironmentVariableA("NPU_FSR4_VISTAS_GLIDE", nullptr, 0) != 0;     // only this, to look at
	check(alone < .2 * middle, "gliding %d pixels per picture: %.2f of %.1f wrong", kSpeed, alone, middle);

	if (!onlyGlide) {
	const auto black = filled(w, h, kFormat, 4, Pixels(whole.size(), 0).data(), false, D3D12_RESOURCE_STATE_COPY_SOURCE);
	source = black.Get();
	some(3);
	int most = 0;
	for (int i = 0; i < 20; ++i) {
		showOne();
		const Pixels p = shown();
		for (size_t k = 0; k < p.size(); ++k) if (k % 4 != 3) most = std::max(most, int(p[k]));
	}
	check(most == 0, "black stays black, at most %d", most);
	source = picture.Get();
	rest(.8);
	const double soon = apart(shown(), medium);
	check(soon < .2 * middle, "another scene: after .8 seconds %.2f of 255 from what it becomes", soon);
	}

	for (const int look : {int(shared::Faces::kClear), int(shared::Faces::kClearSmall)}) {     // the heaviest, and the recommended one
		setFaces(look);
		const float faceFrom = numbers().answers;
		if (!until([&] { return numbers().answers > faceFrom + 20; }, 15)) { check(numbers().have == 0, "no near face in this picture"); break; }
		some(60);
		const long long madeFrom = vistasMade();
		const ULONGLONG photoFrom = GetTickCount64();
		const float looksFrom = numbers().answers;
		some(240);
		const double looks = (numbers().answers - looksFrom) / 2.4, photo = (vistasMade() - madeFrom) * 1000. / double(GetTickCount64() - photoFrom);
		check(looks > 25 && photo > 3, "with %s: a new look for %.0f %% of the pictures, %.1f photo looks a second, %.1f pictures late", kLookNames[look], looks, photo, numbers().age);
		const double both = late();
		MOD(void (*)(int), "npuFsr4VistasStays")(1);
		const double bothStays = late();
		MOD(void (*)(int), "npuFsr4VistasStays")(0);
		setVistas(0);
		some(20);
		const double faceOnly = late();              // the face's look has a little of its own
		setVistas(2);
		some(20);
		check(both - faceOnly < .2 * middle, "  gliding: %.2f of %.1f wrong, %.2f of it the face's; not moved: %.2f", both, middle, faceOnly, bothStays);
	}
	if (onlyGlide) finish();
	some(60);
	save(name + "with_faces.rgba", shown());
	setFaces(0);
	some(60);

	setScene(3);
	some(200);
	save(name + "scene_medium.rgba", shown());
	// What each costs on the card, from the log's line about the last scaler every ten seconds; test.ps1 shows them in this order.
	const int span = int(10500 / milliseconds);
	some(span);
	setVistas(0);
	some(span);
	save(name + "scene.rgba", shown());
	setScene(0);
	setVistas(2);
	some(span);
	setVistas(0);
	some(span);
	setScene(0);
	some(30);
	check(shown() == original, "off again: exactly as before");
}

// test.ps1 vistas -Only 3: no checks, only the same face as the game made it, with the CNN and livelier eyes as recommended,
// with the photo look, and with both, saved to look at.
static void showVistas()
{
	const auto one = [](const char *name, bool cnn, bool photoLook) {
		setFaces(cnn ? int(shared::Faces::kClearSmall) : 0);
		setEyes(cnn);
		setVistas(photoLook ? 2 : 0);
		const float from = numbers().answers;
		const long long made = vistasMade();
		const bool good = until([&] { return (!cnn || numbers().answers > from + 20) && (!photoLook || vistasMade() > made + 10); }, 30);
		for (int i = 0; i < 60; ++i) showOne();
		check(good, "%s", name);
		save(std::string("show_") + name + ".rgba", shown());
	};
	speed = place = placeBefore = 0;
	source = picture.Get();
	one("game", false, false);
	one("cnn", true, false);
	one("vistas", false, true);
	one("both", true, true);
	const Numbers n = numbers();
	const float scale = float(outW) / w;
	printf("size %d %d face %.0f %.0f %.0f\n", outW, outH, n.x * scale, n.y * scale, n.side * scale);
}

static void playBetween()
{
	static const auto between = MOD(void (*)(), "npuFsr4Between");
	setFaces(0);
	source = picture.Get();
	speed = place = placeBefore = 0;
	for (int i = 0; i < 30; ++i) showOne();
	const Pixels plain = shown();
	setFaces(shared::Faces::kClearSmall);
	setEveryOther(1);
	const float first = numbers().answers;
	check(until([&] { return numbers().answers > first; }, 30), "the first answer comes");
	for (int i = 0; i < 60; ++i) showOne();
	const Pixels still = shown();
	Numbers n = numbers();
	const float scale = float(outW) / w;
	const int left = std::max(int(300 * scale), int((n.x - n.side / 2) * scale)), right = std::min(outW - int(300 * scale), int((n.x + n.side / 2) * scale)), top = std::max(0, int((n.y - n.side / 2) * scale)), bottom = std::min(outH, int((n.y + n.side / 2) * scale));
	burden = 40;
	double wrong[2][2]{}, layer = 0;                 // [told][in between, the game's own]
	for (const bool told : {false, true}) {
		place = 0;
		int many = 0;
		for (int k = 0; k < 24 * 14; ++k) {
			for (const ULONGLONG until = GetTickCount64() + 12; GetTickCount64() < until;) YieldProcessor();
			const int step = kSpeed * (k / 24 % 2 ? -1 : 1);
			const bool look = k > 60 && k % 12 == 7 && k % 24 > 5;
			const auto measure = [&](int which, int at) {
				const Pixels p = shown();
				const int shift = int(std::lround(at * scale));
				double sum = 0, own = 0;
				size_t count = 0;
				for (int y = top; y < bottom; ++y)
					for (int x = left; x < right; ++x)
						for (int c = 0; c < 3; ++c) {
							const size_t q = (size_t(y) * outW + x) * 4 + c;
							const int a = still[q] - plain[q];
							if (abs(a) < 3) continue;
							own += abs(a), sum += abs(p[q + shift * 4] - still[q]), ++count;
						}
				wrong[told][which] += sum / count;
				layer = own / count;
			};
			show(place + step / 2, true, step);
			if (told) between();
			HR(chain->Present(0, 0));
			if (look) measure(0, place + step / 2);
			place += step;
			show(place, false, step);
			HR(chain->Present(0, 0));
			if (look) measure(1, place), ++many;
		}
		for (double &v : wrong[told]) v /= many;
	}
	burden = 0;
	printf("       gliding %d pixels a picture, the look is %.2f of 255: wrong in between %.2f and in the game's own %.2f as before, %.2f and %.2f now\n", kSpeed, layer, wrong[0][0], wrong[0][1], wrong[1][0], wrong[1][1]);
	// before, the square was cut out of the picture in between: right there, half a step off in the game's own
	check(wrong[1][0] < wrong[0][0] * 1.06 && wrong[1][1] < wrong[0][1] * .85, "the look is nearer its place in the game's own pictures, and as near in between");
	const Numbers after = numbers();
	check(after.fade > .9f && after.answers > n.answers + 100, "answers go on coming (%.0f), the last %.0f pictures late", after.answers - n.answers, after.age);
}

int main(int count, char **arguments)
{
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	if (count != 7) { printf("start it with test.ps1\n"); return 100; }
	giveWayToTheGame();
	w = atoi(arguments[2]);
	h = atoi(arguments[3]);
	milliseconds = atof(arguments[4]);
	results = arguments[5];
	whole.resize(size_t(w) * h * 4);
	FILE *f = nullptr;
	if (fopen_s(&f, arguments[1], "rb") || fread(whole.data(), 1, whole.size(), f) != whole.size()) { check(false, "cannot read %s", arguments[1]); finish(); }
	fclose(f);
	writeSettings(atoi(arguments[6]));
	mod = LoadLibraryW(L"libxess.dll");
	if (!mod) { check(false, "libxess.dll cannot be loaded"); finish(); }
	Sleep(300);
	WNDCLASSW type{};
	type.lpfnWndProc = DefWindowProcW;
	type.hInstance = GetModuleHandleW(nullptr);
	type.lpszClassName = L"faces_test";
	RegisterClassW(&type);
	hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"faces_test", L"faces_test", WS_POPUP, 0, 0, w, h, nullptr, nullptr, type.hInstance, nullptr);
	HR(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
	const D3D12_COMMAND_QUEUE_DESC q{};
	HR(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)));
	HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
	event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	for (auto &a : allocators) HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)));
	HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[0].Get(), nullptr, IID_PPV_ARGS(&list)));
	list->Close();
	const UINT64 bytes = std::max(UINT64(rowBytes(std::max(w, 4096) * 4)) * std::max(h, 2304), UINT64(rowBytes(kInputW * 8)) * kInputH);
	upload = makeBuffer(device.Get(), D3D12_HEAP_TYPE_UPLOAD, bytes);
	readback = makeBuffer(device.Get(), D3D12_HEAP_TYPE_READBACK, bytes);
	realPicture = MOD(ID3D12Resource *(*)(unsigned), "npuFsr4RealPicture");
	using DirectX::PackedVector::XMConvertFloatToHalf;
	constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	picture = filled(w, h, kFormat, 4, whole.data(), false, D3D12_RESOURCE_STATE_COPY_SOURCE);
	grey = filled(w, h, kFormat, 4, Pixels(whole.size(), 90).data(), false, D3D12_RESOURCE_STATE_COPY_SOURCE);
	const uint16_t half[4] = {XMConvertFloatToHalf(.3f), XMConvertFloatToHalf(.3f), XMConvertFloatToHalf(.3f), XMConvertFloatToHalf(1)};
	colour = filled(kInputW, kInputH, DXGI_FORMAT_R16G16B16A16_FLOAT, 8, half, true, kRead);
	for (int i = 0; i < 3; ++i) {
		const uint16_t to[2] = {XMConvertFloatToHalf(float(kSpeed * (1 - i)) / w), 0};     // where it was in the last picture
		motion[i] = filled(kInputW, kInputH, DXGI_FORMAT_R16G16_FLOAT, 4, to, true, kRead);
	}
	const float away = .01f;
	depth = filled(kInputW, kInputH, DXGI_FORMAT_R32_TYPELESS, 4, &away, true, kRead);
	output = makeTexture(device.Get(), 2560, 1440, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	for (int i = 0; i < 2; ++i) heavy[i] = makeTexture(device.Get(), 2048, 1024, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, i ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_COPY_DEST);
	source = picture.Get();

	if (XESS(xessD3D12CreateContext)(device.Get(), &context)) { check(false, "xessD3D12CreateContext"); finish(); }
	xess_d3d12_init_params_t p{};
	p.outputResolution = {2560, 1440};
	p.qualitySetting = XESS_QUALITY_SETTING_BALANCED;
	p.initFlags = XESS_INIT_FLAG_INVERTED_DEPTH | XESS_INIT_FLAG_USE_NDC_VELOCITY;
	if (XESS(xessD3D12Init)(context, &p)) { check(false, "xessD3D12Init"); finish(); }
	XESS(xessSetVelocityScale)(context, 2, -2);

	makeChain();
	check(until([&] { return state() == 2; }, 60), "FSR 4 runs");
	if (GetEnvironmentVariableA("NPU_FSR4_VISTAS_SHOW", nullptr, 0)) showVistas();
	else if (GetEnvironmentVariableA("NPU_FSR4_VISTAS", nullptr, 0)) playVistas(realPicture(0) ? "vistas_scaled_" : "vistas_");
	else if (GetEnvironmentVariableA("NPU_FSR4_BETWEEN", nullptr, 0)) playBetween();
	else if (GetEnvironmentVariableA("NPU_FSR4_FAR", nullptr, 0)) playFar();
	else play(realPicture(0) ? "scaled_" : "");
	check(state() == 2 && device->GetDeviceRemovedReason() == S_OK, "FSR 4 still runs, the graphics card is well");
	finish();
}
