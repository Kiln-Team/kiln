// SPDX-License-Identifier: MIT
#pragma warning disable KILNX039
using System.Numerics;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Xunit;
using Lead = Kiln.FootLeadRuntime;
using Plans = Kiln.LegPlans;

namespace Kiln.BlockTests;

public sealed unsafe class LegPlanTests
{
    private static readonly LegHingeBlock Hinge = new() { Axis = -Vector3.UnitX, MinDegrees = -110, MaxDegrees = 0 };
    private static FeetBlock Feet(LegHingeBlock hinge) => new()
    {
        Mode = "planned", Legs = [["base", "knee", "tip"]], Off = ["jump"], Strength = "ease",
        Plans = new Dictionary<string, LegPlanBlock>
        {
            ["tip"] = new() { Hinges = new Dictionary<string, LegHingeBlock> { ["knee"] = hinge }, PlanAheadSeconds = 0.6 },
        },
    };
    private static readonly NpcCompiler.Graph Graph = new("moves", Guid.Empty, Guid.Empty,
        new() { ["jump"] = (11, null, null), ["Fall"] = (13, null, "Fall"), ["Stagger"] = (17, null, null) }, [], false, JointCount: 4, Feet: (23, 1),
        Joints: ["root", "base", "knee", "tip"],
        JointRest: [(Vector3.Zero, Quaternion.Identity), (new Vector3(0, 2, 0), Quaternion.Identity),
                    (Vector3.UnitY, Quaternion.Identity), (Vector3.Zero, Quaternion.Identity)]);

    [Fact]
    public void Json_and_code_resolve_to_the_same_rows_including_the_rig_defaults()
    {
        var ctx = new BlockContext(new ModBlocks("test", 7), "creature");
        var block = BlockJson.Parse<AnimationBlock>("""
            {"clips":"a.glb","feet":{"mode":"planned","legs":[["base","knee","tip"]],"off":["jump"],"strength":"ease",
             "plans":{"tip":{"planAheadSeconds":0.6,"hinges":{"knee":{"axis":[-1,0,0],"minDegrees":-110,"maxDegrees":0}}}}}}
            """);
        var json = Plans.Prepare(ctx, block.Feet!, Graph, "test");
        var code = Plans.Prepare(ctx, Feet(Hinge), Graph, "test");
        Assert.Equal(code.Rows, json.Rows);
        Assert.Equal(code.Links, json.Links);
        Assert.Equal(code.Rest, json.Rest);
        Assert.Equal(ActorAnimations.GraphInputId("test:ease"), json.Strength);
        Assert.Equal(11u, Assert.Single(json.Off));
        var row = Assert.Single(json.Rows);
        Assert.Equal(2u, row.Ankle);
        Assert.Equal(0f, row.Minimum);
        Assert.Equal(2f, row.Maximum);
        Assert.Equal(0.6f, row.Ahead);
        Assert.Equal(0.22f, row.Enter);
        Assert.Equal(0.14f, row.Leave);
        Assert.Equal(-110f, json.Links[1].Min);
        Assert.Equal(-1f, json.Links[1].Fold);
        Assert.Empty(ctx.Warnings);

        var bent = Graph with { JointRest = [.. Graph.JointRest!.Take(3), (new Vector3(0, 0, 1), Quaternion.Identity)] };
        var turn = Plans.Prepare(ctx, Feet(Hinge with { Axis = null }), bent, "test").Links[1];
        Assert.Equal(-Vector3.UnitX, turn.Axis);
        Assert.Equal(-65f, turn.Min, 3);
        Assert.Equal(45f, turn.Max, 3);
    }

    private static FeetBlock Tuned(LegPlanBlock plan) => new()
    {
        Mode = "planned", Legs = [["base", "knee"]],
        Plans = new Dictionary<string, LegPlanBlock> { ["knee"] = plan },
    };

    private static float[] Overrides(Plans.LegRow row) =>
    [
        row.MaxLiftMetres, row.LiftThresholdMetres, row.LandThresholdMetres, row.TargetSmoothingPerSecond,
        row.LockPhase, row.MaxFoldDegreesPerSecond, row.MaxFootDegreesPerSecond, row.LevelDeadZoneMetres,
        row.MaxStepUpMetres, row.MaxStepDownMetres, row.RayStartAboveMetres, row.RayMaxDownMetres, row.PlantLock,
        row.MaxPlantPullMetres, row.FootSmoothingPerSecond, row.StanceGroundRatePerSecond,
        row.MaxGroundDeltaMetres, row.SwingArcSmooth, row.CrestLiftTaper, row.StanceReleasePhase,
        row.FootAlignPhase, row.FootSlopeWeight, row.ClipFoldSpeedShare, row.MinFoldDegreesPerSecond,
        row.MaxFoldDeltaDegrees,
    ];

