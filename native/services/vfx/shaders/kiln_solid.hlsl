// SPDX-License-Identifier: MIT
// The solid surface kit for mods (since 1.1.0): what a solid material's hook sees and may change, plus pure helpers. No buffer,
// no binding, no texture: a hook module built from this file and kiln_solid_main.hlsl can't read anything but the values Kiln hands it,
// and the material's own "pictures" through kiln_picture (since 1.1.1), whose bodies Kiln writes.
// Guide: docs/kiln/modding/materials.md.
//
//   #include "kiln_solid.hlsl"
//   void lava_cracks(inout KilnSolid s, KilnSolidContext c)
//   {
//       float n = kiln_noise3(c.modelPosition * c.c0.x + float3(0.0f, c.time * c.c0.y, 0.0f));
//       float crack = smoothstep(0.35f, 0.65f, n);
//       s.emissive += c.tint * (crack * c.c0.z * lerp(1.0f, c.exposure, 0.75f));
//       s.roughness = lerp(s.roughness, 0.15f, crack);
//   }
//   #define KILN_SOLID lava_cracks
//   #include "kiln_solid_main.hlsl"
//
// KILN_SOLID(inout KilnSolid s, KilnSolidContext c) adjusts a solid pixel after the game has sampled the material's own pictures
// (albedo, normal, metallic, roughness, ao, emissive, tint masks, dissolve) and before the game's highlight, weather (wetness, frost,
// snow) and G-buffer packing run. Kiln sanitizes every output field (non-finite values become 0, or the pre-hook normal for s.normal;
// colour, roughness, metallic, ao and reflectance are clamped to 0..1; emissive to 0..65408; normal is re-normalised).
// Kiln's cook verifies the hook module and links it into Kiln's solid surface module: every loop gets an iteration cap and every
// array index is clamped. No derivatives (ddx, fwidth), discard, textures or buffers of its own: c.uvFootprint, c.worldFootprint and
// c.modelFootprint stand in for fwidth, kiln_picture for a texture.
#ifndef KILN_SOLID_HLSL
#define KILN_SOLID_HLSL
#include "kiln_vfx_params.h"   // KILN_SOLID_ABI
#include "kiln_math.hlsl"

// ---- what a hook may change -----------------------------------------------------------------------------------------------------
struct KilnSolid
{
    float3 color;        // linear RGB albedo (clamped to 0..1)
    float3 normal;       // world-space unit normal (re-normalised; falls back to pre-hook normal if zero or non-finite)
    float  roughness;    // perceptual roughness, 0..1
    float  metallic;     // metalness, 0..1
    float3 emissive;     // linear HDR glow (clamped to 0..65408)
    float  ao;           // ambient occlusion, 0..1
    float  reflectance;  // non-metal specular reflectance, 0..1 (default 0.503)
};

// ---- what a hook sees (read-only) -----------------------------------------------------------------------------------------------
struct KilnSolidContext
{
    float2 uv;               // texture coordinates (from the model)
    float2 uvFootprint;      // fwidth(uv), for anti-aliased UV patterns
    float3 worldPosition;    // world position, metres
    float  worldFootprint;   // length(fwidth(worldPosition)), metres per pixel
    float3 modelPosition;    // local/bind-pose model position, metres (stays anchored on skinned and bending models)
    float  modelFootprint;   // length(fwidth(modelPosition)), metres per pixel
    float3 viewDirection;    // unit vector from the surface towards the camera (world space)
    float3 vertexNormal;     // the model's own normal without the normal map, unit, world space (flipped on back faces with flipBackNormals)
    float3 tangent;          // unit vector along +U, world space
    float3 bitangent;        // unit vector along +V, world space
    float4 vertexColor;      // model vertex colour (RGBA)
    float  coverage;         // layer-0 albedo alpha (read-only; cutouts and dithered materials cut in the depth pass)
    float  time;             // game time, seconds
    float  exposure;         // camera exposure factor (multiply emissive by lerp(1.0, c.exposure, 0.75) to match game emissive)
    float  frontFacing;      // +1 on front face, -1 on back face
    float3 tint;             // the material's "tint", linear RGB
    float4 c0;               // the material's "shaderConstants"[0..3]; 0 past the end of the list
    float4 c1;               // [4..7]
    float4 c2;               // [8..11]
    float4 c3;               // [12..15]
};

