// AMD FSR 4.1.1 (MIT, see licenses), converted from SPIR-V: the _123 names are the converter's. Reads and writes the network's data in the layout the NPU uses.
struct VP { float16_t4 a, b; }; cbuffer Constants : register(b0) { uint4 constants[32]; VP KV[64]; float4 KB[4]; };
SamplerState S : register(s0);
#define u32f(x) asfloat(x)
uint packBytes(int4 v) { const uint4 u = uint4(v) & 255u; return u.x | (u.y << 8) | (u.z << 16) | (u.w << 24); }
uint dotBytes(uint a, uint b) { return uint(dot4add_i8packed(a, b, 0)); }
int4 unpackBytes(uint x) { return int4(int(x << 24) >> 24, int(x << 16) >> 24, int(x << 8) >> 24, int(x) >> 24); }
#define H0(x) asfloat16(uint16_t((x) & 0xffffu))
#define H1(x) asfloat16(uint16_t((x) >> 16))
Texture2D<float4> T0 : register(t0);
Texture2D<float4> T1 : register(t1);
Texture2D<float4> T2 : register(t2);
Texture2D<float4> T3 : register(t3);
Texture2D<float4> T4 : register(t4);
Texture2D<float4> T17 : register(t17);
#ifdef SHOW_NOW
// The finished picture is one picture old when it is shown. This step moves it to where everything is now in
// any case (for the network); with SHOW_NOW that is also what the screen gets, so nothing lags behind the hand. What the
// last picture did not have (it was behind something, or outside) comes from the game's new picture.
Texture2D<float4> T5 : register(t5);                 // motion_depth.hlsl's of the picture before: z is how far away it was
RWTexture2D<float4> U2 : register(u2);
#endif
RWTexture2D<float4> U3 : register(u3);
RWByteAddressBuffer U11 : register(u11);
void storeTensor(uint dw, uint v) { const uint b = dw * 4u - 30768u; U11.Store((b / 30752u) * (constants[6].y * 8u) + b % 30752u, v ^ 0x80808080u); }

float16_t S7(VP v, float16_t4 a, float16_t3 b) { return dot(v.a, a) + dot(v.b.xyz, b); }
// The first layer's weight for tap k (0 own, 1 across x, 2 across y, 3 diagonal) and channel c. Each of the four threads of a
// quad needs another one, and read from the constants like that they are slow on Adreno: all four are read the same way by
// every thread, and each keeps its own.
uint weightIndex(uint lane, uint k, uint c) { return (((lane & 1u) ^ (k & 1u)) | (((lane >> 1u) ^ (k >> 1u)) << 5u)) + 2u * c + 8u * lane; }
VP weight(uint k, uint c, bool x, bool y)
{
    const VP w0 = KV[weightIndex(0u, k, c)], w1 = KV[weightIndex(1u, k, c)], w2 = KV[weightIndex(2u, k, c)], w3 = KV[weightIndex(3u, k, c)];
    VP w;
    w.a = y ? (x ? w3.a : w2.a) : (x ? w1.a : w0.a);
    w.b = y ? (x ? w3.b : w2.b) : (x ? w1.b : w0.b);
    return w;
}

