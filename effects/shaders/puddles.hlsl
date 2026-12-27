// Sharper reflections in puddles. On every frame, right after the game's own screen-space
// reflections (CRenderNode_ScreenSpaceReflections): for each point
// of wet ground (the normals texture's alpha = roughness below kWet, its normal pointing up) a mirror ray
// is marched through the game's depth at full resolution. Where it finds what it reflects, that colour is taken from
// the last picture's lit scene (copied by us late in each frame, found by the motion vectors) and written into the
// game's reflection result (colour and how sure), which its light step then uses. Where the ray leaves the picture or is
// hidden, the game's own reflection stays.
// With puddles outside (pools.hlsl) flat water takes its normal from the world, not from the depth. Water under the open
// sky can have ripples: small waves, and rings when it rains. Where the ray finds nothing, a blurred picture of the place it
// left the screen at is used, with a long fade towards it.
// Whether a point is wet is judged by the mean roughness round it, and the reflection fades in: with a hard limit for each
// point by itself every other one along the edge was a mirror and the next one not, sparks of light that changed in each picture.
// Where the game has no reflection (how sure: 0) its colour is whatever lay in that memory, so each colour counts as much as
// it is sure. Without that, coloured squares came in the water with Screen Space Reflections on Ultra.
// A smooth floor inside is no water: with the same sharp picture marble and lacquer became mirrors. While the player is inside
// it stays the game's own; seen from outside it is softer, and half of it the game's.
#include "water_common.hlsli"
#define RS "RootConstants(num32BitConstants=36, b0), DescriptorTable(SRV(t0, numDescriptors=6), UAV(u0, numDescriptors=2), SRV(t8)), SRV(t6), SRV(t7), UAV(u2), " \
	"StaticSampler(s0, filter=FILTER_MIN_MAG_MIP_LINEAR, addressU=TEXTURE_ADDRESS_CLAMP, addressV=TEXTURE_ADDRESS_CLAMP, addressW=TEXTURE_ADDRESS_CLAMP)"

cbuffer Constants : register(b0)
{
	float2 size;       // the depth's size
	float2 invSize;
	float px, py;      // the projection's scale
	float jx, jy;      // this picture's jitter
	float nearZ;
	float weaponZ;
	float maxDist;     // how far a ray may go, metres
	float strength;
	float2 ssrSize;    // the game's reflection textures' size
	float2 unused;
	float4 right, up, forward;    // the camera's axes in the world; w: its place
	float ripples;     // 0 none, 1 small waves
	float rainNow;     // 0 dry .. 1 heavy: rings
	float time;        // seconds
	float flatWater;   // 1: puddles outside are on
	float floorMax;    // glossier floors: inside, ground smoother than this too; 0 off
	float inside;      // 1: the player is inside, so what is under a ceiling stays the game's
	float awake;       // how much of all this there is: 0 rests
	float picture;     // counts them
};
static const float kWet = 0.2, kDry = 0.3;       // roughness: water up to the first, no longer from the second on

Texture2D<float> depthTex : register(t0);
Texture2D<float4> normalsTex : register(t1);     // the game's flattened normals: rgb the world's normal, a roughness
Texture2D<float4> motionTex : register(t2);
Texture2D<float4> sceneThen : register(t3);      // the last picture's lit scene
Texture2D<float4> ssrColourIn : register(t4);    // copies of the game's reflection result before we write
Texture2D<float> ssrSureIn : register(t5);
ByteAddressBuffer roof : register(t6);
ByteAddressBuffer ceilings : register(t7);
Texture2D<float4> maskTex : register(t8);        // pools.hlsl's: y a floor's new roughness, z how much of a glossier floor
RWTexture2D<float4> ssrColour : register(u0);
RWTexture2D<unorm float> ssrSure : register(u1);
RWByteAddressBuffer seen : register(u2);         // look(): how many points of open ground, of how many
SamplerState linearClamp : register(s0);

// the game's own reflection at this point of its textures: rgb, a how sure
float4 gamesAt(uint2 o) { return float4(ssrColourIn[o].rgb, ssrSureIn[o]); }

// ours over the game's, w of it; a: how sure they are together
float4 over(float4 games, float3 colour, float w)
{
	const float a = lerp(games.a, 1, w);
	return float4((min(games.rgb, 60000) * (games.a * (1 - w)) + colour * w) / max(a, 1e-4), a);
}

