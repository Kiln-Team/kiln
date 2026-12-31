// SPDX-License-Identifier: MIT
// kiln:own-bone-shapes (since 0.2.0-dev.33.46): the bones of mods' sets that a character's look adjusts (BodyShape.OwnBones), server
// -> Kiln clients. The server keeps the names, resolves them to one row per bone (OwnBoneNames.Rows) and looks again when a set comes,
// changes or goes; a Kiln client only hands the rows to BoneSinks.Shapes (native own_pose), which draws them. A host hands its own
// world's rows over directly and gets no frames. The shape's factors stay on kiln:bodies and its proportions on
// kiln:body-proportions, which an older Kiln knows: it has no channel here and draws the rest. Players without Kiln get nothing.
//
// Frames (little-endian; strictly server -> client): u8 format (1), u8 flags, u16 count, then count entries.
//   1 Snapshot: entries of u32 entity, u16 rows, u16 0, then rows of 48 bytes (u32 set number, u16 joint, u16 name, f32 turn[4],
//     f32 offset[3], f32 scale[3]), ascending by set number and joint. Flags bit 0 (Reset): the first frame of a snapshot; the
//     client's table becomes exactly the snapshot's entries.
//     name: the low 16 bits of the FNV-1a 32 of the bone's name (UTF-8). Every row has it, and 0 is a value like any other: it is
//     compared, never "not said".
//   2 Set: entries as Snapshot (each replaces that entity's rows).
//   3 Clear: entity u32 each (every own bone as its mod made it), as kiln:bodies'.
// Every decode checks the whole frame before it returns; a bad frame changes nothing. A set the client doesn't have is no error:
// its rows are kept and drawn once the set is here. Nor is a row whose name isn't the bone's that has this joint in the client's cooked
// file (another version of the mod): it is left out, that bone stays as the mod made it, and the log says so once for the set.
using System.Buffers.Binary;
using System.Numerics;

namespace Kiln;

/// <summary>One character's adjusted own bones, as kiln:own-bone-shapes sends them.</summary>
internal readonly record struct OwnBoneEntry(uint Entity, OwnBoneRow[] Rows);

internal static class OwnBoneWire
{
    public const string Channel = "kiln:own-bone-shapes";
    public const string ChannelVersion = "1";
    public const byte Format = 1;
    public const ushort MsgSnapshot = 1;
    public const ushort MsgSet = 2;
    public const ushort MsgClear = 3;
    public const byte FlagReset = 1;
    public const int HeaderBytes = 4;
    public const int EntryBytes = 8;
    public const int RowBytes = 48;
    public const int MaxMessageBytes = 64 * 1024;

    private static int Size(in OwnBoneEntry e) => EntryBytes + e.Rows.Length * RowBytes;

    /// <summary>A snapshot in frames: the first has <see cref="FlagReset"/> (an empty snapshot is one empty reset frame). A
    /// frame holds whole entries, and always at least one.</summary>
    public static List<byte[]> EncodeSnapshot(IReadOnlyList<OwnBoneEntry> entries, int limit) =>
        entries.Count == 0 ? [Encode(entries, 0, 0, FlagReset)] : EncodeAll(entries, limit, FlagReset);

    /// <summary>Set frames for <paramref name="entries"/>.</summary>
    public static List<byte[]> EncodeSet(IReadOnlyList<OwnBoneEntry> entries, int limit) => EncodeAll(entries, limit, 0);

    private static List<byte[]> EncodeAll(IReadOnlyList<OwnBoneEntry> entries, int limit, byte firstFlags)
    {
        limit = Math.Min(limit, MaxMessageBytes);
        var frames = new List<byte[]>();
        var at = 0;
        while (at < entries.Count)
        {
            var n = 0;
            var bytes = HeaderBytes;
            while (at + n < entries.Count && (n == 0 || bytes + Size(entries[at + n]) <= limit)) bytes += Size(entries[at + n++]);
            frames.Add(Encode(entries, at, n, at == 0 ? firstFlags : (byte)0));
            at += n;
        }
        return frames;
    }

