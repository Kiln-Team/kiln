// SPDX-License-Identifier: MIT
// Managed Kiln.Build tests for mod-removed baked world props (since 0.2.0-dev.33.44):
//   - BuildFlags (default vs GameSave vs Transient) forwarded to kiln.internal.build.removed_props.
//   - Refused removals (canceled event, KeepFilledContainers, NotFound) never touch removed-props.
//   - Undo forgets kept baked props, Redo remembers them again, second Undo forgets them again (also in transactions).
//   - GameSave / Transient removals and dynamic placed props never trigger Forget or Remember on Undo/Redo.
using Kiln;
using Kiln.TestKit;
using Xunit;

namespace TerrainTests;

[Collection(nameof(BuildGuardTests))]
public sealed class BuildRemovedPropsTests
{
    private static readonly WorldPosition TreePos = new(120.5, 52.0, 240.25);

    private static EntityId Baked(uint cell, uint index, uint gen = 1) =>
        new(0x80000000u | ((cell & 0x7FFu) << 20) | ((gen & 3u) << 18) | (index & 0x3FFFFu));

    private sealed class RemovedPropsProbe : IDisposable
    {
        public List<(ulong Owner, uint Entity, uint Flags)> Removals { get; } = [];
        public List<EntityId> Forgotten { get; } = [];
        public List<(EntityId Entity, Guid Template, WorldPosition Position)> Remembered { get; } = [];

        public uint Stamp = 71;
        public bool Busy;
        public EntityId Live;
        public int Probes;

        public RemovedPropsProbe()
        {
            RemovedPropsNative.ProbeForTests = (_, original) =>
            {
                if (!original.IsNone) Probes++;
                return Busy ? null : (Stamp, original.IsNone ? default : Live);
            };
            RemovedPropsNative.PropRemoveFlagsForTests = (owner, entity, flags) =>
            {
                Removals.Add((owner, entity, flags));
                return FakeBuildTable.RemovePropDirect(entity);
            };
            RemovedPropsNative.ForgetForTests = id => Forgotten.Add(id);
            RemovedPropsNative.RememberForTests = (id, tpl, pos) => Remembered.Add((id, tpl, pos));
        }

        public void Dispose()
        {
            RemovedPropsNative.PropRemoveFlagsForTests = null;
            RemovedPropsNative.ForgetForTests = null;
            RemovedPropsNative.ProbeForTests = null;
            RemovedPropsNative.RememberForTests = null;
        }
    }

    private static KilnHarness Start()
    {
        FakeBuildTable.Use();
        var kiln = new KilnHarness();
        kiln.Step(2);
        FakeBuildTable.Reset();
        kiln.Capabilities.Override("build.prop_scale", true);
        return kiln;
    }

    // Actors 95100-95119 (distinct from BuildPropJournalTests 95020-95099 and BuildHistoryPaceTests 95001-95013).
    private static BuildOptions Options(uint actor, BuildFlags flags = BuildFlags.None) =>
        new() { Actor = new EntityId(actor), Flags = flags };

    [Fact]
    public void TryRemoveProp_forwards_default_GameSave_and_Transient_flags()
    {
        using var kiln = Start();
        using var probe = new RemovedPropsProbe();
        var t1 = FakeBuildTable.SeedBakedProp(Baked(12, 1), Guid.NewGuid(), TreePos);
        var t2 = FakeBuildTable.SeedBakedProp(Baked(12, 2), Guid.NewGuid(), TreePos);
        var t3 = FakeBuildTable.SeedBakedProp(Baked(12, 3), Guid.NewGuid(), TreePos);

        var r1 = kiln.Run(() => Build.TryRemoveProp(t1, new BuildOptions { Journal = false }));
        var r2 = kiln.Run(() => Build.TryRemoveProp(t2, new BuildOptions { Journal = false, Flags = BuildFlags.GameSave }));
        var r3 = kiln.Run(() => Build.TryRemoveProp(t3, new BuildOptions { Journal = false, Flags = BuildFlags.Transient }));

        Assert.True(r1.Ok);
        Assert.True(r2.Ok);
        Assert.True(r3.Ok);
        Assert.Equal(3, probe.Removals.Count);
        Assert.Equal((t1.Value, (uint)BuildFlags.None), (probe.Removals[0].Entity, probe.Removals[0].Flags));
        Assert.Equal((t2.Value, (uint)BuildFlags.GameSave), (probe.Removals[1].Entity, probe.Removals[1].Flags));
        Assert.Equal((t3.Value, (uint)BuildFlags.Transient), (probe.Removals[2].Entity, probe.Removals[2].Flags));
    }

