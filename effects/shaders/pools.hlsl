// PUDDLES OUTSIDE. Three steps:
//  roof  a companion of the game's m_rainDataCompute (it reads the rain map itself, so the map is there): copies the rain map (the highest
//        thing at each place) round the camera to our buffer.
//  field and mask  after the game's own rain step: where water lies. Flat ground at the player's feet's level, under the open sky, by
//        a pattern fixed in the world, more on ground that is glossy or smoother than what is round it.
//  vs/ps blended into the G-buffer, as the game's rain does it: darker, a flat normal, hardly any roughness. All of the
//        game's light and reflections then see water; puddles.hlsl adds the sharp mirror picture.
// what the ground is like (how rough, how flat, how bumpy, how high) is kept per place in the world, a slow mean over many
//        pictures. It was read anew from each picture, whose points shake: a hundredth in the roughness moved the water's edge
//        by centimetres, so points came and went along it. And a floor with a pattern was polished bump by bump: dots of light.
// water that is seen stays. Whether a place is outside, and how high its ground is, is asked of the game by rays, and asked
// anew as one comes nearer; under a flyover the second answer was often another, and two metres of a puddle went away at once.
// Now each place also remembers how open it was: more comes in half a second, less only over 40 s while it is looked at, and
// what has been out of sight for three seconds is taken as the rays say.
#include "water_common.hlsli"

#ifdef ROOF
// the companion: only the game's own registers, and two of ours lent to it (b11, u5)
cbuffer Game : register(b13) { float4 game[58]; };
cbuffer Ours : register(b11) { float4 centre; };      // xy the camera, snapped to the cells; z the player's feet, w 1: known
Texture2DArray<float> rainMap : register(t48);
RWByteAddressBuffer roofOut : register(u5);

[numthreads(8, 8, 1)]
void roof(uint2 id : SV_DispatchThreadID)
{
	if (any(id >= kRoofSize)) return;
	uint w, h, layers;
	rainMap.GetDimensions(w, h, layers);
	const float2 origin = centre.xy - kRoofSize * kRoofCell * 0.5;
	const float2 world = origin + (float2(id) + 0.5) * kRoofCell;
	float height = kNoRoofMap;
	[unroll] for (int k = 0; k < 2; ++k) {
		const float4 so = game[53 + k];
		float2 uv = world * so.xy + so.zw;
		if (height == kNoRoofMap && all(uv > 0) && all(uv < 1) && w > 1) {
			uv.y = 1 - uv.y;
			height = rainMap.Load(int4(uv * float2(w, h), k, 0)) * 16000 - 8000;
			if (abs(height) > 7000) height = kNoRoofMap;  // nothing drawn here yet
		}
	}
	roofOut.Store(roofWord(int2(floor(world / kRoofCell))), asuint(height));
	if (centre.w > 0 && abs(centre.z) > 5 && all(abs(int2(id) - kRoofSize / 2) < 24)) {     // which way up: 6 m round the player
		uint was;
		if (abs(height - centre.z) < 2.5) roofOut.InterlockedAdd(32, 1, was);
		if (abs(-height - centre.z) < 2.5) roofOut.InterlockedAdd(36, 1, was);
	}
	if (all((id & 7) == 4)) {                         // how much of it has anything at all, added up over the copies
		uint was;
		if (height != kNoRoofMap) roofOut.InterlockedAdd(40, 1, was);
		roofOut.InterlockedAdd(44, 1, was);
	}
	if (all(id == kRoofSize / 2)) roofOut.Store(56, asuint(height));     // for the log: above the camera
	if (all(id == 0)) {
		roofOut.Store4(0, uint4(asuint(origin), asuint(kRoofCell), 1));
		roofOut.Store4(16, asuint(game[53]));
		roofOut.Store2(48, uint2(w, h));
		roofOut.Store(60, roofOut.Load(60) + 1);
	}
}
#else
#define RS "RootFlags(ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT), RootConstants(num32BitConstants=32, b0), DescriptorTable(SRV(t0, numDescriptors=4), UAV(u0, numDescriptors=1)), SRV(t4), SRV(t5), UAV(u1), StaticSampler(s0, filter=FILTER_MIN_MAG_LINEAR_MIP_POINT, addressU=TEXTURE_ADDRESS_CLAMP, addressV=TEXTURE_ADDRESS_CLAMP)"
cbuffer Constants : register(b0)
{
	float2 size, invSize;
	float px, py, jx, jy;
	float nearZ, weaponZ;
	float amount;      // how much of the ground: 0 none .. 1
	float feet;        // the height the player stands at
	float4 right, up, forward;    // the camera's axes in the world; w: its place
	float floors;      // glossier floors inside: 0 off, 1 on
	float frame;       // counts the pictures
	float ripples;     // how much of the ripples the G-buffer gets, 0 none
	float time;        // seconds
	float rainNow;     // 0 dry .. 1 heavy
	float3 pad;
};
Texture2D<float> depthTex : register(t0);
Texture2D<float4> normalsIn : register(t1);      // gbuffer1
Texture2D<float4> materialIn : register(t2);     // gbuffer2, .g the roughness
Texture2D<float4> fieldIn : register(t3);        // x how much this place wants water, y open sky and flat, z known; w how much a floor inside is changed, x is then its new roughness
ByteAddressBuffer roof : register(t4);
ByteAddressBuffer ceilings : register(t5);
RWTexture2D<float4> fieldOut : register(u0);
RWTexture2D<unorm float4> maskOut : register(u0);      // x water, y a floor's new roughness, 0 none; z how much of a glossier floor
RWByteAddressBuffer cells : register(u1);        // what the ground is like, per place in the world
SamplerState linearClamp : register(s0);
#define kEvery 4                                  // the field has one point for every 4x4