    [Fact]
    public void Walker_overrides_cross_the_same_rows_from_code_and_json_and_keep_omissions_distinct_from_zero()
    {
        var ctx = new BlockContext(new ModBlocks("test", 7), "creature");
        var block = BlockJson.Parse<AnimationBlock>("""
            {"clips":"a.glb","feet":{"mode":"planned","legs":[["base","knee"]],"plans":{"knee":{
                "maxLiftMetres": 0.31, "liftThresholdMetres": 0.065, "landThresholdMetres": 0.027,
                "targetSmoothingPerSecond": 14, "lockPhase": 0.8, "maxFoldDegreesPerSecond": 425,
                "maxFootDegreesPerSecond": 390, "levelDeadZoneMetres": 0.012, "maxStepUpMetres": 0.72,
                "maxStepDownMetres": 0.56, "rayStartAboveMetres": 1.8, "rayMaxDownMetres": 4.2, "plantLock": 0.4,
                "maxPlantPullMetres": 0, "footSmoothingPerSecond": 18, "stanceGroundRatePerSecond": 7,
                "maxGroundDeltaMetres": 2.4, "swingArcSmooth": 0.34, "crestLiftTaper": 0.64,
                "stanceReleasePhase": 0.12, "footAlignPhase": 0.26, "footSlopeWeight": 0.9,
                "clipFoldSpeedShare": 0.42, "minFoldDegreesPerSecond": 54, "maxFoldDeltaDegrees": 110
            }}}}
            """);
        var typed = new LegPlanBlock
        {
            MaxLiftMetres = 0.31, LiftThresholdMetres = 0.065, LandThresholdMetres = 0.027,
            TargetSmoothingPerSecond = 14, LockPhase = 0.8, MaxFoldDegreesPerSecond = 425,
            MaxFootDegreesPerSecond = 390, LevelDeadZoneMetres = 0.012, MaxStepUpMetres = 0.72,
            MaxStepDownMetres = 0.56, RayStartAboveMetres = 1.8, RayMaxDownMetres = 4.2, PlantLock = 0.4,
            MaxPlantPullMetres = 0, FootSmoothingPerSecond = 18, StanceGroundRatePerSecond = 7,
            MaxGroundDeltaMetres = 2.4, SwingArcSmooth = 0.34, CrestLiftTaper = 0.64, StanceReleasePhase = 0.12,
            FootAlignPhase = 0.26, FootSlopeWeight = 0.9, ClipFoldSpeedShare = 0.42, MinFoldDegreesPerSecond = 54,
            MaxFoldDeltaDegrees = 110,
        };
        var json = Plans.Prepare(ctx, block.Feet!, Graph, "test");
        var code = Plans.Prepare(ctx, Tuned(typed), Graph, "test");
        Assert.Equal(code.Rows, json.Rows);
        float[] expected =
        [
            0.31f, 0.065f, 0.027f, 14f, 0.8f, 425f, 390f, 0.012f, 0.72f, 0.56f, 1.8f, 4.2f, 0.4f, 0f, 18f,
            7f, 2.4f, 0.34f, 0.64f, 0.12f, 0.26f, 0.9f, 0.42f, 54f, 110f,
        ];
        Assert.Equal(expected, Overrides(Assert.Single(json.Rows)));
        Assert.Equal(0d, Assert.Single(json.Settings).MaxPlantPullMetres);

        var empty = BlockJson.Parse<AnimationBlock>("""
            {"clips":"a.glb","feet":{"mode":"planned","legs":[["base","knee"]],"plans":{"knee":{"footAlignPhase":null}}}}
            """);
        var defaults = Plans.Prepare(ctx, empty.Feet!, Graph, "test");
        Assert.Equal(Plans.Prepare(ctx, Tuned(new()), Graph, "test").Rows, defaults.Rows);
        Assert.All(Overrides(Assert.Single(defaults.Rows)), value => Assert.True(float.IsNaN(value)));
        Assert.Null(Assert.Single(defaults.Settings).FootAlignPhase);
        Assert.Null(Assert.Single(defaults.Settings).MaxPlantPullMetres);
    }

