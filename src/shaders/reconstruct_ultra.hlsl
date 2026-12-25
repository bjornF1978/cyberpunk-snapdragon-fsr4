// AMD FSR 4.1.1 (MIT, see licenses), converted from SPIR-V: the _123 names are the converter's. Reads and writes the network's data in the layout the NPU uses.
cbuffer Constants : register(b0) { uint4 constants[32]; };
SamplerState S : register(s0);
#define u32f(x) asfloat(x)
uint packBytes(int4 v) { const uint4 u = uint4(v) & 255u; return u.x | (u.y << 8) | (u.z << 16) | (u.w << 24); }
uint dotBytes(uint a, uint b) { return uint(dot4add_i8packed(a, b, 0)); }
int4 unpackBytes(uint x) { return int4(int(x << 24) >> 24, int(x << 16) >> 24, int(x << 8) >> 24, int(x) >> 24); }
#define H0(x) asfloat16(uint16_t((x) & 0xffffu))
#define H1(x) asfloat16(uint16_t((x) >> 16))
Texture2D<float4> T3 : register(t3);
Texture2D<float4> T9 : register(t9);
Texture2D<float4> T17 : register(t17);
RWTexture2D<float4> U1 : register(u1);
RWTexture2D<float4> U2 : register(u2);
RWTexture2D<float4> U6 : register(u6);
#ifdef BLINK_WATCH
RWByteAddressBuffer U10 : register(u10);
// npu-fsr4's blink watch (see blink_watch.hlsl and upscaler.cpp): the finished points are added up while they are written,
// each wave at once, so it costs no pass of its own.
static float watchLight = 0, watchMost = 0, watchExposure = 0;
static uint watchLighter = 0, watchLeft = ~0u, watchTop = ~0u, watchRight = 0, watchBottom = 0;     // where those points lie
void writeOutput(int2 at, float3 c)
{
    if (constants[6].w == 0u) U2[at] = float4(c, 1.0);
    const float l = dot(c, float3(.2126, .7152, .0722)), most = max(max(c.r, c.g), c.b), before = asfloat(U10.Load(4));
    watchLight += l / (1 + l);
    watchMost = max(watchMost, most);
    if (before > 0 && most > 2 * before) {
        ++watchLighter;
        watchLeft = min(watchLeft, uint(at.x));
        watchTop = min(watchTop, uint(at.y));
        watchRight = max(watchRight, uint(at.x));
        watchBottom = max(watchBottom, uint(at.y));
    }
}
void watchEnd(bool first)
{
    const uint light = WaveActiveSum(uint(watchLight * 255 + .5)), lighter = WaveActiveSum(watchLighter);
    const float most = WaveActiveMax(watchMost);
    const uint left = WaveActiveMin(watchLeft), top = WaveActiveMin(watchTop), right = WaveActiveMax(watchRight), bottom = WaveActiveMax(watchBottom);
    if (WaveIsFirstLane()) {
        U10.InterlockedAdd(24, light);
        U10.InterlockedMax(20, asuint(most));
        U10.InterlockedAdd(32, lighter);
        U10.InterlockedMax(40, ~left);          // the place starts at 0: the smallest as the largest of its opposite
        U10.InterlockedMax(44, ~top);
        U10.InterlockedMax(48, right);
        U10.InterlockedMax(52, bottom);
    }
    if (first) U10.Store(36, asuint(watchExposure));
}
#define WATCH_EXPOSURE(v) watchExposure = (v)
#else
// constants[6].w: network_input.hlsl writes the screen's picture instead (SHOW_NOW)
void writeOutput(int2 at, float3 c) { if (constants[6].w == 0u) U2[at] = float4(c, 1.0); }
void watchEnd(bool first) {}
#define WATCH_EXPOSURE(v)
#endif
ByteAddressBuffer U11 : register(t11);
uint4 loadTensor(uint dw) { const uint b = dw * 4u - 30768u; return U11.Load4((b / 30752u) * (constants[6].y * 8u) + b % 30752u) ^ 0x80808080u; }

