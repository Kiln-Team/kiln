// SPDX-License-Identifier: MIT
// Kiln.Quests places a mod's NPC ("place" in quests/*.json) when the server starts, before the game's NPC registry can say who is
// locked: that comes once the world runs. The game removes a roster NPC whose unlock does not hold, so an NPC spawned before the
// answer disappeared a second later, again at each of its five retries (lab world-switch-test, a locked villager). Over the test
// kit's fake world and a synthetic kiln.knowledge table.
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Kiln.TestKit;
using Xunit;

namespace Kiln.WorldTests;

[Collection("kiln.world backend")]
public sealed unsafe class NpcPlacingTests : IDisposable
{
    private const uint Unlock = 0x113dd6d8;
    private static readonly Guid Villager = new("2a1c9d47-6f0e-4b52-9a31-7d8e5c3b1f60");

    // what the fake kiln.knowledge says: the game's knowledge update runs, and the roster's one entry
    private static bool _applying;
    private static uint _npcId, _unlockId;
    private static byte _unlocked;  // 0xff: the registry cannot say yet
    private static readonly List<(uint Op, uint Target, uint Id)> Submitted = [];

    private readonly FieldInfo _tableField = typeof(KnowledgeNative).GetField("_table", BindingFlags.NonPublic | BindingFlags.Static)!;
    private readonly object? _saved;
    private readonly KnowledgeNative.Table* _table;

    public NpcPlacingTests()
    {
        _saved = _tableField.GetValue(null);
        _table = (KnowledgeNative.Table*)NativeMemory.AllocZeroed((nuint)sizeof(KnowledgeNative.Table));
        _table->Header.Size = (uint)sizeof(KnowledgeNative.Table);
        // Kiln.Quests' other parts ask the table too once it is there: every slot answers "unavailable", never a null call
        for (var at = sizeof(ServiceHeader); at < sizeof(KnowledgeNative.Table); at += sizeof(nint))
            *(nint*)((byte*)_table + at) = (nint)(delegate* unmanaged[Cdecl]<int>)&Unavailable;
        _table->LastSeq = &LastSeq;
        _table->Status = &Status;
        _table->CatalogCount = &CatalogCount;
        _table->Npc = &Npc;
        _table->Submit = &Submit;
        _table->Result = &Result;
        (_applying, _npcId, _unlockId, _unlocked) = (false, NativeIds.Fnv(Villager), Unlock, 0xff);
        Submitted.Clear();
    }

    public void Dispose()
    {
        // what still waits belongs to this test's world
        foreach (var name in new[] { "Unanswered", "Unlocking", "Waiting" })
            (typeof(NativeQuests).GetField(name, BindingFlags.NonPublic | BindingFlags.Static)?.GetValue(null) as System.Collections.IList)?.Clear();
        _tableField.SetValue(null, _saved);
        // the table stays allocated: the grant's result pump may still hold it
        Capabilities.Reset();
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int Status(KnowledgeNative.Status* s)
    {
        s->Knowledge = s->Changes = s->Npc = 1;
        s->Applying = _applying ? 1u : 0u;
        s->Npcs = 1;
        return KnowledgeNative.Ok;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static uint CatalogCount(uint catalog) => catalog == 1 ? 1u : 0u;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int Npc(uint index, KnowledgeNative.Npc* o, byte* name, nuint cap, nuint* len)
    {
        if (index != 0) return KnowledgeNative.NotFound;
        *o = new KnowledgeNative.Npc { Size = (uint)sizeof(KnowledgeNative.Npc), NpcId = _npcId, Unlocked = _unlocked };
        o->Unlock.Id = _unlockId;
        name[0] = 0;
        *len = 0;
        return KnowledgeNative.Ok;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int Submit(ulong owner, KnowledgeNative.Request* r, ulong* id)
    {
        Submitted.Add((r->Op, r->Target, r->Id));
        *id = (ulong)Submitted.Count;
        return KnowledgeNative.Ok;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int Result(ulong request, KnowledgeNative.Result* r) => KnowledgeNative.NotFound;  // still waiting for its step

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int Unavailable() => KnowledgeNative.Unavailable;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static ulong LastSeq() => 0;

    private KilnHarness World()
    {
        var kiln = new KilnHarness();
        kiln.Step(2);
        kiln.Spawned.AddTemplate("Townsfolk_Villager", TemplateKind.Creature, id: Villager);
        _tableField.SetValue(null, Pointer.Box(_table, typeof(KnowledgeNative.Table*)));
        return kiln;
    }

    // what Kiln does with an NPC of a mod's quests/*.json once the world's data is open
    private static void Place(KilnHarness kiln)
    {
        var npc = new NativeNpcInfo("legends", "giver", "legends:giver", "Townsfolk_Villager", Villager, false, 0, false, 0,
            new NativePlacement(new QuestPlace { At = new WorldPosition(100, 10, 100), Exact = true }, 0, false, null), "", "");
        var method = typeof(NativeQuests).GetMethod("PlaceNpc", BindingFlags.NonPublic | BindingFlags.Static)!;
        var args = new object[method.GetParameters().Length];
        Array.Fill(args, Type.Missing);
        args[0] = npc;
        kiln.Run(() => { method.Invoke(null, BindingFlags.OptionalParamBinding, null, args, null); });
    }

    private static int Spawns(KilnHarness kiln) => kiln.Spawned.Calls.Count(c => c.Kind == FakeSpawnKind.Entity);

    [Fact]
    public void A_locked_npc_is_not_spawned_before_the_roster_can_say_and_gets_its_unlock_first()
    {
        using var kiln = World();
        Place(kiln);  // the server started: the world does not run yet
        kiln.Step(400);
        Assert.Equal(0, Spawns(kiln));
        Assert.Empty(Submitted);

        _applying = true;  // the world runs; the registry has not been computed yet
        kiln.Step(5);
        Assert.Equal(0, Spawns(kiln));
        Assert.Empty(Submitted);

        _unlocked = 0;
        kiln.Step(5);
        Assert.Equal([(1u, 0u, Unlock)], Submitted);  // a grant, to the world
        Assert.Equal(0, Spawns(kiln));  // and the NPC once the grant is through
    }

    [Fact]
    public void An_unlocked_npc_is_spawned_once_when_the_roster_says_so()
    {
        using var kiln = World();
        Place(kiln);
        Place(kiln);  // asked twice before the answer (a second world load): one NPC waits, not two
        kiln.Step(5);
        Assert.Equal(0, Spawns(kiln));

        (_applying, _unlocked) = (true, 1);
        kiln.Step(5);
        Assert.Equal(1, Spawns(kiln));
        Assert.Empty(Submitted);
    }

    [Fact]
    public void A_roster_that_never_says_does_not_keep_the_npc_away_for_good()
    {
        using var kiln = World();
        _applying = true;
        Place(kiln);
        kiln.Step(290);
        Assert.Equal(0, Spawns(kiln));
        kiln.Step(30);
        Assert.Equal(1, Spawns(kiln));
    }

    [Theory]
    [InlineData(false, Unlock)]  // not in the roster (the entry there is another NPC's)
    [InlineData(true, 0u)]       // in the roster, with nothing to unlock
    public void An_npc_the_game_cannot_lock_is_spawned_at_once(bool listed, uint unlock)
    {
        using var kiln = World();
        if (!listed) _npcId++;
        _unlockId = unlock;
        Place(kiln);
        kiln.Step(2);
        Assert.Equal(1, Spawns(kiln));
    }
}
