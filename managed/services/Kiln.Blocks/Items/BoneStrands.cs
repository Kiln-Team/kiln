// SPDX-License-Identifier: MIT
// Kiln's own hair and strand solver blocks, preset table loader (embedded tools/modelcook/cook/strand_presets.json),
// validation, canonical request bytes (SpecBytes, byte-for-byte identical to tools/modelcook/cook/strands.py), and
// internal KBN1+KST1 binary encoding helper for cross-language roundtrip tests (KRG1: BoneRig.cs).
using System.Buffers.Binary;
using System.Diagnostics.CodeAnalysis;
using System.Globalization;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace Kiln;

/// <summary>A strand setting that may stay uniform along the lock or vary from root through middle to tip.
/// In <c>blocks/*.json</c> written as a single number (e.g. <c>14</c>) or a three-number array <c>[root, middle, tip]</c>.
/// Not yet seen in a real game.</summary>
/// <param name="Root">Value at the strand's root bone.</param>
/// <param name="Middle">Value at the middle of the strand.</param>
/// <param name="Tip">Value at the strand's tip bone.</param>
[Experimental(LookApi.Id, UrlFormat = LookApi.Url)]
[JsonConverter(typeof(StrandCurveConverter))]
public readonly record struct StrandCurve(double Root, double Middle, double Tip)
{
    /// <summary>A uniform curve with the same value at root, middle and tip.</summary>
    /// <param name="all">Value at root, middle and tip.</param>
    public StrandCurve(double all) : this(all, all, all) { }

    /// <summary>A single number expands to the same value at root, middle and tip.</summary>
    public static implicit operator StrandCurve(double all) => new(all, all, all);
}

internal sealed class StrandCurveConverter : JsonConverter<StrandCurve>
{
    public override StrandCurve Read(ref Utf8JsonReader r, Type t, JsonSerializerOptions o)
    {
        if (r.TokenType == JsonTokenType.Number) return new StrandCurve(r.GetDouble());
        if (r.TokenType != JsonTokenType.StartArray)
            throw new JsonException("expected a number or a [root, middle, tip] list of 3 numbers");
        var vals = new double[3];
        var count = 0;
        while (r.Read() && r.TokenType != JsonTokenType.EndArray)
        {
            if (r.TokenType != JsonTokenType.Number || count >= 3)
                throw new JsonException("expected a [root, middle, tip] list of 3 numbers");
            vals[count++] = r.GetDouble();
        }
        if (count != 3) throw new JsonException("expected a [root, middle, tip] list of 3 numbers");
        return new StrandCurve(vals[0], vals[1], vals[2]);
    }

    public override void Write(Utf8JsonWriter w, StrandCurve v, JsonSerializerOptions o)
    {
        if (v.Root == v.Middle && v.Middle == v.Tip) w.WriteNumberValue(v.Root);
        else
        {
            w.WriteStartArray();
            w.WriteNumberValue(v.Root);
            w.WriteNumberValue(v.Middle);
            w.WriteNumberValue(v.Tip);
            w.WriteEndArray();
        }
    }
}

/// <summary>What a strand collides against: all of Kiln's built-in body shapes (<see cref="Body"/>), nothing
/// (<see cref="None"/>), or a custom list of spheres and capsules on any bone of the player or bone set (<see cref="Of(IReadOnlyList{ClothColliderBlock})"/>).
/// Leaving <see cref="StrandBlock.Colliders"/> null uses the preset's body-shape selection.
/// In <c>blocks/*.json</c> written as <c>"body"</c>, <c>"none"</c>, or an array of sphere/capsule objects.
/// Not yet seen in a real game.</summary>
[Experimental(LookApi.Id, UrlFormat = LookApi.Url)]
[JsonConverter(typeof(StrandCollidersConverter))]
public sealed record StrandColliders
{
    private StrandColliders(bool usesBody, IReadOnlyList<ClothColliderBlock> custom)
    {
        UsesBody = usesBody;
        Custom = custom;
    }

    /// <summary>True when the strand explicitly requests all of Kiln's built-in body shapes.</summary>
    public bool UsesBody { get; }

    /// <summary>Custom spheres and capsules on any bone of the player or the bone set. Empty when <see cref="UsesBody"/> is true or <see cref="None"/>.</summary>
    public IReadOnlyList<ClothColliderBlock> Custom { get; }

    /// <summary>All of Kiln's built-in body shapes (restores any shapes a preset leaves out).</summary>
    public static StrandColliders Body { get; } = new(true, []);

    /// <summary>No collision shapes.</summary>
    public static StrandColliders None { get; } = new(false, []);

    /// <summary>A custom list of spheres and capsules (up to 32 distinct colliders across a bone set, or 16 when any strand uses the body).</summary>
    /// <param name="colliders">Spheres and capsules in glTF bind model space (radius 0.01 to 0.50 m).</param>
    public static StrandColliders Of(params ClothColliderBlock[] colliders) => Of((IReadOnlyList<ClothColliderBlock>)colliders);

    /// <summary>A custom list of spheres and capsules (up to 32 distinct colliders across a bone set, or 16 when any strand uses the body).</summary>
    /// <param name="colliders">Spheres and capsules in glTF bind model space (radius 0.01 to 0.50 m).</param>
    public static StrandColliders Of(IReadOnlyList<ClothColliderBlock> colliders)
    {
        ArgumentNullException.ThrowIfNull(colliders);
        return colliders.Count == 0 ? None : new StrandColliders(false, [.. colliders]);
    }

    /// <inheritdoc/>
    public bool Equals(StrandColliders? other) =>
        other is not null && UsesBody == other.UsesBody && Custom.SequenceEqual(other.Custom);

    /// <inheritdoc/>
    public override int GetHashCode()
    {
        var hc = new HashCode();
        hc.Add(UsesBody);
        foreach (var c in Custom) hc.Add(c);
        return hc.ToHashCode();
    }
}

internal sealed class StrandCollidersConverter : JsonConverter<StrandColliders>
{
    public override StrandColliders Read(ref Utf8JsonReader r, Type t, JsonSerializerOptions o)
    {
        if (r.TokenType == JsonTokenType.String)
        {
            return r.GetString() switch
            {
                "body" => StrandColliders.Body,
                "none" => StrandColliders.None,
                _ => throw new JsonException("colliders: expected \"body\", \"none\", or a list of spheres and capsules"),
            };
        }
        if (r.TokenType != JsonTokenType.StartArray)
            throw new JsonException("colliders: expected \"body\", \"none\", or a list of spheres and capsules");
        var list = new List<ClothColliderBlock>();
        while (r.Read() && r.TokenType != JsonTokenType.EndArray)
        {
            var item = JsonSerializer.Deserialize<ClothColliderBlock>(ref r, o)
                       ?? throw new JsonException("colliders: expected a sphere or capsule object");
            list.Add(item);
        }
        return StrandColliders.Of(list);
    }

