// SPDX-License-Identifier: MIT
// More than 8,192 different templates standing in one world, on a lab server, player free (run.py drives it). Prints
// "template-save-test: ..." lines to kiln.log:
//   list      how long the world's template list is, and how many of the clones are in it
//   savable   how many templates of this start the game can save at all, by family
//   placed    how many different templates were placed, and where
//   saving / saved    each world save asked for, and its answer
//   there     after a restart: how many of the placed templates stand there as often as before it, and which don't
//   cabinets  after a restart: how many of the filled cabinets hold what they held, slot by slot
//   READY     run.py may stop the server
// The templates are always the same of the game's own props, then clones of a barrel. Some props bring others along or go
// away by themselves; with the props first, run.py finds those once, in a small world. All stand in one base, because the
// game saves a prop only inside one. The base lies across x = 3840, a border of the 128 m cubes the save is sorted by.
// A dozen cabinets with 48 slots each stand among them, on both sides of it: Kiln writes those into the same save in a way of its own.
using System.Text.Json;
using Kiln;

namespace TemplateSaveTest;

/// <summary>kiln/config/template-save-test.json, written by run.py before each start.</summary>
public sealed class TemplateSaveTestConfig
{
    public int Clones { get; set; } = 3800;
    /// <summary>Take the clones to place from the end of the world's template list instead of from its start.</summary>
    public bool Last { get; set; }
    /// <summary>Different templates to place, before the first save.</summary>
    public int Want { get; set; }
    /// <summary>More of them, placed after the first save and followed by a second one.</summary>
    public int More { get; set; }
    /// <summary>All on one side of x = 3840: one cube.</summary>
    public bool OneCube { get; set; }
    /// <summary>After a restart, before the game's first save: so many of the placed templates are taken out of the world.</summary>
    public int TakeAway { get; set; }
    /// <summary>False: the cabinets get no slots from Kiln in this start, and its part in the save stays away.</summary>
    public bool Furniture { get; set; } = true;
}

public sealed class TemplateSaveTestMod : Mod
{
    private const string Tag = "template-save-test";
    private const string Barrel = "Prop_Deco_Steppeprops_Barrel_01";
    private const int Props = 4700;
    private const string Cabinet = "Prop_Decoration_T1_Cabinet_Carved_Wooden_Large";
    private const int Cabinets = 12;
    private const uint IsNew = 1 << 6;  // ItemStateFlag.IsNew, which the game never saves
    private static readonly BuildOptions InBases = new() { Flags = BuildFlags.InBases };
    private static readonly WorldPosition BaseAt = new(3840, 835, 1500);

    private TemplateSaveTestConfig _config = new();
    private string FilePath => Path.Combine(Context.DataDirectory, "placed.json");
    private string HeldPath => Path.Combine(Context.DataDirectory, "held.json");

    private static Guid CloneOf(int i) => Guid.Parse($"7e57ab1e-5a7e-4d1a-8c00-{i:x12}");

