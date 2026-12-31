// SPDX-License-Identifier: MIT
// Two blended layers (MaterialLayerBlock, MaterialBlendBlock) and fine repeating detail (MaterialDetailBlock) on a Pbr MaterialBlock.
// Since 1.1.0. Kept in its own file beside SubsurfaceBlock.cs to match the builder's secondLayer / detail JSON shape.
using System.ComponentModel;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace Kiln;

/// <summary>One channel of a model's vertex colour: red, green, blue or alpha. Since 1.1.0.</summary>
public enum VertexChannel
{
    /// <summary>The red channel (<c>"r"</c>).</summary>
    R,
    /// <summary>The green channel (<c>"g"</c>).</summary>
    G,
    /// <summary>The blue channel (<c>"b"</c>).</summary>
    B,
    /// <summary>The alpha channel (<c>"a"</c>).</summary>
    A,
}

/// <summary>How a second material layer blends over the first: a PNG mask (<c>"textures/mask.png"</c>), a <see cref="Kiln.VertexChannel"/>
/// (<c>"r"</c>, <c>"g"</c>, <c>"b"</c>, <c>"a"</c>), or an object with <see cref="UvScale"/> and <see cref="HeightRange"/>. Since 1.1.0.</summary>
[JsonConverter(typeof(MaterialBlendConverter))]
public sealed record MaterialBlendBlock
{
    /// <summary>Blend mask PNG in your mod, linear, in R: black shows the first layer, white shows the second layer. Set either <see cref="Map"/> or <see cref="VertexChannel"/>, not both. Since 1.1.0.</summary>
    public string? Map { get; init; }
    /// <summary>Repeats of <see cref="Map"/>: a number, or <c>(u, v)</c>. Default 1. Only with <see cref="Map"/>. Since 1.1.0.</summary>
    public MaterialUvScale? UvScale { get; init; }
    /// <summary>Read the blend weight from this channel of the model's vertex colour instead of a PNG mask. Set either <see cref="Map"/> or <see cref="VertexChannel"/>, not both. Since 1.1.0.</summary>
    public VertexChannel? VertexChannel { get; init; }
    /// <summary>Transition width for height blending, above 0 up to 1. Smaller values sharpen the seam where one layer's <see cref="MaterialBlock.Height"/> or <see cref="MaterialLayerBlock.Height"/> rises above the other's (for example 0.25). Default 1 (linear blend, height maps ignored). Values above 1 warn. Since 1.1.0.</summary>
    public float? HeightRange { get; init; }

    /// <summary>Blend by a channel of the model's vertex colour. Since 1.1.0.</summary>
    public static implicit operator MaterialBlendBlock(VertexChannel vertexChannel) => new() { VertexChannel = vertexChannel };
    /// <summary>Blend by a PNG mask, or by a vertex colour channel (<c>"r"</c>, <c>"g"</c>, <c>"b"</c> or <c>"a"</c>). Since 1.1.0.</summary>
    public static implicit operator MaterialBlendBlock(string mapOrChannel) => mapOrChannel switch
    {
        "r" => new() { VertexChannel = Kiln.VertexChannel.R },
        "g" => new() { VertexChannel = Kiln.VertexChannel.G },
        "b" => new() { VertexChannel = Kiln.VertexChannel.B },
        "a" => new() { VertexChannel = Kiln.VertexChannel.A },
        _ => new() { Map = mapOrChannel },
    };
}

