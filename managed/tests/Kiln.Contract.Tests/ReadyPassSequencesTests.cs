// SPDX-License-Identifier: MIT
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;
using Xunit;

namespace Kiln.Contract.Tests;

/// <summary>The content-ready pass of a mod's blocks reads the game's sequences for its casts. Until 0.2.0-dev.33.46 every cast
/// looked at all of them (over 2,000 in the game) to find the few of its own: a mod with a hundred spells made about 60 MB of
/// garbage in one step at the world's start. The checks of one pass share one look now, with the same rules as before.</summary>
public sealed unsafe class ReadyPassSequencesTests : FakeTableTest
{
    private const int Casts = 100;

    private sealed record Sub(string Name, Guid Sequence, uint Id, double Shot);

    // the made-up game: each sequence has one sub-sequence or two, each with a shot at its own moment
    private static readonly List<Sub> Game = [];
    private static readonly List<GameDataNative.Entry> Entries = [];
    private static int _looks;

    private readonly IReadyHost _host = BlockRuntime.Host;
    private readonly PassHost _pass = new();

    public ReadyPassSequencesTests()
    {
        Game.Clear();
        Entries.Clear();
        for (var i = 0; i < 1500; i++)
        {
            var sequence = new Guid(i + 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1);
            Add($"Attack_{i}", sequence, 0.2 + i % 7 * 0.05);
            if (i % 2 == 0) Add($"Attack_{i}_End", sequence, 0.3 + i % 5 * 0.05);
        }
        _looks = 0;
        var t = Alloc<GameDataNative.WaitingTable>();
        var v1 = &t->V1Creatures.V1Buffs.V1;
        v1->Header = new ServiceHeader { Size = (uint)sizeof(GameDataNative.WaitingTable), Version = GameDataNative.Version };
        v1->Count = &FakeCount;
        v1->EntryAt = &FakeEntryAt;
        v1->Find = &FakeFind;
        v1->GetJson = &FakeGetJson;
        Serve(GameDataNative.Service, v1, typeof(Content), "_gd");
        Swap(typeof(Content), "_gdTried", false);
        BlockRuntime.Host = _pass;
    }

    public override void Dispose()
    {
        BlockRuntime.Host = _host;
        base.Dispose();
    }

