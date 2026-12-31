// SPDX-License-Identifier: MIT
// A barber draft on a server the player only joined (1.0), over the channel kiln:character_editor v1 (CharacterEditorOpenNet
// has the channel and messages 1 and 2). The game's half of a draft goes to the server as the game sends it; what the game
// has no place for (a shape, custom parts, a mod's preset, styles and colours) goes here. Nothing is sent for a player no mod
// drafts for, and nothing to a server without the channel (33.x).
// Messages (integers little-endian):
//   3 client -> server  news:    u64 opening (which barber visit, rising), u8 what (1 opened, 2 a draft is staged, 3 none is)
//   4 client -> server  draft:   u64 opening, 44 bytes the game's customization setup as finished, str the layer (JSON; a draft with a
//                                size has the own bones it changes beside it, by name: Write)
//   5 server -> client  size:    str the shape the player's own character has (JSON, empty: the game's size)
//   6 server -> client  presets: u32 the mod preset the player's own character has (0: none), u16 n, n x (u32 a preset with a
//                                tile in the game's list, u8 whether its rule lets this player pick it) (CharacterEditorPresets)
//
// The server believes little of it:
//   - only a ready client's word, only about its own player, one draft a visit, one a second at most
//   - the setup in message 4 only says what to wait for: the game's half is what the game itself put in the character
//   - the layer is read field by field: contents this server doesn't know, contents of the game's own (which the game's
//     barber checks), data by newer Kilns and hidden regions are left out; every mod content has its unlock rule asked
// A server can't see whether that player stands at a barber: the game has no such state in the world.
//
// One change: the game's own update arrives some frames before the draft, so once a client says that a draft is staged, the
// next update of its look waits for the draft, HoldMs at most (AppearanceRuntime.ObservePlayer).
using System.Text;
using System.Text.Json;

namespace Kiln;

internal sealed record EditorBarberNews(ulong Opening, byte What)
{
    internal const byte Opened = 1, Staged = 2, Nothing = 3;
    internal static void Encode(EditorBarberNews m, NetWriter w) => w.UInt64(m.Opening).Byte(m.What);
    internal static EditorBarberNews Decode(ref NetReader r) =>
        CharacterEditorDraftNet.Complete(new EditorBarberNews(r.UInt64(), r.Byte()), ref r);
}

internal sealed record EditorBarberDraft(ulong Opening, byte[] Setup, string Layer)
{
    internal const int MaxBytes = 32 * 1024;
    // At the limit the UTF-8 length occupies three bytes in NetWriter.String.
    internal const int LayerBytes = MaxBytes - sizeof(ulong) - CharacterEditorNative.SetupBytes - 3;
    internal static void Encode(EditorBarberDraft m, NetWriter w) => w.UInt64(m.Opening).Raw(m.Setup).String(m.Layer);
    internal static EditorBarberDraft Decode(ref NetReader r)
    {
        var draft = new EditorBarberDraft(r.UInt64(), r.Raw(CharacterEditorNative.SetupBytes).ToArray(), r.String(LayerBytes));
        if (r.Position > MaxBytes) throw new NetFormatException("barber draft over 32 KiB");
        return CharacterEditorDraftNet.Complete(draft, ref r);
    }
}

internal sealed record EditorOwnSize(string Shape)
{
    internal static void Encode(EditorOwnSize m, NetWriter w) => w.String(m.Shape);
    internal static EditorOwnSize Decode(ref NetReader r) =>
        CharacterEditorDraftNet.Complete(new EditorOwnSize(r.String(EditorBarberDraft.LayerBytes)), ref r);
}

internal static class CharacterEditorDraftNet
{
    internal static T Complete<T>(T message, ref NetReader reader)
    {
        if (reader.Remaining > 3 || reader.Rest().IndexOfAnyExcept((byte)0) >= 0)
            throw new NetFormatException("unexpected data after the character editor message");
        return message;
    }

