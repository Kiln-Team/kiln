// SPDX-License-Identifier: MIT
// More than 8,192 different templates standing in one world, on a lab server, player free (run.py drives it). Prints
// "template-save-test: ..." lines to kiln.log:
//   savable   how many templates of this start the game can save at all, by family
//   placed    how many different templates were placed, and where
//   saving / saved    each world save asked for, and its answer
//   there     after a restart: how many of the placed templates stand there as often as before it, and which don't
//   READY     run.py may stop the server
// The templates are always the same of the game's own props, then clones of a barrel. Some props bring others along or go
// away by themselves; with the props first, run.py finds those once, in a small world. All stand in one base, because the
// game saves a prop only inside one. The base lies across x = 3840, a border of the 128 m cubes the save is sorted by.
using System.Text.Json;
using Kiln;

namespace TemplateSaveTest;

/// <summary>kiln/config/template-save-test.json, written by run.py before each start.</summary>
public sealed class TemplateSaveTestConfig
{
    public int Clones { get; set; } = 3800;
    /// <summary>Different templates to place, before the first save.</summary>
    public int Want { get; set; }
    /// <summary>More of them, placed after the first save and followed by a second one.</summary>
    public int More { get; set; }
    /// <summary>All on one side of x = 3840: one cube.</summary>
    public bool OneCube { get; set; }
}

public sealed class TemplateSaveTestMod : Mod
{
    private const string Tag = "template-save-test";
    private const string Barrel = "Prop_Deco_Steppeprops_Barrel_01";
    private const int Props = 4700;
    private static readonly WorldPosition BaseAt = new(3840, 835, 1500);

    private TemplateSaveTestConfig _config = new();
    private string FilePath => Path.Combine(Context.DataDirectory, "placed.json");

    private static Guid CloneOf(int i) => Guid.Parse($"7e57ab1e-5a7e-4d1a-8c00-{i:x12}");

    public override void OnLoad()
    {
        _config = Config.Register<TemplateSaveTestConfig>().Value;
        for (var i = 0; i < _config.Clones; i++)
            Content.Templates.Define(new GameDataClone { Guid = CloneOf(i), Name = $"Kiln_TemplateSave_{i:00000}", Base = Barrel });
        Log.Info($"{Tag}: OnLoad, {_config.Clones} clones, want {_config.Want} more {_config.More} one cube {_config.OneCube}");
        Content.OnReady(e => { _ = Run(); });
    }

    private async Task Ticks(int n)
    {
        for (var i = 0; i < n; i++) await Context.Scheduler.NextTick();
    }

    private async Task<bool> Until(Func<bool> ok, int ticks)
    {
        for (var t = 0; t < ticks && !ok(); t++) await Context.Scheduler.NextTick();
        return ok();
    }

    private async Task Run()
    {
        try
        {
            if (!await Until(() => Spawn.Available && Spawn.WorldRunning && Build.Available, 6000)) throw new InvalidOperationException("no world");
            await Until(() => Content.GameDataDefinitions().All(d => d.State is "registered" or "error"), 3000);
            await Ticks(60);
            if (File.Exists(FilePath)) await Look();
            else await Place();
            Log.Info($"{Tag}: READY");
        }
        catch (Exception e)
        {
            Log.Warn($"{Tag}: threw {e}");
        }
    }

    private static bool Savable(TemplateInfo t) => t is { LoadedByGame: true, NeverSaved: false } && t.Family is not ("None" or "");

    private async Task Place()
    {
        var savable = Spawn.Templates.Where(Savable).ToList();
        Log.Info($"{Tag}: savable {savable.Count} of {Spawn.Templates.Count(t => t.LoadedByGame)} templates, {savable.Count(t => t.Expires)} of them for a time only: " +
                 string.Join(", ", savable.GroupBy(t => t.Family).OrderByDescending(g => g.Count()).Select(g => $"{g.Key} {g.Count()}")));
        var altar = await Spawn.Entity("Home_Base_FlameAltar", BaseAt);
        PlayerBase? home = null;
        await Until(() => (home = Build.Bases.FirstOrDefault(b => b.Half.X > 0 && b.Contains(BaseAt))) is not null, 1800);
        if (home is null) throw new InvalidOperationException("the altar has no base");
        Log.Info($"{Tag}: altar {altar}, base centre {home.Center} half {home.Half}");

        var mine = Enumerable.Range(0, _config.Clones).Select(CloneOf).ToHashSet();
        var order = savable.Where(t => t is { Family: "Prop", Expires: false } && !mine.Contains(t.Id)).OrderBy(t => t.Id).Take(Props)
            .Concat(savable.Where(t => mine.Contains(t.Id))).ToList();
        var placed = new List<Guid>();
        var next = 0;
        await PlaceMore(_config.Want);
        await Save("first");
        if (_config.More > 0)
        {
            await PlaceMore(_config.More);
            await Save("second");
        }

        async Task PlaceMore(int count)
        {
            var end = placed.Count + count;
            var refused = 0;
            while (placed.Count < end && next < order.Count)
            {
                var t = order[next++];
                var at = Slot(placed.Count);
                if (!home.Contains(at)) throw new InvalidOperationException($"{at} is outside the base");
                if (Spawn.TryEntity(t.Id, at, 0, new SpawnOptions { Flags = SpawnFlags.NoTrack }).Ok) placed.Add(t.Id);
                else if (refused++ < 3) Log.Warn($"{Tag}: the game refused {t.Name}");
                if (next % 100 == 0) await Ticks(1);
            }
            await Ticks(300);  // the game gathers what changed before a save writes it
            File.WriteAllText(FilePath, JsonSerializer.Serialize(await Standing(placed)));
            Log.Info($"{Tag}: placed {placed.Count} different templates ({placed.Count(mine.Contains)} clones), {refused} refused, {order.Count - next} left");
        }
    }

    // 1 m apart, 38 x 38 places to a layer, half of them on each side of the border; or the 19 x 38 on one side of it
    private WorldPosition Slot(int i)
    {
        var row = _config.OneCube ? 19 : 38;
        return new(BaseAt.X + i % row + (_config.OneCube ? 0.5 : -18.5), BaseAt.Y + 2 + i / (row * 38), BaseAt.Z + i / row % 38 - 18.5);
    }

    private async Task Save(string which)
    {
        Log.Info($"{Tag}: saving {which}");
        var saved = await Saves.Request();
        Log.Info($"{Tag}: saved {which} {saved.Success} revision {saved.Revision} {saved.Error}");
    }

    /// <summary>How often each of them stands in the world.</summary>
    private async Task<Dictionary<Guid, int>> Standing(IReadOnlyCollection<Guid> templates)
    {
        var standing = new Dictionary<Guid, int>();
        foreach (var t in templates)
        {
            standing[t] = Spawn.Find(t, max: 8).Count;
            if (standing.Count % 50 == 0) await Ticks(1);
        }
        return standing;
    }

    private async Task Look()
    {
        var before = JsonSerializer.Deserialize<Dictionary<Guid, int>>(File.ReadAllText(FilePath))!;
        await Until(() => before.Keys.Take(20).Any(t => Spawn.Find(t, max: 1).Count > 0), 1800);
        await Ticks(300);
        var now = await Standing(before.Keys);
        var other = before.Where(b => now[b.Key] != b.Value).Select(b => $"{Spawn.Templates.First(t => t.Id == b.Key).Name} {b.Value}->{now[b.Key]}").ToList();
        Log.Info($"{Tag}: there {before.Count - other.Count} of {before.Count} as often as before; others: {string.Join(", ", other)}");
        await Save("again");
    }
}
