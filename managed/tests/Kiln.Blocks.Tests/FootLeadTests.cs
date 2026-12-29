// SPDX-License-Identifier: MIT
using System.Numerics;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Xunit;
using Lead = Kiln.FootLeadRuntime;

namespace Kiln.BlockTests;

public sealed unsafe class FootLeadTests
{
    private static readonly FeetBlock Feet = new()
    {
        Legs = [["a", "toeL"], ["b", "toeR"], ["c", "hind"]],
        LeadSeconds = 0.1,
        LeadFromBody = true,
        LeadSecondsByFoot = new Dictionary<string, double> { ["toeL"] = 0.6, ["hind"] = 0 },
        Off = ["jump", "fall", "stagger", "Fall"],
    };
    private static readonly NpcCompiler.Graph Graph = new("moves", Guid.Empty, Guid.Empty,
        new() { ["jump"] = (11, null, null), ["Fall"] = (13, null, "Fall"), ["Stagger"] = (17, null, null) }, [], false,
        Feet: (23, 3), Joints: ["toeR", "toeL", "hind"],
        JointRest: [(new Vector3(0, 0.02f, 0), Quaternion.Identity), (new Vector3(0, 0.08f, 0), Quaternion.Identity),
                    (new Vector3(0, 0.04f, 0), Quaternion.Identity)]);

    [Fact]
    public void Json_and_CSharp_share_the_range_and_the_last_joint_names()
    {
        var ctx = new BlockContext(new ModBlocks("lead", 7), "creature");
        var block = BlockJson.Parse<AnimationBlock>("""
            {"clips":"a.glb","feet":{"legs":[["one","foot"]],"leadSeconds":0.2,"leadFromBody":true,"leadSecondsByFoot":{"foot":0.6}}}
            """);
        Lead.Check(ctx, block.Feet!, "animation.feet");
        Assert.True(block.Feet!.LeadFromBody);
        Assert.Equal(0.2, block.Feet.LeadSeconds);
        Assert.Equal(0.6, block.Feet.LeadSecondsByFoot!["foot"]);
        foreach (var value in new[] { double.NaN, double.PositiveInfinity, -0.01, 0.6001 })
        {
            var bad = Feet with { LeadSeconds = value };
            Assert.Equal("feet.leadSeconds", Assert.Throws<BlockError>(() => Lead.Check(ctx, bad, "feet")).Field);
            bad = Feet with { LeadSecondsByFoot = new Dictionary<string, double> { ["toeL"] = value } };
            Assert.Throws<BlockError>(() => Lead.Check(ctx, bad, "feet"));
        }
        var wrong = Feet with { LeadSecondsByFoot = new Dictionary<string, double> { ["a"] = 0.1 } };
        Assert.Throws<BlockError>(() => Lead.Check(ctx, wrong, "feet"));
    }

    [Fact]
    public void Existing_cook_resolves_in_leg_order_with_an_optional_override_and_both_state_spellings()
    {
        var ctx = new BlockContext(new ModBlocks("lead", 7), "creature");
        Assert.Null(Lead.Prepare(ctx, new FeetBlock(), Graph with { JointRest = null }));
        Assert.False(new FeetBlock().LeadFromBody);
        Assert.Null(Lead.Prepare(ctx, Feet, Graph with { Feet = null }));
        Assert.Empty(ctx.Warnings);
        var x = Assert.IsType<Lead.Setup>(Lead.Prepare(ctx, Feet, Graph));
        Assert.Equal(23u, x.Solver);
        Assert.True(x.FromBody);
        Assert.Equal(new uint[] { 11, 13, 17 }, x.Off);
        Assert.Equal(new float[] { 0.6f, 0.1f, 0 }, x.Legs.Select(l => l.Seconds));
        Assert.Equal(new float[] { 0.08f, 0.02f, 0 }, x.Legs.Select(l => l.Rest));
        Assert.Null(Lead.Prepare(ctx, Feet, Graph with { JointRest = null }));
        Assert.Contains("Cook the mod again", Assert.Single(ctx.Warnings).Note);
        Assert.Null(Lead.Prepare(ctx, Feet, Graph with { Feet = (23, 1) }));
        Assert.Null(Lead.Prepare(ctx, Feet with { Off = ["absent"] }, Graph));
        Assert.Null(Lead.Prepare(ctx, Feet with { Off = [null!] }, Graph));
    }

    private static ulong _owner;
    private static Guid _template;
    private static Lead.Setup? _setup;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int Set(ulong owner, Guid* template, uint solver, Lead.Leg* legs, uint count, uint body, uint* off, uint n)
    {
        _owner = owner;
        _template = *template;
        _setup = new Lead.Setup(solver, new ReadOnlySpan<Lead.Leg>(legs, (int)count).ToArray(),
            body == 1, new ReadOnlySpan<uint>(off, (int)n).ToArray());
        return 0;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int Get(ulong owner, Guid* template, uint index, Lead.Leg* leg, uint* body) => 2;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int Target(uint id, uint index, float* y)
    {
        *y = 123.45f;
        return _setup != null && id == 42 && index == 1 ? 0 : 2;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static void Forget(ulong owner)
    {
        if (_owner == owner) _setup = null;
    }

    [Fact]
    public void Client_bridge_copies_settings_reads_only_present_targets_and_forgets_on_reset()
    {
        using var scope = new NpcFixtureScope();
        var table = new Lead.Table
        {
            Size = (uint)sizeof(Lead.Table), Version = 1, Set = &Set, Get = &Get, Target = &Target, Forget = &Forget,
        };
        Lead.TableForTests = (nint)(&table);
        try
        {
            var mod = new ModBlocks("lead", 7);
            var guid = Guid.NewGuid();
            var setup = Lead.Prepare(new BlockContext(mod, "creature"), Feet, Graph)!;
            var id = new EntityId(42);
            NpcServerSide.IsClient = () => false;
            Lead.Add(mod, guid, setup);
            Assert.Null(_setup);
            Assert.Null(CreatureFeet.TargetHeight(id, 1));
            NpcServerSide.IsClient = () => true;
            Lead.Add(mod, guid, setup);
            Assert.Equal(7ul, _owner);
            Assert.Equal(guid, _template);
            Assert.Equal(setup.Legs, _setup!.Legs);
            Assert.Equal(setup.Off, _setup.Off);
            Assert.True(_setup.FromBody);
            Assert.Equal(123.45f, CreatureFeet.TargetHeight(id, 1));
            Assert.Null(CreatureFeet.TargetHeight(id, -1));
            Assert.Null(CreatureFeet.TargetHeight(id, 0));
            Assert.Null(CreatureFeet.TargetHeight(EntityId.None, 1));
            mod.Reset();
            Assert.Null(_setup);
            Assert.Null(CreatureFeet.TargetHeight(id, 1));
            table.Size = 8;
            Assert.Null(CreatureFeet.TargetHeight(id, 1));
        }
        finally
        {
            _setup = null;
            Lead.TableForTests = null;
        }
    }
}
