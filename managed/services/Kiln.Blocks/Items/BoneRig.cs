// SPDX-License-Identifier: MIT
// Bones of a set that follow the body's proportions, take a character's own shape or swing on a spring (0.2.0-dev.33.46): the fields
// followProportions, adjustable, bones, springs and (1.1.2) followSprings of a boneSets block, their checks, and the KRG1 block they become in the cooked
// <set>.kbones. The table of a spring's numbers has a twin in tools/modelcook/cook/rig.py, which writes the files, and one in
// native/services/visuals/strand_file_core.h, which reads them. docs/kiln/modding/springs.md.
using System.Globalization;
using System.Numerics;
using System.Text;

namespace Kiln;

/// <summary>What one bone of a set does differently from the rest of it (<see cref="BoneSetBlock.Bones"/>). Since 0.2.0-dev.33.46
/// (mod API 0.2.86). Not yet seen in a real game.</summary>
public sealed record BoneRules
{
    /// <summary>Whether the bone follows the body's proportions. Null: as <see cref="BoneSetBlock.FollowProportions"/> says.</summary>
    public bool? FollowProportions { get; init; }

    /// <summary>Whether a character's look may adjust the bone. Null: as <see cref="BoneSetBlock.Adjustable"/> says.</summary>
    public bool? Adjustable { get; init; }
}

/// <summary>A spring on one bone of a set (<see cref="BoneSetBlock.Springs"/>): the bone stays behind when the body moves, swings back and
/// settles. It hangs on the bone above it, one of the player's or of the set. A bone takes one spring, and none when it is part of a
/// strand. Since 0.2.0-dev.33.46 (mod API 0.2.86). Not yet seen in a real game.</summary>
public sealed record SpringBlock
{
    /// <summary>The bone it moves, as the glTF file names it. Required.</summary>
    public string Bone { get; init; } = "";

    /// <summary>How stiff it is, in radians a second, 0.5 to 200: a bone that is let go swings about <c>Stiffness / 6.28</c> times a second.</summary>
    public double Stiffness { get; init; } = 16;

    /// <summary>How soon it settles, 0.05 to 4: below 1 it swings past its place, at 1 and above it does not.</summary>
    public double Damping { get; init; } = 0.85;

    /// <summary>How much of the body's movement it takes up, each 0 to 10.</summary>
    public SpringInertia Inertia { get; init; } = 1;

    /// <summary>How much of the game's gravity pulls at it when the body leans, -10 to 10: 0 none, below 0 it lifts.</summary>
    public double GravityScale { get; init; }

    /// <summary>How much of the wind moves it, 0 to 10. It takes hold through <see cref="Drag"/>: above 0 it needs a drag above 0.</summary>
    public double Wind { get; init; }

    /// <summary>How much the air holds it back, per second, 0 to 50. With 0 the bone comes back to its place at a steady run.</summary>
    public double Drag { get; init; }

    /// <summary>Degrees it turns the bone per centimetre (0.01 m, although the limits are in metres) it is off its place, 0 to 90: 2 turns it by
    /// 2 degrees at 1 cm. 0: it only moves it.</summary>
    public double Tilt { get; init; }

    /// <summary>The most it turns the bone, in degrees, 0 to 90.</summary>
    public double MaxTilt { get; init; } = 10;

    /// <summary>Share of its size it stretches the bone per centimetre (0.01 m, although the limits are in metres) it is above its place, and
    /// squashes it per centimetre below, 0 to 1: 0.1 makes it a tenth longer at 1 cm, as far as <see cref="MaxSquash"/> lets it. 0: it keeps
    /// its size.</summary>
    public double Squash { get; init; }

    /// <summary>The most it stretches or squashes the bone, as a share of its size, 0 to 0.5.</summary>
    public double MaxSquash { get; init; } = 0.05;

    /// <summary>How far it may go to the character's right (x), down (y) and back (z), in metres, each -1 to 0. The axes are those of the
    /// glTF file: x to the character's left, y up, z the way the face looks.</summary>
    public Vector3 MinOffset { get; init; } = new(-0.02f);

    /// <summary>How far it may go to the character's left (x), up (y) and forward (z), in metres, each 0 to 1.</summary>
    public Vector3 MaxOffset { get; init; } = new(0.02f);

