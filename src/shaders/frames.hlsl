// the picture between two of the game's, in place of AMD's own (frames.cpp). Tried on films from the game against the
// picture that really was there: as good as AMD's within a few tenths of a dB, for less than a third of the time.
// colour1 and moved1: the picture now, with its motion (uv, to where everything was in the one before) and depth (near is large).
// colour0 and moved0: the one before. The movement of the one before is not used: it is of the time before that, and people who
// moved unevenly came twice.
Texture2D<float4> colour1 : register(t0);
Texture2D<float4> colour0 : register(t1);
Texture2D<float4> moved1 : register(t2);
Texture2D<float4> moved0 : register(t3);
Texture2D<float4> tiles : register(t4);
Texture2D<float4> hudless : register(t5);
Texture2D<float2> gameMotion : register(t6);
Texture2D<float> gameDepth : register(t7);
Texture2D<float4> around : register(t8);        // 3x2 points a tile: (alike all round, how many, the furthest depth), (its movement, the first), then two movements a point
RWTexture2D<float4> output : register(u0);
RWTexture2D<float4> kept : register(u1);
SamplerState smooth : register(s0);
SamplerState exact : register(s1);
cbuffer Constants : register(b0) { float2 size, small, motionScale; uint hasHudless, first; };
static const int kTile = 16;

// the game's motion and depth, kept for this picture and the next: the game uses its own textures again before we need them
[numthreads(8, 8, 1)]
void keep(uint2 p : SV_DispatchThreadID)
{
	output[p] = float4(gameMotion[p] * motionScale, gameDepth[p], 0);
}

// for every 16x16 points, where the nearest thing is (xy) and the furthest (zw); -1 - x: all of it moves alike
[numthreads(8, 8, 1)]
void find(uint2 id : SV_DispatchThreadID)
{
	float nearest = -1, furthest = 1e9;
	float2 n = 0, f = 0, least = 1e9, most = -1e9;
	[loop] for (int y = 1; y < kTile; y += 3)
		[loop] for (int x = 1; x < kTile; x += 3) {
			const int2 p = min(int2(id) * kTile + int2(x, y), int2(small) - 1);
			const float3 m = moved1[p].xyz;
			if (m.z > nearest) nearest = m.z, n = p;
			if (m.z < furthest) furthest = m.z, f = p;
			least = min(least, m.xy);
			most = max(most, m.xy);
		}
	output[id] = float4(all((most - least) * size < 1) ? -1 - n.x : n.x, n.y, f);
}

// once for a tile what each of its points looked up before: are all tiles round it alike, what is furthest, and which
// movements there are. The same picture to the last bit, for less than half of the time.
[numthreads(8, 8, 1)]
void gather(uint2 id : SV_DispatchThreadID)
{
	const int2 t = int2(id), last = int2(small + kTile - 1) / kTile - 1;
	const float4 own = tiles[t];
	bool same = own.x < 0;
	float3 far = moved1[int2(own.zw)].xyz;
	const float2 ownMotion = far.xy;
	float2 list[10];
	int count = 0;
	[loop] for (int i = 0; i < 9; ++i) {
		const float4 there = tiles[clamp(t + int2(i % 3 - 1, i / 3 - 1) * 2, 0, last)];
		const float3 f = moved1[int2(there.zw)].xyz;
		const float2 e = (f.xy - ownMotion) * size, m = moved1[int2(there.x < 0 ? -1 - there.x : there.x, there.y)].xy;
		same = same && there.x < 0 && dot(e, e) < 9;
		if (f.z < far.z * .7) far = f;
		bool known = false;
		[loop] for (int k = 0; k < count; ++k) { const float2 d = (list[k] - m) * size; known = known || dot(d, d) == 0; }
		if (!known) list[count++] = m;
	}
	const uint2 o = id * uint2(3, 2);
	output[o] = float4(same, count, far.z, 0);
	output[o + uint2(1, 0)] = float4(far.xy, list[0]);
	[loop] for (int j = 1; j < count; j += 2) output[o + uint2((j / 2 + 2) % 3, (j / 2 + 2) / 3)] = float4(list[j], j + 1 < count ? list[j + 1] : float2(0, 0));
}

