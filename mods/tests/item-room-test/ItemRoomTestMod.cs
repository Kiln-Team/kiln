// SPDX-License-Identifier: MIT
using System.Diagnostics;
using System.Globalization;
using System.Text.Json;
using System.Text.Json.Nodes;
using Kiln;

namespace ItemRoomTest;

/// <summary>
/// Lab test of the item room: registers the items and recipes that kiln/config/item-room-test.json asks for (run.py writes it
/// before each start: items, recipes, later, loot) and says what became of them, as "item-room-test: NAME {json}" lines.
///   DEFINED  how long the registering in OnLoad took
///   READY    the definitions' states, how many the lists find, the room kiln.limits tells, the random-loot getter
///   LATER    the same after "later" more of each were registered while the world ran, one per step
///   irt chest   founds a base, places a game chest and a cabinet in it, fills both with a stack of a game item and of the
///               first, a middle and the last item (the steps of mods/tests/template-save-test); the world is saved
///   irt look    which of the mod's items the two hold now
///   irt save    the same, and the world is saved
/// </summary>
public sealed class ItemRoomTestMod : Mod
{
    private const string Me = "item-room-test", Base = "Material_T1_Metal_Scraps";
    private int _items, _recipes, _later, _asked;
    private bool _loot, _ran;

    private static Guid ItemGuid(int i) => new($"17e3b00b-0001-4000-8000-{i:x12}");
    private static Guid RecipeGuid(int i) => new($"17e3b00b-0002-4000-8000-{i:x12}");
    private static string ItemName(int i) => $"Kiln_Room_Item_{i:00000}";
    private void Say(string what, JsonObject o) => Log.Info($"{Me}: {what} {o.ToJsonString()}");
    private string Place => Path.Combine(Context.DataDirectory, "chest.json");

    private const string Chest = "Prop_Storage_24_T1_Box", Cabinet = "Prop_Decoration_T1_Cabinet_Carved_Wooden_Large";
    private const uint IsNew = 1 << 6;  // ItemStateFlag.IsNew, which the game never saves
    private static readonly BuildOptions InBases = new() { Flags = BuildFlags.InBases };
    private static readonly WorldPosition BaseAt = new(3840, 835, 1500);

    public override void OnLoad()
    {
        var ask = JsonNode.Parse(File.ReadAllText(Path.Combine(Context.Info.Directory, "..", "..", "config", $"{Me}.json")))!;
        (_items, _recipes, _later, _loot) = ((int)ask["items"]!, (int)ask["recipes"]!, (int)ask["later"]!, (bool)ask["loot"]!);
        _asked = _items;
        Blocks.Define("cabinets", new GameFurnitureBlock { Pieces = [Cabinet], Holds = new FurnitureStorage { Slots = 48 } });
        var sw = Stopwatch.StartNew();
        for (var i = 0; i < _items; i++) AddItem(i);
        var items = sw.ElapsedMilliseconds;
        for (var i = 0; i < _recipes; i++) AddRecipe(i);
        Say("DEFINED", new JsonObject { ["items"] = _items, ["recipes"] = _recipes, ["items_ms"] = items, ["recipes_ms"] = sw.ElapsedMilliseconds - items });
        Content.OnReady(ready =>
        {
            if (_ran || ready.Reload) return;
            _ran = true;
            _ = Run();
        });
        Commands.Register("irt", ctx => _ = Asked(ctx.Args.FirstOrDefault()), usage: "<chest|look|save>", description: "Item room lab");
    }

    private void AddItem(int i) => Content.Items.Register(new ItemDefinition
    {
        Guid = ItemGuid(i), Name = ItemName(i), BaseOn = Base, Loot = _loot ? new ItemLoot() : null,
    });

    // 400 at each workshop, all of the mod's own: one workshop's list holds 512 recipes that come after the game's start.
    private static void AddRecipe(int i) => Content.Recipes.Register(new RecipeDefinition
    {
        Guid = RecipeGuid(i), Name = $"Kiln_Room_Recipe_{i:00000}", Station = $"workshop:17e3b00b-0003-4000-8000-{i / 400:x12}", Inputs = [("Material_T1_Wood_Logs", 1)], Outputs = [(Base, 1)],
    });

    private async Task Steps(int n)
    {
        for (var i = 0; i < n; i++) await Context.Scheduler.NextTick();
    }

