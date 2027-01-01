// SPDX-License-Identifier: MIT
namespace Kiln;

// What a mod stored while no world's data was open. A brand-new world has no id when a dedicated server's mods load, so what
// their OnLoad stores is in memory only, and opening the world replaces what is in memory. It goes into that world only when
// it can be told apart safely from data that belongs elsewhere:
//   - the world is a new one (the game's sign, revision 0, no world file) and Kiln has no record of it;
//   - it is the first world this process opens: what is stored after a world closed may be about the closed one;
//   - it was stored since this world's server started: a game client's menu, and a server it joined, are before that
//     (an object from Get counts from the first time it was asked for, whatever was changed in it since);
//   - the world has no value under the key.
// Everything else is dropped, with one warning for each mod and world. An id-less world (kept in memory until its first save)
// keeps its early values under the same rules for the process and the server.
//
// A world whose folder cannot be read yet (a deferred load) is asked for again about once a second, and every try replaces
// what is in memory. A world that may take early values has them back after each try, with what its mods stored meanwhile;
// whether Kiln has a record of it is known at the try that reads it. For any other world they are dropped at every try, as
// before, and named in one warning once it is read or closes.
//
// Kiln's own services keep records through the same classes (Kiln.Content's list of placed things), under contexts without
// a native owner. This is not about them: they make their record again once the world has loaded, as they always have.
internal sealed unsafe partial class WorldStore
{
    /// <summary>A world was opened, loaded or adopted in this process (test kit: in this session).</summary>
    private bool _hadWorld;

    /// <summary>What was in memory with no world open when the game's load was reported, or before a deferred load is tried
    /// again, until the world has opened or the try is over.</summary>
    private HeldEarly? _early;

    /// <summary>The open world may take what is stored before its data is read: a new one, the process's first.</summary>
    private bool _takesEarly;

    /// <summary>Manifests the last load found in the world's folder, usable or not.</summary>
    private int _storedManifests;

    /// <summary>What was dropped for the world that opens, by mod, until <see cref="TellDropped"/>.</summary>
    private readonly SortedDictionary<string, DroppedValues> _dropped = new(StringComparer.Ordinal);

    private sealed record EarlyValue(string Scope, string Mod, string Key, Slot Slot);
    /// <param name="Values">The values, in memory until a load replaces them.</param>
    /// <param name="Why">Why this world takes none of them; null: it may.</param>
    private sealed record HeldEarly(List<EarlyValue> Values, string? Why);
    private sealed class DroppedValues
    {
        public readonly List<string> Names = [], Why = [];
    }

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
    private void HoldEarly(bool newWorld)
    {
        var why = ProvisionalWorld != Guid.Empty ? "it was stored before this world's data was read"
            : _hadWorld ? "a world was already open in this session" : !newWorld ? "the world that opened is not a new one" : null;
        _takesEarly = why == null;
        _early = new(ModValuesInMemory(), why);
    }

    /// <summary>A deferred load is tried again: the same for what is in memory now.</summary>
    private void HoldForRetry() => _early = new(ModValuesInMemory(), _takesEarly ? null : "this world's mod data could not be read yet");

    /// <summary>The world has opened, or its folder still cannot be read; <paramref name="idless"/>: it has no id yet, and its
    /// memory was not replaced. Each held value goes into the world or is dropped.</summary>
    private void SettleEarly(bool idless)
    {
        if (_early is { } early)
        {
            _early = null;
            var why = early.Why ?? (!idless && !LoadDeferred && (Generation != 0 || _storedManifests != 0) ? "Kiln already has a record of this world" : null);
            foreach (var v in early.Values)
            {
                var reason = why ?? (v.Slot.ServerSession != Lifecycle.ServerSession ? "it was stored before this world's server started" : null);
                if (reason == null && !idless && !Restore(v)) reason = "the world has a value under that key";
                if (reason == null) continue;
                Dropped(v, reason);
                if (idless && FindBundle(v.Scope) is { } b && b.Keys.TryGetValue(v.Key, out var now) && ReferenceEquals(now, v.Slot))
                    b.Keys.Remove(v.Key);
            }
        }
        if (!LoadDeferred) TellDropped();  // else the next tries can drop more
    }

    // The same slot: an object the mod got before the load stays the stored one.
    private bool Restore(EarlyValue v)
    {
        if (!_bundles.TryGetValue(v.Scope, out var b)) _bundles[v.Scope] = b = new Bundle(v.Scope, v.Mod);
        return b.Keys.TryAdd(v.Key, v.Slot);
    }

    /// <summary>A hosted world stops, right before <see cref="CloseWorld"/>: with its data never opened (the game could not load
    /// the save) or never read, what mods stored for it goes with it, and that is said too.</summary>
    internal void DropUnopened()
    {
        if (LoadDeferred || (WorldId == null && ProvisionalWorld == Guid.Empty))
            foreach (var v in ModValuesInMemory())
                Dropped(v, LoadDeferred ? "the world closed before its mod data could be read" : "the world closed before its mod data opened");
        TellDropped();
    }

    /// <summary>The world closes: the next one starts with nothing held and nothing to tell.</summary>
    private void ForgetEarly()
    {
        _early = null;
        _takesEarly = false;
        _dropped.Clear();
    }

    private void Dropped(EarlyValue v, string why)
    {
        if (!_dropped.TryGetValue(v.Mod, out var mod)) _dropped[v.Mod] = mod = new DroppedValues();
        var name = $"{ModDataApi(v.Scope)} \"{v.Key}\"";
        if (!mod.Names.Contains(name)) mod.Names.Add(name);
        if (!mod.Why.Contains(why)) mod.Why.Add(why);
    }

    private void TellDropped()
    {
        foreach (var (mod, d) in _dropped)
        {
            var list = string.Join(", ", d.Names.Take(5)) + (d.Names.Count > 5 ? $" and {d.Names.Count - 5} more" : "");
            SavesRuntime.Log(LogLevel.Warn, $"Kiln.Saves: mod {mod}: what it stored while no world's data was open is dropped " +
                                            $"({string.Join("; ", d.Why)}): {list}. " +
                                            "Store world, player and character data from WorldLoadedEvent on.");
        }
        _dropped.Clear();
    }
}
