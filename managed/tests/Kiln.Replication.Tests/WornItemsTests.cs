// SPDX-License-Identifier: MIT
// Items.HeldAndEquipped (Kiln's own: the affix pass, several times a second for every player) against Items.Held and
// Items.Equipped one by one, on the game's reflected SlotSelection (the TestKit's kiln.types over Kiln.Game's dump, which this
// project has; Kiln.Items.Tests has none): the same items in the same order, with one read of the inventories instead of 16.
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Kiln;
using Kiln.TestKit;
using Xunit;

namespace ReplicationTests;

public sealed unsafe class WornItemsTests : IDisposable
{
    private const uint Bag = 5001, Bar = 5002, Sword = 0x5A0D0001, Ring = 0x5A0D0002;

    private static readonly EquipmentSlot[] Slots =
    [
        EquipmentSlot.ArmourHead, EquipmentSlot.Ring0, EquipmentSlot.Ring1, EquipmentSlot.RangedWeapon, EquipmentSlot.Shield,
        EquipmentSlot.Arrow, EquipmentSlot.Spell, EquipmentSlot.Glider, EquipmentSlot.Backpack,
    ];

    private static ItemsNative.Instance[] _carried = [];
    private static int _reads;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int Holder(uint holder, ItemsNative.Instance* into, uint room, uint size, uint* count, byte* initialized)
    {
        _reads++;
        *count = (uint)_carried.Length;
        *initialized = 1;
        for (var i = 0; i < _carried.Length && i < room; i++) into[i] = _carried[i];
        return _carried.Length > room ? ItemsNative.BufferTooSmall : ItemsNative.Ok;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int On(ItemsNative.InstancesStatus* status)
    {
        status->Flags = ItemsNative.InstancesOn;
        return ItemsNative.Ok;
    }

    private static ItemsNative.Instance Item(uint entity, uint item, uint inventory, int index, int flat) => new()
    {
        Entity = entity, Stamp = entity - 1000, Item = item, Holder = 7, FlatSlot = (uint)flat, Count = 1,
        Slot = SlotId.Of(new EntityId(inventory), index).Value, Flags = ItemsNative.InstFound | ItemsNative.InstPlaced,
    };

    public void Dispose() => _carried = [];

    [Fact]
    public void One_read_gives_the_held_and_worn_items_the_single_calls_give()
    {
        using var kiln = new KilnHarness();
        kiln.Step();
        kiln.Run(() =>
        {
            var table = Items.V4;
            var wasHolder = table->ReadHolder;
            var wasStatus = table->GetInstancesStatus;
            table->ReadHolder = &Holder;
            table->GetInstancesStatus = &On;
            try
            {
                // more item entities than the read's first buffer holds; a plain stack (no stamp) and an entry that is no item among them
                var carried = Enumerable.Range(0, 90).Select(i => Item(2000 + (uint)i, Sword, 6000 + (uint)(i / 8), i % 8, 40 + i)).ToList();
                carried.Insert(3, Item(3001, Ring, Bag, 2, 3));
                carried.Insert(9, Item(3002, Sword, Bar, 5, 9));
                carried.Insert(11, Item(3003, Ring, Bag, 7, 11) with { Stamp = 0 });
                carried.Insert(12, Item(3004, Sword, Bag, 6, 12) with { Flags = 0 });
                carried.Insert(20, Item(3005, Sword, Bag, 4, 20));
                _carried = [.. carried];

                var type = GameTypes.Find("SlotSelection") ?? throw new InvalidOperationException("SlotSelection is not in Kiln.Game's dump");
                (SlotId Held, ItemInstanceRef[] One) Look(bool action, params (EquipmentSlot Slot, uint Inventory, byte Index)[] worn)
                {
                    var bytes = new byte[type.Size];
                    void Cell(string path, uint inventory, byte index)
                    {
                        var at = ReflectedValue.ResolvePath(type, path).Offset;
                        BitConverter.TryWriteBytes(bytes.AsSpan(at), inventory);
                        bytes[at + 4] = index;
                    }
                    if (action) Cell("actionItem.slotId", Bag, 4);
                    BitConverter.TryWriteBytes(bytes.AsSpan(ReflectedValue.ResolvePath(type, "actionbarEntityIds[1]").Offset), Bar);
                    bytes[ReflectedValue.ResolvePath(type, "actionbarSlotSelection.index").Offset] = 8 + 5;
                    var fields = type.Field("equipment")!.Value.Type.Resolved.Fields;
                    foreach (var (slot, inventory, index) in worn) Cell("equipment." + fields[(int)slot].Name, inventory, index);
                    var who = kiln.Entities.Create();
                    kiln.Entities.SetBytes(who, "SlotSelection", bytes);

                    _reads = 0;
                    ItemInstanceRef[] single = [Items.Held(who), .. Slots.Select(s => Items.Equipped(who, s))];
                    var before = _reads;
                    _reads = 0;
                    var one = Items.HeldAndEquipped(who, Slots);
                    Assert.Equal(single, one);
                    Assert.Equal(1, _reads);
                    Assert.Equal(1 + worn.Length, before);  // one of every item carried for each filled slot
                    return (PlayerSlots.Held(PlayerSlots.Selection(who)!), one);
                }

                // a read whose buffer was too small is made again; the larger one is kept for the next
                for (var i = 0; i < 2; i++) Assert.Equal(94, ItemInstances.ReadHolder(new EntityId(7), out _).Count);  // all but the entry that is none
                Assert.InRange(_reads, 2, 3);
                _reads = 0;
                Assert.True(Items.Held(kiln.Entities.Create()).IsNone);  // no player: none, and nothing is read
                Assert.Equal(0, _reads);
                var (held, got) = Look(false, (EquipmentSlot.Ring0, Bag, 2), (EquipmentSlot.Ring1, Bag, 7), (EquipmentSlot.Shield, Bag, 6),
                    (EquipmentSlot.Glider, Bag, 1), (EquipmentSlot.Backpack, Bag, 2));
                Assert.Equal(SlotId.Of(new EntityId(Bar), 5), held);
                Assert.Equal(3002u, got[0].Entity.Id.Value);                                      // the hand: the selected bar slot
                Assert.Equal(3001u, got[1 + Array.IndexOf(Slots, EquipmentSlot.Ring0)].Entity.Id.Value);
                Assert.Equal(3001u, got[1 + Array.IndexOf(Slots, EquipmentSlot.Backpack)].Entity.Id.Value);  // a slot named twice answers twice
                Assert.True(got[1 + Array.IndexOf(Slots, EquipmentSlot.Ring1)].IsNone);           // a plain stack
                Assert.True(got[1 + Array.IndexOf(Slots, EquipmentSlot.Shield)].IsNone);          // no item entity there
                Assert.True(got[1 + Array.IndexOf(Slots, EquipmentSlot.Glider)].IsNone);          // nothing in the slot
                Assert.Equal(3005u, Look(true).One[0].Entity.Id.Value);                           // the running action's item comes first

                _reads = 0;
                Assert.All(Items.HeldAndEquipped(kiln.Entities.Create(), Slots), r => Assert.True(r.IsNone));  // not a player
                Assert.Equal(0, _reads);
                Assert.Throws<ArgumentException>(() => Items.HeldAndEquipped(EntityId.None, Slots));
            }
            finally
            {
                table->ReadHolder = wasHolder;
                table->GetInstancesStatus = wasStatus;
            }
        });
    }
}
