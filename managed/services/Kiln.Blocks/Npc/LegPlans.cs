// SPDX-License-Identifier: MIT
using System.Collections.ObjectModel;
using System.Diagnostics.CodeAnalysis;
using System.Numerics;
using System.Runtime.InteropServices;

namespace Kiln;

/// <summary>A bend about an axis that turns with the joint above. Since 0.2.0-dev.33.43 (mod API 0.2.83).</summary>
[Experimental("KILNX039")]
public sealed record LegHingeBlock
{
    /// <summary>Right-hand rotation axis as it lies in the standing rig. It turns along with the joint above. Required when the two links at rest are straight.</summary>
    public Vector3? Axis { get; init; }
    /// <summary>Required lower bend limit in degrees relative to the standing rig.</summary>
    public double? MinDegrees { get; init; }
    /// <summary>Required upper bend limit in degrees relative to the standing rig.</summary>
    public double? MaxDegrees { get; init; }
    /// <summary>Signed contribution to the fold, from -10 to 10. Defaults to one in the direction of the resting bend.</summary>
    public double? FoldWeight { get; init; }
}

/// <summary>One chain in <see cref="FeetBlock.Plans"/>. Since 0.2.0-dev.33.43 (mod API 0.2.83).</summary>
[Experimental("KILNX039")]
public sealed record LegPlanBlock
{
    /// <summary>Every interior joint, keyed by its exact name. The top is a ball joint.</summary>
    public IReadOnlyDictionary<string, LegHingeBlock>? Hinges { get; init; }
    /// <summary>Index in the leg of the joint reached by the fold. Defaults to the end joint.</summary>
    public int? AnkleIndex { get; init; }
    /// <summary>Standing height of the end joint in rig metres. Defaults to its rest Y.</summary>
    public double? RestFootHeightMetres { get; init; }
    /// <summary>Minimum base to ankle distance in rig metres. Defaults to the shortest possible chord.</summary>
    public double? MinReachMetres { get; init; }
    /// <summary>Maximum base to ankle distance in rig metres. Defaults to the sum of link lengths.</summary>
    public double? MaxReachMetres { get; init; }
    /// <summary>Clearance over a mid-swing obstacle in metres.</summary>
    public double SwingHeightMetres { get; init; } = 0.06;
    // Leave these null to keep the walking header's per-leg defaults.
    /// <summary>Cap on the extra lift over an obstacle in metres.</summary>
    public double? MaxLiftMetres { get; init; }
    /// <summary>Animated height above standing in metres at which the foot leaves stance.</summary>
    public double? LiftThresholdMetres { get; init; }
    /// <summary>Animated height above standing in metres at which the foot returns to stance. At most LiftThresholdMetres.</summary>
    public double? LandThresholdMetres { get; init; }
    /// <summary>Landing height adjustment rate in inverse seconds. Higher values follow the ground faster.</summary>
    public double? TargetSmoothingPerSecond { get; init; }
    /// <summary>Fraction of swing after which the landing target stops moving, from zero to one.</summary>
    public double? LockPhase { get; init; }
    /// <summary>Speed limit on the coupled hinge fold in degrees per second.</summary>
    public double? MaxFoldDegreesPerSecond { get; init; }
    /// <summary>Speed limit on the foot orientation correction in degrees per second.</summary>
    public double? MaxFootDegreesPerSecond { get; init; }
    /// <summary>Vertical error ignored on level ground in metres.</summary>
    public double? LevelDeadZoneMetres { get; init; }
    /// <summary>Maximum upward target shift from the clip in metres.</summary>
    public double? MaxStepUpMetres { get; init; }
    /// <summary>Maximum downward target shift from the clip in metres.</summary>
    public double? MaxStepDownMetres { get; init; }
    /// <summary>Height of the ground ray start above its reference point in metres.</summary>
    public double? RayStartAboveMetres { get; init; }
    /// <summary>Total downward ray length from its start in metres.</summary>
    public double? RayMaxDownMetres { get; init; }
    /// <summary>Horizontal hold on uneven ground in stance, zero for free and one for fully anchored.</summary>
    public double? PlantLock { get; init; }
    /// <summary>Maximum horizontal pull from the clip position in stance in metres.</summary>
    public double? MaxPlantPullMetres { get; init; }
    /// <summary>Filter rate in inverse seconds for the foot's vertical offset from the clip.</summary>
    public double? FootSmoothingPerSecond { get; init; }
    /// <summary>Refresh rate in inverse seconds for ground height and normal under a standing foot.</summary>
    public double? StanceGroundRatePerSecond { get; init; }
    /// <summary>Largest accepted height difference in metres between a ground hit and the body origin, up or down.</summary>
    public double? MaxGroundDeltaMetres { get; init; }
    /// <summary>Blend from linear to smoothstep interpolation of the vertical swing arc.</summary>
    public double? SwingArcSmooth { get; init; }
    /// <summary>Share of clip lift trimmed over a crest while preserving swing clearance.</summary>
    public double? CrestLiftTaper { get; init; }
    /// <summary>Fraction of swing used to release the planted horizontal offset after lift-off.</summary>
    public double? StanceReleasePhase { get; init; }
    /// <summary>Fraction at each end of swing for leaving and taking the ground slope.</summary>
    public double? FootAlignPhase { get; init; }
    /// <summary>Strength of alignment to the ground normal. Zero keeps the clip.</summary>
    public double? FootSlopeWeight { get; init; }
    /// <summary>Cap on extra fold speed in the direction of the clip's motion, as a share of its joint speed.</summary>
    public double? ClipFoldSpeedShare { get; init; }
    /// <summary>Speed in degrees per second below which the clip's share cannot slow the fold further.</summary>
    public double? MinFoldDegreesPerSecond { get; init; }
    /// <summary>Limit in degrees on the fold added to the clip pose.</summary>
    public double? MaxFoldDeltaDegrees { get; init; }

