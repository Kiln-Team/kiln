// SPDX-License-Identifier: MIT
// Kiln.Client's BuildMaterials (BuildMaterials.cs) against a fake kiln.build.materials v1 table (32 bytes):
// verifies byte-exact ABI layout with kiln_build_materials.h, per-mod add/remove/clear/get/getAll semantics,
// argument validation, mod-context enforcement, capability gating, fallback row reporting, and 1.0 late-call rules.
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Runtime.Loader;
using Kiln.TestKit;
using Xunit;

namespace Kiln.Api.Tests;

public sealed unsafe class BuildMaterialsTests : IDisposable
{
    private readonly IKilnBackend _previous = Backend.Current;
    private readonly FakeBackend _backend = new();
    private readonly ModContext _modA;
    private readonly ModContext _modB;
    private readonly ModContext? _outerMod = ModContext.CurrentMod;

    public BuildMaterialsTests()
    {
        Backend.Current = _backend;
        ModAttribution.ForgetLogged();
        FakeBuildMaterialsTable.Reset();
        _backend.Tables[BuildMaterialsNative.Service] = FakeBuildMaterialsTable.Create(32);
        _backend.Features.Add(BuildMaterials.Capability);
        BuildMaterialsNative.ResetForTests();
        _modA = HostAccess.CreateContext(new ModInfo("bm-a", "bm-a", "1.0.0", Path.GetTempPath()), 101, Path.GetTempPath());
        _modB = HostAccess.CreateContext(new ModInfo("bm-b", "bm-b", "1.0.0", Path.GetTempPath()), 202, Path.GetTempPath());
    }

    public void Dispose()
    {
        BuildMaterialsNative.ResetForTests();
        ModAttribution.ForgetLogged();
        ModContext.CurrentMod = _outerMod;
        Backend.Current = _previous;
    }

    private static int Offset<T>(T* start, void* field) where T : unmanaged => (int)((byte*)field - (byte*)start);

    private static ModContext NewMod(string id, ulong owner) =>
        HostAccess.CreateContext(new ModInfo(id, id, "1.0.0", Path.GetTempPath()), owner, Path.GetTempPath());

    [Fact]
    public void The_binding_is_kiln_build_materials_h_byte_for_byte()
    {
        Assert.Equal(32, sizeof(BuildMaterialsNative.Table));
        var t = default(BuildMaterialsNative.Table);
        Assert.Equal(8, Offset(&t, &t.Add));
        Assert.Equal(16, Offset(&t, &t.Remove));
        Assert.Equal(24, Offset(&t, &t.Get));
        Assert.Equal(new uint[] { 0, 1, 2 }, Enum.GetValues<BuildShapeKind>().Select(v => (uint)v));
        Assert.Equal("client.build_materials", BuildMaterials.Capability);
    }

