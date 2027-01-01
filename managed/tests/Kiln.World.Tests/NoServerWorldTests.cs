// SPDX-License-Identifier: MIT
// What a call of the server world's says where none runs: on a joined client the mods tick on the game's main thread, so
// "wrong thread" would send an author looking for the wrong fault.
using Xunit;

namespace Kiln.WorldTests;

[Collection("kiln.world backend")]
public sealed class NoServerWorldTests
{
    private sealed class Side(bool tick, bool server) : IKilnBackend
    {
        public string Version => "test";
        public bool IsTickThread => tick;
        public bool OnServerWorldThread => server;
        public bool HasFeature(string name) => false;
        public void Log(ulong owner, LogLevel level, string text) { }
        public nint Service(string name, uint minVersion) => 0;
    }

    private static string Says(bool tick, bool server)
    {
        var old = Backend.Current;
        Backend.Current = new Side(tick, server);
        try
        {
            return WorldNative.Describe(WorldNative.WrongThread);
        }
        finally
        {
            Backend.Current = old;
        }
    }

    [Fact]
    public void A_joined_client_is_told_that_no_server_world_runs_and_what_to_write()
    {
        var text = Says(tick: true, server: false);
        Assert.StartsWith("no server world runs here", text);
        Assert.Contains("if (Mods.Side != ModSide.Server && !Game.IsHost) return;", text);
    }

    [Fact]
    public void Another_thread_is_still_the_wrong_thread()
    {
        Assert.Equal("not on the tick thread", Says(tick: false, server: false));
        Assert.Equal("not on the tick thread", Says(tick: true, server: true));
    }
}