    /// <summary>How long a player's update of the game waits for its draft.</summary>
    internal const long HoldMs = 3_000;
    /// <summary>After a wait for nothing: no other for that client meanwhile.</summary>
    internal const long NoHoldMs = 30_000;
    /// <summary>How long a draft waits for the game's half of it.</summary>
    internal const long GameMs = 2_000;
    /// <summary>How long a draft waits for a character that can't be read.</summary>
    internal const long GiveUpMs = 10_000;
    internal const long BetweenDraftsMs = 1_000;
    private const long OwedMs = 60_000;
    private const int MostPlaces = 64;

    private sealed class Visit
    {
        public ulong Opening, Finished;
        public EntityId Player;
        public (CharacterKey Key, ulong Visit) Identity;
        public bool Staged;
        public long HeldSince = -1, NoHoldBefore = long.MinValue, NoDraftBefore = long.MinValue;
        public (LookOverlayValue Layer, CharacterLook Game, long At)? Draft;

        public void End()
        {
            Finished = Opening;
            Staged = false;
            HeldSince = -1;
            Draft = null;
        }

        public bool Expired(long now)
        {
            if (HeldSince < 0 || now - HeldSince < HoldMs) return false;
            End();
            NoHoldBefore = now + NoHoldMs;
            return true;
        }
    }

    private static readonly object Sync = new();
    // Server: only clients that said something.
    private static readonly Dictionary<NetPeer, Visit> Visits = [];
    // Server: characters whose size their own player hasn't been told yet, and since when; and those it was told of.
    private static readonly Dictionary<EntityId, (BodyShape Shape, CharacterKey Owner, long Since)> Owed = [];
    private static readonly HashSet<EntityId> Told = [];
    // Joined client.
    private static BodyShape? _own;
    private static NetPeer? _ownFrom, _saidTo;
    // Pin retries to this visit and connection. Announced means the Staged message actually went out.
    private static (long Opening, NetPeer? Server, bool Announced) _client;

    // Test seams, beside CharacterEditorOpenNet's PeerOf, Server and Now.
    internal static Func<EditorBarberNews, bool> SendNews = LiveSend;
    internal static Func<EditorBarberDraft, bool> SendDraft = LiveSend;
    internal static Func<NetPeer, EditorOwnSize, bool> SendOwn = static (peer, m) => CharacterEditorOpenNet.Channel?.SendTo(peer, m) == true;
    internal static Func<EntityId, LookOverlayValue, CharacterLook, long, bool?> Apply = AppearanceRuntime.ApplyJoinedBarberDraft;

    private static bool LiveSend<T>(T m) where T : class => CharacterEditorOpenNet.Channel?.SendToServer(m) == true;

    internal static NetChannel Register(NetChannel channel) => channel
        .Register<EditorBarberNews>(3, EditorBarberNews.Encode, static (ref NetReader r) => EditorBarberNews.Decode(ref r),
            static (m, ctx) => { if (!ctx.OverHiddenLines) OnNews(ctx.Sender, m); }, NetDirection.ToServer)
        .Register<EditorBarberDraft>(4, EditorBarberDraft.Encode, static (ref NetReader r) => EditorBarberDraft.Decode(ref r),
            static (m, ctx) => { if (!ctx.OverHiddenLines) OnDraft(ctx.Sender, m); }, NetDirection.ToServer)
        .Register<EditorOwnSize>(5, EditorOwnSize.Encode, static (ref NetReader r) => EditorOwnSize.Decode(ref r),
            static (m, ctx) => { if (!ctx.OverHiddenLines) OnOwnSize(ctx.Sender, m); }, NetDirection.ToClient)
        .Register<EditorPresetTiles>(6, EditorPresetTiles.Encode, static (ref NetReader r) => EditorPresetTiles.Decode(ref r),
            static (m, ctx) => { if (!ctx.OverHiddenLines) CharacterEditorPresets.OnTiles(ctx.Sender, m); }, NetDirection.ToClient);

    // ---- Joined client ----

