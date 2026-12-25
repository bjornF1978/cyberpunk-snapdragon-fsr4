// The photo look: compares the answer of tools\make_vistas_model.py's network with the picture it saw, and gives how the
// colours were changed as a line of the brightness for each part of the picture (a guided filter). The graphics card lays that
// on the sharp picture (final_scaler.hlsl), so nothing gets softer and an answer some pictures old still fits. Here and not
// on the NPU: its half floats made the statistics wrong, and slow.
#pragma once
#include <arm_neon.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include "../common/shared.h"

class VistasLook {
public:
	// picture: 640x384 of blue, green, red; answer: 160x96 of the same as half floats; to: two pictures of 160x96, red, green,
	// blue and how fast to follow: the slopes and the rest. stops = slope * (log2(light + .02) + 3) + rest.
	void work(const uint8_t *picture, const uint16_t *answer, uint16_t *to)
	{
		shrink(picture);
		float32x4_t least = vdupq_n_f32(0), e = vdupq_n_f32(kLeast);
		for (int i = 0; i < N; i += 4) {
			const uint16x4x3_t a = vld3_u16(answer + i * 3);
			const float32x4_t b = vld1q_f32(x_[0] + i), g = vld1q_f32(x_[1] + i), r = vld1q_f32(x_[2] + i);
			const float32x4_t light = vaddq_f32(log2(vaddq_f32(vfmaq_n_f32(vfmaq_n_f32(vmulq_n_f32(b, .0722f), g, .7152f), r, .2126f), e)), vdupq_n_f32(3));
			vst1q_f32(light_ + i, light);
			vst1q_f32(square_ + i, vmulq_f32(light, light));
			for (int c = 0; c < 3; ++c) {
				const float32x4_t made = vmaxq_f32(vcvt_f32_f16(vreinterpret_f16_u16(a.val[c])), least);
				const float32x4_t stops = vsubq_f32(log2(vaddq_f32(made, e)), log2(vaddq_f32(c == 0 ? b : c == 1 ? g : r, e)));
				vst1q_f32(stops_[c] + i, stops);
				vst1q_f32(both_[c] + i, vmulq_f32(stops, light));
			}
		}
		// How much the picture has changed since the last answer: the more, the faster it is followed. Another scene: at once.
		float apart = 0;
		for (int i = 0; i < N; ++i) apart += std::abs(light_[i] - lightBefore_[i]);
		apart /= N;
		// The card does that, for every picture it shows, as it knows how everything has moved (src\shaders\vistas.hlsl).
		// only from 0 (slowly) to 1 (another scene): how fast that is in time is up to the card. Ordinary walking and turning
		// changes the picture .08 from one answer to the next, seldom over .28; another place is .3 to 1 away.
		// Half as fast still at the answer after, or the last bit of the way to another place would be slow.
		const float follow = follow_ = !any_ ? 1.f : std::max(std::clamp((apart - .3f) / .25f, 0.f, 1.f), follow_ > .3f ? follow_ * .5f : 0.f);
		any_ = true;
		std::memcpy(lightBefore_, light_, sizeof light_);

		mean(light_);
		mean(square_);
		for (int c = 0; c < 3; ++c) {
			mean(stops_[c]);
			mean(both_[c]);
			for (int i = 0; i < N; ++i) {
				const float slope = (both_[c][i] - stops_[c][i] * light_[i]) / (square_[i] - light_[i] * light_[i] + .05f);
				both_[c][i] = slope;
				stops_[c][i] -= slope * light_[i];
			}
			mean(both_[c]);
			mean(stops_[c]);
			for (int i = 0; i < N; ++i) {
				both_[c][i] = std::clamp(both_[c][i], -2.f, 2.f);
				stops_[c][i] = std::clamp(stops_[c][i], -3.f, 3.f);
			}
		}
		for (int part = 0; part < 2; ++part)
			for (int i = 0; i < N; i += 4) {
				uint16x4x4_t out;
				for (int c = 0; c < 3; ++c) out.val[c] = vreinterpret_u16_f16(vcvt_f16_f32(vld1q_f32((part ? stops_ : both_)[2 - c] + i)));
				out.val[3] = vreinterpret_u16_f16(vcvt_f16_f32(vdupq_n_f32(follow)));
				vst4_u16(to + (part * N + i) * 4, out);
			}
	}
	void forget() { any_ = false; }

private:
	static constexpr int W = shared::kVistasWidth, H = shared::kVistasHeight, N = W * H, kStep = shared::kFindWidth / W;
	static constexpr float kLeast = .02f;            // as in the shader
	static_assert(kStep == 4 && shared::kFindHeight / H == 4 && W % 4 == 0);

