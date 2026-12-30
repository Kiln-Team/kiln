// SPDX-License-Identifier: MIT
// Holding proved Kiln peers through HELLO when a mod subscribes to NetClientHandshakeEvent:
// server-only pack, client-only pack, version mismatch, equal sets, late HELLO, and ordinary vanilla clients.
using System.Collections.Concurrent;
using Xunit;

namespace Kiln.Network.Tests;

[Collection(nameof(SteamGuardRelayTests))]
public sealed class HandshakeAdmissionHoldTests : IDisposable
{
    private const uint Peer = 0x201;
    private readonly AdmissionTests.FakeGate _gate = new();
    private readonly Loop _loop = new();
    private readonly bool _modsLoaded = Lifecycle.ModsLoaded;

    private sealed class Loop : INetTransport
    {
        public readonly ConcurrentQueue<(uint To, byte[] Frame)> Sent = new();
        public uint PeerFlags = NetNative.PeerProved | NetNative.PeerHeld;

        public int Send(uint peer, byte[] frame)
        {
            Sent.Enqueue((peer, frame));
            return NetNative.Ok;
        }

        public NetNative.Status Status() => new() { Roles = NetNative.RoleServer, MaxFrame = 1200 };
        public NetNative.PeerInfo? Info(uint peer) => new NetNative.PeerInfo { Peer = peer, Flags = peer == Peer ? PeerFlags : 0 };
        public int Kick(uint peer, uint reason) => NetNative.Ok;
    }

    public HandshakeAdmissionHoldTests()
    {
        NetNative.TestTransport = _loop;
        NetEngine.TestServerRole = true;
        NetAdmission.ResetForTests();
        NetAdmission.TestGate = _gate;
        NetEngine.UseConfigForTests(new NetworkConfig { ModSync = ModSyncPolicy.Warn, ModSyncStated = true, Advertise = false });
        Lifecycle.ModsLoaded = true;
    }

    public void Dispose()
    {
        NetEngine.OnPeer(Peer, false);
        NetAdmission.ResetForTests();
        NetAdmission.TestGate = null;
        NetEngine.UseConfigForTests(new NetworkConfig());
        NetNative.TestTransport = null;
        NetEngine.TestServerRole = null;
        Lifecycle.ModsLoaded = _modsLoaded;
    }

    private string? LastReject() => _loop.Sent
        .Where(s => s.To == Peer && Wire.TryHeader(s.Frame, out var t) && t == Wire.Type.Reject)
        .Select(s => Wire.DecodeReject(s.Frame).Reason)
        .LastOrDefault();

    private NetPeer ConnectHeld(bool proved = true)
    {
        _loop.PeerFlags = (proved ? NetNative.PeerProved : 0u) | NetNative.PeerHeld;
        NetEngine.OnPeer(Peer, true);
        var p = NetEngine.ServerPeers().Single(x => x.Id == Peer);
        NetEngine.RefreshInfo(p);
        Assert.NotNull(p.HeldSince);
        return p;
    }

    private static void Tick(ulong step = 1) =>
        typeof(NetEngine).GetMethod("ServerTick", System.Reflection.BindingFlags.NonPublic | System.Reflection.BindingFlags.Static)!
            .Invoke(null, [new TickInfo(step, 0, 0, 0, 0)]);

    [Fact]
    public void A_listener_alone_does_not_add_the_vanilla_timeout_or_change_other_gate_rules()
    {
        using var sub = Events.On<NetClientHandshakeEvent>(_ => { });
        var peer = ConnectHeld(proved: false);
        NetAdmission.UpdateGate(false, false, 0);
        NetAdmission.Step(DateTime.UtcNow);
        NetAdmission.UpdateGate(true, true, 0);
        NetAdmission.Step(DateTime.UtcNow);
        NetAdmission.UpdateGate(true, false, 1);
        NetAdmission.Step(DateTime.UtcNow);
        NetAdmission.UpdateGate(true, false, 0);
        using (NetAdmission.HoldJoins("test", "wait", TimeSpan.FromSeconds(10)))
            NetAdmission.Step(DateTime.UtcNow);
        Assert.Empty(_gate.Released);

        NetAdmission.Step(DateTime.UtcNow);
        Assert.Equal([Peer], _gate.Released);
        Assert.Equal(NetPeerState.Connecting, peer.State); // no premature vanilla event
        Assert.Null(peer.KickAt);
    }

