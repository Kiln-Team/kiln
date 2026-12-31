// SPDX-License-Identifier: MIT
// BoneAdjustment (0.2.0-dev.33.46, experimental KILNX037): what a character's own look changes about one bone of a mod's
// bone set (BodyShape.OwnBones). It is part of the body shape: the server keeps it with the look by the bone's full name
// (LookBoneValue below is the saved form), finds the bone's number (OwnBoneNames.cs), sends it to Kiln clients on
// kiln:own-bone-shapes (OwnBoneShapeSync.cs), and native lays it over the bone's clips and below the turns by code.
using System.Diagnostics.CodeAnalysis;
using System.Globalization;
using System.Numerics;
using System.Text.Json.Serialization;

namespace Kiln;

/// <summary>
/// What a character's look changes about one bone of a mod's own (<see cref="BodyShape.OwnBones"/>): a longer ear, a horn turned
/// outward. It is added to the bone as the mod made it, below its parent and above the clips that play on it. Immutable; change
/// it with <c>with</c>. Since 0.2.0-dev.33.46 (mod API 0.2.86, experimental, not yet seen in a real game).
/// </summary>
/// <remarks>The fields mean what they mean in a <see cref="BoneTurn"/> that adds to the pose at full weight. A bone's
/// <see cref="Scale"/> is handed on to the bones that hang on it: give an uneven one (three different numbers) to the last bone of
/// a line only, else the bones below it are skewed.</remarks>
[Experimental(LookApi.Id, UrlFormat = LookApi.Url)]
public sealed record BoneAdjustment
{
    internal const float MaxOffset = 100f;
    internal const float MaxScale = 1000f;

    private readonly Vector3 _offset;
    private readonly Quaternion _rotation = Quaternion.Identity;
    private readonly Vector3 _scale = Vector3.One;

    /// <summary>How far the bone moves from its place, in metres along its parent's axes, at most 100 m away. The axes are the
    /// game's, which mirror glTF's and Blender's X.</summary>
    /// <exception cref="ArgumentOutOfRangeException">Set to a number that isn't finite, or to a place more than 100 m away.</exception>
    public Vector3 Offset
    {
        get => _offset;
        init => _offset = ValidOffset(value) ? value
            : throw new ArgumentOutOfRangeException(nameof(Offset), value, "a bone's offset is finite and at most 100 m long");
    }

    /// <summary>The turn, in the bone's own frame. It is kept at length 1. The axes are the game's: a turn about the bone's X goes as
    /// it does in glTF and Blender, one about its Y or Z the other way round (<see cref="BoneTurn.Rotation"/>).</summary>
    /// <exception cref="ArgumentException">Set to numbers that are no quaternion.</exception>
    public Quaternion Rotation
    {
        get => _rotation;
        init => _rotation = Turn(value) ?? throw new ArgumentException("the rotation is no quaternion", nameof(Rotation));
    }

    /// <summary>The size along the bone's three axes, 1 as the mod made it. Each is above 0 and at most 1000.</summary>
    /// <exception cref="ArgumentOutOfRangeException">Set to a number that isn't above 0 and at most 1000.</exception>
    public Vector3 Scale
    {
        get => _scale;
        init => _scale = ValidScale(value) ? value
            : throw new ArgumentOutOfRangeException(nameof(Scale), value, "each number of a bone's scale is above 0 and at most 1000");
    }

    /// <summary>A turn of <paramref name="x"/>, <paramref name="y"/> and <paramref name="z"/> degrees about the bone's own axes: Z
    /// first, then X, then Y, as <see cref="BoneTurn.Euler"/>.</summary>
    /// <param name="x">Degrees about the bone's X.</param>
    /// <param name="y">Degrees about the bone's Y.</param>
    /// <param name="z">Degrees about the bone's Z.</param>
    /// <returns>The adjustment.</returns>
    /// <exception cref="ArgumentException">An angle isn't finite.</exception>
    public static BoneAdjustment Euler(float x, float y, float z) => new()
    {
        Rotation = Quaternion.CreateFromYawPitchRoll(float.DegreesToRadians(y), float.DegreesToRadians(x), float.DegreesToRadians(z)),
    };

    /// <summary>True when it changes nothing: the bone as the mod made it. <see cref="BodyShape.OwnBones"/> leaves such a one
    /// out.</summary>
    public bool IsNormal => _offset == Vector3.Zero && _rotation == Quaternion.Identity && _scale == Vector3.One;

    /// <summary>A short description, never null or empty: "Unchanged", or what it does ("moved 0 0.02 0 m, turned 15°, size 1
    /// 1.3 1").</summary>
    public string DisplayName
    {
        get
        {
            if (IsNormal) return "Unchanged";
            var says = new List<string>(3);
            if (_offset != Vector3.Zero) says.Add($"moved {F(_offset)} m");
            if (_rotation != Quaternion.Identity)
                says.Add("turned " + F(float.RadiansToDegrees(2f * MathF.Acos(Math.Clamp(MathF.Abs(_rotation.W), 0f, 1f)))) + "°");
            if (_scale != Vector3.One) says.Add(_scale.X == _scale.Y && _scale.Y == _scale.Z ? $"size {F(_scale.X)}" : $"size {F(_scale)}");
            return string.Join(", ", says);
        }
    }

    /// <summary><see cref="DisplayName"/>.</summary>
    public override string ToString() => DisplayName;