/// <summary>A second surface layer blended over a <see cref="MaterialBlock"/>'s first layer. Starts from plain solid defaults
/// (roughness 0.7, metallic 0, reflectance 0.503, uvScale 1) regardless of <see cref="MaterialBlock.Kind"/>; plain values work without pictures,
/// as in the first layer. Cutout and dithered alpha still come from the first layer's <see cref="MaterialBlock.Albedo"/>. Since 1.1.0.</summary>
public sealed record MaterialLayerBlock
{
    /// <summary>Required: how this layer blends over the first layer (a PNG mask, a <see cref="VertexChannel"/>, or a <see cref="MaterialBlendBlock"/>). Since 1.1.0.</summary>
    public MaterialBlendBlock? Blend { get; init; }
    /// <summary>Colour: a PNG in your mod's folder, sRGB. Without one, <see cref="Tint"/> is the colour. Since 1.1.0.</summary>
    public string? Albedo { get; init; }
    /// <summary><c>#rrggbb</c>, sRGB: multiplies <see cref="Albedo"/>, or is the colour without one. Since 1.1.0.</summary>
    public string? Tint { get; init; }
    /// <summary>Where the second layer takes the colours of who wears it: a PNG, linear, R/G/B for colours 0, 1 and 2. Since 1.1.0.</summary>
    public string? TintMask { get; init; }
    /// <summary>A tangent-space normal map, green up as in glTF and Blender. Since 1.1.0.</summary>
    public NormalMap? Normal { get; init; }
    /// <summary>A PNG in the game's layout, linear: R metallic, G roughness, B occlusion, and A reflectance if <see cref="Reflectance"/> is <see cref="MaterialReflectance.FromParams"/>. Since 1.1.0.</summary>
    public string? Params { get; init; }
    /// <summary>A PNG in glTF's layout, linear: G roughness, B metallic. Since 1.1.0.</summary>
    public string? MetallicRoughness { get; init; }
    /// <summary>Ambient occlusion: a PNG, linear, in R. Since 1.1.0.</summary>
    public string? Occlusion { get; init; }
    /// <summary>0 to 1: the value without a map, a factor with one. Default 0.7. Since 1.1.0.</summary>
    public float? Roughness { get; init; }
    /// <summary>0 to 1: the value without a map, a factor with one. Default 0. Since 1.1.0.</summary>
    public float? Metallic { get; init; }
    /// <summary>Non-metal specular, 0 to 1, or <see cref="MaterialReflectance.FromParams"/>. Default 0.503. Since 1.1.0.</summary>
    public MaterialReflectance? Reflectance { get; init; }
    /// <summary>What glows on the second layer: a PNG, <c>#rrggbb</c>, or an <see cref="EmissiveBlock"/>. Since 1.1.0.</summary>
    public EmissiveBlock? Emissive { get; init; }
    /// <summary>Height map for height blending (with <see cref="MaterialBlendBlock.HeightRange"/> below 1) and rain wetness: a PNG, linear, in R. Without one, height counts as 1. Since 1.1.0.</summary>
    public string? Height { get; init; }
    /// <summary>The shine along the strands on the second layer: a strength from 0 to 1, a PNG, or an <see cref="AnisotropyBlock"/>. Since 1.1.0.</summary>
    public AnisotropyBlock? Anisotropy { get; init; }
    /// <summary>Repeats of the second layer's maps: a number, or <c>(u, v)</c>. Default 1. Since 1.1.0.</summary>
    public MaterialUvScale? UvScale { get; init; }

    /// <inheritdoc cref="VfxBlock.Comment"/>
    [EditorBrowsable(EditorBrowsableState.Never)]
    public JsonElement Comment { init { } }
}

/// <summary>Fine repeating detail layered over a material (scratches, cloth weave, skin pores). A normal-map PNG path is the short form. Since 1.1.0.</summary>
[JsonConverter(typeof(MaterialDetailConverter))]
public sealed record MaterialDetailBlock
{
    /// <summary>Repeating tangent-space normal map, green up as in glTF and Blender. Optional when <see cref="Occlusion"/> is given (Kiln supplies a flat normal map so the game's shader applies the occlusion). Since 1.1.0.</summary>
    public NormalMap? Normal { get; init; }
    /// <summary>Repeating ambient occlusion: a PNG, linear, in R, multiplied onto the surface's occlusion. Since 1.1.0.</summary>
    public string? Occlusion { get; init; }
    /// <summary>Repeats of the detail maps: a number, or <c>(u, v)</c>. Default 1. Since 1.1.0.</summary>
    public MaterialUvScale? UvScale { get; init; }
    /// <summary>Optional vertex colour channel that weights the detail effect (0 none, 1 full). Null: full strength everywhere. Since 1.1.0.</summary>
    public VertexChannel? VertexChannel { get; init; }

