// SPDX-License-Identifier: MIT
// Kiln's own hair and strand solver blocks, preset table loader (embedded tools/modelcook/cook/strand_presets.json),
// validation, canonical request bytes (SpecBytes, byte-for-byte identical to tools/modelcook/cook/strands.py), and
// internal KBN1+KST1 binary encoding helper for cross-language roundtrip tests.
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

/// <summary>What a strand collides against: Kiln's built-in body capsules (<see cref="Body"/>, the default), nothing
/// (<see cref="None"/>), or a custom list of spheres and capsules on any bone of the player or bone set (<see cref="Of(IReadOnlyList{ClothColliderBlock})"/>).
/// In <c>blocks/*.json</c> written as <c>"body"</c>, <c>"none"</c>, or an array of sphere/capsule objects.
/// Not yet seen in a real game.</summary>
[Experimental(LookApi.Id, UrlFormat = LookApi.Url)]
[JsonConverter(typeof(StrandCollidersConverter))]
public sealed record StrandColliders
{
    private StrandColliders(bool usesBodyCapsules, IReadOnlyList<ClothColliderBlock> custom)
    {
        UsesBodyCapsules = usesBodyCapsules;
        Custom = custom;
    }

    /// <summary>True when the strand uses Kiln's built-in body capsules (head, neck, shoulders, arms, chest, back, hips).</summary>
    public bool UsesBodyCapsules { get; }

    /// <summary>Custom spheres and capsules on any bone of the player or the bone set. Empty when <see cref="UsesBodyCapsules"/> is true or <see cref="None"/>.</summary>
    public IReadOnlyList<ClothColliderBlock> Custom { get; }

    /// <summary>Kiln's built-in body capsules (the default when <see cref="StrandBlock.Colliders"/> is null).</summary>
    public static StrandColliders Body { get; } = new(true, []);

    /// <summary>No collision shapes.</summary>
    public static StrandColliders None { get; } = new(false, []);

    /// <summary>A custom list of spheres and capsules (up to 32 distinct colliders across a bone set).</summary>
    /// <param name="colliders">Spheres and capsules in glTF bind model space.</param>
    public static StrandColliders Of(params ClothColliderBlock[] colliders) => Of((IReadOnlyList<ClothColliderBlock>)colliders);

    /// <summary>A custom list of spheres and capsules (up to 32 distinct colliders across a bone set).</summary>
    /// <param name="colliders">Spheres and capsules in glTF bind model space.</param>
    public static StrandColliders Of(IReadOnlyList<ClothColliderBlock> colliders)
    {
        ArgumentNullException.ThrowIfNull(colliders);
        return colliders.Count == 0 ? None : new StrandColliders(false, [.. colliders]);
    }

    /// <inheritdoc/>
    public bool Equals(StrandColliders? other) =>
        other is not null && UsesBodyCapsules == other.UsesBodyCapsules && Custom.SequenceEqual(other.Custom);

    /// <inheritdoc/>
    public override int GetHashCode()
    {
        var hc = new HashCode();
        hc.Add(UsesBodyCapsules);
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
        if (v.UsesBodyCapsules) w.WriteStringValue("body");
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

    /// <summary>Starting preset (<c>hair</c>, <c>beard</c>, <c>braid</c>, <c>tail</c>, <c>ribbon</c>, <c>chain</c>).
    /// Null: <c>hair</c>. Resolved to finished numbers at cook time; other fields override it.</summary>
    public string? Preset { get; init; }

    /// <summary>Resistance to bending away from the rest curve, [0, 1000] (preliminary working range [0, 200]). One number or [root, middle, tip]. Null: preset value.</summary>
    public StrandCurve? BendStiffness { get; init; }

    /// <summary>Velocity damping along the strand, [0, 100] (preliminary working range [0, 50]). One number or [root, middle, tip]. Null: preset value.</summary>
    public StrandCurve? Damping { get; init; }

    /// <summary>Follow-through lag along the strand, [0, 10] (preliminary working range [0, 4]). One number or [root, middle, tip]. Null: preset value.</summary>
    public StrandCurve? Lag { get; init; }

    /// <summary>Gravity multiplier, [-10, 10] (preliminary working range [-4, 4]): 0 floats, negative rises. One number or [root, middle, tip]. Null: preset value.</summary>
    public StrandCurve? GravityScale { get; init; }

    /// <summary>How much of the wearer's motion the strand carries over, [0, 10] (preliminary working range [0, 4]). One number or [root, middle, tip]. Null: preset value.</summary>
    public StrandCurve? Inertia { get; init; }

    /// <summary>How much wind pushes the strand, [0, 10] (preliminary working range [0, 4]). One number or [root, middle, tip]. Null: preset value.</summary>
    public StrandCurve? Wind { get; init; }

    /// <summary>Lock thickness in metres for collision, [0, 1] (preliminary working range [0, 0.25]). One number or [root, middle, tip]. Null: preset value.</summary>
    public StrandCurve? Radius { get; init; }

    /// <summary>How strongly neighbouring strands of the set hold together, [0, 1]. Null: preset value.</summary>
    public double? Cohesion { get; init; }

    /// <summary>Collision mode: <see cref="StrandColliders.Body"/> (default when null), <see cref="StrandColliders.None"/>, or custom spheres and capsules on any bone.</summary>
    public StrandColliders? Colliders { get; init; }
}

/// <summary>Shared preset table, validation, canonical request bytes and KST1 encoding for <see cref="StrandBlock"/>.</summary>
internal static class BoneStrands
{
    internal const string SpecPrefix = "kiln-strands-1;";
    internal const double WeldM = 1e-6;
    internal const ushort AllBodyShapes = 0xFFFF;
    internal const byte SupportNone = 0, SupportOwnCollider = 1, SupportBodyShape = 2;

