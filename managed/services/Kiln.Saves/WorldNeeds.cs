// SPDX-License-Identifier: MIT
using System.Globalization;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace Kiln;

/// <summary>
/// The mark of a world that an older Kiln has no room for (since 1.1.2): <c>needs-kiln.json</c> in the world's own folder
/// (<c>kiln/data/worlds/&lt;id&gt;/</c>), so it goes wherever the world's mod data goes. Kiln's launcher and kilnctl read it
/// before somebody goes back to an older Kiln (crates/kiln-manage/src/saves/older_kiln.rs); Kiln itself does nothing with it.
/// </summary>
/// <remarks>
/// <para>After each world save: what the world has now is compared with what a Kiln before 1.1.2 has room for. A world that
/// fits has no such file, and nothing is written or logged for it.</para>
/// <para><b>When a reason goes.</b> How many different templates stand in a world is what the save itself held, so a later save with
/// fewer takes that reason away. Items and the template list follow the mods that are loaded, and a mod can be off for
/// one start and back at the next: those reasons stay.</para>
/// <para><b>The template list of an older Kiln.</b> Kiln 0.2.0-dev.33.29 to 1.0.5 has room for 16,384 templates, but makes the game's list
/// of 13,000 longer only before a world's first template, and a dedicated server loads its C# mods after that. It then goes by the
/// number it kept of an earlier start (<c>kiln/data/content/template-room.json</c>). A server that never ran with these mods on such a
/// Kiln has none, and would lose what is made of the templates past the 13,000th. So <see cref="KeepForOlder"/> leaves it that number.</para>
/// <para><b>Later versions</b> add reasons of their own kind with the Kiln they need. One this Kiln does not know stays as it is.</para>
/// </remarks>
internal static class WorldNeeds
{
    internal const string FileName = "needs-kiln.json";
    internal const string Items = "items", ListedTemplates = "templates-list", PlacedTemplates = "templates-placed";
    private const int Format = 1;
    private const long MostBytes = 64 * 1024;

    /// <summary>The first Kiln whose lists grow, and what the ones before it have room for.</summary>
    private const string Grows = "1.1.2";
    // kiln-game-value: not a game value: what Kiln before 1.1.2 has room for (the game's own, and the template list as it was made longer since 33.29).
    internal const uint ItemRoom = 8192, PlacedRoom = 8192, ListRoom = 16384;
    // kiln-game-value: not a game value: the list of that Kiln's first start, and the places it keeps free in it (kSpare of its gamedata_template_room.h).
    internal const uint FirstListRoom = 13000, FirstListSpare = 64;

    /// <summary>One thing the world was looked at for. <paramref name="Count"/> null: not known now.</summary>
    internal readonly record struct Look(string Kind, uint Room, uint? Count, bool Goes);

    /// <summary>The world folder that was seen to have no mark: nothing to read again until the next world.</summary>
    private static volatile string? _without;

    /// <summary>What a list of the world holds: the game's own and the mods'.</summary>
    internal readonly record struct Held(uint Game, uint Mods)
    {
        public uint All => Game + Mods;
    }

    /// <summary>The world folder whose older Kiln was seen to know the length it needs.</summary>
    private static volatile string? _kept;

    /// <summary>Tests: what the limits service and kiln.saves say.</summary>
    internal static Func<string, Held?> Used = Counted;
    internal static Func<ulong, uint?> Placed = SavesTemplatesNative.Needed;

    private static Held? Counted(string limit)
    {
        try
        {
            return Limits.GetRoom(limit, CapacityWorldKind.Server) is { Ok: true, Budget: var b } ? new Held(b.GameUsed, b.KilnUsed + b.Reserved) : null;
        }
        catch (KilnUnavailableException)
        {
            return null;
        }
    }

    /// <summary>Another world, or the same one again: what was seen of the last one does not count.</summary>
    public static void WorldOpens()
    {
        _without = _kept = null;
        _unasked = false;
    }

    /// <summary>A limit that could not be asked was said for this world.</summary>
    private static volatile bool _unasked;

