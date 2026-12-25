// The finished picture as 96 x 54 cells for scene_colour.cpp, ten times a second. Each cell is the mean of 4 x 4 reads.
// After them, the same cells of the game's own brightness from before FSR 4, where menus and the map are not drawn yet
// (zero when it was not kept), each brightness b as b / (1 + b), so that a lamp does not outweigh the rest of its cell.
Texture2D<float4> picture : register(t0);
Texture2D<float4> kept : register(t6);         // how it moved, the depth, the brightness: see motion_depth.hlsl
SamplerState linearClamp : register(s0);
RWStructuredBuffer<uint> cells : register(u0);
static const uint2 kCells = uint2(96, 54);     // the same as in scene_colour.h

[numthreads(8, 6, 1)]
void main(uint2 cell : SV_DispatchThreadID)
{
	float3 sum = 0;
	float real = 0;
	for (uint y = 0; y < 4; ++y)
		for (uint x = 0; x < 4; ++x) {
			const float2 at = (cell + (float2(x, y) + .5) / 4) / kCells;
			sum += saturate(picture.SampleLevel(linearClamp, at, 0).rgb);
			const float b = max(kept.SampleLevel(linearClamp, at, 0).w, 0);
			real += b / (1 + b);
		}
	const uint3 mean = uint3(sum / 16 * 1023 + .5);
	cells[cell.y * kCells.x + cell.x] = mean.r | mean.g << 10 | mean.b << 20;
	cells[kCells.x * kCells.y + cell.y * kCells.x + cell.x] = asuint(real / 16);
}
