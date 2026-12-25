// the corner's text with what is behind it seen through. The block is made on the processor (overlay.cpp), colours already
// times their alpha; the card's blending puts it over the picture.
ByteAddressBuffer block : register(t0);
cbuffer Constants : register(b0) { uint2 place; uint row; };
#define ROOT "SRV(t0), RootConstants(num32BitConstants=3, b0)"
[RootSignature(ROOT)] float4 vs(uint i : SV_VertexID) : SV_Position { return float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0, 1); }
[RootSignature(ROOT)] float4 ps(float4 position : SV_Position) : SV_Target
{
	const uint2 p = uint2(position.xy) - place;
	const uint c = block.Load(p.y * row + p.x * 4);
	return float4(uint4(c, c >> 8, c >> 16, c >> 24) & 255) / 255;
}
