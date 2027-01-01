// SPDX-License-Identifier: MIT
// Kiln's sign for a brand-new world on a lab server, player free. Prints "new-world-test: ..." lines to kiln.log:
//   load     what WorldLoadedEvent said at this load
//   what OnLoad wrote is there / gone (WorldData, PlayerData, CharacterData; "held" is an object got in OnLoad: whether it is
//            still the stored one, and its count: +10 in each OnLoad, +1 after each load). Server characters switch on
//            between OnLoad and the load, so the character value also shows that both use the same set
//   second world   with the file data/new-world-test/second-world: the world closes on Kiln's lab hooks, something is
//            stored, and another new world loads: what was stored while closed must not be in it
//   saved    every world save with its reason
//   terrain  what Terrain.Apply answered for a kept plan half of whose cells are air over air. A world Kiln cannot prove
//            new answers NeedsAdoption; a new one installs. "first" is applied at every load, "later" from the world's
//            second load on (a plan that a mod update adds).
//   READY    the plans ran and a save after them was written: run.py stops the server
// It also registers one item, so Kiln.Content keeps its records of the world.
using Kiln;

namespace NewWorldTest;

public sealed class Boots { public int Count { get; set; } }

public sealed class NewWorldTestMod : Mod
{
    private const string Tag = "new-world-test";
    private const ulong Player = 76561198000000001;
    private static readonly CharacterKey Character = new(1, Guid.Parse("7d1c0b8e-6a35-4d0a-9a53-2f6f0c1f4e12"));

    private Boots _held = new();
    private bool _second;

    public override void OnLoad()
    {
        var item = Content.Items.Register(new ItemDefinition
        {
            Guid = Guid.Parse("7d1c0b8e-6a35-4d0a-9a53-2f6f0c1f4e11"),
            Name = "Kiln_Test_NewWorldGem",
            BaseOn = "Material_T1_Metal_Scraps",
        });
        Log.Info($"{Tag}: OnLoad world {Saves.WorldId ?? "none"}, item {item}");
        WorldData.Set("early", new Boots { Count = 1 });
        PlayerData.Set(Player, "early", new Boots { Count = 1 });
        CharacterData.Set(Character, "early", new Boots { Count = 1 });
        _held = WorldData.Get<Boots>("held");
        _held.Count += 10;
        Events.On<WorldSavedEvent>(e => Log.Info($"{Tag}: saved reason {e.Reason} revision {e.Revision} ok {e.Success}"));
        Events.On<WorldLoadedEvent>(e => _ = Loaded(e));
    }

    private async Task Loaded(WorldLoadedEvent e)
    {
        if (_second) return;  // the lab hooks' load below
        try
        {
            var boots = WorldData.Get<Boots>("boots");
            boots.Count++;
            Log.Info($"{Tag}: load world {e.WorldId ?? "none"} revision {e.Revision} new {e.NewWorld} data {e.Data} " +
                     $"boot {boots.Count} server-characters {ServerCharacters.Enabled}");
            static string Is(bool there) => there ? "there" : "gone";
            var held = WorldData.Get<Boots>("held");
            Log.Info($"{Tag}: what OnLoad wrote is {Is(WorldData.Contains("early"))} player {Is(PlayerData.Contains(Player, "early"))} " +
                     $"character {Is(CharacterData.Contains(Character, "early"))} " +
                     $"held {ReferenceEquals(held, _held)} {held.Count}");
            held.Count++;
            for (var i = 0; i < 24 * 300 && !(Spawn.Available && Spawn.WorldRunning && Build.Available && Build.Grid is not null); i++)
                await Context.Scheduler.NextTick();
            for (var i = 0; i < 24 * 5; i++) await Context.Scheduler.NextTick();
            await Plan("first", 3024);
            if (boots.Count >= 2) await Plan("later", 3040);
            var saved = await Saves.Request();
            if (File.Exists(Path.Combine(Context.DataDirectory, "second-world"))) SecondWorld();
            Log.Info($"{Tag}: READY save {saved.Success} revision {saved.Revision}");
        }
        catch (Exception ex)
        {
            Log.Warn($"{Tag}: threw {ex}");
        }
    }

    private void SecondWorld()
    {
        _second = true;
        Saves.LabCloseWorld();
        WorldData.Set("closed", new Boots { Count = 1 });
        Saves.LabWorldLoaded(Guid.NewGuid().ToString(), 0, 0, newWorld: true);
        Log.Info($"{Tag}: second world: what was stored while closed is {(WorldData.Contains("closed") ? "there" : "gone")}");
    }

    private async Task Plan(string id, float x)
    {
        // a block of open air above the plateau kiln.build's own lab test uses
        var column = Build.BoxBetween(new WorldPosition(x, 850, 1548), new WorldPosition(x, 960, 1548));
        var region = new CellBox(column.X / 8 * 8, (column.Y + column.SizeY - 24) / 8 * 8, column.Z / 8 * 8, 8, 8, 8);
        var now = await Build.ReadAsync(region);
        var solid = 0;
        for (var i = 0; i < region.Count; i++)
            if (now[i].IsSolid) solid++;
        var cells = new byte[region.Count];
        for (var i = 0; i < cells.Length; i++) cells[i] = (byte)(i % 2 == 0 ? 1 : 2);
        var result = await Terrain.Apply(new TerrainPatch(id, 1, region, new TerrainVoxelVolume(cells),
            [new TerrainPaletteEntry(20), new TerrainPaletteEntry(0)]));
        Log.Info($"{Tag}: terrain {id} {result.State} ok {result.Ok} changed {result.ChangedCells} solid-before {solid} " +
                 $"share {result.PresenceShare} noproof {result.InstalledWithoutProof} {result.Reason}");
    }
}