    private async Task Run()
    {
        try
        {
            await Steps(120);  // the counts are told at most once a second; the old tables go with the second step
            Tell("READY");
            if (_later == 0) return;
            var sw = Stopwatch.StartNew();
            long longest = 0;
            for (var i = 0; i < _later; i++)
            {
                var one = Stopwatch.StartNew();
                AddItem(_items++);
                AddRecipe(_recipes++);
                longest = Math.Max(longest, one.ElapsedMilliseconds);
                await Steps(1);
            }
            Say("LATER-COST", new JsonObject { ["pairs"] = _later, ["ms"] = sw.ElapsedMilliseconds, ["longest_pair_ms"] = longest });
            await Steps(120);
            Tell("LATER");
        }
        catch (Exception e)
        {
            Say("FAILED", new JsonObject { ["why"] = $"{e.GetType().Name}: {e.Message}" });
        }
    }

    private void Tell(string what)
    {
        var sw = Stopwatch.StartNew();
        var mine = NewContent.Definitions().Where(d => d.Mod == Me).ToList();
        JsonObject States(ContentKind kind) => new(mine.Where(d => d.Kind == kind).GroupBy(d => d.IsPlaceholder ? "placeholder" : d.State)
            .Select(g => KeyValuePair.Create(g.Key, (JsonNode?)g.Count())));
        var items = mine.Where(d => d.Kind == ContentKind.Items).ToList();
        var recipes = mine.Where(d => d.Kind == ContentKind.Recipes).ToList();
        var loot = JsonNode.Parse(NewContent.InfoJson())?["loot"]?["getter"];
        Say(what, new JsonObject
        {
            ["items"] = States(ContentKind.Items), ["recipes"] = States(ContentKind.Recipes),
            ["items_found"] = items.Count(d => Content.Items.Get(d.Id)?.Name == d.Name),
            ["recipes_found"] = recipes.Count(d => Content.Recipes.Get(d.Id)?.Name == d.Name),
            ["problem"] = mine.FirstOrDefault(d => d.Problem is { Length: > 0 })?.Problem,
            ["item_room"] = Room("content.items"), ["recipe_room"] = Room("content.recipes"),
            ["loot"] = loot?.DeepClone(), ["ms"] = sw.ElapsedMilliseconds,
        });
    }

    // null: a Kiln from before the two rows (the older one of run.py)
    private static JsonObject? Room(string name)
    {
        CapacityQueryResult r;
        try { r = Limits.GetRoom(name, CapacityWorldKind.Server); }
        catch (ArgumentException) { return null; }
        return new JsonObject { ["ok"] = r.Ok, ["why"] = r.Reason, ["room"] = r.Budget.Capacity, ["game"] = r.Budget.GameUsed, ["mods"] = r.Budget.KilnUsed, ["grown"] = r.Budget.Expanded };
    }

    private async Task Asked(string? what)
    {
        try
        {
            if (what == "chest") await PutChest();
            if (what is "chest" or "save")
            {
                var saved = await Saves.Request();
                if (!saved.Success) throw new InvalidOperationException($"not saved: {saved}");
            }
            await Look();
        }
        catch (Exception e)
        {
            Say("FAILED", new JsonObject { ["why"] = $"{what}: {e.GetType().Name}: {e.Message}" });
        }
    }

    private async Task<bool> Until(Func<bool> ok, int ticks)
    {
        for (var t = 0; t < ticks && !ok(); t++) await Context.Scheduler.NextTick();
        return ok();
    }

