// The last step: the game's finished picture, menus and all, drawn to the whole screen.
// Sharp bicubic (a = -1) in five bilinear reads, then optional sharpening and scene colour. Built twice: with NO_FACES for
// the pictures without faces, since the face code makes the whole step slower even where it does nothing.
cbuffer Constants : register(b0)
{
	float2 step;       // game pixels per screen pixel
	float2 texel;      // 1 / the game picture's size
	float strength;    // sharpening: how much
	float overshoot;   // and how far past the colours around it a pixel may go
	float perPivot;    // scene colour, see scene_colour.h: 1 / pivot, for the whole picture (the grid below has its own)
	float vibrance;
	float3 white;
	float black;       // and how much darker, for the whole picture
	float people;      // in scene colour: 0 like the rest, 1 never darker than the game made them, .5 half way
	float vistas;      // the photo look: how much, 0 = none
	float2 vistasSize; // how much of its answer the picture fills
	float vistasHues;  // 1 its hues too, 0 only its light and how strong the colours are
};
Texture2D<float4> picture : register(t0);
SamplerState linearClamp : register(s0);
#include "faces_constants.hlsli"
Texture2DArray<float2> places : register(t1);
Texture2DArray<float4> looks : register(t2), crops : register(t3), sharps : register(t8);
ByteAddressBuffer arrived : register(t4);
Texture2D<float2> sceneGridTex : register(t6);          // 16 x 9 R16G16_FLOAT: how much darker (x), 1 / pivot (y)

Texture2D<float2> peopleTex : register(t7);             // where they are: x skin and hair, y all of them (effects\shaders\people.hlsl)

Texture2DArray<float4> vistasTex : register(t9);        // the photo look, see vistas_look.h: the slopes, the rest

float4 vs(uint i : SV_VertexID) : SV_Position
{
	return float4(float2(i == 1 ? 3 : -1, i == 2 ? -3 : 1), 0, 1);
}

float3 read(float2 uv) { return picture.SampleLevel(linearClamp, uv, 0).rgb; }

// Darks below the pivot get darker, the more the closer to black, but never all the way, so shadows keep their detail.
// How much and up to where comes from the grid, for this part of the picture.
// Grey colours get more colour than strong ones. The noise hides the steps that 8 bits would show in skies and fog.
float3 sceneColour(half3 c, float2 position)
{
	const half2 here = half2(sceneGridTex.SampleLevel(linearClamp, position * step * texel, 0));
	const half3 game = saturate(c);
	c = saturate(c) * half3(white);
	const half3 fade = saturate(half(1) - c * here.y);
	c *= c / (c + here.x * fade * fade + half(1e-4));
	const half most = max(c.r, max(c.g, c.b)), least = min(c.r, min(c.g, c.b));
	c = lerp(dot(c, half3(.299, .587, .114)), c, half(1) + half(vibrance) * (half(1) - (most - least) / max(most, half(.001))));
	[branch] if (people > 0) {
		const float2 uv = position * step * texel;
		const half2 who = half2(peopleTex.SampleLevel(linearClamp, uv, 0));
		if (who.y > half(.004)) {                    // back to the light the game gave them; the livelier colours stay
			const half3 light = half3(.2126, .7152, .0722);
			c *= half(1) + half(people) * who.y * (clamp((dot(game, light) + half(.001)) / (dot(c, light) + half(.001)), half(1), half(5)) - half(1));
			c = saturate(c);
		}
	}
	// Keep dither in FP32 so screen coordinates stay precise and black bars stay strictly 0 after UNORM8 rounding.
	const float dither = (frac(52.9829189 * frac(dot(position, float2(.06711056, .00583715)))) - .5) / 255;
	return float3(c) + dither;
}

