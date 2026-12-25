// The map for coarse shading by distance. Late in each frame (after the
// game's reflections, when its depth is whole) every 8x8 tile gets a rate from the farthest point that is not sky in and
// around it (the picture moves a little before the next frame's G-buffer is drawn with the map, combiner OVERRIDE, see
// onElemBefore): nearer than near4x4 metres 4x4, near2x2 2x2, near2x1 2x1, else full.
// The distances now come in scaled by the picture's height.
// a group makes 8x8 tiles together: first the farthest point of each of its tiles and of the ring of tiles around
// them (10x10), four reads of four points each, then each tile looks at its own and the 8 beside it. About 6 reads a
// tile, it was 169. On the card, with a game picture of 1280x720: 0.014-0.025 ms, it was 0.31-0.42; by motion too
// 0.03-0.09 ms, it was 0.67-2.2.
// a second map for the moving group (people and cars): the same, but full where people are (people.hlsl's mask).
// LIT SIGNS, SCREENS AND PRINT STAY SHARP (a vending machine was a blur): the game marks what shines by itself in gbuffer2's
// alpha (skin has 0.25 there, signs and lamps 0.5-0.85); where that has a pattern, it and the tiles beside it are full. And print:
// a tile of one surface whose colour jumps.
#define RS "RootConstants(num32BitConstants=10, b0), DescriptorTable(SRV(t0, numDescriptors=5), UAV(u0, numDescriptors=2))," \
           "StaticSampler(s0, filter=FILTER_MIN_MAG_MIP_POINT, addressU=TEXTURE_ADDRESS_CLAMP, addressV=TEXTURE_ADDRESS_CLAMP)"

cbuffer Constants : register(b0)
{
	float2 size;
	float nearZ;
	float near2x2;
	float near2x1;
	float tilesX, tilesY;
	float near4x4;
	float people;      // 1: the people's mask is there and the second map is wanted
	float looks;       // 1: the two below are there
};
Texture2D<float> depthTex : register(t0);
Texture2D<float2> peopleTex : register(t2);      // half the size: x skin and hair, y the whole person
Texture2D<float4> colourTex : register(t3);      // gbuffer0
Texture2D<float4> materialTex : register(t4);    // gbuffer2, .a what shines by itself
RWTexture2D<uint> mapOut : register(u0);
RWTexture2D<uint> carsOut : register(u1);
SamplerState pointClamp : register(s0);

groupshared float gFar[100];     // the smallest depth that is not sky (the farthest), 1e9: only sky
groupshared float gPeople[100];
groupshared uint gSigns[100];    // 1 it shines and has a pattern, 2 print


[RootSignature(RS)]
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint gi : SV_GroupIndex)
{
	[loop] for (uint k = gi; k < 100; k += 64) {
		const int2 tile = int2(group.xy) * 8 - 1 + int2(k % 10, k / 10);
		float far = 1e9;
		float person = 0, near = 0;
		uint sign = 0;
		if (all(tile >= 0) && tile.x < int(tilesX) && tile.y < int(tilesY)) {
			[unroll] for (int j = 0; j < 4; ++j) {
				const float2 c = float2(tile * 8) + float2((j & 1) ? 6 : 2, (j & 2) ? 6 : 2);   // the corner between four points
				const float4 d = depthTex.GatherRed(pointClamp, c / size);
				const float4 e = select(d > 0, d, 1e9);
				far = min(far, min(min(e.x, e.y), min(e.z, e.w)));
				near = max(near, max(max(d.x, d.y), max(d.z, d.w)));
			}
			// only where it would be coarse at all; the colour in the ring of tiles only for what shines. Sixteen points of each, as above
			if (looks > 0 && far < 1e8 && nearZ / near < max(near2x1, max(near2x2, near4x4))) {
				const bool own = all(tile >= int2(group.xy) * 8) && all(tile < int2(group.xy) * 8 + 8);
				float4 high = 0, low = 1, shine = 0;
				[unroll] for (int a = 0; a < 4; ++a)
					shine = max(shine, materialTex.GatherAlpha(pointClamp, (float2(tile * 8) + float2((a & 1) ? 6 : 2, (a & 2) ? 6 : 2)) / size));
				const bool shines = any(shine > 0.35);
				[branch] if (shines || own) {
					[unroll] for (int b = 0; b < 4; ++b) {
						const float4 g = colourTex.GatherGreen(pointClamp, (float2(tile * 8) + float2((b & 1) ? 6 : 2, (b & 2) ? 6 : 2)) / size);
						high = max(high, g);
						low = min(low, g);
					}
					const float jump = max(max(high.x, high.y), max(high.z, high.w)) - min(min(low.x, low.y), min(low.z, low.w));
					sign = (shines && jump > 0.1 ? 1 : 0) | (jump > 0.22 && near - far < 0.08 * near ? 2 : 0);
				}
			}
			if (people > 0) person = dot(peopleTex.GatherGreen(pointClamp, float2(tile * 8 + 4) / size), 1);
		}
		gPeople[k] = person;
		gSigns[k] = sign;
		gFar[k] = far;
	}
	GroupMemoryBarrierWithGroupSync();
	if (id.x >= uint(tilesX) || id.y >= uint(tilesY)) return;
	const uint at = (gi / 8 + 1) * 10 + gi % 8 + 1;
	float far = 1e9;
	float person = 0;
	uint sign = gSigns[at] & 2;
	[unroll] for (int y = -1; y <= 1; ++y)
		[unroll] for (int x = -1; x <= 1; ++x) {
			far = min(far, gFar[at + y * 10 + x]);
			person = max(person, gPeople[at + y * 10 + x]);
			sign |= gSigns[at + y * 10 + x] & 1;
		}
	const float farthest = far < 1e8 ? nearZ / far : 0;   // only sky: 0, coarse, nothing is drawn there
	uint rate = sign ? 0x0u : farthest < near4x4 ? 0xAu : farthest < near2x2 ? 0x5u : farthest < near2x1 ? 0x4u : 0x0u;
	mapOut[id.xy] = rate;
	if (people > 0) carsOut[id.xy] = person > 0.4 ? 0x0u : rate;
}