    [Fact]
    public void The_first_and_last_listener_take_effect_on_the_next_server_step()
    {
        NetAdmission.UpdateGate(true, false, 0);
        var first = ConnectHeld();
        NetEngine.AdmissionChanged = false;
        using (Events.On<NetClientHandshakeEvent>(_ => throw new InvalidOperationException("oops")))
        {
            using var other = Events.On<NetClientHandshakeEvent>(_ => Assert.Empty(_gate.Released));
            Tick();
            Assert.Equal(NetAdmission.GateHoldAll, _gate.Mode);
            Assert.Empty(_gate.Released);
            NetEngine.OnPeer(Peer, false);
            Assert.Equal(NetPeerState.Closed, first.State);
            var second = ConnectHeld();
            NetEngine.OnFrame(Peer, Wire.EncodeHello(new Wire.Hello(Wire.Protocol, Game.KilnVersion, 1, [], [], new Dictionary<string, string>())));
            Assert.Equal(NetPeerState.Ready, second.State);
            Tick();
            Assert.Equal([Peer], _gate.Released);
        }
        NetEngine.AdmissionChanged = false;
        Tick();
        Assert.NotEqual(NetAdmission.GateHoldAll, _gate.Mode);
    }

    [Fact]
    public void Proved_client_can_still_send_hello_on_its_third_attempt()
    {
        using var sub = Events.On<NetClientHandshakeEvent>(_ => { });
        NetAdmission.UpdateGate(true, false, 0);
        var p = ConnectHeld();
        p.HeldSince = DateTime.UtcNow.AddSeconds(-6);
        Tick(25);
        Assert.Equal(NetPeerState.Connecting, p.State);
        Assert.Empty(_gate.Released);
        NetEngine.OnFrame(Peer, Wire.EncodeHello(new Wire.Hello(Wire.Protocol, Game.KilnVersion, 1, [], [], new Dictionary<string, string>())));
        Tick();
        Assert.Equal([Peer], _gate.Released);
    }

    [Fact]
    public void A_missing_hello_has_a_deadline_and_leaving_cancels_the_kick()
    {
        using var sub = Events.On<NetClientHandshakeEvent>(_ => { });
        NetAdmission.UpdateGate(true, false, 0);
        var p = ConnectHeld();
        p.HeldSince = DateTime.UtcNow.AddSeconds(-26);
        Tick(25);
        Assert.Equal(NetPeerState.Rejected, p.State);
        Assert.Empty(_gate.Released);
        NetEngine.OnPeer(Peer, false);
        ConnectHeld();
        NetEngine.RunDueKicks(DateTime.UtcNow.AddSeconds(2));
        Assert.Empty(_gate.Kicked);
    }

    private static IDisposable SubscribePackCheck(IReadOnlyDictionary<string, string> serverPacks) =>
        Events.On<NetClientHandshakeEvent>(e =>
        {
            var clientPacks = e.Peer.Properties.TryGetValue("example-base.packs", out var raw) && raw.Length > 0
                ? raw.Split(',').Select(x => x.Split('=')).ToDictionary(a => a[0], a => a[1], StringComparer.Ordinal)
                : new Dictionary<string, string>(StringComparer.Ordinal);
            var diffs = new List<string>();
            foreach (var (id, ver) in serverPacks)
                if (!clientPacks.TryGetValue(id, out var cver)) diffs.Add($"{id} {ver} (missing on client)");
                else if (cver != ver) diffs.Add($"{id} {ver} (client has {cver})");
            foreach (var (id, cver) in clientPacks)
                if (!serverPacks.ContainsKey(id)) diffs.Add($"{id} {cver} (client-only)");
            if (diffs.Count == 0) return;
            e.Refuse = true;
            e.Reason = "Extension pack mismatch: " + string.Join(", ", diffs);
        });