    private static byte[] Encode(IReadOnlyList<OwnBoneEntry> entries, int at, int n, byte flags)
    {
        var bytes = HeaderBytes;
        for (var i = 0; i < n; i++) bytes += Size(entries[at + i]);
        var b = new byte[bytes];
        b[0] = Format;
        b[1] = flags;
        BinaryPrimitives.WriteUInt16LittleEndian(b.AsSpan(2), (ushort)n);
        var o = HeaderBytes;
        for (var i = 0; i < n; i++)
        {
            var e = entries[at + i];
            BinaryPrimitives.WriteUInt32LittleEndian(b.AsSpan(o), e.Entity);
            BinaryPrimitives.WriteUInt16LittleEndian(b.AsSpan(o + 4), (ushort)e.Rows.Length);
            o += EntryBytes;
            foreach (var r in e.Rows)
            {
                BinaryPrimitives.WriteUInt32LittleEndian(b.AsSpan(o), r.Set);
                BinaryPrimitives.WriteUInt16LittleEndian(b.AsSpan(o + 4), r.Joint);
                BinaryPrimitives.WriteUInt16LittleEndian(b.AsSpan(o + 6), r.Name);
                Span<float> f = [r.Turn.X, r.Turn.Y, r.Turn.Z, r.Turn.W, r.Offset.X, r.Offset.Y, r.Offset.Z, r.Scale.X, r.Scale.Y, r.Scale.Z];
                for (var k = 0; k < f.Length; k++) BinaryPrimitives.WriteSingleLittleEndian(b.AsSpan(o + 8 + k * 4), f[k]);
                o += RowBytes;
            }
        }
        return b;
    }

    /// <summary>Reads a Snapshot or Set frame. False (and nothing out) when anything is off.</summary>
    public static bool TryDecode(ReadOnlySpan<byte> body, bool snapshot, out bool reset, out OwnBoneEntry[] entries)
    {
        reset = false;
        entries = [];
        if (body.Length < HeaderBytes || body.Length > MaxMessageBytes || body[0] != Format) return false;
        var flags = body[1];
        int count = BinaryPrimitives.ReadUInt16LittleEndian(body[2..]);
        if (flags != 0 && !(snapshot && flags == FlagReset)) return false;
        if (count == 0 && !(snapshot && flags == FlagReset)) return false;
        if (count > (body.Length - HeaderBytes) / (EntryBytes + RowBytes)) return false;   // each has a row or more
        var list = new OwnBoneEntry[count];
        var o = HeaderBytes;
        for (var i = 0; i < count; i++)
        {
            if (body.Length - o < EntryBytes) return false;
            var entity = BinaryPrimitives.ReadUInt32LittleEndian(body[o..]);
            int rows = BinaryPrimitives.ReadUInt16LittleEndian(body[(o + 4)..]);
            if (entity == 0 || rows == 0 || rows > OwnBoneNames.MaxBones || BinaryPrimitives.ReadUInt16LittleEndian(body[(o + 6)..]) != 0)
                return false;
            o += EntryBytes;
            if (body.Length - o < rows * RowBytes) return false;
            var bones = new OwnBoneRow[rows];
            for (var k = 0; k < rows; k++, o += RowBytes)
            {
                var row = body.Slice(o, RowBytes);
                var bone = new OwnBoneRow(BinaryPrimitives.ReadUInt32LittleEndian(row), BinaryPrimitives.ReadUInt16LittleEndian(row[4..]),
                    BinaryPrimitives.ReadUInt16LittleEndian(row[6..]), new Quaternion(F(row, 0), F(row, 1), F(row, 2), F(row, 3)),
                    new Vector3(F(row, 4), F(row, 5), F(row, 6)), new Vector3(F(row, 7), F(row, 8), F(row, 9)));
                if (!bone.Valid || k > 0 && (bone.Set < bones[k - 1].Set || bone.Set == bones[k - 1].Set && bone.Joint <= bones[k - 1].Joint))
                    return false;
                bones[k] = bone;
            }
            list[i] = new OwnBoneEntry(entity, bones);
        }
        if (!VisualsWire.EndsAt(body, o)) return false;
        reset = flags == FlagReset;
        entries = list;
        return true;

        static float F(ReadOnlySpan<byte> row, int i) => BinaryPrimitives.ReadSingleLittleEndian(row[(8 + i * 4)..]);
    }
}