    /// <summary>Initial time to landing in seconds.</summary>
    public double PlanAheadSeconds { get; init; } = 0.45;
    /// <summary>Maximum hip or shoulder aim change from the mixed clip in degrees.</summary>
    public double MaxHipSwingDegrees { get; init; } = 40;
    /// <summary>Speed limit on the hip or shoulder aim correction in degrees per second.</summary>
    public double MaxAimDegreesPerSecond { get; init; } = 260;
    /// <summary>Maximum slope correction in pitch, in degrees.</summary>
    public double MaxFootPitchDegrees { get; init; } = 24;
    /// <summary>Maximum slope correction in roll, in degrees.</summary>
    public double MaxFootRollDegrees { get; init; } = 14;
    /// <summary>Share of the second hinge's fold when standing, from zero to one.</summary>
    public double StanceDistalFoldScale { get; init; } = 0.85;
    /// <summary>Seconds to take over from the game.</summary>
    public double BlendInSeconds { get; init; } = 0.22; // kiln-game-value: not a game value: Kiln planner fade default in seconds.
    /// <summary>Seconds to return to the game.</summary>
    public double BlendOutSeconds { get; init; } = 0.14; // kiln-game-value: not a game value: Kiln planner fade default in seconds.
    /// <summary>Longitudinal group, zero through three. Defaults to front or rear according to rest Z.</summary>
    public int? PairGroup { get; init; }
    /// <summary>Left (zero) or right (one). Defaults to the sign of rest X.</summary>
    public int? Side { get; init; }
    /// <summary>Use the planner's sprawling gait for a leg that reaches sideways.</summary>
    public bool Sprawling { get; init; }
}

/// <summary>How the client placed a leg in the last completed step. Since 0.2.0-dev.33.43 (mod API 0.2.83).</summary>
[Experimental("KILNX039")]
public enum FootPlanState
{
    /// <summary>No landing is known for this leg: the game's own pose shows, Kiln is easing back to it, or this foot has
    /// lost its ground while the others go on.</summary>
    Fallback,
    /// <summary>The foot stands on the ground.</summary>
    Stance,
    /// <summary>The foot is in the air, on its way to the next landing.</summary>
    Swing,
}

/// <summary>A fresh per-leg observation. Since 0.2.0-dev.33.43 (mod API 0.2.83).</summary>
[Experimental("KILNX039")]
public readonly struct FootLanding
{
    internal FootLanding(FootPlanState state, WorldPosition? point, Vector3? normal, float blendWeight,
        float swingPhase, LegPlanBlock? settings)
        => (State, Point, Normal, BlendWeight, SwingPhase, Settings) = (state, point, normal, blendWeight, swingPhase, settings);
    /// <summary>Whether the foot stands, swings or follows the game's own pose.</summary>
    public FootPlanState State { get; }
    /// <summary>World metres. Null while falling back, including a fade to the game.</summary>
    public WorldPosition? Point { get; }
    /// <summary>World Y of the planned surface in metres.</summary>
    public double? Height => Point?.Y;
    /// <summary>World unit surface normal.</summary>
    public Vector3? Normal { get; }
    /// <summary>Share of the planner in the host fade, zero to one. Falls to zero during release.
    /// Independent of graph strength and the walker's internal correction.</summary>
    public float BlendWeight { get; }
    /// <summary>Progress from lift-off (0) to landing (1). Zero during stance and fallback.</summary>
    public float SwingPhase { get; }
    /// <summary>Settings while the client tracks this leg. Rig defaults are resolved and omitted walker overrides remain null.</summary>
    public LegPlanBlock? Settings { get; }
}