float3 worldAt(float2 pixel, float d)
{
	const float z = nearZ / max(d, 1e-7);
	const float2 ndc = float2(pixel.x * invSize.x * 2 - 1, 1 - pixel.y * invSize.y * 2);
	const float x = (ndc.x - jx) * z / px, y = (ndc.y - jy) * z / py;
	return float3(right.w, up.w, forward.w) + right.xyz * x + up.xyz * y + forward.xyz * z;
}
float2 pixelOf(float3 world, out float z)
{
	const float3 v = world - float3(right.w, up.w, forward.w);
	z = dot(v, forward.xyz);
	const float2 ndc = float2(dot(v, right.xyz) * px / z + jx, dot(v, up.xyz) * py / z + jy);
	return float2((ndc.x + 1) * 0.5, (1 - ndc.y) * 0.5) * size;
}

// the ground's places: 25 cm each round the camera, 1 m each further away; as the roof map, each has its own words wherever
// the camera is. The place's number (26 bits) and how many looks it is made of (6 bits), then their mean.
#define kPlaces 256
struct Ground { float rough, round, square, flat, slope, height; };     // square: the mean of rough x rough; slope: how far the normals lean, squared
uint placeWord(int2 c, uint level) { return ((level * kPlaces + uint(c.y & (kPlaces - 1))) * kPlaces + uint(c.x & (kPlaces - 1))) * 32; }
uint placeTag(int2 c) { return (uint(c.x) & 0x1fff) | (uint(c.y) & 0x1fff) << 13; }
float placeSize(uint level) { return level ? 1.0 : 0.25; }