    // The game saves a prop only inside a base: a Flame Altar, and in its base a game chest (what players use) and a cabinet
    // with 48 slots of Kiln's (mods/tests/template-save-test, seen to keep its stacks over a restart).
    private async Task PutChest()
    {
        if (!await Until(() => Spawn.Available && Spawn.WorldRunning && Build.Available, 6000)) throw new InvalidOperationException("no world");
        var altar = await Spawn.Entity("Home_Base_FlameAltar", BaseAt);
        PlayerBase? home = null;
        await Until(() => (home = Build.Bases.FirstOrDefault(b => b.Half.X > 0 && b.Contains(BaseAt))) is not null, 1800);
        if (home is null) throw new InvalidOperationException("the altar has no base");
        var stacks = new[] { (Base, 7), (ItemName(0), 3), (ItemName(_asked / 2), 4), (ItemName(_asked - 1), 5) };
        var boxes = new List<string>();
        foreach (var (kind, piece, dx) in new[] { ("chest", Chest, 4.0), ("cabinet", Cabinet, -4.0) })
        {
            var item = Content.ItemData.Get(piece) ?? throw new InvalidOperationException($"no item {piece}");
            var at = new WorldPosition(BaseAt.X + dx, BaseAt.Y, BaseAt.Z + 5);
            if (!home.Contains(at)) throw new InvalidOperationException($"{at} is outside the base");
            var e = Build.PlaceProp(item.Get("equipment.placedEntity").Guid, at, null, item.Id, InBases);
            if (!await Until(() => Items.Read(e) is { Initialized: true } c && c.FreeSlots() >= stacks.Length, 900))
                throw new InvalidOperationException($"the placed {kind} has no free slots: {Items.Read(e)?.Slots.Count}");
            foreach (var (name, count) in stacks)
            {
                var given = await Items.Give(e, new ItemId(Content.Items.Get(name)?.Id ?? 0), count);
                if (!given.Ok) throw new InvalidOperationException($"{name} is not in the {kind}: {given.Status} {given.Message}");
            }
            await Steps(20);
            var p = World.Position(e) ?? throw new InvalidOperationException($"the {kind} is nowhere");
            boxes.Add(FormattableString.Invariant($"{kind};{p.X};{p.Y};{p.Z}"));
            Say("PLACED", new JsonObject
            {
                ["kind"] = kind, ["entity"] = e.Value, ["slots"] = Items.Read(e)!.Slots.Count,
                ["at"] = FormattableString.Invariant($"{p.X:F1} {p.Y:F1} {p.Z:F1}"), ["holds"] = string.Join(", ", Stacks(e)),
            });
        }
        await Steps(300);  // the game gathers what changed before a save writes it
        Directory.CreateDirectory(Context.DataDirectory);
        File.WriteAllLines(Place, boxes);
    }

    private static List<string> Stacks(EntityId e)
    {
        var slots = Items.Read(e)?.Slots;
        return slots is null ? [] : [.. slots.Select((s, i) => s.IsEmpty ? "" : $"{i}: {s.Item.Value} x{s.Count} {s.Level} {s.Rarity} {s.ItemState & ~IsNew}").Where(s => s != "")];
    }

    private async Task Look()
    {
        var boxes = File.ReadAllLines(Place).Select(l => l.Split(';'))
            .Select(p => (Kind: p[0], X: double.Parse(p[1], CultureInfo.InvariantCulture), Y: double.Parse(p[2], CultureInfo.InvariantCulture), Z: double.Parse(p[3], CultureInfo.InvariantCulture)))
            .ToList();
        bool At(WorldPosition? p, (string Kind, double X, double Y, double Z) b) =>
            p is { } q && Math.Abs(q.X - b.X) < 0.3 && Math.Abs(q.Y - b.Y) < 0.3 && Math.Abs(q.Z - b.Z) < 0.3;
        // what an item placed, by where it stands
        List<EntityId> Found() => [.. boxes.Select(b => World.Find("UsedItem")
            .Where(e => World.TryRead<uint>(e, "UsedItem", out var item) && item != 0)
            .FirstOrDefault(e => At(World.Position(e), b)))];
        var sw = Stopwatch.StartNew();
        var found = Found();
        while (found.Any(e => e.IsNone || Items.Read(e) is not { Initialized: true }) && sw.Elapsed.TotalSeconds < 40)
        {
            await Steps(30);
            found = Found();
        }
        await Steps(60);
        var all = NewContent.Definitions().Where(d => d.Kind == ContentKind.Items).ToDictionary(d => d.Id);
        var mine = Enumerable.Range(0, 20000).ToDictionary(i => NewContent.IdOf(ItemGuid(i)), ItemName);  // also what this start does not have
        JsonObject Report(EntityId e)
        {
            var read = e.IsNone ? null : Items.Read(e);
            var held = read?.Slots.Where(s => !s.IsEmpty && mine.ContainsKey(s.Item.Value)).ToList();
            return new JsonObject
            {
                ["chest"] = read is not null, ["slots"] = read?.Slots.Count, ["used"] = read?.Slots.Count(s => !s.IsEmpty),
                ["game_item"] = read?.Count(new ItemId(Content.Items.Get(Base)?.Id ?? 0)),
                ["holds"] = held is null ? null : new JsonArray([.. held.Select(s => (JsonNode)new JsonObject
                {
                    ["name"] = mine[s.Item.Value], ["count"] = s.Count,
                    ["placeholder"] = all.GetValueOrDefault(s.Item.Value)?.IsPlaceholder,
                    ["id"] = $"0x{s.Item.Value:x8}", ["state"] = all.GetValueOrDefault(s.Item.Value)?.State,
                })]),
            };
        }
        // the game chest is what CHEST says; the cabinet stands beside it in the same line
        var answer = Report(found[0]);
        answer["cabinet"] = Report(found[1]);
        Say("CHEST", answer);
    }
}