    private static NetPeer? Server => CharacterEditorOpenNet.Server() is { IsServer: true, State: NetPeerState.Ready } s &&
        s.HasChannel(CharacterEditorOpenNet.ChannelName) ? s : null;

    /// <summary>The server this client joined takes whole drafts.</summary>
    internal static bool ServerTakesDrafts => Server is not null;

    internal static void Opened(long opening)
    {
        lock (Sync)
        {
            _client = (opening, CharacterEditorOpenNet.Server(), false);
            // a visit without a draft matters only to a server that had one of this player: what it still expects is over
            if (VisitServer() is not { } server || !ReferenceEquals(server, _saidTo)) return;
            TryNews(opening, EditorBarberNews.Opened);
        }
    }

    private static NetPeer? VisitServer()
    {
        if (Server is not { } server) return null;
        _client.Server ??= server;  // the barber may have opened before there was a link
        return ReferenceEquals(server, _client.Server) ? server : null;
    }

    // A failed announcement is retried only on another edit or on Apply. Report only the final failure.
    private static string? TryNews(long opening, byte what)
    {
        try { return SendNews(new((ulong)opening, what)) ? null : "the network could not send the draft announcement"; }
        catch (ArgumentException e) { return e.Message; }
    }

    internal static void Staged(long opening, bool any)
    {
        lock (Sync)
        {
            if (opening <= 0 || opening != _client.Opening || any == _client.Announced || VisitServer() is not { } server) return;
            _saidTo = server;
            var failure = TryNews(opening, any ? EditorBarberNews.Staged : EditorBarberNews.Nothing);
            _client.Announced = any && failure is null;
        }
    }

    /// <summary>The barber closed. <paramref name="layer"/> null: cancelled, or nothing left that the game has no place for.
    /// <paramref name="own"/>: the shape the character has, as far as this game knows it.</summary>
    internal static void Finished(long opening, LookOverlayValue? layer, ReadOnlySpan<byte> setup, BodyShape? own = null)
    {
        lock (Sync)
        {
            if (opening <= 0 || opening != _client.Opening) return;
            var server = VisitServer();
            var (_, peer, announced) = _client;
            _client = default;
            if (server is null)
            {
                if (layer is { IsEmpty: false } && peer is not null && ReferenceEquals(peer, _saidTo))
                    NotSaved(layer, "the connection to the server changed or closed");
                return;
            }
            if (layer is not { IsEmpty: false })
            {
                if (announced) TryNews(opening, EditorBarberNews.Nothing);
                return;
            }
            _saidTo = server;
            if (!announced && TryNews(opening, EditorBarberNews.Staged) is { } failure)
            {
                NotSaved(layer, failure);
                return;
            }
            string reason;
            try
            {
                var json = Write(layer, own);
                // Only very many bones changed in one visit are that long: the rest of the choice isn't lost with them.
                var bonesLeft = layer.Shape is not null && !Fits(json) && Fits(json = Write(layer, own, ownBones: false));
                if (!Fits(json)) reason = "the draft exceeds the 32 KiB limit";
                else if (!ReferenceEquals(server, Server)) reason = "the connection to the server changed or closed";
                else if (SendDraft(new((ulong)opening, setup.ToArray(), json)))
                {
                    if (bonesLeft)
                        Log(LogLevel.Warn, "Your barber draft was sent without what it changed about mods' bones (ears, tails and such): that " +
                            "exceeds the 32 KiB limit. Change fewer of them in one visit");
                    return;
                }
                else reason = "the network could not send the draft";
            }
            catch (ArgumentException e) { reason = e.Message; }
            if (ReferenceEquals(server, Server)) TryNews(opening, EditorBarberNews.Nothing);  // release the server's wait
            NotSaved(layer, reason);
        }
    }

    private static bool Fits(string json) => Encoding.UTF8.GetByteCount(json) <= EditorBarberDraft.LayerBytes;

