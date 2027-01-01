// SPDX-License-Identifier: MIT
using System.Diagnostics;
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
///   irt chest   a chest beside the player with stacks of the first, a middle and the last item; the world is saved
///   irt look    what that chest holds now
///   irt save    the same, and the world is saved
/// </summary>
public sealed class ItemRoomTestMod : Mod
{
    private const string Me = "item-room-test", Base = "Material_T1_Metal_Scraps";
    private static readonly Guid Chest = new("65baa890-022a-454b-9cb7-b92cb8c06cd4");  // Prop_Decoration_T1_Storage_24
    private int _items, _recipes, _later;
    private bool _loot, _ran;

    private static Guid ItemGuid(int i) => new($"17e3b00b-0001-4000-8000-{i:x12}");
    private static Guid RecipeGuid(int i) => new($"17e3b00b-0002-4000-8000-{i:x12}");
    private static string ItemName(int i) => $"Kiln_Room_Item_{i:00000}";
    private void Say(string what, JsonObject o) => Log.Info($"{Me}: {what} {o.ToJsonString()}");
    private string Place => Path.Combine(Context.DataDirectory, "chest.json");

    public override void OnLoad()
    {
        var ask = JsonNode.Parse(File.ReadAllText(Path.Combine(Context.Info.Directory, "..", "..", "config", $"{Me}.json")))!;
        (_items, _recipes, _later, _loot) = ((int)ask["items"]!, (int)ask["recipes"]!, (int)ask["later"]!, (bool)ask["loot"]!);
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
        Commands.Register("irt", ctx => _ = Asked(ctx.Args.FirstOrDefault(), ctx.Source.Player), usage: "<chest|look|save>", description: "Item room lab");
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

    private async Task Asked(string? what, EntityId player)
    {
        try
        {
            if (what == "chest") await PutChest(player);
            if (what is "chest" or "save")
            {
                var saved = await Saves.Request();
                if (!saved.Success) throw new InvalidOperationException($"not saved: {saved}");
            }
            Look();
        }
        catch (Exception e)
        {
            Say("FAILED", new JsonObject { ["why"] = $"{what}: {e.GetType().Name}: {e.Message}" });
        }
    }

    private async Task PutChest(EntityId player)
    {
        var at = World.Position(player) ?? throw new InvalidOperationException("the player is nowhere");
        var chest = Build.PlaceProp(Chest, at with { X = at.X + 2 });
        if (chest.IsNone) throw new InvalidOperationException("the chest was refused");
        for (var i = 0; i < 200 && Items.Read(chest) is not { Initialized: true }; i++) await Steps(1);
        foreach (var (i, count) in new[] { (0, 3), (_items / 2, 4), (_items - 1, 5) })
        {
            var given = await Items.Give(chest, new ItemId(Content.Items.Get(ItemName(i))?.Id ?? 0), count);
            if (!given.Ok) throw new InvalidOperationException($"{ItemName(i)} is not in the chest: {given.Status} {given.Message}");
        }
        await Steps(5);
        var p = World.Position(chest)!.Value;
        Directory.CreateDirectory(Context.DataDirectory);
        File.WriteAllText(Place, JsonSerializer.Serialize(new[] { p.X, p.Y, p.Z }));
    }

    private void Look()
    {
        var p = JsonSerializer.Deserialize<double[]>(File.ReadAllText(Place))!;
        var found = Spawn.Find(Chest, new WorldPosition(p[0], p[1], p[2]), 1, 4);
        var all = NewContent.Definitions().Where(d => d.Kind == ContentKind.Items).ToDictionary(d => d.Id);
        var held = found.Count == 1 ? Items.Read(found[0])?.Slots.Where(s => !s.IsEmpty).ToList() : null;
        Say("CHEST", new JsonObject
        {
            ["chests"] = found.Count,
            ["holds"] = held is null ? null : new JsonArray([.. held.Select(s => (JsonNode)new JsonObject
            {
                ["name"] = all.GetValueOrDefault(s.Item.Value)?.Name ?? $"0x{s.Item.Value:x8}", ["count"] = s.Count,
                ["placeholder"] = all.GetValueOrDefault(s.Item.Value)?.IsPlaceholder,
                ["id"] = $"0x{s.Item.Value:x8}", ["state"] = all.GetValueOrDefault(s.Item.Value)?.State,
            })]),
        });
    }
}
