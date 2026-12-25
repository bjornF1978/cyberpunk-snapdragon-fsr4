// WHERE THE PEOPLE ARE, for npu-fsr4's scene colour, which made them darker with the rest.
// The game marks skin in its G-buffer (gbuffer0's alpha, 2 bits, is 3 there and nowhere else); hair and eyes have a mark in
// gbuffer1's alpha, but so have some signs, so it counts only close to skin. Clothes have none: they are guessed, as what
// is close to skin on the screen and just as far away. Made while the game draws its surfaces, so the depth fits.
// Out: half the picture's size, x skin and hair, y the whole person (with the guess).
#define RS "RootConstants(num32BitConstants=8, b0), DescriptorTable(SRV(t0, numDescriptors=4), UAV(u0, numDescriptors=1)), UAV(u1), " \
	"StaticSampler(s0, filter=FILTER_MIN_MAG_LINEAR_MIP_POINT, addressU=TEXTURE_ADDRESS_CLAMP, addressV=TEXTURE_ADDRESS_CLAMP, addressW=TEXTURE_ADDRESS_CLAMP)"
cbuffer Constants : register(b0)
{
	int2 size;         // the G-buffer's
	int2 small;        // an eighth of it
	int2 along;        // blur: the way
	uint count;        // 1: count the skin's points for the log
	uint unused;
};
Texture2D<float4> albedoIn : register(t0);       // gbuffer0
Texture2D<float4> normalsIn : register(t1);      // gbuffer1
Texture2D<float> depthTex : register(t2);
Texture2D<float2> smallIn : register(t3);        // x how much skin, y that times the depth's logarithm
RWTexture2D<float2> outTex : register(u0);
RWByteAddressBuffer counter : register(u1);
SamplerState linearClamp : register(s0);

float logDepth(int2 p) { return -log2(max(depthTex[p], 1e-9)); }
bool skinAt(int2 p) { return albedoIn[p].a > 0.9; }
groupshared uint found;

// 8x8 points to one
[RootSignature(RS)]
[numthreads(8, 8, 1)]
void down(uint2 id : SV_DispatchThreadID)
{
	float n = 0, sum = 0;
	for (int y = 0; y < 8; y += 2) for (int x = 0; x < 8; x += 2) {
		const int2 p = min(int2(id) * 8 + int2(x + (y >> 1 & 1), y), size - 1);
		if (skinAt(p)) { n += 1.0 / 16; sum += logDepth(p) / 16; }
	}
	outTex[id] = float2(n, sum);
	if (count && n > 0) counter.InterlockedAdd(0, uint(n * 64 + 0.5));
}

// out from the skin, about 3.5 of these points (28 of the picture's)
[RootSignature(RS)]
[numthreads(8, 8, 1)]
void blur(uint2 id : SV_DispatchThreadID)
{
	float2 sum = 0;
	float total = 0;
	for (int i = -8; i <= 8; ++i) {
		const float w = exp(-i * i / 24.5);
		const int2 p = int2(id) + along * i;
		total += w;
		if (all(p >= 0) && all(p < small)) sum += w * smallIn[p];
	}
	outTex[id] = sum / total;
}

[RootSignature(RS)]
[numthreads(8, 8, 1)]
void person(uint2 id : SV_DispatchThreadID)
{
	const int2 half_ = (size + 1) / 2;
	if (any(int2(id) >= half_)) return;
	const float2 round = smallIn.SampleLevel(linearClamp, (float2(id) * 2 + 1) / (float2(small) * 8), 0);
	if (round.x < 0.0005) { outTex[id] = 0; return; }     // nobody near here
	const float there = round.y / round.x, beside = saturate(round.x * 9), closeBy = saturate(round.x * 30);
	float skin = 0, body = 0;
	[unroll] for (int k = 0; k < 4; ++k) {
		const int2 p = min(int2(id) * 2 + int2(k & 1, k >> 1), size - 1);
		const float same = saturate(1.6 - abs(logDepth(p) - there) * 13.8);     // within 5 to 8 % of the distance
		const float s = skinAt(p) ? 1 : normalsIn[p].a > 0.2 ? closeBy * same : 0;
		skin += 0.25 * s;
		body += 0.25 * max(s, beside * same);
	}
	outTex[id] = float2(skin, body);
}
