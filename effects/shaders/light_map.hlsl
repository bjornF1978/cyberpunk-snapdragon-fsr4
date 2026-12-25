// WHERE THE LIGHT MAY BE COARSE. The game puts its light together in one draw over the whole
// picture (RenderLightsIntegrate's second, m_shaderLightIntegrate), and hardware coarse shading works on that too. But a draw
// over the whole picture has no triangle edges to keep sharp, so this map says for every 8x8 tile whether one light for
// 2x2 points would show: how much the material differs inside such a block (the G-buffer of this very picture), times
// how light it is there (the picture before, moved by the motion). In the dark and on even surfaces nothing shows.
// Four of a tile's sixteen blocks are read (all of them for where something ends). Against real pictures: light leaves
// 58-75 % of the shading, 95 % of the coarse points within 2 of 255; strong 46-59 %, within 5.
#define RS "RootConstants(num32BitConstants=10, b0), DescriptorTable(SRV(t0, numDescriptors=7), UAV(u0, numDescriptors=2))," \
	"StaticSampler(s0, filter=FILTER_MIN_MAG_MIP_POINT, addressU=TEXTURE_ADDRESS_CLAMP, addressV=TEXTURE_ADDRESS_CLAMP)," \
	"StaticSampler(s1, filter=FILTER_MIN_MAG_LINEAR_MIP_POINT, addressU=TEXTURE_ADDRESS_CLAMP, addressV=TEXTURE_ADDRESS_CLAMP)"
cbuffer Constants : register(b0)
{
	float2 size;       // the picture's
	float2 tiles;      // an eighth of it, rounded up; for the brightness a sixteenth
	float limit;       // what may show, of 255
	float need;        // in how many of the four blocks
	float known;       // 1: the brightness of the picture before is there
	float nearZ;
	float perMetre;    // points of the picture for a metre, one metre away
	float unused;
};
Texture2D<float> depthTex : register(t0);
Texture2D<float4> albedoTex : register(t1);      // gbuffer0; for bright: the lit scene
Texture2D<float4> normalTex : register(t2);      // gbuffer1
Texture2D<float4> roughTex : register(t3);       // gbuffer2: metal, roughness
Texture2D<float> brightTex : register(t4);
Texture2D<float4> motionTex : register(t5);
Texture2D<float2> peopleTex : register(t6);      // half the size; y the whole person (people.hlsl)
RWTexture2D<uint> mapOut : register(u0);
RWTexture2D<float> brightOut : register(u1);
SamplerState pointClamp : register(s0);
SamplerState linearClamp : register(s1);

// How light each 16x16 points of the finished picture are, for the next one's map.
[RootSignature(RS)]
[numthreads(8, 8, 1)]
void bright(uint2 id : SV_DispatchThreadID)
{
	if (any(id >= uint2(tiles))) return;
	float sum = 0, most = 0;
	[unroll] for (int k = 0; k < 4; ++k) {
		const int2 p = min(int2(id) * 16 + int2(k & 1 ? 11 : 2, k & 2 ? 12 : 4) + int2(k >> 1, k & 1), int2(size) - 1);
		const float l = min(dot(albedoTex[p].rgb, float3(0.2126, 0.7152, 0.0722)), 1000);
		if (l >= 0) { sum += l * 0.25; most = max(most, l); }      // not a number: left out
	}
	brightOut[id] = (sum + most) * 0.5;
}

#ifndef BLOCKS
#define BLOCKS 4           // of the tile's sixteen (eight chose hardly better and cost twice as much)
#endif
groupshared int gLog;      // the picture's mean brightness, as a logarithm, from 64 tiles spread over it

float3 differ(float4 v)    // in the whole block, across, up and down (a gather's order: below left, below right, right, own)
{
	return float3(max(max(v.x, v.y), max(v.z, v.w)) - min(min(v.x, v.y), min(v.z, v.w)),
		max(abs(v.w - v.z), abs(v.x - v.y)), max(abs(v.w - v.x), abs(v.z - v.y)));
}