    /// <summary>A repeating detail normal map from a PNG at default UV scale 1. Since 1.1.0.</summary>
    public static implicit operator MaterialDetailBlock(string normalMap) => new() { Normal = normalMap };
}

// ------------------------------------------------------------------------------------------------- the JSON shapes -----

internal static class VertexChannelJson
{
    internal static VertexChannel Parse(JsonElement e, string field)
    {
        if (e.ValueKind == JsonValueKind.String)
            switch (e.GetString())
            {
                case "r": return VertexChannel.R;
                case "g": return VertexChannel.G;
                case "b": return VertexChannel.B;
                case "a": return VertexChannel.A;
            }
        throw new JsonException($"{field} takes \"r\", \"g\", \"b\" or \"a\"");
    }

    internal static string Text(VertexChannel c) => c switch
    {
        VertexChannel.R => "r",
        VertexChannel.G => "g",
        VertexChannel.B => "b",
        VertexChannel.A => "a",
        _ => throw new JsonException($"unknown vertex channel {c}"),
    };
}

internal sealed class MaterialBlendConverter : JsonConverter<MaterialBlendBlock>
{
    public override MaterialBlendBlock Read(ref Utf8JsonReader r, Type t, JsonSerializerOptions o)
    {
        if (r.TokenType == JsonTokenType.String) return r.GetString()!;
        if (r.TokenType != JsonTokenType.StartObject)
            throw new JsonException("blend takes a PNG, a vertex colour channel (\"r\", \"g\", \"b\" or \"a\") or an object");
        using var doc = JsonDocument.ParseValue(ref r);
        var b = new MaterialBlendBlock();
        foreach (var p in doc.RootElement.EnumerateObject())
            b = p.Name switch
            {
                "map" when p.Value.ValueKind == JsonValueKind.String => b with { Map = p.Value.GetString() },
                "map" => throw new JsonException("blend.map takes a path to a PNG in your mod"),
                "uvScale" => b with { UvScale = JsonSerializer.Deserialize<MaterialUvScale>(p.Value.GetRawText(), o) },
                "vertexChannel" => b with { VertexChannel = VertexChannelJson.Parse(p.Value, "blend.vertexChannel") },
                "heightRange" when p.Value.ValueKind == JsonValueKind.Number => b with { HeightRange = p.Value.GetSingle() },
                "heightRange" => throw new JsonException("blend.heightRange takes a number"),
                "comment" => b,
                _ => throw new JsonException($"\"{p.Name}\" is not a field of blend; there are map, uvScale, vertexChannel, heightRange"),
            };
        return b;
    }

    public override void Write(Utf8JsonWriter w, MaterialBlendBlock v, JsonSerializerOptions o)
    {
        if (v is { VertexChannel: { } vc, Map: null, UvScale: null, HeightRange: null })
        {
            w.WriteStringValue(VertexChannelJson.Text(vc));
            return;
        }
        if (v is { Map: { } map, VertexChannel: null, UvScale: null, HeightRange: null })
        {
            w.WriteStringValue(map);
            return;
        }
        w.WriteStartObject();
        if (v.Map != null) w.WriteString("map", v.Map);
        if (v.UvScale is { } uv)
        {
            w.WritePropertyName("uvScale");
            JsonSerializer.Serialize(w, uv, o);
        }
        if (v.VertexChannel is { } ch) w.WriteString("vertexChannel", VertexChannelJson.Text(ch));
        if (v.HeightRange is { } hr) w.WriteNumber("heightRange", hr);
        w.WriteEndObject();
    }
}

