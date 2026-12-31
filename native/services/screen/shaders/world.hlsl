// SPDX-License-Identifier: MIT
// The effects between the finished world and the game's UI (world_pass.cpp; docs/re/frame-order.md). The maths of an effect is screen.hlsl's own;
// here is what differs: where the picture is in the game's frame, and how it is encoded there.
//
// The game writes this picture with a compute shader, and so does Kiln: cs_copy takes a copy, cs_world reads that and writes the pixels an
// effect changes. The others keep the game's bits. tests/frame_gpu.py checks it with the game's own shaders before and after it.
#include "screen.hlsl"

[[vk::binding(4, 0)]] cbuffer World
{
    float hdr;           // 1: the picture has Rec.2020 primaries and may go above 1
};
[[vk::binding(6, 0)]] RWTexture2D<float4> result;   // written without a format, as the game does: BGRA8 has none (without_format.py)

// The game's own encoding at this place: the sRGB curve without an end at 1, in Rec.709 (SDR) or Rec.2020 (HDR).
float3 to_linear(float3 v)
{
    float3 c = lerp(v / 12.92, pow((max(v, 0.0) + 0.055) / 1.055, 2.4), step(0.04045, v));
    return hdr > 0.5 ? mul(FromRec2020, c) : c;
}

float3 from_linear(float3 c)
{
    if (hdr > 0.5) c = mul(ToRec2020, c);
    c = max(c, 0.0);
    return lerp(c * 12.92, 1.055 * pow(c, 1.0 / 2.4) - 0.055, step(0.0031308, c));
}

[numthreads(8, 8, 1)]
void cs_copy(uint3 id : SV_DispatchThreadID)
{
    if (all(float2(id.xy) < resolution)) result[id.xy] = scene.Load(int3(id.xy, 0));
}

[numthreads(8, 8, 1)]
void cs_world(uint3 id : SV_DispatchThreadID)
{
    if (any(float2(id.xy) >= resolution)) return;
    float4 source = scene.Load(int3(id.xy, 0));
    float aspect = resolution.x / resolution.y;
    float2 away = ((id.xy + 0.5) / resolution - 0.5) * float2(aspect, 1.0);
    float corner = length(away) / (0.5 * sqrt(aspect * aspect + 1.0));   // for the vignette, as ps_main has it
    float3 c = to_linear(source.rgb);
    for (uint i = 0; i < effectCount; ++i)
        c = apply(effects[i], c, corner);
    result[id.xy] = float4(from_linear(c), source.a);
}