float viewZ(float d) { return nearZ / max(d, 1e-7); }

float3 viewPos(float2 pixel, float d)
{
	const float z = viewZ(d);
	const float2 ndc = float2(pixel.x * invSize.x * 2 - 1, 1 - pixel.y * invSize.y * 2);
	return float3((ndc.x - jx) * z / px, (ndc.y - jy) * z / py, z);
}

float2 toPixel(float3 v)
{
	const float2 ndc = float2(v.x * px / v.z + jx, v.y * py / v.z + jy);
	return float2((ndc.x + 1) * 0.5, (1 - ndc.y) * 0.5) * size;
}

float3 posAt(int2 p)
{
	p = clamp(p, int2(0, 0), int2(size) - 1);
	return viewPos(float2(p) + 0.5, depthTex[p]);
}

// a wide, soft reading of the last picture
float3 softScene(float2 uv, float2 wide)
{
	float3 c = 0;
	[unroll] for (int k = 0; k < 8; ++k) {
		const float a = 0.7854 * k + 0.35, l = k & 1 ? 1 : 0.5;
		c += min(sceneThen.SampleLevel(linearClamp, clamp(uv + float2(cos(a), sin(a)) * wide * l, 0.01, 0.99), 0).rgb, 2.5);
	}
	return c * 0.125 * 0.8;
}

// where the ray from P first meets the picture, in points; x < 0: nowhere. s0: where it starts, lastPx: the last place it was in the picture
float2 march(float3 P, float3 N, float3 R, bool still, bool floor_, out float2 s0, out float2 lastPx)
{
	// march along the ray on screen: from just above the surface to maxDist, or to just before the camera's plane
	const float3 start = P + N * (0.01 + 0.002 * P.z);
	float len = maxDist;
	if (R.z < 0) len = min(len, (start.z - nearZ * 4) / -R.z);
	const float3 end = start + R * len;
	s0 = toPixel(start);
	const float2 s1 = toPixel(end);
	const float pixels = length(s1 - s0);
	const int steps = int(floor_ ? clamp(pixels / 9, 8, 28) : still ? clamp(pixels / 8, 8, 40) : clamp(pixels / 6, 8, 48));
	float2 hitPx = -1;
	lastPx = s0;
	float tPrev = 0, zPrev = start.z;
	bool behind = false;                              // passing behind something
	[loop] for (int k = 1; k <= steps; ++k) {
		const float t = (k / float(steps));
		const float tt = t * t;                       // shorter steps near the puddle
		// along the screen the depth runs as 1/z: where the ray is at this step
		const float invZ = lerp(1 / start.z, 1 / end.z, tt);
		const float2 sp = lerp(s0, s1, tt);
		if (any(sp < 0) || any(sp >= size)) break;
		if (!behind) lastPx = sp;
		if (length(sp - s0) < 2.5) continue;          // its own point and the next are not an answer
		const float rayZ = 1 / invZ;
		const float sceneZ = viewZ(depthTex[int2(sp)]);
		const float thick = 0.25 + 0.03 * sceneZ + (floor_ ? 1.5 : 1) * abs(rayZ - zPrev);   // the longer the steps
		if (rayZ >= sceneZ) {
			if (!behind && rayZ - sceneZ < thick && sceneZ >= weaponZ) {
				// halve back towards the step before, four times
				float lo = tPrev, hi = tt;
				for (int h = 0; h < 5; ++h) {
					const float m = (lo + hi) * 0.5;
					const float2 mp = lerp(s0, s1, m);
					const float mz = 1 / lerp(1 / start.z, 1 / end.z, m);
					if (mz >= viewZ(depthTex[int2(clamp(mp, 0, size - 1))])) hi = m; else lo = m;
				}
				// did it really meet it there, or slip in behind its edge? Then the points beside each other answered
				// differently, and someone walking far away was a dotted hole in the water.
				const float2 there = lerp(s0, s1, hi);
				const float farIn = 1 / lerp(1 / start.z, 1 / end.z, hi), itsZ = viewZ(depthTex[int2(clamp(there, 0, size - 1))]);
				if (farIn - itsZ < 0.25 + 0.03 * itsZ) { hitPx = there; break; }
			}
			behind = true;                            // go on, it may come out on the other side
		} else behind = false;
		tPrev = tt;
		zPrev = rayZ;
	}
	return hitPx;
}