    /// <summary>Whether its way and its limits grow with the size the character's look gives the bone.</summary>
    public bool ScaleWithBoneSize { get; init; }
}

/// <summary>The table of a spring's numbers, the checks of a set's rig fields, and the <c>KRG1</c> block.</summary>
internal static class BoneRig
{
    internal const byte Follows = 1, CanAdjust = 2;
    internal const int Format = 1, SpringSolver = 1, MaxRoutes = 16384;
    /// <summary>The flags of the block.</summary>
    internal const uint HasRests = 1, FollowsSprings = 2;
    // kiln-game-value: not a game value: the most floats a spring in a KRG1 may have
    internal const int MaxSettingsFloats = 64;
    /// <summary>What a set must have for <c>rest</c> and <c>female</c>, in the words of the messages.</summary>
    internal const string Asks = "strands, followProportions, adjustable or springs";

    internal sealed record Setting(string Name, int FloatCount, double Min, double Max, double Default);

    /// <summary>The numbers of a spring in the file's order; the turn of its frame, four floats, follows them.</summary>
    internal static readonly Setting[] Settings =
    [
        new("stiffness", 1, 0.5, 200, 16),
        new("damping", 1, 0.05, 4, 0.85),
        new("inertia", 3, 0, 10, 1),
        new("gravityScale", 1, -10, 10, 0),
        new("wind", 1, 0, 10, 0),
        new("drag", 1, 0, 50, 0),
        new("tilt", 1, 0, 90, 0),
        new("maxTilt", 1, 0, 90, 10),
        new("squash", 1, 0, 1, 0),
        new("maxSquash", 1, 0, 0.5, 0.05),
        new("minOffset", 3, -1, 0, -0.02),
        new("maxOffset", 3, 0, 1, 0.02),
    ];

    internal const int FrameFloats = 4;
    internal static readonly int SettingsFloats = Settings.Sum(s => s.FloatCount) + FrameFloats;
    private static readonly string[] Inertia = ["linear", "vertical", "angular"];

    /// <summary>A spring's numbers in the table's order, without the frame, as the block has them.</summary>
    internal static double[] Values(SpringBlock s) =>
    [
        s.Stiffness, s.Damping, s.Inertia.Linear, s.Inertia.Vertical, s.Inertia.Angular, s.GravityScale, s.Wind, s.Drag, s.Tilt, s.MaxTilt, s.Squash, s.MaxSquash,
        s.MinOffset.X, s.MinOffset.Y, s.MinOffset.Z, s.MaxOffset.X, s.MaxOffset.Y, s.MaxOffset.Z,
    ];

    /// <summary>The first rig field a set uses; null for one without them. A field that only says false, or an empty list, is none.</summary>
    private static string? Field(BoneSetBlock s) =>
        s.FollowProportions ? "followProportions" : s.Adjustable ? "adjustable" : s.Bones.Count > 0 ? "bones" : s.Springs.Count > 0 ? "springs" : null;

    /// <summary>Whether the cook writes a <c>KRG1</c> for the set.</summary>
    internal static bool Used(BoneSetBlock s) =>
        s.FollowProportions || s.Adjustable || s.Springs.Count > 0 || s.Female?.Springs is { Count: > 0 } ||
        s.Bones.Values.Any(r => r is { FollowProportions: true } or { Adjustable: true });

