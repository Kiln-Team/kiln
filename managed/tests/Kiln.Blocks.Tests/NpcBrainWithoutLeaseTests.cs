// SPDX-License-Identifier: MIT
#if KILN_PRODUCT_FIXTURE
using Kiln.TestKit;
using Xunit;

namespace Kiln.BlockTests;

/// <summary>A creature brain whose body has no movement lease, on the test kit's kiln.creature_control.</summary>
public sealed class NpcBrainWithoutLeaseTests
{
    private sealed class Throws : NpcBrain
    {
        public int Ticks, Stops;
        public override void Tick(NpcControl npc)
        {
            if (++Ticks == 3) throw new InvalidOperationException("his brain is confused");
        }
        public override void Stop(NpcControl npc) => Stops++;
    }

    private sealed class Still : NpcBrain
    {
        public override void Tick(NpcControl npc) { }
    }

    private static NpcCreature Mara(Func<NpcBrain> brain) =>
        new() { Mod = "village", Name = "mara", Variant = "village:mara", Template = "test", Owner = Creatures.OwnerKey.Named("blocks:village:npc:mara"), Brain = brain };

    private static void With(Action<KilnHarness, EntityId> test)
    {
        using var kiln = new KilnHarness();
        kiln.Spawned.AddTemplate("Base_NPC_Townfolk", TemplateKind.Creature, "Townfolk");
        kiln.Step();  // the first step loads the mods and starts the world: before it nothing can be spawned
        var made = kiln.Run(() => Spawn.Entity("Base_NPC_Townfolk", new WorldPosition(20, 0, 20)));
        kiln.Step();
        test(kiln, made.Result);
    }

    // Without a movement lease Kiln itself switches the game's AI off for the body.
    private static void WithoutALease(Action<KilnHarness, EntityId, List<(string Owner, bool On)>> test) => With((kiln, e) =>
    {
        var before = NpcInput.AiSwitch;
        var said = new List<(string, bool)>();
        NpcInput.AiSwitch = (body, owner, on) => { if (body == e) said.Add((owner.Name, on)); };
        try
        {
            kiln.Capabilities.Override("creature_control", false, "switched off by a test");
            kiln.Step();
            test(kiln, e, said);
        }
        finally
        {
            kiln.Run(() => NpcRuntime.Forget("village"));
            NpcInput.AiSwitch = before;
        }
    });

    [Fact]
    public void A_creature_without_a_lease_has_the_games_AI_again_once_its_mod_is_unloaded() => WithoutALease((kiln, e, said) =>
    {
        kiln.Run(() => NpcRuntime.Spawned(Mara(() => new Still()), e));
        Assert.Equal([("blocks:village:npc:mara", false)], said);
        kiln.Run(() => NpcRuntime.Forget("another"));
        Assert.Single(said);
        kiln.Run(() => NpcRuntime.Forget("village"));
        Assert.Equal([("blocks:village:npc:mara", false), ("blocks:village:npc:mara", true)], said);
        kiln.Run(() => NpcRuntime.Forget("village"));
        Assert.Equal(2, said.Count);  // once
        // its next load drives the body as before
        kiln.Run(() => NpcRuntime.Spawned(Mara(() => new Still()), e));
        Assert.Equal(("blocks:village:npc:mara", false), said[^1]);
        Assert.Equal(3, said.Count);
    });

    [Fact]
    public void A_creature_without_a_lease_whose_brain_threw_has_the_games_AI_again() => WithoutALease((kiln, e, said) =>
    {
        var brain = new Throws();
        kiln.Run(() => NpcRuntime.Spawned(Mara(() => brain), e));
        for (var i = 0; i < 5; i++) kiln.Run(() => NpcRuntime.OnTick(1));
        Assert.Equal((3, 1), (brain.Ticks, brain.Stops));
        Assert.Equal([("blocks:village:npc:mara", false), ("blocks:village:npc:mara", true)], said);
    });

    [Fact]
    public void A_creature_with_a_lease_gets_its_AI_from_the_broker_alone() => With((kiln, e) =>
    {
        var before = NpcInput.AiSwitch;
        var said = 0;
        NpcInput.AiSwitch = (_, _, _) => said++;
        try
        {
            kiln.Run(() => NpcRuntime.Spawned(Mara(() => new Still()), e));
            kiln.Step(6);
            Assert.True(kiln.CreatureControl.IsControlled(e));
            kiln.Run(() => NpcRuntime.Forget("village"));
            kiln.Step(10);
            Assert.False(kiln.CreatureControl.IsControlled(e));
            Assert.Equal(0, said);
        }
        finally { NpcInput.AiSwitch = before; }
    });
}
#endif
