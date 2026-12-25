// What the puddles outside (pools.hlsl) and the reflections in them (puddles.hlsl) share.
// The roof map: the game draws the city from above for its rain (t48, cb13), also in dry weather. A small copy round the
// camera, made by pools.hlsl's roof(): 16 words of header, then kRoofSize^2 heights in metres (kNoRoofMap: not covered). Each
// place has its own word wherever the camera is (the cell's number, wrapped): it may be written while it is read.
// the game's own shaders read the map's heights both ways up (h or -h), so both are counted against the height the
// player stands at (header words 8 and 9), and the way that fits is used.
#define kRoofSize 256
#define kRoofCell 0.25
#define kNoRoofMap -9000.0

uint hashU(int2 p, uint seed)
{
	uint h = uint(p.x) * 0x8da6b343u ^ uint(p.y) * 0xd8163841u ^ seed * 0xcb1ab31fu;
	h ^= h >> 15; h *= 0x2c1b3c6du; h ^= h >> 12; h *= 0x297a2d39u; h ^= h >> 15;
	return h;
}
float hash1(int2 p, uint seed) { return float(hashU(p, seed) >> 8) * (1.0 / 16777216.0); }

// smooth noise 0..1, fixed in the world: the same place always gives the same puddle
float noise2(float2 p, uint seed)
{
	const float2 f0 = floor(p), f = p - f0, w = f * f * (3 - 2 * f);
	const int2 i = int2(f0);
	return lerp(lerp(hash1(i, seed), hash1(i + int2(1, 0), seed), w.x), lerp(hash1(i + int2(0, 1), seed), hash1(i + int2(1, 1), seed), w.x), w.y);
}

uint roofWord(int2 cell) { return 64 + (uint(cell.y & (kRoofSize - 1)) * kRoofSize + uint(cell.x & (kRoofSize - 1))) * 4; }

// the player's part of the city lies under a building 319 m up: no rain there, but outside to the eye. So outside is
// "no ceiling within kCeiling metres". Where the highest thing is further up, the plugin has asked the game itself, by
// rays straight up (one for every square metre): a word each, 2 bits what it found (1 open, 2 a ceiling), 15 bits of each
// of the cell's numbers. 3: inside for certain, the rain map has a roof high above that no ray meets.
#define kCeilSize 128
#define kCeiling 14.0
uint ceilCell(ByteAddressBuffer ceilings, int2 cell)
{
	const uint w = ceilings.Load((uint(cell.y & (kCeilSize - 1)) * kCeilSize + uint(cell.x & (kCeilSize - 1))) * 4);
	return (w >> 2) == ((uint(cell.x) & 0x7fff) | (uint(cell.y) & 0x7fff) << 15) ? w & 3 : 0;
}
// how high the ground is here, asked by rays straight down (the buffer's second half): the lowest of the four places
// round it, so that a table in one of them is no ground. y 0: not asked, then x is the height given (the player's feet).
float2 groundAt(ByteAddressBuffer ceilings, float2 world, float feet)
{
	const int2 i = int2(floor(world - 0.5));
	float low = 1e9;
	[unroll] for (int k = 0; k < 4; ++k) {
		const int2 c = i + int2(k & 1, k >> 1);
		if (ceilCell(ceilings, c) != 0) low = min(low, asfloat(ceilings.Load((kCeilSize * kCeilSize + uint(c.y & (kCeilSize - 1)) * kCeilSize + uint(c.x & (kCeilSize - 1))) * 4)));
	}
	return low < 1e8 ? float2(low, 1) : float2(feet, 0);
}
float noCeiling(ByteAddressBuffer ceilings, float2 world)
{
	const float2 at = world - 0.5;
	const int2 i = int2(floor(at));
	const float2 f = at - i;
	float open = 0, known = 0;
	[unroll] for (int k = 0; k < 4; ++k) {
		const int2 o = int2(k & 1, k >> 1);
		const uint c = ceilCell(ceilings, i + o);
		const float w = (o.x ? f.x : 1 - f.x) * (o.y ? f.y : 1 - f.y);
		open += c == 1 ? w : 0;
		known += c != 0 ? w : 0;
	}
	return known > 0.01 ? open / known : 0;
}

// 1 = the roof map reaches here, but has nothing at all within 5 m, not even the ground. Out in the city it always has the
// ground; in rooms the game keeps apart from it (a hotel, a flat high up) it is empty. Some of their ceilings the rays do not
// find, and there water lay on the bedroom's floor.
float notInRain(ByteAddressBuffer roof, float2 world)
{
	const float2 at = (world - asfloat(roof.Load2(0))) / kRoofCell;
	if (roof.Load(12) == 0 || any(at < 20) || any(at >= kRoofSize - 20)) return 0;
	const int2 c = int2(floor(world / kRoofCell));
	static const int2 around[13] = {int2(0, 0), int2(5, 2), int2(-2, 5), int2(-5, -2), int2(2, -5), int2(19, 0), int2(13, 13), int2(0, 19), int2(-13, 13),
		int2(-19, 0), int2(-13, -13), int2(0, -19), int2(13, -13)};
	[loop] for (int k = 0; k < 13; ++k) if (abs(asfloat(roof.Load(roofWord(c + around[k])))) < -kNoRoofMap - 1) return 0;
	return 1;
}

