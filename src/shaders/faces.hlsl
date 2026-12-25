// The graphics card's part of the faces, see faces.cpp.
#include "faces_constants.hlsli"
cbuffer Job : register(b0) { uint slot; };                // where the job to write or read has its place
Texture2D<float4> picture : register(t0);
Texture2D<float4> motion : register(t1);                 // to the same place in the last picture, and the depth (bigger is nearer)
Texture2DArray<float2> before : register(t2);
ByteAddressBuffer answers : register(t3), sharpAnswers : register(t4);
RWTexture2DArray<float2> places : register(u0);          // for each job: from here to the same place in the job's picture
RWTexture2DArray<float4> crops : register(u1), looks : register(u2);
RWTexture2DArray<float4> sharps : register(u5);          // twice as fine
RWByteAddressBuffer inputs : register(u3), arrived : register(u4);
SamplerState linearClamp : register(s0);
static const float kNowhere = 9;

// Follows every place one picture back, so that an answer that comes some pictures late is put where the face is now.
[numthreads(8, 8, 1)]
void move(uint2 id : SV_DispatchThreadID)
{
	const uint2 first = uint2(region.xy * placeSize), p = first + id;
	if (any(float2(p) >= region.zw * placeSize)) return;
	uint2 size;
	motion.GetDimensions(size.x, size.y);
	const float2 here = (p + .5) / placeSize, step = part * motion.Load(int3(here * size, 0)).xy, there = here + step;
	const bool known = all(there > regionBefore.xy) && all(there < regionBefore.zw);
	for (uint k = 0; k < 8; ++k) {
		if (!jobs[k / 4][k % 4]) continue;
		const float2 rest = known ? before.SampleLevel(linearClamp, float3(there, k), 0) : kNowhere;
		places[uint3(p, k)] = fresh[k / 4][k % 4] ? 0 : any(abs(rest) > 2) ? kNowhere : step + rest;
	}
}

void store(uint address, float3 c[4])                    // four pixels as twelve bytes
{
	uint b[12];
	for (uint i = 0; i < 12; ++i) b[i] = uint(saturate(c[i / 3][i % 3]) * 255 + .5);
	inputs.Store3(address, uint3(b[0] | b[1] << 8 | b[2] << 16 | b[3] << 24, b[4] | b[5] << 8 | b[6] << 16 | b[7] << 24, b[8] | b[9] << 8 | b[10] << 16 | b[11] << 24));
}
float3 mean(float2 corner, float2 size, uint n)
{
	float3 sum = 0;
	for (uint y = 0; y < n; ++y)
		for (uint x = 0; x < n; ++x) sum += saturate(picture.SampleLevel(linearClamp, corner + (float2(x, y) + .5) / n * size, 0).rgb);
	return sum / (n * n);
}

// How much of the face's own distance there is around a place: 1 on the head, 0 on what is behind or in front of it. A
// face is about 24 cm high, which tells roughly how far away it is, and the game's depth how much farther something else is.
float headAt(float2 corner, float2 size, float4 box, float face, uint2 pixels)
{
	if (face <= 0) return 1;                             // not known
	float sum = 0;
	const float metres = .41 * box.w;                    // the square is 1.6 faces high
	for (uint k = 0; k < 4; ++k) {
		const float there = motion.Load(int3((corner + (float2(k & 1, k >> 1) + .5) / 2 * size) * pixels, 0)).z;
		sum += 1 - smoothstep(.15, .35, abs(face / max(there, 1e-6) - 1) * metres);
	}
	return sum / 4;
}

static const uint kFindWidth = 640, kInputStep = 896 << 10, kFindOffset = 128 << 10, kAnswerStep = 256 << 10;     // as in shared.h
groupshared float sFaceDepth[25];
groupshared float sFaceMean;

[numthreads(8, 8, 1)]                                    // the square around the face
void crop(uint2 id : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex)
{
	const float4 box = boxes[slot];
	uint2 pixels;
	motion.GetDimensions(pixels.x, pixels.y);
	if (groupIndex < 25u) {
		const int i = int(groupIndex);
		sFaceDepth[groupIndex] = motion.Load(int3((box.xy + (float2(.5, .5) + .03 * (int2(i % 5, i / 5) - 2)) / box.zw) * pixels, 0)).z;
	}
	GroupMemoryBarrierWithGroupSync();
	if (groupIndex == 0u) {
		float sum = 0;
		[unroll] for (uint i = 0u; i < 25u; ++i) sum += sFaceDepth[i];
		sFaceMean = sum / 25.0;
	}
	GroupMemoryBarrierWithGroupSync();
	const float face = sFaceMean;
	const float2 size = 1 / box.zw / kSize;
	float3 c[4];
	for (uint i = 0; i < 4; ++i) {
		const uint2 p = uint2(id.x * 4 + i, id.y);
		c[i] = mean(box.xy + p * size, size, 3);
		crops[uint3(p, slot)] = float4(c[i], headAt(box.xy + p * size, size, box, face, pixels));
	}
	store(slot * kInputStep + (id.y * kSize + id.x * 4) * 3, c);
}
[numthreads(8, 8, 1)]                                    // the whole picture, made small
void find(uint2 id : SV_DispatchThreadID)
{
	float3 c[4];
	for (uint i = 0; i < 4; ++i) c[i] = id.y < findRows ? mean(uint2(id.x * 4 + i, id.y) * findScale, findScale, 2).bgr : 0;
	store(slot * kInputStep + kFindOffset + (id.y * kFindWidth + id.x * 4) * 3, c);
}