    [Fact]
    public void Add_remove_clear_and_get_are_scoped_per_mod_with_deduplicated_union()
    {
        Assert.True(BuildMaterials.Available);

        ModContext.CurrentMod = _modA;
        Assert.True(BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(1001)));
        Assert.True(BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(1001)));  // idempotent
        Assert.True(BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(1002)));
        Assert.True(BuildMaterials.Add(BuildShapeKind.Roof, new ItemId(3001)));
        Assert.True(BuildMaterials.Add(BuildShapeKind.Terrain, new ItemId(4001)));

        ModContext.CurrentMod = _modB;
        Assert.True(BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(1002)));  // shared with modA
        Assert.True(BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(1003)));

        // Per-mod Get vs GetAll.
        ModContext.CurrentMod = _modA;
        Assert.Equal([new ItemId(1001), new ItemId(1002)], BuildMaterials.Get(BuildShapeKind.Wall));
        Assert.Equal([new ItemId(3001)], BuildMaterials.Get(BuildShapeKind.Roof));
        Assert.Equal([new ItemId(4001)], BuildMaterials.Get(BuildShapeKind.Terrain));

        ModContext.CurrentMod = _modB;
        Assert.Equal([new ItemId(1002), new ItemId(1003)], BuildMaterials.Get(BuildShapeKind.Wall));
        Assert.Empty(BuildMaterials.Get(BuildShapeKind.Roof));

        // GetAll works even outside mod code.
        ModContext.CurrentMod = null;
        Assert.Equal([new ItemId(1001), new ItemId(1002), new ItemId(1003)], BuildMaterials.GetAll(BuildShapeKind.Wall));

        // Removing an item only owned by modB fails for modA; removing shared 1002 keeps it in union for modB.
        ModContext.CurrentMod = _modA;
        Assert.False(BuildMaterials.Remove(BuildShapeKind.Wall, new ItemId(1003)));
        Assert.True(BuildMaterials.Remove(BuildShapeKind.Wall, new ItemId(1002)));
        Assert.Equal([new ItemId(1001)], BuildMaterials.Get(BuildShapeKind.Wall));
        Assert.Equal([new ItemId(1001), new ItemId(1002), new ItemId(1003)], BuildMaterials.GetAll(BuildShapeKind.Wall));

        // Clear removes only the calling mod's entries for that shape.
        Assert.True(BuildMaterials.Clear(BuildShapeKind.Wall));
        Assert.False(BuildMaterials.Clear(BuildShapeKind.Wall));
        Assert.Empty(BuildMaterials.Get(BuildShapeKind.Wall));
        Assert.Equal([new ItemId(3001)], BuildMaterials.Get(BuildShapeKind.Roof));
        Assert.Equal([new ItemId(1002), new ItemId(1003)], BuildMaterials.GetAll(BuildShapeKind.Wall));
    }

    [Fact]
    public void Bad_arguments_and_missing_mod_context_throw_before_native_calls()
    {
        ModContext.CurrentMod = _modA;
        Assert.Throws<ArgumentException>(() => BuildMaterials.Add(BuildShapeKind.Wall, ItemId.None));
        Assert.Throws<ArgumentException>(() => BuildMaterials.Remove(BuildShapeKind.Wall, ItemId.None));
        Assert.Throws<ArgumentOutOfRangeException>(() => BuildMaterials.Add((BuildShapeKind)99, new ItemId(10)));
        Assert.Throws<ArgumentOutOfRangeException>(() => BuildMaterials.Remove((BuildShapeKind)99, new ItemId(10)));
        Assert.Throws<ArgumentOutOfRangeException>(() => BuildMaterials.Clear((BuildShapeKind)99));
        Assert.Throws<ArgumentOutOfRangeException>(() => BuildMaterials.Get((BuildShapeKind)99));
        Assert.Throws<ArgumentOutOfRangeException>(() => BuildMaterials.GetAll((BuildShapeKind)99));

        ModContext.CurrentMod = null;
        Assert.Throws<InvalidOperationException>(() => BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(10)));
        Assert.Throws<InvalidOperationException>(() => BuildMaterials.Remove(BuildShapeKind.Wall, new ItemId(10)));
        Assert.Throws<InvalidOperationException>(() => BuildMaterials.Clear(BuildShapeKind.Wall));
        Assert.Throws<InvalidOperationException>(() => BuildMaterials.Get(BuildShapeKind.Wall));

        var ownerless = HostAccess.CreateContext(new ModInfo("no-owner", "no-owner", "1.0.0", Path.GetTempPath()), 0, Path.GetTempPath());
        ModContext.CurrentMod = ownerless;
        Assert.Throws<InvalidOperationException>(() => BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(10)));
        Assert.Throws<InvalidOperationException>(() => BuildMaterials.Get(BuildShapeKind.Wall));
    }

    [Fact]
    public void Every_way_it_can_be_off_answers_plainly()
    {
        ModContext.CurrentMod = _modA;
        FakeBuildMaterialsTable.NextAddResult = BuildMaterialsNative.Revoked;
        Assert.False(BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(10)));
        FakeBuildMaterialsTable.NextAddResult = BuildMaterialsNative.Unavailable;
        Assert.Throws<KilnUnavailableException>(() => BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(10)));
        FakeBuildMaterialsTable.NextAddResult = null;

        // Capability off: Add throws KilnUnavailableException, Remove/Clear/Get/GetAll degrade safely.
        _backend.Features.Remove(BuildMaterials.Capability);
        Assert.False(BuildMaterials.Available);
        var ex = Assert.Throws<KilnUnavailableException>(() => BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(10)));
        Assert.Equal(BuildMaterials.Capability, ex.Capability);

        // Missing service table: Available false, Add throws, Remove/Clear/Get/GetAll return false / empty.
        _backend.Tables.Remove(BuildMaterialsNative.Service);
        BuildMaterialsNative.ResetForTests();
        Assert.False(BuildMaterials.Available);
        Assert.Throws<KilnUnavailableException>(() => BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(10)));
        Assert.False(BuildMaterials.Remove(BuildShapeKind.Wall, new ItemId(10)));
        Assert.False(BuildMaterials.Clear(BuildShapeKind.Wall));
        Assert.Empty(BuildMaterials.Get(BuildShapeKind.Wall));
        Assert.Empty(BuildMaterials.GetAll(BuildShapeKind.Wall));

        // Short table (older host): treated as unavailable.
        _backend.Tables[BuildMaterialsNative.Service] = FakeBuildMaterialsTable.Create(16);
        _backend.Features.Add(BuildMaterials.Capability);
        BuildMaterialsNative.ResetForTests();
        Assert.False(BuildMaterials.Available);
        Assert.Throws<KilnUnavailableException>(() => BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(10)));
    }

    [Fact]
    public void A_mod_lists_as_many_as_it_likes_and_reads_them_all_back()
    {
        ModContext.CurrentMod = _modA;
        var all = Enumerable.Range(1, 5000).Select(i => new ItemId((uint)i)).ToArray();
        foreach (var item in all) Assert.True(BuildMaterials.Add(BuildShapeKind.Wall, item));
        Assert.Equal(all, BuildMaterials.Get(BuildShapeKind.Wall));
        Assert.Equal(all, BuildMaterials.GetAll(BuildShapeKind.Wall));
    }

    [Fact]
    public void Get_reads_again_when_the_list_grew_meanwhile()
    {
        ModContext.CurrentMod = _modA;
        Assert.True(BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(1001)));
        FakeBuildMaterialsTable.GrowOnNextFill = (101, 1, 1002);
        Assert.Equal([new ItemId(1001), new ItemId(1002)], BuildMaterials.Get(BuildShapeKind.Wall));
    }

    [Fact]
    public void A_late_call_of_an_unloaded_mod_does_nothing()
    {
        // A live mod's entry stays untouched while a retired mod makes late calls in every shape.
        ModContext.CurrentMod = _modB;
        Assert.True(BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(2001)));
        ModContext.CurrentMod = null;

        string State() => $"{FakeBuildMaterialsTable.CallCount}:{FakeBuildMaterialsTable.Snapshot()}";
        var cases = new (string Name, Action Call)[]
        {
            ("Add", () => Assert.False(BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(5001)))),
            ("Add bad args", () => Assert.False(BuildMaterials.Add((BuildShapeKind)99, ItemId.None))),
            ("Remove", () => Assert.False(BuildMaterials.Remove(BuildShapeKind.Wall, new ItemId(2001)))),
            ("Remove bad args", () => Assert.False(BuildMaterials.Remove((BuildShapeKind)99, ItemId.None))),
            ("Clear", () => Assert.False(BuildMaterials.Clear(BuildShapeKind.Wall))),
            ("Clear bad args", () => Assert.False(BuildMaterials.Clear((BuildShapeKind)99))),
            ("Get", () => Assert.Empty(BuildMaterials.Get(BuildShapeKind.Wall))),
            ("Get bad args", () => Assert.Empty(BuildMaterials.Get((BuildShapeKind)99))),
            ("GetAll", () => Assert.Empty(BuildMaterials.GetAll(BuildShapeKind.Wall))),
            ("GetAll bad args", () => Assert.Empty(BuildMaterials.GetAll((BuildShapeKind)99))),
        };
        var failures = new List<string>();
        ulong owner = 7100;
        foreach (var (name, call) in cases)
        {
            var gone = NewMod("late-bm-" + owner, owner++);
            try { LateCalls.LateCall(gone, call, State); }
            catch (LateCallException e) { failures.Add(name + ": " + e.Message); }
        }
        Assert.True(failures.Count == 0, string.Join("\n", failures));

        // Even with the capability off, a late call does nothing instead of throwing KilnUnavailableException.
        _backend.Features.Remove(BuildMaterials.Capability);
        var offGone = NewMod("late-bm-off", owner++);
        LateCalls.LateCall(offGone, () => Assert.False(BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(5002))), State);
        _backend.Features.Add(BuildMaterials.Capability);

        Assert.True(_backend.Logged("BuildMaterials.Add was called after the mod unloaded, so it did nothing"));
        Assert.True(_backend.Logged("BuildMaterials.Remove was called after the mod unloaded, so it did nothing"));
        Assert.True(_backend.Logged("BuildMaterials.Clear was called after the mod unloaded, so it did nothing"));
        Assert.True(_backend.Logged("BuildMaterials.Get was called after the mod unloaded, so it did nothing"));
        Assert.True(_backend.Logged("BuildMaterials.GetAll was called after the mod unloaded, so it did nothing"));

        // The live mod's material is still there.
        Assert.Equal([new ItemId(2001)], BuildMaterials.GetAll(BuildShapeKind.Wall));
    }

    [Fact]
    public void Calls_during_OnUnload_still_act_and_calls_after_OnBoot_do_nothing()
    {
        var unloading = NewMod("unloading-bm", 7201);
        ModContext.CurrentMod = unloading;
        Assert.True(BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(3101)));
        unloading.BeginUnload();
        Assert.Equal([new ItemId(3101)], BuildMaterials.Get(BuildShapeKind.Wall));
        Assert.True(BuildMaterials.Remove(BuildShapeKind.Wall, new ItemId(3101)));
        Assert.True(BuildMaterials.Add(BuildShapeKind.Roof, new ItemId(3102)));
        Assert.True(BuildMaterials.Clear(BuildShapeKind.Roof));

        var boot = NewMod("boot-bm", 7202);
        boot.EndBoot();
        var callsBefore = FakeBuildMaterialsTable.CallCount;
        ModContext.CurrentMod = boot;
        Assert.False(BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(3201)));
        Assert.False(BuildMaterials.Remove(BuildShapeKind.Wall, new ItemId(3201)));
        Assert.False(BuildMaterials.Clear(BuildShapeKind.Wall));
        Assert.Empty(BuildMaterials.Get(BuildShapeKind.Wall));
        Assert.Empty(BuildMaterials.GetAll(BuildShapeKind.Wall));
        Assert.Equal(callsBefore, FakeBuildMaterialsTable.CallCount);
        Assert.True(_backend.Logged("boot-bm: BuildMaterials.Add was called after its OnBoot returned, so it did nothing"));
    }

    internal static class ModCode
    {
        public static void CallAllLate()
        {
            if (BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(5001))) throw new InvalidOperationException("late Add succeeded");
            if (BuildMaterials.Remove(BuildShapeKind.Wall, new ItemId(5001))) throw new InvalidOperationException("late Remove succeeded");
            if (BuildMaterials.Clear(BuildShapeKind.Wall)) throw new InvalidOperationException("late Clear succeeded");
            if (BuildMaterials.Get(BuildShapeKind.Wall).Count != 0) throw new InvalidOperationException("late Get returned items");
            if (BuildMaterials.GetAll(BuildShapeKind.Wall).Count != 0) throw new InvalidOperationException("late GetAll returned items");
        }

        public static void LiveOwnThread()
        {
            if (!BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(6001))) throw new InvalidOperationException("live Add failed");
            var own = BuildMaterials.Get(BuildShapeKind.Wall);
            if (own.Count != 1 || own[0].Value != 6001) throw new InvalidOperationException("live Get mismatch");
            var all = BuildMaterials.GetAll(BuildShapeKind.Wall);
            if (!all.Contains(new ItemId(6001))) throw new InvalidOperationException("live GetAll missing item");
            if (!BuildMaterials.Remove(BuildShapeKind.Wall, new ItemId(6001))) throw new InvalidOperationException("live Remove failed");
            if (!BuildMaterials.Add(BuildShapeKind.Roof, new ItemId(6002))) throw new InvalidOperationException("live Add roof failed");
            if (!BuildMaterials.Clear(BuildShapeKind.Roof)) throw new InvalidOperationException("live Clear roof failed");
        }
    }

    [Fact]
    public void A_late_call_keeps_nothing_of_the_mod()
    {
        ModContext.CurrentMod = _modB;
        Assert.True(BuildMaterials.Add(BuildShapeKind.Wall, new ItemId(2002)));
        ModContext.CurrentMod = null;
        var callsBefore = FakeBuildMaterialsTable.CallCount;
        var left = LateCalls.FromModCode(() => NewMod("late-bm-collect", 7301), typeof(ModCode), nameof(ModCode.CallAllLate));
        Assert.Equal(callsBefore, FakeBuildMaterialsTable.CallCount);
        Assert.True(LateCalls.Collected(left), "a late call left a reference to the unloaded mod");
    }

    [Fact]
    public void A_live_mods_own_thread_uses_its_own_list_and_does_not_leak()
    {
        ModContext.CurrentMod = null;
        _backend.TickThread = false;
        var left = RunLiveOwnThread("own-thread-bm", 7401);
        Assert.True(LateCalls.Collected(left), "a live mod's own-thread call kept a reference after unload");
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static WeakReference[] RunLiveOwnThread(string id, ulong owner)
    {
        var mod = NewMod(id, owner);
        var context = new AssemblyLoadContext(id, isCollectible: true);
        try
        {
            var copy = context.LoadFromAssemblyPath(typeof(ModCode).Assembly.Location);
            ModContext.Remember(copy, mod);
            var call = copy.GetType(typeof(ModCode).FullName!, throwOnError: true)!.GetMethod(nameof(ModCode.LiveOwnThread))!;
            Exception? error = null;
            var thread = new Thread(() =>
            {
                try { call.Invoke(null, null); }
                catch (Exception e) { error = e; }
            }) { IsBackground = true };
            thread.Start();
            Assert.True(thread.Join(TimeSpan.FromSeconds(30)));
            Assert.Null(error);
            mod.Retire();
        }
        finally { context.Unload(); }
        return [new WeakReference(context), new WeakReference(mod)];
    }

    private static class FakeBuildMaterialsTable
    {
        private static readonly List<(ulong Owner, uint Item)>[] Shapes = [[], [], []];
        private static nint _alloc;
        public static int CallCount;
        public static int? NextAddResult;
        public static (ulong Owner, uint Shape, uint Item)? GrowOnNextFill;

        public static void Reset()
        {
            foreach (var s in Shapes) s.Clear();
            CallCount = 0;
            NextAddResult = null;
            GrowOnNextFill = null;
        }

        public static string Snapshot() => string.Join("|", Shapes.Select(s => string.Join(",", s.Select(e => $"{e.Owner}:{e.Item}"))));

        public static nint Create(uint size)
        {
            if (_alloc != 0) NativeMemory.Free((void*)_alloc);
            var t = (BuildMaterialsNative.Table*)NativeMemory.AllocZeroed((nuint)sizeof(BuildMaterialsNative.Table));
            t->Header = new ServiceHeader { Size = size, Version = BuildMaterialsNative.Version };
            t->Add = &Add;
            t->Remove = &Remove;
            t->Get = &Get;
            _alloc = (nint)t;
            return _alloc;
        }

        [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
        private static int Add(ulong owner, uint shape, uint item)
        {
            Interlocked.Increment(ref CallCount);
            if (NextAddResult is { } rc) return rc;
            if (owner == 0 || item == 0 || shape >= BuildMaterialsNative.ShapeCount) return BuildMaterialsNative.InvalidArgument;
            var list = Shapes[shape];
            if (list.Any(e => e.Owner == owner && e.Item == item)) return BuildMaterialsNative.Ok;
            list.Add((owner, item));
            return BuildMaterialsNative.Ok;
        }

        [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
        private static int Remove(ulong owner, uint shape, uint item)
        {
            Interlocked.Increment(ref CallCount);
            if (owner == 0 || shape >= BuildMaterialsNative.ShapeCount) return BuildMaterialsNative.InvalidArgument;
            var list = Shapes[shape];
            var removed = list.RemoveAll(e => e.Owner == owner && (item == 0 || e.Item == item));
            return removed > 0 ? BuildMaterialsNative.Ok : BuildMaterialsNative.NotFound;
        }

        [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
        private static int Get(ulong owner, uint shape, uint* outItems, uint capacity, uint* outCount)
        {
            Interlocked.Increment(ref CallCount);
            if (outCount != null) *outCount = 0;
            if (outCount == null || shape >= BuildMaterialsNative.ShapeCount || (capacity > 0 && outItems == null))
                return BuildMaterialsNative.InvalidArgument;
            if (capacity > 0 && GrowOnNextFill is { } grow)
            {
                GrowOnNextFill = null;
                Shapes[grow.Shape].Add((grow.Owner, grow.Item));
            }
            var list = Shapes[shape];
            List<uint> items;
            if (owner != 0)
            {
                items = list.Where(e => e.Owner == owner).Select(e => e.Item).ToList();
            }
            else
            {
                items = [];
                var seen = new HashSet<uint>();
                foreach (var e in list)
                    if (seen.Add(e.Item)) items.Add(e.Item);
            }
            *outCount = (uint)items.Count;
            var n = Math.Min((int)capacity, items.Count);
            for (var i = 0; i < n; i++) outItems[i] = items[i];
            return items.Count > capacity ? BuildMaterialsNative.BufferTooSmall : BuildMaterialsNative.Ok;
        }
    }
}
