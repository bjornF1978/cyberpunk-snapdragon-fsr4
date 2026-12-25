// "No picture delay" with real pictures: a street behind and people in front of it, while the view turns. Both the
// picture as it was (one late) and as it is now are compared with how the scene really looks now; the part of the street
// that the people hid a picture ago is measured apart. The last pictures are saved.
// Run with: test.ps1 delay -Scene folder
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include <cmath>
#include <algorithm>
#define OWN_SCENE
constexpr int kW = 2560, kH = 1440;
static std::vector<float> back, front;                                   // linear light; front has a fourth number, 1 where someone stands
static float turn = 0;                                                   // points of 2560 the street moves in each picture
static float frontPart = .45f;                                           // the people go along with the view a bit, so they move less
static float linear(uint8_t c) { const float v = c / 255.f; return v <= .04045f ? v / 12.92f : powf((v + .055f) / 1.055f, 2.4f); }
static const float *at(const std::vector<float> &p, int n, int x, int y) { return &p[(size_t(std::clamp(y, 0, kH - 1)) * kW + std::clamp(x, 0, kW - 1)) * n]; }
static void sample(const std::vector<float> &p, int n, float x, float y, float *to)
{
	x -= .5f; y -= .5f;
	const int ix = int(floorf(x)), iy = int(floorf(y));
	const float fx = x - ix, fy = y - iy;
	const float *a = at(p, n, ix, iy), *b = at(p, n, ix + 1, iy), *c = at(p, n, ix, iy + 1), *d = at(p, n, ix + 1, iy + 1);
	for (int k = 0; k < n; ++k) to[k] = (a[k] * (1 - fx) + b[k] * fx) * (1 - fy) + (c[k] * (1 - fx) + d[k] * fx) * fy;
}
static float place(int n) { return turn * (n - 12); }
static bool inFront(float u, float v, int n) { float f[4]; sample(front, 4, u * kW + place(n) * frontPart, v * kH, f); return f[3] > .5f; }
static void colourAt(float u, float v, int n, float *rgb)
{
	float f[4];
	sample(front, 4, u * kW + place(n) * frontPart, v * kH, f);
	if (f[3] > .5f) std::copy(f, f + 3, rgb);
	else sample(back, 3, u * kW + place(n), v * kH, rgb);
}
static void movedAt(float u, float v, int n, float *to) { to[0] = turn * (inFront(u, v, n) ? frontPart : 1) / kW; to[1] = 0; }
static float depthAt(float u, float v, int n) { return inFront(u, v, n) ? .02f : .002f; }
#include "upscaler_test.cpp"

static bool load(const std::string &name, int n, std::vector<float> &to)
{
	FILE *f = nullptr;
	if (fopen_s(&f, name.c_str(), "rb") || !f) return false;
	std::vector<uint8_t> bytes(size_t(kW) * kH * 4);
	const bool whole = fread(bytes.data(), 1, bytes.size(), f) == bytes.size();
	fclose(f);
	to.resize(size_t(kW) * kH * n);
	for (size_t i = 0; i < size_t(kW) * kH; ++i)
		for (int k = 0; k < n; ++k) to[i * n + k] = k == 3 ? bytes[i * 4 + 3] / 255.f : linear(bytes[i * 4 + k]);
	return whole;
}
static float shownAs(float v) { v = std::clamp(v, 0.f, 1.f); return v <= .0031308f ? v * 12.92f : 1.055f * powf(v, 1 / 2.4f) - .055f; }     // compared as the eye sees it
struct Likeness { double all, uncovered; };
static Likeness against(const std::vector<uint16_t> &p, const std::vector<float> &truth, const std::vector<uint8_t> &open)
{
	double sum[2]{}, count[2]{};
	for (int y = 0; y < kH; ++y)
		for (int x = 80; x < kW - 80; ++x) {
			const size_t i = size_t(y) * kW + x;
			double e = 0;
			for (int c = 0; c < 3; ++c) e += pow(shownAs(XMConvertHalfToFloat(p[i * 4 + c])) - truth[i * 3 + c], 2) / 3;
			sum[0] += e; ++count[0];
			if (open[i]) { sum[1] += e; ++count[1]; }
		}
	const auto db = [](double s, double n) { return n && s ? -10 * log10(s / n) : 99.; };
	return {db(sum[0], count[0]), db(sum[1], count[1])};
}
static void truthAt(int n, std::vector<float> &t, std::vector<uint8_t> *open)
{
	t.resize(size_t(kW) * kH * 3);
	if (open) open->assign(size_t(kW) * kH, 0);
	for (int y = 0; y < kH; ++y)
		for (int x = 0; x < kW; ++x) {
			const float u = (x + .5f) / kW, v = (y + .5f) / kH;
			float c[3];
			colourAt(u, v, n, c);
			for (int k = 0; k < 3; ++k) t[(size_t(y) * kW + x) * 3 + k] = shownAs(c[k]);
			if (open && !inFront(u, v, n) && inFront(u + turn / kW, v, n - 1)) (*open)[size_t(y) * kW + x] = 1;
		}
}

