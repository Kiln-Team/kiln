// SPDX-License-Identifier: MIT
// Build.RemoveProp and TryRemoveProp with BuildFlags.RespectZones (since 0.2.0-dev.33.45; before, they ignored it). The
// zones are the test's own, behind Build.OfflineSiteDenial.
using Kiln;
using Kiln.TestKit;
using Xunit;

namespace TerrainTests;

[Collection(nameof(BuildGuardTests))]
public sealed class BuildRemoveZoneTests : IDisposable
{
    private readonly KilnHarness _kiln;
    private readonly List<(EntityId Actor, WorldPosition Low, WorldPosition High, GameplayActions Actions)> _asked = [];
    private uint _answer;

    public BuildRemoveZoneTests()
    {
        FakeBuildTable.Use();
        _kiln = new KilnHarness(); _kiln.Step(2); FakeBuildTable.Reset();
        Build.OfflineSiteDenial = (actor, low, high, actions) => { _asked.Add((actor, low, high, actions)); return _answer; };
    }

    public void Dispose()
    {
        Build.OfflineSiteDenial = null;
        _kiln.Dispose();
    }

    // actor 95222: Build's history lives for the process
    [Fact]
    public void RemoveProp_with_RespectZones_asks_for_breaking_and_leaves_a_protected_prop()
    {
        var prop = _kiln.Run(() => Build.PlaceProp(Guid.NewGuid(), new WorldPosition(60.25, 52.25, 60.25),
            options: new BuildOptions { Journal = false }));
        var options = new BuildOptions { Actor = new(95222), Flags = BuildFlags.RespectZones };
        _asked.Clear();
        _answer = 3;

        var refused = _kiln.Run(() => Build.TryRemoveProp(prop, options));
        Assert.Equal((false, PropRemoveRefusal.Zone, 3u), (refused.Ok, refused.Refusal, refused.Zone));
        Assert.Contains("zone 3", refused.Reason);
        Assert.False(_kiln.Run(() => Build.RemoveProp(prop, options)));
        Assert.NotNull(_kiln.Run(() => Build.Prop(prop)));
        Assert.Empty(Build.History("player:95222"));
        var q = _asked[0];
        Assert.Equal((new EntityId(95222), GameplayActions.Break), (q.Actor, q.Actions));
        Assert.Equal((59.76, 60.74), (Math.Round(q.Low.X, 6), Math.Round(q.High.X, 6)));

        _asked.Clear();
        _kiln.Run(() =>
        {
            using var on = Events.On<BuildEditingEvent>(e => e.Canceled = true);
            Assert.Equal(PropRemoveRefusal.Canceled, Build.TryRemoveProp(prop, options).Refusal);
        });
        Assert.Empty(_asked);  // asked after the editing event, as the other edits are

        _answer = uint.MaxValue;
        var unknown = _kiln.Run(() => Build.TryRemoveProp(prop, options));
        Assert.Equal((PropRemoveRefusal.Zone, uint.MaxValue), (unknown.Refusal, unknown.Zone));
        Assert.Contains("could not be checked", unknown.Reason);

        // without the flag nothing is asked and the prop goes, as before
        _asked.Clear();
        Assert.True(_kiln.Run(() => Build.RemoveProp(prop, new BuildOptions { Actor = new(95222) })));
        Assert.Empty(_asked);
    }

    [Fact]
    public void RemoveProp_with_RespectZones_goes_ahead_where_no_zone_denies_it()
    {
        var prop = _kiln.Run(() => Build.PlaceProp(Guid.NewGuid(), new WorldPosition(60.25, 52.25, 60.25),
            options: new BuildOptions { Journal = false }));
        Assert.True(_kiln.Run(() => Build.RemoveProp(prop, new BuildOptions { Actor = new(95223), Flags = BuildFlags.RespectZones })));
        Assert.Null(_kiln.Run(() => Build.Prop(prop)));
    }
}
