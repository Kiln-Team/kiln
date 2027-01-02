// SPDX-License-Identifier: MIT
namespace Kiln;

/// <summary>Mod data that could not be saved: the memory warning when the heap or the machine ran out, and one sentence on
/// screen (Kiln.Ui draws it; a dedicated server has no screen), once until saves work again. Never throws: it is called
/// from the save paths' own catch blocks.</summary>
internal static class SaveFailures
{
    private static int _shown;
    private static volatile bool _sinceLastSave;

    internal static void Failed(Exception? why = null)
    {
        _sinceLastSave = true;
        try
        {
            if (MemoryWarning.Thrown(why) is { } line) SavesRuntime.Log(LogLevel.Warn, line);
            if (Interlocked.Exchange(ref _shown, 1) == 0) PackageFileNotices.Pending.Enqueue(KilnText.T("saves.not_saved"));
        }
        catch (Exception)  // whatever it is: one caller is an unmanaged callback, where an exception ends the game
        {
            Volatile.Write(ref _shown, 0);  // not said: the next failure says it
        }
    }

    /// <summary>A world save went through. With no failure since the one before, the next failure is said again.</summary>
    internal static void Saved()
    {
        if (!_sinceLastSave) Volatile.Write(ref _shown, 0);
        _sinceLastSave = false;
    }

    internal static void Reset() => (_shown, _sinceLastSave) = (0, false);
}

/// <summary>Only allocated after a stop, for good or not (<see cref="CanEnd"/>). The existing saves pump runs at least once every
/// 25 steps, even with no further save requests. A new connection may occupy the very same player slot.</summary>
internal sealed class WorldSaveWarning(WorldSavingStoppedEvent stop, long now, bool canEnd = false)
{
    /// <summary>A save that began and was not finished: one that is finished after all ends the warning.</summary>
    internal bool CanEnd { get; } = canEnd;
    // Kiln.Blocks owns kiln:notice, the host's overlay and the chat fallback. Avoid a reverse assembly dependency.
    internal static Func<EntityId, string, bool>? Deliver;
    internal WorldSavingStoppedEvent Stop { get; } = stop;
    private readonly Dictionary<EntityId, (uint Handle, ulong Joined, long Next)> _sent = [];
    private long _nextLog = now + 600_000;
    private readonly string _text = KilnText.T("saves.stopped", ("time", stop.Since.ToString("yyyy-MM-dd HH:mm:ss 'UTC'", System.Globalization.CultureInfo.InvariantCulture)));

    internal void Pump()
    {
        try
        {
            var time = Environment.TickCount64;
            LogIfDue(time);
            if (Deliver is { } send && Players.Available) Tell(time, Players.All, send);
        }
        catch (Exception) { } // an unavailable service must never break the save pump
    }

    internal void LogIfDue(long time)
    {
        if (time < _nextLog) return;
        _nextLog = time + 600_000;
        SavesRuntime.Log(LogLevel.Error, $"Kiln.Saves: {_text.Replace('\n', ' ')} ({Stop.Reason})");
    }

    internal void Tell(long time, IReadOnlyList<Player> players, Func<EntityId, string, bool> send)
    {
        foreach (var old in _sent.Keys.Where(id => !players.Any(p => p.Entity == id && p.InGame)).ToArray())
            _sent.Remove(old);
        foreach (var p in players)
        {
            if (p.Entity.IsNone || !p.InGame || (p.IsInGameplayKnown && !p.IsInGameplay)) continue;
            if (_sent.TryGetValue(p.Entity, out var last) && last.Handle == p.Handle && last.Joined == p.JoinedStep && time < last.Next) continue;
            var delivered = false;
            try { delivered = send(p.Entity, _text); }
            catch (Exception) { } // one player cannot silence the others
            _sent[p.Entity] = (p.Handle, p.JoinedStep, time + (delivered ? 300_000 : 5_000));
        }
    }
}

internal static unsafe partial class SavesRuntime
{
    private static volatile WorldSaveWarning? _warning;
    internal static WorldSavingStoppedEvent? SavingStopped => _warning?.Stop;
    internal static void ClearStop() => _warning = null;

    /// <summary>The world file was written. Kiln's other stops refuse every later write, so only the warning about a save
    /// that took too long ends here.</summary>
    private static void SavedAfterAll()
    {
        if (_warning is { CanEnd: true }) _warning = null;
    }

    private static void StopSaving(DateTimeOffset since, uint reason)
    {
        // a stop for good takes the place of a save that isn't finished yet, which may still end well
        if (_warning is { } known && (!known.CanEnd || reason == SavesNative.StopUnfinished)) return;
        var stopped = new WorldSavingStoppedEvent(since, reason switch
        {
            SavesNative.StopIncomplete => KilnText.T("saves.incomplete"),
            SavesNative.StopHook => KilnText.T("saves.hook_failed"),
            SavesNative.StopUnfinished => KilnText.T("saves.unfinished"),
            _ => KilnText.T("saves.unsafe"),
        });
        _warning = new WorldSaveWarning(stopped, Environment.TickCount64, reason == SavesNative.StopUnfinished);
        _warning.Pump();
        if (Events.HasSubscribers<WorldSavingStoppedEvent>()) Events.Post(stopped);
    }
}