    private static void NotSaved(LookOverlayValue layer, string reason)
    {
        var shape = layer.Shape is null ? "" : " (including body shape)";
        Log(LogLevel.Warn, $"The modded part of your barber draft{shape} was not saved on the server: {reason.ReplaceLineEndings(" ")}");
    }

    internal static void OnClientDisconnected()
    {
        lock (Sync) (_own, _ownFrom, _saidTo, _client) = (null, null, null, default);
        CharacterEditorPresets.OnClientDisconnected();
    }

    /// <summary>The own character's shape with its proportions, as this server told it. Null: it told none.</summary>
    internal static BodyShape? OwnShape
    {
        get { lock (Sync) return _own is not null && ReferenceEquals(_ownFrom, Server) ? _own : null; }
    }

    internal static void OnOwnSize(NetPeer from, EditorOwnSize m)
    {
        if (!ReferenceEquals(from, Server)) return;
        lock (Sync) (_own, _ownFrom) = (Read<LookShapeValue>(m.Shape)?.ToShape(), from);
        CharacterEditorShape.OwnMayHaveChanged(any: false);  // what is drawn comes with everybody's frames
    }

    // ---- Server ----

    private static bool Serves(NetPeer from) => from is { IsServer: false, State: NetPeerState.Ready } && from.Player.IsPlayer &&
        ReferenceEquals(CharacterEditorOpenNet.ReadyPeer(from.Player), from) &&
        !(CharacterEditorRuntime.Host is { IsHosting: true } host && host.LocalPlayer == from.Player);  // its own drafts go in process

    internal static void OnNews(NetPeer from, EditorBarberNews m)
    {
        if (!Serves(from) || m.Opening is 0 or > long.MaxValue || m.What is < EditorBarberNews.Opened or > EditorBarberNews.Nothing) return;
        var identity = AppearanceRuntime.BarberIdentity(from.Player);
        lock (Sync)
        {
            var v = VisitOf(from);
            if (m.Opening < v.Opening || m.Opening <= v.Finished) return;
            if (m.Opening > v.Opening)
            {
                // A new visit can end a hold, but it cannot keep restarting the same game update's clock.
                if (v.HeldSince >= 0) v.NoHoldBefore = CharacterEditorOpenNet.Now() + NoHoldMs;
                v.End();
                v.Opening = m.Opening;
                v.Player = from.Player;
                v.Identity = identity ?? default;
            }
            if (identity is null || v.Player != from.Player || v.Identity != identity || v.Expired(CharacterEditorOpenNet.Now()))
            {
                v.End();
                return;
            }
            if (m.What == EditorBarberNews.Staged) v.Staged = true;
            else if (m.What == EditorBarberNews.Nothing)
            {
                v.Staged = false;
                if (v.HeldSince >= 0)
                {
                    v.NoHoldBefore = CharacterEditorOpenNet.Now() + NoHoldMs;
                    v.End();
                }
            }
        }
    }

    internal static void OnDraft(NetPeer from, EditorBarberDraft m)
    {
        if (!Serves(from)) return;
        var now = CharacterEditorOpenNet.Now();
        var identity = AppearanceRuntime.BarberIdentity(from.Player);
        lock (Sync)
        {
            if (!Visits.TryGetValue(from, out var v) || !v.Staged || m.Opening != v.Opening || m.Opening <= v.Finished ||
                v.Expired(now)) return;
            if (v.Player != from.Player || v.Identity != identity || now < v.NoDraftBefore)
            {
                v.End();
                return;
            }
            v.Staged = false;
            (v.Finished, v.NoDraftBefore) = (m.Opening, now + BetweenDraftsMs);
            if (ReadLayer(m.Layer, out var invalidSize) is not { } read)
            {
                Drop(from, "it can't be read");
                return;
            }
            var layer = Known(read, out var unknown);
            if (invalidSize || read.Shape is not null && layer.Shape is null)
                Log(LogLevel.Warn, $"player {from.Player.Value}: kept the previous body size because a requested factor was not finite and positive, or a bone's adjustment was none");
            if (unknown.Count != 0) Log(LogLevel.Info, $"player {from.Player.Value}: the barber draft goes on without {string.Join(", ", unknown.Take(8))}: not this server's");
            layer.MissingPreset = read.Preset != 0 && layer.Preset == 0 && !CharacterCatalog.IsGamePreset(new(read.Preset));
            if (layer.IsEmpty && !layer.MissingPreset) return;
            v.Draft = (layer, CharacterLook.DecodeComponent(m.Setup), now);
        }
    }

