// SPDX-License-Identifier: MIT
// The per-step read of followed items (ItemTracker) offline, over a made-up kiln.items table: what it reads in one step,
// that a move is told once it was seen twice and a gone item at once, and that a step with nothing new leaves no garbage.
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Kiln;
using Xunit;

namespace Kiln.ItemsTests;

// swaps Items' table for a made-up one: never at the same time as another test that does
[Collection("items table")]
public sealed unsafe class FollowedItemsTests : IDisposable
{
    private sealed class Backend : IKilnBackend
    {
        public string Version => "test";
        public bool IsTickThread => true;
        public bool HasFeature(string name) => name is "kiln.items" or "items.instances";
        public nint Service(string name, uint minVersion) => 0;
        public void Log(ulong owner, LogLevel level, string text) { }
    }

    private const uint First = 5000, Stamp = 9, Item = 0x43108313;
    private static readonly uint[] Holders = new uint[100];  // by item entity; 0: gone
    private static int _reads;
    private static uint _lastCount;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int ReadInstances(ItemsNative.Instance* items, uint count, uint size, uint flags)
    {
        _reads++;
        _lastCount = count;
        for (var i = 0u; i < count; i++)
        {
            var x = (ItemsNative.Instance*)((byte*)items + i * size);
            var holder = Holders[x->Entity - First];
            if (holder == 0) continue;  // the entry stays as the caller made it: not found
            x->Flags = ItemsNative.InstFound | ItemsNative.InstPlaced;
            (x->Stamp, x->Item, x->Holder, x->Slot) = (Stamp, Item, holder, SlotId.Of(new EntityId(3), (int)(x->Entity - First) % 8).Value);
        }
        return ItemsNative.Ok;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int InstancesStatus(ItemsNative.InstancesStatus* s)
    {
        s->Flags = ItemsNative.InstancesOn;
        return ItemsNative.Ok;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int ReportAdd(ulong owner, delegate* unmanaged[Cdecl]<ItemsNative.TransferReport*, void*, void> report, void* user, ulong* handle)
    {
        *handle = 1;
        return ItemsNative.Ok;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int ReportEnd(ulong handle) => ItemsNative.Ok;

    private static readonly BindingFlags Statics = BindingFlags.Static | BindingFlags.NonPublic;
    private readonly FieldInfo[] _fields = new[] { "_table", "_v3", "_v4" }.Select(n => typeof(Items).GetField(n, Statics)!).ToArray();
    private readonly object?[] _previous;
    private readonly IKilnBackend _was = Kiln.Backend.Current;
    private readonly ItemsNative.TableV4* _t;
    private readonly Action<ulong> _step = typeof(ItemTracker).GetMethod("Step", Statics)!.CreateDelegate<Action<ulong>>();
    private readonly List<IDisposable> _handles = new();
    private readonly List<(uint Entity, uint From, uint To)> _moved = new();
    private readonly List<uint> _gone = new();

    public FollowedItemsTests()
    {
        _previous = _fields.Select(f => f.GetValue(null)).ToArray();
        _t = (ItemsNative.TableV4*)NativeMemory.AllocZeroed((nuint)sizeof(ItemsNative.TableV4));
        _t->V3.V3.V2.V1.Header = new ServiceHeader { Size = (uint)sizeof(ItemsNative.TableV4), Version = 4 };
        _t->V3.V3.TransferReportAdd = &ReportAdd;
        _t->V3.V3.TransferEnd = &ReportEnd;
        _t->ReadInstances = &ReadInstances;
        _t->GetInstancesStatus = &InstancesStatus;
        _fields[0].SetValue(null, Pointer.Box(_t, typeof(ItemsNative.Table*)));
        _fields[1].SetValue(null, null);
        _fields[2].SetValue(null, null);
        Kiln.Backend.Current = new Backend();
        Array.Fill(Holders, 1u);
        ItemTracker.Moved += OnMoved;
        ItemTracker.Gone += OnGone;
        for (var i = 0u; i < Holders.Length; i++) _handles.Add(ItemTracker.Follow(ItemRefs.Of(First + i, Item, Stamp)));
    }

    public void Dispose()
    {
        foreach (var h in _handles) h.Dispose();
        ItemTracker.Moved -= OnMoved;
        ItemTracker.Gone -= OnGone;
        Kiln.Backend.Current = _was;
        for (var i = 0; i < _fields.Length; i++) _fields[i].SetValue(null, _previous[i]);
        NativeMemory.Free(_t);
    }

    private void OnMoved(ItemInstanceRef item, ItemLocation from, ItemLocation to, ItemMoveCause cause) =>
        _moved.Add((item.Entity.Id.Value, from.Holder.Value, to.Holder.Value));

    private void OnGone(ItemInstanceRef item, ItemLocation last, ulong step) => _gone.Add(item.Entity.Id.Value);

    [Fact]
    public void A_move_is_told_once_seen_twice_and_a_gone_item_at_once()
    {
        ulong step = 1;
        for (; step <= 4; step++) _step(step);
        Assert.Empty(_moved);
        Holders[7] = 2;
        for (var i = 0; i < 6; i++) _step(step++);  // 100 items at 64 a step: each is read in every second step
        Assert.Equal((First + 7, 1u, 2u), Assert.Single(_moved));
        Assert.Empty(_gone);
        Holders[70] = 0;
        for (var i = 0; i < 6; i++) _step(step++);
        Assert.Equal(First + 70, Assert.Single(_gone));
        Assert.Single(_moved);
    }

    [Fact]
    public void A_step_with_nothing_new_reads_its_share_and_leaves_no_garbage()
    {
        ulong step = 1;
        for (; step <= 20; step++) _step(step);
        var reads = _reads;
        var before = GC.GetAllocatedBytesForCurrentThread();
        for (var i = 0; i < 100; i++) _step(step++);
        var bytes = GC.GetAllocatedBytesForCurrentThread() - before;
        Assert.Equal(100, _reads - reads);
        Assert.Equal((uint)ItemTracker.ReadsPerStep, _lastCount);
        Assert.True(bytes < 100 * 256, $"{bytes} bytes in 100 steps");
    }
}