    [Theory]
    [InlineData("ext-a=1.0.0", "", "ext-a 1.0.0 (missing on client)")]           // server-only pack
    [InlineData("", "ext-a=1.0.0", "ext-a 1.0.0 (client-only)")]                  // client-only pack (0 on server)
    [InlineData("ext-a=1.0.1", "ext-a=1.0.0", "ext-a 1.0.1 (client has 1.0.0)")] // patch version mismatch
    public void Refused_handshake_holds_peer_and_never_releases_gameplay_ready(string serverSpec, string clientSpec, string expectedText)
    {
        var serverPacks = serverSpec.Length == 0
            ? new Dictionary<string, string>(StringComparer.Ordinal)
            : serverSpec.Split(',').Select(x => x.Split('=')).ToDictionary(a => a[0], a => a[1], StringComparer.Ordinal);
        using var sub = SubscribePackCheck(serverPacks);

        NetAdmission.UpdateGate(modListKnown: true, builtInRefuse: false, kilnTemplates: 0);
        Assert.True(NetAdmission.HoldsKilnPeers);
        Assert.True(NetAdmission.StepNeeded);
        Assert.Equal(NetAdmission.GateHoldAll, _gate.Mode);

        var p = ConnectHeld(proved: true);
        NetAdmission.Step(DateTime.UtcNow);
        Assert.Empty(_gate.Released); // held before HELLO arrives

        var props = new Dictionary<string, string>(StringComparer.Ordinal) { ["example-base.packs"] = clientSpec };
        NetEngine.OnFrame(Peer, Wire.EncodeHello(new Wire.Hello(Wire.Protocol, Game.KilnVersion, 1, [], [], props)));

        Assert.Equal(NetPeerState.Rejected, p.State);
        Assert.NotNull(p.KickAt);
        Assert.Contains(expectedText, LastReject());
        NetAdmission.Step(DateTime.UtcNow);
        Assert.Empty(_gate.Released); // never released
    }

    [Fact]
    public void Equal_pack_sets_pass_handshake_and_release_gameplay_ready()
    {
        using var sub = SubscribePackCheck(new Dictionary<string, string>(StringComparer.Ordinal) { ["ext-a"] = "1.0.0" });
        NetAdmission.UpdateGate(modListKnown: true, builtInRefuse: false, kilnTemplates: 0);
        Assert.Equal(NetAdmission.GateHoldAll, _gate.Mode);

        var p = ConnectHeld(proved: true);
        NetAdmission.Step(DateTime.UtcNow);
        Assert.Empty(_gate.Released);

        var props = new Dictionary<string, string>(StringComparer.Ordinal) { ["example-base.packs"] = "ext-a=1.0.0" };
        NetEngine.OnFrame(Peer, Wire.EncodeHello(new Wire.Hello(Wire.Protocol, Game.KilnVersion, 2, [], [], props)));

        Assert.Equal(NetPeerState.Ready, p.State);
        Assert.Null(LastReject());
        NetAdmission.Step(DateTime.UtcNow);
        Assert.Equal([Peer], _gate.Released);
    }

    [Fact]
    public void Late_hello_for_proved_peer_is_refused_and_ordinary_vanilla_peer_still_joins()
    {
        using (SubscribePackCheck(new Dictionary<string, string>(StringComparer.Ordinal)))
        {
            NetAdmission.UpdateGate(modListKnown: true, builtInRefuse: false, kilnTemplates: 0);
            Assert.Equal(NetAdmission.GateHoldAll, _gate.Mode);

            // Proved Kiln peer whose HELLO never arrives before timeout -> refused, never released
            var proved = ConnectHeld(proved: true);
            NetAdmission.DecideVanilla(proved, refuse: false, "", DateTime.UtcNow);
            Assert.Equal(NetPeerState.Rejected, proved.State);
            Assert.Contains("handshake did not complete", LastReject());
            Assert.Empty(_gate.Released);
            NetEngine.OnPeer(Peer, false);

            // Ordinary vanilla client (not proved) when vanilla is allowed -> released normally
            var vanilla = ConnectHeld(proved: false);
            NetAdmission.DecideVanilla(vanilla, refuse: false, "", DateTime.UtcNow);
            Assert.NotEqual(NetPeerState.Rejected, vanilla.State);
            Assert.Equal([Peer], _gate.Released);
            NetEngine.OnPeer(Peer, false);
        }

        // After the last subscriber leaves, hold-all turns back off
        NetAdmission.UpdateGate(modListKnown: true, builtInRefuse: false, kilnTemplates: 0);
        Assert.False(NetAdmission.HoldsKilnPeers);
        Assert.Equal(NetNative.GateOff, _gate.Mode);
    }
}