    /// <summary>The checks of the fields themselves and, where the file could be read, of the bones they name. <paramref name="full"/>: the set's
    /// own full name.</summary>
    internal static void Check(BlockContext ctx, BoneSetBlock s, string full, BoneGltf? gltf)
    {
        CheckSprings(ctx, s.Springs, "springs");
        if (s.Female?.Springs is { } own) CheckSprings(ctx, own, "female.springs");
        foreach (var (bone, rule) in s.Bones)
            if (rule is null) throw new BlockError(ctx.Block, $"bones.{bone}", "expected an object with \"followProportions\" and/or \"adjustable\"");
        if (s.Swing.Count > 0 && Field(s) is { } used)
            throw new BlockError(ctx.Block, used, $"{used} cannot be used with swing: the game moves swinging bones itself. Keep one");
        if (s.FollowSprings is { } other)
        {
            if (!BoneCatalog.IsFullName(other)) throw new BlockError(ctx.Block, "followSprings", $"\"{other}\" is no bone set's full name: write \"<mod id>:<set>\"");
            if (other == full) throw new BlockError(ctx.Block, "followSprings", $"\"{other}\" is this set itself: name the one whose springs it follows, or remove followSprings");
            if (s.Springs.Count == 0 && s.Female?.Springs is not { Count: > 0 })
                throw new BlockError(ctx.Block, "followSprings", "followSprings is only for bone sets with springs: add springs or remove \"followSprings\"");
        }
        if (gltf == null) return;

        foreach (var bone in s.Bones.Keys) CheckName(ctx, bone, $"bones.{bone}", gltf, s.Model);
        for (var i = 0; i < s.Springs.Count; i++) CheckName(ctx, s.Springs[i].Bone, $"springs[{i}].bone", gltf, s.Model);
        if (s.Female?.Springs is { } female)
            for (var i = 0; i < female.Count; i++) CheckName(ctx, female[i].Bone, $"female.springs[{i}].bone", gltf, s.Model);
        CheckStrandBones(ctx, s.Springs, "springs", s.Strands, "strands", gltf);
        if (s.Female is { } body)
            CheckStrandBones(ctx, body.Springs ?? s.Springs, body.Springs is null ? "springs" : "female.springs",
                body.Strands ?? s.Strands, body.Strands is null ? "strands" : "female.strands", gltf);
    }

    private static void CheckSprings(BlockContext ctx, IReadOnlyList<SpringBlock> springs, string list)
    {
        var seen = new Dictionary<string, string>(StringComparer.Ordinal);
        for (var i = 0; i < springs.Count; i++)
        {
            var at = $"{list}[{i}]";
            var s = springs[i] ?? throw new BlockError(ctx.Block, at, "expected a spring object");
            if (string.IsNullOrEmpty(s.Bone)) throw new BlockError(ctx.Block, $"{at}.bone", "missing: name the bone it moves");
            if (!seen.TryAdd(s.Bone, at)) throw new BlockError(ctx.Block, $"{at}.bone", $"\"{s.Bone}\" has a spring already ({seen[s.Bone]}): a bone takes one");
            var values = Values(s);
            var n = 0;
            foreach (var spec in Settings)
                for (var k = 0; k < spec.FloatCount; k++)
                {
                    var v = values[n++];
                    if (v >= spec.Min && v <= spec.Max) continue;
                    var of = spec.FloatCount == 1 ? spec.Name : spec.Name == "inertia" ? $"inertia.{Inertia[k]}" : $"{spec.Name}[{k}]";
                    throw new BlockError(ctx.Block, $"{at}.{of}", $"{Shown(v)} is outside [{Shown(spec.Min)}, {Shown(spec.Max)}]");
                }
            if (s.Wind > 0 && s.Drag == 0) throw new BlockError(ctx.Block, $"{at}.wind", "wind takes hold through drag: give drag a number above 0");
        }
    }

    // a float's own digits: 0.3f is 0.3 to who wrote it
    private static string Shown(double v) => v == (float)v ? ((float)v).ToString("G", CultureInfo.InvariantCulture) : v.ToString("G", CultureInfo.InvariantCulture);