// Which answers have come? The processor prepares a picture long before the card draws it, so the card looks itself. The
// two newest answers for a face are mixed against flicker.
[numthreads(1, 1, 1)]
void arrive()
{
	uint3 counts = arrived.Load3(kCounts);
	uint have[8], first[3] = {0, 0, 0}, second[3] = {0, 0, 0}, k;     // for each of shared::kNearFaces
	for (k = 0; k < 8; ++k) {
		const uint job = jobs[k / 4][k % 4];
		have[k] = arrived.Load(kHave + k * 4);
		const bool come = job && have[k] != job && answers.Load(k * kAnswerStep + kAnswerStep - 4) == job;
		if (come) {
			const uint age = ages[k / 4][k % 4];
			have[k] = job;
			counts = uint3(counts.x + 1, counts.y + age, age);
			arrived.Store(kHave + k * 4, job);
			const uint from = k * kAnswerStep + kAnswerStep - 64;
			const float4 eyes = asfloat(answers.Load4(from));
			arrived.Store4(kEyes + k * 32, asuint(eyes * findScale.xyxy));
			arrived.Store(kEyes + k * 32 + 16, answers.Load(from + 16));
		}
		arrived.Store(kNew + k * 4, come);
		if (!job || have[k] != job) have[k] = 0;
		const uint face = whose[k / 4][k % 4];
		if (have[k] > first[face]) {
			second[face] = first[face];
			first[face] = have[k];
		}
		else if (have[k] > second[face]) second[face] = have[k];
	}
	for (k = 0; k < 8; ++k) {
		const uint before = second[whose[k / 4][k % 4]];
		arrived.Store(kShare + k * 4, asuint(have[k] && have[k] >= before ? before ? .5 : 1. : 0.));
	}
	arrived.Store3(kCounts, counts);
}

float answerAt(uint address) { return f16tof32(answers.Load(address & ~3u) >> (address & 2) * 8); }
[numthreads(8, 8, 1)]                                    // the network's answer
void look(uint2 p : SV_DispatchThreadID)
{
	if (!arrived.Load(kNew + slot * 4)) return;
	const uint a = slot * kAnswerStep + (p.y * kSize + p.x) * 6;
	looks[uint3(p, slot)] = float4(answerAt(a), answerAt(a + 2), answerAt(a + 4), 1);
}

// What the sharpening network adds. It gives 2x2 pixels for each of the square's, on top of the pixel itself; kept is what
// differs from the square plainly enlarged (bicubic), in the shape of a head as in tools\make_face_models.py.
static const uint kSharpStep = 640 << 10;                // as in shared.h
[numthreads(8, 8, 1)]
void sharpen(uint2 id : SV_DispatchThreadID)
{
	if (!arrived.Load(kNew + slot * 4)) return;
	const uint3 to = uint3(id, slot);
	if (!answers.Load(slot * kAnswerStep + kAnswerStep - 44)) {     // kSharpMade
		sharps[to] = 0;
		return;
	}
	const int2 p = id / 2, side = id % 2;
	static const float kTaps[4] = {-.0234375, .2265625, .8671875, -.0703125};     // for the left and upper ones; the others mirrored
	float3 plain = 0;
	for (int y = 0; y < 4; ++y)
		for (int x = 0; x < 4; ++x)
			plain += kTaps[x] * kTaps[y] * crops[uint3(clamp(p + (int2(x, y) - 2) * (1 - 2 * side), 0, int(kSize) - 1), slot)].rgb;
	float3 add;
	for (uint c = 0; c < 3; ++c) {
		const uint a = slot * kSharpStep + (((c * 4 + side.y * 2 + side.x) * kSize + p.y) * kSize + p.x) * 2;
		add[c] = f16tof32(sharpAnswers.Load(a & ~3u) >> (a & 2) * 8);
	}
	const float2 at = (id + .5) / (2 * kSize);
	const float t = smoothstep(0, 1, (at.y - .34) / .28), power = 4 - 2 * t;
	const float mask = saturate((2.4 - .8 * t) * (1 - pow(abs(at.x - .5) / (.485 - .03 * t), power) - pow(abs(at.y - .48) / .475, power)));
	sharps[to] = float4((crops[uint3(p, slot)].rgb + add - plain) * mask, 1);
}