    internal sealed record SettingSpec(string Name, string Kind, bool IsPublic, bool ScalarInput, double Min, double Max, double? WarnMin, double? WarnMax)
    {
        public int FloatCount => Kind is "curve" or "vec3" ? 3 : 1;
    }

    internal sealed class PresetTable
    {
        public required int Format { get; init; }
        public required int SolverVersion { get; init; }
        public required int MinBones { get; init; }
        public required int MaxBones { get; init; }
        public required int MaxStrands { get; init; }
        public required int MaxColliders { get; init; }
        public required int BodyColliderSlots { get; init; }
        public int MaxOwnCollidersWithBody => MaxColliders - BodyColliderSlots;
        public required int MaxRoutes { get; init; }
        public required double MaxColliderRadius { get; init; }
        public required double WarnColliderRadius { get; init; }
        public required double MaxColliderCoord { get; init; }
        public required string DefaultPreset { get; init; }
        public required IReadOnlyList<SettingSpec> SettingsOrder { get; init; }
        public required int SettingsFloats { get; init; }
        public required IReadOnlyDictionary<string, IReadOnlyDictionary<string, double[]>> Presets { get; init; }
    }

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
        var lim = root.GetProperty("limits");
        var order = new List<SettingSpec>();
        var floats = 0;
        foreach (var e in root.GetProperty("settingsOrder").EnumerateArray())
        {
            var spec = new SettingSpec(
                e.GetProperty("name").GetString()!,
                e.GetProperty("kind").GetString()!,
                e.GetProperty("public").GetBoolean(),
                e.TryGetProperty("scalarInput", out var si) && si.GetBoolean(),
                e.GetProperty("min").GetDouble(),
                e.GetProperty("max").GetDouble(),
                e.TryGetProperty("warnMin", out var wmin) ? wmin.GetDouble() : null,
                e.TryGetProperty("warnMax", out var wmax) ? wmax.GetDouble() : null);
            order.Add(spec);
            floats += spec.FloatCount;
        }
        var presets = new Dictionary<string, IReadOnlyDictionary<string, double[]>>(StringComparer.Ordinal);
        foreach (var prop in root.GetProperty("presets").EnumerateObject())
        {
            var map = new Dictionary<string, double[]>(StringComparer.Ordinal);
            foreach (var f in prop.Value.EnumerateObject())
            {
                if (f.Value.ValueKind == JsonValueKind.Array)
                    map[f.Name] = [.. f.Value.EnumerateArray().Select(x => Canon(x.GetDouble()))];
                else
                    map[f.Name] = [Canon(f.Value.GetDouble())];
            }
            presets[prop.Name] = map;
        }
        return new PresetTable
        {
            Format = root.GetProperty("format").GetInt32(),
            SolverVersion = root.GetProperty("solverVersion").GetInt32(),
            MinBones = lim.GetProperty("minBones").GetInt32(),
            MaxBones = lim.GetProperty("maxBones").GetInt32(),
            MaxStrands = lim.GetProperty("maxStrands").GetInt32(),
            MaxColliders = lim.GetProperty("maxColliders").GetInt32(),
            BodyColliderSlots = lim.GetProperty("bodyColliderSlots").GetInt32(),
            MaxRoutes = lim.GetProperty("maxRoutes").GetInt32(),
            MaxColliderRadius = lim.GetProperty("maxColliderRadius").GetDouble(),
            WarnColliderRadius = lim.GetProperty("warnColliderRadius").GetDouble(),
            MaxColliderCoord = lim.GetProperty("maxColliderCoord").GetDouble(),
            DefaultPreset = root.GetProperty("defaultPreset").GetString()!,
            SettingsOrder = order,
            SettingsFloats = floats,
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
        "cohesion" => s.Cohesion is { } c ? new StrandCurve(c) : null,
        _ => null,
    };

