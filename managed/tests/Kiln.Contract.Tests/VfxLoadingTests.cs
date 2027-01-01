// SPDX-License-Identifier: MIT
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Kiln.TestKit;
using Xunit;

namespace Kiln.Contract.Tests;

/// <summary>Vfx.Prepare, Vfx.LoadInfo and Vfx.Usage.Pictures over a made-up kiln.vfx table (kiln_vfx.h, since 1.0.5).</summary>
public sealed unsafe class VfxLoadingTests : FakeTableTest
{
    private static readonly VfxId Effect = VfxId.Of("826ea0d6-2181-4fea-8aba-3491cd40c39d");
    private static readonly List<float> Asked = [];
    private static uint _flags;
    private static int _pictures;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int Prepare(ulong owner, Guid* id, float seconds)
    {
        if (owner != 31 || *id != Effect.Guid) return -1;
        Asked.Add(seconds);
        return 0;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int Load(ulong owner, Guid* id, VfxNative.LoadAnswer* info)
    {
        if (*id != Effect.Guid || info->Size != 32 || owner != 31) return -1;
        *info = new() { Size = 32, State = 1, Flags = _flags, PreparedMs = 12_500, PictureBytes = 5_000_000_000, Pictures = 3 };
        return 0;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int Pools(VfxNative.Pools* p)
    {
        p->Effects = 7;
        return 0;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int Pictures(VfxNative.PictureAnswer* p)
    {
        if (p->Size != 48) return -1;
        *p = new() { Size = 48, TakesTurns = 1, PoolBytes = 5_000_000_000, FreeBytes = 2, ModBytes = 3, HeldBytes = 4, Slots = 512, SlotsUsed = 200 };
        return _pictures;
    }

    [Fact]
    public void PrepareAndLoadInfoUseTheCallingOwnerAndCheckTheTableTail()
    {
        Assert.Equal(216, sizeof(VfxNative.LoadingTable));
        Assert.Equal(192, (int)Marshal.OffsetOf<VfxNative.LoadingTable>(nameof(VfxNative.LoadingTable.Prepare)));
        Assert.Equal(32, sizeof(VfxNative.LoadAnswer));
        Assert.Equal(48, sizeof(VfxNative.PictureAnswer));
        var table = Alloc<VfxNative.LoadingTable>();
        table->Prepare = &Prepare;
        table->LoadInfo = &Load;
        table->PictureUse = &Pictures;
        table->Culling.Usage.GetUsage = &Pools;
        Swap(typeof(VfxNative), "_table", Box((VfxNative.Table*)table));
        var previous = HostAccess.Current;
        var mod = HostAccess.CreateContext(new ModInfo("test.fx", "Test", "1.0.0", "/mods/test.fx"), 31, ".");
        HostAccess.Current = mod;
        try
        {
            Asked.Clear();
            _flags = 0;
            _pictures = 0;
            table->Culling.Usage.Read.Move.Budget.V1.Header.Size = 192;
            Assert.False(Vfx.Prepare(Effect));
            Assert.Null(Vfx.LoadInfo(Effect));
            Assert.Equal(7, Vfx.Usage!.Value.Effects.Running);
            Assert.Null(Vfx.Usage!.Value.Pictures);

            table->Culling.Usage.Read.Move.Budget.V1.Header.Size = 216;
            foreach (var wrong in new[] { -1f, 600.5f, float.NaN, float.PositiveInfinity }) Assert.False(Vfx.Prepare(Effect, wrong));
            Assert.False(Vfx.Prepare(VfxId.None));
            Assert.False(Vfx.Prepare(VfxId.Of("11111111-2181-4fea-8aba-3491cd40c39d")));
            Assert.True(Vfx.Prepare(Effect));
            Assert.True(Vfx.Prepare(Effect, 600));
            Assert.True(Vfx.Prepare(Effect, 0));
            Assert.Equal([30f, 600f, 0f], Asked);

            var info = Vfx.LoadInfo(Effect)!.Value;
            Assert.Equal(new VfxLoadInfo { State = VfxLoadState.Loading, PreparedSeconds = 12.5f }, info);
            _flags = 3;
            info = Vfx.LoadInfo(Effect)!.Value;
            Assert.True(info.Held);
            Assert.Equal(3, info.Pictures);
            Assert.Equal(5_000_000_000, info.PictureBytes);
            Assert.Null(Vfx.LoadInfo(VfxId.None));

            Assert.Equal(new VfxPictureUse { PoolBytes = 5_000_000_000, FreeBytes = 2, ModBytes = 3, HeldBytes = 4, Slots = 512, SlotsUsed = 200, TakesTurns = true },
                Vfx.Usage!.Value.Pictures);
            _pictures = -1;
            Assert.Null(Vfx.Usage!.Value.Pictures);

            mod.Retire();
            Assert.False(Vfx.Prepare(Effect));
            Assert.Null(Vfx.LoadInfo(Effect));
            Assert.Equal(3, Asked.Count);
        }
        finally { HostAccess.Current = previous; mod.Retire(); }
    }
}