    private static void Add(string name, Guid sequence, double shot)
    {
        var bytes = Encoding.UTF8.GetBytes(name);
        var text = (byte*)NativeMemory.Alloc((nuint)bytes.Length);   // left allocated, as FakeTableTest's tables
        bytes.CopyTo(new Span<byte>(text, bytes.Length));
        var e = new GameDataNative.Entry
        {
            Size = (uint)sizeof(GameDataNative.Entry), Section = (uint)GameDataSection.Sequences, Id = (uint)Game.Count + 1,
            Name = new NativeStr { Ptr = text, Len = (nuint)bytes.Length },
        };
        sequence.TryWriteBytes(new Span<byte>(e.Guid, 16));
        Entries.Add(e);
        Game.Add(new Sub(name, sequence, e.Id, shot));
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static uint FakeCount(uint section) => section == (uint)GameDataSection.Sequences ? (uint)Entries.Count : 0;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int FakeEntryAt(uint section, uint index, GameDataNative.Entry* e)
    {
        _looks++;
        if (index >= Entries.Count) return ContentNative.NotFound;
        *e = Entries[(int)index];
        return ContentNative.Ok;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int FakeFind(uint section, NativeStr key, GameDataNative.Entry* e)
    {
        var name = key.ToString();
        var i = section == (uint)GameDataSection.Sequences ? Game.FindIndex(s => s.Name == name) : -1;
        if (i < 0) return ContentNative.NotFound;
        *e = Entries[i];
        return ContentNative.Ok;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int FakeGetJson(uint section, uint id, NativeStr path, byte* buf, nuint cap, nuint* len)
    {
        var shot = Game[(int)id - 1].Shot.ToString(System.Globalization.CultureInfo.InvariantCulture);
        var json = path.ToString() == "length" ? """{ "path": "length", "value": 1.5 }"""
            : $$"""{ "path": "events", "value": [ { "$type": "SpawnEntityEvent", "time": {{shot}}, "duration": 0 } ] }""";
        var n = Encoding.UTF8.GetByteCount(json);
        *len = (nuint)n;
        if ((nuint)n >= cap) return ContentNative.BufferTooSmall;
        Encoding.UTF8.GetBytes(json, new Span<byte>(buf, n));
        return ContentNative.Ok;
    }

    private sealed class PassHost : IReadyHost
    {
        public readonly List<Func<bool>> Passes = [];
        public readonly List<JsonObject> Documents = [];

        public void OnReady(Func<bool> run, Func<bool> again) => Passes.Add(run);
        public void After(int steps, Action run) { }
        public bool ModLoaded(string mod) => true;
        public IReadOnlyList<GameDataDefinition> GameDataDefinitions() => [];
        public IReadOnlyList<ContentDefinition> ContentDefinitions() => [];
        public IReadOnlyList<ContentDefinition> Placeholders() => [];
        public Guid? ResolveLate(LateRef r) => null;
        public void RegisterProgram(ulong owner, Guid guid, byte[] blob) { }
        public void ProgramsChanged() { }
        public void CheckBalancing() { }
        public IReadOnlyList<string> ApplyRules(ulong owner, string json, string source)
        {
            Documents.Add(JsonNode.Parse(json)!.AsObject());
            return [];
        }
    }

    private static string Cast(ModBlocks mod, int i, JsonObject json, string? from = null)
    {
        var clone = $"spells.cast-{i}";
        BlockRuntime.AddReady(mod, problem => MoveRuntime.Cast(mod, $"cast-{i}", "cast", clone, from ?? $"Attack_{i * 7}", null, 0.6,
            ev => ev.Type == "SpawnEntityEvent", json, problem));
        return clone;
    }

    private static ModBlocks Spells() => new("spells", 7) { ManifestClients = "mod" };

    [Fact]
    public void The_casts_of_one_pass_share_one_look_at_the_games_sequences()
    {
        var mod = Spells();
        for (var i = 0; i < Casts; i++) Cast(mod, i, []);
        Assert.True(Assert.Single(_pass.Passes)());
        Assert.Empty(mod.Errors);
        Assert.Equal(Entries.Count, _looks);   // before: Casts times as many

        // the same rules as for casts that each have a pass, and so a look, of their own
        var together = Assert.Single(_pass.Documents)["sequences"]!.AsObject();
        Assert.True(together.Count > Casts);   // both sub-sequences of those that have two
        _pass.Documents.Clear();
        var alone = new JsonObject();
        for (var i = 0; i < Casts; i++)
        {
            _pass.Passes.Clear();
            Cast(Spells(), i, []);
            Assert.True(Assert.Single(_pass.Passes)());
        }
        foreach (var document in _pass.Documents)
            foreach (var (entry, rules) in document["sequences"]!.AsObject())
                alone[entry] = rules!.DeepClone();
        Assert.Equal(alone.ToJsonString(), together.ToJsonString());
    }

    [Fact]
    public void A_sequence_a_check_adds_is_there_for_the_checks_after_it()
    {
        var mod = Spells();
        Cast(mod, 0, []);
        BlockRuntime.AddReady(mod, _ =>
        {
            Add("Made_Now", new Guid(9999, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1), 0.25);
            Add("Made_Now_End", new Guid(9999, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1), 0.35);
        });
        var made = Cast(mod, 1, [], "Made_Now");
        Assert.True(Assert.Single(_pass.Passes)());
        Assert.Empty(mod.Errors);
        var rules = Assert.Single(_pass.Documents)["sequences"]!.AsObject();
        Assert.Equal(2, rules.Count(r => r.Key.StartsWith(made, StringComparison.Ordinal)));
    }
}