public static partial class CreatureFeet
{
    /// <summary>Plan for a zero-based leg in <see cref="FeetBlock.Legs"/> at the last client Post. An absent or stale
    /// plan reads Fallback with no point. Since 0.2.0-dev.33.43 (mod API 0.2.83).</summary>
    [Experimental("KILNX039"), ClientOnly, AnyThread, RequiresCapability("creatures.leg_solver")]
    public static FootLanding Landing(EntityId creature, int leg) => LegPlans.Landing(creature, leg);

    /// <summary>Reads one client Post snapshot in leg order. Reuse an eight-entry buffer. Returns the number
    /// of legs or zero without an evaluated pose, on a server or if the destination is too short.
    /// Unused entries are cleared. Since 0.2.0-dev.33.43 (mod API 0.2.83).</summary>
    [Experimental("KILNX039"), ClientOnly, AnyThread, RequiresCapability("creatures.leg_solver")]
    public static int Landings(EntityId creature, Span<FootLanding> destination) => LegPlans.Read(creature, destination);
}

internal static unsafe class LegPlans
{
    [StructLayout(LayoutKind.Sequential)]
    internal struct LegRow
    {
        internal uint Count, Ankle, Group, Side, Sprawling;
        internal float Rest, Minimum, Maximum, Hip, Clearance, Ahead, Rate, Enter, Leave, Pitch, Roll, Distal;
        internal float MaxLiftMetres, LiftThresholdMetres, LandThresholdMetres;
        internal float TargetSmoothingPerSecond, LockPhase, MaxFoldDegreesPerSecond, MaxFootDegreesPerSecond;
        internal float LevelDeadZoneMetres, MaxStepUpMetres, MaxStepDownMetres;
        internal float RayStartAboveMetres, RayMaxDownMetres, PlantLock, MaxPlantPullMetres;
        internal float FootSmoothingPerSecond, StanceGroundRatePerSecond, MaxGroundDeltaMetres;
        internal float SwingArcSmooth, CrestLiftTaper, StanceReleasePhase, FootAlignPhase, FootSlopeWeight;
        internal float ClipFoldSpeedShare, MinFoldDegreesPerSecond, MaxFoldDeltaDegrees;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Link
    {
        internal int Index;
        internal Vector3 Axis;
        internal float Min, Max, Fold;
    }

    internal sealed record Setup(uint Solver, uint Strength, LegRow[] Rows, Link[] Links, Quaternion[] Rest, uint[] Off,
        LegPlanBlock[] Settings);

    private static uint ResolveStrength(string name, string mod)
    {
        // Match graphgen.float_input. A simple user name belongs to the animation's mod, including cross-mod references.
        if (string.IsNullOrWhiteSpace(name)) throw new ArgumentException("expected a graph number name");
        bool engine = name is "moveDirection" or "hitDirection" or "leanYaw" or "leanPitch" or "lookYaw" or "lookPitch"
            or "targetLookYaw" or "targetLookPitch" or "headYaw" or "headPitch" or "groundSpeed";
        string scope = string.IsNullOrWhiteSpace(mod) ? "mod" : mod;
        return ActorAnimations.GraphInputId(engine || name.Contains(':') || name.StartsWith("0x", StringComparison.Ordinal) ? name : $"{scope}:{name}");
    }