[RootSignature(RS)]
[numthreads(8, 8, 1)]
void main(uint2 id : SV_DispatchThreadID, uint2 at : SV_GroupThreadID)
{
	if (all(at == 0)) gLog = 0;
	GroupMemoryBarrierWithGroupSync();
	const float seen = brightTex[int2((float2(at) + 0.5) * float2(uint2(tiles + 1) / 2) / 8)];
	InterlockedAdd(gLog, int(clamp(log2(max(seen, 1e-5)), -16, 12) * 256));
	GroupMemoryBarrierWithGroupSync();
	if (any(id >= uint2(tiles))) return;
	const float2 middle = min((float2(id) * 8 + 4) / size, 1);
	float light = 128;     // of 255, as it will look
	if (known > 0) {
		const float2 then = middle + motionTex[int2(middle * size - 0.5)].xy;
		const float x = brightTex.SampleLevel(linearClamp, then * size / (float2(uint2(tiles + 1) / 2) * 16), 0) / exp2(float(gLog) / (64 * 256.0)) * 0.22;
		light = 255 * pow(max(x / (1 + x), 1e-6), 1 / 2.2);
	}
	const bool dark = 2.8 * light <= limit;
	int3 good = 0;
	// people always at every point, all of them: hair, clothes, and skin of metal, which has no mark of its own
	bool skin = false, any3 = false;
	// water and other mirrors too: a reflection has detail of its own, which the surface does not tell of (ripples got blurred)
	uint2 half_;
	peopleTex.GetDimensions(half_.x, half_.y);
	if (half_.x > 1) {
		const float2 one = 2 / size;
		[unroll] for (int j = 0; j < 4; ++j) skin = skin || peopleTex.SampleLevel(linearClamp, middle + one * float2(j & 1 ? 1 : -1, j & 2 ? 1 : -1), 0).y > 0.1;
		// what someone wears far from their skin on the screen, the crown of a hat, a shirt, a skirt: the mask only guesses
		// 28 points out. So skin is looked for straight below and above, and a little beside, at the same distance from us.
		const float d = depthTex[int2(middle * size - 0.5)], along = d / nearZ * perMetre;      // points for a metre here
		if (!skin && along > 60) {                    // nearer than some 8 m
			static const float2 body[10] = {float2(0, 0.1), float2(0, 0.2), float2(0, 0.3), float2(0, 0.42), float2(0, -0.12), float2(0, -0.25), float2(0, -0.45), float2(0, -0.75), float2(0.16, 0), float2(-0.16, 0)};
			[loop] for (int i = 0; i < 10 && !skin; ++i) {
				const float2 at = middle + body[i] * along / size;
				if (any(at < 0) || any(at > 1) || peopleTex.SampleLevel(linearClamp, at, 0).x < 0.3) continue;
				const float there = depthTex[int2(at * size)];
				skin = there > 0 && abs(nearZ / there - nearZ / d) < 0.3;
			}
		}
		if (skin) { mapOut[id] = 0; return; }
	}
	int left = BLOCKS;
	if (dark) good = BLOCKS;
	else [loop] for (int k = 0; k < BLOCKS; ++k) {
#if BLOCKS == 8
		const int2 block = int2((k & 1) * 2 + ((k >> 1) & 1), k >> 1);
#else
		const int2 block = int2(k == 0 ? 1 : k == 1 ? 3 : k == 2 ? 0 : 2, k);      // one in each row and column
#endif
		const float2 uv = (float2(id * 8) + float2(block) * 2 + 1) / size;       // the corner between its four points
		const float4 d = depthTex.GatherRed(pointClamp, uv);
		--left;
		if (all(d <= 0)) { good += 1; continue; }      // sky
		any3 = true;
		const float4 a = albedoTex.GatherGreen(pointClamp, uv);
#ifdef LEAN
		const float4 r = 1;
#else
		const float4 r = roughTex.GatherGreen(pointClamp, uv);
#endif
		const float3 n = max(differ(normalTex.GatherRed(pointClamp, uv)), differ(normalTex.GatherGreen(pointClamp, uv)));
		const float3 far = differ(d) / max(min(min(d.x, d.y), min(d.z, d.w)), 1e-9);
		float3 e = 0.45 * min(differ(a) / (dot(a, 0.25) + 0.03), 1.5) + 1.6 * n + 0.5 * differ(r);
		e = select(far > 0.06, max(e, 0.5), e);
		if (min(min(r.x, r.y), min(r.z, r.w)) < 0.25) e = max(e, 0.15);          // smooth: what it mirrors may differ
		const float smooth = min(min(r.x, r.y), min(r.z, r.w));
		if (smooth < 0.12) { skin = true; break; }     // a mirror: every point
		if (smooth < 0.55 && any(roughTex.GatherRed(pointClamp, uv) > 0.5)) { skin = true; break; }     // shiny metal: its light changes from point to point (and someone's golden face)
		good += int3(e * light <= limit);
		if (k % (BLOCKS / 4) == 0 && any(albedoTex.GatherAlpha(pointClamp, uv) > 0.9)) { skin = true; break; }     // people's skin: always every point
		if (max(good.x, max(good.y, good.z)) + left < need) break;
	}
	uint rate = 0x0u;
	if (!skin) rate = good.x >= need ? 0x5u : good.y >= need ? 0x4u : good.z >= need ? 0x1u : 0x0u;      // 2x2, 2x1, 1x2
#ifndef NO_EDGES
	// never where something ends. One light for 2x2 points there is worked out for the one thing with the place of the
	// other: a spark on the outline for one picture, on a bald head or a shoulder. The four blocks above missed the tile's
	// corners, and let one bad block through, and the dark was not looked at. So all sixteen, but only where it would be coarse.
	[branch] if (rate != 0) {
		bool ends = false;
		[unroll] for (int j = 0; j < 16; ++j) {
			const float4 d = depthTex.GatherRed(pointClamp, (float2(id * 8) + float2(j & 3, j >> 2) * 2 + 1) / size);
			const float low = min(min(d.x, d.y), min(d.z, d.w)), high = max(max(d.x, d.y), max(d.z, d.w));
			ends = ends || high > low * 1.06;             // sky is 0
		}
		if (ends) rate = 0;
	}
#endif
	mapOut[id] = rate;
}