    public override void Write(Utf8JsonWriter w, StrandColliders v, JsonSerializerOptions o)
    {
        if (v.UsesBody) w.WriteStringValue("body");
        else if (v.Custom.Count == 0) w.WriteStringValue("none");
        else
        {
            w.WriteStartArray();
            foreach (var c in v.Custom) JsonSerializer.Serialize(w, c, o);
            w.WriteEndArray();
        }
    }
}

/// <summary>A strand of own bones driven by Kiln's own hair and strand solver (<see cref="BoneSetBlock.Strands"/>):
/// runs from <see cref="RootJoint"/> to <see cref="TipJoint"/> along one branch, 2 to 153 bones. A strand may hang
/// on a bone of another strand of the same set provided the carrying strand comes earlier in the list.
/// Not yet seen in a real game.</summary>
[Experimental(LookApi.Id, UrlFormat = LookApi.Url)]
public sealed record StrandBlock
{
    /// <summary>The first bone of the strand, as the glTF file names it. Required.</summary>
    public string RootJoint { get; init; } = "";

    /// <summary>The last bone of the strand, below <see cref="RootJoint"/> along one branch. Required.</summary>
    public string TipJoint { get; init; } = "";

    /// <summary>Starting preset from <c>strand_presets.json</c> (<c>hair</c>, <c>sideLock</c>, <c>layeredHair</c>,
    /// <c>crownFront</c>, <c>crownBack</c>, <c>bob</c>, <c>frontCurl</c>, <c>templeCurl</c>, <c>curl</c>, <c>looseCurl</c>,
    /// <c>beard</c>, <c>braid</c>, <c>tail</c>, <c>ribbon</c>, <c>chain</c>, <c>frontLock</c>). Null: <c>hair</c>.
    /// Resolved to finished numbers at cook time; other fields override it.</summary>
    public string? Preset { get; init; }

    /// <summary>Restoring angular frequency in rad/s, [0, 32] (warns below 2). One number or [root, middle, tip]. Null: preset value with index variation.</summary>
    public StrandCurve? BendStiffness { get; init; }

    /// <summary>Angular velocity decay in 1/s, [0, 30] (warns below 1). One number or [root, middle, tip]. Null: preset value.</summary>
    public StrandCurve? Damping { get; init; }

    /// <summary>Response gain, [0, 3]. One number or [root, middle, tip]. Null: preset value.</summary>
    public StrandCurve? Lag { get; init; }

    /// <summary>Gravity multiplier, [-10, 10] (warns outside [-3, 3]): 0 floats, negative rises. One number or [root, middle, tip]. Null: preset value.</summary>
    public StrandCurve? GravityScale { get; init; }

    /// <summary>Multiplier on acceleration response, [0, 10]. One number or [root, middle, tip]. Null: preset value.</summary>
    public StrandCurve? Inertia { get; init; }

    /// <summary>Ambient wind multiplier, [0, 10]. One number or [root, middle, tip]. Null: preset value.</summary>
    public StrandCurve? Wind { get; init; }

    /// <summary>Lock thickness in metres added to contact surfaces, [0, 0.5] (warns above 0.1 m). One number or [root, middle, tip]. Null: preset value.</summary>
    public StrandCurve? Radius { get; init; }

    /// <summary>Fraction blended toward nearby strands, [0, 1]. One number or [root, middle, tip]. Null: preset value.</summary>
    public StrandCurve? Cohesion { get; init; }

    /// <summary>Collision mode: null (preset's body-shape choice), <see cref="StrandColliders.Body"/> (all body shapes), <see cref="StrandColliders.None"/>, or custom spheres and capsules on any earlier bone.</summary>
    public StrandColliders? Colliders { get; init; }
}

/// <summary>Shared preset table, validation, canonical request bytes and KST1 encoding for <see cref="StrandBlock"/>.</summary>
internal static class BoneStrands
{
    internal const string SpecPrefix = "kiln-strands-1;";
    internal const double WeldM = 1e-6;
    // kiln-game-value: not a game value: KST1 16-bit body_shapes all-shapes mask
    internal const ushort AllBodyShapes = 0xFFFF;
    internal const byte SupportNone = 0, SupportOwnCollider = 1, SupportBodyShape = 2;
    internal const int DelayIndex = 24;

    internal sealed record SettingSpec(string Name, string Kind, bool IsPublic, double Min, double Max, double? WarnMin = null, double? WarnMax = null)
    {
        public int FloatCount => Kind is "curve" or "vec3" ? 3 : 1;
    }

    internal sealed class PresetDef
    {
        public required IReadOnlyDictionary<string, double[]> Values { get; init; }
        public required bool DelayFromLength { get; init; }
        public required (double X, double Y, double Z) Outward { get; init; }
        public required int[] LeaveOut { get; init; }
    }

    internal sealed class PresetTable
    {
        public int Format => 1;
        public int SolverVersion => 1;
        public int MinBodies => 1;
        public int MaxBodies => 2;
        public int MinBones => 2;
        public int MaxBones => 153;
        public int MaxStrands => MaxBones / 2;
        public int MaxColliders => 32;
        public int BodyColliderSlots => 16;
        public int MaxOwnCollidersWithBody => MaxColliders - BodyColliderSlots;
        public int MaxRoutes => 4096;
        public double MinColliderRadius => 0.01;
        public double MaxColliderRadius => 0.50;
        public double MaxColliderCoord => 100.0;
        public double MaxOutwardCoord => 1000.0;
        public double MaxPoseCoord => 1000.0;
        public string DefaultPreset => "hair";
        public required IReadOnlyList<SettingSpec> SettingsOrder { get; init; }
        public required int SettingsFloats { get; init; }
        public required IReadOnlyDictionary<string, PresetDef> Presets { get; init; }
    }

    private static readonly SettingSpec[] Order =
    [
        new("bendStiffness", "curve",  true,  0.0,   32.0,  2.0,  32.0),
        new("damping",       "curve",  true,  0.0,   30.0,  1.0,  30.0),
        new("lag",           "curve",  true,  0.0,   3.0),
        new("gravityScale",  "curve",  true, -10.0,  10.0, -3.0,  3.0),
        new("inertia",       "curve",  true,  0.0,   10.0),
        new("wind",          "curve",  true,  0.0,   10.0),
        new("radius",        "curve",  true,  0.0,   0.5,   0.0,  0.1),
        new("cohesion",      "curve",  true,  0.0,   1.0),
        new("delay",         "scalar", false, 0.0,   0.5),
        new("drag",          "scalar", false, 0.0,   10.0),
        new("angular",       "scalar", false, 0.0,   10.0),
        new("maxSlope",      "scalar", false, 0.01,  4.0),
        new("lift",          "scalar", false, -4.0,  4.0),
        new("axisResponse",  "vec3",   false, 0.0,   32.0),
    ];