    private static double CheckNum(double v, string block, string field, double lo, double hi, bool openLow = false)
    {
        if (!double.IsFinite(v) || (openLow ? v <= lo : v < lo) || v > hi)
            throw new BlockError(block, field, $"{Shown(v)} is outside {(openLow ? "(" : "[")}{Shown(lo)}, {Shown(hi)}]");
        return Canon(v);
    }

    internal readonly record struct NormalizedCollider(string Kind, string JointA, string JointB, double Ax, double Ay, double Az, double Bx, double By, double Bz, double Radius);

    internal static ushort PresetBodyShapesMask(IReadOnlyDictionary<string, double[]> baseVals)
    {
        if (!baseVals.TryGetValue("bodyShapesLeftOut", out var leftOut)) return AllBodyShapes;
        ushort mask = AllBodyShapes;
        foreach (var raw in leftOut)
        {
            var n = (int)raw;
            if (raw != n || n < 0 || n >= Table.BodyColliderSlots)
                throw new InvalidOperationException($"preset bodyShapesLeftOut entry {raw} is outside [0, {Table.BodyColliderSlots - 1}]");
            mask = (ushort)(mask & ~(1 << n));
        }
        return mask;
    }

    internal static (double[] Settings, (double X, double Y, double Z) Outward, ushort BodyShapes, IReadOnlyList<NormalizedCollider> Colliders) Resolve(
        StrandBlock s, string block, string path, Action<string, string>? warn = null)
    {
        var t = Table;
        if (string.IsNullOrEmpty(s.RootJoint))
            throw new BlockError(block, $"{path}.rootJoint", "missing");
        if (string.IsNullOrEmpty(s.TipJoint))
            throw new BlockError(block, $"{path}.tipJoint", "missing");
        if (s.RootJoint == s.TipJoint)
            throw new BlockError(block, $"{path}.tipJoint", $"\"{s.TipJoint}\" is the root too: a strand has {t.MinBones} to {t.MaxBones} bones");

        var presetName = s.Preset ?? t.DefaultPreset;
        if (!t.Presets.TryGetValue(presetName, out var baseVals))
            throw new BlockError(block, $"{path}.preset", $"\"{presetName}\" is not a strand preset (known: {string.Join(", ", t.Presets.Keys)})");

        var flat = new double[t.SettingsFloats];
        var pos = 0;
        foreach (var spec in t.SettingsOrder)
        {
            var fieldPath = $"{path}.{spec.Name}";
            if (spec.IsPublic && PublicCurve(s, spec.Name) is { } curve)
            {
                var r = CheckNum(curve.Root, block, spec.ScalarInput ? fieldPath : $"{fieldPath}[0]", spec.Min, spec.Max);
                var m = CheckNum(curve.Middle, block, spec.ScalarInput ? fieldPath : $"{fieldPath}[1]", spec.Min, spec.Max);
                var tip = CheckNum(curve.Tip, block, spec.ScalarInput ? fieldPath : $"{fieldPath}[2]", spec.Min, spec.Max);
                flat[pos++] = r;
                flat[pos++] = m;
                flat[pos++] = tip;
                if (spec.WarnMin is { } wlo && spec.WarnMax is { } whi)
                {
                    foreach (var v in new[] { r, m, tip })
                    {
                        if (v < wlo || v > whi)
                        {
                            warn?.Invoke(fieldPath, $"{Shown(v)} is outside the preliminary working range [{Shown(wlo)}, {Shown(whi)}]");
                            break;
                        }
                    }
                }
            }
            else
            {
                var presetArr = baseVals[spec.Name];
                foreach (var v in presetArr) flat[pos++] = v;
            }
        }

        var outward = baseVals.TryGetValue("outward", out var ow) && ow.Length == 3
            ? (CheckNum(ow[0], block, $"{path}.outward[0]", -t.MaxColliderCoord, t.MaxColliderCoord),
               CheckNum(ow[1], block, $"{path}.outward[1]", -t.MaxColliderCoord, t.MaxColliderCoord),
               CheckNum(ow[2], block, $"{path}.outward[2]", -t.MaxColliderCoord, t.MaxColliderCoord))
            : (0.0, 0.0, 0.0);

        if (s.Colliders is null)
            return (flat, outward, PresetBodyShapesMask(baseVals), []);
        if (s.Colliders.UsesBodyCapsules)
            return (flat, outward, AllBodyShapes, []);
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
                    var rad = CheckNum(sp.Radius, block, $"{cw}.radius", 0.0, t.MaxColliderRadius, openLow: true);
                    if (string.IsNullOrEmpty(sp.Joint))
                        throw new BlockError(block, $"{cw}.joint", "missing: name the joint the collider follows");
                    if (rad > t.WarnColliderRadius)
                        warn?.Invoke($"{cw}.radius", $"{Shown(rad)} is above {Shown(t.WarnColliderRadius)} m; larger collider radii are untested");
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
                    var ar = CheckNum(cap.A.Radius, block, $"{cw}.a.radius", 0.0, t.MaxColliderRadius, openLow: true);
                    if (string.IsNullOrEmpty(cap.A.Joint))
                        throw new BlockError(block, $"{cw}.a.joint", "missing: name the joint the collider follows");
                    var bx = CheckNum(cap.B.X, block, $"{cw}.b.x", -t.MaxColliderCoord, t.MaxColliderCoord);
                    var by = CheckNum(cap.B.Y, block, $"{cw}.b.y", -t.MaxColliderCoord, t.MaxColliderCoord);
                    var bz = CheckNum(cap.B.Z, block, $"{cw}.b.z", -t.MaxColliderCoord, t.MaxColliderCoord);
                    var br = CheckNum(cap.B.Radius, block, $"{cw}.b.radius", 0.0, t.MaxColliderRadius, openLow: true);
                    if (string.IsNullOrEmpty(cap.B.Joint))
                        throw new BlockError(block, $"{cw}.b.joint", "missing: name the joint the collider follows");
                    if (ar != br)
                        throw new BlockError(block, $"{cw}.b.radius", $"both ends of a strand capsule must have the same radius ({Shown(ar)} vs {Shown(br)})");
                    var dx = ax - bx;
                    var dy = ay - by;
                    var dz = az - bz;
                    if (cap.A.Joint == cap.B.Joint && Math.Sqrt(dx * dx + dy * dy + dz * dz) <= WeldM)
                        throw new BlockError(block, cw, "both ends of the capsule are at one point on the same joint: make it a sphere");
                    if (ar > t.WarnColliderRadius)
                        warn?.Invoke($"{cw}.radius", $"{Shown(ar)} is above {Shown(t.WarnColliderRadius)} m; larger collider radii are untested");
                    normalized.Add(new NormalizedCollider("capsule", cap.A.Joint, cap.B.Joint, ax, ay, az, bx, by, bz, ar));
                    break;
                }
                default:
                    throw new BlockError(block, cw, "a collider is \"sphere\" or \"capsule\"");
            }
        }
        return (flat, outward, 0, normalized);
    }