    /// <summary>What a list holds, or null. Whatever goes wrong with the question stays here: what follows a written save in this
    /// event (the characters, whoever asked for the save, the end of a session) needs none of it.</summary>
    private static Held? Ask(string limit)
    {
        try
        {
            return Used(limit);
        }
        catch (Exception e)
        {
            if (!_unasked) SavesRuntime.Log(LogLevel.Warn, $"Kiln.Saves: how full {limit} is can't be asked ({e.Message}); {FileName} goes without it");
            _unasked = true;
            return null;
        }
    }

    /// <summary>The world file of this save is written (the tick thread). The file is the writer's, as the save's own files are.</summary>
    public static void Written(string root, string worldId, ulong saveSeq)
    {
        var templates = Ask("content.templates");
        Look[] now =
        [
            new(Items, ItemRoom, Ask("content.items")?.All, Goes: false),
            new(PlacedTemplates, PlacedRoom, Placed(saveSeq), Goes: true),
            new(ListedTemplates, ListRoom, templates?.All, Goes: false),
        ];
        var longer = templates is { } t && t.All > FirstListRoom && _kept != root;
        if (!longer && !now.Any(l => l.Count > l.Room) && _without == root) return;
        SaveWriter.Shared.Background(new SaveWriter.FileJob
        {
            Epoch = 0, Root = "", WorldId = worldId, What = $"the world's {FileName}",
            Work = () =>
            {
                var disk = Keep(root, now);
                if (longer) KeepForOlder(root, templates!.Value, ref disk);
                return disk;
            },
        });
    }

    /// <summary>The number an older Kiln goes by at its first start, unless the one that is there is enough for the longer list.</summary>
    private static void KeepForOlder(string root, Held templates, ref DiskTime disk)
    {
        var path = Path.Combine(root, "..", "..", "content", "template-room.json");
        try
        {
            path = Path.GetFullPath(path);
            string? mods = null;  // that Kiln's name for the mods it counted; without it the number doesn't count
            uint? n = null;
            if (new FileInfo(path) is { Exists: true, Length: <= MostBytes })
            {
                try
                {
                    if (JsonNode.Parse(File.ReadAllBytes(path)) is JsonObject before) (mods, n) = (Text(before, "mods"), Number(before, "templates"));
                }
                catch (Exception e) when (Damaged(e)) { }  // no number for that Kiln either
            }
            if (mods == null || n == null || (ulong)templates.Game + n.Value + FirstListSpare <= FirstListRoom)
            {
                Directory.CreateDirectory(Path.GetDirectoryName(path)!);
                var kept = new JsonObject { ["format"] = 1, ["mods"] = mods ?? "", ["templates"] = templates.Mods };
                WorldStore.WriteAtomic(path, JsonSerializer.SerializeToUtf8Bytes(kept), ref disk, WorldStore.Durability.Through);
            }
            _kept = root;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            SavesRuntime.Log(LogLevel.Warn, $"Kiln.Saves: {path} could not be written ({e.Message}); the next save tries again");
        }
    }

    private static DiskTime Keep(string root, Look[] now)
    {
        var disk = new DiskTime();
        var path = Path.Combine(root, FileName);
        try
        {
            var before = Read(path, out var there, out var later);
            if (later) return disk;  // a format of a later Kiln: its to keep
            JsonObject? after;
            List<string> said;
            try
            {
                (after, said) = Merge(before, now, DateTime.UtcNow);
            }
            catch (Exception e) when (Damaged(e))  // in one of its reasons
            {
                before = null;
                (after, said) = Merge(null, now, DateTime.UtcNow);
            }
            if (after == null)
            {
                if (before != null) File.Delete(path);
                if (before != null || !there) _without = root;
            }
            else if (!JsonNode.DeepEquals(before, after))
            {
                Directory.CreateDirectory(root);
                WorldStore.WriteAtomic(path, JsonSerializer.SerializeToUtf8Bytes(after, Indented), ref disk, WorldStore.Durability.Through);
            }
            foreach (var line in said) SavesRuntime.Log(LogLevel.Info, line);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            // The world and its mod data are saved. Only the question before going back depends on this file, and the next save tries again.
            SavesRuntime.Log(LogLevel.Warn, $"Kiln.Saves: {FileName} of this world could not be written ({e.Message}); the next save tries again");
        }
        return disk;
    }