    [Fact]
    public void Each_bad_walker_override_names_its_leg_and_field()
    {
        var ctx = new BlockContext(new ModBlocks("test", 7), "creature");
        (string Name, LegPlanBlock Plan)[] invalid =
        [
            ("maxLiftMetres", new() { MaxLiftMetres = double.NaN }),
            ("liftThresholdMetres", new() { LiftThresholdMetres = double.PositiveInfinity }),
            ("landThresholdMetres", new() { LandThresholdMetres = -1 }),
            ("targetSmoothingPerSecond", new() { TargetSmoothingPerSecond = 0 }),
            ("lockPhase", new() { LockPhase = -1 }),
            ("maxFoldDegreesPerSecond", new() { MaxFoldDegreesPerSecond = 0 }),
            ("maxFootDegreesPerSecond", new() { MaxFootDegreesPerSecond = 0 }),
            ("levelDeadZoneMetres", new() { LevelDeadZoneMetres = 3 }),
            ("maxStepUpMetres", new() { MaxStepUpMetres = -1 }),
            ("maxStepDownMetres", new() { MaxStepDownMetres = 16 }),
            ("rayStartAboveMetres", new() { RayStartAboveMetres = -1 }),
            ("rayMaxDownMetres", new() { RayMaxDownMetres = 0 }),
            ("plantLock", new() { PlantLock = -1 }),
            ("maxPlantPullMetres", new() { MaxPlantPullMetres = 16 }),
            ("footSmoothingPerSecond", new() { FootSmoothingPerSecond = 0 }),
            ("stanceGroundRatePerSecond", new() { StanceGroundRatePerSecond = 0 }),
            ("maxGroundDeltaMetres", new() { MaxGroundDeltaMetres = -1 }),
            ("swingArcSmooth", new() { SwingArcSmooth = 2 }),
            ("crestLiftTaper", new() { CrestLiftTaper = 0.81 }),
            ("stanceReleasePhase", new() { StanceReleasePhase = 0 }),
            ("footAlignPhase", new() { FootAlignPhase = 0 }),
            ("footSlopeWeight", new() { FootSlopeWeight = 2 }),
            ("clipFoldSpeedShare", new() { ClipFoldSpeedShare = -1 }),
            ("minFoldDegreesPerSecond", new() { MinFoldDegreesPerSecond = 3601 }),
            ("maxFoldDeltaDegrees", new() { MaxFoldDeltaDegrees = -1 }),
            ("landThresholdMetres", new() { LiftThresholdMetres = 0.04, LandThresholdMetres = 0.041 }),
            ("stanceReleasePhase", new() { StanceReleasePhase = 0.51 }),
            ("footAlignPhase", new() { FootAlignPhase = 0.51 }),
        ];
        foreach (var (name, plan) in invalid)
            Assert.Equal($"feet.plans[knee].{name}", Assert.Throws<BlockError>(() => Plans.Check(ctx, Tuned(plan), "feet")).Field);
        Plans.Check(ctx, Tuned(new()
        {
            LiftThresholdMetres = 0, LandThresholdMetres = 0, StanceReleasePhase = 0.5, FootAlignPhase = 0.5,
            CrestLiftTaper = 0.8, FootSlopeWeight = 0, MinFoldDegreesPerSecond = 0, RayMaxDownMetres = 60,
        }), "feet");
    }

    [Fact]
    public void Only_planned_feet_require_hinges_and_suppress_the_old_lead()
    {
        var ctx = new BlockContext(new ModBlocks("test", 7), "creature");
        Plans.Check(ctx, new FeetBlock(), "feet");
        Plans.Check(ctx, new FeetBlock { Mode = "game" }, "feet");
        Assert.Equal("feet.mode", Assert.Throws<BlockError>(() => Plans.Check(ctx, new FeetBlock { Mode = "other" }, "feet")).Field);
        var feet = Feet(Hinge) with { LeadSeconds = 0.3, LeadSecondsByFoot = new Dictionary<string, double> { ["tip"] = 0.4 } };
        Assert.Null(Lead.Prepare(ctx, feet, Graph));
        _ = Plans.Prepare(ctx, feet, Graph, "test");
        Assert.Contains("leadSeconds", Assert.Single(ctx.Warnings).Note);
        var one = Plans.Prepare(ctx, new FeetBlock { Mode = "planned", Legs = [["base", "knee"]] }, Graph, "test");
        Assert.Equal(1f, Assert.Single(one.Rows).Minimum);
    }

    [Fact]
    public void Bad_settings_name_the_leg_and_word_before_registration()
    {
        var ctx = new BlockContext(new ModBlocks("test", 7), "creature");
        string Field(FeetBlock feet) => Assert.Throws<BlockError>(() => Plans.Prepare(ctx, feet, Graph, "test")).Field;
        const string prefix = "animation.feet.plans[tip].hinges[knee]";
        Assert.Equal(prefix, Field(Feet(Hinge) with { Plans = null }));
        Assert.Equal(prefix + ".axis", Field(Feet(Hinge with { Axis = null })));
        Assert.Equal(prefix + ".axis", Field(Feet(Hinge with { Axis = Vector3.Zero })));
        Assert.Equal(prefix + ".minDegrees", Field(Feet(Hinge with { MinDegrees = double.NaN })));
        Assert.Equal(prefix + ".maxDegrees", Field(Feet(Hinge with { MaxDegrees = -120 })));
        Assert.Equal("animation.feet.legs[0]", Field(Feet(Hinge) with { Legs = [["base", "tip", "tip"]] }));
        var bad = new Dictionary<string, LegPlanBlock> { ["tip"] = new() { BlendInSeconds = 0 } };
        Assert.Equal("animation.feet.plans[tip].blendInSeconds", Field(Feet(Hinge) with { Plans = bad }));
        Assert.Throws<BlockError>(() => Plans.Prepare(ctx, Feet(Hinge), Graph with { JointRest = null }, "test"));
    }

