// SPDX-License-Identifier: MIT
// What a mod stores while no world's data is open (Early.cs): a brand-new world has no id when a dedicated server's mods
// load. It goes into the world that opens next only if that world is new, without a record of Kiln's, the first of the
// process, and the value was stored since that world's server started; otherwise it is dropped with one warning per mod.
using System.Reflection;
using Kiln.TestKit;
using Xunit;

namespace Kiln;

[Collection("instance data")]
public sealed class EarlyDataTests : IDisposable
{
    private const ulong Steam = 76561198000000001;
    private static readonly CharacterKey Hero = InstanceHarness.Hero;

    public sealed class Note
    {
        public string Text { get; set; } = "";
    }

    private static readonly FieldInfo State = typeof(SavesRuntime).GetField("_state", BindingFlags.NonPublic | BindingFlags.Static)!;

    private readonly int _stateBefore = (int)State.GetValue(null)!;
    private readonly string _data = Directory.CreateTempSubdirectory("kiln-early-").FullName;
    // ids no other test uses: the one store of the process keeps their contexts, some without an owner
    private readonly ModContext _mod = Loaded("early-mod", 71);
    private readonly ModContext _other = Loaded("early-other-mod", 72);
    private readonly IKilnBackend _backend = Backend.Current;
    private readonly Log _log;
    private readonly ServerPhase _phase = Lifecycle.Phase;
    private readonly Action<string>? _hook = WorldStore.IoHook;
    private FakeSavesTable _native = null!;

    public EarlyDataTests()
    {
        SavesRuntime.EndSession();
        _log = new Log(_backend);
        Backend.Current = _log;
        Start(hosted: false);
        State.SetValue(null, 1);  // the runtime counts as started, over the fake native table
    }

    public void Dispose()
    {
        WorldStore.IoHook = _hook;
        SavesRuntime.EndSession();
        Backend.Current = _backend;
        Lifecycle.Phase = _phase;
        _native.Dispose();
        State.SetValue(null, _stateBefore);
        Directory.Delete(_data, recursive: true);
    }

    // The native status of both has no GUID before the load, as a brand-new world's.
    private void Start(bool hosted)
    {
        _native?.Dispose();
        _native = new FakeSavesTable(hosted: hosted);
        FakeSavesTable.Paths[SavesNative.PathData] = _data;
    }

    // as the host makes a loaded mod's context: with a native owner (Kiln's own services' have none)
    private static ModContext Loaded(string id, ulong owner) =>
        HostAccess.CreateContext(new ModInfo(id, id, "1.0.0", AppContext.BaseDirectory), owner, AppContext.BaseDirectory);

    private static WorldStore Store => SavesRuntime.Store;

    private static void NewWorld(Guid world) => SavesRuntime.LabWorldLoaded(world.ToString(), 0, 0, newWorld: true);

    private static void Saved(Guid world, uint revision = 1, uint unix = 900) =>
        SavesRuntime.LabWorldLoaded(world.ToString(), revision, unix, newWorld: false);

    private void Set(string key, string text, ModContext? mod = null) =>
        TestMods.As(mod ?? _mod, () => WorldData.Set(key, new Note { Text = text }));

    private string? Read(string key, ModContext? mod = null) =>
        TestMods.As(mod ?? _mod, () => WorldData.TryGet<Note>(key, out var n) ? n.Text : null);

    /// <summary>A save of the open world with its file written: generation 1 of its data is on disk.</summary>
    private static void Save(uint revision = 1, uint unix = 900)
    {
        Store.Stage(revision, SaveReason.Autosave, late: false);
        Store.Commit(revision, unix, SaveReason.Autosave);
        Assert.True(Store.Writer.Drain("test"));
    }

    private IReadOnlyList<string> Warnings => _log.Dropped;

