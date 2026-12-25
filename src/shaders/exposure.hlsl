// Exact geometric-mean auto exposure for AMD FSR 4 (same 0.8333333 / (G * 8.0) formula as AMD's shader),
// counting only valid finite pixels inside [0, w) x [0, h) so resolution changes never skew exposure.
cbuffer Constants : register(b0) { uint4 constants[32]; };
Texture2D<float4> T0 : register(t0);
globallycoherent RWTexture2D<uint> U0 : register(u0);
globallycoherent RWTexture2D<float> U1 : register(u1);
RWTexture2D<float> U2 : register(u2);

groupshared float sharedSum[256];
groupshared uint sharedCount[256];
groupshared bool isLastGroup;

[numthreads(16, 16, 1)]
void main(uint3 threadId : SV_GroupThreadID, uint3 groupId : SV_GroupID, uint threadIndex : SV_GroupIndex)
{
    const uint w = constants[0].x;
    const uint h = constants[0].y;
    const uint tilesX = constants[0].z;
    const uint tilesY = constants[0].w;
    const uint groups = tilesX * tilesY;
    const float invPreExposure = 1.0 / max(asfloat(constants[1].z), 1e-6);

    float sum = 0.0;
    uint count = 0u;
    const uint ox = groupId.x * 64u + threadId.x;
    const uint oy = groupId.y * 64u + threadId.y;
    [unroll]
    for (uint dy = 0u; dy < 4u; ++dy) {
        const uint y = oy + dy * 16u;
        if (y >= h) continue;
        [unroll]
        for (uint dx = 0u; dx < 4u; ++dx) {
            const uint x = ox + dx * 16u;
            if (x >= w) continue;
            const float3 rgb = T0.Load(int3(int(x), int(y), 0)).rgb;
            if (any((asuint(rgb) & 0x7f800000u) == 0x7f800000u)) continue;
            const float lum = dot(float3(0.2126, 0.7152, 0.0722), max(rgb, 0.0) * invPreExposure);
            sum += log(clamp(lum, 1e-6, 65504.0));
            count += 1u;
        }
    }

    sharedSum[threadIndex] = sum;
    sharedCount[threadIndex] = count;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 128u; stride > 0u; stride >>= 1u) {
        if (threadIndex < stride) {
            sharedSum[threadIndex] += sharedSum[threadIndex + stride];
            sharedCount[threadIndex] += sharedCount[threadIndex + stride];
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (threadIndex == 0u) {
        const float tileMean = sharedCount[0] > 0u ? sharedSum[0] / float(sharedCount[0]) : -13.81551056;
        U1[groupId.xy] = tileMean;
        DeviceMemoryBarrier();
        uint done = 0u;
        InterlockedAdd(U0[uint2(0u, 0u)], 1u, done);
        isLastGroup = (done == groups - 1u);
    }
    AllMemoryBarrierWithGroupSync();

    if (!isLastGroup) return;

    float totalWeighted = 0.0;
    for (uint i = threadIndex; i < groups; i += 256u) {
        const uint tx = i % tilesX;
        const uint ty = i / tilesX;
        const uint tw = min(64u, w - tx * 64u);
        const uint th = min(64u, h - ty * 64u);
        totalWeighted += U1[uint2(tx, ty)] * float(tw * th);
    }

    sharedSum[threadIndex] = totalWeighted;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint s = 128u; s > 0u; s >>= 1u) {
        if (threadIndex < s) {
            sharedSum[threadIndex] += sharedSum[threadIndex + s];
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (threadIndex == 0u) {
        const float meanLn = sharedSum[0] / float(max(w * h, 1u));
        const float prev = U2[uint2(0u, 0u)];
        U2[uint2(0u, 0u)] = 0.833333313465118408203125 / (exp(meanLn) * 8.0);
        U2[uint2(1u, 0u)] = prev;
        U0[uint2(0u, 0u)] = 0u;
    }
}