/// <summary>The game and the network behind <see cref="OwnBoneShapeSync"/> (live: <see cref="OwnBoneShapeSync.LiveHost"/>; tests: a
/// fake).</summary>
internal interface IOwnBoneHost
{
    /// <summary>This game holds the shapes and sends them: a dedicated server, or a host.</summary>
    bool IsServer { get; }

    /// <summary>This game has a client world that draws them: a host or a joined client.</summary>
    bool IsClient { get; }

    /// <summary>A joined client's world session while in game, else 0.</summary>
    uint ClientWorldSession { get; }

    /// <summary>The largest frame a peer takes.</summary>
    int MaxMessageBytes { get; }

    /// <summary>The PC's own running milliseconds.</summary>
    long TickMs { get; }

    /// <summary>Sends a frame to every ready Kiln client with kiln:own-bone-shapes (a host's own player excluded).</summary>
    void Broadcast(ushort message, byte[] body);

    /// <summary>Sends a frame to one peer.</summary>
    void Send(object peer, ushort message, byte[] body);

    /// <summary>What draws the bones here (null: nothing yet, or never).</summary>
    IOwnShapeSink? Sink { get; }

    void Log(LogLevel level, string text);
}

/// <summary>The own bones that looks adjust, on the wire and handed to native.</summary>
internal static class OwnBoneShapeSync
{
    /// <summary>How often a name that the catalogue has no joint for is looked up again: its mod's file can come or change without
    /// a word from the catalogue.</summary>
    private const int LookAgainMs = 1000;
    private const int MostTold = 256;   // lines

    private static readonly object Gate = new();
    private static IOwnBoneHost _host = LiveHost.Instance;
    /// <summary>Server: every character's adjusted bones by name; only characters that have some.</summary>
    private static readonly Dictionary<uint, IReadOnlyDictionary<string, BoneAdjustment>> Names = new();
    /// <summary>Server: the rows of those names that are bones here.</summary>
    private static readonly Dictionary<uint, OwnBoneRow[]> Shapes = new();
    /// <summary>Joined client: what the server sent, by entity.</summary>
    private static readonly Dictionary<uint, OwnBoneRow[]> Received = new();
    /// <summary>Joined client: the sets that aren't as this server has them, said in the log.</summary>
    private static readonly HashSet<uint> DiffersTold = [];
    /// <summary>The entities the sink holds rows of.</summary>
    private static readonly HashSet<uint> Given = [];
    private static readonly HashSet<(string Name, string Why)> IdleTold = [];
    private static int _idleLines;
    private static IOwnShapeSink? _sink;
    private static int _givenFor = -1, _resolvedFor = -1;
    private static long _resolvedAt;
    private static int _again;
    private static uint _clientSession;
    private static int _badFrames;
    private static int _sinkFaults;
    private static bool _started;
    private static int _startGeneration = -1;
    private static NetChannel? _channel;
    private static bool _clientHooked;
    private static IDisposable? _serverTick;

    internal static void Reset(IOwnBoneHost? host = null)
    {
        lock (Gate)
        {
            _host = host ?? LiveHost.Instance;
            Names.Clear();
            Shapes.Clear();
            Received.Clear();
            DiffersTold.Clear();
            Given.Clear();
            IdleTold.Clear();
            _idleLines = 0;
            _sink = null;
            _givenFor = _resolvedFor = -1;
            _resolvedAt = 0;
            _again = 0;
            _clientSession = 0;
            _badFrames = 0;
            _sinkFaults = 0;
            _started = false;
            _startGeneration = -1;
            _serverTick?.Dispose();
            _serverTick = null;
            try { _channel?.Dispose(); } catch { /* closing on reset */ }
            _channel = null;
        }
    }

