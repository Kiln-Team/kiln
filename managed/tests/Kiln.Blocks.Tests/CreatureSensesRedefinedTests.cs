// SPDX-License-Identifier: MIT
using System.Reflection;
using System.Runtime.InteropServices;
using Xunit;

namespace Kiln.BlockTests;

/// <summary>What a creature block set on its living creatures (its relations, its sense filter's answers) when the block is defined again.
/// Only the npcai table is a fake; the tracking is the real one.</summary>
public sealed unsafe class CreatureSensesRedefinedTests : IDisposable
{
    private const BindingFlags Fields = BindingFlags.Static | BindingFlags.NonPublic;
    private static readonly FieldInfo Table = typeof(AiNative).GetField("_t", Fields)!;
    private static readonly FieldInfo Looked = typeof(AiNative).GetField("_looked", Fields)!;
    private static readonly Dictionary<uint, AiRuntime.Tracked> Live =
        (Dictionary<uint, AiRuntime.Tracked>)typeof(AiRuntime).GetField("Live", Fields)!.GetValue(null)!;
    private readonly object? _table = Table.GetValue(null), _looked = Looked.GetValue(null);
    private readonly NpcFixtureScope _npc = new();
    private readonly ModContext _context = HostAccess.CreateContext(new ModInfo("senses-table", "table", "1", "."), 2009, ".");
    private readonly AiNative.Table* _fake;
    private readonly long _rows = AiRuntime.RowsWritten;
    private static readonly List<string> Writes = [];
    private static ulong _life;
    private static readonly EntityId One = new(99211), Two = new(99212);

    [UnmanagedCallersOnly]
    private static uint Owner(AiNative.Str name) =>
        Marshal.PtrToStringUTF8((nint)name.Ptr, (int)name.Len) == "mod:senses-table" ? 53u : 52u;

    [UnmanagedCallersOnly]
    private static int Pair(uint owner, uint e, uint other, uint relation, float seconds)
    {
        Writes.Add($"{owner}/{e}/{other}={relation}");
        return 0;
    }

    [UnmanagedCallersOnly]
    private static int Release(uint owner)
    {
        Writes.Add($"release {owner}");
        return 0;
    }

    [UnmanagedCallersOnly]
    private static int Row(uint owner, uint e, byte* row)
    {
        Writes.Add($"{owner}/{e}/{(row == null ? "off" : "on")}");
        return 0;
    }

    [UnmanagedCallersOnly]
    private static int Clear(uint owner, uint e)
    {
        Writes.Add($"{owner}/{e}/clear");
        return 0;
    }

    [UnmanagedCallersOnly]
    private static ulong Lifetime(uint e) => _life;

    public CreatureSensesRedefinedTests()
    {
        Writes.Clear();
        _life = 1;
        NpcServerSide.OnTickThread = () => true;
        NpcServerSide.IsClient = () => false;
        _fake = (AiNative.Table*)NativeMemory.AllocZeroed((nuint)sizeof(AiNative.Table));
        _fake->HeaderSize = (uint)sizeof(AiNative.Table);
        _fake->HeaderVersion = AiNative.Version;
        _fake->OwnerOpen = &Owner;
        _fake->EntityRow = &Row;
        _fake->PairClear = &Clear;
        _fake->PairSet = &Pair;
        _fake->OwnerRelease = &Release;
        _fake->EntityLifetime = &Lifetime;
        Table.SetValue(null, Pointer.Box(_fake, typeof(AiNative.Table*)));
        Looked.SetValue(null, true);
    }

    public void Dispose()
    {
        _context.Retire();
        AiRuntime.Retire("senses-table");
        Live.Remove(One.Value);
        Live.Remove(Two.Value);
        AiRuntime.RowsWritten = _rows;
        Table.SetValue(null, _table);
        Looked.SetValue(null, _looked);
        NativeMemory.Free(_fake);
        _npc.Dispose();
    }

    private NpcCreature Creature(string name) => new()
    {
        Mod = "senses-table", Name = name, Variant = $"senses-table:{name}", Template = "clone",
        Owner = new Creatures.OwnerKey(_context.Owner, _context, "senses-table"),
    };
    private static AIBlock Senses(Relation wildlife = Relation.Neutral) => new()
    {
        Relations = new Dictionary<Faction, Relation> { [Faction.Wildlife] = wildlife }, SenseFilter = (_, _) => false,
    };
    private void Spawn(string name, EntityId e)
    {
        var info = Creature(name);
        AiRuntime.Attach(info, Senses());
        AiRuntime.Spawned(info, e);
        Assert.Same(info, Live[e.Value].Creature.Info);
    }