// what is known of the ground here, between the four places round it; returns how much of it is known, 0..1
float groundKnown(float2 w, uint level, out Ground g)
{
	g = (Ground)0;
	const float2 at = w / placeSize(level) - 0.5;
	const int2 i = int2(floor(at));
	const float2 f = at - i;
	float known = 0;
	[unroll] for (int k = 0; k < 4; ++k) {
		const int2 c = i + int2(k & 1, k >> 1);
		const uint word = placeWord(c, level);
		const uint4 a = cells.Load4(word);
		if ((a.x >> 6) != placeTag(c) || (a.x & 63) < 2) continue;     // the first look may still be on its way
		const float3 b = asfloat(cells.Load3(word + 16));
		const float weight = (k & 1 ? f.x : 1 - f.x) * (k >> 1 ? f.y : 1 - f.y) * min((a.x & 63) * 0.125, 1);
		g.rough += weight * asfloat(a.y);
		g.round += weight * asfloat(a.z);
		g.square += weight * asfloat(a.w);
		g.flat += weight * b.x;
		g.slope += weight * b.y;
		g.height += weight * b.z;
		known += weight;
	}
	const float over = 1 / max(known, 1e-4);
	g.rough *= over; g.round *= over; g.square *= over; g.flat *= over; g.slope *= over; g.height *= over;
	return saturate(known * 4);                       // a wall or a kerb has places that are never known
}
Ground between(Ground a, Ground b, float t)
{
	Ground g;
	g.rough = lerp(a.rough, b.rough, t); g.round = lerp(a.round, b.round, t); g.square = lerp(a.square, b.square, t);
	g.flat = lerp(a.flat, b.flat, t); g.slope = lerp(a.slope, b.slope, t); g.height = lerp(a.height, b.height, t);
	return g;
}
#define kLargeFrom 6.0                            // metres: from here on some small places lie between the points and are never seen: the large ones are kept too
#define kFine 20.0                                // metres: up to here the small places, then over 6 m the large ones
float groundHere(float2 w, float z, out Ground g)
{
	const float far = saturate((z - kFine) / 6);
	Ground large;
	float known = 0;
	g = (Ground)0;
	if (far < 1) known = groundKnown(w, 0, g);
	if (far > 0) {
		const float k2 = groundKnown(w, 1, large);
		const float t = known > 0 ? (k2 > 0 ? far : 0) : 1;
		g = between(g, large, t);
		known = lerp(known, k2, t);
	}
	return known;
}
// is this the one point that looks at the ground for its place in this picture? Each picture another spot in the place, by lot; one
// point only, as two at once would mix what they write
bool looksHere(uint2 id, float3 P, uint level)
{
	const int2 c = int2(floor(P.xy / placeSize(level)));
	const uint f = uint(frame);
	float z;
	const float2 q = pixelOf(float3((float2(c) + float2(hash1(c, f * 2 + 1), hash1(c, f * 2 + 2))) * placeSize(level), P.z), z);
	return z > 0 && all(uint2(max(q, 0)) / kEvery == id);
}
bool heightAt(float2 w, uint level, out float height)     // the nearest place's alone
{
	const int2 c = int2(floor(w / placeSize(level)));
	const uint word = placeWord(c, level), a = cells.Load(word);
	height = asfloat(cells.Load(word + 24));
	return (a >> 6) == placeTag(c) && (a & 63) > 3;
}
bool heightHere(float2 w, float z, out float height) { return heightAt(w, z < kFine + 3 ? 0 : 1, height); }
void keepGround(float2 w, uint level, Ground g)
{
	const int2 c = int2(floor(w / placeSize(level)));
	const uint word = placeWord(c, level), a = cells.Load(word), tag = placeTag(c);
	uint looks = 0;
	if ((a >> 6) == tag) {
		looks = a & 63;
		const float3 x = asfloat(cells.Load3(word + 4)), y = asfloat(cells.Load3(word + 16));
		const float keep = 1 - 1 / (looks + 1.0);
		g.rough = lerp(g.rough, x.x, keep); g.round = lerp(g.round, x.y, keep); g.square = lerp(g.square, x.z, keep);
		g.flat = lerp(g.flat, y.x, keep); g.slope = lerp(g.slope, y.y, keep); g.height = lerp(g.height, y.z, keep);
	}
	cells.Store4(word, uint4(tag << 6 | min(looks + 1, 63), asuint(float3(g.rough, g.round, g.square))));
	cells.Store3(word + 16, asuint(float3(g.flat, g.slope, g.height)));
}