bool inside(float2 q) { return all(q > 0) && all(q < 1); }
bool alike(float a, float b) { return a < b * 1.35 + 1e-5 && b < a * 1.35 + 1e-5; }
float3 now(float2 uv) { return hasHudless ? hudless.SampleLevel(smooth, uv, 0).rgb : colour1.SampleLevel(smooth, uv, 0).rgb; }
// is everything just beside the place as far away? if not, the finer picture may show the other thing there
float clean(Texture2D<float4> moved, float2 p, float z)
{
	const float2 o = 1.25 / small;
	return alike(moved.SampleLevel(exact, p + o, 0).z, z) && alike(moved.SampleLevel(exact, p - o, 0).z, z) &&
		alike(moved.SampleLevel(exact, p + float2(o.x, -o.y), 0).z, z) && alike(moved.SampleLevel(exact, p + float2(-o.x, o.y), 0).z, z) ? 1 : .03;
}
struct Best { float2 m; float z; bool found; };
void consider(float2 uv, float2 m, inout Best b)     // does something there now come past here, with this movement? the nearest wins
{
	const float2 a = uv - m * .5;
	if (!inside(a)) return;
	const float3 there = moved1.SampleLevel(exact, a, 0).xyz;
	const float2 e = (there.xy - m) * size, far = m * size;
	if (dot(e, e) < 4 + .01 * dot(far, far) && (!b.found || there.z > b.z * 1.02)) b.m = m, b.z = there.z, b.found = true;
}
float3 between(float2 uv)
{
	const int2 o = int2(uv * small) / kTile * int2(3, 2);
	const float4 head = around[o], first1 = around[o + int2(1, 0)];
	const float3 far = float3(first1.xy, head.z);
	const bool same = head.x > 0;
	Best b;
	b.m = 0, b.z = 0, b.found = false;
	[branch] if (same) {                             // nothing in front of anything: most of the picture
		const float2 m = moved1.SampleLevel(exact, uv - moved1.SampleLevel(exact, uv, 0).xy * .5, 0).xy, pa = uv - m * .5, pb = uv + m * .5;
		if (inside(pa) && inside(pb)) return (now(pa) + colour0.SampleLevel(smooth, pb, 0).rgb) * .5;
	}
	float2 m = moved1.SampleLevel(exact, uv, 0).xy;
	[unroll] for (int k = 0; k < 3; ++k) {
		consider(uv, m, b);
		m = moved1.SampleLevel(exact, uv - m * .5, 0).xy;
	}
	consider(uv, first1.zw, b);
	const int count = int(head.y);
	[loop] for (int j = 1; j < count; ++j) {
		const int at = (j + 3) / 2;
		const float4 two = around[o + int2(at % 3, at / 3)];
		consider(uv, j & 1 ? two.xy : two.zw, b);
	}
	consider(uv, far.xy, b);
	const bool hidden = !b.found;                    // nothing there now comes past here: it is what is behind, seen only before
	if (hidden) b.m = far.xy, b.z = far.z;
	const float2 pa = uv - b.m * .5, pb = uv + b.m * .5;
	float a = hidden || !inside(pa) ? 0 : clean(moved1, pa, b.z);
	float c = inside(pb) && alike(moved0.SampleLevel(exact, pb, 0).z, b.z) ? clean(moved0, pb, b.z) : 0;
	const float3 c1 = now(pa), c0 = colour0.SampleLevel(smooth, pb, 0).rgb, d = abs(c0 - c1);
	[branch] if (a + c < .5 && b.z < far.z * 1.35 + 1e-5 && max(max(d.r, d.g), d.b) > .06) {     // behind, and hidden in both: from what is seen beside it
		float4 sum = 0;
		[loop] for (int s = 0; s < 16; ++s) {
			const float2 o = float2(cos(s * 2.4), sin(s * 2.4)) * (1.5 + s * .9) / small;
			if (alike(moved1.SampleLevel(exact, pa + o, 0).z, b.z)) sum += float4(now(pa + o), 1) * clean(moved1, pa + o, b.z) / (1 + s);
			if (alike(moved0.SampleLevel(exact, pb + o, 0).z, b.z)) sum += float4(colour0.SampleLevel(smooth, pb + o, 0).rgb, 1) * clean(moved0, pb + o, b.z) / (1 + s);
		}
		if (sum.w > .02) return sum.rgb / sum.w;
	}
	if (a + c <= 0) a = inside(pa), c = inside(pb);
	if (a + c <= 0) a = 1;
	return (c1 * a + c0 * c) / (a + c);
}

[numthreads(8, 8, 1)]
void main(uint2 p : SV_DispatchThreadID)
{
	if (any(p >= uint2(size))) return;
	const float4 shown = colour1[p];
	const float3 without = hasHudless ? hudless[p].rgb : shown.rgb;
	kept[p] = float4(without, 1);
	const float3 text = abs(shown.rgb - without), still = abs(shown.rgb - colour0[p].rgb);
	// the game's texts and map stand still: they are not to be moved with what is behind them
	const bool hud = hasHudless ? max(max(text.r, text.g), text.b) > .004 : max(max(still.r, still.g), still.b) < .0025;
	output[p] = first || hud ? shown : float4(between((p + .5) / size), shown.a);
}
