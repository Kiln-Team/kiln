// SPDX-License-Identifier: MIT
// What frame_gpu.py measures Kiln's own way against (shaders/world.hlsl): other ways to turn the depth into "how much" for each pixel of the
// bigger picture. A test's shader, not one Kiln ships. Also the picture that stands in for what the game draws there.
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
    float width;         // of the filter in depth texels, 1 to 3; 0: the nearest texel alone
    float keep;          // how much of the last frame's value stays, 0: none. It isn't held within this frame's texels: a trail
};
[[vk::binding(5, 0)]] SamplerState edge;

float far_enough(float d, float2 texel)
{
    if (d <= 0.0) return 1.0;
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

[numthreads(8, 8, 1)]
void cs_amount(uint3 id : SV_DispatchThreadID)
{
    if (any(float2(id.xy) >= resolution)) return;
    float2 v = (id.xy + 0.5) * depthSize / resolution + jitter;
    float2 last = depthSize - 1.0;
    if (width <= 0.0) {
        float2 t = clamp(floor(v), 0.0, last);
        kept[id.xy] = far_enough(depth.Load(int3(t, 0)), t);
        return;
    }
    float2 first = floor(v - 0.5) - 1.0;
    float4 across = cover(first.x, v.x), down = cover(first.y, v.y);
    float now = 0.0;
    for (int j = 0; j < 4; ++j)
        for (int i = 0; i < 4; ++i) {
            float2 t = clamp(first + float2(i, j), 0.0, last);
            now += across[i] * down[j] * far_enough(depth.Load(int3(t, 0)), t);
        }
    kept[id.xy] = lerp(now, kept[id.xy], keep);
}

float4 ps_copy(float4 position : SV_Position) : SV_Target0
{
    return scene.Load(int3(int2(position.xy), 0));
}