// the place's last word: how open it is (12 bits), and when that was: sixteenths of a second, plus one (20 bits); 0 never
#define kClock 20800u                             // the time given starts anew after 1300 s
#define kSeen 48u                                 // three seconds
uint clockNow() { return uint(time * 16) % kClock; }
bool openWas(int2 c, uint level, out float was, out uint ago)
{
	const uint word = placeWord(c, level), a = cells.Load(word), w = cells.Load(word + 28);
	was = (w >> 20) / 4095.0;
	ago = (clockNow() + kClock + 1 - (w & 0xfffff)) % kClock;
	return (a >> 6) == placeTag(c) && w != 0 && ago <= kSeen;
}
// how open it is here, as remembered, between the four places round it; returns how much of that is known
float openLevel(float2 w, uint level, out float open)
{
	open = 0;
	float known = 0;
	const float2 at = w / placeSize(level) - 0.5;
	const int2 i = int2(floor(at));
	const float2 f = at - i;
	[unroll] for (int k = 0; k < 4; ++k) {
		float was;
		uint ago;
		if (!openWas(i + int2(k & 1, k >> 1), level, was, ago)) continue;
		const float weight = (k & 1 ? f.x : 1 - f.x) * (k >> 1 ? f.y : 1 - f.y);
		open += weight * was;
		known += weight;
	}
	open /= max(known, 1e-4);
	return saturate(known * 4);
}
float openHere(float2 w, float z, out float open)
{
	open = 0;
	const float small = z < kFine + 6 ? openLevel(w, 0, open) * (1 - saturate((z - kFine) / 6)) : 0;
	if (small >= 1 || z < kLargeFrom) return small;
	float large;
	const float known = openLevel(w, 1, large) * (1 - small);
	open = (open * small + large * known) / max(small + known, 1e-4);
	return saturate(small + known);
}
void keepOpen(float2 w, uint level, float open, bool certain)     // before keepGround(): a place that was another's is cleared here. certain: inside, no matter what was
{
	const int2 c = int2(floor(w / placeSize(level)));
	const uint word = placeWord(c, level), tag = placeTag(c);
	if ((cells.Load(word) >> 6) != tag) {
		cells.Store4(word, uint4(tag << 6, 0, 0, 0));
		cells.Store4(word + 16, 0);
	}
	float was;
	uint ago;
	if (openWas(c, level, was, ago)) {
		if (ago == 0) return;
		open = open > was ? min(open, was + ago * 0.12) : max(open, was - ago * (certain ? 0.12 : 1 / 640.0));
	} else if (!certain) {                            // new here: as the places of the other size remember it
		float other;
		if (openWas(int2(floor(w / placeSize(1 - level))), 1 - level, other, ago)) open = max(open, other);
	}
	cells.Store(word + 28, uint(round(saturate(open) * 4095)) << 20 | (clockNow() + 1));
}

// one look at the ground at this point of the picture; false: not ground
bool look(int2 p, float3 P, float z, out Ground g)
{
	g = (Ground)0;
	// its own ground, the mean of a few points
	float mine = 0, square = 0, slope = 0, up3 = 0;
	static const int2 near[5] = {int2(0, 0), int2(-2, -1), int2(1, -2), int2(-1, 1), int2(1, 1)};
	[unroll] for (int j = 0; j < 5; ++j) {
		const float m = materialIn[p + near[j]].g;
		const float3 n = normalsIn[p + near[j]].rgb * 2 - 1;
		mine += 0.2 * m; square += 0.2 * m * m; up3 += 0.2 * n.z; slope += 0.2 * dot(n.xy, n.xy);
	}
	if (up3 < 0.8) return false;

	// round it, half a metre and a metre away: steps and kerbs hold no water, and how rough the ground is on the whole
	float roughRound = mine, taps = 1, flat = 1;
	[unroll] for (int k = 0; k < 8; ++k) {
		const float a = 0.7854 * k + 0.25;
		float qz;
		const float2 q = pixelOf(P + float3(cos(a), sin(a), 0) * (k & 1 ? 1.0 : 0.5), qz);
		if (qz < weaponZ || any(q < 0) || any(q >= size)) continue;
		const float3 Q = worldAt(floor(q) + 0.5, depthTex[int2(q)]);
		if (length(Q.xy - P.xy) > 1.8) continue;      // something stands in between
		const float rise = abs(Q.z - P.z);
		if (!(k & 1) && rise < 0.4) flat *= saturate(1 - (rise - 0.05 - 0.002 * z) / 0.05);
		roughRound += materialIn[int2(q)].g;
		++taps;
	}
	g.rough = mine; g.round = roughRound / taps; g.square = square; g.flat = flat; g.slope = slope; g.height = P.z;
	return true;
}

