#include "scene_colour.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <vector>

namespace scene {

static float lightOf(const float *c) { return .299f * c[0] + .587f * c[1] + .114f * c[2]; }
static void unpack(uint32_t cell, float *c)
{
	for (int i = 0; i < 3; ++i) c[i] = float(cell >> (10 * i) & 1023) / 1023;
}

// Films have black bars above and below, which say nothing about the scene. A row belongs to one when more than half of
// it is black, since there may be subtitles in it.
static void withoutBars(const uint32_t *cells, unsigned &first, unsigned &end)
{
	const auto black = [&](unsigned y) {
		unsigned count = 0;
		for (unsigned x = 0; x < kAcross; ++x) {
			float c[3];
			unpack(cells[y * kAcross + x], c);
			count += lightOf(c) < .004f;
		}
		return count > kAcross / 2;
	};
	for (first = 0, end = kDown; first < kDown && black(first);) ++first;
	while (end > first && black(end - 1)) --end;
	if (end - first < kDown / 2) first = 0, end = kDown;     // the scene itself is black
}

// How light each cell is, and which cells to leave out: those where the finished picture is far lighter or darker than the
// game's own brightness says it should be. The game turns its brightness into the picture's in the same way everywhere
// (its tone mapping), so that way is learnt from the cells themselves, as the middle of the picture's lightness for each
// step of the game's brightness; menus, the map and text are drawn on top later and do not fit it. Then those cells get the
// lightness the scene behind them has. If too many do not fit, the way was not learnt well, and nothing is left out.
static unsigned leftOut = 0;
static void lightness(const uint32_t *cells, const float *real, float *light, bool *menu)
{
	for (unsigned i = 0; i < kCells; ++i) {
		float c[3];
		unpack(cells[i], c);
		light[i] = lightOf(c);
		menu[i] = false;
	}
	leftOut = 0;
	if (!real) return;
	constexpr int kSteps = 24;
	constexpr float kDark = 1e-4f;
	float rawLow = 1e30f, rawHigh = 0.f;
	for (unsigned i = 0; i < kCells; ++i)
		if (real[i] > kDark) rawLow = std::min(rawLow, real[i]), rawHigh = std::max(rawHigh, real[i]);
	if (!(rawHigh > 2.f * rawLow)) return;                       // too little to learn from (high > low + 1 in log2)
	const float low = std::log2(rawLow), invSpan = kSteps / (std::log2(rawHigh) - low);
	static float logReal[kCells];
	static std::vector<float> in[kSteps];
	for (int s = 0; s < kSteps; ++s) in[s].clear();
	for (unsigned i = 0; i < kCells; ++i) {
		if (real[i] > kDark) {
			const float lr = std::log2(real[i]);
			logReal[i] = lr;
			const float at = std::clamp((lr - low) * invSpan - .5f, 0.f, kSteps - 1.f);
			in[int(at + .5f)].push_back(light[i]);
		}
		else logReal[i] = low;
	}
	float curve[kSteps], weight[kSteps];
	int known = 0;
	for (int s = 0; s < kSteps; ++s) {
		weight[s] = float(in[s].size());
		if (in[s].size() < 6) {
			weight[s] = 0;
			continue;
		}
		auto middle = in[s].begin() + in[s].size() / 2;
		std::nth_element(in[s].begin(), middle, in[s].end());
		curve[s] = *middle;
		++known;
	}
	if (known < 4) return;
	for (int s = 0; s < kSteps; ++s) {                           // steps with too few cells: between their neighbours
		if (weight[s]) continue;
		int below = s - 1, above = s + 1;
		while (below >= 0 && !weight[below]) --below;
		while (above < kSteps && !weight[above]) ++above;
		curve[s] = below < 0 ? curve[above] : above >= kSteps ? curve[below] : curve[below] + (curve[above] - curve[below]) * float(s - below) / float(above - below);
	}
	float pooled[kSteps], pooledWeight[kSteps];                    // lighter with more brightness, never darker
	int first[kSteps], blocks = 0;
	for (int s = 0; s < kSteps; ++s) {
		pooled[blocks] = curve[s];
		pooledWeight[blocks] = std::max(weight[s], .1f);
		first[blocks++] = s;
		while (blocks > 1 && pooled[blocks - 2] > pooled[blocks - 1]) {
			const float w = pooledWeight[blocks - 2] + pooledWeight[blocks - 1];
			pooled[blocks - 2] = (pooled[blocks - 2] * pooledWeight[blocks - 2] + pooled[blocks - 1] * pooledWeight[blocks - 1]) / w;
			pooledWeight[blocks - 2] = w;
			--blocks;
		}
	}
	for (int b = 0; b < blocks; ++b)
		for (int s = first[b]; s < (b + 1 < blocks ? first[b + 1] : kSteps); ++s) curve[s] = pooled[b];
	float expected[kCells];
	unsigned odd = 0;
	for (unsigned i = 0; i < kCells; ++i) {
		const float at = std::clamp((logReal[i] - low) * invSpan - .5f, 0.f, kSteps - 1.f);
		const int s = std::min(int(at), kSteps - 2);
		expected[i] = curve[s] + (curve[s + 1] - curve[s]) * (at - float(s));
		const float off = light[i] - expected[i];
		menu[i] = off > std::max(.08f, .5f * expected[i]) || off < -std::max(.06f, .45f * expected[i]);
		odd += menu[i];
	}
	if (odd > kCells / 4) {
		for (unsigned i = 0; i < kCells; ++i) menu[i] = false;
		return;
	}
	for (unsigned i = 0; i < kCells; ++i)
		if (menu[i]) light[i] = expected[i];
	leftOut = odd;
}
unsigned menuCells() { return leftOut; }

// For each point of the grid, the cells around it, a quarter of the picture across: the same measures as for the whole,
// a little smoothed, and never less than those.
static void local(const float *light, const float *logLit, Look &look)
{
	static float part[kCells];
	constexpr int kAround[2] = {12, 7};
	float black[kGrid], pivot[kGrid];
	for (unsigned j = 0; j < kGridDown; ++j)
		for (unsigned i = 0; i < kGridAcross; ++i) {
			const int x = int(i * kAcross / kGridAcross + kAcross / kGridAcross / 2), y = int(j * kDown / kGridDown + kDown / kGridDown / 2);
			unsigned count = 0;
			double logs = 0;
			for (int v = std::max(0, y - kAround[1]); v < std::min(int(kDown), y + kAround[1]); ++v)
				for (int u = std::max(0, x - kAround[0]); u < std::min(int(kAcross), x + kAround[0]); ++u) {
					const unsigned idx = unsigned(v) * kAcross + unsigned(u);
					part[count++] = light[idx];
					logs += logLit[idx];
				}
			float *darkest = part + count / 50;
			std::nth_element(part, darkest, part + count);
			black[j * kGridAcross + i] = std::min(.08f, .8f * *darkest);
			pivot[j * kGridAcross + i] = std::clamp(1.5f * float(std::exp2(logs / count)), .15f, .5f);
		}
	const auto smooth = [](float *g) {               // 1 2 1 across and down
		float t[kGrid];
		for (unsigned pass = 0; pass < 2; ++pass) {
			for (unsigned j = 0; j < kGridDown; ++j)
				for (unsigned i = 0; i < kGridAcross; ++i) {
					const auto at = [&](int a, int b) {
						a = std::clamp(a, 0, int(kGridAcross) - 1), b = std::clamp(b, 0, int(kGridDown) - 1);
						return g[b * kGridAcross + a];
					};
					t[j * kGridAcross + i] = pass ? .25f * at(i, j - 1) + .5f * at(i, j) + .25f * at(i, j + 1) : .25f * at(i - 1,
						j) + .5f * at(i, j) + .25f * at(i + 1, j);
				}
			std::copy(t, t + kGrid, g);
		}
	};
	smooth(black);
	smooth(pivot);
	for (unsigned k = 0; k < kGrid; ++k) {
		look.localBlack[k] = std::max(black[k], look.black);
		look.localPivot[k] = std::max(pivot[k], look.pivot);
	}
}

Look analyse(const uint32_t *cells, const float *real, bool needLocal)
{
	unsigned first, end;
	withoutBars(cells, first, end);
	static float light[kCells], lit[kCells], logLit[kCells];
	static bool menu[kCells];
	lightness(cells, real, lit, menu);
	for (unsigned i = 0; i < kCells; ++i) logLit[i] = std::log2(lit[i] + .004f);
	unsigned count = 0, plain = 0, seen = 0;
	double logs = 0, sum[3]{}, saturations = 0;
	for (unsigned i = first * kAcross; i < end * kAcross; ++i) {
		float c[3];
		unpack(cells[i], c);
		const float y = lit[i], most = std::max({c[0], c[1], c[2]}), least = std::min({c[0], c[1], c[2]});
		const float saturation = (most - least) / std::max(most, .001f);
		light[count++] = y;
		logs += logLit[i];
		if (menu[i]) continue;                                    // its colours are the menu's, not the scene's
		if (y > .1f) saturations += saturation, ++seen;
		if (y > .08f && y < .9f && saturation < .5f) {         // ordinary things: not neon, not black, not blinding
			for (int k = 0; k < 3; ++k) sum[k] += c[k];
			++plain;
		}
	}
	Look look;
	const float middle = float(std::exp2(logs / count));       // how light the scene feels
	look.pivot = std::clamp(1.5f * middle, .15f, .5f);
	float *darkest = light + count / 200;
	std::nth_element(light, darkest, light + count);
	look.black = std::min(.08f, .8f * *darkest);
	if (plain > count / 20) {                                  // up to half the tint goes in light scenes; nights keep theirs
		const float amount = .5f * std::clamp((middle - .12f) / .2f, 0.f, 1.f);
		const double grey = (sum[0] + sum[1] + sum[2]) / 3;
		for (int k = 0; k < 3; ++k) look.white[k] = std::clamp(1 + amount * (float(grey / std::max(sum[k], .001 * plain)) - 1), .8f, 1.2f);
	}
	const float saturation = seen ? float(saturations / seen) : .3f;
	look.vibrance = .4f * std::clamp((.35f - saturation) / .25f, 0.f, 1.f);
	if (needLocal) local(lit, logLit, look);
	else {
		std::fill_n(look.localBlack, kGrid, look.black);
		std::fill_n(look.localPivot, kGrid, look.pivot);
	}
	return look;
}

using Clock = std::chrono::steady_clock;
static Look wanted, shown;
static Clock::time_point hurryUntil, last;

// A picture that differs much from the one measured before is believed only when the next one agrees with it. Another
// scene stays; a single odd picture from the game (a flash, a black one) is dropped, since following it quickly would
// carry it over the whole screen for half a second. If the pictures keep changing, the third is taken all the same.
void measured(const uint32_t *cells, const float *real, bool needLocal)
{
	static float before[kCells], held[kCells], now[kCells];
	static bool holding = false;
	static int waited = 0;
	float fromBefore = 0, fromHeld = 0;
	for (unsigned i = 0; i < kCells; ++i) {
		float c[3];
		unpack(cells[i], c);
		now[i] = lightOf(c);
		fromBefore += std::abs(now[i] - before[i]);
		fromHeld += std::abs(now[i] - held[i]);
	}
	const bool jump = fromBefore / kCells > .08f, again = holding && fromHeld / kCells <= .08f;
	if (jump && !again && waited < 2) {
		std::copy_n(now, kCells, held);
		holding = true;
		++waited;
		return;
	}
	holding = false;
	waited = 0;
	if (jump) hurryUntil = Clock::now() + std::chrono::milliseconds(600);     // another scene
	std::copy_n(now, kCells, before);
	wanted = analyse(cells, real, needLocal);
}

Look now()
{
	const auto time = Clock::now();
	const float passed = std::min(.1f, std::chrono::duration<float>(time - last).count());
	last = time;
	const float part = 1 - std::exp(-passed / (time < hurryUntil ? .12f : .8f));
	const auto glide = [part](float &value, float to) { value += part * (to - value); };
	for (int k = 0; k < 3; ++k) glide(shown.white[k], wanted.white[k]);
	glide(shown.black, wanted.black);
	glide(shown.pivot, wanted.pivot);
	glide(shown.vibrance, wanted.vibrance);
	for (unsigned k = 0; k < kGrid; ++k) {
		glide(shown.localBlack[k], wanted.localBlack[k]);
		glide(shown.localPivot[k], wanted.localPivot[k]);
	}
	return shown;
}

}
