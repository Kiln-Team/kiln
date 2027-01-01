// SPDX-License-Identifier: MIT
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Xunit;

namespace Kiln.Rules.Tests;

public unsafe class CreativeHostTests
{
    private static uint _role, _player;
    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int State(void* ptr)
    {
        var p = (uint*)ptr;
        p[1] = 1;
        p[2] = _role;
        p[4] = _player;
        p[5] = _player == 0 ? 0u : 1u;
        return 0;
    }

    private static readonly EntityId Host = new(1), Joiner = new(2);

    // A player's report (1.0.5-beta.1): their own solo world, a 400 m reveal kept for it. At the load the server half
    // answered the host's own game before that game knew its character, without the permission.
    [Fact]
    public void TheHostHasThePermissionBeforeItsCharacterIsKnown()
    {
        var drain = typeof(CreativeNet).GetMethod("Drain", BindingFlags.NonPublic | BindingFlags.Static)!;
        using var game = new KeptReveal(role: 2, (Host, 0x80));  // 0x80: machine slot 0, the hosting game's own
        _player = 0;
        game.Receive(CreativeServer.StateOf(Host));  // what goes to the host's game over its connection
        Assert.Empty(game.Notes);
        Assert.Equal(2, CreativeMap.Choice);

        _player = Host.Value;
        drain.Invoke(null, null);  // the host's state, once the character is known
        Assert.Empty(game.Notes);
        Assert.Equal(2, CreativeMap.Choice);
    }

    [Fact]
    public void AJoinedPlayerWithoutThePermissionIsStillToldOnce()
    {
        CreativeStateMsg sent;
        using (new KeptReveal(role: 2, (Host, 0x80), (Joiner, 0x81)))
        {
            _player = 0;  // also while the host's own character is not known yet
            sent = CreativeServer.StateOf(Joiner);
        }
        Assert.Equal(CreativeAccess.None, sent.Access & CreativeAccess.Admin);

        using var joined = new KeptReveal(role: 3);
        _player = Joiner.Value;
        joined.Receive(sent);
        joined.Receive(sent);
        Assert.Single(joined.Notes);
        Assert.Equal(CreativeMap.HeldReason.Permission, CreativeMap.Held);
        Assert.Equal(0, CreativeMap.Choice);
    }

    // A game with a 400 m reveal kept for the world it loads: kiln.client faked (role, _player), and the server's
    // connections as kiln.net keeps them.
    private sealed class KeptReveal : IDisposable
    {
        private static readonly CreativePlace Place = new("solo-world", Guid.Parse("33333333-3333-3333-3333-333333333333"));
        private readonly FieldInfo _client = typeof(Client).GetField("_table", BindingFlags.NonPublic | BindingFlags.Static)!;
        private readonly FieldInfo _peers = typeof(Network).Assembly.GetType("Kiln.NetEngine", throwOnError: true)!
            .GetField("_serverSnapshot", BindingFlags.NonPublic | BindingFlags.Static)!;
        private readonly object? _clientBefore, _peersBefore;
        private readonly byte* _table = (byte*)NativeMemory.AllocZeroed(256);
        private readonly string _dir = Path.Combine(Path.GetTempPath(), "kiln-map-" + Guid.NewGuid().ToString("N"));

        public List<string> Notes { get; } = new();

        public KeptReveal(uint role, params (EntityId Player, uint Peer)[] peers)
        {
            CreativeNet.WorldClosed();
            CreativeMenu.OnDisconnected();
            _role = role;
            _clientBefore = _client.GetValue(null);
            *(delegate* unmanaged[Cdecl]<void*, int>*)(_table + 8) = &State;
            _client.SetValue(null, Pointer.Box(_table, _client.FieldType));
            _peersBefore = _peers.GetValue(null);
            _peers.SetValue(null, peers.Select(p => Peer(p.Peer, p.Player)).ToArray());

            CreativeMap.Book = new CreativeMapBook(() => Path.Combine(_dir, CreativeMapBook.FileName));
            CreativeMap.HookProbe = () => true;
            CreativeMap.HookCall = (_, _) => 0;
            CreativeMap.NoteSink = Notes.Add;
            CreativeMap.ReportSink = (_, _) => { };
            CreativeMap.Book.Pending.GetAwaiter().GetResult();
            Assert.Null(CreativeMap.Book.MarkWarned());
            Assert.Null(CreativeMap.Book.Put(Place, 2));
        }

        private static NetPeer Peer(uint id, EntityId player)
        {
            var p = (NetPeer)Activator.CreateInstance(typeof(NetPeer), BindingFlags.NonPublic | BindingFlags.Instance, null, [id], null)!;
            typeof(NetPeer).GetProperty(nameof(NetPeer.Player))!.SetValue(p, player);
            typeof(NetPeer).GetProperty(nameof(NetPeer.State))!.SetValue(p, NetPeerState.Ready);
            return p;
        }

        // the server's messages as the game gets them: the place goes before every state
        public void Receive(CreativeStateMsg state)
        {
            CreativeMap.OnPlace(Place);
            CreativeMenu.OnState(state);
        }

        public void Dispose()
        {
            CreativeNet.WorldClosed();
            CreativeMenu.OnDisconnected();
            CreativeMap.Book.Pending.GetAwaiter().GetResult();
            CreativeMap.HookProbe = null;
            CreativeMap.HookCall = null;
            CreativeMap.NoteSink = null;
            CreativeMap.ReportSink = null;
            CreativeMap.Book = new CreativeMapBook(() => null);
            _client.SetValue(null, _clientBefore);
            _peers.SetValue(null, _peersBefore);
            NativeMemory.Free(_table);
            try { Directory.Delete(_dir, true); } catch (IOException) { }
        }
    }

    [Theory]
    [InlineData(2u, true)] // offline and co-op use Hosting
    [InlineData(3u, false)]
    public void LateLocalPlayerRefreshesOnlyTheHostsMenu(uint role, bool admin)
    {
        var field = typeof(Client).GetField("_table", BindingFlags.NonPublic | BindingFlags.Static)!;
        var previous = field.GetValue(null);
        var table = (byte*)NativeMemory.AllocZeroed(256);
        *(delegate* unmanaged[Cdecl]<void*, int>*)(table + 8) = &State;
        field.SetValue(null, Pointer.Box(table, field.FieldType));
        var state = typeof(CreativeMenu).GetField("_state", BindingFlags.NonPublic | BindingFlags.Static)!;
        var drain = typeof(CreativeNet).GetMethod("Drain", BindingFlags.NonPublic | BindingFlags.Static)!;
        try
        {
            CreativeNet.WorldClosed();
            CreativeMenu.OnDisconnected();
            _role = role;
            _player = 0;
            drain.Invoke(null, null);
            Assert.Null(state.GetValue(null));
            _player = 1;
            drain.Invoke(null, null);
            var message = (CreativeStateMsg?)state.GetValue(null);
            Assert.Equal(admin, message.HasValue && (message.Value.Access & CreativeAccess.Admin) != 0);
            if (admin)
            {
                Assert.False((message!.Value.Access & CreativeAccess.On) != 0);
                CreativeNet.WorldClosed();
                CreativeMenu.OnDisconnected();
                drain.Invoke(null, null);
                Assert.NotNull(state.GetValue(null)); // same entity in a new world
            }
        }
        finally
        {
            field.SetValue(null, previous);
            NativeMemory.Free(table);
            CreativeNet.WorldClosed();
            CreativeMenu.OnDisconnected();
        }
    }
}