    /// <summary>An update of the game's for this player waits: a draft with the rest of the choice is on its way, or here.</summary>
    internal static bool Holds(EntityId player)
    {
        lock (Sync)
        {
            if (Visits.Count == 0 || Of(player) is not { } v) return false;
            if (!v.Staged && v.Draft is null) return false;
            var now = CharacterEditorOpenNet.Now();
            if (now < v.NoHoldBefore) return false;
            if (v.HeldSince < 0) v.HeldSince = now;
            return !v.Expired(now);
        }
    }

    /// <summary>The barber visit of a joined player that spoke of one, else null.</summary>
    internal static long? OpeningOf(EntityId player)
    {
        lock (Sync) return Visits.Count != 0 && Of(player) is { } v ? (long)v.Opening : null;
    }

    /// <summary>Each server tick, before the players' looks are read: drafts whose game half is there become one change.</summary>
    internal static void Pump(IReadOnlyList<EntityId> players, Func<EntityId, CharacterLook?> gameOf)
    {
        List<(NetPeer Peer, Visit Visit, ulong Opening)>? due = null;
        lock (Sync)
        {
            if (Visits.Count == 0 && Owed.Count == 0) return;
            foreach (var (peer, v) in Visits)
                if (v.Staged || v.Draft is not null) (due ??= []).Add((peer, v, v.Opening));
            TellOwedLocked(players);
        }
        if (due is null) return;
        foreach (var (peer, visit, opening) in due)
        {
            var player = visit.Player;
            var now = CharacterEditorOpenNet.Now();
            try
            {
                var valid = Serves(peer) && peer.Player == player && AppearanceRuntime.BarberIdentity(player, players) == visit.Identity;
                (LookOverlayValue Layer, CharacterLook Game, long At) draft;
                lock (Sync)
                {
                    if (Visits.GetValueOrDefault(peer) != visit || visit.Opening != opening || visit.Expired(now)) continue;
                    if (!valid) { visit.End(); continue; }
                    if (visit.Draft is not { } waiting) continue;
                    draft = waiting;
                }
                var waited = now - draft.At;
                if (waited < GiveUpMs)
                {
                    var game = gameOf(player);
                    if (game is null || game != draft.Game && waited < GameMs) continue;
                    if (Apply(player, draft.Layer, game, (long)opening) is null) continue;
                }
            }
            catch (Exception e) when (e is KilnUnavailableException or InvalidOperationException or ArgumentException or InvalidDataException)
            {
                Log(LogLevel.Warn, $"player {player.Value}: the barber draft can't be applied: {e.Message}");
            }
            lock (Sync) if (visit.Opening == opening) visit.End();
        }
    }

    /// <summary>Server: the shape of a character changed. Its own player's client gets it whole: the frames everybody gets have
    /// the proportions resolved to bones, and a slider has to start somewhere.</summary>
    internal static void OwnShapeChanged(EntityId player, BodyShape? shape)
    {
        if (!player.IsPlayer) return;
        var normal = shape is null || shape.IsNormal;
        var owner = normal ? CharacterKey.None : AppearanceRuntime.HeldBarberKey(player);  // takes the look lock before Sync
        lock (Sync)
        {
            if (normal && !Told.Contains(player))
            {
                Owed.Remove(player);
                return;
            }
            Owed[player] = (normal ? BodyShape.Normal : shape!, owner, CharacterEditorOpenNet.Now());
        }
    }