    internal static void Check(BlockContext ctx, FeetBlock feet, string path)
    {
        if (feet.Mode is null or "game") return;
        if (feet.Mode != "planned") throw new BlockError(ctx.Block, $"{path}.mode", "expected game or planned");
        if (feet.Legs is not { Count: >= 1 and <= 8 })
            throw new BlockError(ctx.Block, $"{path}.legs", "planned feet need 1 to 8 legs");
        if (feet.Off is { Count: > 96 }) throw new BlockError(ctx.Block, $"{path}.off", "at most 96 off states");
        if (feet.Off != null)
            for (int i = 0; i < feet.Off.Count; ++i)
                if (string.IsNullOrWhiteSpace(feet.Off[i]))
                    throw new BlockError(ctx.Block, $"{path}.off[{i}]", "expected a state name");
        if (feet.Strength is { } strengthName)
            try { _ = ResolveStrength(strengthName, ctx.Mod.Id); }
            catch (ArgumentException e) { throw new BlockError(ctx.Block, $"{path}.strength", e.Message); }
        var used = new HashSet<string>(StringComparer.Ordinal);
        var ends = new HashSet<string>(StringComparer.Ordinal);
        for (int i = 0; i < feet.Legs.Count; ++i)
        {
            var leg = feet.Legs[i];
            if (leg is not { Count: >= 2 and <= 16 })
                throw new BlockError(ctx.Block, $"{path}.legs[{i}]", "a chain needs 2 to 16 private joints");
            foreach (var joint in leg)
                if (string.IsNullOrWhiteSpace(joint) || !used.Add(joint))
                    throw new BlockError(ctx.Block, $"{path}.legs[{i}]", $"'{joint}' must name one private joint of this leg");
            ends.Add(leg[^1]);
        }
        if (feet.Plans != null)
            foreach (var (name, plan) in feet.Plans)
                if (!ends.Contains(name) || plan == null)
                    throw new BlockError(ctx.Block, $"{path}.plans[{name}]", "give a plan keyed by the last joint of a leg");
        for (int i = 0; i < feet.Legs.Count; ++i)
        {
            var leg = feet.Legs[i];
            var end = leg[^1];
            string field = $"{path}.plans[{end}]";
            var p = feet.Plans?.GetValueOrDefault(end) ?? new LegPlanBlock();
            void Range(string key, double value, double min, double max)
            {
                if (!(value >= min && value <= max))
                    throw new BlockError(ctx.Block, $"{field}.{key}",
                        FormattableString.Invariant($"expected a finite value from {min} to {max}"));
            }
            void Optional(string key, double? value, double min, double max)
            {
                if (value is { } number) Range(key, number, min, max);
            }
            void PhaseWindow(string key, double? value)
            {
                if (value is { } number && !((float)number > 0 && number <= 0.5))
                    throw new BlockError(ctx.Block, $"{field}.{key}", "expected a positive fraction of swing up to 0.5");
            }
            Range("ankleIndex", p.AnkleIndex ?? leg.Count - 1, 1, leg.Count - 1);
            Range("pairGroup", p.PairGroup ?? 0, 0, 3);
            Range("side", p.Side ?? 0, 0, 1);
            Range("restFootHeightMetres", p.RestFootHeightMetres ?? 0, -100, 100);
            Range("minReachMetres", p.MinReachMetres ?? 0, 0, 100);
            Range("maxReachMetres", p.MaxReachMetres ?? 100, Math.Max(0.000001, p.MinReachMetres ?? 0), 100);
            Range("swingHeightMetres", p.SwingHeightMetres, 0, 2);
            Range("planAheadSeconds", p.PlanAheadSeconds, 0.15, 1);
            Range("maxHipSwingDegrees", p.MaxHipSwingDegrees, 0, 180);
            Range("maxAimDegreesPerSecond", p.MaxAimDegreesPerSecond, 0.001, 3600);
            Range("maxFootPitchDegrees", p.MaxFootPitchDegrees, 0, 90);
            Range("maxFootRollDegrees", p.MaxFootRollDegrees, 0, 90);
            Range("stanceDistalFoldScale", p.StanceDistalFoldScale, 0, 1);
            Range("blendInSeconds", p.BlendInSeconds, 0.04, 5);
            Range("blendOutSeconds", p.BlendOutSeconds, 0.04, 5);
            Optional("maxLiftMetres", p.MaxLiftMetres, 0, 15);
            Optional("liftThresholdMetres", p.LiftThresholdMetres, 0, 15);
            Optional("landThresholdMetres", p.LandThresholdMetres, 0, 15);
            Optional("targetSmoothingPerSecond", p.TargetSmoothingPerSecond, 0.001, 1000);
            Optional("lockPhase", p.LockPhase, 0, 1);
            Optional("maxFoldDegreesPerSecond", p.MaxFoldDegreesPerSecond, 0.001, 3600);
            Optional("maxFootDegreesPerSecond", p.MaxFootDegreesPerSecond, 0.001, 3600);
            Optional("levelDeadZoneMetres", p.LevelDeadZoneMetres, 0, 2);
            Optional("maxStepUpMetres", p.MaxStepUpMetres, 0, 15);
            Optional("maxStepDownMetres", p.MaxStepDownMetres, 0, 15);
            Optional("rayStartAboveMetres", p.RayStartAboveMetres, 0, 30);
            Optional("rayMaxDownMetres", p.RayMaxDownMetres, 0.001, 60);
            Optional("plantLock", p.PlantLock, 0, 1);
            Optional("maxPlantPullMetres", p.MaxPlantPullMetres, 0, 15);
            Optional("footSmoothingPerSecond", p.FootSmoothingPerSecond, 0.001, 1000);
            Optional("stanceGroundRatePerSecond", p.StanceGroundRatePerSecond, 0.001, 1000);
            Optional("maxGroundDeltaMetres", p.MaxGroundDeltaMetres, 0, 30);
            Optional("swingArcSmooth", p.SwingArcSmooth, 0, 1);
            Optional("crestLiftTaper", p.CrestLiftTaper, 0, 0.8);
            PhaseWindow("stanceReleasePhase", p.StanceReleasePhase);
            PhaseWindow("footAlignPhase", p.FootAlignPhase);
            Optional("footSlopeWeight", p.FootSlopeWeight, 0, 1);
            Optional("clipFoldSpeedShare", p.ClipFoldSpeedShare, 0, 1);
            Optional("minFoldDegreesPerSecond", p.MinFoldDegreesPerSecond, 0, 3600);
            Optional("maxFoldDeltaDegrees", p.MaxFoldDeltaDegrees, 0, 180);
            if (p.LandThresholdMetres > p.LiftThresholdMetres)
                throw new BlockError(ctx.Block, $"{field}.landThresholdMetres", "must not exceed liftThresholdMetres");
            // Only the client table knows the header defaults. Compare a single override at native precision.
            if (p.LandThresholdMetres.HasValue != p.LiftThresholdMetres.HasValue)
            {
                var table = Native;
                if (table != null)
                {
                    if (p.LiftThresholdMetres is { } lift && (float)lift < table->DefaultLand)
                        throw new BlockError(ctx.Block, $"{field}.liftThresholdMetres",
                            FormattableString.Invariant($"must be at least the default landThresholdMetres ({table->DefaultLand} m)"));
                    if (p.LandThresholdMetres is { } land && (float)land > table->DefaultLift)
                        throw new BlockError(ctx.Block, $"{field}.landThresholdMetres",
                            FormattableString.Invariant($"must not exceed the default liftThresholdMetres ({table->DefaultLift} m)"));
                }
            }
            if (p.Hinges != null)
                foreach (var name in p.Hinges.Keys)
                    if (!leg.Skip(1).Take(leg.Count - 2).Contains(name, StringComparer.Ordinal))
                        throw new BlockError(ctx.Block, $"{field}.hinges[{name}]", "use an interior joint of this leg");
            for (int k = 1; k < leg.Count - 1; ++k)
            {
                string hinge = $"hinges[{leg[k]}]";
                var h = p.Hinges?.GetValueOrDefault(leg[k]) ??
                    throw new BlockError(ctx.Block, $"{field}.{hinge}", "give the joint's minDegrees and maxDegrees relative to rest");
                if (h.Axis is { } axis && !(axis.LengthSquared() is > 1e-12f and <= 1e12f))
                    throw new BlockError(ctx.Block, $"{field}.{hinge}.axis", "expected a finite, nonzero rig axis");
                Range($"{hinge}.minDegrees", h.MinDegrees ?? double.NaN, -360, 360);
                Range($"{hinge}.maxDegrees", h.MaxDegrees ?? double.NaN, h.MinDegrees!.Value, 360);
                Range($"{hinge}.foldWeight", h.FoldWeight ?? 0, -10, 10);
            }
        }
    }