    /// <summary>The rows the server holds now (tests and diagnostics).</summary>
    internal static IReadOnlyDictionary<uint, OwnBoneRow[]> Held
    {
        get { lock (Gate) return new Dictionary<uint, OwnBoneRow[]>(Shapes); }
    }

    /// <summary>What a joined client received (tests and diagnostics).</summary>
    internal static IReadOnlyDictionary<uint, OwnBoneRow[]> ClientRows
    {
        get { lock (Gate) return new Dictionary<uint, OwnBoneRow[]>(Received); }
    }

    /// <summary>Joined client, any thread: the rows the server sent of one character, those that fit this game's mods (empty: none).</summary>
    internal static OwnBoneRow[] ClientRowsOf(EntityId entity)
    {
        lock (Gate) return Received.TryGetValue(entity.Value, out var rows) ? FittingLocked(rows) : [];
    }

    // The bones two versions of a mod have at one joint can differ: a row moves the bone it was made for, or none.
    private static OwnBoneRow[] FittingLocked(OwnBoneRow[] rows)
    {
        var differs = new List<BoneSetEntry>();
        var fit = OwnBoneNames.Fitting(rows, differs);
        foreach (var set in differs)
            if (DiffersTold.Add(set.Number))
                _host.Log(LogLevel.Warn, $"own bones: the mod {set.Mod} is another version here than on the server: {set.Full} has other bones. " +
                    $"What looks change about a bone that isn't the same one here is not drawn. Install the server's version of {set.Mod} to see it");
        return fit;
    }

    /// <summary>Server (tick thread): the entity's shape (null or without own bones: as the mods made them). Sent to Kiln clients when a
    /// bone's adjustment changed; a host's own client world draws it at once.</summary>
    internal static void Set(EntityId entity, BodyShape? shape)
    {
        if (entity.IsNone) return;
        EnsureStarted();
        var bones = shape?.OwnBones;
        lock (Gate)
        {
            if (bones is { Count: > 0 }) Names[entity.Value] = bones;
            else if (!Names.Remove(entity.Value)) return;
        }
        Change(entity.Value, RowsOf(bones));
    }

    // Server: a character's rows as they are now, sent when they aren't what they were.
    private static void Change(uint entity, OwnBoneRow[] rows)
    {
        var clear = rows.Length == 0;
        lock (Gate)
        {
            if (clear ? !Shapes.ContainsKey(entity) : Shapes.TryGetValue(entity, out var was) && was.AsSpan().SequenceEqual(rows)) return;
            FollowSinkLocked();
            if (clear) Shapes.Remove(entity);
            else Shapes[entity] = rows;
            if (_host.IsClient) GiveLocked(entity, rows);
        }
        CharacterEditorShape.OwnMayHaveChanged(any: true);
        var limit = _host.MaxMessageBytes;
        var frames = clear ? BodyShapeWire.EncodeClear([entity], limit) : OwnBoneWire.EncodeSet([new OwnBoneEntry(entity, rows)], limit);
        foreach (var f in frames) _host.Broadcast(clear ? OwnBoneWire.MsgClear : OwnBoneWire.MsgSet, f);
    }

    /// <summary>Server tick: the names are looked up again when a set came, changed or went, and once a second while a name has no bone in
    /// the catalogue. Without any adjusted bone it does nothing.</summary>
    internal static void ServerTick()
    {
        KeyValuePair<uint, IReadOnlyDictionary<string, BoneAdjustment>>[] all;
        var version = BoneCatalog.Version;
        lock (Gate)
        {
            if (Names.Count == 0) return;
            var now = _host.TickMs;
            if (version == _resolvedFor && now - _resolvedAt < LookAgainMs) return;
            // the catalogue alone answers for every name: it would have said that something changed
            if (version == _resolvedFor && Names.Values.All(static n => n.Keys.All(InCatalog)))
            {
                _resolvedAt = now;
                return;
            }
            (_resolvedFor, _resolvedAt) = (version, now);
            all = [.. Names];
        }
        foreach (var (entity, bones) in all) Change(entity, RowsOf(bones));

        static bool InCatalog(string name) => OwnBoneNames.TrySplit(name, out var set, out _) && BoneCatalog.FindSet(set) is { Joints.Count: not 0 };
    }

