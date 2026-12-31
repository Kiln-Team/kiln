// SPDX-License-Identifier: MIT
// Animated glowing frost runes sweeping up the blade (solid surface hook, Kiln 1.1).
// Built with: kiln-vfxcook surface build --mod mods/samples/MaterialSample
#include "kiln_solid.hlsl"

void blade_runes(inout KilnSolid s, KilnSolidContext c)
{
    float speed = c.c0.x;      // pulse speed (cycles/s)
    float strength = c.c0.y;   // extra glow strength
    float rim = c.c0.z;        // frost rim sheen at grazing angles

    // A wave travels along the blade's local Y axis (stays anchored as the sword swings).
    float wave = 0.5f + 0.5f * sin(c.modelPosition.y * 10.0f - c.time * speed * 6.2831853f);
    float band = smoothstep(0.45f, 0.95f, wave);

    // Fine crystalline shimmer, faded out where pixels are wider than the pattern.
    float detail = kiln_fade2(0.06f, c.uvFootprint);
    float glint = smoothstep(0.35f, 0.85f, kiln_noise2(c.uv * 18.0f + float2(0.0f, -c.time * 0.4f))) * detail;

    // Pulse the blade's existing rune glow and add subtle frost sheen along the edges.
    float expScale = lerp(1.0f, c.exposure, 0.75f);
    float fresnel = kiln_fresnel(s.normal, c.viewDirection, 3.0f) * rim;
    s.emissive = s.emissive * (0.6f + 0.8f * band) + c.tint * ((band * 0.35f + glint * 0.4f) * strength * expScale);
    s.color = lerp(s.color, c.tint, fresnel * 0.5f);
    s.roughness = lerp(s.roughness, 0.12f, max(band * 0.35f, fresnel));
}

#define KILN_SOLID blade_runes
#include "kiln_solid_main.hlsl"
