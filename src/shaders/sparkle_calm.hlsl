// The game's picture, copied for FSR 4. Six things are mended on the way.
//
// A point that is not a number, or endless, gets the mean of its whole neighbours: the game sends a few now and then (20
// in one picture in a benchmark), and FSR 4 makes of them a white patch that grows for a tenth of a second.
//
// A broken line: the game sends now and then a row of points one point high, mostly on the edge of a block of
// 16, in pure colours and thousands of times lighter than white, at the top edge of things against the sky, in one picture
// only. The game's glow after FSR 4 makes a flash of each. A point lighter than kLineLight times white and kLineAbove times
// lighter than both points above and below it, or both beside it, gets their mean. Light that is that much lighter than
// white and one point thin is not found in the game's pictures otherwise; the sun on a wall is a patch.
//
// Tile-seam borders and skin smears: on Adreno, Cyberpunk's 16x16 tile-edge
// corruption also shows up just below kLineLight (400-1500x) on all four 16-pixel borders (y % 16 in {0, 15}, x % 16 in
// {0, 15}), and on skin Cyberpunk's depth-scaled separable subsurface scattering smears a single seam spike inward into a
// comb pattern whose width scales with distance to the camera plus vertical/horizontal spill across curved silhouette
// edges where the seam pixel itself lies outside the skin.
//
// To avoid per-pixel divergent seam searches across bright moving regions, seam_scan first inspects only the
// 16-pixel tile-seam borders, packs valid anchor pixels into a per-line bitmask (seamBits) via groupshared bit-packing,
// stamps reachable 16x16 tiles (seamTiles) with the monotonic frameId, and sets a ping-ponged non-empty flag (seamFlag).
// The full-frame copy pass (main / mend) reads seamFlag once: when zero (almost all frames), all seam, motion and previous-
// frame reads are skipped completely. When non-zero, only bright jumping pixels inside tagged tiles walk the set bits in
// seamBits using reversebits + firstbitlow in the exact original priority order (bit-identical output, no anchor count cap).
//
// A sudden spot: small spots of a few points in layers of pure colours, mostly on the edges of skin, in one to
// three pictures, hundreds of times lighter than white (the same error, spread by the game's light under the skin). A point
// lighter than kSuddenLight times white and kSudden times lighter than every point around the place it was in the picture
// before (the game's UV motion scaled to pixels tells where) gets that place's colour from the picture before, up to
// kSuddenPictures in a row in the same place: a light that is really new comes so at most that many pictures late. Only
// spots: where the points kSuddenRing out on any side are as light, it is a big light, and left as it is.
//
// The last columns: when the picture is not whole blocks of 8 wide, the game leaves rubbish in the last, cut block,
// in pure colours and up to 2400 times lighter than white (854x480 in the benchmark: columns 848 to 853 beside the puddle).
// Of those points, at most seven to the right, one that is far lighter in any colour than all in the last two whole columns
// beside it gets the colour of the last whole column.
//
// Edge sparks (with the Glint fix on or calm): where something ends, on a bald head against a wall, a few points light up in
// one picture only. Hardware coarse shading makes many of them (the effects keep it away from there), the game some
// of its own. Near a jump in depth no point may be lighter than both what lay around its place in the picture before and the ring
// around it, by more than a step to the eye. What is still there after kEdgePictures pictures is real, and is let through.
//
// Glint fix "calm" (the entry point main; mend has only the above): each small spot, one or two points wide, that
// is lighter than white and far lighter than the ring of points around it, is brought down.
cbuffer Constants : register(b0) { uint4 constants[32]; };     // [4].z: 1 when no previous picture; [31].x: seamFrame (>= 1)
Texture2D<float4> game : register(t0);
Texture2D<float> exposure : register(t1);                      // FSR 4's, of the picture before: 1 is about white
Texture2D<float4> before : register(t2);                       // the picture before as it was mended; a: how many pictures in a row it was held
Texture2D<float4> motion : register(t3);                       // the game's UV motion: how far each point is from where it was in the picture before
Texture2D<float> depth : register(t4);                         // the game's, nearer is more; without one it reads 0 and there are no edges
RWTexture2D<float4> calm : register(u0);
RWTexture2D<float4> kept : register(u1);                       // this picture as it is mended, for the next one
#ifdef BLINK_WATCH
RWByteAddressBuffer watch : register(u2);                      // blink_watch.hlsl: 12 broken points, 28 broken lines/seams, 56 sudden spots, 60 lightest, 64 edge sparks
#define WATCH_ADD(off, val) watch.InterlockedAdd((off), (val))
#define WATCH_MAX(off, val) watch.InterlockedMax((off), (val))
#else
#define WATCH_ADD(off, val)
#define WATCH_MAX(off, val)
#endif
RWByteAddressBuffer seamFlag : register(u3);                   // 2 uints (ping-pong by seamFrame & 1): 0 = no valid anchors this frame
RWByteAddressBuffer seamBits : register(u4);                   // 1 bit per seam-border pixel, row = lineIdx, stride = ceil(max(w,h)/32) uints
RWByteAddressBuffer seamTiles : register(u5);                  // 1 uint per 16x16 tile, tagged with seamFrame