    /// <summary>The rows of a look's own bones, in the world or in a preview. A name of a loaded mod that draws nothing is said in the
    /// log, once with each reason, and those of one set in one line: a mod that isn't cooked here has all of its bones there. Any
    /// thread.</summary>
    internal static OwnBoneRow[] RowsOf(IReadOnlyDictionary<string, BoneAdjustment>? bones)
    {
        if (bones is null || bones.Count == 0) return [];
        var idle = new List<(string Name, string Why)>();
        var rows = OwnBoneNames.Rows(bones, idle);
        foreach (var set in idle.GroupBy(static i => (i.Name[..i.Name.IndexOf('/')], i.Why)))
        {
            string[] names;
            lock (Gate)
            {
                if (_idleLines >= MostTold) break;
                names = [.. set.Where(static i => IdleTold.Add(i)).Select(static i => i.Name)];
                if (names.Length == 0) continue;
                _idleLines++;
            }
            const int named = 4;
            var more = names.Length > named ? $" and {names.Length - named} more" : "";
            var it = names.Length == 1 ? "it" : "them";
            _host.Log(LogLevel.Warn, $"own bones: a character's look adjusts {string.Join(", ", names.Take(named))}{more}, and nothing of {it} is drawn: " +
                $"{set.Key.Why}. The look keeps {it}");
        }
        return rows;
    }

    /// <summary>Server: a new server world (or none): every character's rows go.</summary>
    internal static void ClearAll()
    {
        uint[] drop;
        lock (Gate)
        {
            Names.Clear();
            if (Shapes.Count == 0) return;
            drop = [.. Shapes.Keys];
            FollowSinkLocked();
            Shapes.Clear();
            // The new server's snapshot can arrive before we notice that hosting ended.
            if (!_host.IsServer && Received.Count != 0) return;
            if (_host.IsClient)
                foreach (var e in drop) GiveLocked(e, []);
        }
        if (!_host.IsServer) return;
        foreach (var f in BodyShapeWire.EncodeClear(drop, _host.MaxMessageBytes)) _host.Broadcast(OwnBoneWire.MsgClear, f);
    }

    /// <summary>Server: a Kiln client's channel is ready: it gets every character's rows, and nothing when there are none (what
    /// an earlier server sent went with the client's leaving it).</summary>
    internal static void SendSnapshot(object peer)
    {
        List<OwnBoneEntry> entries;
        lock (Gate)
        {
            if (Shapes.Count == 0) return;
            entries = [.. Shapes.OrderBy(p => p.Key).Select(p => new OwnBoneEntry(p.Key, p.Value))];
        }
        foreach (var f in OwnBoneWire.EncodeSnapshot(entries, _host.MaxMessageBytes)) _host.Send(peer, OwnBoneWire.MsgSnapshot, f);
    }

    /// <summary>A joined client: a frame from the server. False when it was dropped (malformed, or sent to the server).</summary>
    internal static bool OnFrame(bool fromServer, ushort message, ReadOnlySpan<byte> body)
    {
        if (!Take(fromServer, message, body)) return false;
        bool any;
        lock (Gate) any = Received.Count != 0;
        CharacterEditorShape.OwnMayHaveChanged(any);
        return true;
    }

