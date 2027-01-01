// SPDX-License-Identifier: MIT
using Xunit;

namespace Kiln;

// Server characters switch on at the first service tick, after the mods' OnLoad. A mod's first data call in OnLoad opens an
// existing world before that, and a new world's data is stored before it: both belong to the set the settings file names.
public sealed partial class ServerCharacterTests
{
    private const string On = """{"enabled":true}""", ByAccount = """{"enabled":true,"key":"account"}""";

    public sealed class Mark
    {
        public string Text { get; set; } = "";
    }

    private static readonly ModContext MarkMod = TestMods.Create("startup-mark-mod");

    /// <summary>A server process as its mods' OnLoad finds it: the settings file is there, nothing has read it.</summary>
    private static void BeforeStart(string? settings)
    {
        SavesRuntime.Store.CloseWorld();
        State.SetValue(null, new ServerCharactersStatus(false, false, "Server characters are disabled."));
        Options.SetValue(null, new ServerCharacterOptions());
        var file = Path.Combine(KilnPaths.Config, "server-characters.json");
        Directory.CreateDirectory(KilnPaths.Config);
        if (settings is null) File.Delete(file);
        else File.WriteAllText(file, settings);
    }

    /// <summary>What ServerCharacters.Start does to the two fields once the transport is on.</summary>
    private static void SwitchOn(string settings)
    {
        Options.SetValue(null, ServerCharacterOptions.Parse(settings, startup: true));
        State.SetValue(null, new ServerCharactersStatus(true, true, null));
    }

    private void OpenWorld() => InstanceHarness.OpenFolder(_world.Root, "instances-unit");

    private static void Put(CharacterKey c, string key, string text) =>
        TestMods.As(MarkMod, () => CharacterData.Set(c, key, new Mark { Text = text }));

    private static string? Look(CharacterKey c, string key) =>
        TestMods.As(MarkMod, () => CharacterData.TryGet<Mark>(c, key, out var m) ? m.Text : null);

    [Theory]
    [InlineData(On)]
    [InlineData(ByAccount)]
    public void CharacterDataOfAModsOnLoadIsWhatTheServersCharactersRead(string settings)
    {
        BeforeStart(settings);
        OpenWorld();
        Put(Hero, "gift", "from OnLoad");
        TestMods.As(MarkMod, () => CharacterData.Carried.Set(Hero, "carried", new Mark { Text = "from OnLoad too" }));
        SwitchOn(settings);

        Assert.Equal("from OnLoad", Look(Hero, "gift"));
        Assert.Equal("from OnLoad too", TestMods.As(MarkMod, () => CharacterData.Carried.TryGet<Mark>(Hero, "carried", out var m) ? m.Text : null));
        Assert.Equal(settings == ByAccount ? "from OnLoad" : null, Look(Other, "gift"));  // another character of the account
    }

    [Fact]
    public void AModsOnLoadLeavesThePersonalSetAlone()
    {
        BeforeStart(null);
        OpenWorld();
        Put(Hero, "gift", "personal");
        _world.Save(1);

        BeforeStart(On);
        OpenWorld();
        _world.Restart(1, _world.World);
        Assert.Null(Look(Hero, "gift"));  // the server's set starts empty
        Put(Hero, "gift", "the server's");
        SwitchOn(On);
        _world.Save(2);

        BeforeStart(null);  // the feature is off again: the old set counts
        OpenWorld();
        _world.Restart(2, _world.World);
        Assert.Equal("personal", Look(Hero, "gift"));

        BeforeStart(On);
        OpenWorld();
        _world.Restart(2, _world.World);
        SwitchOn(On);
        Assert.Equal("the server's", Look(Hero, "gift"));
    }

    [Theory]
    [InlineData(On)]
    [InlineData(ByAccount)]
    public void ItemDataOfServerCharactersIsReadWhenAModsOnLoadOpensTheWorld(string settings)
    {
        SwitchOn(settings);
        var options = (ServerCharacterOptions)Options.GetValue(null)!;
        Open(options.Key).Join(1, Hero, "Hero", null, [8, 2, 1]);
        var w = _world.World;
        var player = w.Join(Hero);
        _world.Tag(w.Give(player, 4, Twin), 10);
        _world.Tick();
        _world.Save(1);

        for (var revision = 1u; revision <= 2; revision++)
        {
            var next = FakeInstanceWorld.Load(w.SaveGame());
            BeforeStart(settings);
            OpenWorld();
            _world.Restart(revision, next, tick: false);  // a mod's WorldData.Get in OnLoad
            SwitchOn(settings);
            w = next;
            Open(options.Key).Join(1, Hero, "Hero", null, [8, 2, 1]);
            player = w.Join(Hero);
            _world.Tick();
            Assert.Equal(revision == 1 ? 10 : 11, _world.Count(w.At(player, 4)));
            _world.Tag(w.At(player, 4), 11);  // and what is stored now is what the next start reads
            _world.Save(revision + 1);
        }
    }

    [Theory]
    [InlineData(null)]
    [InlineData("""{"enabled":false,"key":"account"}""")]
    [InlineData("{ not json")]
    [InlineData("""{"enabled":true,"key":"steam"}""")]
    public void WithoutUsableSettingsAModsOnLoadUsesTheOrdinarySet(string? settings)
    {
        BeforeStart(settings);
        OpenWorld();
        Put(Hero, "gift", "x");
        Assert.NotNull(SavesRuntime.Store.FindBundle($"character/{Hero.Text}/startup-mark-mod"));
        Assert.Equal("x", Look(Hero, "gift"));
    }

    // one process, one set: an edit of the file while the server starts waits for the next start, as every edit does
    [Fact]
    public void AnEditOfTheSettingsBetweenOnLoadAndTheStartChangesNothing()
    {
        BeforeStart(ByAccount);
        OpenWorld();
        Put(Hero, "gift", "x");
        File.WriteAllText(Path.Combine(KilnPaths.Config, "server-characters.json"), """{"enabled":false}""");
        Assert.Equal("x", Look(Other, "gift"));
        Assert.NotNull(SavesRuntime.Store.FindBundle($"server-character/{new CharacterKey(Hero.Account, Guid.Empty).Text}/startup-mark-mod"));
    }

    // the file of a server that once ran from the same folder: a game client has no server characters
    [Fact]
    public void AGameClientNeverUsesTheServersSet()
    {
        var before = ModsBackend.Current;
        ModsBackend.Current = new ClientMods();
        try
        {
            BeforeStart(On);
            OpenWorld();
            Put(Hero, "gift", "x");
            Assert.NotNull(SavesRuntime.Store.FindBundle($"character/{Hero.Text}/startup-mark-mod"));
        }
        finally { ModsBackend.Current = before; }
    }

    private sealed class ClientMods : IModsBackend
    {
        public IReadOnlyList<ModEntry> All => [];
        public ModSide Side => ModSide.Client;
        public ModEntry? Get(string id) => null;
        public ModStats Stats(string id) => throw new NotSupportedException();
        public bool Send(ModContext? sender, string targetId, string method, object? payload) => false;
        public Task<ModOperationResult> Request(ModOperation op, string arg) => throw new NotSupportedException();
        public void Request(ModOperation op, string arg, Action<ModOperationResult> done, ModContext? caller) => throw new NotSupportedException();
    }
}