    private static void TellOwedLocked(IReadOnlyList<EntityId> players)
    {
        if (Owed.Count == 0) return;
        foreach (var (player, (shape, owner, since)) in Owed.ToArray())
        {
            if (players.Contains(player) && CharacterEditorOpenNet.ReadyPeer(player) is { } peer)
            {
                // The player number can be reused while a send is waiting for a ready connection.
                if (!shape.IsNormal)
                {
                    var current = AppearanceRuntime.BarberKey(player);
                    if (current.IsNone && CharacterEditorOpenNet.Now() - since < OwedMs) continue;
                    if (current.IsNone || !owner.IsNone && current != owner)
                    {
                        Owed.Remove(player);
                        continue;
                    }
                    if (owner.IsNone) Owed[player] = (shape, current, since);
                }
                try
                {
                    var sent = SendOwn(peer, new(OwnSizeText(player, shape)));
                    if (!sent && CharacterEditorOpenNet.Now() - since < OwedMs) continue;
                    if (sent && shape.IsNormal) Told.Remove(player);
                    else if (sent) Told.Add(player);
                }
                catch (ArgumentException e) { Log(LogLevel.Warn, $"player {player.Value}: couldn't send the body size: {e.Message}"); }
            }
            else if (CharacterEditorOpenNet.Now() - since < OwedMs) continue;  // still joining; or it has no Kiln 1.0
            Owed.Remove(player);
        }
    }

    // The message holds as much as a draft. Own bones that don't fit are left out: that player's client has them as rows too, and
    // takes them from there (CharacterEditorRuntime's OwnShape), but for those of a set it doesn't have. A draft says only what
    // it changes, so they stay.
    private static string OwnSizeText(EntityId player, BodyShape shape)
    {
        if (shape.IsNormal) return "";
        var value = LookShapeValue.From(shape)!;
        var text = JsonSerializer.Serialize(value, CharacterEditorRuntime.OverlayJsonOptions);
        if (value.OwnBones is not { } bones || Fits(text)) return text;
        Log(LogLevel.Info, $"player {player.Value}: {bones.Count} adjusted own bones are more than one message holds: the size goes without them");
        value.OwnBones = null;
        return JsonSerializer.Serialize(value, CharacterEditorRuntime.OverlayJsonOptions);
    }

    internal static void OnPeerLeft(NetPeer peer)
    {
        lock (Sync)
        {
            Visits.Remove(peer);
            Owed.Remove(peer.Player);
            Told.Remove(peer.Player);
        }
        CharacterEditorPresets.OnPeerLeft(peer);
    }

    internal static void OnServerStopping()
    {
        lock (Sync)
        {
            Visits.Clear();
            Owed.Clear();
            Told.Clear();
        }
        CharacterEditorPresets.OnServerStopping();
    }

    private static Visit VisitOf(NetPeer peer) => Visits.TryGetValue(peer, out var v) ? v : Visits[peer] = new();

    private static Visit? Of(EntityId player)
    {
        foreach (var (peer, v) in Visits)
            if (v.Player == player && peer.Player == player && Serves(peer)) return v;
        return null;
    }

    private static void Drop(NetPeer from, string why) => Log(LogLevel.Info, $"player {from.Player.Value}: a barber draft is left out: {why}");
    private static void Log(LogLevel level, string text) => CharacterEditorRuntime.Host.Log(level, text);

    // ---- The layer ----

    /// <summary>What a draft says: no hidden regions (a mod's own switch, no choice at a barber), nothing this Kiln can't name. Of the
    /// own bones only those that aren't as in <paramref name="own"/> (<see cref="LookOverlayValue.OwnBoneChanges"/>): the server may
    /// have more of them than this game knows, and all of them can be more than a message holds.</summary>
    internal static string Write(LookOverlayValue layer, BodyShape? own = null, bool ownBones = true)
    {
        var said = layer.Copy();
        said.Regions = null;
        said.Extra = null;
        if (layer.GamePreset) Say(nameof(LookOverlayValue.GamePreset), true);
        if (said.Shape is { } shape)
        {
            shape.OwnBones = null;
            if (ownBones && Changes(own?.OwnBones, layer.ShapeOf().OwnBones) is { Count: > 0 } changes) Say(nameof(LookOverlayValue.OwnBoneChanges), changes);
        }
        return JsonSerializer.Serialize(said, CharacterEditorRuntime.OverlayJsonOptions);

        void Say<T>(string name, T value) =>
            (said.Extra ??= new(StringComparer.Ordinal))[name] = JsonSerializer.SerializeToElement(value, CharacterEditorRuntime.OverlayJsonOptions);
    }

