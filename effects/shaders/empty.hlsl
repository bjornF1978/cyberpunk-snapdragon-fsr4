// What a compute shader of the game is swapped for in the pictures its effect skips: nothing is written, so what the picture
// before left stays. It names no resources, which is allowed under any root signature of the game's.
// "sharpening" stands in for the game's own sharpening, which is off in every picture: the picture goes on as it is.

[numthreads(1, 1, 1)]
void nothing() {}

// the places where the game has its input, output and sizes for this step
Texture2D<float4> source : register(t0);
SamplerState between : register(s11);
RWTexture2D<float4> target : register(u0);
cbuffer Sizes : register(b6) { float4 notUsed; float2 onePixel; }

[numthreads(8, 8, 1)]                                        // the game asks for one group for each 8x8 pixels
void sharpening(uint2 pixel : SV_DispatchThreadID)
{
	target[pixel] = float4(source.SampleLevel(between, (pixel + .5) * onePixel, 0).rgb, 1);
}