    internal static string ColliderLimitMessage(int count, bool anyBody)
    {
        var t = Table;
        return anyBody
            ? $"{count} distinct custom colliders across the set: when any strand uses \"body\", the solver's {t.MaxColliders} collider slots leave at most {t.MaxOwnCollidersWithBody} for a set's own colliders"
            : $"{count} distinct custom colliders across the set: at most {t.MaxColliders} are supported";
    }

    /// <summary>Full block-define validation of <see cref="BoneSetBlock.Strands"/> (with or without glTF).</summary>
    internal static void Check(BlockContext ctx, BoneSetBlock s, BoneGltf? gltf)
    {
        if (s.Swing.Count > 0 && s.Strands.Count > 0)
            throw new BlockError(ctx.Block, "strands", "swing and strands cannot both be set on one bone set: keep one");
        if (s.Strands.Count == 0) return;

        var t = Table;
        if (s.Strands.Count > t.MaxStrands)
            throw new BlockError(ctx.Block, "strands", $"{s.Strands.Count} strands: a bone set takes at most {t.MaxStrands}");

        var pairs = new Dictionary<(string, string), string>();
        var distinct = new HashSet<NormalizedCollider>();
        var resolvedCols = new List<IReadOnlyList<NormalizedCollider>>(s.Strands.Count);
        var anyBody = false;

        for (var i = 0; i < s.Strands.Count; i++)
        {
            var path = $"strands[{i}]";
            var st = s.Strands[i] ?? throw new BlockError(ctx.Block, path, "expected a strand object");
            var (_, _, bodyShapes, cols) = Resolve(st, ctx.Block, path, ctx.Warn);
            if (bodyShapes != 0) anyBody = true;
            if (!pairs.TryAdd((st.RootJoint, st.TipJoint), path))
                throw new BlockError(ctx.Block, path, $"the strand \"{st.RootJoint}\" to \"{st.TipJoint}\" is already declared in {pairs[(st.RootJoint, st.TipJoint)]}");
            foreach (var c in cols) distinct.Add(c);
            resolvedCols.Add(cols);
        }
        var colLimit = anyBody ? t.MaxOwnCollidersWithBody : t.MaxColliders;
        if (distinct.Count > colLimit)
            throw new BlockError(ctx.Block, "strands", ColliderLimitMessage(distinct.Count, anyBody));

        if (gltf == null) return;

        int OwnNode(string bone, string field)
        {
            for (var n = 0; n < gltf.Names.Length; n++)
                if (gltf.Names[n] == bone && gltf.IsOwn(n)) return n;
            throw new BlockError(ctx.Block, field,
                $"\"{bone}\" is no bone of the set's own in {s.Model}{(BoneGltf.PlayerJoint(bone) != null ? ": the player's bones are moved by the game's animations" : "")}");
        }

        int? AnyJoint(string name)
        {
            if (BoneGltf.PlayerJoint(name) is { } pj) return pj;
            for (var n = 0; n < gltf.Names.Length; n++)
                if (gltf.Names[n] == name && gltf.IsOwn(n)) return BodyBoneNames.Joints + n;
            return null;
        }

        var owner = new Dictionary<int, int>();
        var rootNodes = new int[s.Strands.Count];

        for (var i = 0; i < s.Strands.Count; i++)
        {
            var st = s.Strands[i];
            var path = $"strands[{i}]";
            var root = OwnNode(st.RootJoint, $"{path}.rootJoint");
            var tip = OwnNode(st.TipJoint, $"{path}.tipJoint");
            rootNodes[i] = root;

            var chain = new List<int>();
            for (var at = tip; ; at = gltf.Parents[at])
            {
                if (at < 0 || !gltf.IsOwn(at) || chain.Count > gltf.Names.Length)
                    throw new BlockError(ctx.Block, $"{path}.tipJoint", $"\"{st.TipJoint}\" does not hang below \"{st.RootJoint}\" along one branch");
                chain.Add(at);
                if (at == root) break;
            }
            if (chain.Count < t.MinBones || chain.Count > t.MaxBones)
                throw new BlockError(ctx.Block, path, $"{chain.Count} bones from \"{st.RootJoint}\" to \"{st.TipJoint}\": a strand takes {t.MinBones} to {t.MaxBones} bones");

            foreach (var node in chain)
            {
                if (owner.TryGetValue(node, out var prev))
                    throw new BlockError(ctx.Block, path,
                        $"bone \"{gltf.Names[node]}\" is already part of strand {prev} (\"{s.Strands[prev].RootJoint}\" to \"{s.Strands[prev].TipJoint}\"): two strands cannot share a bone");
                owner[node] = i;
            }
        }

        // Carrying strands must precede any strand that hangs (directly or via own bones) on one of their bones.
        for (var i = 0; i < s.Strands.Count; i++)
        {
            var st = s.Strands[i];
            for (int anc = gltf.Parents[rootNodes[i]], steps = 0; anc >= 0 && gltf.IsOwn(anc) && steps < gltf.Names.Length; anc = gltf.Parents[anc], steps++)
            {
                if (owner.TryGetValue(anc, out var carrier) && carrier >= i)
                    throw new BlockError(ctx.Block, $"strands[{i}]",
                        $"strand {i} (\"{st.RootJoint}\" to \"{st.TipJoint}\") hangs on bone \"{gltf.Names[anc]}\" of strand {carrier} (\"{s.Strands[carrier].RootJoint}\" to \"{s.Strands[carrier].TipJoint}\"), which comes later in the list: put the carrying strand first");
            }
        }

        // Validate custom collider joints on the set and deduplicate after joint resolution.
        var resolvedDistinct = new HashSet<(int, int, double, double, double, double, double, double, double)>();
        for (var i = 0; i < s.Strands.Count; i++)
        {
            var cols = resolvedCols[i];
            for (var ci = 0; ci < cols.Count; ci++)
            {
                var c = cols[ci];
                var ja = AnyJoint(c.JointA);
                if (ja is null)
                    throw new BlockError(ctx.Block, $"strands[{i}].colliders[{ci}].{(c.Kind == "capsule" ? "a." : "")}joint",
                        $"\"{c.JointA}\" is no bone of the set ({s.Model}): name a bone of the player or of this set");
                var jb = c.Kind == "sphere" ? ja : AnyJoint(c.JointB);
                if (jb is null)
                    throw new BlockError(ctx.Block, $"strands[{i}].colliders[{ci}].b.joint",
                        $"\"{c.JointB}\" is no bone of the set ({s.Model}): name a bone of the player or of this set");
                if (c.Kind == "capsule" && ja.Value == jb.Value)
                {
                    var dx = c.Ax - c.Bx;
                    var dy = c.Ay - c.By;
                    var dz = c.Az - c.Bz;
                    if (Math.Sqrt(dx * dx + dy * dy + dz * dz) <= WeldM)
                        throw new BlockError(ctx.Block, $"strands[{i}].colliders[{ci}]", "both ends of the capsule are at one point on the same joint: make it a sphere");
                }
                resolvedDistinct.Add((ja.Value, jb.Value, c.Ax, c.Ay, c.Az, c.Bx, c.By, c.Bz, c.Radius));
            }
        }
        if (resolvedDistinct.Count > colLimit)
            throw new BlockError(ctx.Block, "strands", ColliderLimitMessage(resolvedDistinct.Count, anyBody));
    }