// how much this place wants water: the pattern (large pools with uneven edges, fixed in the world) and the ground's own gloss
float wants(float2 w, float z, Ground g)
{
	const float2 bent = w / 2.2 + 0.5 * float2(noise2(w * 0.9, 9), noise2(w * 0.9, 5));
	float f = 0.60 * noise2(bent, 1) + 0.30 * noise2(bent * 2.03 + 17, 2) - 0.05;   // the large pools clearer instead
	// less of the fine pattern and of the ground's own grain: they made crumbs of water all along the edges
	f += z < 60 ? 0.07 * noise2(bent * 4.12 + 43.5, 3) + 0.065 : 0.1;
	return f * 0.75 + smoothstep(0.66, 0.38, lerp(g.rough, g.round, 0.75)) * 0.30 + clamp((g.round - g.rough) * 0.6, -0.05, 0.12);
}

// the slow part, once for every 4x4 points: what the ground is like, the roof, how much water it wants
[RootSignature(RS)]
[numthreads(8, 8, 1)]
void field(uint2 id : SV_DispatchThreadID)
{
	fieldOut[id] = 0;
	const int2 p = int2(id) * kEvery + 2;
	if (any(p >= int2(size))) return;
	const float d = depthTex[p];
	if (d <= 0) return;
	const float z = nearZ / d;
	if (z < weaponZ || z > 90) return;
	const float3 P = worldAt(float2(p) + 0.5, d);
	const float2 ground = groundAt(ceilings, P.xy, feet);     // its own ground, not the player's: down a stair there is water too
	const float slack = ground.y > 0 ? 0.40 + 0.01 * z : 0.45 + 0.03 * z;
	const bool fits = abs(P.z - ground.x) <= slack + 0.1;
	float height;
	Ground g;
	const float known = groundHere(P.xy, z, g);
	if (!fits && (known >= 0.5 ? abs(P.z - g.height) > 0.1 + 0.005 * z : !heightAt(P.xy, 1, height) || abs(P.z - height) > 0.1 + 0.005 * z)) return;     // or it was the ground before
	const float now_ = fits && amount > 0 ? outsideAt(roof, ceilings, P).x : 0;
	const bool certain = fits && amount > 0 && now_ <= 0 && (ceilCell(ceilings, int2(floor(P.xy))) == 3 || notInRain(roof, P.xy) > 0);
	const float inside = fits && floors > 0 && z < 36 ? insideAt(roof, ceilings, P) : 0;
	const bool small = z < kFine + 6 && looksHere(id, P, 0), large = z > kLargeFrom && looksHere(id, P, 1), largeOpen = large && amount > 0;
	float open = 0;                                   // as remembered, else as the rays say now
	if (amount > 0) {
		const float remembered = openHere(P.xy, z, open);
		open = lerp(now_, open, remembered);
	}
	if (open <= 0 && inside <= 0) {
		if (fits && (small || largeOpen) && normalsIn[p].b > 0.9) {     // seen dry: water that comes later comes softly
			if (small && amount > 0) keepOpen(P.xy, 0, now_, certain);
			if (largeOpen) keepOpen(P.xy, 1, now_, certain);
		}
		fieldOut[id] = float4(0, 0, 1, 0);
		return;
	}

	// what is known of the ground here, and one look more
	if (small || large || known < 0.99) {
		Ground now;
		const bool isGround = look(p, P, z, now) && (known < 0.5 || abs(P.z - g.height) < 0.1 + 0.005 * z);
		if (isGround && largeOpen) keepOpen(P.xy, 1, now_, certain);
		if (isGround && small) { if (amount > 0) keepOpen(P.xy, 0, now_, certain); keepGround(P.xy, 0, now); }
		if (isGround && large) keepGround(P.xy, 1, now);
		if (known < 0.99 && !isGround) return;
		if (known < 0.99) g = between(now, g, known);
	}
	if (abs(P.z - g.height) > 0.1 + 0.005 * z) return;     // something stands or lies here

	// a floor inside, polished but worn: smoother all over, more in some places than in others. The mean of what is
	// round it counts most, so that the reflection is even; carpets, earth and gravel (rough) stay as they are.
	if (inside > open) {
		const float dull = lerp(g.rough, g.round, 0.6);
		const float worn = smoothstep(0.3, 0.7, 0.65 * noise2(P.xy / 1.7, 31) + 0.35 * noise2(P.xy / 0.7, 32));
		const float less = 0.27 - 0.09 * worn;           // it was half as much again, and looked too polished
		// each bump of a pattern (chequer plate, tiles' joints) catches the lamps by itself: the smoother, the more it
		// glitters. So a floor gets no smoother than its bumps lean, and one with a real pattern (slope 0.007 and up; even
		// concrete has 0.0001-0.0005) stays the game's: half of it polished was patches of mirror between the bumps. And one
		// that is wet or polished in patches already, points of every kind beside each other, stays the game's: smoothing the
		// dull ones between the wet ones made sparks of them.
		const float to = max(dull * (1 - less), 0.30);
		const float even = pow(to * to * to * to + 2.0 * max(g.slope - 0.0004, 0), 0.25);
		const float patchy = sqrt(max(g.square - g.rough * g.rough, 0));
		const float w = smoothstep(0.86, 0.60, dull) * smoothstep(0.22, 0.36, min(g.rough, g.round)) * smoothstep(0.17, 0.08, patchy) * smoothstep(0.004, 0.0012, g.slope) * g.flat *
			smoothstep(0.5, 1, inside) * saturate((36 - z) / 10) * saturate((dull - even) / 0.05);
		fieldOut[id] = float4(even * w, 0, 1, w);     // times how much, so that what is beside a floor does not count
		return;
	}
	fieldOut[id] = float4(wants(P.xy, z, g), open * g.flat, 1, 0);
}