    internal static Setup Prepare(BlockContext ctx, FeetBlock feet, NpcCompiler.Graph graph, string mod)
    {
        Check(ctx, feet, "animation.feet");
        BlockError Error(string field, string why) => new(ctx.Block, $"animation.feet.{field}", $"assets/cooked/{graph.Name}.graph.json, {why}");
        if (graph.Feet is not { } solved || solved.Solver == 0 || solved.Count != feet.Legs.Count)
            throw Error("legs", "the cooked solver and number of legs must match this block");
        if (graph.Joints is not { Count: >= 3 and <= 256 } names || graph.JointRest is not { } rest ||
            rest.Count != names.Count || graph.JointCount != names.Count)
            throw Error("legs", "expected matching joints, jointCount and jointRest for a rig of 3 to 256 joints");
        var indices = new Dictionary<string, int>(StringComparer.Ordinal);
        for (int i = 0; i < names.Count; ++i)
            if (!indices.TryAdd(names[i], i)) throw Error("legs", $"duplicate joint {names[i]}");
        // Check rejects author-supplied NaN. Only an omitted override reaches the bridge as NaN.
        static float Override(double? value) => (float?)value ?? float.NaN;
        var rows = new LegRow[solved.Count];
        var settings = new LegPlanBlock[rows.Length];
        var links = new List<Link>();
        for (int i = 0; i < rows.Length; ++i)
        {
            var leg = feet.Legs[i];
            string end = leg[^1], field = $"plans[{end}]";
            var p = feet.Plans?.GetValueOrDefault(end) ?? new LegPlanBlock();
            int ankle = p.AnkleIndex ?? leg.Count - 1;
            var joints = leg.Select(j => indices.TryGetValue(j, out int index) && index > 0 ? index :
                throw Error($"legs[{i}]", $"leg {end} needs a non-root joint named {j}")).ToArray();
            var hinges = new Dictionary<string, LegHingeBlock>(StringComparer.Ordinal);
            Vector3 At(int k) => rest[joints[k]].Pos;
            double total = 0, longest = 0;
            for (int k = 0; k < leg.Count; ++k)
            {
                var link = new Link { Index = joints[k] };
                if (k > 0)
                {
                    var length = Vector3.Distance(At(k - 1), At(k));
                    if (!(length is >= 0.000001f and <= 100))
                        throw Error($"legs[{i}]", $"leg {end} needs a finite, nonzero link to {leg[k]}");
                    if (k <= ankle) { total += length; longest = Math.Max(longest, length); }
                }
                if (k > 0 && k < leg.Count - 1)
                {
                    string key = $"{field}.hinges[{leg[k]}]";
                    var h = p.Hinges![leg[k]];
                    var a = At(k) - At(k - 1);
                    var b = At(k + 1) - At(k);
                    var axis = h.Axis ?? Vector3.Cross(Vector3.Normalize(a), Vector3.Normalize(b));
                    if (!(axis.LengthSquared() > 1e-12f)) throw Error($"{key}.axis", "a straight rest leg needs an explicit bend axis");
                    axis = Vector3.Normalize(axis);
                    a -= axis * Vector3.Dot(a, axis);
                    b -= axis * Vector3.Dot(b, axis);
                    if (!(a.LengthSquared() > 1e-12f && b.LengthSquared() > 1e-12f))
                        throw Error($"{key}.axis", "the axis must leave both links visible in its plane");
                    double bend = Math.Atan2(Vector3.Dot(axis, Vector3.Cross(a, b)), Vector3.Dot(a, b)) * (180 / Math.PI);
                    double minimum = bend + h.MinDegrees!.Value, maximum = bend + h.MaxDegrees!.Value;
                    if (minimum < -180 || maximum > 180)
                        throw Error($"{key}.{(minimum < -180 ? "minDegrees" : "maxDegrees")}",
                            FormattableString.Invariant($"rest bend {bend:F3} plus the limit must be within -180 to 180 degrees"));
                    double fold = h.FoldWeight ?? (Math.Abs(bend) > 0.001 ? Math.Sign(bend) : Math.Abs(minimum) > Math.Abs(maximum) ? -1 : 1);
                    hinges.Add(leg[k], h with { Axis = axis, FoldWeight = fold });
                    link.Axis = axis;
                    link.Min = (float)minimum;
                    link.Max = (float)maximum;
                    link.Fold = (float)fold;
                }
                links.Add(link);
            }
            var foot = At(leg.Count - 1);
            double min = p.MinReachMetres ?? Math.Max(0, 2 * longest - total);
            double max = p.MaxReachMetres ?? total;
            if (min > max || max > 100 || min > total + 0.001 || max < 2 * longest - total - 0.001)
            {
                string reachField = min > total + 0.001 || (min > max && p.MinReachMetres.HasValue && !p.MaxReachMetres.HasValue)
                    ? "minReachMetres" : "maxReachMetres";
                throw Error($"{field}.{reachField}", "minReachMetres and maxReachMetres must overlap the rig's possible reach");
            }
            double height = p.RestFootHeightMetres ?? foot.Y;
            if (!(Math.Abs(height) <= 100)) throw Error($"{field}.restFootHeightMetres", "expected -100 to 100 metres");
            int group = p.PairGroup ?? (foot.Z < 0 ? 1 : 0), side = p.Side ?? (foot.X > 0 ? 1 : 0);
            settings[i] = p with { Hinges = new ReadOnlyDictionary<string, LegHingeBlock>(hinges), AnkleIndex = ankle,
                MinReachMetres = min, MaxReachMetres = max, RestFootHeightMetres = height, PairGroup = group, Side = side };
            rows[i] = new LegRow
            {
                Count = (uint)leg.Count, Ankle = (uint)ankle, Group = (uint)group, Side = (uint)side, Sprawling = p.Sprawling ? 1u : 0,
                Rest = (float)height, Minimum = (float)min, Maximum = (float)max, Hip = (float)p.MaxHipSwingDegrees,
                Clearance = (float)p.SwingHeightMetres, Ahead = (float)p.PlanAheadSeconds, Rate = (float)p.MaxAimDegreesPerSecond,
                Enter = (float)p.BlendInSeconds, Leave = (float)p.BlendOutSeconds, Pitch = (float)p.MaxFootPitchDegrees,
                Roll = (float)p.MaxFootRollDegrees, Distal = (float)p.StanceDistalFoldScale,
                MaxLiftMetres = Override(p.MaxLiftMetres),
                LiftThresholdMetres = Override(p.LiftThresholdMetres),
                LandThresholdMetres = Override(p.LandThresholdMetres),
                TargetSmoothingPerSecond = Override(p.TargetSmoothingPerSecond),
                LockPhase = Override(p.LockPhase),
                MaxFoldDegreesPerSecond = Override(p.MaxFoldDegreesPerSecond),
                MaxFootDegreesPerSecond = Override(p.MaxFootDegreesPerSecond),
                LevelDeadZoneMetres = Override(p.LevelDeadZoneMetres),
                MaxStepUpMetres = Override(p.MaxStepUpMetres),
                MaxStepDownMetres = Override(p.MaxStepDownMetres),
                RayStartAboveMetres = Override(p.RayStartAboveMetres),
                RayMaxDownMetres = Override(p.RayMaxDownMetres),
                PlantLock = Override(p.PlantLock),
                MaxPlantPullMetres = Override(p.MaxPlantPullMetres),
                FootSmoothingPerSecond = Override(p.FootSmoothingPerSecond),
                StanceGroundRatePerSecond = Override(p.StanceGroundRatePerSecond),
                MaxGroundDeltaMetres = Override(p.MaxGroundDeltaMetres),
                SwingArcSmooth = Override(p.SwingArcSmooth),
                CrestLiftTaper = Override(p.CrestLiftTaper),
                StanceReleasePhase = Override(p.StanceReleasePhase),
                FootAlignPhase = Override(p.FootAlignPhase),
                FootSlopeWeight = Override(p.FootSlopeWeight),
                ClipFoldSpeedShare = Override(p.ClipFoldSpeedShare),
                MinFoldDegreesPerSecond = Override(p.MinFoldDegreesPerSecond),
                MaxFoldDeltaDegrees = Override(p.MaxFoldDeltaDegrees),
            };
        }
        uint strength = 0;
        if (feet.Strength is { } name)
        {
            try { strength = ResolveStrength(name, mod); }
            catch (ArgumentException e) { throw Error("strength", e.Message); }
        }
        var off = new List<uint>();
        foreach (string state in feet.Off ?? [])
        {
            if (string.IsNullOrWhiteSpace(state)) throw Error("off", "expected a state name");
            if (!graph.States.TryGetValue(state, out var value) &&
                !(string.Equals(state, "stagger", StringComparison.OrdinalIgnoreCase) && graph.States.TryGetValue("Stagger", out value)))
            {
                value = graph.States.Values.FirstOrDefault(x => string.Equals(x.Engine, state, StringComparison.OrdinalIgnoreCase));
                if (value.Engine == null) throw Error("off", $"state {state} is missing");
            }
            if (!off.Contains(value.Hash)) off.Add(value.Hash);
        }
        if (feet.LeadSeconds != 0 || feet.LeadSecondsByFoot?.Values.Any(x => x != 0) == true)
            ctx.Warn("animation.feet.leadSeconds", "Planned legs already look ahead. Kiln ignores leadSeconds and leadSecondsByFoot.");
        return new Setup(solved.Solver, strength, rows, links.ToArray(), rest.Select(j => j.Rot).ToArray(), off.ToArray(), settings);
    }