[numthreads(256, 1, 1)]
void main(uint3 threadId : SV_GroupThreadID, uint3 groupId : SV_GroupID, uint threadIndex : SV_GroupIndex)
{
    uint _58 = threadId.x >> 1u;
    uint _59 = _58 & 14u;
    uint _61 = threadId.x >> 5u;
    uint _64 = threadId.x & 1u;
    uint _65 = _58 & 1u;
    uint _71 = (_64 | (groupId.x << 4u)) | _59;
    uint _72 = ((_61 << 1u) | _65) + (groupId.y << 4u);
    uint4 _80 = constants[4];
    if (_71 < _80.x)
    {
        if (_72 < _80.y)
        {
            float4 _105 = asfloat(constants[5]);
            float4 _110 = asfloat(constants[1]);
            float _116 = (_110.x * 0.5) + (-0.5);
            float _118 = (_110.y * 0.5) + (-0.5);
            float _119 = float(_71);
            float _120 = float(_72);
            float _123 = _116 + (_110.x * _119);
            float _124 = _118 + (_110.y * _120);
            float _127 = _123 + _110.z;
            float _128 = _124 + _110.w;
            uint _132 = uint(int(floor(_127)));
            uint _133 = uint(int(floor(_128)));
            uint _134 = _132 + 1u;
            uint _135 = _133 + 1u;
            uint _137 = _80.w + 4294967295u;
            uint4 _141 = constants[5];
            uint _143 = _141.x + 4294967295u;
            uint _146 = uint(min(int(uint(max(int(_132), int(0u)))), int(_137)));
            uint _147 = uint(min(int(uint(max(int(_133), int(0u)))), int(_143)));
            float4 _154 = T3.Load(int3(((int2)(uint2(_146, _147))), 0));
            float _159 = (T17.Load(int3(((int2)(((uint2)(0u)))), 0)).x / _105.y) * 150.0;
            uint _180 = uint(min(int(uint(max(int(_134), int(0u)))), int(_137)));
            float4 _181 = T3.Load(int3(((int2)(uint2(_180, _147))), 0));
            uint _202 = uint(min(int(uint(max(int(_135), int(0u)))), int(_143)));
            float4 _203 = T3.Load(int3(((int2)(uint2(_146, _202))), 0));
            float4 _223 = T3.Load(int3(((int2)(uint2(_180, _202))), 0));
            float4 _245 = asfloat(constants[0]);
            float _250 = _245.z * abs(float(int(_132)) - _127);
            float _254 = exp2((_250 * _250) * (-3.2654933929443359375));
            float _258 = abs(float(int(_134)) - _127) * _245.z;
            float _261 = exp2((_258 * _258) * (-3.2654933929443359375));
            float _266 = abs(float(int(_133)) - _128) * _245.w;
            float _269 = exp2((_266 * _266) * (-3.2654933929443359375));
            float _273 = abs(float(int(_135)) - _128) * _245.w;
            float _276 = exp2((_273 * _273) * (-3.2654933929443359375));
            float _277 = _269 * _254;
            float _278 = _269 * _261;
            float _279 = _276 * _254;
            float _280 = _276 * _261;
            float _284 = (_279 + (_269 * (_261 + _254))) + _280;
            float _309 = ((((_277 * max(log2((_154.x * _159) + 1.0) * 0.08137547969818115234375, 0.0)) + (_278 * max(log2((_181.x * _159) + 1.0) * 0.08137547969818115234375, 0.0))) + (_279 * max(log2((_203.x * _159) + 1.0) * 0.08137547969818115234375, 0.0))) + (_280 * max(log2((_223.x * _159) + 1.0) * 0.08137547969818115234375, 0.0))) / _284;
            float _310 = ((((_277 * max(log2((_154.y * _159) + 1.0) * 0.08137547969818115234375, 0.0)) + (_278 * max(log2((_181.y * _159) + 1.0) * 0.08137547969818115234375, 0.0))) + (_279 * max(log2((_203.y * _159) + 1.0) * 0.08137547969818115234375, 0.0))) + (_280 * max(log2((_223.y * _159) + 1.0) * 0.08137547969818115234375, 0.0))) / _284;
            float _311 = ((((_277 * max(log2((_154.z * _159) + 1.0) * 0.08137547969818115234375, 0.0)) + (_278 * max(log2((_181.z * _159) + 1.0) * 0.08137547969818115234375, 0.0))) + (_279 * max(log2((_203.z * _159) + 1.0) * 0.08137547969818115234375, 0.0))) + (_280 * max(log2((_223.z * _159) + 1.0) * 0.08137547969818115234375, 0.0))) / _284;
            float _312 = max(max(max(_277, _278), _279), _280) * 0.100000001490116119384765625;
            uint _316 = uint(int(round(_123)));
            uint _317 = uint(int(round(_124)));
            float4 _323 = T2.Load(int3(((int2)(uint2(_316, _317))), 0));
            float _325 = _323.x;
            uint _335 = uint(int(round(_116 + (_110.x * (_119 + (-1.0))))));
            uint _336 = uint(int(round(_118 + (_110.y * (_120 + (-1.0))))));
            float4 _337 = T2.Load(int3(((int2)(uint2(_335, _336))), 0));
            float _339 = _337.x;
            bool _340 = _339 > _325;
            float _341 = _340 ? _339 : _325;
            float4 _343 = T2.Load(int3(((int2)(uint2(_335, _317))), 0));
            float _345 = _343.x;
            bool _346 = _345 > _341;
            float _347 = _346 ? _345 : _341;
            uint _354 = uint(int(round(_118 + (_110.y * (_120 + 1.0)))));
            float4 _355 = T2.Load(int3(((int2)(uint2(_335, _354))), 0));
            float _357 = _355.x;
            bool _358 = _357 > _347;
            float _359 = _358 ? _357 : _347;
            float4 _363 = T2.Load(int3(((int2)(uint2(_316, _336))), 0));
            float _365 = _363.x;
            bool _366 = _365 > _359;
            float _367 = _366 ? _365 : _359;
            float4 _369 = T2.Load(int3(((int2)(uint2(_316, _354))), 0));
            float _371 = _369.x;
            bool _372 = _371 > _367;
            float _373 = _372 ? _371 : _367;
            uint _381 = uint(int(round(_116 + (_110.x * (_119 + 1.0)))));
            float4 _382 = T2.Load(int3(((int2)(uint2(_381, _336))), 0));
            float _384 = _382.x;
            bool _385 = _384 > _373;
            float _386 = _385 ? _384 : _373;
            float4 _388 = T2.Load(int3(((int2)(uint2(_381, _317))), 0));
            float _390 = _388.x;
            bool _391 = _390 > _386;
            bool _398 = T2.Load(int3(((int2)(uint2(_381, _354))), 0)).x > (_391 ? _390 : _386);
            float4 _407 = T1.Load(int3(((int2)(uint2((_398 || (_391 || _385)) ? _381 : ((_372 || _366) ? _316 : ((_358 || (_346 || _340)) ? _335 : _316)), _398 ? _354 : (_391 ? _317 : (_385 ? _336 : (_372 ? _354 : (_366 ? _336 : (_358 ? _354 : (_346 ? _317 : (_340 ? _336 : _317)))))))))), 0));
            float4 _413 = asfloat(constants[2]);
            float _416 = _413.x * _407.x;
            float _417 = _413.y * _407.y;
            bool _421;
            float _424;
            float _426;
            if (((asuint(_416) & 0x7fffffffu) > 0x7f800000u) || ((asuint(_417) & 0x7fffffffu) > 0x7f800000u))
            {
                _421 = false;
                _424 = 0.0;
                _426 = 0.0;
            }
            else
            {
                float frontier_phi_4_5_ladder;
                float frontier_phi_4_5_ladder_1;
                bool frontier_phi_4_5_ladder_2;
                if (((asuint(_416) & 0x7fffffffu) == 0x7f800000u) || ((asuint(_417) & 0x7fffffffu) == 0x7f800000u))
                {
                    frontier_phi_4_5_ladder = 0.0;
                    frontier_phi_4_5_ladder_1 = 0.0;
                    frontier_phi_4_5_ladder_2 = false;
                }
                else
                {
                    bool _2324 = _416 > 1000000.0;
                    bool _2326 = _417 > 1000000.0;
                    bool _2327 = _2324 || _2326;
                    frontier_phi_4_5_ladder = _2327 ? 0.0 : _417;
                    frontier_phi_4_5_ladder_1 = _2327 ? 0.0 : _416;
                    frontier_phi_4_5_ladder_2 = !(_2324 || _2326);
                }
                _421 = frontier_phi_4_5_ladder_2;
                _424 = frontier_phi_4_5_ladder_1;
                _426 = frontier_phi_4_5_ladder;
            }
            bool _429 = _80.z != 0u;
#ifdef SHOW_NOW
            float3 old = 0;                          // the last picture here, in the network's light scale
            float2 before = -1;                      // where this was in it, from 0 to 1; below 0: outside
#endif
            float _430 = _429 ? _309 : 0.0;
            float _431 = _429 ? _310 : 0.0;
            float _432 = _429 ? _311 : 0.0;
            float _462;
            float _464;
            float _466;
            float _468;
            float _470;
            float _472;
            float _474;
            if (_421 && (_80.z == 0u))
            {
                float _453 = (((abs(_424) <= (_245.x * 0.03125)) ? 0.0 : _424) * float(_80.x)) + _119;
                float _454 = (((abs(_426) <= (_245.y * 0.03125)) ? 0.0 : _426) * float(_80.y)) + _120;
                float _455 = _453 + 0.5;
                float _456 = _454 + 0.5;
                float _469;
                float _471;
                float _473;
                float _475;
                float _2329;
                float _2331;
                float _2333;
                if (!(_453 >= 0.0))
                {
                    _2329 = _430;
                    _2331 = _431;
                    _2333 = _432;
                    _469 = 0.0;
                    _471 = 0.0;
                    _473 = 0.0;
                    _475 = 0.0;
                }
                else
                {
                    float frontier_phi_9_10_ladder;
                    float frontier_phi_9_10_ladder_1;
                    float frontier_phi_9_10_ladder_2;
                    float frontier_phi_9_10_ladder_3;
                    float frontier_phi_9_10_ladder_4;
                    float frontier_phi_9_10_ladder_5;
                    float frontier_phi_9_10_ladder_6;
                    if ((_453 <= float(_80.x + 4294967295u)) && (_454 >= 0.0))
                    {
                        float frontier_phi_9_10_ladder_12_ladder;
                        float frontier_phi_9_10_ladder_12_ladder_1;
                        float frontier_phi_9_10_ladder_12_ladder_2;
                        float frontier_phi_9_10_ladder_12_ladder_3;
                        float frontier_phi_9_10_ladder_12_ladder_4;
                        float frontier_phi_9_10_ladder_12_ladder_5;
                        float frontier_phi_9_10_ladder_12_ladder_6;
                        if (!(_454 <= float(_80.y + 4294967295u)))
                        {
                            frontier_phi_9_10_ladder_12_ladder = _431;
                            frontier_phi_9_10_ladder_12_ladder_1 = 0.0;
                            frontier_phi_9_10_ladder_12_ladder_2 = 0.0;
                            frontier_phi_9_10_ladder_12_ladder_3 = 0.0;
                            frontier_phi_9_10_ladder_12_ladder_4 = 0.0;
                            frontier_phi_9_10_ladder_12_ladder_5 = _432;
                            frontier_phi_9_10_ladder_12_ladder_6 = _430;
                        }
                        else
                        {
                            float _2581 = floor(_455 + (-0.5));
                            float _2582 = floor(_456 + (-0.5));
                            float _2583 = _2581 + 0.5;
                            float _2584 = _2582 + 0.5;
                            float _2585 = _455 - _2583;
                            float _2586 = _456 - _2584;
                            float _2587 = _2585 * 0.5;
                            float _2588 = _2586 * 0.5;
                            float _2595 = (((1.0 - _2587) * _2585) + (-0.5)) * _2585;
                            float _2596 = (((1.0 - _2588) * _2586) + (-0.5)) * _2586;
                            float _2597 = _2585 * _2585;
                            float _2598 = _2586 * _2586;
                            float _2599 = _2585 * 1.5;
                            float _2601 = _2586 * 1.5;
                            float _2616 = (((2.0 - _2599) * _2585) + 0.5) * _2585;
                            float _2617 = (((2.0 - _2601) * _2586) + 0.5) * _2586;
                            float _2620 = (_2587 + (-0.5)) * _2597;
                            float _2621 = (_2588 + (-0.5)) * _2598;
                            float _2622 = (((_2599 + (-2.5)) * _2597) + 1.0) + _2616;
                            float _2623 = (((_2601 + (-2.5)) * _2598) + 1.0) + _2617;
                            float _2633 = (_2581 + (-0.5)) / _413.z;
                            float _2634 = (_2582 + (-0.5)) / _413.w;
                            float _2635 = (_2581 + 2.5) / _413.z;
                            float _2636 = (_2582 + 2.5) / _413.w;
                            float _2637 = ((_2616 / _2622) + _2583) / _413.z;
                            float _2638 = ((_2617 / _2623) + _2584) / _413.w;
                            float16_t4 _2648 = ((float16_t4)(T0.SampleLevel(S, float2(_2633, _2634), 0.0)));
                            float16_t4 _2660 = ((float16_t4)(T0.SampleLevel(S, float2(_2637, _2634), 0.0)));
                            float16_t4 _2675 = ((float16_t4)(T0.SampleLevel(S, float2(_2635, _2634), 0.0)));
                            float16_t4 _2693 = ((float16_t4)(T0.SampleLevel(S, float2(_2633, _2638), 0.0)));
                            float16_t4 _2705 = ((float16_t4)(T0.SampleLevel(S, float2(_2637, _2638), 0.0)));
                            float16_t4 _2717 = ((float16_t4)(T0.SampleLevel(S, float2(_2635, _2638), 0.0)));
                            float16_t4 _2729 = ((float16_t4)(T0.SampleLevel(S, float2(_2633, _2636), 0.0)));
                            float16_t4 _2741 = ((float16_t4)(T0.SampleLevel(S, float2(_2637, _2636), 0.0)));
                            float16_t4 _2753 = ((float16_t4)(T0.SampleLevel(S, float2(_2635, _2636), 0.0)));
                            float16_t4 _2792 = ((float16_t4)(T4.SampleLevel(S, float2(_455 / _413.z, _456 / _413.w), 0.0)));
                            frontier_phi_9_10_ladder_12_ladder = (((((float(_2705.y) * _2622) + (float(_2693.y) * _2595)) + (float(_2717.y) * _2620)) * _2623) + ((((float(_2660.y) * _2622) + (float(_2648.y) * _2595)) + (float(_2675.y) * _2620)) * _2596)) + ((((float(_2741.y) * _2622) + (float(_2729.y) * _2595)) + (float(_2753.y) * _2620)) * _2621);
                            frontier_phi_9_10_ladder_12_ladder_1 = float(_2792.w);
                            frontier_phi_9_10_ladder_12_ladder_2 = float(_2792.z);
                            frontier_phi_9_10_ladder_12_ladder_3 = float(_2792.y);
                            frontier_phi_9_10_ladder_12_ladder_4 = float(_2792.x);
                            frontier_phi_9_10_ladder_12_ladder_5 = (((((float(_2705.z) * _2622) + (float(_2693.z) * _2595)) + (float(_2717.z) * _2620)) * _2623) + ((((float(_2660.z) * _2622) + (float(_2648.z) * _2595)) + (float(_2675.z) * _2620)) * _2596)) + ((((float(_2741.z) * _2622) + (float(_2729.z) * _2595)) + (float(_2753.z) * _2620)) * _2621);
                            frontier_phi_9_10_ladder_12_ladder_6 = (((((float(_2705.x) * _2622) + (float(_2693.x) * _2595)) + (float(_2717.x) * _2620)) * _2623) + ((((float(_2660.x) * _2622) + (float(_2648.x) * _2595)) + (float(_2675.x) * _2620)) * _2596)) + ((((float(_2741.x) * _2622) + (float(_2729.x) * _2595)) + (float(_2753.x) * _2620)) * _2621);
                            // npu-fsr4's glint fix: the history moved to its new place may not be lighter or darker than the four
                            // points nearest to it. The curve above overshoots at a sharp edge, and in this light scale, where a little
                            // is a lot, a slow pan adds it up picture after picture into glints. FSR 2 trims its history the same way.
                            if (constants[6].z != 0u)
                            {
                                const float2 corner = float2(_2581 + 1.0, _2582 + 1.0) / _413.zw;
                                const float4 r = T0.GatherRed(S, corner), g = T0.GatherGreen(S, corner), b = T0.GatherBlue(S, corner);
                                frontier_phi_9_10_ladder_12_ladder_6 = clamp(frontier_phi_9_10_ladder_12_ladder_6, min(min(r.x, r.y), min(r.z, r.w)), max(max(r.x, r.y), max(r.z, r.w)));
                                frontier_phi_9_10_ladder_12_ladder = clamp(frontier_phi_9_10_ladder_12_ladder, min(min(g.x, g.y), min(g.z, g.w)), max(max(g.x, g.y), max(g.z, g.w)));
                                frontier_phi_9_10_ladder_12_ladder_5 = clamp(frontier_phi_9_10_ladder_12_ladder_5, min(min(b.x, b.y), min(b.z, b.w)), max(max(b.x, b.y), max(b.z, b.w)));
                            }
                        }
                        frontier_phi_9_10_ladder = frontier_phi_9_10_ladder_12_ladder;
                        frontier_phi_9_10_ladder_1 = frontier_phi_9_10_ladder_12_ladder_1;
                        frontier_phi_9_10_ladder_2 = frontier_phi_9_10_ladder_12_ladder_2;
                        frontier_phi_9_10_ladder_3 = frontier_phi_9_10_ladder_12_ladder_3;
                        frontier_phi_9_10_ladder_4 = frontier_phi_9_10_ladder_12_ladder_4;
                        frontier_phi_9_10_ladder_5 = frontier_phi_9_10_ladder_12_ladder_5;
                        frontier_phi_9_10_ladder_6 = frontier_phi_9_10_ladder_12_ladder_6;
                    }
                    else
                    {
                        frontier_phi_9_10_ladder = _431;
                        frontier_phi_9_10_ladder_1 = 0.0;
                        frontier_phi_9_10_ladder_2 = 0.0;
                        frontier_phi_9_10_ladder_3 = 0.0;
                        frontier_phi_9_10_ladder_4 = 0.0;
                        frontier_phi_9_10_ladder_5 = _432;
                        frontier_phi_9_10_ladder_6 = _430;
                    }
                    _2329 = frontier_phi_9_10_ladder_6;
                    _2331 = frontier_phi_9_10_ladder;
                    _2333 = frontier_phi_9_10_ladder_5;
                    _469 = frontier_phi_9_10_ladder_4;
                    _471 = frontier_phi_9_10_ladder_3;
                    _473 = frontier_phi_9_10_ladder_2;
                    _475 = frontier_phi_9_10_ladder_1;
                }
#ifdef SHOW_NOW
                old = float3(_2329, _2331, _2333);
                if (all(float2(_453, _454) >= 0) && _453 <= float(_80.x - 1u) && _454 <= float(_80.y - 1u)) before = float2(_455, _456) / _413.zw;
#endif
                float _2363 = T17.Load(int3(((int2)(uint2(1u, 0u))), 0)).x / _105.z;
                float _2385 = 1.0 - _312;
                _462 = (max(log2(((max((exp2(max(_2329, 0.0) * 12.28870391845703125) + (-1.0)) * 0.006666666828095912933349609375, 0.0) / _2363) * _159) + 1.0) * 0.08137547969818115234375, 0.0) * _2385) + (_312 * _309);
                _464 = (max(log2(((max((exp2(max(_2331, 0.0) * 12.28870391845703125) + (-1.0)) * 0.006666666828095912933349609375, 0.0) / _2363) * _159) + 1.0) * 0.08137547969818115234375, 0.0) * _2385) + (_310 * _312);
                _466 = (max(log2(((max((exp2(max(_2333, 0.0) * 12.28870391845703125) + (-1.0)) * 0.006666666828095912933349609375, 0.0) / _2363) * _159) + 1.0) * 0.08137547969818115234375, 0.0) * _2385) + (_311 * _312);
                _468 = _469;
                _470 = _471;
                _472 = _473;
                _474 = _475;
            }
            else
            {
                _462 = _430;
                _464 = _431;
                _466 = _432;
                _468 = 0.0;
                _470 = 0.0;
                _472 = 0.0;
                _474 = 0.0;
            }
#ifdef SHOW_NOW
            {
                const float3 fresh = (exp2(max(float3(_309, _310, _311), 0) * 12.28870391845703125) - 1) / _159;
                float3 shown = fresh;
                if (before.x >= 0)
                {
                    // what was seen there, the farthest and the nearest of four points; nearer than what is here now: it stood in the way
                    const float4 was = T5.GatherBlue(S, before);
                    const float nearest = max(max(_386, _390), T2.Load(int3(_381, _354, 0)).x);
                    const float2 inWay = float2(min(min(was.x, was.y), min(was.z, was.w)), max(max(was.x, was.y), max(was.z, was.w)));
                    const float2 hides = saturate((inWay - nearest * 1.1 - 1e-6) / (nearest * .1 + 1e-6));
                    const float hidden = hides.x;
                    // at its rim the last picture has some of its colour: kept within the new picture's four nearest points
                    const float3 c0 = log2(_154.xyz * _159 + 1), c1 = log2(_181.xyz * _159 + 1), c2 = log2(_203.xyz * _159 + 1), c3 = log2(_223.xyz * _159 + 1);
                    old = lerp(old, clamp(old, min(min(c0, c1), min(c2, c3)) * 0.08137547969818115234375, max(max(c0, c1), max(c2, c3)) * 0.08137547969818115234375), hides.y);
                    const float exposureBefore = T17.Load(int3(1, 0, 0)).x / _105.z;
                    shown = lerp((exp2(max(old, 0) * 12.28870391845703125) - 1) * 0.006666666828095912933349609375 / exposureBefore, fresh, hidden);
                }
                U2[uint2(_71, _72)] = float4(clamp(shown, 0, 64000), 1);
            }
#endif
            float16_t _477 = float16_t(_462);
            U3[((int2)(uint2(_71, _72)))] = ((float4)(float16_t4(_477, float16_t(_464), float16_t(_466), _477)));
            float _497 = ((_310 * 0.715200006961822509765625) + (_309 * 0.2125999927520751953125)) + (_311 * 0.072200000286102294921875);
            float _502 = ((_464 * 0.715200006961822509765625) + (_462 * 0.2125999927520751953125)) + (_466 * 0.072200000286102294921875);
            float _506 = (((_311 - _497) - _466) + _502) * 0.538909256458282470703125;
            float _512 = (((_309 - _497) - _462) + _502) * 0.635001242160797119140625;
            float16_t _522 = (float16_t(_497) * float16_t(2.0)) + float16_t(-1.0);
            float16_t _526 = (float16_t(_502) * float16_t(2.0)) + float16_t(-1.0);
            float16_t _527 = float16_t(sqrt(((_512 * _512) + 9.9999999747524270787835121154785e-07) + (_506 * _506)));
            float16_t _530 = (float16_t(_468) * float16_t(2.0)) + float16_t(-1.0);
            float16_t _533 = (float16_t(_470) * float16_t(2.0)) + float16_t(-1.0);
            float16_t _536 = (float16_t(_472) * float16_t(2.0)) + float16_t(-1.0);
            float16_t _539 = (float16_t(_474) * float16_t(2.0)) + float16_t(-1.0);
            const uint q = threadId.x & 3u; const float16_t4 Fa = float16_t4(_522, _526, _527, _530); const float16_t3 Fb = float16_t3(_533, _536, _539);
            const float16_t4 Xa = QuadReadAcrossX(Fa), Ya = QuadReadAcrossY(Fa), Da = QuadReadAcrossDiagonal(Fa); const float16_t3 Xb = QuadReadAcrossX(Fb), Yb = QuadReadAcrossY(Fb), Db = QuadReadAcrossDiagonal(Fb);
            const uint e = q * 8u, p0 = e + _65 * 32u + _64, p1 = p0 ^ 1u, p2 = p0 ^ 32u, p3 = p0 ^ 33u; float4 r;
            [unroll] for (uint c = 0; c < 4u; ++c) r[c] = float((S7(weight(0u, c, _64 != 0u, _65 != 0u), Fa, Fb) + S7(weight(1u, c, _64 != 0u, _65 != 0u), Xa, Xb)) + (S7(weight(2u, c, _64 != 0u, _65 != 0u), Ya, Yb) + S7(weight(3u, c, _64 != 0u, _65 != 0u), Da, Db)));
            const uint base = ((30752u * (((groupId.y << 3u) | 1u) + _61)) + ((((_59 >> 1u) | (groupId.x << 3u)) << 4u) + 16u)) >> 2u;
            storeTensor(base + q, packBytes(clamp(int4(round((r + KB[q]) * 64.0)), -128, 127)));
        }
    }
}

