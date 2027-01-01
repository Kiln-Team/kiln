// SPDX-License-Identifier: MIT
// Kiln's solid surface module with link points, for solid materials (cook/spvlink.cpp, "solid surfaces"). Shipped as
// build/surface/kiln_solid_linkable.spv, never served on its own. The cook copies kiln_solid_hook once per distinct mod hook and links
// each hook into its copy, and writes the bodies of kiln_solid_case and kiln_solid_call: a switch over the start's tags (bits 18..30
// of PbrRfxRenderMaterial.flags), one case per solid material with a hook, holding its tint and constants. build.sh marks those four
// functions DontInline so spirv-opt keeps them apart; graft_solid_surface strips DontInline when grafting into Model_GBuffer so GPU
// drivers inline them inside the untaken branch without call-stack spills (docs/re/shaders.md 8.3).
//
// kiln_solid_dispatch is what goes into the game's Model_GBuffer fragment shaders (docs/re/shaders.md 8.2): it takes the packed
// pixel context and surface values, skips unknown tags without changing anything, runs the mod's hook and sanitizes all 7 outputs
// before the game's highlight, weather and G-buffer packing run. cs_main is a test entry for the harnesses.
//
// The two kiln_picture stay functions of their own too (DontInline): the cook links every hook's reads to them, and the graft writes their
// bodies out of what the game's shader has (solid_graft.cpp). Here, and in the harnesses' test entry, they read 0.
#include "kiln_solid.hlsl"

// A link point: the cook makes one copy per distinct hook module. It never runs itself; its reads keep the compiler from dropping both forms.
void kiln_solid_hook(inout KilnSolid s, KilnSolidContext c) { s.ao += kiln_picture(0u, c.uv).x + kiln_picture(0u, c.uv, c.uvFootprint).x; }

// Written by the cook: for a tag, fills c.tint and c.c0..c3. false: no such tag.
bool kiln_solid_case(uint tag, inout KilnSolidContext c)
{
    c.tint = float3(1.0f, 1.0f, 1.0f);
    c.c0 = float4(0.0f, 0.0f, 0.0f, 0.0f);
    c.c1 = c.c0;
    c.c2 = c.c0;
    c.c3 = c.c0;
    return tag == 0xffffffffu;
}

// Written by the cook: for a tag, calls its material's hook copy.
void kiln_solid_call(uint tag, inout KilnSolid s, KilnSolidContext c) { kiln_solid_hook(s, c); }

// Sanitize what a hook wrote before highlight, weather and G-buffer packing. Integer exponent checks resist fast-math stripping isnan.
void kiln_solid_finish(inout KilnSolid s, float3 origNormal)
{
    uint3 bc = asuint(s.color);
    s.color = float3((bc.x & 0x7f800000u) == 0x7f800000u ? 0.0f : saturate(s.color.x),
                     (bc.y & 0x7f800000u) == 0x7f800000u ? 0.0f : saturate(s.color.y),
                     (bc.z & 0x7f800000u) == 0x7f800000u ? 0.0f : saturate(s.color.z));

    uint3 bn = asuint(s.normal);
    if (any((bn & 0x7f800000u) == 0x7f800000u)) {
        s.normal = origNormal;
    } else {
        float m = max(abs(s.normal.x), max(abs(s.normal.y), abs(s.normal.z)));
        s.normal = m > 1e-6f ? normalize(s.normal / m) : origNormal;
    }

    uint br = asuint(s.roughness);
    s.roughness = (br & 0x7f800000u) == 0x7f800000u ? 0.0f : saturate(s.roughness);

    uint bm = asuint(s.metallic);
    s.metallic = (bm & 0x7f800000u) == 0x7f800000u ? 0.0f : saturate(s.metallic);

    uint3 be = asuint(s.emissive);
    s.emissive = float3((be.x & 0x7f800000u) == 0x7f800000u ? 0.0f : clamp(s.emissive.x, 0.0f, 65408.0f),
                        (be.y & 0x7f800000u) == 0x7f800000u ? 0.0f : clamp(s.emissive.y, 0.0f, 65408.0f),
                        (be.z & 0x7f800000u) == 0x7f800000u ? 0.0f : clamp(s.emissive.z, 0.0f, 65408.0f));

    uint ba = asuint(s.ao);
    s.ao = (ba & 0x7f800000u) == 0x7f800000u ? 0.0f : saturate(s.ao);

    uint bf = asuint(s.reflectance);
    s.reflectance = (bf & 0x7f800000u) == 0x7f800000u ? 0.0f : saturate(s.reflectance);
}

