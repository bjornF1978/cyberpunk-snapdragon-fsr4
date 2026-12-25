// Moves the photo look with the picture, see vistas.cpp. All of it is as small as the network's answer, 160x96.
cbuffer Vistas : register(b0)
{
	float2 fills;          // how much of the answer the picture fills
	uint now;              // this picture's place among the steps
	uint age;              // how many pictures ago the answer's picture was
	float stepScale;       // 0: the way back is not known; above 1 when a picture was left out
	uint first;            // nothing before
	float slow, fast;      // how much of the way to the newest answer this picture goes: as always, and in another scene
};
Texture2D<float4> motion : register(t0);                 // to the same place in the last picture
Texture2DArray<float2> steps : register(t1);
Texture2DArray<float4> before : register(t2), newest : register(t3);
RWTexture2DArray<float2> stepsOut : register(u0);
RWTexture2DArray<float4> moved : register(u1);
SamplerState linearClamp : register(s0);
static const uint kSteps = 64;                           // as in vistas.h

float2 placeOf(uint2 id)
{
	uint3 size;
	newest.GetDimensions(size.x, size.y, size.z);
	return min((id + .5) / size.xy / fills, 1);
}

[numthreads(8, 8, 1)]                                    // from here to the same place in the last picture
void keep(uint2 id : SV_DispatchThreadID)
{
	uint2 size;
	motion.GetDimensions(size.x, size.y);
	const float2 to = stepScale > 0 ? motion.Load(int3(min(uint2(placeOf(id) * size), size - 1), 0)).xy * stepScale : 0;
	stepsOut[uint3(id, now)] = all(abs(to) < 1) ? to : 0;      // not for what is no number either
}

[numthreads(8, 8, 1)]
void follow(uint2 id : SV_DispatchThreadID)
{
	const float2 here = placeOf(id);
	const float2 last = here + steps.SampleLevel(linearClamp, float3(here * fills, now), 0);
	float2 there = here;                                 // in the picture the answer is for
	for (uint i = 0; i < age; ++i) there = saturate(there + steps.SampleLevel(linearClamp, float3(there * fills, (now + kSteps - i) % kSteps), 0));
	for (uint part = 0; part < 2; ++part) {
		const float4 to = newest.SampleLevel(linearClamp, float3(there * fills, part), 0);
		moved[uint3(id, part)] = !first ? lerp(before.SampleLevel(linearClamp, float3(saturate(last) * fills, part), 0)     // what comes in from the side has the look of the edge
			, to, lerp(slow, fast, saturate(to.a))) : to;     // a: is it another scene, see vistas_look.h
	}
}