[RootSignature(RS)]
[numthreads(8, 8, 1)]
void main(uint2 id : SV_DispatchThreadID)
{
	if (any(id >= uint2(size))) return;
	const uint2 o = uint2(clamp((float2(id) + 0.5) * ssrSize * invSize, 0, ssrSize - 1));     // the game's reflection textures may be smaller
	const float4 games = gamesAt(o);
	const float d = depthTex[id];
	const float4 nr = normalsTex[id];
	const float3 nWorld = nr.rgb * 2 - 1;
	if (d <= 0 || nWorld.z < 0.8 || nr.a > 0.6) return;
	// the mean of 4x4 points; the reflection is whole up to kWet and gone at kDry
	float4 four = 0;
	[unroll] for (int j = 0; j < 4; ++j) four += normalsTex.GatherAlpha(linearClamp, (float2(id) + float2(j & 1 ? 2 : 0, j & 2 ? 2 : 0)) * invSize);
	const float rough = dot(four, 1.0 / 16);
	const float puddle = 1 - saturate(maskTex[id].z * 2);     // a glossier floor has its own rays, below
	if (rough >= kDry || puddle <= 0) return;
	const float3 P = viewPos(float2(id) + 0.5, d);
	if (P.z < weaponZ) return;
	const float3 Pw = float3(right.w, up.w, forward.w) + right.xyz * P.x + up.xyz * P.y + forward.xyz * P.z;
	// under a ceiling, and not water of ours that lies there: 0..1
	const float ceiling = max(insideAt(roof, ceilings, Pw), notInRain(roof, Pw.xy)) * (1 - saturate(maskTex[id].x * 2));
	const float much = awake * (1 - inside * saturate(ceiling * 2));
	if (much < 0.01) return;

	// the surface's normal from the depth (a puddle is flat; the world's normal would need the camera's turn)
	const int2 i = int2(id);
	const float3 l = posAt(i - int2(1, 0)), r = posAt(i + int2(1, 0)), u = posAt(i - int2(0, 1)), b = posAt(i + int2(0, 1));
	const float3 dx = abs(r.z - P.z) < abs(P.z - l.z) ? r - P : P - l;
	const float3 dy = abs(b.z - P.z) < abs(P.z - u.z) ? b - P : P - u;
	float3 N = normalize(cross(dx, dy));
	const float3 V = normalize(P);
	if (dot(N, V) > 0) N = -N;
	const float flatness = flatWater > 0 ? smoothstep(kWet, 0.12, rough) * saturate((nWorld.z - 0.96) / 0.03) : 0;     // over to it, not all at once
	const bool still = flatness > 0.5;
	if (flatness > 0 || (ripples > 0 && rough < kWet)) {
		float3 nw = normalize(lerp(right.xyz * N.x + up.xyz * N.y + forward.xyz * N.z, float3(0, 0, 1), flatness));
		if (ripples > 0) {
			const float2 open = outsideAt(roof, ceilings, Pw);   // never inside; rings only where the rain falls
			if (open.x > 0) nw = normalize(nw + float3(slopes(Pw.xy, P.z, open.y > 0.5 ? rainNow : 0, time) * open.x * (1 - rough / kWet), 0));
		}
		N = float3(dot(nw, right.xyz), dot(nw, up.xyz), dot(nw, forward.xyz));
	}
	const float3 R = reflect(V, N);

	float2 s0, lastPx;
	const float2 hitPx = march(P, N, R, still, false, s0, lastPx);
	// a floor inside, not water that lies there (hardly any roughness): 0..1
	const float indoors = ceiling * lerp(0.5, 1, smoothstep(0.04, 0.12, rough));
	const float wetness = (rough < kWet ? 0.75 + 0.25 * (1 - rough / kWet) : 0.75 * smoothstep(kDry, kWet, rough)) * (1 - 0.5 * indoors) * much;
	if (hitPx.x < 0) {                                // nothing found: the blurred surroundings
		const float w = saturate(wetness * strength * 0.6) * puddle;
		const float4 both = over(games, softScene(lastPx * invSize, float2(0.06, 0.08)), w);
		ssrColour[o] = float4(both.rgb, 1);
		ssrSure[o] = both.a;
		return;
	}

	// the colour there in the last picture
	const float2 uv = hitPx * invSize;
	const float2 then = uv + motionTex[int2(hitPx)].xy;
	if (any(then < 0) || any(then > 1)) return;
	// rougher ground: softer, wider the further the hit is from the puddle
	const float soft = max(saturate((rough - 0.1) / (kDry - 0.1)), 0.3 * indoors);
	const float spread = min(soft * length(hitPx - s0) * 0.3, 24) * invSize.x;
	float3 colour = sceneThen.SampleLevel(linearClamp, then, 0).rgb;
	if (spread > 0.5 * invSize.x) {
		const float2 e = float2(spread, spread * size.x * invSize.y);
		colour = colour * 0.2 + 0.2 * (sceneThen.SampleLevel(linearClamp, then + e * float2(1, 1), 0).rgb +
		                               sceneThen.SampleLevel(linearClamp, then + e * float2(-1, 1), 0).rgb +
		                               sceneThen.SampleLevel(linearClamp, then + e * float2(1, -1), 0).rgb +
		                               sceneThen.SampleLevel(linearClamp, then + e * float2(-1, -1), 0).rgb);
		if (indoors > 0) {                   // five points alone showed as five pictures of a blind or a lamp
			float3 between = 0;
			[unroll] for (int k = 0; k < 8; ++k) between += 0.125 * sceneThen.SampleLevel(linearClamp, then + e * float2(cos(0.7854 * k + 0.39), sin(0.7854 * k + 0.39)) * (k & 1 ? 0.55 : 0.9), 0).rgb;
			colour = lerp(colour, between, 0.62 * saturate(indoors * 4));
		}
	}
	const float2 edge = min(uv, 1 - uv) / 0.25;
	float fade = saturate(min(edge.x, edge.y)) * saturate(R.z * 4 + 1);   // at the picture's edges, and rays coming back at us
	if (fade < 1) {                          // towards the blurred surroundings instead of the game's own
		colour = lerp(softScene(uv, float2(0.06, 0.08)), colour, fade * fade * (3 - 2 * fade));
		fade = lerp(0.6, 1, fade);
	}
	const float w = saturate(fade * wetness * strength) * puddle;
	if (w <= 0) return;
	const float4 both = over(games, colour, w);
	ssrColour[o] = float4(both.rgb, 1);
	ssrSure[o] = both.a;
}