    [Fact]
    public void Off_states_resolve_stagger_deduplicate_and_reject_blank_entries_and_bad_strength()
    {
        var ctx = new BlockContext(new ModBlocks("test", 7), "creature");
        var feet = Feet(Hinge) with { Off = ["jump", "fall", "stagger", "Fall"] };
        var setup = Plans.Prepare(ctx, feet, Graph, "test");
        Assert.Equal([11u, 13u, 17u], setup.Off);
        Assert.Equal("feet.off[0]", Assert.Throws<BlockError>(() => Plans.Check(ctx, Feet(Hinge) with { Off = [""] }, "feet")).Field);
        Assert.Equal("feet.off[1]", Assert.Throws<BlockError>(() => Plans.Check(ctx, Feet(Hinge) with { Off = ["jump", null!] }, "feet")).Field);
        foreach (var bad in new[] { "", "  ", "0x0", "bad:" })
            Assert.Equal("feet.strength", Assert.Throws<BlockError>(() => Plans.Check(ctx, Feet(Hinge) with { Strength = bad }, "feet")).Field);
    }

    [Fact]
    public void Plan_and_hinge_key_typos_and_reach_errors_name_their_own_field()
    {
        var ctx = new BlockContext(new ModBlocks("test", 7), "creature");
        string CheckField(FeetBlock feet) => Assert.Throws<BlockError>(() => Plans.Check(ctx, feet, "feet")).Field!;
        var plan = new LegPlanBlock { Hinges = new Dictionary<string, LegHingeBlock> { ["knee"] = Hinge } };
        Assert.Equal("feet.plans[hoof]", CheckField(Feet(Hinge) with { Plans = new Dictionary<string, LegPlanBlock> { ["hoof"] = plan } }));
        Assert.Equal("feet.plans[tip]", CheckField(Feet(Hinge) with { Plans = new Dictionary<string, LegPlanBlock> { ["tip"] = null! } }));
        Assert.Equal("feet.plans[tip].hinges[kene]", CheckField(Feet(Hinge) with
        {
            Plans = new Dictionary<string, LegPlanBlock> { ["tip"] = new() { Hinges = new Dictionary<string, LegHingeBlock> { ["kene"] = Hinge } } },
        }));
        Assert.Equal("feet.plans[tip].hinges[tip]", CheckField(Feet(Hinge) with
        {
            Plans = new Dictionary<string, LegPlanBlock> { ["tip"] = new() { Hinges = new Dictionary<string, LegHingeBlock> { ["tip"] = Hinge } } },
        }));

        string PrepField(FeetBlock feet) => Assert.Throws<BlockError>(() => Plans.Prepare(ctx, feet, Graph, "test")).Field!;
        Assert.Equal("animation.feet.plans[tip].minReachMetres", PrepField(Feet(Hinge) with
        {
            Plans = new Dictionary<string, LegPlanBlock> { ["tip"] = plan with { MinReachMetres = 2.5 } },
        }));
        Assert.Equal("animation.feet.plans[tip].minReachMetres", PrepField(Feet(Hinge) with
        {
            Plans = new Dictionary<string, LegPlanBlock> { ["tip"] = plan with { MinReachMetres = 2.5, MaxReachMetres = 3 } },
        }));
        Assert.Equal("animation.feet.plans[knee].maxReachMetres", PrepField(new FeetBlock
        {
            Mode = "planned", Legs = [["base", "knee"]],
            Plans = new Dictionary<string, LegPlanBlock> { ["knee"] = new() { MaxReachMetres = 0.5 } },
        }));
    }