int main(int count, char **arguments)
{
	giveWayToTheGame();
	writeSettings(0);
	const std::string folder = std::string(count > 1 ? arguments[1] : ".") + "\\";
	if (!load(folder + "back.rgba", 3, back) || !load(folder + "front.rgba", 4, front)) { check(false, "back.rgba and front.rgba, 2560x1440, in %s", folder.c_str()); finish(); }
	mod = LoadLibraryW(L"libxess.dll");
	const auto noDelay = reinterpret_cast<void (*)(int)>(GetProcAddress(mod, "npuFsr4NoDelay"));
	ComPtr<IDXGIFactory6> factory;
	ComPtr<IDXGIAdapter1> adapter;
	HR(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
	HR(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)));
	HR(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
	const D3D12_COMMAND_QUEUE_DESC q{};
	HR(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)));
	HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
	event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	for (auto &ring : allocators)
		for (auto &a : ring) HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)));
	for (int i = 0; i < 3; ++i) {
		HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[0][i].Get(), nullptr, IID_PPV_ARGS(&lists[i])));
		lists[i]->Close();
	}
	if (XESS(xessD3D12CreateContext)(device.Get(), &context)) { check(false, "xessD3D12CreateContext"); finish(); }
	const int which = count > 2 ? atoi(arguments[2]) : -1;
	const Mode m = {1280, 720, kW, kH, XESS_QUALITY_SETTING_BALANCED, 0};
	static constexpr float turns[] = {0, 3.3f, 14.6f, 41.7f};
	for (int k = 0; k < 4; ++k) {
		if (which >= 0 && which != k) continue;
		turn = turns[k];
		setMode(m);
		if (!waitUntilReady()) { check(false, "FSR 4 does not get ready"); finish(); }
		noDelay(0);
		const Result late = play();
		noDelay(1);
		const Result now = play(0);
		noDelay(0);
		std::vector<float> truth, before;
		std::vector<uint8_t> open;
		truthAt(kPictures - 1, truth, &open);
		truthAt(kPictures - 2, before, nullptr);
		const Likeness own = against(late.pixels, before, open), felt = against(late.pixels, truth, open), moved = against(now.pixels, truth, open);
		check(moved.all >= felt.all - .1, "the view turns %.1f points a picture: as before %.1f dB from the scene now (%.1f from its own, a picture ago); no delay %.1f dB (what the people hid: %.1f, before %.1f)",
			turn, felt.all, own.all, moved.all, moved.uncovered, felt.uncovered);
		for (const auto &[name, r] : {std::pair{"late", &late}, {"now", &now}}) {
			FILE *f = nullptr;
			if (!fopen_s(&f, (folder + name + std::to_string(k) + ".half").c_str(), "wb")) { fwrite(r->pixels.data(), 2, r->pixels.size(), f); fclose(f); }
		}
		FILE *f = nullptr;
		if (!fopen_s(&f, (folder + "truth" + std::to_string(k) + ".float").c_str(), "wb")) { fwrite(truth.data(), 4, truth.size(), f); fclose(f); }
	}
	if (which < 0 || which == 9) {                       // what it costs: turn and turn about, as the card changes its speed by itself
		if (which == 9) { turn = turns[2]; setMode(m); waitUntilReady(); }
		std::vector<double> costs[2];
		for (int round = 0; round < 24; ++round) {
			noDelay(round & 1);
			for (int i = 0; i < 70; ++i) draw(i % kPictures);
			waitFor(shown);
			Sleep(30);
			costs[round & 1].push_back(cardMs());
		}
		for (auto &c : costs) std::sort(c.begin(), c.end());
		printf("       FSR 4 on the card, middle of 12 rounds: as before %.2f ms (%.2f to %.2f), no delay %.2f ms (%.2f to %.2f)\n",
			costs[0][6], costs[0][2], costs[0][9], costs[1][6], costs[1][2], costs[1][9]);
	}
	finish();
}