    // Optional tail of the private host table. Keep the old foot-lead prefix usable independently.
    [StructLayout(LayoutKind.Sequential)]
    internal struct Target
    {
        internal Guid Template;
        internal double X, Y, Z;
        internal Vector3 Normal;
        internal uint State;
        internal float BlendWeight, SwingPhase;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Table
    {
        internal uint Size, Version;
        internal delegate* unmanaged[Cdecl]<ulong, Guid*, uint, uint, LegRow*, uint, Link*, uint, Quaternion*, uint, uint*, uint, int> Set;
        internal delegate* unmanaged[Cdecl]<uint, Target*, uint, uint*, int> Get;
        internal delegate* unmanaged[Cdecl]<ulong, void> Forget;
        internal uint RowSize;
        internal float DefaultLift, DefaultLand;
    }

    private static Table* Native
    {
        get
        {
            var prefix = (FootLeadRuntime.Table*)(FootLeadRuntime.TableForTests ?? BlocksBridge.ServiceTable("kiln.internal.foot_lead", 1));
            if (prefix == null || prefix->Version != 1 || prefix->Size < sizeof(FootLeadRuntime.Table) + sizeof(nint)) return null;
            // kiln-game-value: not a game value: Kiln private table extension follows FootLeadRuntime.Table.
            var t = *(Table**)(prefix + 1);
            return t != null && t->Version == 2 && t->Size >= sizeof(Table) && t->RowSize == sizeof(LegRow) &&
                t->Set != null && t->Get != null && t->Forget != null ? t : null;
        }
    }