    private static readonly Lazy<PresetTable> LazyTable = new(LoadTable);
    internal static PresetTable Table => LazyTable.Value;
    internal static string DefaultPreset => Table.DefaultPreset;
    internal static IReadOnlyList<SettingSpec> SettingsOrder => Table.SettingsOrder;
    internal static int SettingsFloats => Table.SettingsFloats;

    private static PresetTable LoadTable()
    {
        using var stream = typeof(BoneStrands).Assembly.GetManifestResourceStream("Kiln.strand_presets.json")
                           ?? throw new InvalidOperationException("embedded resource Kiln.strand_presets.json is missing");
        using var doc = JsonDocument.Parse(stream);
        var root = doc.RootElement;
        var presets = new Dictionary<string, PresetDef>(StringComparer.Ordinal);
        foreach (var prop in root.EnumerateObject())
        {
            var obj = prop.Value;
            var map = new Dictionary<string, double[]>(StringComparer.Ordinal);
            var delayFromLength = false;
            foreach (var spec in Order)
            {
                var el = obj.GetProperty(spec.Name);
                if (spec.Kind == "curve")
                {
                    if (el.ValueKind == JsonValueKind.Array)
                    {
                        var arr = el.EnumerateArray().Select(x => Canon(x.GetDouble())).ToArray();
                        if (arr.Length != 3) throw new InvalidOperationException($"preset {prop.Name}.{spec.Name} must have 3 numbers");
                        map[spec.Name] = arr;
                    }
                    else
                    {
                        var v = Canon(el.GetDouble());
                        map[spec.Name] = [v, v, v];
                    }
                }
                else if (spec.Kind == "scalar")
                {
                    if (spec.Name == "delay" && el.ValueKind == JsonValueKind.String && el.GetString() == "length")
                    {
                        delayFromLength = true;
                        map[spec.Name] = [0.0];
                    }
                    else
                    {
                        map[spec.Name] = [Canon(el.GetDouble())];
                    }
                }
                else
                {
                    var arr = el.EnumerateArray().Select(x => Canon(x.GetDouble())).ToArray();
                    if (arr.Length != 3) throw new InvalidOperationException($"preset {prop.Name}.{spec.Name} must have 3 numbers");
                    map[spec.Name] = arr;
                }
            }
            var outward = (0.0, 0.0, 0.0);
            if (obj.TryGetProperty("outward", out var owEl))
            {
                var ow = owEl.EnumerateArray().Select(x => Canon(x.GetDouble())).ToArray();
                if (ow.Length != 3) throw new InvalidOperationException($"preset {prop.Name}.outward must have 3 numbers");
                outward = (ow[0], ow[1], ow[2]);
            }
            int[] leaveOut = [];
            if (obj.TryGetProperty("leaveOut", out var loEl))
                leaveOut = [.. loEl.EnumerateArray().Select(x => x.GetInt32()).Distinct().OrderBy(x => x)];
            presets[prop.Name] = new PresetDef { Values = map, DelayFromLength = delayFromLength, Outward = outward, LeaveOut = leaveOut };
        }
        return new PresetTable
        {
            SettingsOrder = Order,
            SettingsFloats = Order.Sum(s => s.FloatCount),
            Presets = presets,
        };
    }

    internal static double Canon(double v) => v == 0.0 ? 0.0 : v;

    private static string Shown(double v) => v.ToString("G", CultureInfo.InvariantCulture);

    private static StrandCurve? PublicCurve(StrandBlock s, string name) => name switch
    {
        "bendStiffness" => s.BendStiffness,
        "damping" => s.Damping,
        "lag" => s.Lag,
        "gravityScale" => s.GravityScale,
        "inertia" => s.Inertia,
        "wind" => s.Wind,
        "radius" => s.Radius,
        "cohesion" => s.Cohesion,
        _ => null,
    };