    public override void OnLoad()
    {
        _config = Config.Register<TemplateSaveTestConfig>().Value;
        for (var i = 0; i < _config.Clones; i++)
            Content.Templates.Define(new GameDataClone { Guid = CloneOf(i), Name = $"Kiln_TemplateSave_{i:00000}", Base = Barrel });
        if (_config.Furniture) Blocks.Define("cabinets", new GameFurnitureBlock { Pieces = [Cabinet], Holds = new FurnitureStorage { Slots = 48 } });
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
            var clones = Content.GameDataDefinitions().Where(d => d.Name.StartsWith("Kiln_TemplateSave_", StringComparison.Ordinal)).ToList();
            var room = Content.Templates.GetCreatureBudget().Budget;
            Log.Info($"{Tag}: list {room.GameUsed + room.KilnUsed} of {room.Capacity}, clones {clones.Count(d => d.State == "registered")} of {clones.Count}");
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

        await PlaceCabinets();

        var mine = Enumerable.Range(0, _config.Clones).Select(CloneOf).ToHashSet();
        var order = savable.Where(t => t is { Family: "Prop", Expires: false } && !mine.Contains(t.Id)).OrderBy(t => t.Id).Take(Props)
            .Concat(_config.Last ? savable.Where(t => mine.Contains(t.Id)).Reverse() : savable.Where(t => mine.Contains(t.Id))).ToList();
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

    private async Task PlaceCabinets()
    {
        var item = Content.ItemData.Get(Cabinet) ?? throw new InvalidOperationException("no cabinet");
        var held = new Dictionary<string, List<string>>();
        var goods = Items.All.Where(i => !i.IsBlueprint).OrderBy(i => i.Id.Value).ToList();
        for (var n = 0; n < Cabinets; n++)
        {
            var e = Build.PlaceProp(item.Get("equipment.placedEntity").Guid, new WorldPosition(BaseAt.X + (n % 2 == 0 ? 4 : -4) * (1 + n / 2 % 3), BaseAt.Y, BaseAt.Z + (n < 6 ? 5 : -5)), null, item.Id, InBases);
            if (!await Until(() => Items.Read(e) is { Initialized: true, Slots.Count: 48 }, 600)) throw new InvalidOperationException($"cabinet {n} has no 48 slots");
            // no two cabinets hold the same stacks
            for (var i = 0; i < goods.Count && Items.Read(e)!.UsedSlots < 48; i++)
            {
                var g = goods[(n * 97 + i) % goods.Count];
                await Items.Give(e, g.Id, Math.Min(g.MaxStack, 1 + i % 7), options: GiveOptions.NoMerge);
            }
            await Ticks(20);  // the game gives a piece of gear its level and rarity a moment after it is there
            var p = World.Position(e)!.Value;
            held[$"{p.X:0.0} {p.Y:0.0} {p.Z:0.0}"] = Stacks(e);
        }
        File.WriteAllText(HeldPath, JsonSerializer.Serialize(held));
        Log.Info($"{Tag}: filled {held.Count} cabinets with {held.Values.Sum(h => h.Count)} stacks");
    }

    private static List<string> Stacks(EntityId e)
    {
        var slots = Items.Read(e)?.Slots;
        return slots is null ? [] : [.. slots.Select((s, i) => s.IsEmpty ? "" : $"{i}: {s.Item.Value} x{s.Count} {s.Level} {s.Rarity} {s.ItemState & ~IsNew}").Where(s => s != "")];
    }

    private async Task LookAtCabinets()
    {
        if (!File.Exists(HeldPath) || !_config.Furniture) return;
        var held = JsonSerializer.Deserialize<Dictionary<string, List<string>>>(File.ReadAllText(HeldPath))!;
        var wrong = Wrong();
        var waited = 0;
        for (; wrong.Count > 0 && waited < 1800; waited += 60, wrong = Wrong()) await Ticks(60);
        Log.Info($"{Tag}: cabinets {held.Count - wrong.Count} of {held.Count} hold what they held, {held.Values.Sum(h => h.Count)} stacks, after {waited} ticks more; others: {string.Join("; ", wrong)}");

        List<string> Wrong()
        {
            // what an item placed, by where it stands: the game keeps a place to a few centimetres
            var now = World.Find("UsedItem").Where(e => World.TryRead<uint>(e, "UsedItem", out var item) && item != 0)
                .Select(e => (e, p: World.Position(e))).Where(x => x.p is not null).ToList();
            var bad = new List<string>();
            foreach (var (at, want) in held)
            {
                var c = at.Split(' ').Select(double.Parse).ToArray();
                var here = now.Where(x => Math.Abs(x.p!.Value.X - c[0]) < 0.3 && Math.Abs(x.p.Value.Y - c[1]) < 0.3 && Math.Abs(x.p.Value.Z - c[2]) < 0.3).ToList();
                var has = here.Count == 1 ? Stacks(here[0].e) : [];
                if (has.SequenceEqual(want)) continue;
                bad.Add($"{at}: {here.Count} there, {(here.Count == 1 ? Items.Read(here[0].e)?.Slots.Count : null)} slots, {has.Count} of {want.Count} stacks, " +
                        $"gone [{string.Join(", ", want.Except(has).Take(4))}] new [{string.Join(", ", has.Except(want).Take(4))}]");
            }
            return bad;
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
        if (_config.TakeAway > 0)
        {
            var gone = 0;
            foreach (var t in before.Keys.Reverse().Take(_config.TakeAway).ToList())
            {
                gone += Spawn.Find(t, max: 8).Count(Spawn.Destroy);
                before.Remove(t);
            }
            File.WriteAllText(FilePath, JsonSerializer.Serialize(before));
            Log.Info($"{Tag}: took {gone} things of {_config.TakeAway} templates away");
            await Ticks(120);
            await Save("fewer");
        }
        await Ticks(300);
        var now = await Standing(before.Keys);
        var changed = before.Where(b => now[b.Key] != b.Value).ToLookup(b => b.Key.ToString().StartsWith("7e57ab1e", StringComparison.Ordinal));
        var other = changed[false].Select(b => $"{Spawn.Template(b.Key)?.Name ?? b.Key.ToString()} {b.Value}->{now[b.Key]}")
            .Concat(changed[true].GroupBy(b => $"{b.Value}->{now[b.Key]}").Select(g => $"clones {g.Count()} times {g.Key}"));
        Log.Info($"{Tag}: there {before.Count - changed.Sum(c => c.Count())} of {before.Count} as often as before; others: {string.Join(", ", other)}");
        await LookAtCabinets();
        await Save("again");
    }
}