    private static void CheckName(BlockContext ctx, string bone, string field, BoneGltf gltf, string file)
    {
        for (var n = 0; n < gltf.Names.Length; n++)
            if (gltf.Names[n] == bone && gltf.IsOwn(n)) return;
        if (BoneGltf.PlayerJoint(bone) != null) throw new BlockError(ctx.Block, field, $"\"{bone}\" is a bone of the player's: only bones of your own take this");
        var near = BoneStrands.NearestBones(bone, gltf, includePlayer: false);
        throw new BlockError(ctx.Block, field, $"\"{bone}\" is no bone of the set's own in {file}" +
            (near.Count > 0 ? $" (nearest: {string.Join(", ", near.Select(x => $"\"{x}\""))})" : ""));
    }

    private static void CheckStrandBones(BlockContext ctx, IReadOnlyList<SpringBlock> springs, string list, IReadOnlyList<StrandBlock> strands, string strandList, BoneGltf gltf)
    {
        for (var si = 0; si < strands.Count; si++)
        {
            var line = new HashSet<string>(StringComparer.Ordinal);
            for (var at = Array.FindIndex(gltf.Names, n => n == strands[si].TipJoint); at >= 0; at = gltf.Parents[at])
            {
                if (gltf.IsOwn(at)) line.Add(gltf.Names[at]);
                if (gltf.Names[at] == strands[si].RootJoint) break;
            }
            for (var i = 0; i < springs.Count; i++)
                if (line.Contains(springs[i].Bone))
                    throw new BlockError(ctx.Block, $"{list}[{i}].bone", $"\"{springs[i].Bone}\" is a bone of the strand \"{strands[si].RootJoint}\" to \"{strands[si].TipJoint}\" ({strandList}[{si}]): " +
                        "a bone takes a spring or a strand");
        }
    }

    /// <summary>The flags of a bone: the set's, and what <c>bones</c> says of it.</summary>
    internal static byte Flags(BoneSetBlock s, string bone)
    {
        var rule = s.Bones.GetValueOrDefault(bone);
        return (byte)((rule?.FollowProportions ?? s.FollowProportions ? Follows : 0) | (rule?.Adjustable ?? s.Adjustable ? CanAdjust : 0));
    }

    /// <summary>What the catalogue says of a declared set; null for one without the fields.</summary>
    internal static BoneRigEntry? Entry(BoneSetBlock s, IReadOnlyList<string> bones)
    {
        if (!Used(s)) return null;
        IReadOnlyList<SpringInfo> springs = [.. s.Springs.Select(Info)];
        return Entry(bones, [.. bones.Select(b => Flags(s, b))], springs, s.Female?.Springs is { } own ? [.. own.Select(Info)] : springs);
    }

    /// <summary>The same from the cooked file, for a set no block declares.</summary>
    internal static BoneRigEntry? Entry(CookedBoneSet set)
    {
        if (!set.HasRig) return null;
        IReadOnlyList<SpringInfo> Of(CookedStrandBody body) => [.. body.Springs.Select(s => Info(set.Bones[s.Joint - BodyBoneNames.Joints], s))];
        return Entry(set.Bones, set.BoneFlags, Of(set.Body(false)), Of(set.Body(true)));
    }

    private static BoneRigEntry Entry(IReadOnlyList<string> bones, IReadOnlyList<byte> flags, IReadOnlyList<SpringInfo> springs, IReadOnlyList<SpringInfo> female) =>
        new([.. bones.Where((_, i) => (flags[i] & Follows) != 0)], [.. bones.Where((_, i) => (flags[i] & CanAdjust) != 0)], springs, female);

    private static SpringInfo Info(SpringBlock s) => new()
    {
        Bone = s.Bone, Stiffness = s.Stiffness, Damping = s.Damping, Inertia = s.Inertia, GravityScale = s.GravityScale, Wind = s.Wind, Drag = s.Drag, Tilt = s.Tilt, MaxTilt = s.MaxTilt,
        Squash = s.Squash, MaxSquash = s.MaxSquash, MinOffset = s.MinOffset, MaxOffset = s.MaxOffset, ScaleWithBoneSize = s.ScaleWithBoneSize,
    };

    // The file's x is the game's: turned round, the lowest and the highest change places again.
    private static SpringInfo Info(string bone, CookedSpring s)
    {
        // the number the author wrote, not the float's nearest double: 0.85, not 0.8500000238
        var v = s.Settings.Select(f => double.Parse(f.ToString("G", CultureInfo.InvariantCulture), CultureInfo.InvariantCulture)).ToArray();
        return new()
        {
            Bone = bone, Stiffness = v[0], Damping = v[1], Inertia = new(v[2], v[3], v[4]), GravityScale = v[5], Wind = v[6], Drag = v[7], Tilt = v[8], MaxTilt = v[9], Squash = v[10], MaxSquash = v[11],
            MinOffset = new(0f - s.Settings[15], s.Settings[13], s.Settings[14]), MaxOffset = new(0f - s.Settings[12], s.Settings[16], s.Settings[17]), ScaleWithBoneSize = s.ScaleWithBoneSize,
        };
    }

    // ---- the KRG1 writer (matches tools/modelcook/cook/rig.py byte for byte) ----

    /// <summary>A set's rig as the file has it. Springs: per body, each with its joint and the turn from its anchor's axes at the bind pose to the
    /// character's upright ones. FemaleRest: for a set without strands with a female body. FollowSprings: the full name of the set it follows.</summary>
    internal sealed record Krg1Input(
        IReadOnlyList<byte> Flags,
        IReadOnlyList<IReadOnlyList<(ushort Joint, SpringBlock Spring, (double X, double Y, double Z, double W) Frame)>> Springs,
        IReadOnlyList<((double X, double Y, double Z) Pos, (double X, double Y, double Z, double W) Rot)>? FemaleRest = null,
        string? FollowSprings = null);

    /// <summary>The block. bindPose: null beside a <c>KST1</c>, whose bind pose, rests and routes are the set's.</summary>
    internal static byte[] EncodeKrg1(
        Krg1Input rig,
        IReadOnlyList<((double X, double Y, double Z) Pos, (double X, double Y, double Z, double W) Rot)>? bindPose,
        IReadOnlyList<(Guid Source, Guid Companion)> routes)
    {
        if (rig.Springs.Count is < 1 or > 2) throw new InvalidOperationException($"KRG1 body count {rig.Springs.Count} must be 1 or 2");
        if (bindPose is null && routes.Count > 0) throw new InvalidOperationException("KRG1: the routes of a set with strands are in its KST1");
        if (bindPose is not null && rig.FemaleRest is not null != (rig.Springs.Count == 2)) throw new InvalidOperationException("KRG1: a female body has a rest of its own");
        if (routes.Count > MaxRoutes) throw new InvalidOperationException($"KRG1 route count {routes.Count} exceeds {MaxRoutes}");

        using var payload = new MemoryStream();
        BoneStrands.WriteU16(payload, (ushort)rig.Springs.Count);
        BoneStrands.WriteU16(payload, 0);
        BoneStrands.WriteU32(payload, (bindPose is null ? 0u : HasRests) | (rig.FollowSprings is null ? 0u : FollowsSprings));
        BoneStrands.WriteU32(payload, (uint)routes.Count);
        BoneStrands.WriteU32(payload, 0);
        for (var i = 0; i < (rig.Flags.Count + 3) / 4 * 4; i++) payload.WriteByte(i < rig.Flags.Count ? rig.Flags[i] : (byte)0);
        if (bindPose is not null)
        {
            BoneStrands.WritePose(payload, bindPose);
            if (rig.FemaleRest is not null) BoneStrands.WritePose(payload, rig.FemaleRest);
        }
        foreach (var body in rig.Springs)
        {
            BoneStrands.WriteU16(payload, (ushort)body.Count);
            BoneStrands.WriteU16(payload, 0);
            foreach (var (joint, spring, frame) in body.OrderBy(s => s.Joint))
            {
                BoneStrands.WriteU16(payload, joint);
                BoneStrands.WriteU16(payload, (ushort)SettingsFloats);
                BoneStrands.WriteU32(payload, spring.ScaleWithBoneSize ? 1u : 0u);
                var v = Values(spring);
                (v[12], v[15]) = (-v[15], -v[12]);  // x mirrored into the game's space: the lowest and the highest change places
                foreach (var x in (double[])[.. v, frame.X, frame.Y, frame.Z, frame.W]) BoneStrands.WriteF32(payload, (float)BoneStrands.Canon(x));
            }
        }
        BoneStrands.WriteRoutes(payload, routes);
        if (rig.FollowSprings is { } other)
        {
            var name = Encoding.UTF8.GetBytes(other);
            BoneStrands.WriteU16(payload, (ushort)name.Length);
            payload.Write(name);
            while (payload.Length % 4 != 0) payload.WriteByte(0);
        }

        using var block = new MemoryStream();
        block.Write("KRG1"u8);
        BoneStrands.WriteU16(block, Format);
        BoneStrands.WriteU16(block, SpringSolver);
        BoneStrands.WriteU32(block, (uint)payload.Length);
        payload.WriteTo(block);
        return block.ToArray();
    }
}