    // The bones that aren't as they were; an empty value for one that is no longer adjusted.
    private static Dictionary<string, LookBoneValue> Changes(IReadOnlyDictionary<string, BoneAdjustment>? had, IReadOnlyDictionary<string, BoneAdjustment> now)
    {
        var changes = new Dictionary<string, LookBoneValue>(StringComparer.Ordinal);
        foreach (var (name, a) in now)
            if (had is null || !had.TryGetValue(name, out var was) || was != a) changes[name] = LookBoneValue.From(a);
        foreach (var name in had?.Keys ?? [])
            if (!now.ContainsKey(name)) changes[name] = new();
        return changes;
    }

    // Null when what a client says about its own bones is none.
    private static IReadOnlyDictionary<string, BoneAdjustment>? ReadChanges(LookOverlayValue said)
    {
        if (said.OwnBoneChanges is { } read) return read;
        var changes = new Dictionary<string, BoneAdjustment>(StringComparer.Ordinal);
        if (said.Extra?.TryGetValue(nameof(LookOverlayValue.OwnBoneChanges), out var json) != true) return changes;  // an older Kiln, or none
        if (Read<Dictionary<string, LookBoneValue>>(json.GetRawText()) is not { } bones) return null;
        foreach (var (name, value) in bones)
        {
            if (value is not { Valid: true }) return null;
            if (OwnBoneNames.TrySplit(name, out _, out _)) changes[name] = value.ToAdjustment();
        }
        return changes.Values.Count(static a => !a.IsNormal) <= OwnBoneNames.MaxBones ? changes : null;
    }

    private static T? Read<T>(string json) where T : class
    {
        if (json.Length == 0) return null;
        try { return JsonSerializer.Deserialize<T>(json, CharacterEditorRuntime.OverlayJsonOptions); }
        catch (Exception e) when (e is JsonException or NotSupportedException or ArgumentException) { return null; }
    }

    private static LookOverlayValue? ReadLayer(string json, out bool invalidSize)
    {
        invalidSize = false;
        if (Read<LookOverlayValue>(json) is { } layer) return layer;
        // A size written as e.g. "NaN" fails typed JSON decoding. Keep well-formed independent fields.
        try
        {
            if (System.Text.Json.Nodes.JsonNode.Parse(json) is not System.Text.Json.Nodes.JsonObject fields ||
                !fields.Remove(nameof(LookOverlayValue.Shape))) return null;
            invalidSize = true;
            return fields.Deserialize<LookOverlayValue>(CharacterEditorRuntime.OverlayJsonOptions);
        }
        catch (Exception e) when (e is JsonException or NotSupportedException or ArgumentException) { return null; }
    }