// ---- what a cut function sees (read-only, since 1.1.1; Kiln checks and links it, the game's depth and shadow passes don't call it yet) ----
// float f(KilnCutContext c), named by KILN_CUT: below 0 there is nothing at this point. It sees what is the same in every pass.
struct KilnCutContext
{
    float2 uv;               // texture coordinates (from the model)
    float3 modelPosition;    // local/bind-pose model position, metres (stays anchored on skinned and bending models)
    float  time;             // game time, seconds
    float3 tint;             // the material's "tint", linear RGB
    float4 c0;               // the material's "shaderConstants"[0..3]; 0 past the end of the list
    float4 c1;               // [4..7]
    float4 c2;               // [8..11]
    float4 c3;               // [12..15]
};

// ---- the material's own pictures (since 1.1.1) ----------------------------------------------------------------------------------
// The picture at `slot` (0 to 3) of the material's "pictures", at `uv`: filtered, repeating, in linear RGB. 0 where the material gives none.
// Kiln writes the bodies: a Kiln before 1.1.1 reads 0 everywhere.
//
// The size step comes from how fast uv changes from pixel to pixel. Use this one outside of an if and a loop: inside, the neighbouring
// pixels may not have worked out their uv, and the step is a guess (kiln-vfxcook surface build warns).
float4 kiln_picture(uint slot, float2 uv) { return float4(0.0f, 0.0f, 0.0f, 0.0f); }
// The same with the size step for `footprint`, how much of the picture a pixel covers in u and in v: c.uvFootprint, times what uv was
// scaled by. Works anywhere, and is the one for a uv that jumps (kiln_flipbook, frac), where the other draws a seam.
float4 kiln_picture(uint slot, float2 uv, float2 footprint) { return float4(0.0f, 0.0f, 0.0f, 0.0f); }
// Where frame `frame` lies in a picture that holds `columns` by `rows` smaller ones, counted from the top left along the rows. Past the
// last it starts again. The footprint shrinks with it: kiln_picture(0, kiln_flipbook(c.uv, 4, 4, c.time * 12.0f), c.uvFootprint / 4.0f).
float2 kiln_flipbook(float2 uv, uint columns, uint rows, float frame)
{
    uint across = clamp(columns, 1u, 4096u), down = clamp(rows, 1u, 4096u), count = across * down;
    int f = int(floor(frame));
    uint n = f >= 0 ? uint(f) % count : count - 1u - uint(-(f + 1)) % count;  // no % of a number below 0: a graphics card may answer anything
    return (frac(uv) + float2(float(n % across), float(n / across))) / float2(float(across), float(down));
}