    [Fact]
    public async Task Dry_run_cannot_remove_or_journal_a_tree_or_clear_a_paste_box()
    {
        using var kiln = Start();
        using var probe = new RemovedPropsProbe();
        var tree = FakeBuildTable.SeedBakedProp(Baked(12, 4), Guid.NewGuid(), TreePos);
        var options = Options(95107, BuildFlags.DryRun);
        Assert.Throws<ArgumentException>(() => kiln.Run(() => Build.TryRemoveProp(tree, options)));
        Assert.Throws<ArgumentException>(() => kiln.Run(() => Build.RemoveProp(tree, options)));

        var corner = kiln.Run(() => Build.CellOf(TreePos));
        var prop = kiln.Run(() => Build.PlaceProp(Guid.NewGuid(), TreePos, itemId: 0x7001,
            options: new BuildOptions { Journal = false }));
        var schematic = new Schematic(4, 4, 4, Enumerable.Repeat(Voxel.Of(155), 64).ToArray());
        var result = await kiln.Run(() => schematic.PasteAt(corner, new PasteOptions
        {
            ClearProps = true, Flags = BuildFlags.DryRun, Actor = options.Actor,
        }));
        Assert.True(result.Ok, result.Reason);
        Assert.Equal(0, result.PropsCleared);
        Assert.Empty(probe.Removals);
        Assert.NotNull(kiln.Run(() => Build.Prop(tree)));
        Assert.NotNull(kiln.Run(() => Build.Prop(prop)));
        Assert.Empty(kiln.Run(() => Build.History("player:95107")));
    }

    [Fact]
    public void Refused_or_missing_removals_never_invoke_removed_props_remove()
    {
        using var kiln = Start();
        using var probe = new RemovedPropsProbe();
        var items = new FakeJournalItems();
        var chestTpl = Guid.NewGuid();
        items.ContainerTemplates.Add(chestTpl);
        JournalItems.IO = items;

        var bakedChest = FakeBuildTable.SeedBakedProp(Baked(15, 7), chestTpl, TreePos, "Prop_Baked_Chest");
        items.Put(bakedChest, 0, new ItemId(0x1001), 5);

        // KeepFilledContainers refuses before native removal.
        var kept = kiln.Run(() => Build.TryRemoveProp(bakedChest,
            new BuildOptions { Journal = false, KeepFilledContainers = true }));
        Assert.Equal(PropRemoveRefusal.HoldsItems, kept.Refusal);
        Assert.Empty(probe.Removals);

        // BuildEditingEvent cancel refuses before native removal.
        var tree = FakeBuildTable.SeedBakedProp(Baked(15, 8), Guid.NewGuid(), TreePos);
        var canceled = kiln.Run(() =>
        {
            using var sub = Events.On<BuildEditingEvent>(e => e.Cancel());
            return Build.TryRemoveProp(tree, new BuildOptions { Journal = false });
        });
        Assert.Equal(PropRemoveRefusal.Canceled, canceled.Refusal);
        Assert.Empty(probe.Removals);

        // Missing entity returns NotFound before native removal.
        var missing = kiln.Run(() => Build.TryRemoveProp(Baked(15, 99), new BuildOptions { Journal = false }));
        Assert.Equal(PropRemoveRefusal.NotFound, missing.Refusal);
        Assert.Empty(probe.Removals);
    }