    [Theory]
    [InlineData("none")]
    [InlineData("changed")]
    [InlineData("unloaded")]
    public void A_creature_defined_again_never_runs_its_old_filter_again(string now)
    {
        Spawn("imp", One);
        Spawn("bat", Two);
        var calls = new List<string>();
        AiRuntime.Tracked imp = Live[One.Value], bat = Live[Two.Value];
        if (now == "unloaded") AiRuntime.Retire("senses-table");
        else AiRuntime.Attach(Creature("imp"), now == "none" ? new AIBlock() : Senses());
        AiRuntime.Ask(imp, (_, _) => { calls.Add("imp"); return true; }, new EntityId(77), 2);
        AiRuntime.Ask(bat, (_, _) => { calls.Add("bat"); return true; }, new EntityId(77), 2);
        Assert.Equal(now == "unloaded" ? [] : ["bat"], calls);
    }

    [Fact]
    public void A_creature_defined_again_gives_back_only_what_its_old_definition_set()
    {
        Spawn("imp", One);
        Spawn("bat", Two);
        var bat = Live[Two.Value];
        Live[One.Value].Refused.Add(77);
        Writes.Clear();
        AiRuntime.Attach(Creature("imp"), new AIBlock());
        AiRuntime.Redefined();
        // its row and the pair its filter set; a clear of the entity would take the mod's own Factions.RelatePair pairs with them
        Assert.Equal([$"53/{One.Value}/off", $"53/{One.Value}/77={(uint)Relation.Game}"], Writes);
        Assert.False(Live.ContainsKey(One.Value));

        Spawn("imp", One);
        Writes.Clear();
        var again = Creature("imp");
        AiRuntime.Attach(again, Senses(Relation.Friendly));
        AiRuntime.Redefined();
        Assert.Equal([$"53/{One.Value}/off", $"53/{One.Value}/on"], Writes);
        Assert.Same(again, Live[One.Value].Creature.Info);

        // a body the entity id was given to since: what was set went with the old one
        AiRuntime.Attach(Creature("imp"), new AIBlock());
        Writes.Clear();
        _life = 2;
        AiRuntime.Redefined();
        Assert.Empty(Writes);
        Assert.Same(bat, Live[Two.Value]);
        AiRuntime.Redefined();
        Assert.Empty(Writes);
    }

    [Fact]
    public void A_filter_defined_again_keeps_what_it_ignores_until_it_has_looked()
    {
        Spawn("imp", One);
        Live[One.Value].Refused.Add(77);
        Writes.Clear();
        AiRuntime.Attach(Creature("imp"), Senses());
        AiRuntime.Redefined();
        // giving the pair back here would let it take 77 for an enemy until the next look
        Assert.DoesNotContain(Writes, w => w.Contains("/77="));
        Assert.Contains(77u, Live[One.Value].Refused);
        // and the new definition's own end still gives it back
        Writes.Clear();
        AiRuntime.Attach(Creature("imp"), new AIBlock());
        AiRuntime.Redefined();
        Assert.Contains($"53/{One.Value}/77={(uint)Relation.Game}", Writes);
    }

    [Fact]
    public void A_pair_the_mod_sets_is_its_own_and_no_longer_its_filters()
    {
        Spawn("imp", One);
        Live[One.Value].Refused.UnionWith([77, 78]);
        var outer = HostAccess.Current;
        HostAccess.Current = _context;
        try { Factions.RelatePair(One, new EntityId(77), Relation.Hostile); }
        finally { HostAccess.Current = outer; }
        Writes.Clear();
        AiRuntime.Attach(Creature("imp"), new AIBlock());
        AiRuntime.Redefined();
        Assert.Equal([$"53/{One.Value}/off", $"53/{One.Value}/78={(uint)Relation.Game}"], Writes);
    }

    [Fact]
    public void A_filter_that_throws_gives_back_its_own_answers_only()
    {
        Spawn("imp", One);
        Live[One.Value].Refused.Add(77);
        Writes.Clear();
        AiRuntime.Ask(Live[One.Value], (_, _) => throw new InvalidOperationException("broken"), new EntityId(78), 2);
        Assert.True(Live[One.Value].FilterFailed);
        Assert.Equal([$"53/{One.Value}/77={(uint)Relation.Game}"], Writes);
    }

    [Fact]
    public void A_body_that_takes_over_an_entity_id_keeps_what_was_set_for_it()
    {
        Spawn("imp", One);
        _life = 2;
        Writes.Clear();
        var bat = Creature("bat");
        AiRuntime.Attach(bat, Senses());
        AiRuntime.Spawned(bat, One);
        // the old body's row and pairs went with it; a clear now would take the new body's
        Assert.Equal([$"53/{One.Value}/on"], Writes);
    }
}