static const uint kMaxSeamDim = 4096u;
static const float kWhite = 2;
static const float kAbove = 4;
static const float kLineLight = 1500;
static const float kLineAbove = 16;
static const float kEdgeLight = 64;
static const float kEdgeAbove = 8;
static const float kEdgeRawFloor = 12;
static const float kSeamRawFloor = 1;
static const float kSeamToothLight = 1.5;
static const float kSeamAnchorRaw = 2;
static const float kSeamLight = 6;
static const float kSeamAbove = 6;
static const float kSeamJump = 3.5;
static const float kSeamAnchorJump = 4;
static const float kSeamPictures = 16;
static const float kSuddenLight = 1500;
static const float kSudden = 8;
static const float kSuddenPictures = 3;
static const int kSuddenRing = 6;
static const float kEdgeStep = .07;                            // in the root of the light, about 18 of 255 on the screen
static const float kEdgePictures = 2;
static const float kEdgeDepth = 1.12;

bool broken(float3 c) { return any((asuint(c) & 0x7f800000u) == 0x7f800000u); }     // all ones: not a number, or endless
float lightOf(float3 c) { return broken(c) ? 0 : max(max(c.r, c.g), max(c.b, 0)); }
float3 safeMean(float3 a, float3 b) { return broken(a) ? (broken(b) ? 0 : b) : broken(b) ? a : (a + b) * .5; }
float2 safeMotion(int2 p)
{
	const float2 mv = motion[p].xy;
	return any((asuint(mv) & 0x7f800000u) == 0x7f800000u) ? 0 : mv;
}
float seamLight(int2 p, float scale, out bool isBroken)
{
	const float3 rgb = game[p].rgb;
	isBroken = broken(rgb);
	return isBroken ? 1e4 : lightOf(rgb) * scale;
}
// True iff curL <= jump * max(prevMax3x3(center), 0.25), checking the already-loaded center first with early exit.
bool matchedPrev3x3(int2 center, float3 centerRgb, float curL, float jump, float scale, int2 last)
{
	if (curL <= jump * 0.25 || curL <= jump * (lightOf(centerRgb) * scale)) return true;
	[unroll] for (int y = -1; y <= 1; ++y) {
		[unroll] for (int x = -1; x <= 1; ++x) {
			if (x == 0 && y == 0) continue;
			if (curL <= jump * (lightOf(before[clamp(center + int2(x, y), 0, last)].rgb) * scale)) return true;
		}
	}
	return false;
}
uint seamLineCounts(int wi, int hi, out uint vPos, out uint vNeg, out uint hPos, out uint hNeg)
{
	vPos = wi >= 18 ? uint((wi - 2) / 16) : 0u;
	vNeg = wi >= 17 ? uint((wi - 17) / 16 + 1) : 0u;
	hPos = hi >= 18 ? uint((hi - 2) / 16) : 0u;
	hNeg = hi >= 17 ? uint((hi - 17) / 16 + 1) : 0u;
	return vPos + vNeg + hPos + hNeg;
}

