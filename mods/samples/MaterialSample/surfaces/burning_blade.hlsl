// SPDX-License-Identifier: MIT
// A blade that burns away from its tip and grows back, with runes running along it (docs/kiln/modding/materials.md, "Cutting holes"; Kiln 1.1.1).
// Built with: kiln-vfxcook surface build --mod mods/samples/MaterialSample
#include "kiln_solid.hlsl"

// How much of the blade is left at this point, in metres. Below 0 there is nothing here.
float blade_left(KilnCutContext c)
{
    float burnt = 0.55f - 0.65f * cos(c.time * c.c0.y);                 // from -0.1 (whole) to 1.2 (all of it and a bit more), and back
    float ragged = kiln_picture(1, c.uv * float2(1.0f, 3.0f)).r;        // picture 1 is noise: it makes the edge ragged
    return c.c0.x * (1.0f - burnt) - c.modelPosition.y + 0.15f * ragged;
}

// What the rest of it looks like.
void burning_blade(inout KilnSolid s, KilnSolidContext c)
{
    float left = blade_left(kiln_cut_context(c));                       // the same number again: 0 at the edge of the hole
    float rim = 1.0f - smoothstep(0.0f, 0.06f, left);                   // 1 at the edge, 0 from 6 cm away on
    float rune = kiln_picture(0, c.uv + float2(0.0f, c.time * 0.1f)).r; // picture 0: runes, moving along the blade
    float3 glow = c.tint * (rune * c.c0.z) + float3(1.0f, 0.35f, 0.05f) * (rim * c.c0.w);
    s.emissive += glow * lerp(1.0f, c.exposure, 0.75f);
    s.color *= smoothstep(0.0f, 0.1f, left);                            // black where it is about to burn
}

#define KILN_SOLID burning_blade
#define KILN_CUT blade_left
#include "kiln_solid_main.hlsl"