[numthreads(256, 1, 1)]
void main(uint3 threadId : SV_GroupThreadID, uint3 groupId : SV_GroupID, uint threadIndex : SV_GroupIndex)
{
    uint4 _56 = constants[4];
    uint _59 = uint(int(_56.x) / int(2u));
    uint _61 = uint(int(_56.y) / int(2u));
    uint _62 = threadId.x >> 1u;
    uint _71 = groupId.x << 4u;
    uint _74 = ((threadId.x & 1u) | _71) | (_62 & 14u);
    uint _75 = (((threadId.x >> 5u) << 1u) | (_62 & 1u)) + (groupId.y << 4u);
    if (!((_74 >= _59) || (_75 >= _61)))
    {
        uint _80 = _74 + 4294967295u;
        uint _82 = _75 + 4294967295u;
        uint _1275 = _75 + 1u;
        uint _1999 = _74 << 4u;
        uint _3387 = ((30752u * _1275) + (_1999 + 16u)) >> 2u;
        uint4 _3399 = loadTensor(_3387);
        uint _3448 = _3399.x;
        uint _3490 = _3399.y;
        uint _3532 = _3399.z;
        uint _3574 = _3399.w;
        float4 _3592 = asfloat(constants[5]);
        float _3594 = T17.Load(int3(((int2)(((uint2)(0u)))), 0)).x / _3592.y; WATCH_EXPOSURE(_3594);
        uint4 _3597 = constants[5];
        bool _3599 = _3597.w == 0u;
        uint _3600 = _74 << 1u;
        uint _3601 = _75 << 1u;
        U6[((int2)(uint2(_3600, _3601)))] = ((float4)(float16_t4(float16_t(1.0 / (exp2(float(int((((51u + dotBytes(4076016118u, _3448)) + dotBytes(65145851u, _3490)) + dotBytes(4161015800u, _3532)) + dotBytes(3607434231u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0)), float16_t(1.0 / (exp2(float(int((((50u + dotBytes(4077520126u, _3448)) + dotBytes(3907839227u, _3490)) + dotBytes(4212124919u, _3532)) + dotBytes(3691584503u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0)), float16_t(1.0 / (exp2(float(int((((4294967006u + dotBytes(504100111u, _3448)) + dotBytes(116990697u, _3490)) + dotBytes(34935569u, _3532)) + dotBytes(452787739u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0)), float16_t(1.0 / (exp2(float(int((((4294967120u + dotBytes(4227997176u, _3448)) + dotBytes(669182476u, _3490)) + dotBytes(3975868681u, _3532)) + dotBytes(4077715219u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0)))));
        float _3744 = float(int((((27u + dotBytes(4197059345u, _3448)) + dotBytes(167186435u, _3490)) + dotBytes(4193521886u, _3532)) + dotBytes(4294634721u, _3574)));
        float _3750 = exp2(_3744 * 0.0007044409285299479961395263671875);
        float _3752 = exp2(_3744 * (-0.0007044409285299479961395263671875));
        float _3759 = 2.0 / (exp2(float(int((((4294966418u + dotBytes(484450800u, _3448)) + dotBytes(571471337u, _3490)) + dotBytes(3672961521u, _3532)) + dotBytes(33107756u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0);
        float _3764 = 2.0 / (exp2(float(int((((4294966795u + dotBytes(433916658u, _3448)) + dotBytes(620227561u, _3490)) + dotBytes(218820826u, _3532)) + dotBytes(3995140127u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0);
        float _3765 = _3759 * _3759;
        float _3766 = _3764 * _3764;
        float4 _3769 = asfloat(constants[1]);
        float _3776 = float(_3600) + 0.5;
        float _3781 = (_3769.z + (-0.5)) + (_3769.x * _3776);
        float _3782 = float(_3601) + 0.5;
        float _3785 = (_3769.w + (-0.5)) + (_3769.y * _3782);
        uint _3788 = uint(int(round(_3781)));
        uint _3789 = uint(int(round(_3785)));
        uint _3790 = _3789 + 4294967295u;
        float4 _3795 = asfloat(constants[0]);
        float _3797 = (float(_3790) - _3785) * _3795.w;
        uint _3798 = _3788 + 4294967295u;
        float _3802 = (float(_3798) - _3781) * _3795.z;
        float _3803 = _3802 * _3765;
        float _3806 = ((((_3750 - _3752) / (_3752 + _3750)) * 2.0) * _3759) * _3764;
        float _3807 = _3797 * _3806;
        float _3809 = (_3797 * _3797) * _3766;
        float _3815 = exp2((((_3807 + _3803) * _3802) + _3809) * (-3.2654933929443359375));
        uint4 _3818 = constants[4];
        uint _3820 = _3818.w + 4294967295u;
        uint4 _3823 = constants[5];
        uint _3825 = _3823.x + 4294967295u;
        uint _3828 = uint(min(int(uint(max(int(_3798), int(0u)))), int(_3820)));
        uint _3829 = uint(min(int(uint(max(int(_3790), int(0u)))), int(_3825)));
        const float exposureScale = _3594 * 150.0;
        const float3 c00 = max(log2(T3.Load(int3(clamp(int(_3788) + -1, 0, int(constants[4].w) - 1), clamp(int(_3789) + -1, 0, int(constants[5].x) - 1), 0)).xyz * exposureScale + 1.0) * 0.08137547969818115234375, 0.0);
        const float3 c01 = max(log2(T3.Load(int3(clamp(int(_3788) + 0, 0, int(constants[4].w) - 1), clamp(int(_3789) + -1, 0, int(constants[5].x) - 1), 0)).xyz * exposureScale + 1.0) * 0.08137547969818115234375, 0.0);
        const float3 c02 = max(log2(T3.Load(int3(clamp(int(_3788) + 1, 0, int(constants[4].w) - 1), clamp(int(_3789) + -1, 0, int(constants[5].x) - 1), 0)).xyz * exposureScale + 1.0) * 0.08137547969818115234375, 0.0);
        const float3 c03 = max(log2(T3.Load(int3(clamp(int(_3788) + 2, 0, int(constants[4].w) - 1), clamp(int(_3789) + -1, 0, int(constants[5].x) - 1), 0)).xyz * exposureScale + 1.0) * 0.08137547969818115234375, 0.0);
        const float3 c10 = max(log2(T3.Load(int3(clamp(int(_3788) + -1, 0, int(constants[4].w) - 1), clamp(int(_3789) + 0, 0, int(constants[5].x) - 1), 0)).xyz * exposureScale + 1.0) * 0.08137547969818115234375, 0.0);
        const float3 c11 = max(log2(T3.Load(int3(clamp(int(_3788) + 0, 0, int(constants[4].w) - 1), clamp(int(_3789) + 0, 0, int(constants[5].x) - 1), 0)).xyz * exposureScale + 1.0) * 0.08137547969818115234375, 0.0);
        const float3 c12 = max(log2(T3.Load(int3(clamp(int(_3788) + 1, 0, int(constants[4].w) - 1), clamp(int(_3789) + 0, 0, int(constants[5].x) - 1), 0)).xyz * exposureScale + 1.0) * 0.08137547969818115234375, 0.0);
        const float3 c13 = max(log2(T3.Load(int3(clamp(int(_3788) + 2, 0, int(constants[4].w) - 1), clamp(int(_3789) + 0, 0, int(constants[5].x) - 1), 0)).xyz * exposureScale + 1.0) * 0.08137547969818115234375, 0.0);
        const float3 c20 = max(log2(T3.Load(int3(clamp(int(_3788) + -1, 0, int(constants[4].w) - 1), clamp(int(_3789) + 1, 0, int(constants[5].x) - 1), 0)).xyz * exposureScale + 1.0) * 0.08137547969818115234375, 0.0);
        const float3 c21 = max(log2(T3.Load(int3(clamp(int(_3788) + 0, 0, int(constants[4].w) - 1), clamp(int(_3789) + 1, 0, int(constants[5].x) - 1), 0)).xyz * exposureScale + 1.0) * 0.08137547969818115234375, 0.0);
        const float3 c22 = max(log2(T3.Load(int3(clamp(int(_3788) + 1, 0, int(constants[4].w) - 1), clamp(int(_3789) + 1, 0, int(constants[5].x) - 1), 0)).xyz * exposureScale + 1.0) * 0.08137547969818115234375, 0.0);
        const float3 c23 = max(log2(T3.Load(int3(clamp(int(_3788) + 2, 0, int(constants[4].w) - 1), clamp(int(_3789) + 1, 0, int(constants[5].x) - 1), 0)).xyz * exposureScale + 1.0) * 0.08137547969818115234375, 0.0);
        const float3 c30 = max(log2(T3.Load(int3(clamp(int(_3788) + -1, 0, int(constants[4].w) - 1), clamp(int(_3789) + 2, 0, int(constants[5].x) - 1), 0)).xyz * exposureScale + 1.0) * 0.08137547969818115234375, 0.0);
        const float3 c31 = max(log2(T3.Load(int3(clamp(int(_3788) + 0, 0, int(constants[4].w) - 1), clamp(int(_3789) + 2, 0, int(constants[5].x) - 1), 0)).xyz * exposureScale + 1.0) * 0.08137547969818115234375, 0.0);
        const float3 c32 = max(log2(T3.Load(int3(clamp(int(_3788) + 1, 0, int(constants[4].w) - 1), clamp(int(_3789) + 2, 0, int(constants[5].x) - 1), 0)).xyz * exposureScale + 1.0) * 0.08137547969818115234375, 0.0);
        const float3 c33 = max(log2(T3.Load(int3(clamp(int(_3788) + 2, 0, int(constants[4].w) - 1), clamp(int(_3789) + 2, 0, int(constants[5].x) - 1), 0)).xyz * exposureScale + 1.0) * 0.08137547969818115234375, 0.0);
        const float3 L_3835 = c00;
        float _3840 = _3594 * 150.0;
        float _3864 = (float(_3788) - _3781) * _3795.z;
        float _3865 = _3864 * _3765;
        float _3870 = exp2((((_3807 + _3865) * _3864) + _3809) * (-3.2654933929443359375));
        uint _3873 = uint(min(int(uint(max(int(_3788), int(0u)))), int(_3820)));
        const float3 L_3874 = c01;
        uint _3900 = _3788 + 1u;
        float _3903 = (float(_3900) - _3781) * _3795.z;
        float _3904 = _3903 * _3765;
        float _3909 = exp2((((_3807 + _3904) * _3903) + _3809) * (-3.2654933929443359375));
        uint _3912 = uint(min(int(uint(max(int(_3900), int(0u)))), int(_3820)));
        const float3 L_3913 = c02;
        float _3941 = (float(_3789) - _3785) * _3795.w;
        float _3942 = _3941 * _3806;
        float _3944 = (_3941 * _3941) * _3766;
        float _3949 = exp2((((_3942 + _3803) * _3802) + _3944) * (-3.2654933929443359375));
        uint _3952 = uint(min(int(uint(max(int(_3789), int(0u)))), int(_3825)));
        const float3 L_3953 = c10;
        float _3983 = exp2((((_3942 + _3865) * _3864) + _3944) * (-3.2654933929443359375));
        const float3 L_3985 = c11;
        float _4015 = exp2((((_3942 + _3904) * _3903) + _3944) * (-3.2654933929443359375));
        const float3 L_4017 = c12;
        uint _4043 = _3789 + 1u;
        float _4046 = (float(_4043) - _3785) * _3795.w;
        float _4047 = _4046 * _3806;
        float _4049 = (_4046 * _4046) * _3766;
        float _4054 = exp2((((_4047 + _3803) * _3802) + _4049) * (-3.2654933929443359375));
        uint _4057 = uint(min(int(uint(max(int(_4043), int(0u)))), int(_3825)));
        const float3 L_4058 = c20;
        float _4088 = exp2((((_4047 + _3865) * _3864) + _4049) * (-3.2654933929443359375));
        const float3 L_4090 = c21;
        float _4113 = (((((((L_3874.x * _3870) + (L_3835.x * _3815)) + (L_3913.x * _3909)) + (L_3953.x * _3949)) + (L_3985.x * _3983)) + (L_4017.x * _4015)) + (L_4058.x * _4054)) + (L_4090.x * _4088);
        float _4114 = (((((((L_3874.y * _3870) + (L_3835.y * _3815)) + (L_3913.y * _3909)) + (L_3953.y * _3949)) + (L_3985.y * _3983)) + (L_4017.y * _4015)) + (L_4058.y * _4054)) + (L_4090.y * _4088);
        float _4115 = (((((((L_3874.z * _3870) + (L_3835.z * _3815)) + (L_3913.z * _3909)) + (L_3953.z * _3949)) + (L_3985.z * _3983)) + (L_4017.z * _4015)) + (L_4058.z * _4054)) + (L_4090.z * _4088);
        float _4120 = exp2((((_4047 + _3904) * _3903) + _4049) * (-3.2654933929443359375));
        float _4121 = (((((((_3870 + _3815) + _3909) + _3949) + _3983) + _4015) + _4054) + _4088) + _4120;
        const float3 L_4122 = c22;
        float _4154 = 1.0 / (exp2(float(int((((175u + dotBytes(739642589u, _3448)) + dotBytes(2447388427u, _3490)) + dotBytes(3457802983u, _3532)) + dotBytes(4015050658u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0);
        float _4155 = 1.0 - _4154;
        float16_t4 _4167 = ((float16_t4)(T9.Load(int3(((int2)(uint2(_3600, _3601))), 0))));
        float _4177 = (float(_4167.x) * _4154) + (_4155 * ((_4113 + (L_4122.x * _4120)) / _4121));
        float _4178 = (float(_4167.y) * _4154) + (_4155 * ((_4114 + (L_4122.y * _4120)) / _4121));
        float _4179 = (float(_4167.z) * _4154) + (_4155 * ((_4115 + (L_4122.z * _4120)) / _4121));
        U1[((int2)(uint2(_3600, _3601)))] = float4(_4177, _4178, _4179, _4177);
        float _4208;
        float _4209;
        float _4210;
        if (_3599)
        {
            _4208 = max((exp2(_4177 * 12.28870391845703125) + (-1.0)) * 0.006666666828095912933349609375, 0.0) / _3594;
            _4209 = max((exp2(_4178 * 12.28870391845703125) + (-1.0)) * 0.006666666828095912933349609375, 0.0) / _3594;
            _4210 = max((exp2(_4179 * 12.28870391845703125) + (-1.0)) * 0.006666666828095912933349609375, 0.0) / _3594;
        }
        else
        {
            _4208 = _4177;
            _4209 = _4178;
            _4210 = _4179;
        }
        float _4214 = min(max(_4208, 0.0), 64000.0);
        writeOutput(((int2)(uint2(_3600, _3601))), float3(_4214, min(max(_4209, 0.0), 64000.0), min(max(_4210, 0.0), 64000.0)));
        uint _4225 = _3600 | 1u;
        U6[((int2)(uint2(_4225, _3601)))] = ((float4)(float16_t4(float16_t(1.0 / (exp2(float(int((((51u + dotBytes(3891794414u, _3448)) + dotBytes(81921028u, _3490)) + dotBytes(4110752496u, _3532)) + dotBytes(3624276725u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0)), float16_t(1.0 / (exp2(float(int((((50u + dotBytes(4277600263u, _3448)) + dotBytes(3924352503u, _3490)) + dotBytes(4110739456u, _3532)) + dotBytes(3758957304u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0)), float16_t(1.0 / (exp2(float(int((((4294967006u + dotBytes(569961728u, _3448)) + dotBytes(115805168u, _3490)) + dotBytes(4194967058u, _3532)) + dotBytes(503970593u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0)), float16_t(1.0 / (exp2(float(int((((4294967120u + dotBytes(4278982913u, _3448)) + dotBytes(669382914u, _3490)) + dotBytes(4127124495u, _3532)) + dotBytes(4010605066u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0)))));
        float _4354 = float(int((((27u + dotBytes(4213312783u, _3448)) + dotBytes(150473729u, _3490)) + dotBytes(4210363618u, _3532)) + dotBytes(33222887u, _3574)));
        float _4359 = exp2(_4354 * 0.0007044409285299479961395263671875);
        float _4361 = exp2(_4354 * (-0.0007044409285299479961395263671875));
        float _4368 = 2.0 / (exp2(float(int((((4294966418u + dotBytes(100076519u, _3448)) + dotBytes(704771042u, _3490)) + dotBytes(3706650618u, _3532)) + dotBytes(255136500u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0);
        float _4372 = 2.0 / (exp2(float(int((((4294966795u + dotBytes(82444525u, _3448)) + dotBytes(535227874u, _3490)) + dotBytes(101316829u, _3532)) + dotBytes(4232572668u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0);
        float _4373 = _4368 * _4368;
        float _4374 = _4372 * _4372;
        float4 _4377 = asfloat(constants[1]);
        float _4383 = float(_4225) + 0.5;
        float _4386 = (_4377.z + (-0.5)) + (_4377.x * _4383);
        float _4389 = (_4377.w + (-0.5)) + (_4377.y * _3782);
        uint _4392 = uint(int(round(_4386)));
        uint _4393 = uint(int(round(_4389)));
        uint _4394 = _4393 + 4294967295u;
        float4 _4399 = asfloat(constants[0]);
        float _4401 = (float(_4394) - _4389) * _4399.w;
        uint _4402 = _4392 + 4294967295u;
        float _4406 = (float(_4402) - _4386) * _4399.z;
        float _4407 = _4406 * _4373;
        float _4410 = ((((_4359 - _4361) / (_4361 + _4359)) * 2.0) * _4368) * _4372;
        float _4411 = _4401 * _4410;
        float _4413 = (_4401 * _4401) * _4374;
        float _4418 = exp2((((_4411 + _4407) * _4406) + _4413) * (-3.2654933929443359375));
        uint4 _4421 = constants[4];
        uint _4423 = _4421.w + 4294967295u;
        uint4 _4426 = constants[5];
        uint _4428 = _4426.x + 4294967295u;
        uint _4431 = uint(min(int(uint(max(int(_4402), int(0u)))), int(_4423)));
        uint _4432 = uint(min(int(uint(max(int(_4394), int(0u)))), int(_4428)));
        const bool ox1 = _4392 != _3788, oy1 = _4393 != _3789;
        const float3 L_4438 = (ox1 ? c01 : c00);
        float _4463 = (float(_4392) - _4386) * _4399.z;
        float _4464 = _4463 * _4373;
        float _4469 = exp2((((_4411 + _4464) * _4463) + _4413) * (-3.2654933929443359375));
        uint _4472 = uint(min(int(uint(max(int(_4392), int(0u)))), int(_4423)));
        const float3 L_4473 = (ox1 ? c02 : c01);
        uint _4499 = _4392 + 1u;
        float _4502 = (float(_4499) - _4386) * _4399.z;
        float _4503 = _4502 * _4373;
        float _4508 = exp2((((_4411 + _4503) * _4502) + _4413) * (-3.2654933929443359375));
        uint _4511 = uint(min(int(uint(max(int(_4499), int(0u)))), int(_4423)));
        const float3 L_4512 = (ox1 ? c03 : c02);
        float _4540 = (float(_4393) - _4389) * _4399.w;
        float _4541 = _4540 * _4410;
        float _4543 = (_4540 * _4540) * _4374;
        float _4548 = exp2((((_4541 + _4407) * _4406) + _4543) * (-3.2654933929443359375));
        uint _4551 = uint(min(int(uint(max(int(_4393), int(0u)))), int(_4428)));
        const float3 L_4552 = (ox1 ? c11 : c10);
        float _4582 = exp2((((_4541 + _4464) * _4463) + _4543) * (-3.2654933929443359375));
        const float3 L_4584 = (ox1 ? c12 : c11);
        float _4614 = exp2((((_4541 + _4503) * _4502) + _4543) * (-3.2654933929443359375));
        const float3 L_4616 = (ox1 ? c13 : c12);
        uint _4642 = _4393 + 1u;
        float _4645 = (float(_4642) - _4389) * _4399.w;
        float _4646 = _4645 * _4410;
        float _4648 = (_4645 * _4645) * _4374;
        float _4653 = exp2((((_4646 + _4407) * _4406) + _4648) * (-3.2654933929443359375));
        uint _4656 = uint(min(int(uint(max(int(_4642), int(0u)))), int(_4428)));
        const float3 L_4657 = (ox1 ? c21 : c20);
        float _4687 = exp2((((_4646 + _4464) * _4463) + _4648) * (-3.2654933929443359375));
        const float3 L_4689 = (ox1 ? c22 : c21);
        float _4712 = (((((((L_4473.x * _4469) + (L_4438.x * _4418)) + (L_4512.x * _4508)) + (L_4552.x * _4548)) + (L_4584.x * _4582)) + (L_4616.x * _4614)) + (L_4657.x * _4653)) + (L_4689.x * _4687);
        float _4713 = (((((((L_4473.y * _4469) + (L_4438.y * _4418)) + (L_4512.y * _4508)) + (L_4552.y * _4548)) + (L_4584.y * _4582)) + (L_4616.y * _4614)) + (L_4657.y * _4653)) + (L_4689.y * _4687);
        float _4714 = (((((((L_4473.z * _4469) + (L_4438.z * _4418)) + (L_4512.z * _4508)) + (L_4552.z * _4548)) + (L_4584.z * _4582)) + (L_4616.z * _4614)) + (L_4657.z * _4653)) + (L_4689.z * _4687);
        float _4719 = exp2((((_4646 + _4503) * _4502) + _4648) * (-3.2654933929443359375));
        float _4720 = (((((((_4469 + _4418) + _4508) + _4548) + _4582) + _4614) + _4653) + _4687) + _4719;
        const float3 L_4721 = (ox1 ? c23 : c22);
        float _4753 = 1.0 / (exp2(float(int((((175u + dotBytes(854003165u, _3448)) + dotBytes(2834892542u, _3490)) + dotBytes(3292192784u, _3532)) + dotBytes(2831992537u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0);
        float _4754 = 1.0 - _4753;
        float16_t4 _4765 = ((float16_t4)(T9.Load(int3(((int2)(uint2(_4225, _3601))), 0))));
        float _4775 = (float(_4765.x) * _4753) + (_4754 * ((_4712 + (L_4721.x * _4719)) / _4720));
        float _4776 = (float(_4765.y) * _4753) + (_4754 * ((_4713 + (L_4721.y * _4719)) / _4720));
        float _4777 = (float(_4765.z) * _4753) + (_4754 * ((_4714 + (L_4721.z * _4719)) / _4720));
        U1[((int2)(uint2(_4225, _3601)))] = float4(_4775, _4776, _4777, _4775);
        float _4803;
        float _4804;
        float _4805;
        if (_3599)
        {
            _4803 = max((exp2(_4775 * 12.28870391845703125) + (-1.0)) * 0.006666666828095912933349609375, 0.0) / _3594;
            _4804 = max((exp2(_4776 * 12.28870391845703125) + (-1.0)) * 0.006666666828095912933349609375, 0.0) / _3594;
            _4805 = max((exp2(_4777 * 12.28870391845703125) + (-1.0)) * 0.006666666828095912933349609375, 0.0) / _3594;
        }
        else
        {
            _4803 = _4775;
            _4804 = _4776;
            _4805 = _4777;
        }
        float _4809 = min(max(_4803, 0.0), 64000.0);
        writeOutput(((int2)(uint2(_4225, _3601))), float3(_4809, min(max(_4804, 0.0), 64000.0), min(max(_4805, 0.0), 64000.0)));
        uint _4819 = _3601 | 1u;
        U6[((int2)(uint2(_3600, _4819)))] = ((float4)(float16_t4(float16_t(1.0 / (exp2(float(int((((51u + dotBytes(4143582211u, _3448)) + dotBytes(82648308u, _3490)) + dotBytes(4262006270u, _3532)) + dotBytes(3657765358u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0)), float16_t(1.0 / (exp2(float(int((((50u + dotBytes(4079485179u, _3448)) + dotBytes(3808558831u, _3490)) + dotBytes(335865326u, _3532)) + dotBytes(3707371497u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0)), float16_t(1.0 / (exp2(float(int((((4294967006u + dotBytes(337183737u, _3448)) + dotBytes(50274287u, _3490)) + dotBytes(84482561u, _3532)) + dotBytes(602534433u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0)), float16_t(1.0 / (exp2(float(int((((4294967120u + dotBytes(5123u, _3448)) + dotBytes(586213645u, _3490)) + dotBytes(3926126860u, _3532)) + dotBytes(68158737u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0)))));
        float _4948 = float(int((((27u + dotBytes(4230220302u, _3448)) + dotBytes(200739585u, _3490)) + dotBytes(4193521379u, _3532)) + dotBytes(16707557u, _3574)));
        float _4953 = exp2(_4948 * 0.0007044409285299479961395263671875);
        float _4955 = exp2(_4948 * (-0.0007044409285299479961395263671875));
        float _4962 = 2.0 / (exp2(float(int((((4294966418u + dotBytes(82000116u, _3448)) + dotBytes(67568597u, _3490)) + dotBytes(3706646509u, _3532)) + dotBytes(435886618u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0);
        float _4966 = 2.0 / (exp2(float(int((((4294966795u + dotBytes(4225251584u, _3448)) + dotBytes(4210425300u, _3490)) + dotBytes(403631319u, _3532)) + dotBytes(504165129u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0);
        float _4967 = _4962 * _4962;
        float _4968 = _4966 * _4966;
        float4 _4971 = asfloat(constants[1]);
        float _4979 = (_4971.z + (-0.5)) + (_4971.x * _3776);
        float _4980 = float(_4819) + 0.5;
        float _4983 = (_4971.w + (-0.5)) + (_4971.y * _4980);
        uint _4986 = uint(int(round(_4979)));
        uint _4987 = uint(int(round(_4983)));
        uint _4988 = _4987 + 4294967295u;
        float4 _4993 = asfloat(constants[0]);
        float _4995 = (float(_4988) - _4983) * _4993.w;
        uint _4996 = _4986 + 4294967295u;
        float _5000 = (float(_4996) - _4979) * _4993.z;
        float _5001 = _5000 * _4967;
        float _5004 = ((((_4953 - _4955) / (_4955 + _4953)) * 2.0) * _4962) * _4966;
        float _5005 = _4995 * _5004;
        float _5007 = (_4995 * _4995) * _4968;
        float _5012 = exp2((((_5005 + _5001) * _5000) + _5007) * (-3.2654933929443359375));
        uint4 _5015 = constants[4];
        uint _5017 = _5015.w + 4294967295u;
        uint4 _5020 = constants[5];
        uint _5022 = _5020.x + 4294967295u;
        uint _5025 = uint(min(int(uint(max(int(_4996), int(0u)))), int(_5017)));
        uint _5026 = uint(min(int(uint(max(int(_4988), int(0u)))), int(_5022)));
        const bool ox2 = _4986 != _3788, oy2 = _4987 != _3789;
        const float3 L_5032 = (oy2 ? c10 : c00);
        float _5057 = (float(_4986) - _4979) * _4993.z;
        float _5058 = _5057 * _4967;
        float _5063 = exp2((((_5005 + _5058) * _5057) + _5007) * (-3.2654933929443359375));
        uint _5066 = uint(min(int(uint(max(int(_4986), int(0u)))), int(_5017)));
        const float3 L_5067 = (oy2 ? c11 : c01);
        uint _5093 = _4986 + 1u;
        float _5096 = (float(_5093) - _4979) * _4993.z;
        float _5097 = _5096 * _4967;
        float _5102 = exp2((((_5005 + _5097) * _5096) + _5007) * (-3.2654933929443359375));
        uint _5105 = uint(min(int(uint(max(int(_5093), int(0u)))), int(_5017)));
        const float3 L_5106 = (oy2 ? c12 : c02);
        float _5134 = (float(_4987) - _4983) * _4993.w;
        float _5135 = _5134 * _5004;
        float _5137 = (_5134 * _5134) * _4968;
        float _5142 = exp2((((_5135 + _5001) * _5000) + _5137) * (-3.2654933929443359375));
        uint _5145 = uint(min(int(uint(max(int(_4987), int(0u)))), int(_5022)));
        const float3 L_5146 = (oy2 ? c20 : c10);
        float _5176 = exp2((((_5135 + _5058) * _5057) + _5137) * (-3.2654933929443359375));
        const float3 L_5178 = (oy2 ? c21 : c11);
        float _5208 = exp2((((_5135 + _5097) * _5096) + _5137) * (-3.2654933929443359375));
        const float3 L_5210 = (oy2 ? c22 : c12);
        uint _5236 = _4987 + 1u;
        float _5239 = (float(_5236) - _4983) * _4993.w;
        float _5240 = _5239 * _5004;
        float _5242 = (_5239 * _5239) * _4968;
        float _5247 = exp2((((_5240 + _5001) * _5000) + _5242) * (-3.2654933929443359375));
        uint _5250 = uint(min(int(uint(max(int(_5236), int(0u)))), int(_5022)));
        const float3 L_5251 = (oy2 ? c30 : c20);
        float _5281 = exp2((((_5240 + _5058) * _5057) + _5242) * (-3.2654933929443359375));
        const float3 L_5283 = (oy2 ? c31 : c21);
        float _5306 = (((((((L_5067.x * _5063) + (L_5032.x * _5012)) + (L_5106.x * _5102)) + (L_5146.x * _5142)) + (L_5178.x * _5176)) + (L_5210.x * _5208)) + (L_5251.x * _5247)) + (L_5283.x * _5281);
        float _5307 = (((((((L_5067.y * _5063) + (L_5032.y * _5012)) + (L_5106.y * _5102)) + (L_5146.y * _5142)) + (L_5178.y * _5176)) + (L_5210.y * _5208)) + (L_5251.y * _5247)) + (L_5283.y * _5281);
        float _5308 = (((((((L_5067.z * _5063) + (L_5032.z * _5012)) + (L_5106.z * _5102)) + (L_5146.z * _5142)) + (L_5178.z * _5176)) + (L_5210.z * _5208)) + (L_5251.z * _5247)) + (L_5283.z * _5281);
        float _5313 = exp2((((_5240 + _5097) * _5096) + _5242) * (-3.2654933929443359375));
        float _5314 = (((((((_5063 + _5012) + _5102) + _5142) + _5176) + _5208) + _5247) + _5281) + _5313;
        const float3 L_5315 = (oy2 ? c32 : c22);
        float _5347 = 1.0 / (exp2(float(int((((175u + dotBytes(2132404176u, _3448)) + dotBytes(335151977u, _3490)) + dotBytes(219214022u, _3532)) + dotBytes(4044113365u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0);
        float _5348 = 1.0 - _5347;
        float16_t4 _5359 = ((float16_t4)(T9.Load(int3(((int2)(uint2(_3600, _4819))), 0))));
        float _5369 = (float(_5359.x) * _5347) + (_5348 * ((_5306 + (L_5315.x * _5313)) / _5314));
        float _5370 = (float(_5359.y) * _5347) + (_5348 * ((_5307 + (L_5315.y * _5313)) / _5314));
        float _5371 = (float(_5359.z) * _5347) + (_5348 * ((_5308 + (L_5315.z * _5313)) / _5314));
        U1[((int2)(uint2(_3600, _4819)))] = float4(_5369, _5370, _5371, _5369);
        float _5397;
        float _5398;
        float _5399;
        if (_3599)
        {
            _5397 = max((exp2(_5369 * 12.28870391845703125) + (-1.0)) * 0.006666666828095912933349609375, 0.0) / _3594;
            _5398 = max((exp2(_5370 * 12.28870391845703125) + (-1.0)) * 0.006666666828095912933349609375, 0.0) / _3594;
            _5399 = max((exp2(_5371 * 12.28870391845703125) + (-1.0)) * 0.006666666828095912933349609375, 0.0) / _3594;
        }
        else
        {
            _5397 = _5369;
            _5398 = _5370;
            _5399 = _5371;
        }
        float _5403 = min(max(_5397, 0.0), 64000.0);
        writeOutput(((int2)(uint2(_3600, _4819))), float3(_5403, min(max(_5398, 0.0), 64000.0), min(max(_5399, 0.0), 64000.0)));
        U6[((int2)(uint2(_4225, _4819)))] = ((float4)(float16_t4(float16_t(1.0 / (exp2(float(int((((51u + dotBytes(3958444789u, _3448)) + dotBytes(81988095u, _3490)) + dotBytes(4094302196u, _3532)) + dotBytes(3641251828u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0)), float16_t(1.0 / (exp2(float(int((((50u + dotBytes(4228648175u, _3448)) + dotBytes(3974163444u, _3490)) + dotBytes(166715386u, _3532)) + dotBytes(3320908029u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0)), float16_t(1.0 / (exp2(float(int((((4294967006u + dotBytes(252377328u, _3448)) + dotBytes(66060031u, _3490)) + dotBytes(4127926533u, _3532)) + dotBytes(637402151u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0)), float16_t(1.0 / (exp2(float(int((((4294967120u + dotBytes(17043724u, _3448)) + dotBytes(552857860u, _3490)) + dotBytes(4010470672u, _3532)) + dotBytes(68486154u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0)))));
        float _5541 = float(int((((27u + dotBytes(4197059344u, _3448)) + dotBytes(184028931u, _3490)) + dotBytes(4210299360u, _3532)) + dotBytes(16444640u, _3574)));
        float _5546 = exp2(_5541 * 0.0007044409285299479961395263671875);
        float _5548 = exp2(_5541 * (-0.0007044409285299479961395263671875));
        float _5555 = 2.0 / (exp2(float(int((((4294966418u + dotBytes(183574763u, _3448)) + dotBytes(655487199u, _3490)) + dotBytes(3924427524u, _3532)) + dotBytes(405083382u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0);
        float _5559 = 2.0 / (exp2(float(int((((4294966795u + dotBytes(64696313u, _3448)) + dotBytes(251522015u, _3490)) + dotBytes(571144163u, _3532)) + dotBytes(455340541u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0);
        float _5560 = _5555 * _5555;
        float _5561 = _5559 * _5559;
        float4 _5564 = asfloat(constants[1]);
        float _5571 = (_5564.z + (-0.5)) + (_5564.x * _4383);
        float _5574 = (_5564.w + (-0.5)) + (_5564.y * _4980);
        uint _5577 = uint(int(round(_5571)));
        uint _5578 = uint(int(round(_5574)));
        uint _5579 = _5578 + 4294967295u;
        float4 _5584 = asfloat(constants[0]);
        float _5586 = (float(_5579) - _5574) * _5584.w;
        uint _5587 = _5577 + 4294967295u;
        float _5591 = (float(_5587) - _5571) * _5584.z;
        float _5592 = _5591 * _5560;
        float _5595 = ((((_5546 - _5548) / (_5548 + _5546)) * 2.0) * _5555) * _5559;
        float _5596 = _5586 * _5595;
        float _5598 = (_5586 * _5586) * _5561;
        float _5603 = exp2((((_5596 + _5592) * _5591) + _5598) * (-3.2654933929443359375));
        uint4 _5606 = constants[4];
        uint _5608 = _5606.w + 4294967295u;
        uint4 _5611 = constants[5];
        uint _5613 = _5611.x + 4294967295u;
        uint _5616 = uint(min(int(uint(max(int(_5587), int(0u)))), int(_5608)));
        uint _5617 = uint(min(int(uint(max(int(_5579), int(0u)))), int(_5613)));
        const bool ox3 = _5577 != _3788, oy3 = _5578 != _3789;
        const float3 L_5623 = (oy3 ? (ox3 ? c11 : c10) : (ox3 ? c01 : c00));
        float _5648 = (float(_5577) - _5571) * _5584.z;
        float _5649 = _5648 * _5560;
        float _5654 = exp2((((_5596 + _5649) * _5648) + _5598) * (-3.2654933929443359375));
        uint _5657 = uint(min(int(uint(max(int(_5577), int(0u)))), int(_5608)));
        const float3 L_5658 = (oy3 ? (ox3 ? c12 : c11) : (ox3 ? c02 : c01));
        uint _5684 = _5577 + 1u;
        float _5687 = (float(_5684) - _5571) * _5584.z;
        float _5688 = _5687 * _5560;
        float _5693 = exp2((((_5596 + _5688) * _5687) + _5598) * (-3.2654933929443359375));
        uint _5696 = uint(min(int(uint(max(int(_5684), int(0u)))), int(_5608)));
        const float3 L_5697 = (oy3 ? (ox3 ? c13 : c12) : (ox3 ? c03 : c02));
        float _5725 = (float(_5578) - _5574) * _5584.w;
        float _5726 = _5725 * _5595;
        float _5728 = (_5725 * _5725) * _5561;
        float _5733 = exp2((((_5726 + _5592) * _5591) + _5728) * (-3.2654933929443359375));
        uint _5736 = uint(min(int(uint(max(int(_5578), int(0u)))), int(_5613)));
        const float3 L_5737 = (oy3 ? (ox3 ? c21 : c20) : (ox3 ? c11 : c10));
        float _5767 = exp2((((_5726 + _5649) * _5648) + _5728) * (-3.2654933929443359375));
        const float3 L_5769 = (oy3 ? (ox3 ? c22 : c21) : (ox3 ? c12 : c11));
        float _5799 = exp2((((_5726 + _5688) * _5687) + _5728) * (-3.2654933929443359375));
        const float3 L_5801 = (oy3 ? (ox3 ? c23 : c22) : (ox3 ? c13 : c12));
        uint _5827 = _5578 + 1u;
        float _5830 = (float(_5827) - _5574) * _5584.w;
        float _5831 = _5830 * _5595;
        float _5833 = (_5830 * _5830) * _5561;
        float _5838 = exp2((((_5831 + _5592) * _5591) + _5833) * (-3.2654933929443359375));
        uint _5841 = uint(min(int(uint(max(int(_5827), int(0u)))), int(_5613)));
        const float3 L_5842 = (oy3 ? (ox3 ? c31 : c30) : (ox3 ? c21 : c20));
        float _5872 = exp2((((_5831 + _5649) * _5648) + _5833) * (-3.2654933929443359375));
        const float3 L_5874 = (oy3 ? (ox3 ? c32 : c31) : (ox3 ? c22 : c21));
        float _5897 = (((((((L_5658.x * _5654) + (L_5623.x * _5603)) + (L_5697.x * _5693)) + (L_5737.x * _5733)) + (L_5769.x * _5767)) + (L_5801.x * _5799)) + (L_5842.x * _5838)) + (L_5874.x * _5872);
        float _5898 = (((((((L_5658.y * _5654) + (L_5623.y * _5603)) + (L_5697.y * _5693)) + (L_5737.y * _5733)) + (L_5769.y * _5767)) + (L_5801.y * _5799)) + (L_5842.y * _5838)) + (L_5874.y * _5872);
        float _5899 = (((((((L_5658.z * _5654) + (L_5623.z * _5603)) + (L_5697.z * _5693)) + (L_5737.z * _5733)) + (L_5769.z * _5767)) + (L_5801.z * _5799)) + (L_5842.z * _5838)) + (L_5874.z * _5872);
        float _5904 = exp2((((_5831 + _5688) * _5687) + _5833) * (-3.2654933929443359375));
        float _5905 = (((((((_5654 + _5603) + _5693) + _5733) + _5767) + _5799) + _5838) + _5872) + _5904;
        const float3 L_5906 = (oy3 ? (ox3 ? c33 : c32) : (ox3 ? c23 : c22));
        float _5938 = 1.0 / (exp2(float(int((((175u + dotBytes(989003236u, _3448)) + dotBytes(4006483742u, _3490)) + dotBytes(3678458846u, _3532)) + dotBytes(4274259915u, _3574))) * (-0.0007044409285299479961395263671875)) + 1.0);
        float _5939 = 1.0 - _5938;
        float16_t4 _5950 = ((float16_t4)(T9.Load(int3(((int2)(uint2(_4225, _4819))), 0))));
        float _5960 = (float(_5950.x) * _5938) + (_5939 * ((_5897 + (L_5906.x * _5904)) / _5905));
        float _5961 = (float(_5950.y) * _5938) + (_5939 * ((_5898 + (L_5906.y * _5904)) / _5905));
        float _5962 = (float(_5950.z) * _5938) + (_5939 * ((_5899 + (L_5906.z * _5904)) / _5905));
        U1[((int2)(uint2(_4225, _4819)))] = float4(_5960, _5961, _5962, _5960);
        float _5988;
        float _5989;
        float _5990;
        if (_3599)
        {
            _5988 = max((exp2(_5960 * 12.28870391845703125) + (-1.0)) * 0.006666666828095912933349609375, 0.0) / _3594;
            _5989 = max((exp2(_5961 * 12.28870391845703125) + (-1.0)) * 0.006666666828095912933349609375, 0.0) / _3594;
            _5990 = max((exp2(_5962 * 12.28870391845703125) + (-1.0)) * 0.006666666828095912933349609375, 0.0) / _3594;
        }
        else
        {
            _5988 = _5960;
            _5989 = _5961;
            _5990 = _5962;
        }
        float _5994 = min(max(_5988, 0.0), 64000.0);
        writeOutput(((int2)(uint2(_4225, _4819))), float3(_5994, min(max(_5989, 0.0), 64000.0), min(max(_5990, 0.0), 64000.0)));
    }
    watchEnd(all(groupId.xy == 0) && threadIndex == 0);
}