groupshared uint gSeamBits[2];

[numthreads(64, 1, 1)]
void seam_scan(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint3 id : SV_DispatchThreadID)
{
	if (gtid.x < 2u) gSeamBits[gtid.x] = 0u;
	GroupMemoryBarrierWithGroupSync();

	uint w, h;
	game.GetDimensions(w, h);
	const bool inBounds = w <= kMaxSeamDim && h <= kMaxSeamDim;
	const int wi = int(w), hi = int(h);
	uint vPos, vNeg, hPos, hNeg;
	const uint totalLines = inBounds ? seamLineCounts(wi, hi, vPos, vNeg, hPos, hNeg) : 0u;
	const uint lineIdx = id.y;
	bool valid = false;
	bool horizSeam = false;
	int dir = 1;
	int aP = 0, pSize = 0, tSize = 0;
	const int aT = int(id.x);
	if (lineIdx < totalLines) {
		if (lineIdx < vPos) {
			aP = int(lineIdx + 1u) * 16;
		} else if (lineIdx < vPos + vNeg) {
			dir = -1;
			aP = int(lineIdx - vPos) * 16 + 15;
		} else if (lineIdx < vPos + vNeg + hPos) {
			horizSeam = true;
			aP = int(lineIdx - vPos - vNeg + 1u) * 16;
		} else {
			horizSeam = true;
			dir = -1;
			aP = int(lineIdx - vPos - vNeg - hPos) * 16 + 15;
		}
		tSize = horizSeam ? wi : hi;
		pSize = horizSeam ? hi : wi;
		if (aT < tSize && aP > 0 && aP < pSize - 1) {
			const float scale = exposure.Load(int3(0, 0, 0));
			const int2 anchorPos = horizSeam ? int2(aT, aP) : int2(aP, aT);
			bool aBroken;
			const float p0 = seamLight(anchorPos, scale, aBroken);
			if (aBroken || (p0 > kSeamAnchorRaw * scale && p0 >= kSeamLight)) {
				bool outBroken;
				const float outL = seamLight(horizSeam ? int2(aT, aP - dir) : int2(aP - dir, aT), scale, outBroken);
				if (!outBroken && p0 > kSeamAbove * max(outL, 0.25)) {
					const int2 last = int2(wi, hi) - 1;
					const float2 dims = float2(w, h);
					const int2 aWas = int2(floor(float2(anchorPos) + 0.5 + safeMotion(anchorPos) * dims));
					const float4 aThere = before[clamp(aWas, 0, last)];
					if (aThere.a < kSeamPictures && (aBroken || !matchedPrev3x3(aWas, aThere.rgb, p0, kSeamAnchorJump, scale, last))) {
						float m1 = 1e9, m2 = 1e9, m3 = 1e9, kmax = 0;
						int nin = 0;
						[loop] for (int k = 1; k <= 16; ++k) {
							const int kp = aP + k * dir;
							if (kp < 0 || kp >= pSize) break;
							const float3 rgb = game[horizSeam ? int2(aT, kp) : int2(kp, aT)].rgb;
							if (broken(rgb)) continue;
							const float v = lightOf(rgb) * scale;
							++nin;
							kmax = max(kmax, v);
							if (v < m1) { m3 = m2; m2 = m1; m1 = v; }
							else if (v < m2) { m3 = m2; m2 = v; }
							else if (v < m3) { m3 = v; }
						}
						const float cleanFloor = max(m3, 0.25);
						if (nin >= 6 && p0 > kSeamAbove * cleanFloor && kmax > 2.5 * cleanFloor) valid = true;
					}
				}
			}
		}
	}
	if (valid) {
		InterlockedOr(gSeamBits[gtid.x >> 5], 1u << (gtid.x & 31u));
		const uint frameId = constants[31].x;
		const int maxDist = clamp(int(h / 20u), 16, 47);
		const int maxDy = clamp((maxDist * 3) / 4, 12, 32);
		const int maxPrimary = horizSeam ? maxDy : maxDist;
		const int maxTangent = horizSeam ? min(maxDist, 32) : maxDy;
		const int pMin = max(0, dir > 0 ? aP : aP - maxPrimary);
		const int pMax = min(pSize - 1, dir > 0 ? aP + maxPrimary : aP);
		const int tMin = max(0, aT - maxTangent);
		const int tMax = min(tSize - 1, aT + maxTangent);
		const int xMin = (horizSeam ? tMin : pMin) >> 4;
		const int xMax = (horizSeam ? tMax : pMax) >> 4;
		const int yMin = (horizSeam ? pMin : tMin) >> 4;
		const int yMax = (horizSeam ? pMax : tMax) >> 4;
		const uint tilesX = (w + 15u) >> 4;
		[loop] for (int ty = yMin; ty <= yMax; ++ty)
			[loop] for (int tx = xMin; tx <= xMax; ++tx)
				seamTiles.Store((uint(ty) * tilesX + uint(tx)) * 4u, frameId);
	}
	GroupMemoryBarrierWithGroupSync();
	if (lineIdx < totalLines && gtid.x < 2u) {
		const uint strideWords = (max(w, h) + 31u) >> 5;
		const uint wordIdx = gid.x * 2u + gtid.x;
		if (wordIdx < strideWords) {
			const uint bits = gSeamBits[gtid.x];
			seamBits.Store((lineIdx * strideWords + wordIdx) * 4u, bits);
			if (gtid.x == 0u && (bits | gSeamBits[1]) != 0u) seamFlag.Store((constants[31].x & 1u) * 4u, 1u);
		}
	}
}

