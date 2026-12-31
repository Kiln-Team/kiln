// SPDX-License-Identifier: MIT
// The proof for docs/re/frame-order.md: today's screen effect (shaders/screen.hlsl, its code unchanged) on the finished picture under the
// game's UI, from a distance on. A test's shader, not one Kiln ships. frame_gpu.py runs it.
//
// The picture has the output size, the depth the render size, and the depth is sampled a little to the side each frame (the upscaler's or
// TAA's jitter). So one depth texel can't decide about a pixel: distance is turned into "how much" per texel, that is filtered, and it is
// kept from frame to frame within what this frame's texels allow. Two dispatches: cs_copy takes a copy of the picture, cs_world works out
// the amount and writes the pixels that change, the way the game's own last step writes the same image. cs_amount is the first half alone.
#include "screen.hlsl"

[[vk::binding(2, 0)]] Texture2D<float> depth;        // render size, reverse Z: 1 at the near plane, 0 at the far plane and for the sky
[[vk::binding(3, 0)]] [[spv::format_r16f]] RWTexture2D<float> kept;   // output size, stays from frame to frame
[[vk::binding(4, 0)]] cbuffer World
{
    float2 depthSize;
    float2 jitter;       // in depth texels: texel t holds what the camera without jitter sees at t + 0.5 - jitter
    float2 tangent;      // half the view's width and height at a distance of 1
    float nearPlane, farPlane;
    float from, full;    // metres from the eye: nothing before `from`, all of it from `full` on
    float sky;           // how much the sky gets
    float width;         // of the filter in depth texels, 1 to 3; 0: the nearest texel alone
    float keep;          // how much of the last frame's value stays, 0: none
    float hdr;           // 1: the picture has Rec.2020 primaries and may go above 1
    float loose;         // 1: the last frame's value isn't held within this frame's texels. Only to see that the test notices a trail
};
[[vk::binding(5, 0)]] SamplerState edge;
[[vk::binding(6, 0)]] RWTexture2D<float4> result;    // written without a format, as the game does: BGRA8 has none (frame_gpu.py sets it)

float far_enough(float d, float2 texel)
{
    if (d <= 0.0) return sky;
    float z = nearPlane * farPlane / (nearPlane + d * (farPlane - nearPlane));
    float2 at = (texel + 0.5 - jitter) / depthSize * 2.0 - 1.0;
    return smoothstep(from, full, z * length(float3(at * tangent, 1.0)));
}

// How much of a box of `width` texels around `v` each of four texels in a row covers.
float4 cover(float first, float v)
{
    float4 t = first + float4(0.0, 1.0, 2.0, 3.0);
    return max(min(t + 1.0, v + 0.5 * width) - max(t, v - 0.5 * width), 0.0) / width;
}

float work_out(uint2 id)
{
    float2 v = (id + 0.5) * depthSize / resolution + jitter;
    float2 last = depthSize - 1.0;
    if (width <= 0.0) {
        float2 t = clamp(floor(v), 0.0, last);
        return far_enough(depth.Load(int3(t, 0)), t);
    }
    float2 first = floor(v - 0.5) - 1.0;
    float4 across = cover(first.x, v.x), down = cover(first.y, v.y);
    float now = 0.0, low = 1.0, high = 0.0;
    for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i) {
            float2 at = first + float2(i, j) * 2.0;
            float4 d = depth.GatherRed(edge, (at + 1.0) / depthSize);   // (0,1) (1,1) (1,0) (0,0)
            float2 a = clamp(at, 0.0, last), b = clamp(at + 1.0, 0.0, last);
            float4 m = float4(far_enough(d.x, float2(a.x, b.y)), far_enough(d.y, b), far_enough(d.z, float2(b.x, a.y)), far_enough(d.w, a));
            float2 x = i == 0 ? across.xy : across.zw, y = j == 0 ? down.xy : down.zw;
            now += dot(m, float4(x.x * y.y, x.y * y.y, x.y * y.x, x.x * y.x));
            low = min(low, min(min(m.x, m.y), min(m.z, m.w)));
            high = max(high, max(max(m.x, m.y), max(m.z, m.w)));
        }
    // Where all the texels around agree there is nothing to remember, so nothing trails behind what moves.
    now = clamp(now, low, high);
    if (keep > 0.0) now = lerp(now, loose > 0.5 ? kept[id] : clamp(kept[id], low, high), keep);
    return now < 1.0 / 2048.0 ? 0.0 : now;   // too little to see: such a pixel must not be written again, in HDR that would round it
}

[numthreads(8, 8, 1)]
void cs_amount(uint3 id : SV_DispatchThreadID)
{
    if (all(float2(id.xy) < resolution)) kept[id.xy] = work_out(id.xy);
}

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
void cs_world(uint3 id : SV_DispatchThreadID)
{
    if (any(float2(id.xy) >= resolution)) return;
    float much = work_out(id.xy);
    kept[id.xy] = much;
    if (much <= 0.0) return;   // the game's own pixel stays
    float4 source = scene.Load(int3(id.xy, 0));
    float aspect = resolution.x / resolution.y;
    float2 away = ((id.xy + 0.5) / resolution - 0.5) * float2(aspect, 1.0);
    float corner = length(away) / (0.5 * sqrt(aspect * aspect + 1.0));   // for the vignette, as ps_main has it
    float3 c = to_linear(source.rgb);
    for (uint i = 0; i < effectCount; ++i) {
        Effect e = effects[i];
        e.shape.w *= much;
        c = apply(e, c, corner);
    }
    result[id.xy] = float4(from_linear(c), source.a);
}

[numthreads(8, 8, 1)]
void cs_copy(uint3 id : SV_DispatchThreadID)
{
    if (all(float2(id.xy) < resolution)) result[id.xy] = scene.Load(int3(id.xy, 0));
}

// Stands in for the game's own drawing in the test: the UI, and the world where the game's files aren't there.
float4 ps_copy(float4 position : SV_Position) : SV_Target0
{
    return scene.Load(int3(int2(position.xy), 0));
}