// Livelier eyes: more contrast, whiter whites and a clearer glint, only from what is in the picture already. at: the place
// in the picture where the eyes were found; eyes: both of them there. Each eye is first measured: how light it is at its
// lightest and darkest, and how light the skin around it is. An eye is never made lighter than that skin (a glint a little
// more), so eyes that are light or lively already are left nearly as they are.
float3 eyeLight(float2 uv, float2 at, float4 eyes)
{
	const float2 across = (eyes.zw - eyes.xy) / texel, from = (at - eyes.xy) / texel, from2 = (at - eyes.zw) / texel;
	const float apart = length(across), span = max(apart, 1);
	const float2 x = across / span, y = float2(-x.y, x.x), d = dot(from, from) < dot(from2, from2) ? from : from2;
	const float2 e = float2(dot(d, x), dot(d, y)) / (span * float2(.24, .115));
	const float inside = saturate(1.5 - dot(e, e));
	if (inside <= 0) return 0;
	const float3 light = float3(.299, .587, .114);
	// Move the detected eye centre from the job's old frame (at = uv + delta) to the current frame (uv - d * texel).
	const float2 centre = uv - d * texel, ex = x * span * texel, ey = y * span * texel;
	float bright = 0, dark = 1, skin = 0, high = 0, low = 1;
	for (uint j = 0; j < 9; ++j) {
		const float2 spot = j < 5 ? float2(.08 * j - .16, 0) : float2(j & 1 ? -.08 : .08, j < 7 ? -.035 : .035);
		const float l = dot(read(centre + spot.x * ex + spot.y * ey), light);
		bright = max(bright, l);
		dark = min(dark, l);
	}
	static const float2 kSkinDirs[7] = {
		float2(1, 0), float2(.8660254, .5), float2(.5, .8660254), float2(0, 1),
		float2(-.5, .8660254), float2(-.8660254, .5), float2(-1, 0)
	};
	for (uint k = 0; k < 7; ++k) {     // below the eye and at its sides
		const float2 turn = kSkinDirs[k];
		const float l = dot(read(centre + .38 * turn.x * ex + .3 * turn.y * ey), light);
		skin += l;
		high = max(high, l);
		low = min(low, l);
	}
	skin = (skin - high - low) / 5;
	const float3 c = read(uv);
	float3 near = 0, around = 0, wide = 0;
	static const float2 kRingDirs[8] = {
		float2(1, 0), float2(.7071068, .7071068), float2(0, 1), float2(-.7071068, .7071068),
		float2(-1, 0), float2(-.7071068, -.7071068), float2(0, -1), float2(.7071068, -.7071068)
	};
	for (uint i = 0; i < 8; ++i) {
		const float2 turn = kRingDirs[i] * span * texel;
		near += read(uv + .016 * turn) / 8;
		around += (read(uv + .05 * turn) + read(uv + .1 * turn)) / 16;
		wide += read(uv + .17 * turn) / 8;
	}
	const float l = dot(c, light), mean = dot(around + wide, light) / 2, most = max(c.r, max(c.g, c.b)), least = min(c.r, min(c.g, c.b));
	const float white = saturate((l - mean) / (.25 * mean + .02)) * saturate(1.3 - 2 * (most - least) / (most + .05));
	const float glint = saturate((l - 1.7 * mean) / (mean + .02));
	const float whiten = saturate((1.1 * skin - bright) / (.2 * skin + .02)), shine = saturate((1.5 * skin - bright) / (.3 * skin + .02));
	const float deep = clamp(1.5 - 1.5 * (bright - dark) / (bright + dark + .02), .3, 1);
	float3 add = deep * (.55 * clamp(c - around, -.12, .12) + .5 * clamp(c - near, -.08, .08)) + whiten * white * (.1 * c + .1 * (l - c)) + .35 * shine * glint * c;
	const float up = dot(add, light), room = max(skin * (1.15 + .4 * glint) - l, 0);
	if (up > room) add *= room / up;
	return inside * add;
}

// What the face network and the eyes add here. Where the picture no longer looks like the one the network saw (something
// is in front, a menu, another scene), nothing is added.
float3 faces(float2 uv)
{
#ifdef NO_FACES
	return 0;
#else
	if (any(uv < region.xy) || any(uv > region.zw)) return 0;
	float3 sum = 0;
	for (uint k = 0; k < 8; ++k) {
		const float share = asfloat(arrived.Load(kShare + k * 4)), look = share * strengths[k / 4][k % 4], eye = share * eyeStrengths[k / 4][k % 4], sharp = share * sharpStrengths[k / 4][k % 4];
		if (look + eye + sharp <= 0) continue;
		const float2 at = uv + places.SampleLevel(linearClamp, float3(uv, k), 0), p = (at - boxes[k].xy) * boxes[k].zw;
		if (any(p != saturate(p))) continue;
		const float2 d = .75 / (kSize * boxes[k].zw);
		const float3 now = (read(uv - d) + read(uv + d) + read(uv + float2(d.x, -d.y)) + read(uv + float2(-d.x, d.y))) / 4;
		const float4 then = crops.SampleLevel(linearClamp, float3(p, k), 0);     // and how much of it is the head
		const float3 other = abs(saturate(now) - then.rgb);
		const float same = then.a * (1 - smoothstep(.05, .15, max(other.r, max(other.g, other.b))));
		if (look > 0) sum += look * same * looks.SampleLevel(linearClamp, float3(p, k), 0).rgb;
		if (sharp > 0) sum += sharp * same * sharps.SampleLevel(linearClamp, float3(p, k), 0).rgb;
		const float sure = eye > 0 ? eye * same * asfloat(arrived.Load(kEyes + k * 32 + 16)) : 0;
		if (sure > 0) sum += sure * eyeLight(uv, at, asfloat(arrived.Load4(kEyes + k * 32)));
	}
	return sum;
#endif
}