    [Fact]
    public void Multi_leg_mounts_from_4_to_8_legs_and_3_to_6_joints_across_sizes_prepare_cleanly()
    {
        var ctx = new BlockContext(new ModBlocks("riders", 9), "mount");
        // 4-legged, 5-joint hoofed mount (hip, elbow, knee, fetlock=ankleIndex 3, hoof), with along helpers outside chains.
        var horseJoints = new List<string> { "root", "body" };
        var horseRest = new List<(Vector3 Pos, Quaternion Rot)>
        {
            (Vector3.Zero, Quaternion.Identity),
            (new Vector3(0, 1.3f, 0), Quaternion.Identity),
        };
        var horseLegs = new List<IReadOnlyList<string>>();
        var horsePlans = new Dictionary<string, LegPlanBlock>();
        foreach (var (p, x, z) in new[] { ("fl", -0.25f, 0.6f), ("fr", 0.25f, 0.6f), ("hl", -0.25f, -0.6f), ("hr", 0.25f, -0.6f) })
        {
            horseJoints.AddRange([$"{p}_hip", $"{p}_elbow", $"{p}_knee", $"{p}_fetlock", $"{p}_toe", $"{p}_hoof"]);
            horseRest.AddRange([
                (new Vector3(x, 1.3f, z), Quaternion.Identity),
                (new Vector3(x, 0.95f, z - 0.12f), Quaternion.Identity),
                (new Vector3(x, 0.55f, z + 0.04f), Quaternion.Identity),
                (new Vector3(x, 0.16f, z - 0.01f), Quaternion.Identity),
                (new Vector3(x, 0.02f, z + 0.06f), Quaternion.Identity),
                (new Vector3(x, 0.0f, z + 0.06f), Quaternion.Identity),
            ]);
            horseLegs.Add([$"{p}_hip", $"{p}_elbow", $"{p}_knee", $"{p}_fetlock", $"{p}_toe"]);
            horsePlans[$"{p}_toe"] = new()
            {
                AnkleIndex = 3,
                Hinges = new Dictionary<string, LegHingeBlock>
                {
                    [$"{p}_elbow"] = new() { Axis = -Vector3.UnitX, MinDegrees = -60, MaxDegrees = 60, FoldWeight = 1.0 },
                    [$"{p}_knee"] = new() { Axis = -Vector3.UnitX, MinDegrees = -95, MaxDegrees = 20, FoldWeight = -1.4 },
                    [$"{p}_fetlock"] = new() { MinDegrees = -45, MaxDegrees = 45, FoldWeight = 0 },
                },
                LiftThresholdMetres = 0.025, LandThresholdMetres = 0.015,
            };
        }
        var horseGraph = new NpcCompiler.Graph("horse", Guid.Empty, Guid.Empty,
            new() { ["jump"] = (11, null, null), ["Fall"] = (13, null, "Fall"), ["Stagger"] = (17, null, null) }, [], false,
            JointCount: horseJoints.Count, Feet: (31, 4), Joints: horseJoints, JointRest: horseRest);
        var horseFeet = new FeetBlock
        {
            Mode = "planned", Legs = horseLegs, Off = ["jump", "fall", "stagger"], Strength = "groundSpeed",
            Along = new Dictionary<string, string> { ["fl_hoof"] = "fl_toe", ["fr_hoof"] = "fr_toe" },
            Plans = horsePlans,
        };
        var horse = Plans.Prepare(ctx, horseFeet, horseGraph, "riders");
        Assert.Equal(4, horse.Rows.Length);
        Assert.Equal(20, horse.Links.Length);
        Assert.Equal([11u, 13u, 17u], horse.Off);
        Assert.Equal(ActorAnimations.GraphInputId("groundSpeed"), horse.Strength);
        Assert.Equal(new uint[] { 0, 0, 1, 1 }, horse.Rows.Select(r => r.Group));
        Assert.Equal(new uint[] { 0, 1, 0, 1 }, horse.Rows.Select(r => r.Side));
        Assert.All(horse.Rows, r =>
        {
            Assert.Equal(3u, r.Ankle);
            Assert.Equal(0.02f, r.Rest, 4);
            Assert.True(r.Maximum < 1.25f && r.Maximum > 1.1f); // excludes fetlock->toe segment below ankle
            Assert.Equal(0.025f, r.LiftThresholdMetres);
            Assert.Equal(0.015f, r.LandThresholdMetres);
            Assert.True(float.IsNaN(r.MaxLiftMetres));
        });
        Assert.Equal(0f, horse.Links[3].Fold); // explicit 0 foldWeight preserved on fetlock

        // 8-legged, 6-joint sprawling creature in both tiny (0.3 m) and giant (15 m) scales.
        foreach (var (scale, lift, land, rayAbove, rayDown) in new[]
        {
            (0.15f, 0.008, 0.004, 0.3, 0.8),
            (7.5f, 0.3, 0.15, 12.0, 30.0),
        })
        {
            var spiderJoints = new List<string> { "root" };
            var spiderRest = new List<(Vector3 Pos, Quaternion Rot)> { (Vector3.Zero, Quaternion.Identity) };
            var spiderLegs = new List<IReadOnlyList<string>>();
            var spiderPlans = new Dictionary<string, LegPlanBlock>();
            for (int g = 0; g < 4; ++g)
                for (int s = 0; s < 2; ++s)
                {
                    float sign = s == 0 ? -1f : 1f;
                    float z = (1.5f - g) * 0.25f * scale;
                    string tag = $"l{g}_{s}";
                    string[] names = [$"{tag}_coxa", $"{tag}_troch", $"{tag}_femur", $"{tag}_patella", $"{tag}_tibia", $"{tag}_tarsus"];
                    spiderJoints.AddRange(names);
                    spiderRest.AddRange([
                        (new Vector3(sign * 0.2f * scale, 0.5f * scale, z), Quaternion.Identity),
                        (new Vector3(sign * 0.4f * scale, 0.65f * scale, z), Quaternion.Identity),
                        (new Vector3(sign * 0.7f * scale, 0.75f * scale, z), Quaternion.Identity),
                        (new Vector3(sign * 0.95f * scale, 0.55f * scale, z), Quaternion.Identity),
                        (new Vector3(sign * 1.15f * scale, 0.25f * scale, z), Quaternion.Identity),
                        (new Vector3(sign * 1.25f * scale, 0.0f, z), Quaternion.Identity),
                    ]);
                    spiderLegs.Add(names);
                    spiderPlans[names[^1]] = new()
                    {
                        PairGroup = g, Side = s, Sprawling = true,
                        LiftThresholdMetres = lift, LandThresholdMetres = land,
                        RayStartAboveMetres = rayAbove, RayMaxDownMetres = rayDown,
                        Hinges = new Dictionary<string, LegHingeBlock>
                        {
                            [names[1]] = new() { MinDegrees = -40, MaxDegrees = 40 },
                            [names[2]] = new() { MinDegrees = -60, MaxDegrees = 60 },
                            [names[3]] = new() { MinDegrees = -60, MaxDegrees = 60 },
                            [names[4]] = new() { MinDegrees = -50, MaxDegrees = 50 },
                        },
                    };
                }
            var spiderGraph = new NpcCompiler.Graph("spider", Guid.Empty, Guid.Empty, new(), [], false,
                JointCount: spiderJoints.Count, Feet: (41, 8), Joints: spiderJoints, JointRest: spiderRest);
            var spider = Plans.Prepare(ctx, new FeetBlock { Mode = "planned", Legs = spiderLegs, Plans = spiderPlans }, spiderGraph, "riders");
            Assert.Equal(8, spider.Rows.Length);
            Assert.Equal(48, spider.Links.Length);
            Assert.All(spider.Rows, r => Assert.Equal(1u, r.Sprawling));
            // Flipping back to game mode keeps the plans untouched without error.
            Plans.Check(ctx, new FeetBlock { Mode = "game", Legs = spiderLegs, Plans = spiderPlans }, "feet");
        }
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct Prefix { internal Lead.Table Lead; internal Plans.Table* Planned; }

    private static ulong _owner;
    private static Plans.Target _target;
    private static bool _two;
    private static int _reads;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int Set(ulong owner, Guid* template, uint solver, uint strength, Plans.LegRow* rows, uint count,
        Plans.Link* links, uint linkCount, Quaternion* rest, uint joints, uint* off, uint n)
    {
        if (solver != 23 || strength == 0 || count != 1 || rows->Ankle != 2 || linkCount != 3 || links[1].Min != -110 ||
            rows->MaxStepUpMetres != 0.72f || rows->PlantLock != 0 || !float.IsNaN(rows->MaxLiftMetres) ||
            rows->FootSmoothingPerSecond != 18 || !float.IsNaN(rows->MaxFoldDeltaDegrees) ||
            joints != 4 || rest[3] != Quaternion.Identity || n != 1 || off[0] != 11) return 1;
        _owner = owner;
        _target = new Plans.Target { Template = *template, X = 13, Y = 4.25, Z = -9, Normal = Vector3.UnitY, State = 2, BlendWeight = 0.75f, SwingPhase = 0.375f };
        return 0;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int Get(uint id, Plans.Target* result, uint room, uint* count)
    {
        ++_reads;
        if (_owner == 0 || id != 42 || room < 2) return 2;
        *count = _two ? 2u : 1u;
        result[0] = _target;
        if (_two)
        {
            result[1] = _target;
            result[1].State = 0;
            result[1].BlendWeight = 0.25f;
        }
        return 0;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static void Forget(ulong owner)
    {
        if (owner == _owner) _owner = 0;
    }

    [Fact]
    public void Client_table_publishes_the_point_phase_and_resolved_settings_and_retires_with_its_owner()
    {
        using var scope = new NpcFixtureScope();
        Assert.Equal(168, sizeof(Plans.LegRow));
        Assert.Equal(48, sizeof(Plans.Table));
        Assert.Equal(28, sizeof(Plans.Link));
        Assert.Equal(64, sizeof(Plans.Target));
        var table = new Plans.Table
        {
            Size = (uint)sizeof(Plans.Table), Version = 2, Set = &Set, Get = &Get, Forget = &Forget,
            RowSize = (uint)sizeof(Plans.LegRow), DefaultLift = 0.05f, DefaultLand = 0.025f,
        };
        var prefix = new Prefix { Lead = new() { Size = (uint)sizeof(Prefix), Version = 1 }, Planned = &table };
        Lead.TableForTests = (nint)(&prefix);
        var mod = new ModBlocks("test", 7);
        try
        {
            var guid = Guid.NewGuid();
            var ctx = new BlockContext(mod, "creature");
            // These synthetic defaults deliberately differ from the walker's current defaults.
            Plans.Check(ctx, Tuned(new() { LandThresholdMetres = 0.04 }), "feet");
            Assert.Equal("feet.plans[knee].liftThresholdMetres", Assert.Throws<BlockError>(() =>
                Plans.Check(ctx, Tuned(new() { LiftThresholdMetres = 0.024 }), "feet")).Field);
            Assert.Equal("feet.plans[knee].landThresholdMetres", Assert.Throws<BlockError>(() =>
                Plans.Check(ctx, Tuned(new() { LandThresholdMetres = 0.051 }), "feet")).Field);
            var feet = Feet(Hinge);
            var plan = feet.Plans!["tip"] with { MaxStepUpMetres = 0.72, PlantLock = 0, FootSmoothingPerSecond = 18 };
            feet = feet with { Plans = new Dictionary<string, LegPlanBlock> { ["tip"] = plan } };
            var setup = Plans.Prepare(ctx, feet, Graph, "test");
            var id = new EntityId(42);
            NpcServerSide.IsClient = () => false;
            Plans.Add(mod, guid, setup);
            Assert.Equal(0ul, _owner);
            Assert.Equal(FootPlanState.Fallback, CreatureFeet.Landing(id, 0).State);
            NpcServerSide.IsClient = () => true;
            Plans.Add(mod, guid, setup);
            Assert.Equal(7ul, _owner);
            var land = CreatureFeet.Landing(id, 0);
            Assert.Equal(FootPlanState.Swing, land.State);
            Assert.Equal(new WorldPosition(13, 4.25, -9), land.Point);
            Assert.Equal(4.25, land.Height);
            Assert.Equal(Vector3.UnitY, land.Normal);
            Assert.Equal(0.75f, land.BlendWeight);
            Assert.Equal(0.375f, land.SwingPhase);
            var all = new FootLanding[8];
            _two = true;
            _reads = 0;
            Assert.Equal(2, CreatureFeet.Landings(id, all));
            Assert.Equal(1, _reads);
            Assert.Equal(land.Point, all[0].Point);
            Assert.Equal(FootPlanState.Fallback, all[1].State);
            Assert.Equal(0.25f, all[1].BlendWeight);
            Assert.Equal(0.375f, all[0].SwingPhase);
            Assert.Equal(0f, all[1].SwingPhase);
            Assert.Null(all[1].Point);
            Assert.Equal(0, CreatureFeet.Landings(id, all.AsSpan(0, 1)));
            Assert.Null(all[0].Point);
            _two = false;
            Assert.Equal(1, CreatureFeet.Landings(id, all));
            Assert.Equal(0f, all[1].BlendWeight);
            NpcServerSide.IsClient = () => false;
            Assert.Equal(0, CreatureFeet.Landings(id, all));
            Assert.Null(all[0].Point);
            NpcServerSide.IsClient = () => true;
            Assert.Same(setup.Settings[0], land.Settings);
            Assert.Equal(2d, land.Settings!.MaxReachMetres);
            Assert.Equal(0.72, land.Settings.MaxStepUpMetres);
            Assert.Equal(0d, land.Settings.PlantLock);
            Assert.Equal(18d, land.Settings.FootSmoothingPerSecond);
            Assert.Null(land.Settings.MaxLiftMetres);
            Assert.Null(land.Settings.MaxFoldDeltaDegrees);
            table.RowSize = 68;
            Assert.Equal(0, CreatureFeet.Landings(id, all));
            table.RowSize = (uint)sizeof(Plans.LegRow);
            table.Version = 1;
            Assert.Equal(0, CreatureFeet.Landings(id, all));
            table.Version = 2;
            table.Size--;
            Assert.Equal(0, CreatureFeet.Landings(id, all));
            table.Size++;
            Assert.Equal(1, CreatureFeet.Landings(id, all));
            Assert.Equal(-110d, land.Settings.Hinges!["knee"].MinDegrees);
            _target.SwingPhase = 1.1f;
            Assert.Equal(FootPlanState.Fallback, CreatureFeet.Landing(id, 0).State);
            _target.SwingPhase = 0.375f;
            _target.State = 1;
            Assert.Equal(FootPlanState.Stance, CreatureFeet.Landing(id, 0).State);
            Assert.Equal(0f, CreatureFeet.Landing(id, 0).SwingPhase);
            _target.Y = double.NaN;
            Assert.Null(CreatureFeet.Landing(id, 0).Point);
            Assert.Null(CreatureFeet.Landing(id, -1).Settings);
            Assert.Null(CreatureFeet.Landing(EntityId.None, 0).Height);
            Assert.Null(CreatureFeet.Landing(id, 1).Settings);
            mod.Reset();
            Assert.Equal(0ul, _owner);
            Assert.Null(CreatureFeet.Landing(id, 0).Settings);
            prefix.Lead.Size = (uint)sizeof(Lead.Table);
            Assert.Equal(FootPlanState.Fallback, CreatureFeet.Landing(id, 0).State);
        }
        finally
        {
            Plans.Forget(mod);
            _owner = 0;
            _two = false;
            Lead.TableForTests = null;
        }
    }

    private static readonly Dictionary<Guid, (ulong Owner, Plans.Target Target)> _store = [];
    private static readonly List<ulong> _forgotten = [];
    private static int _setResult;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int MultiSet(ulong owner, Guid* template, uint solver, uint strength, Plans.LegRow* rows, uint count,
        Plans.Link* links, uint linkCount, Quaternion* rest, uint joints, uint* off, uint n)
    {
        if (_setResult != 0) return _setResult;
        _store[*template] = (owner, new Plans.Target
        {
            Template = *template, X = owner, Y = 1, Z = 2, Normal = Vector3.UnitY, State = 1, BlendWeight = 1f, SwingPhase = 0f,
        });
        return 0;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int MultiGet(uint id, Plans.Target* result, uint room, uint* count)
    {
        int i = 0;
        foreach (var (_, entry) in _store)
        {
            if (id != (uint)entry.Owner) continue;
            result[i++] = entry.Target;
            *count = 1;
            return 0;
        }
        return 2;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static void MultiForget(ulong owner)
    {
        _forgotten.Add(owner);
        foreach (var key in _store.Where(x => x.Value.Owner == owner).Select(x => x.Key).ToArray())
            _store.Remove(key);
    }

    [Fact]
    public void Unload_and_reload_forgets_both_data_and_code_owners_without_touching_other_mods()
    {
        using var scope = new NpcFixtureScope();
        var table = new Plans.Table
        {
            Size = (uint)sizeof(Plans.Table), Version = 2, Set = &MultiSet, Get = &MultiGet, Forget = &MultiForget,
            RowSize = (uint)sizeof(Plans.LegRow), DefaultLift = 0.032f, DefaultLand = 0.02f,
        };
        var prefix = new Prefix { Lead = new() { Size = (uint)sizeof(Prefix), Version = 1 }, Planned = &table };
        Lead.TableForTests = (nint)(&prefix);
        NpcServerSide.IsClient = () => true;
        var modA = new ModBlocks("mod-a", 10);
        var modB = new ModBlocks("mod-b", 30);
        try
        {
            var setupA1 = Plans.Prepare(new BlockContext(modA, "a1"), Feet(Hinge), Graph, "mod-a");
            var setupA2 = Plans.Prepare(new BlockContext(modA, "a2"), Feet(Hinge), Graph, "mod-a");
            var setupB = Plans.Prepare(new BlockContext(modB, "b"), Feet(Hinge), Graph, "mod-b");
            Guid tplA1 = Guid.NewGuid(), tplA2 = Guid.NewGuid(), tplB = Guid.NewGuid();
            // Data pass registers tplA1 under owner 10, then code takes over with owner 20 and registers tplA2.
            Plans.Add(modA, tplA1, setupA1);
            modA.DataOwner = 10;
            modA.Owner = 20;
            Plans.Add(modA, tplA2, setupA2);
            Plans.Add(modB, tplB, setupB);
            Assert.Same(setupA1.Settings[0], CreatureFeet.Landing(new EntityId(10), 0).Settings);
            Assert.Same(setupA2.Settings[0], CreatureFeet.Landing(new EntityId(20), 0).Settings);
            Assert.Same(setupB.Settings[0], CreatureFeet.Landing(new EntityId(30), 0).Settings);

            // A native invalid-argument refusal leaves HasLegPlans and Active untouched for a new mod.
            var modC = new ModBlocks("mod-c", 50);
            _setResult = 1;
            Plans.Add(modC, Guid.NewGuid(), setupB);
            _setResult = 0;
            Assert.False(modC.HasLegPlans);

            // Unloading modA clears both its data and code owners, never passes owner 0, and leaves modB intact.
            _forgotten.Clear();
            modA.Reset();
            Assert.Contains(10ul, _forgotten);
            Assert.Contains(20ul, _forgotten);
            Assert.DoesNotContain(0ul, _forgotten);
            Assert.Null(CreatureFeet.Landing(new EntityId(10), 0).Settings);
            Assert.Null(CreatureFeet.Landing(new EntityId(20), 0).Settings);
            Assert.Same(setupB.Settings[0], CreatureFeet.Landing(new EntityId(30), 0).Settings);

            // Reloading modA under a fresh owner registers cleanly again.
            modA.DataOwner = null;
            modA.Owner = 40;
            Plans.Add(modA, tplA1, setupA1);
            Assert.Same(setupA1.Settings[0], CreatureFeet.Landing(new EntityId(40), 0).Settings);
        }
        finally
        {
            Plans.Forget(modA);
            Plans.Forget(modB);
            _store.Clear();
            _forgotten.Clear();
            _setResult = 0;
            Lead.TableForTests = null;
        }
    }
}