    private static bool Take(bool fromServer, ushort message, ReadOnlySpan<byte> body)
    {
        if (!fromServer || _host.IsServer) return false;   // strictly server -> client; a host has its own table
        switch (message)
        {
            case OwnBoneWire.MsgSnapshot or OwnBoneWire.MsgSet:
            {
                if (!OwnBoneWire.TryDecode(body, message == OwnBoneWire.MsgSnapshot, out var reset, out var entries))
                    return Bad("a malformed frame");
                lock (Gate)
                {
                    FollowSinkLocked();
                    // A fresh snapshot can beat the tick that observes the new world (including its loading state).
                    if (reset)
                    {
                        _clientSession = _host.ClientWorldSession;
                        Received.Clear();
                        var stay = entries.Select(e => e.Entity).ToHashSet();
                        foreach (var e in Given.Where(e => !stay.Contains(e)).ToArray()) GiveLocked(e, []);
                    }
                    else if (_clientSession == 0) _clientSession = _host.ClientWorldSession;
                    foreach (var e in entries)
                    {
                        Received[e.Entity] = e.Rows;
                        GiveLocked(e.Entity, FittingLocked(e.Rows));
                    }
                }
                return true;
            }
            case OwnBoneWire.MsgClear:
            {
                if (!BodyShapeWire.TryDecodeClear(body, out var entities)) return Bad("a malformed clear");
                lock (Gate)
                {
                    FollowSinkLocked();
                    if (_clientSession == 0) _clientSession = _host.ClientWorldSession;
                    foreach (var e in entities)
                    {
                        Received.Remove(e);
                        GiveLocked(e, []);
                    }
                }
                return true;
            }
            default:
                return Bad($"an unknown message {message}");
        }
    }

    /// <summary>Each client frame: a joined client in a new world drops what the last server sent (frames that came before
    /// the client world was in game belong to the first world it enters, as kiln:bodies'), and native gets everything once
    /// its sink is there, and again when a mod's sets changed.</summary>
    internal static void ClientTick()
    {
        lock (Gate)
        {
            if (Received.Count != 0 || _clientSession != 0)
            {
                var now = _host.ClientWorldSession;
                if (_clientSession == 0) _clientSession = now;
                else if (now != _clientSession) DropReceivedLocked();
            }
            FollowSinkLocked();
        }
    }

    private static void OnClientTick(in TickInfo _) => ClientTick();

    /// <summary>Any thread, any lock held: native's table came only now, so everything is given again with the next frame.</summary>
    internal static void GiveAgain() => Volatile.Write(ref _again, 1);

    /// <summary>A joined client left its server: what it sent goes.</summary>
    internal static void Disconnected()
    {
        lock (Gate) DropReceivedLocked();
    }

    private static void DropReceivedLocked()
    {
        Received.Clear();
        DiffersTold.Clear();   // the next server can have another version
        _clientSession = 0;
        CharacterEditorShape.OwnMayHaveChanged(any: false);
        FollowSinkLocked();
        foreach (var e in Given.Where(e => !Shapes.ContainsKey(e)).ToArray()) GiveLocked(e, []);   // a host's own stay
    }

    // Native sets its sink when kiln.visuals starts, which can be after the first rows came: a new sink gets every row held. So does the
    // old one when the catalogue changed: it takes the rows of sets that are here (OwnBonesNative.Shapes).
    private static void FollowSinkLocked()
    {
        var sink = _host.Sink;
        var version = BoneCatalog.Version;
        var again = Interlocked.Exchange(ref _again, 0) != 0 || version != _givenFor;
        if (ReferenceEquals(sink, _sink) && !again) return;
        if (!ReferenceEquals(sink, _sink)) Given.Clear();
        (_sink, _givenFor) = (sink, version);
        if (!_host.IsClient) return;
        if (_host.IsServer)
            foreach (var (entity, rows) in Shapes) GiveLocked(entity, rows);
        else
            foreach (var (entity, rows) in Received) GiveLocked(entity, FittingLocked(rows));
    }

    private static void GiveLocked(uint entity, OwnBoneRow[] rows)
    {
        if (_sink is not { } sink) return;
        if (rows.Length != 0) Given.Add(entity);
        else if (!Given.Remove(entity)) return;
        try
        {
            sink.Shapes(entity, rows);
        }
        catch (Exception e) when (e is KilnUnavailableException or InvalidOperationException or ArgumentException)
        {
            if (Interlocked.Increment(ref _sinkFaults) <= 3)
                _host.Log(LogLevel.Info, $"a character's own bones aren't drawn as its look has them ({e.Message})");
        }
    }