internal sealed class MaterialDetailConverter : JsonConverter<MaterialDetailBlock>
{
    public override MaterialDetailBlock Read(ref Utf8JsonReader r, Type t, JsonSerializerOptions o)
    {
        if (r.TokenType == JsonTokenType.String) return r.GetString()!;
        if (r.TokenType != JsonTokenType.StartObject)
            throw new JsonException("detail takes a normal-map PNG or an object with normal, occlusion, uvScale, vertexChannel");
        using var doc = JsonDocument.ParseValue(ref r);
        var d = new MaterialDetailBlock();
        foreach (var p in doc.RootElement.EnumerateObject())
            d = p.Name switch
            {
                "normal" => d with { Normal = JsonSerializer.Deserialize<NormalMap>(p.Value.GetRawText(), o) },
                "occlusion" when p.Value.ValueKind == JsonValueKind.String => d with { Occlusion = p.Value.GetString() },
                "occlusion" => throw new JsonException("detail.occlusion takes a path to a PNG in your mod"),
                "uvScale" => d with { UvScale = JsonSerializer.Deserialize<MaterialUvScale>(p.Value.GetRawText(), o) },
                "vertexChannel" => d with { VertexChannel = VertexChannelJson.Parse(p.Value, "detail.vertexChannel") },
                "comment" => d,
                _ => throw new JsonException($"\"{p.Name}\" is not a field of detail; there are normal, occlusion, uvScale, vertexChannel"),
            };
        return d;
    }

    public override void Write(Utf8JsonWriter w, MaterialDetailBlock v, JsonSerializerOptions o)
    {
        if (v is { Normal: { Strength: null, YDown: null } n, Occlusion: null, UvScale: null, VertexChannel: null })
        {
            w.WriteStringValue(n.Map);
            return;
        }
        w.WriteStartObject();
        if (v.Normal != null)
        {
            w.WritePropertyName("normal");
            JsonSerializer.Serialize(w, v.Normal, o);
        }
        if (v.Occlusion != null) w.WriteString("occlusion", v.Occlusion);
        if (v.UvScale is { } uv)
        {
            w.WritePropertyName("uvScale");
            JsonSerializer.Serialize(w, uv, o);
        }
        if (v.VertexChannel is { } ch) w.WriteString("vertexChannel", VertexChannelJson.Text(ch));
        w.WriteEndObject();
    }
}