bool checkVerifiedAnchor(int aP, int aT, int dir, int pCoord, int dist, float curL, float scale,
	bool horizSeam, int pSize, int2 last, float2 dims, out float3 cleanRgb, out float anchorAge)
{
	cleanRgb = 0;
	anchorAge = 0;
	const int2 anchorPos = horizSeam ? int2(aT, aP) : int2(aP, aT);
	bool aBroken;
	const float p0 = seamLight(anchorPos, scale, aBroken);
	if (curL > p0 * 1.1) return false;
	if (dist > 0) {
		bool colBroken;
		const float colL = seamLight(horizSeam ? int2(aT, pCoord) : int2(pCoord, aT), scale, colBroken);
		if (colL < 0.5 * curL) return false;
	}
	float m1 = 1e9, m2 = 1e9, m3 = 1e9;
	float3 r1 = 0, r2 = 0, r3 = 0;
	[loop] for (int k = 1; k <= 16; ++k) {
		const int kp = aP + k * dir;
		if (kp < 0 || kp >= pSize) break;
		const float3 rgb = game[horizSeam ? int2(aT, kp) : int2(kp, aT)].rgb;
		if (broken(rgb)) continue;
		const float v = lightOf(rgb) * scale;
		if (v < m1) { m3 = m2; r3 = r2; m2 = m1; r2 = r1; m1 = v; r1 = rgb; }
		else if (v < m2) { m3 = m2; r3 = r2; m2 = v; r2 = rgb; }
		else if (v < m3) { m3 = v; r3 = rgb; }
	}
	const float cleanFloor = max(m3, 0.25);
	if (curL <= 2.0 * cleanFloor) return false;
	if (dist > 4) {
		const int gapLim = min(dist, clamp((dist + 1) / 2, 4, 16));
		bool foundPrev = false;
		[loop] for (int g = 1; g <= gapLim; ++g) {
			const int gp = pCoord - g * dir;
			bool gb;
			if (seamLight(horizSeam ? int2(aT, gp) : int2(gp, aT), scale, gb) > 2.5 * cleanFloor) {
				foundPrev = true;
				break;
			}
		}
		if (!foundPrev) return false;
	}
	const int2 aWas = int2(floor(float2(anchorPos) + 0.5 + safeMotion(anchorPos) * dims));
	cleanRgb = r3;
	anchorAge = before[clamp(aWas, 0, last)].a;
	return true;
}

