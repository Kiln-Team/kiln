// SPDX-License-Identifier: MIT
using Kiln;
using Kiln.TestKit;
using Xunit;

namespace QueriesTests;

public sealed class ClientRayTests
{
    private static readonly WorldPosition Start = new(3, 8, 5), Down = new(0, -2, 0);
    private static readonly FakeClientProp Log = new(new(2, 1, 4), new(4, 3, 6), new(3000));

    [Fact]
    public void Empty_space_and_missing_data_are_different()
    {
        using var kiln = new KilnHarness();
        kiln.Step(2);
        ClientRayReading Ask() => kiln.Run(() => Queries.RaycastClient(Start, Down, 10));
        Assert.True(kiln.Run(() => Queries.ClientRayAvailable));
        var unknown = Ask();
        Assert.False(unknown.Ok || unknown.Free || unknown.Hit);
        Assert.Equal("NotLoaded", unknown.Reason);
        Assert.Null(unknown.Height);
        kiln.Queries.ClientRayReady = true;
        var clear = Ask();
        Assert.True(clear.Ok && clear.Free);
        Assert.Null(clear.Reason);
        Assert.Null(clear.Height);
        Assert.Equal(10, clear.Distance);
        Assert.Equal(new WorldPosition(3, -2, 5), clear.Position);
        kiln.Queries.ClientGround = 1;
        var ground = Ask();
        Assert.Equal(ClientRayMask.World, ground.Layer);
        Assert.Equal(1d, ground.Height);
        Assert.Equal(7, ground.Distance);
        Assert.Equal(new WorldPosition(0, 1, 0), ground.Normal);
        kiln.Queries.ClientGround = null;
        Assert.True(Ask().Free);
    }

    [Fact]
    public void The_nearest_allowed_surface_wins_and_the_batch_keeps_order()
    {
        using var kiln = new KilnHarness();
        kiln.Queries.ClientRayReady = true;
        kiln.Queries.ClientGround = 1;
        kiln.Queries.ClientProps =
        [
            Log,
            new(new(2, 3, 4), new(4, 4, 6), new(5000), Moving: true),
            new(new(2, 4, 4), new(4, 5, 6), new(16)), // player ID
            new(new(2, 5, 4), new(4, 6, 6), new(2000), Moving: true),
        ];
        kiln.Step(2);
        Assert.Equal(new EntityId(2000), kiln.Run(() => Queries.RaycastClient(Start, Down, 8)).Entity);
        Assert.Equal(new EntityId(16), kiln.Run(() => Queries.RaycastClient(Start, Down, 8, exclude: new(2000))).Entity);
        Assert.Equal(ClientRayMask.World, kiln.Run(() => Queries.RaycastClient(Start, Down, 8, ClientRayMask.World)).Layer);
        Assert.True(kiln.Run(() => Queries.RaycastClient(Start, Down, 8, ClientRayMask.Solid, Log.Entity, true)).Free);
        ClientRay[] rays = [ClientRay.Down(Start, 8), ClientRay.Down(new(8, 8, 5), 8), ClientRay.Down(Start, 1),
            new(new(0, 2, 5), new(3, 0, 0), 10)];
        var results = new ClientRayReading[rays.Length];
        kiln.Run(() => Queries.RaycastClientBatch(rays, results, exclude: new(2000), staticOnly: true));
        Assert.True(results[0].Hit);
        Assert.Equal(ClientRayMask.Solid, results[0].Layer);
        Assert.Equal(Log.Entity, results[0].Entity);
        Assert.Equal(3d, results[0].Height);
        Assert.Equal(5, results[0].Distance);
        Assert.Equal(ClientRayMask.World, results[1].Layer);
        Assert.True(results[2].Free);
        Assert.Equal(new WorldPosition(-1, 0, 0), results[3].Normal);
        Assert.Equal(2, results[3].Distance);
        Assert.Empty(kiln.Queries.Rays);
    }

    [Fact]
    public void Reused_batches_do_not_allocate_per_frame_even_when_the_scene_is_missing()
    {
        using var kiln = new KilnHarness();
        kiln.Queries.ClientProps = [Log];
        kiln.Step(2);
        ClientRay[] rays = new ClientRay[8];
        Array.Fill(rays, ClientRay.Down(Start, 8));
        var results = new ClientRayReading[8];
        kiln.Run(() =>
        {
            foreach (bool ready in new[] { false, true })
            {
                kiln.Queries.ClientRayReady = ready;
                Queries.RaycastClientBatch(rays, results, staticOnly: true);
                Assert.Equal(ready, results[7].Hit);
                var before = GC.GetAllocatedBytesForCurrentThread();
                for (int frame = 0; frame < 400; frame++)
                    Queries.RaycastClientBatch(rays, results, staticOnly: true);
                Assert.InRange(GC.GetAllocatedBytesForCurrentThread() - before, 0, 4096);
            }
        });
    }

    [Fact]
    public unsafe void Limits_and_the_old_table_are_checked_before_entering_the_game()
    {
        Assert.Equal(248, sizeof(QueriesNative.ClientRayTail));
        Assert.Equal(88, sizeof(QueriesNative.ClientRayResult));
        using var kiln = new KilnHarness();
        kiln.Step(2);
        Assert.Throws<ArgumentException>(() => Queries.RaycastClient(Start, default, 2));
        Assert.Throws<ArgumentException>(() => Queries.RaycastClient(Start, Down, double.NaN));
        Assert.Throws<ArgumentException>(() => Queries.RaycastClient(Start, Down, 65));
        Assert.Throws<ArgumentOutOfRangeException>(() => Queries.RaycastClient(Start, Down, 1, ClientRayMask.None));
        Assert.Throws<ArgumentException>(() => Queries.RaycastClientBatch(new ClientRay[17], new ClientRayReading[17]));
        Assert.Throws<ArgumentException>(() => Queries.RaycastClientBatch(new ClientRay[2], new ClientRayReading[1]));
        Assert.Throws<ArgumentException>(() => kiln.Queries.ClientProps = [new(default, default)]);
        var header = &QueriesNative.T->Header;
        var size = header->Size;
        header->Size = 240;
        try
        {
            Assert.False(kiln.Run(() => Queries.ClientRayAvailable));
            Assert.Equal("queries.client_ray", Assert.Throws<KilnUnavailableException>(() =>
                kiln.Run(() => Queries.RaycastClient(Start, Down, 2))).Capability);
            Assert.NotNull(kiln.Run(Queries.RayUsage));
        }
        finally { header->Size = size; }
    }
}