// Is there any ground under the open sky in the picture that is wet, or where a puddle outside may lie? One point of every 8x8,
// another in each picture. While the player is inside and there is none, all of the above rests (water_rest.h).
[RootSignature(RS)]
[numthreads(8, 8, 1)]
void look(uint2 id : SV_DispatchThreadID)
{
	uint was;
	if (all((id & 7) == 0)) seen.InterlockedAdd(4, 64, was);
	const uint n = uint(picture);
	const uint2 p = id * 8 + uint2(n * 5, n * 3 + (n >> 3)) % 8;
	if (any(p >= uint2(size))) return;
	const float d = depthTex[p];
	const float4 nr = normalsTex[p];
	if (d <= 0 || nr.b * 2 - 1 < 0.8) return;
	const float3 P = viewPos(float2(p) + 0.5, d);
	if (P.z < weaponZ || (nr.a >= kDry && (flatWater <= 0 || P.z > 90))) return;
	const float3 Pw = float3(right.w, up.w, forward.w) + right.xyz * P.x + up.xyz * P.y + forward.xyz * P.z;
	if (max(insideAt(roof, ceilings, Pw), notInRain(roof, Pw.xy)) < 0.01) seen.InterlockedAdd(0, 1, was);
}

// glossier floors inside (pools.hlsl makes them smoother). A floor is no mirror: what it shows is soft, and more so the
// rougher it is. So the rays are traced for every other point across and down, into a picture of half the size, and
// floorBlend() gathers them round each point. A place where the ray found nothing gathers what is beside it, so the reflection
// is even and has no hard ends.
// which points are such a floor, and how much, says the mask that made it smoother (pools.hlsl: y the new roughness, z how
// much of it); it was asked of each point's own roughness and normal, and a floor with a pattern got a dotted reflection.