    [Theory]
    [InlineData(false)]  // a dedicated server's OnLoad
    [InlineData(true)]   // a game client's hosted world, between its start and the load
    public void ANewWorldTakesWhatWasStoredBeforeItOpened(bool hosted)
    {
        if (hosted) Start(hosted: true);
        Set("early", "set");
        var held = TestMods.As(_mod, () => WorldData.Get<Note>("held"));
        held.Text = "got";
        TestMods.As(_mod, () =>
        {
            PlayerData.Set(Steam, "player", new Note { Text = "p" });
            CharacterData.Set(Hero, "character", new Note { Text = "c" });
        });

        var world = Guid.NewGuid();
        NewWorld(world);

        Assert.Equal(world.ToString(), Store.WorldId);
        Assert.Equal("set", Read("early"));
        Assert.Same(held, TestMods.As(_mod, () => WorldData.Get<Note>("held")));  // the object the mod holds is the stored one
        held.Text = "changed later";
        Assert.Equal("p", TestMods.As(_mod, () => PlayerData.TryGet<Note>(Steam, "player", out var n) ? n.Text : null));
        Assert.Equal("c", TestMods.As(_mod, () => CharacterData.TryGet<Note>(Hero, "character", out var n) ? n.Text : null));
        Assert.Empty(Warnings);

        // it is the world's own data now: saved with it, and read back
        Save();
        SavesRuntime.LabCloseWorld();
        Saved(world);
        Assert.Equal("set", Read("early"));
        Assert.Equal("changed later", Read("held"));
    }

    [Fact]
    public void AReloadOfTheModBeforeTheLoadKeepsWhatItStored()
    {
        Set("early", "first instance");
        TestMods.Retire(_mod);
        NewWorld(Guid.NewGuid());
        Assert.Equal("first instance", Read("early", Loaded("early-mod", 73)));
        Assert.Empty(Warnings);
    }

    [Fact]
    public void AnExistingWorldsDataIsNeitherOverwrittenNorAddedTo()
    {
        var world = Guid.NewGuid();
        NewWorld(world);
        Set("kept", "stored");
        Save();
        SavesRuntime.EndSession();  // the next process
        Start(hosted: true);
        _log.Lines.Clear();

        Set("kept", "early");
        Set("more", "early");
        Saved(world);

        Assert.Equal("stored", Read("kept"));
        Assert.Null(Read("more"));
        var line = Assert.Single(Warnings);
        Assert.Contains("mod early-mod:", line);
        Assert.Contains("the world that opened is not a new one", line);
        Assert.Contains("WorldData \"kept\", WorldData \"more\"", line);
        Assert.Contains("from WorldLoadedEvent on", line);
    }

    [Fact]
    public void AnExistingWorldWithoutADataRecordTakesNothingEither()
    {
        Start(hosted: true);
        Set("early", "x");
        Saved(Guid.NewGuid(), revision: 7);
        Assert.Null(Read("early"));
        Assert.Contains("not a new one", Assert.Single(Warnings));
    }

    // the game's sign says new, but the world's folder holds a record: which of the two is wrong cannot be told
    [Fact]
    public void ANewWorldThatKilnHasARecordOfTakesNothing()
    {
        var world = Guid.NewGuid();
        NewWorld(world);
        Set("kept", "stored");
        Save();
        SavesRuntime.EndSession();
        _log.Lines.Clear();

        Set("early", "x");
        NewWorld(world);

        Assert.Null(Read("early"));
        Assert.Contains("already has a record", Assert.Single(Warnings));
    }