// x: 1 = outside, 0 = under a ceiling or not known; y: 1 = the rain falls here
float2 outsideAt(ByteAddressBuffer roof, ByteAddressBuffer ceilings, float3 world)
{
	float free = noCeiling(ceilings, world.xy);
	if (free > 0) free *= 1 - notInRain(roof, world.xy);
	const float2 at = (world.xy - asfloat(roof.Load2(0))) / kRoofCell - 0.5;
	if (roof.Load(12) == 0 || any(at < 0) || any(at >= kRoofSize - 1)) return float2(free, 0);
	const uint2 votes = roof.Load2(32);
	const float way = votes.x > votes.y ? 1 : -1;     // seen in the game: turned
	const float2 cells = world.xy / kRoofCell - 0.5;
	const int2 i = int2(floor(cells));
	const float2 f = cells - i;
	float2 o = 0;
	[unroll] for (int k = 0; k < 4; ++k) {
		const int2 c = int2(k & 1, k >> 1);
		const float h = asfloat(roof.Load(roofWord(i + c))) * way, w = (c.x ? f.x : 1 - f.x) * (c.y ? f.y : 1 - f.y);
		const bool known = abs(h) < -kNoRoofMap - 1;
		const bool sky = known && h < world.z + 0.7;  // the highest thing here is the ground itself, a kerb, a low box
		o += w * float2(sky ? 1 : known && h < world.z + kCeiling ? 0 : free, sky ? 1 : 0);
	}
	return o;
}

// 1 = under a ceiling, known to be; 0 = outside or not known
float insideAt(ByteAddressBuffer roof, ByteAddressBuffer ceilings, float3 world)
{
	const float2 at = world.xy - 0.5;
	const int2 i = int2(floor(at));
	const float2 f = at - i;
	float shut = 0, known = 0;
	[unroll] for (int k = 0; k < 4; ++k) {
		const int2 o = int2(k & 1, k >> 1);
		const uint c = ceilCell(ceilings, i + o);
		const float w = (o.x ? f.x : 1 - f.x) * (o.y ? f.y : 1 - f.y);
		shut += c >= 2 ? w : 0;
		known += c != 0 ? w : 0;
	}
	const float asked = known > 0.01 ? shut / known : 0;
	const float2 cells = world.xy / kRoofCell, from = asfloat(roof.Load2(0));
	const float2 inMap = (world.xy - from) / kRoofCell;
	if (roof.Load(12) == 0 || any(inMap < 0) || any(inMap >= kRoofSize)) return asked;
	const uint2 votes = roof.Load2(32);
	const float h = asfloat(roof.Load(roofWord(int2(floor(cells))))) * (votes.x > votes.y ? 1 : -1);
	if (abs(h) >= -kNoRoofMap - 1) return asked;
	return h < world.z + 0.7 ? 0 : h < world.z + kCeiling ? 1 : asked;
}

// how the water's surface leans at this place in the world: small waves, and rings from drops
float2 slopes(float2 w, float z, float rain, float time)
{
	float2 o = 0;
	const float t = time / 1.3;
	static const float4 waves[4] = {float4(0.55, 0.4, 1, 0.0045), float4(0.31, 2.0, 1, 0.004), float4(0.19, 3.6, 2, 0.0035), float4(0.12, 5.1, 2, 0.003)};
	[unroll] for (int i = 0; i < 4; ++i) {            // length, direction, speed, height
		const float2 dir = float2(cos(waves[i].y), sin(waves[i].y));
		const float seen = saturate(waves[i].x * 22 / z);
		o += dir * cos(6.2831853 * (dot(w, dir) / waves[i].x + waves[i].z * t + 0.6 * noise2(w * 1.3, 60 + i))) * waves[i].w * seen * seen;
	}
	if (rain > 0 && z < 25) {
		const float near = saturate(5 / z);
		[unroll] for (int k = 0; k < 4; ++k) {
			const float c = 0.55;
			const float2 X = w / c + float2(k * 0.37, k * 0.61);
			const int2 cell = int2(floor(X));
			const float at = t + hash1(cell, 50 + k), turn = floor(at), ph = at - turn;
			const uint s = uint(turn) * 7u + k * 131u;
			if (hash1(cell, s + 3) > 0.25 + 0.75 * rain) continue;     // light rain: fewer drops
			const float2 e = (X - cell - (0.35 + 0.3 * float2(hash1(cell, s + 1), hash1(cell, s + 2)))) * c;
			const float r = length(e) + 1e-5, R = 0.19 * ph, q = (r - R) / 0.022;
			o += e / r * sin((r - R) * 209.4395) * exp(-q * q) * pow(1 - ph, 1.5) * near * near * 0.09;
		}
	}
	return o;
}

// the same lean in the G-buffer, so that the game's own reflections ripple where ours end: two bytes in the mask's last channel
#define kLeanMost 0.12
float packLean(float2 s) { const float2 b = round(saturate(s / kLeanMost * 0.5 + 0.5) * 254); return (b.x * 256 + b.y) / 65535; }
float2 unpackLean(float w)
{
	const float v = round(w * 65535), x = floor(v / 256);
	return (float2(x, v - x * 256) / 254 * 2 - 1) * kLeanMost;
}