    [Fact]
    public async Task Undo_forgets_baked_removal_Redo_remembers_and_second_Undo_forgets_again()
    {
        using var kiln = Start();
        using var probe = new RemovedPropsProbe();
        const string owner = "player:95100";
        var tpl = Guid.NewGuid();
        var tree = FakeBuildTable.SeedBakedProp(Baked(22, 45), tpl, TreePos);

        Assert.True(kiln.Run(() => Build.RemoveProp(tree, Options(95100))));
        Assert.Empty(probe.Forgotten);
        Assert.Empty(probe.Remembered);

        var undo1 = await kiln.Run(() => Build.Undo(owner));
        Assert.True(undo1!.Complete, undo1.Reason);
        Assert.Equal(new[] { tree }, probe.Forgotten);
        Assert.Empty(probe.Remembered);

        var redo1 = await kiln.Run(() => Build.Redo(owner));
        Assert.True(redo1!.Complete, redo1.Reason);
        var rem = Assert.Single(probe.Remembered);
        Assert.Equal((tree, tpl, TreePos), rem);

        var undo2 = await kiln.Run(() => Build.Undo(owner));
        Assert.True(undo2!.Complete, undo2.Reason);
        Assert.Equal(new[] { tree, tree }, probe.Forgotten);
    }

    [Theory]
    [InlineData(BuildFlags.GameSave, 95101u)]
    [InlineData(BuildFlags.Transient, 95102u)]
    public async Task GameSave_and_Transient_removals_never_forget_or_remember_on_Undo_and_Redo(BuildFlags flags, uint actor)
    {
        using var kiln = Start();
        using var probe = new RemovedPropsProbe();
        var owner = $"player:{actor}";
        var tree = FakeBuildTable.SeedBakedProp(Baked(30, 11), Guid.NewGuid(), TreePos);

        Assert.True(kiln.Run(() => Build.RemoveProp(tree, Options(actor, flags))));
        var undo = await kiln.Run(() => Build.Undo(owner));
        Assert.True(undo!.Complete, undo.Reason);
        var redo = await kiln.Run(() => Build.Redo(owner));
        Assert.True(redo!.Complete, redo.Reason);

        Assert.Empty(probe.Forgotten);
        Assert.Empty(probe.Remembered);
    }

