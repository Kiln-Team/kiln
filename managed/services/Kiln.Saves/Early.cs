// SPDX-License-Identifier: MIT
namespace Kiln;

// What a mod stored while no world's data was open. A brand-new world has no id when a dedicated server's mods load, so what
// their OnLoad stores is in memory only, and opening the world replaces what is in memory. It goes into that world only when
// it can be told apart safely from data that belongs elsewhere:
//   - the world is a new one (the game's sign, revision 0, no world file) and Kiln has no record of it;
//   - it is the first world this process opens: what is stored after a world closed may be about the closed one;
//   - it was stored since this world's server started: a game client's menu, and a server it joined, are before that;
//   - the world has no value under the key.
// Everything else is dropped, with one warning for each mod. An id-less world (kept in memory until its first save) keeps its
// early values under the same rules for the process and the server.
//
// Kiln's own services keep records through the same classes (Kiln.Content's list of placed things), under contexts without
// a native owner. This is not about them: they make their record again once the world has loaded, as they always have.
internal sealed unsafe partial class WorldStore
{
    /// <summary>A world was opened, loaded or adopted in this process (test kit: in this session).</summary>
    private bool _hadWorld;

    /// <summary>What was in memory with no world open when the game's load was reported, until the world has opened.</summary>
    private HeldEarly? _early;

    /// <summary>Manifests the last load found in the world's folder, usable or not.</summary>
    private int _storedManifests;

    private sealed record EarlyValue(string Scope, string Mod, string Key, Slot Slot);
    private sealed record HeldEarly(List<EarlyValue> Values, bool NewWorld, bool First);

    private static string? ModDataApi(string scope) =>
        scope.StartsWith("world/", StringComparison.Ordinal) ? "WorldData"
        : scope.StartsWith("player/", StringComparison.Ordinal) ? "PlayerData"
        : scope.StartsWith("character/", StringComparison.Ordinal) || scope.StartsWith("server-character/", StringComparison.Ordinal) ? "CharacterData"
        : scope.StartsWith("carried/", StringComparison.Ordinal) || scope.StartsWith("server-carried/", StringComparison.Ordinal) ? "CharacterData.Carried"
        : null;

    private List<EarlyValue> ModValuesInMemory()
    {
        var kilns = _watched.Where(m => m.Owner == 0).Select(m => m.Info.Id).ToHashSet(StringComparer.Ordinal);
        return [.. _bundles.Values.Where(b => ModDataApi(b.Scope) != null && !kilns.Contains(b.Mod)).SelectMany(b => b.Keys
            .Where(k => k.Value.Value != null || k.Value.Json is not (null or "null"))
            .Select(k => new EarlyValue(b.Scope, b.Mod, k.Key, k.Value)))];
    }

    /// <summary>The game's load is reported and no world is open: what mods stored is held until the world has opened.
    /// The slots stay in memory; a load replaces them, and <see cref="SettleEarly"/> decides.</summary>
    private void HoldEarly(bool newWorld) => _early = new(ModValuesInMemory(), newWorld, !_hadWorld);

    /// <summary>The world has opened: <paramref name="idless"/> for one without an id yet, whose memory was not replaced.
    /// Each held value goes into the world or is dropped.</summary>
    private void SettleEarly(bool idless)
    {
        if (_early is not { } early) return;
        _early = null;
        var why = !early.First ? "a world was already open in this session"
            : idless ? null
            : LoadDeferred ? "this world's mod data cannot be read yet"
            : !early.NewWorld ? "the world that opened is not a new one"
            : Generation != 0 || _storedManifests != 0 ? "Kiln already has a record of this world"
            : null;
        var dropped = new List<(EarlyValue Value, string Why)>();
        foreach (var v in early.Values)
        {
            var reason = why ?? (v.Slot.ServerSession != Lifecycle.ServerSession ? "it was stored before this world's server started" : null);
            if (reason == null && !idless && !Restore(v)) reason = "the world has a value under that key";
            if (reason == null) continue;
            dropped.Add((v, reason));
            if (idless && FindBundle(v.Scope) is { } b && b.Keys.TryGetValue(v.Key, out var now) && ReferenceEquals(now, v.Slot))
                b.Keys.Remove(v.Key);
        }
        WarnDropped(dropped);
    }

    // The same slot: an object the mod got before the load stays the stored one.
    private bool Restore(EarlyValue v)
    {
        if (!_bundles.TryGetValue(v.Scope, out var b)) _bundles[v.Scope] = b = new Bundle(v.Scope, v.Mod);
        return b.Keys.TryAdd(v.Key, v.Slot);
    }

    private static void WarnDropped(IEnumerable<(EarlyValue Value, string Why)> dropped)
    {
        foreach (var mod in dropped.GroupBy(d => d.Value.Mod, StringComparer.Ordinal))
        {
            var names = mod.Select(d => $"{ModDataApi(d.Value.Scope)} \"{d.Value.Key}\"").Distinct(StringComparer.Ordinal).ToList();
            var list = string.Join(", ", names.Take(5)) + (names.Count > 5 ? $" and {names.Count - 5} more" : "");
            SavesRuntime.Log(LogLevel.Warn, $"Kiln.Saves: mod {mod.Key}: what it stored while no world's data was open is dropped " +
                                            $"({string.Join("; ", mod.Select(d => d.Why).Distinct())}): {list}. " +
                                            "Store world, player and character data from WorldLoadedEvent on.");
        }
    }
}