// ---- helpers --------------------------------------------------------------------------------------------------------------------
// shaderConstants[i], 0..15 (others read 0).
float kiln_constant(KilnSolidContext c, uint i)
{
    float4 v = i < 4u ? c.c0 : i < 8u ? c.c1 : i < 12u ? c.c2 : c.c3;
    return i < 16u ? v[i & 3u] : 0.0f;
}
float kiln_constant(KilnCutContext c, uint i)
{
    float4 v = i < 4u ? c.c0 : i < 8u ? c.c1 : i < 12u ? c.c2 : c.c3;
    return i < 16u ? v[i & 3u] : 0.0f;
}
// The same values for the KILN_CUT function, so a KILN_SOLID function can ask it how far away the edge is (a glowing rim).
KilnCutContext kiln_cut_context(KilnSolidContext c)
{
    KilnCutContext k;
    k.uv = c.uv;
    k.modelPosition = c.modelPosition;
    k.time = c.time;
    k.tint = c.tint;
    k.c0 = c.c0;
    k.c1 = c.c1;
    k.c2 = c.c2;
    k.c3 = c.c3;
    return k;
}
// Coverage 0..1 of lines `width` wide every `spacing` along one axis, smoothed over `footprint`.
float kiln_line(float x, float spacing, float width, float footprint)
{
    float d = abs(frac(x / spacing + 0.5f) - 0.5f) * spacing;
    return saturate((0.5f * width - d) / max(footprint, 1e-6f) + 0.5f);
}
// 1 for detail of `size` seen up close, towards 0 where a pixel covers it (prevents shimmering at distance). `size` and `footprint`
// in the same unit: metres with worldFootprint or modelFootprint, UV with uvFootprint.
float kiln_fade(float size, float footprint)
{
    return saturate(2.0f - 4.0f * footprint / max(size, 1e-6f));
}
float kiln_fade(float size, float2 footprint) { return kiln_fade(size, max(footprint.x, footprint.y)); }
// Value noise in -1..1, smooth, pure arithmetic (no texture), in 2D and 3D.
float kiln_hash2(float2 p)
{
    p = frac(p * float2(0.3183099f, 0.3678794f) + 0.1f);
    p *= 17.0f;
    return frac(p.x * p.y * (p.x + p.y)) * 2.0f - 1.0f;
}
float kiln_noise2(float2 p)
{
    float2 i = floor(p);
    float2 f = p - i;
    float2 u = f * f * (3.0f - 2.0f * f);
    return lerp(lerp(kiln_hash2(i), kiln_hash2(i + float2(1.0f, 0.0f)), u.x),
                lerp(kiln_hash2(i + float2(0.0f, 1.0f)), kiln_hash2(i + float2(1.0f, 1.0f)), u.x), u.y);
}
float kiln_hash3(float3 p)
{
    p = frac(p * float3(0.1031f, 0.1030f, 0.0973f));
    p += dot(p, p.yxz + 33.33f);
    return frac((p.x + p.y) * p.z) * 2.0f - 1.0f;
}
float kiln_noise3(float3 p)
{
    float3 i = floor(p);
    float3 f = p - i;
    float3 u = f * f * (3.0f - 2.0f * f);
    float n000 = kiln_hash3(i + float3(0.0f, 0.0f, 0.0f));
    float n100 = kiln_hash3(i + float3(1.0f, 0.0f, 0.0f));
    float n010 = kiln_hash3(i + float3(0.0f, 1.0f, 0.0f));
    float n110 = kiln_hash3(i + float3(1.0f, 1.0f, 0.0f));
    float n001 = kiln_hash3(i + float3(0.0f, 0.0f, 1.0f));
    float n101 = kiln_hash3(i + float3(1.0f, 0.0f, 1.0f));
    float n011 = kiln_hash3(i + float3(0.0f, 1.0f, 1.0f));
    float n111 = kiln_hash3(i + float3(1.0f, 1.0f, 1.0f));
    return lerp(lerp(lerp(n000, n100, u.x), lerp(n010, n110, u.x), u.y),
                lerp(lerp(n001, n101, u.x), lerp(n011, n111, u.x), u.y), u.z);
}
// Schlick-like grazing angle term in 0..1: 0 facing the camera, 1 at the silhouette.
float kiln_fresnel(float3 normal, float3 viewDir, float power)
{
    return pow(saturate(1.0f - abs(dot(normal, viewDir))), max(power, 0.01f));
}
// Convert a tangent-space normal (x along +U, y along +V, z along vertexNormal) into world space.
float3 kiln_tangent_normal(KilnSolidContext c, float3 tn)
{
    float3 n = c.tangent * tn.x + c.bitangent * tn.y + c.vertexNormal * tn.z;
    float len2 = dot(n, n);
    return len2 > 1e-12f ? n * rsqrt(len2) : c.vertexNormal;
}
// An sRGB colour (as a colour picker shows it) in the linear RGB a hook works in.
float3 kiln_srgb(float3 c) { return float3(kSrgbToLinear(c.r), kSrgbToLinear(c.g), kSrgbToLinear(c.b)); }

#endif
