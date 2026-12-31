// SPDX-License-Identifier: MIT
// Kiln's cut module with link points: where a solid material's own shader (KILN_CUT, since 1.1.1) leaves nothing of the surface
// (cook/spvlink.cpp, "solid surfaces"). Shipped as build/surface/kiln_cut_linkable.spv, never served on its own. Built and linked like
// kiln_solid_linkable.hlsl, from the same files of the mods, with the materials that cut only: the game's depth and shadow shaders are to
// take this module and not the whole surface code. The cook copies kiln_solid_cut once per distinct mod module and links each one's
// function into its copy, and writes the bodies of kiln_cut_case and kiln_cut_call, a switch over the start's tags (bits 18..30 of
// PbrRfxRenderMaterial.flags).
//
// kiln_cut_dispatch is what goes into the game's shaders (docs/re/shader-cut-and-pictures.md): true where the pixel is to be left out.
// Every pass hands it the same values for the same point of the model, so all of them leave out the same pixels.
//
// The two kiln_picture are as in kiln_solid_linkable.hlsl: the graft writes their bodies.
#include "kiln_solid.hlsl"

// A link point: the cook makes one copy per distinct hook module. It never runs itself; its reads keep the compiler from dropping both forms.
float kiln_solid_cut(KilnCutContext c) { return 1.0f + kiln_picture(0u, c.uv).x + kiln_picture(0u, c.uv, c.uv).x; }

// Written by the cook: for a tag, fills c.tint and c.c0..c3. false: no such tag, or its material doesn't cut.
bool kiln_cut_case(uint tag, inout KilnCutContext c)
{
    c.tint = float3(1.0f, 1.0f, 1.0f);
    c.c0 = float4(0.0f, 0.0f, 0.0f, 0.0f);
    c.c1 = c.c0;
    c.c2 = c.c0;
    c.c3 = c.c0;
    return tag == 0xffffffffu;
}

// Written by the cook: for a tag, calls its material's copy of the function. 1 for a tag it doesn't know.
float kiln_cut_call(uint tag, KilnCutContext c) { return kiln_solid_cut(c); }

// Below 0 the pixel is left out. By the bits, which fast math can't argue away: a NaN keeps the surface, and so does -0.
bool kiln_cut_dispatch(uint tag, float2 uv, float3 modelPosition, float time)
{
    KilnCutContext c = (KilnCutContext)0;
    c.uv = uv;
    c.modelPosition = modelPosition;
    c.time = time;
    if (!kiln_cut_case(tag, c)) return false;
    uint left = asuint(kiln_cut_call(tag, c));
    return left > 0x80000000u && left <= 0xff800000u;
}

// The test entry: one probe of 8 words (32 bytes) per invocation.
// In:  [0] tag, [1..2] uv, [3..5] modelPosition, [6] time
// Out: [7] 1 where the pixel is left out, else 0
[[vk::binding(0, 0)]] RWByteAddressBuffer kiln_cut_probes;

[numthreads(1, 1, 1)]
void cs_main(uint3 id : SV_DispatchThreadID)
{
    uint at = id.x * 32u;
    uint tag = kiln_cut_probes.Load(at);
    float2 uv = asfloat(kiln_cut_probes.Load2(at + 4u));
    float3 position = asfloat(kiln_cut_probes.Load3(at + 12u));
    float time = asfloat(kiln_cut_probes.Load(at + 24u));
    kiln_cut_probes.Store(at + 28u, kiln_cut_dispatch(tag, uv, position, time) ? 1u : 0u);
}