    private static readonly Dictionary<Guid, (ulong Owner, LegPlanBlock[] Settings)> Active = [];
    private static int _warned;

    internal static void Add(ModBlocks mod, Guid template, Setup s)
    {
        if (!NpcServerSide.IsClient() || mod.Owner == 0) return;
        var t = Native;
        if (t == null)
        {
            if (Interlocked.Exchange(ref _warned, 1) == 0)
                BlocksBridge.Log(LogLevel.Warn, "Planned legs are off. This client lacks the planned-leg table.");
            return;
        }
        fixed (LegRow* rows = s.Rows)
        fixed (Link* links = s.Links)
        fixed (Quaternion* rest = s.Rest)
        fixed (uint* off = s.Off)
        {
            int result = t->Set(mod.Owner, &template, s.Solver, s.Strength, rows, (uint)s.Rows.Length,
                links, (uint)s.Links.Length, rest, (uint)s.Rest.Length, off, (uint)s.Off.Length);
            if (result != 0)
            {
                // Native logs KILN_ERR_UNAVAILABLE (3) once; KILN_ERR_REVOKED (6) is an expected unload race.
                if (result is not (3 or 6))
                    BlocksBridge.Log(LogLevel.Warn, $"blocks: {mod.Id}: planned legs for template {template} were refused by the client ({result}).");
                return;
            }
        }
        lock (Active) Active[template] = (mod.Owner, s.Settings);
        mod.HasLegPlans = true;
    }