[RootSignature(RS)]
[numthreads(8, 8, 1)]
void floorTrace(uint2 id : SV_DispatchThreadID)           // out: the colour times how sure, how sure; a < 0: no floor here
{
	ssrColour[id] = float4(0, 0, 0, -1);
	const int2 p = min(int2(id) * 2 + int2(id.y & 1, 0), int2(size) - 1);
	const float d = depthTex[p];
	if (maskTex[p].z < 0.02 || d <= 0) return;
	const float3 P = viewPos(float2(p) + 0.5, d);
	const float3 nw = normalize(lerp(normalsTex[p].rgb * 2 - 1, float3(0, 0, 1), 0.9));     // the floor is flat: its small bumps only make it soft
	const float3 N = float3(dot(nw, right.xyz), dot(nw, up.xyz), dot(nw, forward.xyz)), V = normalize(P), R = reflect(V, N);
	ssrColour[id] = 0;
	float2 s0, lastPx;
	const float2 hitPx = march(P, N, R, false, true, s0, lastPx);
	if (hitPx.x < 0) return;
	const float2 uv = hitPx * invSize, then = uv + motionTex[int2(hitPx)].xy;
	if (any(then < 0) || any(then > 1)) return;
	const float2 e = 2.5 * invSize;
	float3 colour = 0;
	[unroll] for (int k = 0; k < 4; ++k) colour += 0.25 * min(sceneThen.SampleLevel(linearClamp, then + e * float2(k & 1 ? 1 : -1, k & 2 ? 1 : -1), 0).rgb, 8);
	const float2 edge = min(uv, 1 - uv) / 0.2;
	const float w = saturate(min(edge.x, edge.y)) * saturate(R.z * 4 + 1);
	ssrColour[id] = float4(colour * w, w);
}

[RootSignature(RS)]
[numthreads(8, 8, 1)]
void floorBlend(uint2 id : SV_DispatchThreadID)           // t3: what floorTrace() made
{
	if (any(id >= uint2(size))) return;
	const float2 floor_ = maskTex[id].yz;               // the new roughness, how much
	if (floor_.y < 0.02) return;
	const int2 most = int2(size + 1) / 2 - 1;
	const float t = saturate((floor_.x - 0.2) / max(floorMax - 0.2, 1e-3));
	const float wide = size.y * lerp(0.006, 0.020, t);    // in the half picture's points: 3 to 11 at 1080 rows
	float4 sum = 0, games = 0;
	float all_ = 0;
	[unroll] for (int k = 0; k < 14; ++k) {
		const float r = sqrt((k + 0.5) / 14), a = 2.399963 * k;
		const int2 q = int2(float2(id) * 0.5 + float2(cos(a), 1.7 * sin(a)) * r * wide + 0.5);     // taller than wide, as on a real floor
		if (any(q < 0) || any(q > most)) continue;
		const float4 c = sceneThen[q];
		if (c.a < 0) continue;
		const float w = 1 - 0.7 * r * r;
		sum += w * c;
		all_ += w;
		// the game's own rays are drawn by lot for each point, a hit or nothing: dots, which FSR 4 evens out only while
		// one stands still. On a glossier floor they showed. So its answers are gathered in the same way.
		const uint2 g = uint2(clamp((float2(q * 2 + int2(k & 1, (k >> 1) & 1)) + 0.5) * ssrSize * invSize, 0, ssrSize - 1));
		const float4 own = gamesAt(g);
		games += w * float4(min(own.rgb, 64) * own.a, own.a);
	}
	if (all_ <= 0) return;
	const float sure = sum.a / all_;
	const float w = saturate(sure * strength * 0.5 * (1 - 0.5 * t));
	const uint2 o = uint2(clamp((float2(id) + 0.5) * ssrSize * invSize, 0, ssrSize - 1));
	const float much = saturate(floor_.y * 2);        // over from the game's own where the glossier floor begins
	const float4 was = gamesAt(o);
	const float4 mean = over(float4(games.rgb / max(games.a, 1e-4), games.a / all_), sum.rgb / max(sum.a, 1e-4), sum.a > 0 ? w : 0);
	const float a_ = lerp(was.a, mean.a, much);
	ssrColour[o] = float4((min(was.rgb, 60000) * (was.a * (1 - much)) + mean.rgb * (mean.a * much)) / max(a_, 1e-4), 1);
	ssrSure[o] = a_;
}
