// SPDX-License-Identifier: MIT
// The effects between the finished world and the game's UI (world_pass.cpp; docs/re/frame-order.md). The maths of an effect is screen.hlsl's own;
// here is what differs: where the picture is in the game's frame, how it is encoded there, and how much of an effect a pixel gets by its distance.
//
// The game writes this picture with a compute shader, and so does Kiln: cs_copy takes a copy, cs_world reads that and writes the pixels an
// effect changes. The others keep the game's bits. tests/frame_gpu.py checks it with the game's own shaders before and after it.
//
// The picture has the output size, the depth the render size, and the depth is sampled a little to the side each frame (the upscaler's or TAA's
// jitter). So one depth texel can't decide about a pixel. cs_amount turns each texel's distance into "how much", once for every different
// distance (a layer); cs_world filters that over the size of one depth texel, with the jitter taken out, and keeps it from frame to frame within
// what this frame's texels allow. Averaging amounts and not distances is what keeps an edge between near and far from getting a third value.
#include "screen.hlsl"

struct Distance
{
    float3 centre;       // in metres, from the camera: x right, y up, z forward
    float sky;           // how much the sky gets
    float low, high;     // metres from the centre: below low nothing, from high on all of it
    float turned;        // 1: the other way round
    float fresh;         // 1: nothing is kept from a frame before
};

[[vk::binding(4, 0)]] cbuffer World
{
    float2 depthUsed;    // the part of the depth the world is drawn on
    float2 depthSize;
    float2 jitter;       // in depth texels: texel t holds what the camera without jitter sees at t + 0.5 - jitter
    float2 tangent;      // half the view's width and height at a distance of 1
    float nearPlane, farPlane;
    uint layerCount;
    float hdr;           // 1: the picture has Rec.2020 primaries and may go above 1
    Distance layers[KILN_SCREEN_MAX_EFFECTS];
};
[[vk::binding(2, 0)]] Texture2D<float> depth;                                    // reverse Z: 1 at the near plane, 0 at the far plane and for the sky
[[vk::binding(8, 0)]] [[spv::format_r16f]] RWTexture2DArray<float> amountsOut;   // depth size, a layer for each distance
[[vk::binding(7, 0)]] Texture2DArray<float> amounts;
[[vk::binding(3, 0)]] [[spv::format_r16f]] RWTexture2DArray<float> kept;         // output size, stays from frame to frame
[[vk::binding(5, 0)]] SamplerState edge;
[[vk::binding(6, 0)]] RWTexture2D<float4> result;   // written without a format, as the game does: BGRA8 has none (without_format.py)

static const float Keep = 0.9;   // how much of the last frame's value stays

[numthreads(8, 8, 1)]
void cs_amount(uint3 id : SV_DispatchThreadID)
{
    // Two texels more than the world has, with the last one's value: what the filter reads beyond the border.
    if (any(float2(id.xy) >= min(depthUsed + 2.0, depthSize))) return;
    float2 texel = min(float2(id.xy), depthUsed - 1.0);
    float d = depth.Load(int3(texel, 0));
    float z = nearPlane * farPlane / (nearPlane + d * (farPlane - nearPlane));
    float2 at = (texel + 0.5 - jitter) / depthUsed * 2.0 - 1.0;
    float3 place = z * float3(at.x * tangent.x, -at.y * tangent.y, 1.0);
    for (uint i = 0; i < layerCount; ++i) {
        Distance l = layers[i];
        float s = smoothstep(l.low, l.high, length(place - l.centre));
        amountsOut[uint3(id.xy, i)] = d <= 0.0 ? l.sky : l.turned > 0.5 ? 1.0 - s : s;
    }
}

// How much of a box of one texel around `v` each of four texels in a row covers.
float4 cover(float first, float v)
{
    float4 t = first + float4(0.0, 1.0, 2.0, 3.0);
    return max(min(t + 1.0, v + 0.5) - max(t, v - 0.5), 0.0);
}

float how_much(uint2 id, uint layer, float2 first, float4 across, float4 down)
{
    float now = 0.0, low = 1.0, high = 0.0;
    for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i) {
            float2 at = first + float2(i, j) * 2.0;
            float4 m = amounts.GatherRed(edge, float3((at + 1.0) / depthSize, layer));   // (0,1) (1,1) (1,0) (0,0)
            float2 x = i == 0 ? across.xy : across.zw, y = j == 0 ? down.xy : down.zw;
            now += dot(m, float4(x.x * y.y, x.y * y.y, x.y * y.x, x.x * y.x));
            low = min(low, min(min(m.x, m.y), min(m.z, m.w)));
            high = max(high, max(max(m.x, m.y), max(m.z, m.w)));
        }
    // Where all the texels around agree there is nothing to remember, so nothing trails behind what moves.
    now = clamp(now, low, high);
    if (layers[layer].fresh < 0.5) now = lerp(now, clamp(kept[uint3(id, layer)], low, high), Keep);
    now = now < 1.0 / 2048.0 ? 0.0 : now;   // too little to see: such a pixel must not be written again, in HDR that would round it
    kept[uint3(id, layer)] = now;
    return now;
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
void cs_copy(uint3 id : SV_DispatchThreadID)
{
    if (all(float2(id.xy) < resolution)) result[id.xy] = scene.Load(int3(id.xy, 0));
}

void draw(uint2 id, float much[KILN_SCREEN_MAX_EFFECTS])
{
    float4 source = scene.Load(int3(id, 0));
    float aspect = resolution.x / resolution.y;
    float2 away = ((id + 0.5) / resolution - 0.5) * float2(aspect, 1.0);
    float corner = length(away) / (0.5 * sqrt(aspect * aspect + 1.0));   // for the vignette, as ps_main has it
    float3 c = to_linear(source.rgb);
    for (uint i = 0; i < effectCount; ++i) {
        Effect e = effects[i];
        uint layer = uint(e.shape.z);   // 0: everywhere
        if (layer > 0) e.shape.w *= much[layer - 1];
        c = apply(e, c, corner);
    }
    result[id] = float4(from_linear(c), source.a);
}

// With a distance.
[numthreads(8, 8, 1)]
void cs_world(uint3 id : SV_DispatchThreadID)
{
    if (any(float2(id.xy) >= resolution)) return;
    float2 v = (id.xy + 0.5) * depthUsed / resolution + jitter;
    float2 first = floor(v - 0.5) - 1.0;
    float4 across = cover(first.x, v.x), down = cover(first.y, v.y);
    float much[KILN_SCREEN_MAX_EFFECTS];
    for (uint n = 0; n < KILN_SCREEN_MAX_EFFECTS; ++n) much[n] = 0.0;
    for (uint l = 0; l < layerCount; ++l) much[l] = how_much(id.xy, l, first, across, down);
    bool any_of_it = false;
    for (uint i = 0; i < effectCount; ++i) {
        uint layer = uint(effects[i].shape.z);
        any_of_it = any_of_it || layer == 0 || much[layer - 1] > 0.0;
    }
    if (any_of_it) draw(id.xy, much);   // else the game's own pixel stays
}

// Everywhere alike.
[numthreads(8, 8, 1)]
void cs_plain(uint3 id : SV_DispatchThreadID)
{
    float none[KILN_SCREEN_MAX_EFFECTS];
    for (uint n = 0; n < KILN_SCREEN_MAX_EFFECTS; ++n) none[n] = 0.0;
    if (all(float2(id.xy) < resolution)) draw(id.xy, none);
}