    private static double CheckNum(double v, string block, string field, double lo, double hi, bool openLow = false)
    {
        if (!double.IsFinite(v) || (openLow ? v <= lo : v < lo) || v > hi)
            throw new BlockError(block, field, $"{Shown(v)} is outside {(openLow ? "(" : "[")}{Shown(lo)}, {Shown(hi)}]");
        return Canon(v);
    }

    internal readonly record struct NormalizedCollider(string Kind, string JointA, string JointB, double Ax, double Ay, double Az, double Bx, double By, double Bz, double Radius);

    internal readonly record struct ResolvedStrand(
        string Preset,
        double[] Settings,
        bool BendStiffnessExplicit,
        bool DelayFromLength,
        (double X, double Y, double Z) Outward,
        ushort BodyShapes,
        IReadOnlyList<NormalizedCollider> Colliders);

    internal static ushort PresetBodyShapesMask(IReadOnlyList<int> leaveOut)
    {
        ushort mask = AllBodyShapes;
        foreach (var n in leaveOut)
        {
            if (n < 0 || n >= Table.BodyColliderSlots)
                throw new InvalidOperationException($"preset leaveOut entry {n} is outside [0, {Table.BodyColliderSlots - 1}]");
            mask = (ushort)(mask & ~(1 << n));
        }
        return mask;
    }

    internal static double[] BakeSettings(ResolvedStrand r, int index, double restLengthM)
    {
        var vals = (double[])r.Settings.Clone();
        if (!r.BendStiffnessExplicit)
        {
            var factor = 1.0 + 0.08 * Math.Sin(2.4 * index);
            vals[0] = Canon(vals[0] * factor);
            vals[1] = Canon(vals[1] * factor);
            vals[2] = Canon(vals[2] * factor);
        }
        if (r.DelayFromLength)
        {
            var clamped = Math.Clamp(0.61 * restLengthM, 0.095, 0.26);
            vals[DelayIndex] = Canon(clamped * 1.055 * (1.0 + 0.09 * Math.Sin(1.7 * index)));
        }
        return vals;
    }

    internal static ResolvedStrand Resolve(StrandBlock s, string block, string path, Action<string, string>? warn = null)
    {
        var t = Table;
        if (string.IsNullOrEmpty(s.RootJoint))
            throw new BlockError(block, $"{path}.rootJoint", "missing");
        if (string.IsNullOrEmpty(s.TipJoint))
            throw new BlockError(block, $"{path}.tipJoint", "missing");
        if (s.RootJoint == s.TipJoint)
            throw new BlockError(block, $"{path}.tipJoint", $"\"{s.TipJoint}\" is the root too: a strand has {t.MinBones} to {t.MaxBones} bones");

        var presetName = s.Preset ?? t.DefaultPreset;
        if (!t.Presets.TryGetValue(presetName, out var preset))
            throw new BlockError(block, $"{path}.preset", $"\"{presetName}\" is not a strand preset (known: {string.Join(", ", t.Presets.Keys)})");

        var bendExplicit = s.BendStiffness is not null;
        var flat = new double[t.SettingsFloats];
        var pos = 0;
        foreach (var spec in t.SettingsOrder)
        {
            var fieldPath = $"{path}.{spec.Name}";
            if (spec.IsPublic && PublicCurve(s, spec.Name) is { } curve)
            {
                var r = CheckNum(curve.Root, block, $"{fieldPath}[0]", spec.Min, spec.Max);
                var m = CheckNum(curve.Middle, block, $"{fieldPath}[1]", spec.Min, spec.Max);
                var tip = CheckNum(curve.Tip, block, $"{fieldPath}[2]", spec.Min, spec.Max);
                flat[pos++] = r;
                flat[pos++] = m;
                flat[pos++] = tip;
                if (spec.WarnMin is { } wlo && spec.WarnMax is { } whi)
                {
                    foreach (var v in new[] { r, m, tip })
                    {
                        if (v < wlo || v > whi)
                        {
                            var msg = spec.Name switch
                            {
                                "bendStiffness" => $"{Shown(v)} is below {Shown(wlo)} (very low bendStiffness can prevent settling)",
                                "damping" => $"{Shown(v)} is below {Shown(wlo)} (very low damping can prevent settling)",
                                "radius" => $"{Shown(v)} is above {Shown(whi)} m",
                                _ => $"{Shown(v)} is outside [{Shown(wlo)}, {Shown(whi)}]",
                            };
                            warn?.Invoke(fieldPath, msg);
                            break;
                        }
                    }
                }
            }
            else
            {
                var presetArr = preset.Values[spec.Name];
                foreach (var v in presetArr) flat[pos++] = v;
            }
        }

        var outward = (
            CheckNum(preset.Outward.X, block, $"{path}.outward[0]", -t.MaxOutwardCoord, t.MaxOutwardCoord),
            CheckNum(preset.Outward.Y, block, $"{path}.outward[1]", -t.MaxOutwardCoord, t.MaxOutwardCoord),
            CheckNum(preset.Outward.Z, block, $"{path}.outward[2]", -t.MaxOutwardCoord, t.MaxOutwardCoord));

        if (s.Colliders is null)
            return new ResolvedStrand(presetName, flat, bendExplicit, preset.DelayFromLength, outward, PresetBodyShapesMask(preset.LeaveOut), []);
        if (s.Colliders.UsesBody)
            return new ResolvedStrand(presetName, flat, bendExplicit, preset.DelayFromLength, outward, AllBodyShapes, []);
        var cols = s.Colliders;
        var normalized = new List<NormalizedCollider>(cols.Custom.Count);
        for (var i = 0; i < cols.Custom.Count; i++)
        {
            var cw = $"{path}.colliders[{i}]";
            switch (cols.Custom[i])
            {
                case ClothSphereBlock sp:
                {
                    var x = CheckNum(sp.X, block, $"{cw}.x", -t.MaxColliderCoord, t.MaxColliderCoord);
                    var y = CheckNum(sp.Y, block, $"{cw}.y", -t.MaxColliderCoord, t.MaxColliderCoord);
                    var z = CheckNum(sp.Z, block, $"{cw}.z", -t.MaxColliderCoord, t.MaxColliderCoord);
                    var rad = CheckNum(sp.Radius, block, $"{cw}.radius", t.MinColliderRadius, t.MaxColliderRadius);
                    if (string.IsNullOrEmpty(sp.Joint))
                        throw new BlockError(block, $"{cw}.joint", "missing: name the joint the collider follows");
                    normalized.Add(new NormalizedCollider("sphere", sp.Joint, sp.Joint, x, y, z, x, y, z, rad));
                    break;
                }
                case ClothCapsuleBlock cap:
                {
                    if (cap.A is null) throw new BlockError(block, $"{cw}.a", "missing");
                    if (cap.B is null) throw new BlockError(block, $"{cw}.b", "missing");
                    var ax = CheckNum(cap.A.X, block, $"{cw}.a.x", -t.MaxColliderCoord, t.MaxColliderCoord);
                    var ay = CheckNum(cap.A.Y, block, $"{cw}.a.y", -t.MaxColliderCoord, t.MaxColliderCoord);
                    var az = CheckNum(cap.A.Z, block, $"{cw}.a.z", -t.MaxColliderCoord, t.MaxColliderCoord);
                    var ar = CheckNum(cap.A.Radius, block, $"{cw}.a.radius", t.MinColliderRadius, t.MaxColliderRadius);
                    if (string.IsNullOrEmpty(cap.A.Joint))
                        throw new BlockError(block, $"{cw}.a.joint", "missing: name the joint the collider follows");
                    var bx = CheckNum(cap.B.X, block, $"{cw}.b.x", -t.MaxColliderCoord, t.MaxColliderCoord);
                    var by = CheckNum(cap.B.Y, block, $"{cw}.b.y", -t.MaxColliderCoord, t.MaxColliderCoord);
                    var bz = CheckNum(cap.B.Z, block, $"{cw}.b.z", -t.MaxColliderCoord, t.MaxColliderCoord);
                    var br = CheckNum(cap.B.Radius, block, $"{cw}.b.radius", t.MinColliderRadius, t.MaxColliderRadius);
                    if (string.IsNullOrEmpty(cap.B.Joint))
                        throw new BlockError(block, $"{cw}.b.joint", "missing: name the joint the collider follows");
                    if (ar != br)
                        throw new BlockError(block, $"{cw}.b.radius", $"both ends of a strand capsule must have the same radius ({Shown(ar)} vs {Shown(br)})");
                    var dx = ax - bx;
                    var dy = ay - by;
                    var dz = az - bz;
                    if (cap.A.Joint == cap.B.Joint && Math.Sqrt(dx * dx + dy * dy + dz * dz) <= WeldM)
                        throw new BlockError(block, cw, "both ends of the capsule are at one point on the same joint: make it a sphere");
                    normalized.Add(new NormalizedCollider("capsule", cap.A.Joint, cap.B.Joint, ax, ay, az, bx, by, bz, ar));
                    break;
                }
                default:
                    throw new BlockError(block, cw, "a collider is \"sphere\" or \"capsule\"");
            }
        }
        return new ResolvedStrand(presetName, flat, bendExplicit, preset.DelayFromLength, outward, 0, normalized);
    }

    internal static string ColliderLimitMessage(int count, bool anyBody)
    {
        var t = Table;
        return anyBody
            ? $"{count} distinct custom colliders across the set: when any strand uses \"body\", the solver's {t.MaxColliders} collider slots leave at most {t.MaxOwnCollidersWithBody} for a set's own colliders"
            : $"{count} distinct custom colliders across the set: at most {t.MaxColliders} are supported";
    }

    private static int EditDistance(string a, string b)
    {
        var prev = new int[b.Length + 1];
        var curr = new int[b.Length + 1];
        for (var j = 0; j <= b.Length; j++) prev[j] = j;
        for (var i = 1; i <= a.Length; i++)
        {
            curr[0] = i;
            for (var j = 1; j <= b.Length; j++)
            {
                var cost = char.ToLowerInvariant(a[i - 1]) == char.ToLowerInvariant(b[j - 1]) ? 0 : 1;
                curr[j] = Math.Min(Math.Min(prev[j] + 1, curr[j - 1] + 1), prev[j - 1] + cost);
            }
            (prev, curr) = (curr, prev);
        }
        return prev[b.Length];
    }

    internal static IReadOnlyList<string> NearestBones(string bad, BoneGltf gltf, bool includePlayer)
    {
        var found = new List<string>(3);
        if (includePlayer && bad.Length >= 2 && bad[0] == 'j' && char.IsAsciiDigit(bad[1]))
        {
            var end = 1;
            while (end < bad.Length && char.IsAsciiDigit(bad[end])) end++;
            if (int.TryParse(bad.AsSpan(1, end - 1), NumberStyles.None, CultureInfo.InvariantCulture, out var j) && j >= 0 && j < BodyBoneNames.Joints)
                found.Add(BodyBoneNames.Name(j));
        }
        var pool = new List<string>();
        for (var n = 0; n < gltf.Names.Length; n++)
            if (gltf.IsOwn(n)) pool.Add(gltf.Names[n]);
        if (includePlayer)
            for (var j = 0; j < BodyBoneNames.Joints; j++) pool.Add(BodyBoneNames.Name(j));
        foreach (var cand in pool
                     .Select(c => (Name: c, Dist: EditDistance(bad, c), Max: Math.Max(bad.Length, c.Length)))
                     .Where(x => x.Max > 0 && x.Dist <= Math.Max(2, x.Max / 2))
                     .OrderBy(x => x.Dist)
                     .ThenBy(x => x.Name, StringComparer.Ordinal))
        {
            if (!found.Contains(cand.Name)) found.Add(cand.Name);
            if (found.Count >= 3) break;
        }
        return found;
    }

    /// <summary>Full block-define validation of <see cref="BoneSetBlock.Strands"/>, <see cref="BoneSetBlock.Rest"/> and <see cref="BoneSetBlock.Female"/>.</summary>
    internal static void Check(BlockContext ctx, BoneSetBlock s, BoneGltf? gltf)
    {
        if (s.Swing.Count > 0 && s.Strands.Count > 0)
            throw new BlockError(ctx.Block, "strands", "swing and strands cannot both be set on one bone set: keep one");
        if (s.Rest is not null)
        {
            if (s.Swing.Count > 0)
                throw new BlockError(ctx.Block, "rest", $"rest cannot be used with swing: rest is only for bone sets with {BoneRig.Asks}");
            if (s.Strands.Count == 0 && !BoneRig.Used(s))
                throw new BlockError(ctx.Block, "rest", $"rest is only for bone sets with {BoneRig.Asks}: add one of them or remove \"rest\"");
        }
        if (s.Female is not null)
        {
            if (s.Swing.Count > 0)
                throw new BlockError(ctx.Block, "female", $"female cannot be used with swing: female is only for bone sets with {BoneRig.Asks}");
            if (s.Strands.Count == 0 && !BoneRig.Used(s))
                throw new BlockError(ctx.Block, "female", $"female is only for bone sets with {BoneRig.Asks}: add one of them or remove \"female\"");
            if (s.Female.Strands is { Count: 0 })
                throw new BlockError(ctx.Block, "female.strands", "list at least one strand, or leave \"strands\" out to use the set's own");
            if (s.Female.Strands is not null && s.Strands.Count == 0)
                throw new BlockError(ctx.Block, "female.strands", "the set has no strands of its own: give it \"strands\" too, for the other body");
        }
        if (s.Strands.Count == 0) return;

        CheckList(ctx, s.Model, s.Strands, gltf, "strands");
        if (s.Female?.Strands is { } femStrands) CheckList(ctx, s.Model, femStrands, gltf, "female.strands");
    }

    internal static void CheckList(BlockContext ctx, string modelFile, IReadOnlyList<StrandBlock> list, BoneGltf? gltf, string listPath)
    {
        var t = Table;
        if (list.Count > t.MaxStrands)
            throw new BlockError(ctx.Block, listPath, $"{list.Count} strands: a bone set takes at most {t.MaxStrands}");

        var pairs = new Dictionary<(string, string), string>();
        var distinct = new HashSet<NormalizedCollider>();
        var resolvedCols = new List<IReadOnlyList<NormalizedCollider>>(list.Count);
        var anyBody = false;

        for (var i = 0; i < list.Count; i++)
        {
            var path = $"{listPath}[{i}]";
            var st = list[i] ?? throw new BlockError(ctx.Block, path, "expected a strand object");
            var res = Resolve(st, ctx.Block, path, ctx.Warn);
            if (res.BodyShapes != 0) anyBody = true;
            if (!pairs.TryAdd((st.RootJoint, st.TipJoint), path))
                throw new BlockError(ctx.Block, path, $"the strand \"{st.RootJoint}\" to \"{st.TipJoint}\" is already declared in {pairs[(st.RootJoint, st.TipJoint)]}");
            foreach (var c in res.Colliders) distinct.Add(c);
            resolvedCols.Add(res.Colliders);
        }
        var colLimit = anyBody ? t.MaxOwnCollidersWithBody : t.MaxColliders;
        if (distinct.Count > colLimit)
            throw new BlockError(ctx.Block, listPath, ColliderLimitMessage(distinct.Count, anyBody));

        if (gltf == null) return;

        int OwnNode(string bone, string field)
        {
            for (var n = 0; n < gltf.Names.Length; n++)
                if (gltf.Names[n] == bone && gltf.IsOwn(n)) return n;
            var near = NearestBones(bone, gltf, includePlayer: false);
            var hint = near.Count > 0 ? $" (nearest: {string.Join(", ", near.Select(x => $"\"{x}\""))})" : "";
            throw new BlockError(ctx.Block, field,
                $"\"{bone}\" is no bone of the set's own in {modelFile}{hint}{(BoneGltf.PlayerJoint(bone) != null ? ": the player's bones are moved by the game's animations" : ", so use a name from that armature")}");
        }

        int? AnyJoint(string name)
        {
            if (BoneGltf.PlayerJoint(name) is { } pj) return pj;
            for (var n = 0; n < gltf.Names.Length; n++)
                if (gltf.Names[n] == name && gltf.IsOwn(n)) return BodyBoneNames.Joints + n;
            return null;
        }

        // Match the cook's bone hierarchy, which folds unnamed transform nodes into the next bone.
        int OwnParent(int node)
        {
            for (var at = gltf.Parents[node]; at >= 0; at = gltf.Parents[at])
            {
                if (BoneGltf.PlayerJoint(gltf.Names[at]) != null) break;
                if (gltf.IsOwn(at)) return at;
            }
            return -1;
        }

        var owner = new Dictionary<int, int>();
        var rootNodes = new int[list.Count];

        for (var i = 0; i < list.Count; i++)
        {
            var st = list[i];
            var path = $"{listPath}[{i}]";
            var root = OwnNode(st.RootJoint, $"{path}.rootJoint");
            var tip = OwnNode(st.TipJoint, $"{path}.tipJoint");
            rootNodes[i] = root;

            var chain = new List<int>();
            for (var at = tip; ; at = OwnParent(at))
            {
                if (at < 0)
                    throw new BlockError(ctx.Block, $"{path}.tipJoint", $"\"{st.TipJoint}\" does not hang below \"{st.RootJoint}\" in {modelFile}, so choose a tip farther down the same branch");
                chain.Add(at);
                if (at == root) break;
            }
            if (chain.Count < t.MinBones || chain.Count > t.MaxBones)
                throw new BlockError(ctx.Block, path, $"{chain.Count} bones from \"{st.RootJoint}\" to \"{st.TipJoint}\": a strand takes {t.MinBones} to {t.MaxBones} bones");

            foreach (var node in chain)
            {
                if (owner.TryGetValue(node, out var prev))
                    throw new BlockError(ctx.Block, path,
                        $"bone \"{gltf.Names[node]}\" is already part of strand {prev} (\"{list[prev].RootJoint}\" to \"{list[prev].TipJoint}\") in {modelFile}, " +
                        "so shorten one of the paths because two strands cannot share a bone");
                owner[node] = i;
            }
        }

        // Carrying strands must precede any strand that hangs (directly or via own bones) on one of their bones.
        for (var i = 0; i < list.Count; i++)
        {
            var st = list[i];
            for (var anc = OwnParent(rootNodes[i]); anc >= 0; anc = OwnParent(anc))
            {
                if (owner.TryGetValue(anc, out var carrier) && carrier >= i)
                    throw new BlockError(ctx.Block, $"{listPath}[{i}]",
                        $"strand {i} (\"{st.RootJoint}\" to \"{st.TipJoint}\") hangs on bone \"{gltf.Names[anc]}\" of strand {carrier} (\"{list[carrier].RootJoint}\" to \"{list[carrier].TipJoint}\"), which comes later in the list: put the carrying strand first");
            }
        }

        void CheckColliderOrder(int si, int joint, string field)
        {
            if (joint < BodyBoneNames.Joints) return;
            for (var anc = joint - BodyBoneNames.Joints; anc >= 0; anc = OwnParent(anc))
            {
                if (owner.TryGetValue(anc, out var carrier) && carrier >= si)
                    throw new BlockError(ctx.Block, field,
                        $"strand {si} (\"{list[si].RootJoint}\" to \"{list[si].TipJoint}\") cannot use a collider on bone \"{gltf.Names[anc]}\" of strand {carrier} (\"{list[carrier].RootJoint}\" to \"{list[carrier].TipJoint}\"): put the carrying strand first or attach the collider to an earlier bone");
            }
        }

        // Validate custom collider joints on the set and deduplicate after joint resolution.
        var resolvedDistinct = new HashSet<(int, int, double, double, double, double, double, double, double)>();
        for (var i = 0; i < list.Count; i++)
        {
            var cols = resolvedCols[i];
            for (var ci = 0; ci < cols.Count; ci++)
            {
                var c = cols[ci];
                var fieldA = $"{listPath}[{i}].colliders[{ci}].{(c.Kind == "capsule" ? "a." : "")}joint";
                var ja = AnyJoint(c.JointA);
                if (ja is null)
                {
                    var near = NearestBones(c.JointA, gltf, includePlayer: true);
                    var hint = near.Count > 0 ? $" (nearest: {string.Join(", ", near.Select(x => $"\"{x}\""))})" : "";
                    throw new BlockError(ctx.Block, fieldA,
                        $"\"{c.JointA}\" is no bone of the set ({modelFile}){hint}: name a bone of the player or of this set");
                }
                CheckColliderOrder(i, ja.Value, fieldA);
                var jb = c.Kind == "sphere" ? ja : AnyJoint(c.JointB);
                if (jb is null)
                {
                    var near = NearestBones(c.JointB, gltf, includePlayer: true);
                    var hint = near.Count > 0 ? $" (nearest: {string.Join(", ", near.Select(x => $"\"{x}\""))})" : "";
                    throw new BlockError(ctx.Block, $"{listPath}[{i}].colliders[{ci}].b.joint",
                        $"\"{c.JointB}\" is no bone of the set ({modelFile}){hint}: name a bone of the player or of this set");
                }
                if (c.Kind == "capsule")
                    CheckColliderOrder(i, jb.Value, $"{listPath}[{i}].colliders[{ci}].b.joint");
                if (c.Kind == "capsule" && ja.Value == jb.Value)
                {
                    var dx = c.Ax - c.Bx;
                    var dy = c.Ay - c.By;
                    var dz = c.Az - c.Bz;
                    if (Math.Sqrt(dx * dx + dy * dy + dz * dz) <= WeldM)
                        throw new BlockError(ctx.Block, $"{listPath}[{i}].colliders[{ci}]", "both ends of the capsule are at one point on the same joint: make it a sphere");
                }
                resolvedDistinct.Add((ja.Value, jb.Value, c.Ax, c.Ay, c.Az, c.Bx, c.By, c.Bz, c.Radius));
            }
        }
        if (resolvedDistinct.Count > colLimit)
            throw new BlockError(ctx.Block, listPath, ColliderLimitMessage(resolvedDistinct.Count, anyBody));
    }

    // ---- canonical request bytes (byte-for-byte identical to tools/modelcook/cook/strands.py spec_bytes) ----

    internal static byte[] SpecBytes(IReadOnlyList<StrandBlock> strands)
    {
        var sb = new StringBuilder(SpecPrefix);
        sb.Append('l').Append(strands.Count).Append('[');
        for (var i = 0; i < strands.Count; i++)
        {
            var s = strands[i];
            var res = Resolve(s, "strands", $"strands[{i}]");
            sb.Append("l7[");
            WriteString(sb, s.RootJoint);
            WriteString(sb, s.TipJoint);
            WriteString(sb, res.Preset);
            sb.Append('i').Append(res.BendStiffnessExplicit ? '1' : '0').Append(';');
            sb.Append('l').Append(res.Settings.Length).Append('[');
            for (var k = 0; k < res.Settings.Length; k++)
            {
                if (k == DelayIndex && res.DelayFromLength) WriteString(sb, "length");
                else WriteDouble(sb, res.Settings[k]);
            }
            sb.Append(']');
            sb.Append("l3[");
            WriteDouble(sb, res.Outward.X);
            WriteDouble(sb, res.Outward.Y);
            WriteDouble(sb, res.Outward.Z);
            sb.Append(']');
            sb.Append("l2[i").Append(res.BodyShapes.ToString(CultureInfo.InvariantCulture)).Append(';');
            sb.Append('l').Append(res.Colliders.Count).Append('[');
            foreach (var c in res.Colliders)
            {
                if (c.Kind == "sphere")
                {
                    sb.Append("l6[");
                    WriteString(sb, "sphere");
                    WriteDouble(sb, c.Ax);
                    WriteDouble(sb, c.Ay);
                    WriteDouble(sb, c.Az);
                    WriteDouble(sb, c.Radius);
                    WriteString(sb, c.JointA);
                    sb.Append(']');
                }
                else
                {
                    sb.Append("l3[");
                    WriteString(sb, "capsule");
                    sb.Append("l5[");
                    WriteDouble(sb, c.Ax);
                    WriteDouble(sb, c.Ay);
                    WriteDouble(sb, c.Az);
                    WriteDouble(sb, c.Radius);
                    WriteString(sb, c.JointA);
                    sb.Append("]l5[");
                    WriteDouble(sb, c.Bx);
                    WriteDouble(sb, c.By);
                    WriteDouble(sb, c.Bz);
                    WriteDouble(sb, c.Radius);
                    WriteString(sb, c.JointB);
                    sb.Append("]]");
                }
            }
            sb.Append("]]]");
        }
        sb.Append(']');
        return Encoding.UTF8.GetBytes(sb.ToString());
    }

    internal static string SpecHash(IReadOnlyList<StrandBlock> strands) =>
        Convert.ToHexStringLower(SHA256.HashData(SpecBytes(strands)));

    private static void WriteString(StringBuilder sb, string text)
    {
        var byteCount = Encoding.UTF8.GetByteCount(text);
        sb.Append('s').Append(byteCount).Append(':').Append(text).Append(';');
    }

    private static void WriteDouble(StringBuilder sb, double value)
    {
        var bits = (ulong)BitConverter.DoubleToInt64Bits(Canon(value));
        sb.Append('d').Append(bits.ToString("x16", CultureInfo.InvariantCulture)).Append(';');
    }

    // ---- KBN1 + KST1 binary writer (matches tools/modelcook/cook/boneset.py + strands.py byte-for-byte) ----

    internal sealed record Kst1BodyInput(
        IReadOnlyList<((double X, double Y, double Z) Pos, (double X, double Y, double Z, double W) Rot)>? Rest,
        IReadOnlyList<(ushort Root, ushort Tip, uint ColliderMask, ushort BodyShapes, byte SupportKind, byte SupportIndex, (float X, float Y, float Z) OutwardGame, float[] Settings)> Strands,
        IReadOnlyList<(ushort JointA, ushort JointB, (float X, float Y, float Z) AGame, (float X, float Y, float Z) BGame, float Radius)> Colliders);

    internal static byte[] EncodeKst1(
        IReadOnlyList<((double X, double Y, double Z) Pos, (double X, double Y, double Z, double W) Rot)> bindPose,
        IReadOnlyList<Kst1BodyInput> bodies,
        IReadOnlyList<(Guid Source, Guid Companion)> routes)
    {
        if (bodies.Count < Table.MinBodies || bodies.Count > Table.MaxBodies)
            throw new InvalidOperationException($"KST1 body count {bodies.Count} must be 1 or 2");

        using var payload = new MemoryStream();
        WriteU16(payload, (ushort)bodies.Count);
        WriteU16(payload, (ushort)routes.Count);
        WriteU32(payload, 0);
        WriteU32(payload, 0);
        WritePose(payload, bindPose);

        for (var bi = 0; bi < bodies.Count; bi++)
        {
            var body = bodies[bi];
            var anyBody = body.Strands.Any(st => st.BodyShapes != 0);
            var colLimit = anyBody ? Table.MaxOwnCollidersWithBody : Table.MaxColliders;
            if (body.Colliders.Count > colLimit)
                throw new InvalidOperationException(ColliderLimitMessage(body.Colliders.Count, anyBody));
            WriteU16(payload, (ushort)body.Strands.Count);
            WriteU16(payload, (ushort)body.Colliders.Count);
            WriteU32(payload, 0);
            if (bi > 0)
            {
                var rest = body.Rest ?? throw new InvalidOperationException("KST1 second body requires a rest pose");
                if (rest.Count != bindPose.Count)
                    throw new InvalidOperationException("KST1 second body rest pose count must match own bone count");
                WritePose(payload, rest);
            }
            foreach (var st in body.Strands)
            {
                WriteU16(payload, st.Root);
                WriteU16(payload, st.Tip);
                WriteU32(payload, st.ColliderMask);
                WriteU16(payload, st.BodyShapes);
                WriteU16(payload, (ushort)st.Settings.Length);
                payload.WriteByte(st.SupportKind);
                payload.WriteByte(st.SupportIndex);
                WriteU16(payload, 0);
                WriteF32(payload, st.OutwardGame.X);
                WriteF32(payload, st.OutwardGame.Y);
                WriteF32(payload, st.OutwardGame.Z);
                foreach (var f in st.Settings) WriteF32(payload, f);
            }
            foreach (var col in body.Colliders)
            {
                WriteU16(payload, col.JointA);
                WriteU16(payload, col.JointB);
                WriteF32(payload, col.AGame.X);
                WriteF32(payload, col.AGame.Y);
                WriteF32(payload, col.AGame.Z);
                WriteF32(payload, col.BGame.X);
                WriteF32(payload, col.BGame.Y);
                WriteF32(payload, col.BGame.Z);
                WriteF32(payload, col.Radius);
            }
        }
        WriteRoutes(payload, routes);

        var bodyBytes = payload.ToArray();
        using var block = new MemoryStream(12 + bodyBytes.Length);
        block.Write("KST1"u8);
        WriteU16(block, (ushort)Table.Format);
        WriteU16(block, (ushort)Table.SolverVersion);
        WriteU32(block, (uint)bodyBytes.Length);
        block.Write(bodyBytes);
        return block.ToArray();
    }

    internal static byte[] EncodeKbones(
        Guid skeleton,
        uint number,
        IReadOnlyList<(string Name, ushort Parent, (double X, double Y, double Z) Pos, (double X, double Y, double Z, double W) Rot)> bones,
        IReadOnlyList<StrandBlock> strands,
        IReadOnlyList<(Guid Source, Guid Companion)> routes,
        IReadOnlyList<(byte Kind, byte Index)>? supports = null,
        IReadOnlyList<((double X, double Y, double Z) Pos, (double X, double Y, double Z, double W) Rot)>? bindPose = null,
        (IReadOnlyList<((double X, double Y, double Z) Pos, (double X, double Y, double Z, double W) Rot)> RestPose,
            IReadOnlyList<StrandBlock> Strands,
            IReadOnlyList<(byte Kind, byte Index)>? Supports)? female = null,
        BoneRig.Krg1Input? rig = null)
    {
        var names = bones.Select(b => Encoding.UTF8.GetBytes(b.Name + "\0")).ToArray();
        // kiln-game-value: not a game value: KBN1 header and bone row byte sizes
        var start = 48 + 48 * bones.Count;
        using var ms = new MemoryStream();
        ms.Write("KBN1"u8);
        WriteU16(ms, 1);
        WriteU16(ms, (ushort)BodyBoneNames.Joints);
        WriteU16(ms, (ushort)bones.Count);
        WriteU16(ms, 0);
        ms.Write(skeleton.ToByteArray());
        ms.Write(new byte[16]);
        WriteU32(ms, number);
        var blobAt = 0;
        for (var i = 0; i < bones.Count; i++)
        {
            var b = bones[i];
            WriteU16(ms, b.Parent);
            WriteU16(ms, 0);
            WriteF32(ms, (float)Canon(b.Rot.X));
            WriteF32(ms, (float)Canon(b.Rot.Y));
            WriteF32(ms, (float)Canon(b.Rot.Z));
            WriteF32(ms, (float)Canon(b.Rot.W));
            WriteF32(ms, (float)Canon(b.Pos.X));
            WriteF32(ms, (float)Canon(b.Pos.Y));
            WriteF32(ms, (float)Canon(b.Pos.Z));
            WriteF32(ms, 1f);
            WriteF32(ms, 1f);
            WriteF32(ms, 1f);
            WriteU32(ms, (uint)(start + blobAt));
            blobAt += names[i].Length;
        }
        foreach (var n in names) ms.Write(n);

        if (strands.Count > 0)
        {
            var ownJoint = new Dictionary<string, ushort>(StringComparer.Ordinal);
            for (var i = 0; i < bones.Count; i++) ownJoint[bones[i].Name] = (ushort)(BodyBoneNames.Joints + i);
            ushort ResolveJoint(string name)
            {
                if (ownJoint.TryGetValue(name, out var oj)) return oj;
                if (BoneGltf.PlayerJoint(name) is { } pj) return (ushort)pj;
                throw new InvalidOperationException($"unknown joint {name}");
            }

            Kst1BodyInput BuildBody(
                IReadOnlyList<((double X, double Y, double Z) Pos, (double X, double Y, double Z, double W) Rot)> pose,
                IReadOnlyList<StrandBlock> bodyStrands,
                IReadOnlyList<(byte Kind, byte Index)>? bodySupports)
            {
                var encodedStrands = new List<(ushort, ushort, uint, ushort, byte, byte, (float, float, float), float[])>(bodyStrands.Count);
                var encodedColliders = new List<(ushort, ushort, (float, float, float), (float, float, float), float)>();
                var colIndex = new Dictionary<(ushort, ushort, double, double, double, double, double, double, double), int>();

                for (var i = 0; i < bodyStrands.Count; i++)
                {
                    var st = bodyStrands[i];
                    var res = Resolve(st, "encode", $"strands[{i}]");
                    var rj = ResolveJoint(st.RootJoint);
                    var tj = ResolveJoint(st.TipJoint);

                    var length = 0.0;
                    for (var cur = tj; cur != rj; cur = bones[cur - BodyBoneNames.Joints].Parent)
                    {
                        var p = pose[cur - BodyBoneNames.Joints].Pos;
                        length += Math.Sqrt(p.X * p.X + p.Y * p.Y + p.Z * p.Z);
                    }
                    var baked = BakeSettings(res, i, length);

                    uint mask = 0;
                    foreach (var c in res.Colliders)
                    {
                        var ja = ResolveJoint(c.JointA);
                        var jb = ResolveJoint(c.JointB);
                        var key = (ja, jb, c.Ax, c.Ay, c.Az, c.Bx, c.By, c.Bz, c.Radius);
                        if (!colIndex.TryGetValue(key, out var idx))
                        {
                            idx = encodedColliders.Count;
                            colIndex[key] = idx;
                            encodedColliders.Add((ja, jb,
                                ((float)Canon(-c.Ax), (float)Canon(c.Ay), (float)Canon(c.Az)),
                                ((float)Canon(-c.Bx), (float)Canon(c.By), (float)Canon(c.Bz)),
                                (float)Canon(c.Radius)));
                        }
                        mask |= 1u << idx;
                    }
                    var outGame = ((float)Canon(-res.Outward.X), (float)Canon(res.Outward.Y), (float)Canon(res.Outward.Z));
                    var (sk, si) = bodySupports is not null ? bodySupports[i] : (SupportNone, (byte)0);
                    encodedStrands.Add((rj, tj, mask, res.BodyShapes, sk, si, outGame, [.. baked.Select(v => (float)v)]));
                }
                return new Kst1BodyInput(pose, encodedStrands, encodedColliders);
            }

            var rest0 = bones.Select(b => (b.Pos, b.Rot)).ToArray();
            var bind = bindPose ?? rest0;
            var bodies = new List<Kst1BodyInput>(2) { BuildBody(rest0, strands, supports) };
            if (female is { } fem) bodies.Add(BuildBody(fem.RestPose, fem.Strands, fem.Supports));
            ms.Write(EncodeKst1(bind, bodies, routes));
        }
        if (rig is not null)
            ms.Write(strands.Count > 0 ? BoneRig.EncodeKrg1(rig, null, []) : BoneRig.EncodeKrg1(rig, bindPose ?? [.. bones.Select(b => (b.Pos, b.Rot))], routes));
        return ms.ToArray();
    }

    internal static void WritePose(Stream dst, IReadOnlyList<((double X, double Y, double Z) Pos, (double X, double Y, double Z, double W) Rot)> pose)
    {
        foreach (var (pos, rot) in pose)
        {
            WriteF32(dst, (float)Canon(rot.X));
            WriteF32(dst, (float)Canon(rot.Y));
            WriteF32(dst, (float)Canon(rot.Z));
            WriteF32(dst, (float)Canon(rot.W));
            WriteF32(dst, (float)Canon(pos.X));
            WriteF32(dst, (float)Canon(pos.Y));
            WriteF32(dst, (float)Canon(pos.Z));
        }
    }

    /// <summary>The routes of a KST1 or a KRG1, by the bytes of the source.</summary>
    internal static void WriteRoutes(Stream dst, IReadOnlyList<(Guid Source, Guid Companion)> routes)
    {
        foreach (var (src, comp) in routes.Select(r => (Src: r.Source.ToByteArray(), Comp: r.Companion.ToByteArray())).OrderBy(r => r.Src, ByteArrayComparer.Instance))
        {
            dst.Write(src);
            dst.Write(comp);
        }
    }

    internal static void WriteU16(Stream s, ushort v) { Span<byte> b = stackalloc byte[2]; BinaryPrimitives.WriteUInt16LittleEndian(b, v); s.Write(b); }
    internal static void WriteU32(Stream s, uint v) { Span<byte> b = stackalloc byte[4]; BinaryPrimitives.WriteUInt32LittleEndian(b, v); s.Write(b); }
    internal static void WriteF32(Stream s, float v) { Span<byte> b = stackalloc byte[4]; BinaryPrimitives.WriteSingleLittleEndian(b, v); s.Write(b); }

    private sealed class ByteArrayComparer : IComparer<byte[]>
    {
        public static readonly ByteArrayComparer Instance = new();
        public int Compare(byte[]? x, byte[]? y) => x.AsSpan().SequenceCompareTo(y);
    }
}
