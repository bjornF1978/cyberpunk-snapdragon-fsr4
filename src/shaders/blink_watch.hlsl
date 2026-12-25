// The blink watch (see upscaler.cpp): how light the game's picture before FSR 4 is, and how many of its points are not
// numbers or endless; one thread for each point, just before FSR 4 reads it. FSR 4's last step (reconstruct.hlsl) adds its
// finished picture to the same place while writing it: it cannot be broken there, as FSR 4 keeps it between 0 and 64000.
// Each wave adds up its own points first, so that few threads wait on the same counter.
//
// The place for one picture, in bytes: 0 broken points before, 4 the lightest before (a float), 8 the light before, summed;
// 20, 24 the same after FSR 4; 32 the points after it far lighter than the lightest before; 36 FSR 4's exposure there;
// 40, 44, 48, 52 the left, top, right and bottom of those points (the first two as their opposite, ~x).
Texture2D<float4> picture : register(t0);
RWByteAddressBuffer result : register(u0);

groupshared uint broken, lightest, light, far;

void measure(uint2 at, uint index, uint first, bool output)
{
	if (index == 0) {
		broken = 0;
		lightest = 0;
		light = 0;
		far = 0;
	}
	GroupMemoryBarrierWithGroupSync();
	uint w, h;
	picture.GetDimensions(w, h);
	const bool inside = at.x < w && at.y < h;
	const float3 c = inside ? picture[min(at, uint2(w, h) - 1)].rgb : 0;
	const bool bad = any((asuint(c) & 0x7f800000) == 0x7f800000);     // all ones: not a number, or endless
	const float3 good = bad ? 0 : max(c, 0);
	const float most = max(max(good.r, good.g), good.b), l = dot(good, float3(.2126, .7152, .0722));
	const float before = output ? asfloat(result.Load(4)) : 0;
	const uint wBroken = WaveActiveCountBits(inside && bad), wLight = WaveActiveSum(inside ? uint(l / (1 + l) * 255 + .5) : 0);     // a lamp does not outweigh the rest
	const uint wFar = WaveActiveCountBits(output && before > 0 && most > 2 * before);
	const float wMost = WaveActiveMax(most);
	if (WaveIsFirstLane()) {
		InterlockedAdd(broken, wBroken);
		InterlockedMax(lightest, asuint(wMost));         // the same order as the numbers, for those not below zero
		InterlockedAdd(light, wLight);
		InterlockedAdd(far, wFar);
	}
	GroupMemoryBarrierWithGroupSync();
	if (index == 0) {
		result.InterlockedAdd(first, broken);
		result.InterlockedMax(first + 4, lightest);
		result.InterlockedAdd(first + 8, light);
		if (output) result.InterlockedAdd(32, far);
	}
}

[numthreads(16, 16, 1)]
void input(uint2 at : SV_DispatchThreadID, uint index : SV_GroupIndex) { measure(at, index, 0, false); }