	static float32x4_t log2(float32x4_t v)           // right to 1/5000
	{
		const int32x4_t bits = vreinterpretq_s32_f32(v);
		const float32x4_t whole = vcvtq_f32_s32(vsubq_s32(vshrq_n_s32(bits, 23), vdupq_n_s32(127)));
		const float32x4_t m = vreinterpretq_f32_s32(vorrq_s32(vandq_s32(bits, vdupq_n_s32(0x7fffff)), vdupq_n_s32(0x3f800000)));     // 1 to 2
		// log2(m) = 2 / ln 2 * artanh((m - 1) / (m + 1))
		const float32x4_t one = vdupq_n_f32(1), t = vdivq_f32(vsubq_f32(m, one), vaddq_f32(m, one)), s = vmulq_f32(t, t);
		const float32x4_t p = vfmaq_f32(vdupq_n_f32(2.8853900f), s, vfmaq_f32(vdupq_n_f32(.9617967f), s, vfmaq_f32(vdupq_n_f32(.5770780f),
			s, vdupq_n_f32(.4121986f))));
		return vfmaq_f32(whole, t, p);
	}
	void shrink(const uint8_t *picture)               // each of ours is the mean of 4 x 4
	{
		static uint16_t row[W * kStep * 3];
		for (int y = 0; y < H; ++y) {
			const uint8_t *p = picture + size_t(y) * kStep * shared::kFindWidth * 3;
			constexpr int bytes = shared::kFindWidth * 3;
			for (int i = 0; i < bytes; i += 16) {
				const uint8x16_t a = vld1q_u8(p + i), b = vld1q_u8(p + bytes + i), c = vld1q_u8(p + 2 * bytes + i), d = vld1q_u8(p + 3 * bytes + i);
				vst1q_u16(row + i, vaddq_u16(vaddl_u8(vget_low_u8(a), vget_low_u8(b)), vaddl_u8(vget_low_u8(c), vget_low_u8(d))));
				vst1q_u16(row + i + 8, vaddq_u16(vaddl_high_u8(a, b), vaddl_high_u8(c, d)));
			}
			for (int x = 0; x < W; ++x)
				for (int c = 0; c < 3; ++c) x_[c][y * W + x] = float(row[x * 12 + c] + row[x * 12 + 3 + c] + row[x * 12 + 6 + c] + row[x * 12 + 9 + c]) * (1.f / (16 * 255));
		}
	}
	void mean(float *v)                              // of the 7 x 7 around each, the edges repeated
	{
		constexpr int R = 3;
		constexpr float part = 1.f / (2 * R + 1);
		static float turned[N];
		for (int y = 0; y < H; ++y) {
			const float *p = v + size_t(y) * W;
			float sum = p[0] * (R + 1);
			for (int x = 1; x <= R; ++x) sum += p[x];
			for (int x = 0; x < W; ++x) {
				turned[y * W + x] = sum * part;
				sum += p[std::min(x + R + 1, W - 1)] - p[std::max(x - R, 0)];
			}
		}
		static float sums[W];
		for (int x = 0; x < W; ++x) sums[x] = turned[x] * (R + 1);
		for (int y = 1; y <= R; ++y)
			for (int x = 0; x < W; ++x) sums[x] += turned[y * W + x];
		for (int y = 0; y < H; ++y) {
			const float *in = turned + size_t(std::min(y + R + 1, H - 1)) * W, *out = turned + size_t(std::max(y - R, 0)) * W;
			for (int x = 0; x < W; ++x) {
				v[y * W + x] = sums[x] * part;
				sums[x] += in[x] - out[x];
			}
		}
	}

	float x_[3][N], light_[N], lightBefore_[N], square_[N], stops_[3][N], both_[3][N];
	float follow_ = 0;
	bool any_ = false;
};
