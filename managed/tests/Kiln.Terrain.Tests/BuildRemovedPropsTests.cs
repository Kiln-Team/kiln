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

        public RemovedPropsProbe()
        {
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