// The game hands over its interpolated normal, tangent and bitangent, which are shorter than 1 between vertices.
float3 kiln_solid_unit(float3 v) { return v * rsqrt(max(dot(v, v), 1e-20f)); }

// Packed entry called from the grafted Model_GBuffer fragment shader (standard scalar/float4 params only):
//   p0 = (uv.xy, uvFootprint.xy)
//   p1 = (worldPosition.xyz, worldFootprint)
//   p2 = (modelPosition.xyz, modelFootprint)
//   p3 = (viewDirection.xyz, time)
//   p4 = (vertexNormal.xyz, exposure)
//   p5 = (tangent.xyz, coverage)
//   p6 = (bitangent.xyz, frontFacing)
//   p7 = vertexColor
//   s0 = (color.rgb, ao)
//   s1 = (normal.xyz, roughness)
//   s2 = (emissive.rgb, metallic)
//   s3 = reflectance
void kiln_solid_dispatch(uint tag, float4 p0, float4 p1, float4 p2, float4 p3, float4 p4, float4 p5, float4 p6, float4 p7,
                         inout float4 s0, inout float4 s1, inout float4 s2, inout float s3)
{
    KilnSolidContext c = (KilnSolidContext)0;
    c.uv = p0.xy;
    c.uvFootprint = p0.zw;
    c.worldPosition = p1.xyz;
    c.worldFootprint = p1.w;
    c.modelPosition = p2.xyz;
    c.modelFootprint = p2.w;
    c.viewDirection = p3.xyz;
    c.time = p3.w;
    c.vertexNormal = kiln_solid_unit(p4.xyz);
    c.exposure = p4.w;
    c.tangent = kiln_solid_unit(p5.xyz);
    c.coverage = p5.w;
    c.bitangent = kiln_solid_unit(p6.xyz);
    c.frontFacing = p6.w;
    c.vertexColor = p7;
    if (!kiln_solid_case(tag, c)) return;

    KilnSolid s;
    s.color = s0.rgb;
    s.normal = s1.xyz;
    s.roughness = s1.w;
    s.metallic = s2.w;
    s.emissive = s2.rgb;
    s.ao = s0.w;
    s.reflectance = s3;
    float3 origN = s.normal;
    kiln_solid_call(tag, s, c);
    kiln_solid_finish(s, origN);
    s0 = float4(s.color, s.ao);
    s1 = float4(s.normal, s.roughness);
    s2 = float4(s.emissive, s.metallic);
    s3 = s.reflectance;
}

// The test entry: one probe of 64 words (256 bytes) per invocation.
// In:  [0] tag, [4..35] p0..p7, [36..48] s0..s3
// Out: [49..61] s0..s3
[[vk::binding(0, 0)]] RWByteAddressBuffer kiln_solid_probes;

[numthreads(1, 1, 1)]
void cs_main(uint3 id : SV_DispatchThreadID)
{
    uint at = id.x * 256u;
    uint tag = kiln_solid_probes.Load(at);
    float4 p0 = asfloat(kiln_solid_probes.Load4(at + 16u));
    float4 p1 = asfloat(kiln_solid_probes.Load4(at + 32u));
    float4 p2 = asfloat(kiln_solid_probes.Load4(at + 48u));
    float4 p3 = asfloat(kiln_solid_probes.Load4(at + 64u));
    float4 p4 = asfloat(kiln_solid_probes.Load4(at + 80u));
    float4 p5 = asfloat(kiln_solid_probes.Load4(at + 96u));
    float4 p6 = asfloat(kiln_solid_probes.Load4(at + 112u));
    float4 p7 = asfloat(kiln_solid_probes.Load4(at + 128u));
    float4 s0 = asfloat(kiln_solid_probes.Load4(at + 144u));
    float4 s1 = asfloat(kiln_solid_probes.Load4(at + 160u));
    float4 s2 = asfloat(kiln_solid_probes.Load4(at + 176u));
    float  s3 = asfloat(kiln_solid_probes.Load(at + 192u));
    kiln_solid_dispatch(tag, p0, p1, p2, p3, p4, p5, p6, p7, s0, s1, s2, s3);
    kiln_solid_probes.Store4(at + 196u, asuint(s0));
    kiln_solid_probes.Store4(at + 212u, asuint(s1));
    kiln_solid_probes.Store4(at + 228u, asuint(s2));
    kiln_solid_probes.Store(at + 244u, asuint(s3));
}