bool findSeamAxis(int2 at, float curL, float scale, bool horizSeam, int maxPrimary, int maxTangent,
	int2 last, float2 dims, uint posBase, uint negBase, uint strideWords, out float3 cleanRgb, out float anchorAge)
{
	cleanRgb = 0;
	anchorAge = 0;
	const int pCoord = horizSeam ? at.y : at.x;
	const int tCoord = horizSeam ? at.x : at.y;
	const int pSize = (horizSeam ? last.y : last.x) + 1;
	const int tSize = (horizSeam ? last.x : last.y) + 1;
	const int base0 = pCoord - (pCoord & 15);
	const uint wi = uint(tCoord) >> 5;
	const uint bi = uint(tCoord) & 31u;
	const uint availR = min(uint(maxTangent), uint(tSize - 1 - tCoord));
	const uint availL = min(uint(maxTangent), uint(tCoord));
	const uint maskR = availR == 0u ? 0u : (availR >= 32u ? 0xffffffffu : ((1u << availR) - 1u));
	const uint maskL = availL == 0u ? 0u : (availL >= 32u ? 0xffffffffu : ((1u << availL) - 1u));
	int iso = -1;
	[loop] for (int dir = 1; dir >= -1; dir -= 2) {
		[loop] for (int step = 0; step <= 2; ++step) {
			const int aP = dir == 1 ? (base0 - step * 16) : (base0 + 15 + step * 16);
			const int dist = (pCoord - aP) * dir;
			if (dist < 0 || dist > maxPrimary || aP <= 0 || aP >= pSize - 1) continue;
			const uint lineIdx = dir == 1 ? (posBase + uint((aP >> 4) - 1)) : (negBase + uint(aP >> 4));
			const uint lineOff = lineIdx * strideWords;
			const uint wCur = seamBits.Load((lineOff + wi) * 4u);
			const uint wPrev = (availL > bi && wi > 0u) ? seamBits.Load((lineOff + wi - 1u) * 4u) : 0u;
			const uint wNext = (availR > 31u - bi && wi + 1u < strideWords) ? seamBits.Load((lineOff + wi + 1u) * 4u) : 0u;
			const bool hasZero = ((wCur >> bi) & 1u) != 0u;
			const uint right = ((bi == 31u ? 0u : (wCur >> (bi + 1u))) | (wNext << (31u - bi))) & maskR;
			const uint leftRaw = (bi == 0u ? 0u : (wCur << (32u - bi))) | (wPrev >> bi);
			const uint left = reversebits(leftRaw) & maskL;
			uint both = left | right;
			if (!hasZero && both == 0u) continue;
			if (dist >= 4) {
				if (iso < 0) {
					float nmin = curL;
					[unroll] for (int o = -2; o <= 2; ++o) {
						if (o == 0) continue;
						const int np = pCoord + o;
						if (np >= 0 && np < pSize) {
							bool nb;
							nmin = min(nmin, seamLight(horizSeam ? int2(tCoord, np) : int2(np, tCoord), scale, nb));
						}
					}
					iso = (nmin < 0.35 * curL) ? 1 : 0;
				}
				if (iso == 0) continue;
			}
			if (hasZero && checkVerifiedAnchor(aP, tCoord, dir, pCoord, dist, curL, scale, horizSeam, pSize, last, dims, cleanRgb, anchorAge)) return true;
			while (both != 0u) {
				const uint k = firstbitlow(both);
				const uint bit = 1u << k;
				both ^= bit;
				const int dt = int(k + 1u);
				if ((left & bit) != 0u && checkVerifiedAnchor(aP, tCoord - dt, dir, pCoord, dist, curL, scale, horizSeam, pSize, last, dims, cleanRgb, anchorAge)) return true;
				if ((right & bit) != 0u && checkVerifiedAnchor(aP, tCoord + dt, dir, pCoord, dist, curL, scale, horizSeam, pSize, last, dims, cleanRgb, anchorAge)) return true;
			}
		}
	}
	return false;
}