half3 scale(float2 position)
{
	const float a = -1.0;
	const float2 u = position * step, centre = floor(u - .5) + .5, f = u - centre, g = 1 - f;
	const float2 w0 = a * f * g * g, w3 = a * g * f * f;
	const float2 w1 = ((a + 2) * f - (a + 3)) * f * f + 1, w2 = ((a + 2) * g - (a + 3)) * g * g + 1, w = w1 + w2;
	const float2 t0 = (centre - 1) * texel, t1 = (centre + w2 / w) * texel, t3 = (centre + 2) * texel;

	// The colours and their weights in half precision: faster on the card, and more than enough for the screen. The four
	// corners are left out (their weights are small, at most about 1/45 each), and the rest is weighed up to one again.
	const half2 v = half2(w), v0 = half2(w0), v3 = half2(w3);
	const half3 middle = half3(read(t1));
	const half3 up = half3(read(float2(t1.x, t0.y))), down = half3(read(float2(t1.x, t3.y)));
	const half3 left = half3(read(float2(t0.x, t1.y))), right = half3(read(float2(t3.x, t1.y)));
	half3 result = middle * (v.x * v.y);
	result += up * (v.x * v0.y) + down * (v.x * v3.y) + left * (v0.x * v.y) + right * (v3.x * v.y);
	result /= v.x * v.y + v.x * (v0.y + v3.y) + v.y * (v0.x + v3.x);

	// Never past the colours around it: a small glint the game shows for one picture would otherwise get a brighter top
	// and a dark ring, and flash more than it does in the game's own picture.
	const half3 low = min(middle, min(min(up, down), min(left, right)));
	const half3 high = max(middle, max(max(up, down), max(left, right)));
	result = clamp(result, low, high);
	if (strength <= 0) return result;

	const half2 h = half2((1 + f) / 3);
	const half3 soft = half(.5) * (lerp(left, right, h.x) + lerp(up, down, h.y));
	const half3 margin = half(overshoot) * (high - low);
	return clamp(result + half(strength) * (result - soft), min(result, low - margin), max(result, high + margin));
}

// The photo look: each colour some stops lighter or darker, by how light this pixel is and where it is. Black stays black.
half3 photoLook(half3 colour, float2 uv)
{
	[branch] if (vistas <= 0) return colour;
	const float2 at = uv * vistasSize;
	const float3 c = saturate(float3(colour)), luma = float3(.2126, .7152, .0722);
	const float light = dot(c, luma);
	const float3 slope = vistasTex.SampleLevel(linearClamp, float3(at, 0), 0).rgb, rest = vistasTex.SampleLevel(linearClamp, float3(at, 1), 0).rgb;
	float3 to = saturate((c + .02) * exp2(vistas * (slope * (log2(light + .02) + 3) + rest)) - .02);
	if (vistasHues <= 0) {
		const float lightTo = dot(to, luma);
		const float3 own = c - light;
		to = saturate(lightTo + own * min(length(to - lightTo) / (length(own) + .02), 1.6));
	}
	return half3(to * saturate(light * 200));
}

half3 scaled(float2 position) { const float2 uv = position * step * texel; return photoLook(scale(position) + half3(faces(uv)), uv); }
float4 ps(float4 position : SV_Position) : SV_Target { return float4(scaled(position.xy), 1); }
float4 ps_colour(float4 position : SV_Position) : SV_Target { return float4(sceneColour(scaled(position.xy), position.xy), 1); }
float4 ps_only_colour(float4 position : SV_Position) : SV_Target { return float4(sceneColour(photoLook(half3(picture.Load(int3(position.xy, 0)).rgb) + half3(faces(position.xy * texel)), position.xy * texel), position.xy), 1); }