    private static bool Bad(string what)
    {
        if (Interlocked.Increment(ref _badFrames) <= 8) _host.Log(LogLevel.Warn, $"{OwnBoneWire.Channel} dropped {what}");
        return false;
    }

    // ---- the live host ----

    /// <summary>Opens kiln:own-bone-shapes (once per service generation) and follows the ticks, the client's world and its
    /// connection.</summary>
    internal static void EnsureStarted()
    {
        if (!ReferenceEquals(_host, LiveHost.Instance)) return;
        var gen = ServiceTick.Generation;
        lock (Gate)
        {
            if (_started && _startGeneration == gen) return;
            _started = true;
            _startGeneration = gen;
            _serverTick?.Dispose();
            _serverTick = ServiceTick.Add("kiln own bone shapes", static (in TickInfo _) => ServerTick());
        }
        try
        {
            if (Network.Available && _channel is null)
            {
                var ch = Network.Channel(OwnBoneWire.Channel, OwnBoneWire.ChannelVersion, required: false,
                    maxMessageBytes: OwnBoneWire.MaxMessageBytes);
                ch.OnRaw(static (ctx, id, body) =>
                    OnFrame(ctx.Direction != NetDirection.ToServer && ctx.Sender.IsServer, id, body));
                ch.Ready += static peer =>
                {
                    if (!_host.IsServer || peer.IsServer) return;
                    if (VisualsRuntime.IsLocalHostPeer(peer, Client.Available && Client.IsHosting, BodyShapeSync.LiveHost.LocalPlayer))
                        return;
                    SendSnapshot(peer);
                };
                lock (Gate) _channel = ch;
            }
            if (Client.Available && Client.IsClient && !_clientHooked)
            {
                _clientHooked = true;   // once per process (as kiln:bodies' client tick)
                Client.Tick += OnClientTick;
                if (Network.Available) Network.Disconnected += _ => Disconnected();
            }
        }
        catch (Exception e) when (e is KilnUnavailableException or InvalidOperationException)
        {
            _host.Log(LogLevel.Warn, $"{OwnBoneWire.Channel} is unavailable ({e.Message}): Kiln clients draw mods' bones as they were made");
        }
    }

    internal sealed class LiveHost : IOwnBoneHost
    {
        public static readonly LiveHost Instance = new();

        public bool IsServer => !Client.Available || !Client.IsClient || Client.IsHosting;
        public bool IsClient => Client.Available && Client.IsClient;
        public uint ClientWorldSession => Client.Available && Client.InGame ? Client.ClientWorldSession : 0u;
        public int MaxMessageBytes =>
            _channel is { } ch ? Math.Min(ch.MaxMessageBytes, OwnBoneWire.MaxMessageBytes) : OwnBoneWire.MaxMessageBytes;
        public long TickMs => Environment.TickCount64;

        public void Broadcast(ushort message, byte[] body)
        {
            if (_channel is not { } ch || !Network.Available) return;
            var hosting = Client.Available && Client.IsHosting;
            var local = hosting ? BodyShapeSync.LiveHost.LocalPlayer : EntityId.None;
            foreach (var p in Network.Peers)
            {
                if (p.State != NetPeerState.Ready || p.IsServer || !p.HasChannel(OwnBoneWire.Channel)) continue;
                if (VisualsRuntime.IsLocalHostPeer(p, hosting, local)) continue;
                ch.SendRaw(p, message, body);
            }
        }

        public void Send(object peer, ushort message, byte[] body)
        {
            if (_channel is { } ch && peer is NetPeer p) ch.SendRaw(p, message, body);
        }

        public IOwnShapeSink? Sink => BoneSinks.Shapes;

        public void Log(LogLevel level, string text) => Backend.Current.Log(0, level, "looks: " + text);
    }
}