    private static string F(float v) => v.ToString("0.###", CultureInfo.InvariantCulture);

    private static string F(Vector3 v) => $"{F(v.X)} {F(v.Y)} {F(v.Z)}";

    // not finite is no number these comparisons are true for
    internal static bool ValidOffset(Vector3 v) => v.LengthSquared() <= MaxOffset * MaxOffset;

    internal static bool ValidScale(Vector3 v) => v.X is > 0f and <= MaxScale && v.Y is > 0f and <= MaxScale && v.Z is > 0f and <= MaxScale;

    /// <summary>The turn at length 1; null when it is none. One that is at length 1 already stays as it is, bit for bit: a saved look
    /// that is read and written again doesn't creep.</summary>
    internal static Quaternion? Turn(Quaternion q)
    {
        var length = q.LengthSquared();
        if (!float.IsFinite(length) || length < 1e-12f) return null;
        if (q is { X: 0f, Y: 0f, Z: 0f }) return Quaternion.Identity;   // also (0, 0, 0, -1), the same turn
        return MathF.Abs(length - 1f) < 1e-6f ? q : Quaternion.Normalize(q);
    }
}

/// <summary>One own bone's adjustment as the look overlay saves it: <c>{ "o": [x, y, z], "r": [x, y, z, w], "s": [x, y, z] }</c>, each
/// only when it isn't the default. Reading is lenient, as <see cref="LookShapeValue"/>'s: a member that isn't valid reads as the
/// default. Never changed once made, so copies share it.</summary>
internal sealed class LookBoneValue
{
    [JsonPropertyName("o"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public float[]? Offset { get; set; }
    [JsonPropertyName("r"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public float[]? Rotation { get; set; }
    [JsonPropertyName("s"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] public float[]? Scale { get; set; }

    internal static LookBoneValue From(BoneAdjustment a) => new()
    {
        Offset = a.Offset == Vector3.Zero ? null : [a.Offset.X, a.Offset.Y, a.Offset.Z],
        Rotation = a.Rotation == Quaternion.Identity ? null : [a.Rotation.X, a.Rotation.Y, a.Rotation.Z, a.Rotation.W],
        Scale = a.Scale == Vector3.One ? null : [a.Scale.X, a.Scale.Y, a.Scale.Z],
    };

    internal BoneAdjustment ToAdjustment() => new()
    {
        Offset = OffsetOf() ?? Vector3.Zero, Rotation = TurnOf() ?? Quaternion.Identity, Scale = ScaleOf() ?? Vector3.One,
    };

    /// <summary>Every member that is there is one an adjustment takes.</summary>
    internal bool Valid => (Offset is null || OffsetOf() is not null) && (Rotation is null || TurnOf() is not null) &&
                           (Scale is null || ScaleOf() is not null);

    private Vector3? OffsetOf() => Offset is [var x, var y, var z] && BoneAdjustment.ValidOffset(new(x, y, z)) ? new(x, y, z) : null;

    private Quaternion? TurnOf() => Rotation is [var x, var y, var z, var w] ? BoneAdjustment.Turn(new(x, y, z, w)) : null;

    private Vector3? ScaleOf() => Scale is [var x, var y, var z] && BoneAdjustment.ValidScale(new(x, y, z)) ? new(x, y, z) : null;

    /// <summary>The saved form of a shape's own bones; null without any, so that a shape without them saves as before.</summary>
    internal static Dictionary<string, LookBoneValue>? From(IReadOnlyDictionary<string, BoneAdjustment> bones) =>
        bones.Count == 0 ? null : bones.OrderBy(b => b.Key, StringComparer.Ordinal).ToDictionary(b => b.Key, b => From(b.Value), StringComparer.Ordinal);

    /// <summary>The adjustments a saved shape holds: a name that is none is left out, and of more than a character can have, the
    /// first ones stay.</summary>
    internal static IReadOnlyDictionary<string, BoneAdjustment> ToBones(Dictionary<string, LookBoneValue>? saved)
    {
        var bones = new Dictionary<string, BoneAdjustment>(StringComparer.Ordinal);
        if (saved is not null)
            foreach (var (name, value) in saved.OrderBy(b => b.Key, StringComparer.Ordinal))
            {
                if (value is null || !OwnBoneNames.TrySplit(name, out _, out _)) continue;
                var a = value.ToAdjustment();
                if (a.IsNormal) continue;
                bones[name] = a;
                if (bones.Count == OwnBoneNames.MaxBones) break;
            }
        return bones;
    }

    /// <summary><paramref name="saved"/> with <paramref name="changes"/> laid over it: a value replaces the bone's, one that changes
    /// nothing takes it off, and every other name stays. Where that is more than a character can have, the saved ones stay.</summary>
    internal static Dictionary<string, LookBoneValue>? Changed(Dictionary<string, LookBoneValue>? saved, IReadOnlyDictionary<string, BoneAdjustment> changes)
    {
        var bones = From(ToBones(saved)) ?? new(StringComparer.Ordinal);
        foreach (var (name, a) in changes)
            if (a.IsNormal) bones.Remove(name);
        foreach (var (name, a) in changes)
            if (!a.IsNormal && (bones.Count < OwnBoneNames.MaxBones || bones.ContainsKey(name))) bones[name] = From(a);
        return bones.Count == 0 ? null : bones;
    }
}