    [Fact]
    public async Task Dynamic_prop_removal_Undo_and_Redo_never_forget_or_remember()
    {
        using var kiln = Start();
        using var probe = new RemovedPropsProbe();
        const string owner = "player:95103";
        var dyn = kiln.Run(() => Build.PlaceProp(Guid.NewGuid(), TreePos, options: new BuildOptions { Journal = false }));
        Assert.False(RemovedPropsNative.IsBakedSceneEntity(dyn));

        Assert.True(kiln.Run(() => Build.RemoveProp(dyn, Options(95103))));
        Assert.True((await kiln.Run(() => Build.Undo(owner)))!.Complete);
        Assert.True((await kiln.Run(() => Build.Redo(owner)))!.Complete);

        Assert.Empty(probe.Forgotten);
        Assert.Empty(probe.Remembered);
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task Undo_does_not_duplicate_a_released_tree_that_returned_under_a_new_generation(bool afterRedo)
    {
        using var kiln = Start();
        using var probe = new RemovedPropsProbe();
        const string owner = "player:95105";
        var tpl = Guid.NewGuid();
        var tree = FakeBuildTable.SeedBakedProp(Baked(22, 17), tpl, TreePos);
        Assert.True(kiln.Run(() => Build.RemoveProp(tree, Options(95105))));
        if (afterRedo)
        {
            Assert.True((await kiln.Run(() => Build.Undo(owner)))!.Complete);
            Assert.True((await kiln.Run(() => Build.Redo(owner)))!.Complete);
            probe.Forgotten.Clear();
        }
        var returned = FakeBuildTable.SeedBakedProp(Baked(22, 17, 2), tpl, TreePos);
        var undo = await kiln.Run(() => Build.Undo(owner));
        Assert.False(undo!.Complete);
        Assert.Equal(0, undo.PropsRestored);
        Assert.Empty(probe.Forgotten);
        Assert.NotNull(kiln.Run(() => Build.Prop(returned)));
    }

    [Fact]
    public async Task New_session_has_no_undo_for_the_last_world()
    {
        using var probe = new RemovedPropsProbe();
        const string owner = "player:95106";
        using (var first = Start())
        {
            var tree = FakeBuildTable.SeedBakedProp(Baked(22, 18), Guid.NewGuid(), TreePos);
            Assert.True(first.Run(() => Build.RemoveProp(tree, Options(95106))));
            Assert.Single(first.Run(() => Build.History(owner)));
            first.Stop();
        }
        using var next = Start();
        Assert.Null(await next.Run(() => Build.Undo(owner)));
        Assert.Empty(probe.Forgotten);
    }

    [Theory]
    [InlineData(BuildFlags.None, 95108u)]
    [InlineData(BuildFlags.GameSave, 95111u)]
    [InlineData(BuildFlags.Transient, 95112u)]
    public async Task A_returned_original_retires_only_its_live_copy_even_after_eviction(BuildFlags flags, uint actor)
    {
        using var kiln = Start();
        using var probe = new RemovedPropsProbe();
        var owner = $"player:{actor}";
        var template = Guid.NewGuid();
        var tree = FakeBuildTable.SeedBakedProp(Baked(17, 2), template, TreePos);
        var neighbor = kiln.Run(() => Build.PlaceProp(template, TreePos, options: new BuildOptions { Journal = false }));
        Assert.True(kiln.Run(() => Build.RemoveProp(tree, Options(actor, flags))));
        Assert.Equal(1, (await kiln.Run(() => Build.Undo(owner)))!.PropsRestored);
        var copy = FakeBuildTable.LastPlaced;
        kiln.Run(() => Build.ConfigureHistory(new BuildHistoryDepth { Entries = 0 }, owner));
        Assert.Empty(kiln.Run(() => Build.RedoHistory(owner)));
        kiln.Step(2); // still suppressed in a base or by the game's destruction state
        Assert.NotNull(kiln.Run(() => Build.Prop(copy)));
        probe.Live = Baked(17, 2, 3);
        kiln.Step(1); // identity published, other reads have not caught up
        Assert.NotNull(kiln.Run(() => Build.Prop(copy)));
        FakeBuildTable.SeedBakedProp(probe.Live, template, TreePos);
        probe.Busy = true;
        kiln.Step(1);
        Assert.NotNull(kiln.Run(() => Build.Prop(copy)));
        probe.Busy = false;
        kiln.Step(2);
        Assert.Null(kiln.Run(() => Build.Prop(copy)));
        Assert.NotNull(kiln.Run(() => Build.Prop(probe.Live)));
        Assert.NotNull(kiln.Run(() => Build.Prop(neighbor)));
        Assert.Equal((copy.Value, (uint)BuildFlags.GameSave), (probe.Removals.Last().Entity, probe.Removals.Last().Flags));
        Assert.Empty(probe.Remembered);
    }

    [Theory]
    [InlineData("gone")]
    [InlineData("reused")]
    [InlineData("moved")]
    [InlineData("different template")]
    [InlineData("original moved")]
    [InlineData("original changed")]
    [InlineData("filled")]
    [InlineData("no incarnation")]
    public async Task The_copy_cleanup_leaves_an_unverified_or_changed_prop_alone(string change)
    {
        using var kiln = Start();
        using var probe = new RemovedPropsProbe();
        if (change == "no incarnation") probe.Stamp = 0;
        var tpl = Guid.NewGuid();
        var tree = FakeBuildTable.SeedBakedProp(Baked(33, 51), tpl, TreePos);
        Assert.True(kiln.Run(() => Build.RemoveProp(tree, Options(95109))));
        Assert.Equal(1, (await kiln.Run(() => Build.Undo("player:95109")))!.PropsRestored);
        var copy = FakeBuildTable.LastPlaced;
        if (change == "gone")
        {
            FakeBuildTable.RemovePropDirect(copy.Value);
            probe.Stamp = 0;
            kiln.Step(1);
            probe.Stamp = 71;
            FakeBuildTable.SeedBakedProp(copy, tpl, TreePos);
        }
        if (change == "reused") probe.Stamp++;
        if (change == "moved") FakeBuildTable.MoveProp(copy);
        if (change == "different template") FakeBuildTable.SeedBakedProp(copy, Guid.NewGuid(), TreePos);
        if (change == "filled")
        {
            var items = (FakeJournalItems)JournalItems.IO;
            items.ContainerTemplates.Add(tpl);
            items.Put(copy, 0, new ItemId(1), 3);
        }
        probe.Live = FakeBuildTable.SeedBakedProp(Baked(33, 51, 0), change == "original changed" ? Guid.NewGuid() : tpl, TreePos);
        if (change == "original moved") FakeBuildTable.MoveProp(probe.Live);
        kiln.Step(2);
        Assert.Single(probe.Removals);
        Assert.NotNull(kiln.Run(() => Build.Prop(copy)));
        Assert.NotNull(kiln.Run(() => Build.Prop(probe.Live)));
        if (change == "reused")
        {
            var redo = await kiln.Run(() => Build.Redo("player:95109"));
            Assert.False(redo!.Complete);
            Assert.NotNull(kiln.Run(() => Build.Prop(copy)));
        }
    }

    [Fact]
    public void The_watch_rotates_through_large_undos_with_bounded_work_per_tick()
    {
        using var kiln = Start();
        using var probe = new RemovedPropsProbe();
        var tree = FakeBuildTable.SeedBakedProp(Baked(8, 12), Guid.NewGuid(), TreePos);
        kiln.Run(() =>
        {
            var source = new BakedSource(Build.Prop(tree)!, true);
            for (uint i = 0; i < 100; i++) new RestoredCopy(new EntityId(5000 + i), source).Watch();
        });
        kiln.Step(1);
        Assert.Equal(64, probe.Probes);
        probe.Stamp = 0; // every copy is gone
        kiln.Step(3);
        Assert.Equal(164, probe.Probes);
    }

    [Fact]
    public async Task Redo_cancels_the_watch_and_a_new_world_has_none()
    {
        using var probe = new RemovedPropsProbe();
        using (var first = Start())
        {
            var tree = FakeBuildTable.SeedBakedProp(Baked(8, 12), Guid.NewGuid(), TreePos);
            Assert.True(first.Run(() => Build.RemoveProp(tree, Options(95110))));
            Assert.Equal(1, (await first.Run(() => Build.Undo("player:95110")))!.PropsRestored);
            Assert.Equal(1, (await first.Run(() => Build.Redo("player:95110")))!.PropsRemoved);
            probe.Probes = 0;
            first.Step(2);
            Assert.Equal(0, probe.Probes);
            Assert.Equal(1, (await first.Run(() => Build.Undo("player:95110")))!.PropsRestored);
            first.Step(1);
            Assert.True(probe.Probes > 0);
            first.Stop();
        }
        probe.Probes = 0;
        using var next = Start();
        next.Step(2);
        Assert.Equal(0, probe.Probes);
    }

    [Fact]
    public async Task Transaction_preserving_multiple_baked_removals_forgets_and_remembers_all()
    {
        using var kiln = Start();
        using var probe = new RemovedPropsProbe();
        const string owner = "player:95104";
        var tplA = Guid.NewGuid();
        var tplB = Guid.NewGuid();
        var posA = new WorldPosition(10, 50, 20);
        var posB = new WorldPosition(14, 50, 26);
        var treeA = FakeBuildTable.SeedBakedProp(Baked(40, 1), tplA, posA);
        var treeB = FakeBuildTable.SeedBakedProp(Baked(40, 2), tplB, posB);

        kiln.Run(() =>
        {
            using var tx = Build.BeginTransaction(Options(95104));
            Assert.True(Build.RemoveProp(treeA, tx.Options));
            Assert.True(Build.RemoveProp(treeB, tx.Options));
            Assert.NotEqual(0L, tx.Commit());
        });

        var undo = await kiln.Run(() => Build.Undo(owner));
        Assert.True(undo!.Complete, undo.Reason);
        Assert.Equal(new[] { treeA, treeB }, probe.Forgotten);

        var redo = await kiln.Run(() => Build.Redo(owner));
        Assert.True(redo!.Complete, redo.Reason);
        Assert.Equal(2, probe.Remembered.Count);
        Assert.Contains((treeA, tplA, posA), probe.Remembered);
        Assert.Contains((treeB, tplB, posB), probe.Remembered);
    }
}