internal static partial class Compiler
{
    // Checks MaterialBlock.SecondLayer and MaterialBlock.Detail beside CheckMaterial (MaterialCompiler.cs).
    private static void CheckMaterialLayers(
        BlockContext ctx,
        MaterialBlock m,
        Action<string, string> fail,
        Action<string, double?> unit,
        Action<string, double?, double, double, double> warnRange,
        Action<string, string?> colour,
        Action<string, string?> png)
    {
        void CheckUv(string field, MaterialUvScale? scale)
        {
            if (scale is not { } uv) return;
            if (!float.IsFinite(uv.U) || !float.IsFinite(uv.V) || uv.U < 0 || uv.V < 0) fail(field, "must be 0 or more");
            if (uv.U > VfxHuge || uv.V > VfxHuge) ctx.Warn(field, $"[{uv.U}, {uv.V}] is outside 0..{VfxHuge}{Untried}");
        }

        if (m.SecondLayer is { } l)
        {
            if (l.Blend is not { } b)
                fail("secondLayer.blend", "required: say how to blend the second layer (a PNG mask, \"r\"/\"g\"/\"b\"/\"a\", or an object)");
            else
            {
                var hasMap = b.Map != null;
                var hasVc = b.VertexChannel != null;
                if (hasMap && hasVc) fail("secondLayer.blend", "say either \"map\" or \"vertexChannel\", not both");
                if (!hasMap && !hasVc) fail("secondLayer.blend", "blend needs \"map\" (a PNG) or \"vertexChannel\" (\"r\", \"g\", \"b\" or \"a\")");
                if (hasMap && !b.Map!.Contains('.')) fail("secondLayer.blend", $"expected a path to a PNG in your mod, or \"r\", \"g\", \"b\" or \"a\" for a vertex colour channel, got \"{b.Map}\"");
                else if (hasMap) png("secondLayer.blend.map", b.Map);
                if (b.VertexChannel is { } vc && !Enum.IsDefined(vc)) fail("secondLayer.blend.vertexChannel", "expected \"r\", \"g\", \"b\" or \"a\"");
                if (b.UvScale != null)
                {
                    if (!hasMap) fail("secondLayer.blend.uvScale", "scales a blend map and has no effect with vertexChannel");
                    else CheckUv("secondLayer.blend.uvScale", b.UvScale);
                }
                if (b.HeightRange is { } hr)
                {
                    if (!float.IsFinite(hr) || hr <= 0) fail("secondLayer.blend.heightRange", "must be above 0 (0 is undefined in the game's shader)");
                    else if (hr > 1) ctx.Warn("secondLayer.blend.heightRange", $"{hr} is above 1: height blending only runs below 1, so height maps are not used in the blend");
                }
            }
            png("secondLayer.albedo", l.Albedo);
            colour("secondLayer.tint", l.Tint);
            png("secondLayer.tintMask", l.TintMask);
            png("secondLayer.normal", l.Normal?.Map);
            warnRange("secondLayer.normal.strength", l.Normal?.Strength, 0, 0, 16);
            png("secondLayer.height", l.Height);
            if (l.Anisotropy is { } shine)
            {
                png("secondLayer.anisotropy.map", shine.Map);
                unit("secondLayer.anisotropy.strength", shine.Strength);
                if (shine.Rotation is { } turn && !(MathF.Abs(turn) <= VfxHuge)) fail("secondLayer.anisotropy.rotation", $"{turn} is not a usable angle in degrees");
            }
            png("secondLayer.params", l.Params);
            png("secondLayer.metallicRoughness", l.MetallicRoughness);
            png("secondLayer.occlusion", l.Occlusion);
            if (l.Params != null && (l.MetallicRoughness != null || l.Occlusion != null))
                fail("secondLayer.params", "holds metallic, roughness and occlusion already: give params, or metallicRoughness and occlusion");
            unit("secondLayer.roughness", l.Roughness);
            unit("secondLayer.metallic", l.Metallic);
            if (l.Reflectance is { Value: { } r }) warnRange("secondLayer.reflectance", r, 0, 0, 1);
            else if (l.Reflectance != null && l.Params == null) fail("secondLayer.reflectance", "\"params\" reads the alpha of a params map, and this layer has none");
            if (l.Emissive is { } e)
            {
                png("secondLayer.emissive.map", e.Map);
                colour("secondLayer.emissive.color", e.Color);
                warnRange("secondLayer.emissive.strength", e.Strength, 0, 0, VfxHuge);
                warnRange("secondLayer.emissive.exposure", e.Exposure, double.NegativeInfinity, 0, 1);
            }
            CheckUv("secondLayer.uvScale", l.UvScale);
        }

        if (m.Detail is { } det)
        {
            if (det.Normal == null && det.Occlusion == null) fail("detail", "needs \"normal\" or \"occlusion\"");
            png("detail.normal", det.Normal?.Map);
            warnRange("detail.normal.strength", det.Normal?.Strength, 0, 0, 16);
            png("detail.occlusion", det.Occlusion);
            CheckUv("detail.uvScale", det.UvScale);
            if (det.VertexChannel is { } vc && !Enum.IsDefined(vc)) fail("detail.vertexChannel", "expected \"r\", \"g\", \"b\" or \"a\"");
        }
    }
}