// every point: is it ground at all, and the edge
[RootSignature(RS)]
[numthreads(8, 8, 1)]
void mask(uint2 id : SV_DispatchThreadID)
{
	if (any(id >= uint2(size))) return;
	maskOut[id] = 0;
	const float2 fieldSize = ceil(size / kEvery), uv = float2(id) / (kEvery * fieldSize), o = 0.75 / fieldSize;
	float4 at = 0;
	[unroll] for (int k = 0; k < 4; ++k) at += 0.25 * fieldIn.SampleLevel(linearClamp, uv + o * float2(k & 1 ? 1 : -1, k & 2 ? 1 : -1), 0);
	const float limit = lerp(0.86, 0.56, amount);
	if (at.z < 0.1) return;
	const bool polish = floors > 0 && at.w > 0.01 && at.w > at.y;
	if (!polish && (at.y <= 0 || at.x < (limit - 0.06) * at.z)) return;
	const float d = depthTex[id];
	if (d <= 0) return;
	const float z = nearZ / d;
	if (z < weaponZ || z > 90) return;
	const float3 P = worldAt(float2(id) + 0.5, d);
	const float2 ground = groundAt(ceilings, P.xy, feet);
	float level = abs(P.z - ground.x), slack = ground.y > 0 ? 0.40 + 0.01 * z : 0.45 + 0.03 * z;
	const float up3 = normalsIn[id].b * 2 - 1;        // a bump in the ground is under the water, a shoe is not
	float height;                                     // by its height, not by how each little bump leans: those came and went
	const bool known = heightHere(P.xy, z, height);
	float wide;
	const bool ours = !polish && (known ? abs(P.z - height) < 0.1 + 0.005 * z : z > kLargeFrom && heightAt(P.xy, 1, wide) && abs(P.z - wide) < 0.1 + 0.005 * z);      // the ground as seen; the field has asked if it is open
	if ((!ours && level > slack) || up3 < 0.2) return;
	float on = ours ? 1 : saturate((slack - level) / 0.1);
	on *= known ? saturate((up3 - 0.2) / 0.2) * saturate(1 - (abs(P.z - height) - 0.035 - 0.005 * z) / 0.03) : saturate((up3 - 0.7) / 0.1);
	if (on <= 0) return;
	if (polish) {                                     // most of the new roughness, a little of the floor's own pattern
		const float own = materialIn[id].g, w = saturate(at.w / at.z) * on;
		maskOut[id] = float4(0, max(min(own, lerp(own, at.x / at.w, 0.88 * w)), 1.0 / 255), w, 0);
		return;
	}
	float want = at.x / at.z;
	if (known && abs(want - limit - 0.025) < 0.08) {  // along the edge for each point by itself, as it lies in the world
		Ground g;
		if (groundHere(P.xy, z, g) > 0.5) want = wants(P.xy, z, g);
	}
	const float edge = z < 25 ? 0.012 * (noise2(P.xy * 7, 3) - 0.5) : 0;
	const float m = saturate(0.5 + (want + edge - limit - 0.025) / 0.1);     // 0.5 = the water's edge, less = damp ground
	const float water = m * at.y / at.z * on * saturate((90 - z) / 25);
	float2 lean = 0;                                  // not far away: there they are smaller than the normals' steps and would flicker
	if (ripples > 0 && water > 0.3 && z < 22) lean = ripples * saturate((22 - z) / 10) * slopes(P.xy, z, rainNow > 0 && outsideAt(roof, ceilings, P).y > 0.5 ? rainNow : 0, time);
	maskOut[id] = float4(water, 0, 0, packLean(lean));
}

