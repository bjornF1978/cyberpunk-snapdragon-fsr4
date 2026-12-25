// Keeps how a picture moved, how far away everything is and how bright it really is, for the faces: the
// game reuses its own textures before the picture is shown. The brightness is the game's own, before its tone mapping, times
// FSR 4's exposure, so that the numbers stay small.
Texture2D<float4> colour : register(t0);
Texture2D<float4> motion : register(t1);
Texture2D<float4> depth : register(t2);
Texture2D<float> exposure : register(t17);
RWTexture2D<float4> kept : register(u1);

[numthreads(8, 8, 1)]
void main(uint2 p : SV_DispatchThreadID)
{
	kept[p] = float4(motion[p].xy, depth[p].x, min(dot(max(colour[p].rgb, 0), float3(.2126, .7152, .0722)) * exposure[uint2(0, 0)], 6e4));
}