void copy(uint2 at, bool spots)
{
	uint w, h;
	calm.GetDimensions(w, h);
	const uint frameId = constants[31].x;
	if (at.x == 0u && at.y == 0u) seamFlag.Store(((frameId ^ 1u) & 1u) * 4u, 0u);     // clear next frame's ping-pong flag
	if (at.x >= w || at.y >= h) return;
	const int2 last = int2(w, h) - 1;
	float4 c = game[at];
	const uint wholeWide = w & ~7u;
	[branch] if (at.x >= wholeWide && wholeWide >= 8u) {
		float3 most = -1;
		for (int y = -1; y <= 1; ++y)
			for (int x = 1; x <= 2; ++x) {
				const float3 n = game[int2(int(wholeWide) - x, clamp(int(at.y) + y, 0, last.y))].rgb;
				if (!broken(n)) most = max(most, n);
			}
		if (most.r >= 0 && (broken(c.rgb) || any(c.rgb > most * 2))) {
			const float3 beside = game[int2(int(wholeWide) - 1, at.y)].rgb;
			c.rgb = broken(beside) ? most : beside;
		}
	}
	if (broken(c.rgb)) {
		float3 sum = 0;
		float whole = 0;
		for (int y = -1; y <= 1; ++y)
			for (int x = -1; x <= 1; ++x) {
				const float3 n = game[clamp(int2(at) + int2(x, y), 0, last)].rgb;
				if ((x != 0 || y != 0) && !broken(n)) {
					sum += n;
					whole += 1;
				}
			}
		c.rgb = whole > 0 ? sum / whole : 0;
		WATCH_ADD(12, 1);
	}
	const float scale = exposure.Load(int3(0, 0, 0));
	const uint tx = at.x & 15u, ty = at.y & 15u;
	float4 keep = float4(c.rgb, 0);
	bool mendedSeam = false;
	const bool anySeam = constants[4].z == 0 && w <= kMaxSeamDim && h <= kMaxSeamDim && seamFlag.Load((frameId & 1u) * 4u) != 0u;
	[branch] if (anySeam) {
		const float raw0 = lightOf(c.rgb), curL0 = raw0 * scale;
		[branch] if (raw0 > kSeamRawFloor && curL0 > kSeamToothLight) {
			const uint tilesX = (w + 15u) >> 4;
			[branch] if (seamTiles.Load(((at.y >> 4) * tilesX + (at.x >> 4)) * 4u) == frameId) {
				const float2 dims = float2(w, h);
				const int2 pWas = clamp(int2(floor(float2(at) + 0.5 + safeMotion(int2(at)) * dims)), 0, last);
				const float4 pThere = before[pWas];
				[branch] if (pThere.a < kSeamPictures && !matchedPrev3x3(pWas, pThere.rgb, curL0, kSeamJump, scale, last)) {
					uint vPos, vNeg, hPos, hNeg;
					seamLineCounts(int(w), int(h), vPos, vNeg, hPos, hNeg);
					const uint strideWords = (max(w, h) + 31u) >> 5;
					const int maxDist = clamp(int(h / 20u), 16, 47);
					const int maxDy = clamp((maxDist * 3) / 4, 12, 32);
					float3 cleanRgb = 0;
					float anchorAge = 0;
					if (findSeamAxis(int2(at), curL0, scale, false, maxDist, maxDy, last, dims, 0u, vPos, strideWords, cleanRgb, anchorAge)
						|| findSeamAxis(int2(at), curL0, scale, true, maxDy, min(maxDist, 32), last, dims, vPos + vNeg, vPos + vNeg + hPos, strideWords, cleanRgb, anchorAge)) {
						const float pThereL = lightOf(pThere.rgb) * scale;
						if (!broken(pThere.rgb) && pThereL < 0.5 * curL0) c.rgb = pThere.rgb;
						else c.rgb = cleanRgb;
						keep = float4(c.rgb, max(pThere.a, anchorAge) + 1.0);
						WATCH_ADD(28, 1);
						mendedSeam = true;
					}
				}
			}
		}
	}

	const float raw = lightOf(c.rgb), lightest = raw * scale;
	const bool isRowEdge = (ty == 15u || ty == 0u);
	const bool isColEdge = (tx == 15u || tx == 0u);
	if (!mendedSeam) {
		if (lightest > kLineLight) {                 // a broken line, across or up and down?
			const float3 up = game[clamp(int2(at) + int2(0, -1), 0, last)].rgb, down = game[clamp(int2(at) + int2(0, 1), 0, last)].rgb;
			const float3 left = game[clamp(int2(at) + int2(-1, 0), 0, last)].rgb, right = game[clamp(int2(at) + int2(1, 0), 0, last)].rgb;
			const float across = max(lightOf(up), lightOf(down)) * scale, beside = max(lightOf(left), lightOf(right)) * scale;
			const bool lineAcross = lightest > kLineAbove * across, lineDown = lightest > kLineAbove * beside;
			if (lineAcross || lineDown) {
				const bool useV = lineAcross && (!lineDown || across <= beside);
				c.rgb = useV ? safeMean(up, down) : safeMean(left, right);
				WATCH_ADD(28, 1);
			} else if (raw > kEdgeRawFloor) {
				if (isRowEdge && lightest > kEdgeAbove * across) {
					c.rgb = safeMean(up, down);
					WATCH_ADD(28, 1);
				} else if (isColEdge && lightest > kEdgeAbove * beside) {
					c.rgb = safeMean(left, right);
					WATCH_ADD(28, 1);
				}
			}
		} else if ((isRowEdge || isColEdge) && raw > kEdgeRawFloor && lightest > kEdgeLight) {
			bool mended = false;
			if (isRowEdge) {
				const float3 up = game[clamp(int2(at) + int2(0, -1), 0, last)].rgb, down = game[clamp(int2(at) + int2(0, 1), 0, last)].rgb;
				if (lightest > kEdgeAbove * max(lightOf(up), lightOf(down)) * scale) {
					c.rgb = safeMean(up, down);
					WATCH_ADD(28, 1);
					mended = true;
				}
			}
			if (!mended && isColEdge) {
				const float3 left = game[clamp(int2(at) + int2(-1, 0), 0, last)].rgb, right = game[clamp(int2(at) + int2(1, 0), 0, last)].rgb;
				if (lightest > kEdgeAbove * max(lightOf(left), lightOf(right)) * scale) {
					c.rgb = safeMean(left, right);
					WATCH_ADD(28, 1);
				}
			}
		}
		keep = float4(c.rgb, 0);
	}

	const float now = lightOf(c.rgb) * scale;
	if (!mendedSeam && constants[4].z == 0 && now > kSuddenLight) {
		const int2 was = int2(floor(float2(at) + .5 + safeMotion(int2(at)) * float2(w, h)));
		float most = 0, around = 0;
		for (int y = -1; y <= 1; ++y)
			for (int x = -1; x <= 1; ++x) {
				most = max(most, lightOf(before[clamp(was + int2(x, y), 0, last)].rgb) * scale);
				if (x != 0 || y != 0) around = max(around, lightOf(game[clamp(int2(at) + kSuddenRing * int2(x, y), 0, last)].rgb) * scale);
			}
		const float4 there = before[clamp(was, 0, last)];
		if (now > kSudden * max(most, 1) && now > kSudden * around && there.a < kSuddenPictures) {
			c.rgb = there.rgb;
			keep = float4(there.rgb, there.a + 1);
			WATCH_ADD(56, 1);
			WATCH_MAX(60, asuint(now));              // the same order as the numbers, for those not below zero
		}
	}
	else if (!mendedSeam && constants[4].z == 0 && constants[6].z != 0u && now > kEdgeStep * kEdgeStep) {      // the cheap questions first: nearly all points stop at the first
		const float root = sqrt(now) - kEdgeStep;
		const float highest = root * root;               // so light may nothing near it be, or it is no spark
		const int2 was = int2(floor(float2(at) + .5 + safeMotion(int2(at)) * float2(w, h)));
		const float4 there = before[clamp(was, 0, last)];
		[branch] if (lightOf(there.rgb) * scale < highest) {
			float most = 0, age = 0;
			[unroll] for (int y = -1; y <= 1; ++y)
				[unroll] for (int x = -1; x <= 1; ++x) {
					const float4 n = before[clamp(was + int2(x, y), 0, last)];
					most = max(most, lightOf(n.rgb) * scale);
					age = max(age, n.a);
				}
			[branch] if (most < highest && age < kEdgePictures) {
				[loop] for (int i = -3; i < 3 && most < highest; ++i) {      // the ring 3 points out, a corner on each of its sides at a time
					most = max(most, lightOf(game[clamp(int2(at) + int2(i, -3), 0, last)].rgb) * scale);
					most = max(most, lightOf(game[clamp(int2(at) + int2(3, i), 0, last)].rgb) * scale);
					most = max(most, lightOf(game[clamp(int2(at) + int2(-i, 3), 0, last)].rgb) * scale);
					most = max(most, lightOf(game[clamp(int2(at) + int2(-3, -i), 0, last)].rgb) * scale);
				}
				[branch] if (most < highest) {
					float nearest = 0, farthest = 1e9;
					[unroll] for (int v = -2; v <= 2; ++v)
						[unroll] for (int u = -2; u <= 2; ++u) {
							const float d = depth[clamp(int2(at) + int2(u, v), 0, last)];
							nearest = max(nearest, d);
							farthest = min(farthest, d);
						}
					if (nearest > farthest * kEdgeDepth) {
						c.rgb *= most / now;     // no lighter than the lightest around it: with the step left on, it was still seen
						keep = float4(c.rgb, age + 1);
						WATCH_ADD(64, 1);
					}
				}
			}
		}
	}
	kept[at] = keep;
	if (spots) {
		const float centre = lightOf(c.rgb) * scale;
		if (centre > kWhite) {                       // only then the ring is looked at: two points out on every side
			float ring = 0;
			for (int i = -2; i <= 2; ++i) {
				ring = max(ring, lightOf(game[clamp(int2(at) + int2(i, -2), 0, last)].rgb));
				ring = max(ring, lightOf(game[clamp(int2(at) + int2(i, 2), 0, last)].rgb));
			}
			for (int j = -1; j <= 1; ++j) {
				ring = max(ring, lightOf(game[clamp(int2(at) + int2(-2, j), 0, last)].rgb));
				ring = max(ring, lightOf(game[clamp(int2(at) + int2(2, j), 0, last)].rgb));
			}
			const float limit = max(kWhite, kAbove * ring * scale);
			if (centre > limit) c.rgb *= limit / centre;
		}
	}
	calm[at] = c;
}

[numthreads(16, 8, 1)]
void main(uint2 at : SV_DispatchThreadID) { copy(at, true); }

[numthreads(16, 8, 1)]
void mend(uint2 at : SV_DispatchThreadID) { copy(at, false); }