    // ---- canonical request bytes (byte-for-byte identical to tools/modelcook/cook/strands.py spec_bytes) ----

    internal static byte[] SpecBytes(IReadOnlyList<StrandBlock> strands)
    {
        var sb = new StringBuilder(SpecPrefix);
        sb.Append('l').Append(strands.Count).Append('[');
        for (var i = 0; i < strands.Count; i++)
        {
            var s = strands[i];
            var (settings, outward, bodyShapes, cols) = Resolve(s, "strands", $"strands[{i}]");
            sb.Append("l5[");
            WriteString(sb, s.RootJoint);
            WriteString(sb, s.TipJoint);
            sb.Append('l').Append(settings.Length).Append('[');
            foreach (var v in settings) WriteDouble(sb, v);
            sb.Append(']');
            sb.Append("l3[");
            WriteDouble(sb, outward.X);
            WriteDouble(sb, outward.Y);
            WriteDouble(sb, outward.Z);
            sb.Append(']');
            sb.Append("l2[i").Append(bodyShapes.ToString(CultureInfo.InvariantCulture)).Append(';');
            sb.Append('l').Append(cols.Count).Append('[');
            foreach (var c in cols)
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

    internal static byte[] EncodeKst1(
        IReadOnlyList<(ushort Root, ushort Tip, uint ColliderMask, ushort BodyShapes, byte SupportKind, byte SupportIndex, (float X, float Y, float Z) OutwardGame, float[] Settings)> strands,
        IReadOnlyList<(ushort JointA, ushort JointB, (float X, float Y, float Z) AGame, (float X, float Y, float Z) BGame, float Radius)> colliders,
        IReadOnlyList<(Guid Source, Guid Companion)> routes)
    {
        var anyBody = strands.Any(st => st.BodyShapes != 0);
        var colLimit = anyBody ? Table.MaxOwnCollidersWithBody : Table.MaxColliders;
        if (colliders.Count > colLimit)
            throw new InvalidOperationException(ColliderLimitMessage(colliders.Count, anyBody));

        var orderedRoutes = routes
            .Select(r => (Src: r.Source.ToByteArray(), Comp: r.Companion.ToByteArray()))
            .OrderBy(r => r.Src, ByteArrayComparer.Instance)
            .ToArray();

        using var payload = new MemoryStream();
        WriteU16(payload, (ushort)strands.Count);
        WriteU16(payload, (ushort)colliders.Count);
        WriteU16(payload, (ushort)orderedRoutes.Length);
        WriteU16(payload, 0);
        WriteU32(payload, 0);
        foreach (var st in strands)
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
        foreach (var col in colliders)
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
        foreach (var (src, comp) in orderedRoutes)
        {
            payload.Write(src);
            payload.Write(comp);
        }

        var body = payload.ToArray();
        using var block = new MemoryStream(12 + body.Length);
        block.Write("KST1"u8);
        WriteU16(block, (ushort)Table.Format);
        WriteU16(block, (ushort)Table.SolverVersion);
        WriteU32(block, (uint)body.Length);
        block.Write(body);
        return block.ToArray();
    }

    internal static byte[] EncodeKbones(
        Guid skeleton,
        uint number,
        IReadOnlyList<(string Name, ushort Parent, (float X, float Y, float Z) Pos, (float X, float Y, float Z, float W) Rot)> bones,
        IReadOnlyList<StrandBlock> strands,
        IReadOnlyList<(Guid Source, Guid Companion)> routes)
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
            WriteF32(ms, b.Rot.X);
            WriteF32(ms, b.Rot.Y);
            WriteF32(ms, b.Rot.Z);
            WriteF32(ms, b.Rot.W);
            WriteF32(ms, b.Pos.X);
            WriteF32(ms, b.Pos.Y);
            WriteF32(ms, b.Pos.Z);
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

            var encodedStrands = new List<(ushort, ushort, uint, ushort, byte, byte, (float, float, float), float[])>(strands.Count);
            var encodedColliders = new List<(ushort, ushort, (float, float, float), (float, float, float), float)>();
            var colIndex = new Dictionary<(ushort, ushort, double, double, double, double, double, double, double), int>();

            for (var i = 0; i < strands.Count; i++)
            {
                var st = strands[i];
                var (settings, outward, bodyShapes, cols) = Resolve(st, "encode", $"strands[{i}]");
                uint mask = 0;
                foreach (var c in cols)
                {
                    var ja = ResolveJoint(c.JointA);
                    var jb = ResolveJoint(c.JointB);
                    var key = (ja, jb, c.Ax, c.Ay, c.Az, c.Bx, c.By, c.Bz, c.Radius);
                    if (!colIndex.TryGetValue(key, out var idx))
                    {
                        idx = encodedColliders.Count;
                        colIndex[key] = idx;
                        // glTF -> game bind model space: mirror X (canonical +0.0)
                        encodedColliders.Add((ja, jb,
                            ((float)Canon(-c.Ax), (float)Canon(c.Ay), (float)Canon(c.Az)),
                            ((float)Canon(-c.Bx), (float)Canon(c.By), (float)Canon(c.Bz)),
                            (float)Canon(c.Radius)));
                    }
                    mask |= 1u << idx;
                }
                var outGame = ((float)Canon(-outward.X), (float)Canon(outward.Y), (float)Canon(outward.Z));
                encodedStrands.Add((ResolveJoint(st.RootJoint), ResolveJoint(st.TipJoint), mask,
                    bodyShapes, SupportNone, 0, outGame, [.. settings.Select(v => (float)v)]));
            }
            ms.Write(EncodeKst1(encodedStrands, encodedColliders, routes));
        }
        return ms.ToArray();
    }

    private static void WriteU16(Stream s, ushort v) { Span<byte> b = stackalloc byte[2]; BinaryPrimitives.WriteUInt16LittleEndian(b, v); s.Write(b); }
    private static void WriteU32(Stream s, uint v) { Span<byte> b = stackalloc byte[4]; BinaryPrimitives.WriteUInt32LittleEndian(b, v); s.Write(b); }
    private static void WriteF32(Stream s, float v) { Span<byte> b = stackalloc byte[4]; BinaryPrimitives.WriteSingleLittleEndian(b, v); s.Write(b); }

    private sealed class ByteArrayComparer : IComparer<byte[]>
    {
        public static readonly ByteArrayComparer Instance = new();
        public int Compare(byte[]? x, byte[]? y) => x.AsSpan().SequenceCompareTo(y);
    }
}