    private static readonly JsonSerializerOptions Indented = new() { WriteIndented = true };

    /// <summary>The mark, or null: none there, or one nobody can read (then <paramref name="there"/> is true).</summary>
    internal static JsonObject? Read(string path, out bool there, out bool later)
    {
        there = later = false;
        var file = new FileInfo(path);
        if (!file.Exists) return null;
        there = true;
        if (file.Length > MostBytes) return null;
        try
        {
            if (JsonNode.Parse(File.ReadAllBytes(path)) is not JsonObject o) return null;
            if (o["format"] is not JsonValue f || !f.TryGetValue(out int format)) return null;
            later = format > Format;
            return format == Format && o["reasons"] is JsonArray ? o : null;
        }
        catch (Exception e) when (Damaged(e))
        {
            return null;
        }
    }

    /// <summary>What a file that is no JSON throws, and one with a name twice in an object: that shows only when the object is read.</summary>
    private static bool Damaged(Exception e) => e is JsonException or ArgumentException or InvalidOperationException;

    /// <summary>The mark after this look at the world (null: no reason is left), and what is new in it, for the log.</summary>
    internal static (JsonObject? Mark, List<string> Said) Merge(JsonObject? before, IReadOnlyList<Look> now, DateTime at)
    {
        var said = new List<string>();
        var reasons = new JsonArray();
        var had = new Dictionary<string, JsonObject>(StringComparer.Ordinal);
        foreach (var r in before?["reasons"] as JsonArray ?? [])
            if (r is JsonObject o && Text(o, "kind") is { } kind) had.TryAdd(kind, o);
        foreach (var l in now)
        {
            had.Remove(l.Kind, out var old);
            if (l.Count > l.Room)
            {
                if (old != null && Number(old, "count") == l.Count && Text(old, "kiln") == Grows) reasons.Add(old.DeepClone());
                else
                    reasons.Add(new JsonObject
                    {
                        ["kind"] = l.Kind, ["count"] = l.Count, ["room"] = l.Room, ["kiln"] = Grows,
                        ["seen"] = at.ToString("yyyy-MM-dd'T'HH:mm:ss'Z'", CultureInfo.InvariantCulture),
                    });
                if (old == null)
                    said.Add($"Kiln.Saves: this world needs Kiln {Grows} or newer now: {Count(l.Count.Value)} {Words(l.Kind)}, and an older Kiln has room " +
                             $"for {Count(l.Room)}. Make a backup before you go back to an older one");
            }
            else if (old != null && !(l.Goes && l.Count != null)) reasons.Add(old.DeepClone());
            else if (old != null)
                said.Add($"Kiln.Saves: this world is back at {Count(l.Room)} {Words(l.Kind)} or fewer, which an older Kiln has room for");
        }
        foreach (var other in had.Values) reasons.Add(other.DeepClone());  // a later Kiln's
        if (reasons.Count == 0) return (null, said);
        var oldest = reasons.Select(r => Text((JsonObject)r!, "kiln")).Where(v => System.Version.TryParse(v, out _)).MaxBy(v => System.Version.Parse(v!)) ?? Grows;
        return (new JsonObject { ["format"] = Format, ["kiln"] = oldest, ["reasons"] = reasons }, said);
    }

    private static string Words(string kind) => kind switch
    {
        Items => "kinds of items",
        PlacedTemplates => "different things standing in it",
        _ => "different things it can have",
    };

    private static string Count(uint n) => n.ToString("N0", CultureInfo.InvariantCulture);
    private static string? Text(JsonObject o, string key) => o[key] is JsonValue v && v.TryGetValue(out string? s) ? s : null;
    private static uint? Number(JsonObject o, string key) => o[key] is JsonValue v && v.TryGetValue(out uint n) ? n : null;
}