    [Fact]
    public void WhatANewWorldTookStaysOutOfTheNextOne()
    {
        Start(hosted: true);
        Set("early", "first");
        NewWorld(Guid.NewGuid());
        Assert.Equal("first", Read("early"));
        SavesRuntime.LabCloseWorld();
        NewWorld(Guid.NewGuid());
        Assert.Null(Read("early"));
        Assert.Empty(Warnings);  // nothing was stored while no world was open
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void NothingStoredAfterAWorldClosedReachesTheNextOne(bool nextIsNew)
    {
        Start(hosted: true);
        Saved(Guid.NewGuid());
        SavesRuntime.LabCloseWorld();

        Set("closed", "about the closed world");
        Set("closed", "another mod's", _other);
        TestMods.As(_mod, () => PlayerData.Set(Steam, "visits", new Note { Text = "1" }));
        if (nextIsNew) NewWorld(Guid.NewGuid());
        else Saved(Guid.NewGuid());

        Assert.Null(Read("closed"));
        Assert.Null(Read("closed", _other));
        Assert.False(TestMods.As(_mod, () => PlayerData.Contains(Steam, "visits")));
        Assert.Equal(2, Warnings.Count);  // one for each mod
        var line = Assert.Single(Warnings, l => l.Contains("mod early-mod:"));
        Assert.Contains("a world was already open in this session", line);
        Assert.Contains("PlayerData \"visits\"", line);
        Assert.Single(Warnings, l => l.Contains("mod early-other-mod:"));
    }

    // a game client's menu, or a server it joined, before it hosts its first world
    [Fact]
    public void WhatWasStoredBeforeTheWorldsServerStartedIsDropped()
    {
        Start(hosted: true);
        Set("menu", "x");
        Lifecycle.Phase = ServerPhase.Booting;  // the hosted server world starts
        Set("start", "y");
        NewWorld(Guid.NewGuid());
        Assert.Null(Read("menu"));
        Assert.Equal("y", Read("start"));
        var line = Assert.Single(Warnings);
        Assert.Contains("before this world's server started", line);
        Assert.Contains("WorldData \"menu\"", line);
        Assert.DoesNotContain("\"start\"", line);
    }

    // a new world whose id is not known at its load keeps its data in memory: the same rule for the process
    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void ANewWorldWithoutAnIdKeepsOnlyTheFirstWorldsEarlyData(bool afterAnotherWorld)
    {
        Start(hosted: true);
        if (afterAnotherWorld)
        {
            Saved(Guid.NewGuid());
            SavesRuntime.LabCloseWorld();
        }
        Set("early", "x");
        SavesRuntime.LabWorldLoaded(null, 0, 0, newWorld: true);
        Assert.Equal(afterAnotherWorld ? null : "x", Read("early"));
        Assert.Equal(afterAnotherWorld ? 1 : 0, Warnings.Count);

        var world = Guid.NewGuid();
        Store.AdoptWorld(world.ToString());  // the first save gives the id
        Save();
        SavesRuntime.LabCloseWorld();
        Saved(world);
        Assert.Equal(afterAnotherWorld ? null : "x", Read("early"));
    }

    private static void Unreadable() => WorldStore.IoHook = op => { if (op == "list") throw new IOException("busy"); };

    // The pump tries again about once a second, for as long as the folder stays unreadable.
    [Fact]
    public void ANewWorldWhoseDataCannotBeReadYetKeepsWhatWasStored()
    {
        Set("early", "x");
        Unreadable();
        NewWorld(Guid.NewGuid());
        Assert.True(Store.LoadDeferred);
        for (var i = 0; i < 3; i++)
        {
            Assert.Equal("x", Read("early"));
            Set("meanwhile", $"y{i}");  // the world is open to its mods, only its folder is not read
            Assert.False(Store.RetryLoad());
        }
        WorldStore.IoHook = _hook;
        Assert.True(Store.RetryLoad());
        Assert.Equal("x", Read("early"));
        Assert.Equal("y2", Read("meanwhile"));
        Assert.Empty(Warnings);

        var world = Guid.Parse(Store.WorldId!);
        Save();
        SavesRuntime.LabCloseWorld();
        Saved(world);
        Assert.Equal("x", Read("early"));
        Assert.Equal("y2", Read("meanwhile"));
    }

    [Theory]
    [InlineData(false)]  // an existing world
    [InlineData(true)]   // the game calls it new, and the folder, once it can be read, holds a record
    public void AnExistingWorldWhoseDataCannotBeReadYetTakesNothingAndSaysSoOnce(bool calledNew)
    {
        Start(hosted: true);
        var world = Guid.NewGuid();
        NewWorld(world);
        Set("kept", "stored");
        Save();
        SavesRuntime.EndSession();
        Start(hosted: true);
        _log.Lines.Clear();

        Set("kept", "early");
        Set("other", "z", _other);
        Unreadable();
        if (calledNew) NewWorld(world);
        else Saved(world);
        Assert.True(Store.LoadDeferred);
        for (var i = 0; i < 5; i++)
        {
            Set($"meanwhile{i % 2}", "y");
            Assert.False(Store.RetryLoad());
        }
        WorldStore.IoHook = _hook;
        Assert.True(Store.RetryLoad());

        Assert.Equal(calledNew ? null : "stored", Read("kept"));  // a load of revision 0 reads no later generation
        Assert.Null(Read("meanwhile0"));
        Assert.Null(Read("meanwhile1"));
        Assert.Null(Read("other", _other));
        Assert.Equal(2, Warnings.Count);  // one for each mod, with every key it lost
        var line = Assert.Single(Warnings, l => l.Contains("mod early-mod:"));
        Assert.Contains("WorldData \"kept\"", line);
        Assert.Contains("WorldData \"meanwhile0\"", line);
        Assert.Contains("WorldData \"meanwhile1\"", line);
    }

    // a hosted world that closes before its folder could be read: nothing of it is saved, and nothing of it stays
    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void AWorldThatClosesUnreadLeavesNothingToTheNextOne(bool newWorld)
    {
        Start(hosted: true);
        Unreadable();
        Lifecycle.Phase = ServerPhase.Booting;
        Set("early", "x");
        if (newWorld) NewWorld(Guid.NewGuid());
        else Saved(Guid.NewGuid());
        Set("meanwhile", "y");
        SavesRuntime.LabCloseWorld();
        var line = Assert.Single(Warnings);
        Assert.Contains("WorldData \"early\"", line);
        Assert.Contains("WorldData \"meanwhile\"", line);

        WorldStore.IoHook = _hook;
        Lifecycle.Phase = ServerPhase.Booting;
        NewWorld(Guid.NewGuid());
        Assert.Null(Read("early"));
        Assert.Null(Read("meanwhile"));
        Assert.Single(Warnings);
    }

    // The game could not load the save: no load is reported, and the hosted world stops. The next one is the process's
    // first as far as the store knows; what was stored for the failed one must not reach it.
    [Fact]
    public void WhatWasStoredForAWorldThatFailedToLoadStaysOutOfTheNextOne()
    {
        Start(hosted: true);
        Lifecycle.Phase = ServerPhase.Booting;
        Set("failed", "x");
        SavesRuntime.LabCloseWorld();
        Assert.Contains("WorldData \"failed\"", Assert.Single(Warnings));

        Lifecycle.Phase = ServerPhase.Booting;
        Set("second", "y");
        NewWorld(Guid.NewGuid());
        Assert.Null(Read("failed"));
        Assert.Equal("y", Read("second"));
        Assert.Single(Warnings);
    }

    // The load could tell neither id nor header, so the world passed for a new one; its next save names it, and it has data.
    [Fact]
    public void AnIdThatComesLateNeverStartsOverAnExistingWorldsData()
    {
        var world = Guid.NewGuid();
        NewWorld(world);
        Set("kept", "stored");
        Save();
        SavesRuntime.EndSession();
        Start(hosted: false);
        _log.Lines.Clear();

        SavesRuntime.LabWorldLoaded(null, 0, 0, newWorld: false);
        Set("kept", "as if new");
        Set("more", "as if new");
        var told = new List<(string? World, string? Kept)>();
        using (Events.On<WorldLoadedEvent>(e => told.Add((e.WorldId, Read("kept")))))
            SavesRuntime.Adopt(world.ToString(), saving: 2);
        Assert.Equal([(world.ToString(), "stored")], told);  // mods take their data again
        Assert.Null(Read("more"));
        Assert.Contains("WorldData \"more\"", Assert.Single(Warnings));

        Save(revision: 2, unix: 1800);
        SavesRuntime.EndSession();
        Start(hosted: true);
        Saved(world, revision: 2, unix: 1800);
        Assert.Equal("stored", Read("kept"));
    }

    // the same while the folder is busy: nothing is staged over it, and it is read as soon as it can be
    [Fact]
    public void AnIdThatComesLateWaitsForAFolderThatCannotBeRead()
    {
        var world = Guid.NewGuid();
        NewWorld(world);
        Set("kept", "stored");
        Save();
        SavesRuntime.EndSession();
        Start(hosted: false);
        _log.Lines.Clear();

        SavesRuntime.LabWorldLoaded(null, 0, 0, newWorld: false);
        Set("kept", "as if new");
        Unreadable();
        SavesRuntime.Adopt(world.ToString(), saving: 2);
        Assert.True(Store.LoadDeferred);
        Save(revision: 2, unix: 1800);
        WorldStore.IoHook = _hook;
        Assert.True(Store.RetryLoad());
        Assert.Equal("stored", Read("kept"));
        Assert.Single(Warnings);
    }

    // the usual late id: a world that is new, and one Kiln never saw, keep what they have
    [Theory]
    [InlineData(1u)]
    [InlineData(2u)]
    public void AnIdThatComesLateToAWorldWithoutDataKeepsWhatIsInMemory(uint saving)
    {
        SavesRuntime.LabWorldLoaded(null, 0, 0, newWorld: true);
        Set("kept", "x");
        var world = Guid.NewGuid();
        SavesRuntime.Adopt(world.ToString(), saving);
        Assert.Equal(world.ToString(), Store.WorldId);
        Assert.Equal("x", Read("kept"));
        Assert.Empty(Warnings);
    }

    // the save slot of a deleted world: the new world has an id of its own, and the old one's folder is not touched
    [Fact]
    public void ADeletedWorldsDataStaysItsOwn()
    {
        var deleted = Guid.NewGuid();
        NewWorld(deleted);
        Set("kept", "the deleted world's");
        Save();
        SavesRuntime.EndSession();

        Set("early", "x");
        var world = Guid.NewGuid();
        NewWorld(world);
        Assert.Null(Read("kept"));
        Assert.Equal("x", Read("early"));
        Save();
        SavesRuntime.EndSession();

        Start(hosted: true);
        Saved(deleted);
        Assert.Equal("the deleted world's", Read("kept"));
        Assert.Null(Read("early"));
    }

    // a restored backup is an older revision of a world Kiln knows
    [Fact]
    public void ARestoredBackupTakesNothing()
    {
        var world = Guid.NewGuid();
        NewWorld(world);
        Set("kept", "first save");
        Save();
        Set("kept", "second save");
        Save(revision: 2, unix: 1800);
        SavesRuntime.EndSession();
        Start(hosted: true);
        _log.Lines.Clear();

        Set("kept", "early");
        Set("more", "early");
        Saved(world);  // revision 1 again
        Assert.Equal("first save", Read("kept"));
        Assert.Null(Read("more"));
        Assert.Contains("not a new one", Assert.Single(Warnings));
    }

    // a second load report with no close between (no stop event, or a server that loads again): as before this rule
    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void ASecondLoadWithoutACloseBringsNothingAlong(bool another)
    {
        Set("early", "x");
        var world = Guid.NewGuid();
        NewWorld(world);
        Save();
        Set("later", "not saved");
        if (another) NewWorld(Guid.NewGuid());
        else Saved(world);
        Assert.Equal(another ? null : "x", Read("early"));
        Assert.Equal(another ? null : "not saved", Read("later"));  // the same world at the revision it has: nothing is read again
        Assert.Empty(Warnings);
    }

    // who reads first at a load: the per-world settings (their Changed handlers), then WorldLoadedEvent
    [Fact]
    public void TheDataIsInPlaceBeforeAnythingHearsOfTheWorld()
    {
        var seen = new List<string?>();
        var before = RegistryRuntime.WorldChanged;
        RegistryRuntime.WorldChanged = _ => seen.Add("settings " + Read("early"));
        try
        {
            using var loaded = Events.On<WorldLoadedEvent>(_ => seen.Add("loaded " + Read("early")));
            Set("early", "x");
            NewWorld(Guid.NewGuid());
        }
        finally { RegistryRuntime.WorldChanged = before; }
        Assert.Equal(["settings x", "loaded x"], seen);
    }

    // Kiln.Content touches its record of a new world before the load; the record starts at the load all the same
    [Fact]
    public void WhatKilnsOwnServicesHoldBeforeALoadIsNotCarried()
    {
        var kilns = Loaded("kiln-content", 0);
        Set("record", "made before the load", kilns);
        Set("early", "x");
        NewWorld(Guid.NewGuid());
        Assert.Null(Read("record", kilns));
        Assert.Equal("x", Read("early"));
        Assert.Empty(Warnings);
    }

    private sealed class Log(IKilnBackend inner) : IKilnBackend
    {
        public readonly List<string> Lines = [];
        public IReadOnlyList<string> Dropped
        {
            get { lock (Lines) return [.. Lines.Where(l => l.Contains("while no world's data was open is dropped"))]; }
        }

        public string Version => inner.Version;
        public bool IsTickThread => inner.IsTickThread;
        public bool HasFeature(string name) => inner.HasFeature(name);
        public nint Service(string name, uint minVersion) => inner.Service(name, minVersion);

        void IKilnBackend.Log(ulong owner, LogLevel level, string text)
        {
            lock (Lines) Lines.Add(text);
            inner.Log(owner, level, text);
        }
    }
}