Texture2D<float4> maskIn : register(t0);
[RootSignature(RS)]
float4 vs(uint i : SV_VertexID) : SV_Position { return float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0, 1); }

struct Out { float4 albedo : SV_Target0, normal : SV_Target1, material : SV_Target2; };
[RootSignature(RS)]
Out ps(float4 at : SV_Position)
{
	const float4 both = maskIn[int2(at.xy)];
	const float m = both.x;
	if (m < 0.01 && both.y <= 0) discard;
	Out o;                                            // blended by alpha
	if (both.y > 0) {                                 // a floor inside: only its roughness
		o.albedo = o.normal = 0;
		o.material = float4(0, both.y, 0, 1);
		return o;
	}
	// water or not, nothing between: half-wet points were glossy enough for the game's own bright sky, but not for
	// our reflections, and shone as a light line round every puddle. Outside the edge the ground is dark and damp instead.
	// but over a point and a half, so that the edge does not crawl in steps when the view moves.
	const float water = saturate(0.5 + (m - 0.5) / max(1.5 * fwidth(m), 0.004));
	o.albedo = float4(0, 0, 0, 0.35 * smoothstep(0, 0.5, m) + 0.1 * water);
	o.normal = float4(normalize(float3(unpackLean(both.w), 1)) * 0.5 + 0.5, water);            // all of it: what was left of the asphalt's grain glittered
	o.material = float4(0, 0.03, 0, water);           // only .g is written
	return o;
}
#endif
