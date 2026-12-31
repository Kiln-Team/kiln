// SPDX-License-Identifier: MIT
using Kiln;
using Kiln.TestKit;
using Xunit;

namespace TerrainTests;

// Since 1.0.2: Build.Release and Build.ReleaseWith forget the kept 16 m chunks of the calling mod, not those of every mod in the
// box. The store itself is tested natively (native/services/build/tests/regions_test.cpp); here is which mod and which flag
// the managed calls name, over the fake kiln.build table (FakeBuildTable.KeeperRows), and what they answer.
[Collection(nameof(BuildGuardTests))]
public sealed class BuildReleaseOwnerTests : IDisposable
{
    private static readonly CellBox Here = new(64, 104, 64, 2, 1, 1);   // chunk 2, 3, 2
    private static readonly CellBox Both = new(64, 104, 64, 40, 1, 1);  // chunks 2 and 3, 3, 2
    private static readonly (int, int, int) First = (2, 3, 2), Second = (3, 3, 2);

    public void Dispose() => FakeBuildTable.KeeperRows(false);

    private static (KilnHarness Kiln, ModHandle A, ModHandle B) Start(bool keepers = true)
    {
        FakeBuildTable.Use();
        FakeBuildTable.KeeperRows(keepers);
        var kiln = new KilnHarness();
        var a = kiln.Load<TerrainFixture>(new ModManifest("release-a"));
        var b = kiln.Load<TerrainFixture>(new ModManifest("release-b"));
        kiln.Step(2);
        FakeBuildTable.Reset();
        return (kiln, a, b);
    }

    [Fact]
    public void A_release_leaves_the_chunk_another_mod_keeps()
    {
        var (kiln, a, b) = Start();
        using var _ = kiln;
        kiln.As(a, () => Build.Keep(Here));
        Assert.Equal(["release-a"], FakeBuildTable.Keepers[First]);

        Assert.Equal(0, kiln.As(b, () => Build.Release(Here)));
        var with = kiln.As(b, () => Build.ReleaseWith(Here, new BuildOptions()));
        Assert.Equal((true, 0L, 1L), (with.Ok, with.Chunks, with.KeptByOthers));
        Assert.Equal(["release-a"], FakeBuildTable.Keepers[First]);

        var own = kiln.As(a, () => Build.ReleaseWith(Here, new BuildOptions()));
        Assert.Equal((true, 1L, 0L), (own.Ok, own.Chunks, own.KeptByOthers));
        Assert.Empty(FakeBuildTable.Keepers);
    }

    [Fact]
    public void An_edit_keeps_its_chunk_for_the_mod_that_made_it_until_the_last_mod_releases_it()
    {
        var (kiln, a, b) = Start();
        using var _ = kiln;
        Assert.True(kiln.As(a, () => Build.Write(Here, [Voxel.Of(2), Voxel.Of(2)])).Changed);
        Assert.True(kiln.As(b, () => Build.Write(Here, [Voxel.Of(3), Voxel.Of(3)])).Changed);
        Assert.Equal(["release-a", "release-b"], FakeBuildTable.Keepers[First]);

        Assert.Equal(0, kiln.As(a, () => Build.Release(Here)));
        Assert.Equal(["release-b"], FakeBuildTable.Keepers[First]);
        Assert.Equal(1, kiln.As(b, () => Build.Release(Here)));
        Assert.Empty(FakeBuildTable.Keepers);
    }

    [Fact]
    public void A_jobs_edit_is_its_mods_too()
    {
        var (kiln, a, b) = Start();
        using var _ = kiln;
        var job = kiln.As(a, () => Build.StartJob(Here, (_, _) => Voxel.Of(4)));
        kiln.StepUntil(() => job.Completed.IsCompleted, 40);
        Assert.True(job.Completed.Result.Succeeded, job.Completed.Result.Reason);
        Assert.Equal(["release-a"], FakeBuildTable.Keepers[First]);
        Assert.Equal(0, kiln.As(b, () => Build.Release(Here)));
        Assert.Equal(1, kiln.As(a, () => Build.Release(Here)));
    }

    [Fact]
    public void Kilns_own_edits_are_not_a_mods_to_release_and_a_chunk_from_before_is_anyones()
    {
        var (kiln, a, _) = Start();
        using var kit = kiln;
        kiln.Run(() => Build.Keep(Here));  // no mod on the thread: Kiln's own tools and rules
        FakeBuildTable.Keepers[Second] = [""];
        var r = kiln.As(a, () => Build.ReleaseWith(Both, new BuildOptions()));
        Assert.Equal((1L, 1L), (r.Chunks, r.KeptByOthers));
        Assert.Equal(["kiln"], FakeBuildTable.Keepers[First]);
        Assert.False(FakeBuildTable.Keepers.ContainsKey(Second));
    }

    [Fact]
    public void A_release_for_every_mod_drops_them_all_and_only_ReleaseWith_can_ask_for_it()
    {
        var (kiln, a, b) = Start();
        using var _ = kiln;
        kiln.As(a, () => Build.Keep(Both));
        kiln.As(b, () => Build.Keep(Here));
        var everyMod = new BuildOptions { ReleaseForEveryMod = true };

        // a dry run and a refusal release nothing, for every mod neither
        var calls = FakeBuildTable.ReleaseCalls;
        var dry = kiln.As(b, () => Build.ReleaseWith(Both, new BuildOptions { ReleaseForEveryMod = true, Flags = BuildFlags.DryRun }));
        Assert.Equal((BuildRefusal.DryRun, 0L, 0L), (dry.Refusal, dry.Chunks, dry.KeptByOthers));
        using (var zones = new TestZones { Always = 5 })
        {
            var refused = kiln.As(b, () => Build.ReleaseWith(Both,
                new BuildOptions { ReleaseForEveryMod = true, Flags = BuildFlags.RespectZones, Actor = new(95301) }));
            Assert.Equal((BuildRefusal.Zone, 5u, 0L, 0L), (refused.Refusal, refused.Zone, refused.Chunks, refused.KeptByOthers));
        }
        Assert.Equal(calls, FakeBuildTable.ReleaseCalls);
        Assert.Equal(2, FakeBuildTable.Keepers.Count);

        var all = kiln.As(b, () => Build.ReleaseWith(Both, everyMod));
        Assert.Equal((true, 2L, 0L), (all.Ok, all.Chunks, all.KeptByOthers));
        Assert.Empty(FakeBuildTable.Keepers);
    }

    [Fact]
    public void An_older_kiln_build_releases_as_it_did()
    {
        var (kiln, a, _) = Start(keepers: false);  // no keep_for and release_for in the table
        using var kit = kiln;
        var r = kiln.As(a, () => Build.ReleaseWith(Here, new BuildOptions()));
        Assert.Equal((true, 3L, 0L), (r.Ok, r.Chunks, r.KeptByOthers));  // the fake's release always says 3
        Assert.Equal(3, kiln.As(a, () => Build.Release(Here)));
    }

    [Fact]
    public unsafe void The_tables_match_the_native_header()
    {
        BuildNative.TableOwned t;
        Assert.Equal(296, sizeof(BuildNative.TableOwned));
        Assert.Equal(280, (byte*)&t.KeepFor - (byte*)&t);
        Assert.Equal(288, (byte*)&t.ReleaseFor - (byte*)&t);
    }
}
