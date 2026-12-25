// npu-fsr4 effects: which of the game's compute shaders are swapped for one of shaders\empty.hlsl, when an effect rests by shader.
// The number is the shader's fingerprint in the game (2.51). REDGraph writes those each step of the picture uses, with
// RenderGraphDump under [Diagnostics] in REDGraph.ini. One the game does not have is never swapped, and does no harm.
#pragma once

namespace {

struct GameShader {
    EffectIdx effect;
    const char* hash;
};
constexpr GameShader kGameShaders[] = {
    {kEffWater, "6dbb731a7d34ebf7a1c1e8b3cc4c48de"},
    {kEffWater, "0c6991c3e03a32e22617c64cb86cb817"},
    {kEffWater, "43dd759a92dc682d9ce82043201b21f1"},
    {kEffClouds, "5a797c97666c7278cf37d1aef96c77db"},
    {kEffClouds, "f474a16c65614125d4c154def9a8ed84"},
    {kEffClouds, "4efcf06c68afa4a00ee27e55a2bd87fa"},
    {kEffRipples, "b2286ad7b120ea9c6172a9996718dc15"},
    {kEffRipples, "1b6aaa61831597f224cec06f9eaa69fd"},
    {kEffCas, "25700d47fe5b30c32b4c6059be88cc10"},
};

}  // namespace
