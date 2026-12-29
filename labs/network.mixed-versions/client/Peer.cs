// SPDX-License-Identifier: MIT
// Run inside a separate process for each installed Kiln. Only KNOCK and Gameplay Ready
// belong to the lab transport. All Kiln frames go through that version's own NetEngine.
using System.Diagnostics;
using System.Net;
using System.Net.Sockets;
using System.Reflection;
using Kiln;

sealed class Peer(int port) : INetTransport
{
    const uint Server = NetNative.PeerServer;
    readonly UdpClient socket = new(AddressFamily.InterNetwork);
    readonly Stopwatch elapsed = new();
    int pings;
    static Action Tick(Type type, string name) =>
        type.GetMethod(name, BindingFlags.Static | BindingFlags.NonPublic)!.CreateDelegate<Action>();

    static void Start(string assembly, string service, string method = "Start")
    {
        var type = Assembly.Load(assembly).GetType("Kiln." + service);
        type?.GetMethod(method, BindingFlags.Static | BindingFlags.NonPublic | BindingFlags.Public)?.Invoke(null, null);
    }

    void Trace(string direction, byte[] frame)
    {
        var name = (Wire.Type)frame[3];
        var extra = "";
        if (name == Wire.Type.Data)
        {
            var r = new NetReader(frame.AsSpan(Wire.HeaderSize));
            var id = r.UInt16();
            var channel = Network.Server?.Channels.SingleOrDefault(p => p.Value == id).Key;
            var msg = r.UInt16();
            extra = $" {channel ?? id.ToString()} {msg}";
            if (direction == "RX" && channel == "kiln:visuals4")
                Look.Read(msg, r.Rest(), Network.Channels.Single(c => c.Name == channel).MaxMessageBytes);
            if (direction == "TX" && channel == ContentSync.ChannelName)
            {
                if (msg == 1) extra += " " + ContentSync.AckMsg.Decode(ref r);
                if (msg == 6) extra += " guids=" + string.Join(",", ContentSync.OwnBuffsMsg.Decode(ref r).Buffs);
            }
        }
        else if (name == Wire.Type.Ping && direction == "RX") pings++;
        Console.WriteLine($"{direction} {name} {frame.Length}{extra}");
    }

    public int Send(uint peer, byte[] frame)
    {
        Trace("TX", frame);
        if (frame.Length > 8000) return NetNative.TooBig;
        socket.Send(frame);
        return NetNative.Ok;
    }

    public NetNative.Status Status() => new() { Roles = NetNative.RoleClient, MaxFrame = 8000, ClientReady = 1 };
    public NetNative.PeerInfo? Info(uint peer) => new NetNative.PeerInfo { Peer = peer };
    public int Kick(uint peer, uint reason) => NetNative.Ok;

    void Run(int seconds)
    {
        var timers = Tick(typeof(NetEngine), "ClientTimers");
        var content = Tick(typeof(ContentSync), "ClientTick");
        socket.Connect(IPAddress.Loopback, port);
        socket.Send("KN\x01\n"u8);
        var bot = Environment.GetEnvironmentVariable("LAB_BOT_ID");
        NetChannel? control = null;
        if (bot != null)
        {
            control = Network.Channel("labbot:control", "1", required: false)
                .OnRaw((ctx, id, body) => Console.WriteLine($"BOT {id} {new NetReader(body).String()}"));
            ServerUiClient.Shared.Toast = text => Console.WriteLine("TOAST " + text);
            // No native input link in the harness. Advertise the shared subset so that
            // a hold sent by accident to a lab player is visible in the trace.
            if (!Network.Channels.Any(c => c.Name == "kiln:player-holds"))
            {
                Network.Channel("kiln:player-holds", "2", required: false, maxMessageBytes: 60);
                Network.SetHandshakeProperty("playerHolds", static () => "15");
            }
        }
        Network.ServerReady += p =>
        {
            Console.WriteLine($"WELCOME {p.KilnVersion} mods={p.Mods.Count} channels={string.Join(',', p.Channels.Keys)}");
            socket.Send("KLABr"u8);
            elapsed.Start();
            if (control != null)
            {
                var request = System.Text.Json.JsonSerializer.Serialize(new { op = "standin", seq = 1, id = int.Parse(bot!) });
                control.SendRaw(p, 0, new NetWriter().String(request).WrittenSpan);
            }
        };
        Network.Rejected += (why, details) => Console.WriteLine("REJECT " + why);
        NetEngine.OnPeer(Server, true);
        var clock = Stopwatch.StartNew();
        while (clock.Elapsed.TotalSeconds < seconds + 18 && (!elapsed.IsRunning || elapsed.Elapsed.TotalSeconds < seconds))
        {
            NetEngine.ClientUiFrame();
            if (socket.Client.Poll(20000, SelectMode.SelectRead))
            {
                IPEndPoint? from = null;
                var frame = socket.Receive(ref from);
                Trace("RX", frame);
                NetEngine.OnFrame(Server, frame);
            }
            if (Network.Server?.State is NetPeerState.Rejected or NetPeerState.Vanilla) break;
            if (elapsed.IsRunning)
            {
                timers();
                if (control != null) ServerUiClient.Shared.Pump();
                // The game world only starts after the server has had time to hear the deferred answer.
                Registry.Ready = elapsed.Elapsed.TotalSeconds >= 1;
                if (Registry.Ready) content();
            }
        }
        if (control != null)
        {
            Console.WriteLine($"RECEIVED vfx={VfxRelay.ReceivedCount} audio={AudioRelay.ReceivedCount} errors={Network.Channels.Sum(ch => ch.DecodeErrors)}");
            foreach (var ch in Network.Channels.Where(ch => ch.MessagesIn > 0))
                Console.WriteLine($"READ {ch.Name} {ch.MessagesIn}");
        }
        Console.WriteLine($"END {Network.Server?.State} ms={elapsed.ElapsedMilliseconds} pings={pings} installed={Registry.Installed} {ContentSync.Status}");
        NetEngine.OnPeer(Server, false);
        socket.Dispose();
    }

    static void Main(string[] args)
    {
        if (args[0] == "hold") { HoldCodec.Run(args[1], args[2]); return; }
        var backend = new Registry();
        Backend.Current = backend;
        ServiceTick.AutoStartEnabled = false;
        var peer = new Peer(int.Parse(args[0]));
        NetNative.TestTransport = peer;
        NetEngine.TestHosting = NetEngine.TestServerRole = false;
        Lifecycle.ModsLoaded = true;
        Console.WriteLine($"CLIENT {backend.Version}");
        foreach (var assembly in new[] { typeof(NetEngine).Assembly, typeof(ContentSync).Assembly })
            Console.WriteLine($"{assembly.FullName} {assembly.ManifestModule.ModuleVersionId}");
        backend.Install(args.Skip(2));
        ContentSync.Start();
        Start("Kiln.Vfx", "VfxRelay");
        Start("Kiln.Audio", "AudioRelay");
        Start("Kiln.Visuals", "VisualsRuntime", "EnsureStarted");
        Start("Kiln.Network", "PlayerHoldProjection");
        Start("Kiln.Blocks", "ServerUiChannel");
        Console.WriteLine("OPEN " + string.Join(",", Network.Channels.Select(c => c.Name)));
        peer.Run(int.Parse(args[1]));
    }
}