    internal static FootLanding Landing(EntityId creature, int leg)
    {
        if (leg is < 0 or >= 8) return default;
        FootLanding one = default;
        Read(creature, MemoryMarshal.CreateSpan(ref one, 1), leg);
        return one;
    }

    internal static int Read(EntityId creature, Span<FootLanding> destination, int index = -1)
    {
        destination.Clear();
        if (creature.IsNone || destination.IsEmpty || !NpcServerSide.IsClient()) return 0;
        var t = Native;
        Target* targets = stackalloc Target[8];
        uint count = 0;
        if (t == null || t->Get(creature.Value, targets, 8, &count) != 0 || count is 0 or > 8 || index >= (int)count) return 0;
        int first = index < 0 ? 0 : index, length = index < 0 ? (int)count : 1;
        if (length > destination.Length) return 0;
        LegPlanBlock[]? settings = null;
        lock (Active)
            if (Active.TryGetValue(targets[0].Template, out var active)) settings = active.Settings;
        for (int i = 0; i < length; ++i)
        {
            int leg = first + i;
            var target = targets[leg];
            var plan = settings != null && leg < settings.Length ? settings[leg] : null;
            bool weight = target.BlendWeight is >= 0 and <= 1;
            if (!weight || target.State is not (1 or 2) || !(target.SwingPhase is >= 0 and <= 1) || !double.IsFinite(target.X) ||
                !double.IsFinite(target.Y) || !double.IsFinite(target.Z) ||
                !(Math.Abs(target.Normal.LengthSquared() - 1) <= 0.002f))
                destination[i] = new FootLanding(FootPlanState.Fallback, null, null,
                    weight && target.State == 0 ? target.BlendWeight : 0, 0, plan);
            else
                destination[i] = new FootLanding((FootPlanState)target.State,
                    new WorldPosition(target.X, target.Y, target.Z), target.Normal, target.BlendWeight,
                    target.State == 2 ? target.SwingPhase : 0, plan);
        }
        return length;
    }

    internal static void Forget(ModBlocks mod)
    {
        if (!mod.HasLegPlans) return;
        mod.HasLegPlans = false;
        lock (Active)
            foreach (var key in Active.Where(x => x.Value.Owner == mod.Owner || x.Value.Owner == mod.DataOwner).Select(x => x.Key).ToArray())
                Active.Remove(key);
        var t = Native;
        if (t == null) return;
        if (mod.Owner != 0) t->Forget(mod.Owner);
        if (mod.DataOwner is > 0 and var owner && owner != mod.Owner) t->Forget(owner);
    }
}