    /// <summary>A client's layer with only what this server knows and the game's own barber doesn't decide.</summary>
    internal static LookOverlayValue Known(LookOverlayValue said, out List<string> unknown)
    {
        List<string> left = [];
        var o = new LookOverlayValue
        {
            Body = said.Body is { } body && body is not ((byte)BodyType.Female or (byte)BodyType.Male) ? body : null,
            Preset = Id(said.Preset, "a preset", static id => !CharacterCatalog.IsGamePreset(new(id)) && ModLooks.Preset(id) is not null),
            Voice = Id(said.Voice, "a voice", static id => !CharacterCatalog.IsGameVoice(new(id)) && CharacterCatalog.Voice(new(id)) is not null),
            Hair = Id(said.Hair, "a hairstyle", Style),
            Beard = Id(said.Beard, "a beard", Style),
            HairColor = Id(said.HairColor, "a hair colour", Color),
            BeardColor = Id(said.BeardColor, "a beard colour", Color),
            Skin = Id(said.Skin, "a skin colour", Color),
            EyeBrows = Id(said.EyeBrows, "an eyebrow colour", Color),
            Eyes = Id(said.Eyes, "an eye colour", Color),
            GamePreset = said.Preset == 0 && (said.GamePreset || said.Extra?.GetValueOrDefault(nameof(LookOverlayValue.GamePreset)).ValueKind == JsonValueKind.True),
        };
        if (said.Shape is { } shape && ValidSize(shape) && ReadChanges(said) is { } bones)
        {
            var size = shape.ToShape() with { OwnBones = BodyShape.Normal.OwnBones };
            o.Shape = LookShapeValue.From(size) ?? new();
            o.OwnBoneChanges = bones;
            o.NormalShape = size.IsNormal;
        }
        // A mod's preset may name one of the game's parts: then this server's own copy of the preset defines it, for that slot.
        var given = ModLooks.Preset(o.Preset)?.Parts;
        foreach (var (name, item) in said.Parts ?? [])
        {
            if (LookOverlayValue.TryParsePartKey(name, out var slot) && (item == 0 || CharacterCatalog.Part(new(item)) is { IsMod: true } ||
                    given is not null && given.TryGetValue(slot, out var part) && part.Value == item))
                (o.Parts ??= new(StringComparer.OrdinalIgnoreCase))[slot.ToString()] = item;
            else left.Add("a body part");
        }
        foreach (var (place, part) in said.Places ?? [])
        {
            if (part is not null && (o.Places?.Count ?? 0) < MostPlaces && BodyPlaceCatalog.Place(place) is not null &&
                BodyPlaceCatalog.PartByItem(part.Part) is { } def && BodyPlaceCatalog.Place(BodyPlaceCatalog.ResolvePlace(def.Place)) is not null)
                (o.Places ??= new(StringComparer.Ordinal))[place] = new() { Part = part.Part, Colors = part.Colors is { Length: <= 16 } c ? [.. c] : null };
            else left.Add("a part in a mod's place");
        }
        unknown = left;
        return o;

        uint Id(uint id, string what, Func<uint, bool> known)
        {
            if (id == 0 || known(id)) return id;
            left.Add(what);
            return 0;
        }
        static bool Style(uint id) => !CharacterCatalog.IsGameStyle(new(id)) &&
            (CharacterCatalog.Style(new(id)) is { IsMod: true } || CharacterCatalog.Part(new(id)) is { IsMod: true });
        static bool Color(uint id) => ModLooks.Color(id) is not null;
    }

    // A malformed number is not a request to replace a character's existing size with the game's.
    private static bool ValidSize(LookShapeValue shape)
    {
        static bool Optional(float? f) => f is null || BodyShape.Valid(f.Value);
        static bool Valid(LookProportionsValue.Size? s) => s is null || BodyShape.Valid(s.Length) && BodyShape.Valid(s.Thickness);
        return BodyShape.Valid(shape.Height) && Optional(shape.Width) && Optional(shape.Labels) &&
            Optional(shape.Colliders) && Optional(shape.Step) && Optional(shape.Camera) &&
            (shape.Proportions is not { } p || Valid(p.Head) && Valid(p.Neck) && Valid(p.Torso) && Valid(p.Arms) &&
                Valid(p.Hands) && Valid(p.Legs) && Valid(p.Feet) && (p.Bones is null || p.Bones.Values.All(Valid)));
    }

    internal static void ResetForTests()
    {
        OnServerStopping();
        OnClientDisconnected();
        SendNews = LiveSend;
        SendDraft = LiveSend;
        SendOwn = static (peer, m) => CharacterEditorOpenNet.Channel?.SendTo(peer, m) == true;
        Apply = AppearanceRuntime.ApplyJoinedBarberDraft;
    }
}
