// SPDX-License-Identifier: MIT
// Kiln.Limits.GetRoom against a fake kiln.limits v1 native table and without one.
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using Xunit;

namespace Kiln.Api.Tests;

public sealed unsafe class LimitsTests : KilnTest
{
    private static Func<string, uint, KilnCapacityInfo>? _handler;
    private static Func<string, uint, int>? _rcOverride;

    public LimitsTests()
    {
        Capabilities.Reset();
        _handler = null;
        _rcOverride = null;
    }

    public override void Dispose()
    {
        _handler = null;
        _rcOverride = null;
        Capabilities.Reset();
        base.Dispose();
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int FakeGetRoom(NativeStr name, uint worldKind, KilnCapacityInfo* outInfo)
    {
        if (outInfo == null || outInfo->Size < (uint)sizeof(KilnCapacityInfo) || name.Ptr == null || name.Len == 0)
            return 1;
        var key = Encoding.UTF8.GetString(name.Ptr, checked((int)name.Len));
        if (_rcOverride is not null)
        {
            var forced = _rcOverride(key, worldKind);
            if (forced != 0) return forced;
        }
        if (_handler is null) return 3;
        *outInfo = _handler(key, worldKind);
        return 0;
    }

    private sealed class FakeLimitsService : IDisposable
    {
        private readonly Limits.LimitsTable* _table;
        private readonly FakeServiceRegistration _reg;

        public FakeLimitsService(FakeBackend backend, uint version = 1, uint? sizeOverride = null)
        {
            _table = (Limits.LimitsTable*)NativeMemory.AllocZeroed((nuint)sizeof(Limits.LimitsTable));
            _table->Header = new ServiceHeader { Size = sizeOverride ?? (uint)sizeof(Limits.LimitsTable), Version = version };
            _table->GetRoom = &FakeGetRoom;
            _reg = new FakeServiceRegistration(backend.Tables, Limits.ServiceName, (nint)_table);
        }

        public void Dispose()
        {
            _reg.Dispose();
            NativeMemory.Free(_table);
        }
    }

    [Fact]
    public void Native_table_matches_c_header_layout()
    {
        Assert.Equal(16, sizeof(Limits.LimitsTable));
        Assert.Equal(8, (int)Marshal.OffsetOf<Limits.LimitsTable>(nameof(Limits.LimitsTable.GetRoom)));
    }

    [Fact]
    public void Process_and_world_limits_return_exact_room_and_scope()
    {
        using var _ = new FakeLimitsService(Backend);
        _handler = (key, wk) =>
        {
            var info = KilnCapacityInfo.New();
            if (key == "body.gradients" && wk == KilnCapacityInfo.NoWorldKind)
            {
                info.Capacity = 64;
                info.GameUsed = 23;
                info.KilnUsed = 10;
                info.Reserved = 0;
                info.Flags = KilnCapacityInfo.FlagReady | KilnCapacityInfo.FlagProcess | KilnCapacityInfo.FlagExpanded;
                info.Readiness = (uint)CapacityReadiness.Ready;
                info.WorldKind = KilnCapacityInfo.NoWorldKind;
                info.Generation = 0;
                info.Revision = 4;
                return info;
            }
            if (key == "world.programs" && wk == (uint)CapacityWorldKind.Server)
            {
                info.Capacity = 896;
                info.GameUsed = 817;
                info.KilnUsed = 13;
                info.Reserved = 8;
                info.Flags = KilnCapacityInfo.FlagReady | KilnCapacityInfo.FlagWorld;
                info.Readiness = (uint)CapacityReadiness.Ready;
                info.WorldKind = (uint)CapacityWorldKind.Server;
                info.Generation = 2;
                info.Revision = 9;
                return info;
            }
            info.Flags = KilnCapacityInfo.FlagProcess;
            info.Readiness = (uint)CapacityReadiness.NotFound;
            info.WorldKind = KilnCapacityInfo.NoWorldKind;
            return info;
        };

        var grad = Limits.GetRoom("body.gradients");
        Assert.True(grad.Ok);
        Assert.Null(grad.Reason);
        Assert.Equal(31u, grad.Budget.Available);
        Assert.Equal(CapacityScope.Process, grad.Budget.Scope);
        Assert.True(grad.Budget.Expanded);
        Assert.Equal(4ul, grad.Budget.Revision);

        var progs = Limits.GetRoom("world.programs", CapacityWorldKind.Server);
        Assert.True(progs.Ok);
        Assert.Equal(58u, progs.Budget.Available);
        Assert.Equal(CapacityScope.World, progs.Budget.Scope);
        Assert.Equal(new CapacityWorldToken(CapacityWorldKind.Server, 2), progs.Budget.World);

        var missing = Limits.GetRoom("no.such.limit");
        Assert.False(missing.Ok);
        Assert.Equal("NotFound", missing.Reason);
        Assert.Equal(CapacityReadiness.NotFound, missing.Budget.Readiness);
        Assert.Null(missing.Budget.Available);
    }

    [Theory]
    [InlineData(CapacityReadiness.NotReady, "NotReady")]
    [InlineData(CapacityReadiness.NoWorld, "NoWorld")]
    [InlineData(CapacityReadiness.WorldEnded, "WorldEnded")]
    [InlineData(CapacityReadiness.UnknownExternalUsage, "UnknownExternalUsage")]
    [InlineData(CapacityReadiness.AccountingMismatch, "AccountingMismatch")]
    public void Non_ready_states_return_zero_counts_and_null_available(CapacityReadiness readiness, string reason)
    {
        using var _ = new FakeLimitsService(Backend);
        _handler = (_, wk) =>
        {
            var info = KilnCapacityInfo.New();
            info.Readiness = (uint)readiness;
            info.Flags = (wk == KilnCapacityInfo.NoWorldKind ? KilnCapacityInfo.FlagProcess : KilnCapacityInfo.FlagWorld)
                         | (readiness == CapacityReadiness.UnknownExternalUsage ? KilnCapacityInfo.FlagExternalUnknown : 0u);
            info.WorldKind = wk;
            info.Generation = wk == KilnCapacityInfo.NoWorldKind || readiness == CapacityReadiness.NoWorld ? 0u : 3u;
            return info;
        };

        var world = readiness is CapacityReadiness.NoWorld or CapacityReadiness.WorldEnded ? CapacityWorldKind.Client : (CapacityWorldKind?)null;
        var res = Limits.GetRoom("vfx.mesh.bytes", world);
        Assert.False(res.Ok);
        Assert.Equal(reason, res.Reason);
        Assert.Equal(0u, res.Budget.Capacity);
        Assert.Null(res.Budget.Available);
    }

    [Fact]
    public void Broken_native_reply_becomes_accounting_mismatch_never_positive_room()
    {
        using var _ = new FakeLimitsService(Backend);
        _handler = (_, _) =>
        {
            var info = KilnCapacityInfo.New();
            info.Capacity = 32;
            info.GameUsed = 20;
            info.KilnUsed = 15;
            info.Flags = KilnCapacityInfo.FlagReady | KilnCapacityInfo.FlagProcess;
            info.Readiness = (uint)CapacityReadiness.Ready;
            info.WorldKind = KilnCapacityInfo.NoWorldKind;
            return info;
        };

        var res = Limits.GetRoom("body.gradients");
        Assert.False(res.Ok);
        Assert.Equal("AccountingMismatch", res.Reason);
        Assert.Equal(0u, res.Budget.Capacity);
        Assert.Null(res.Budget.Available);
    }

    [Fact]
    public void Argument_and_scope_errors_throw_argument_exceptions()
    {
        using var _ = new FakeLimitsService(Backend);
        _rcOverride = (key, wk) => key == "body.gradients" && wk != KilnCapacityInfo.NoWorldKind ? 1 : 0;

        Assert.Throws<ArgumentNullException>(() => Limits.GetRoom(null!));
        Assert.Throws<ArgumentException>(() => Limits.GetRoom(""));
        foreach (var bad in new[] { "abc", "A.b", ".a", "a.", "a..b", "a.\0b", "a." + new string('c', 95) })
            Assert.Equal("name", Assert.Throws<ArgumentException>(() => Limits.GetRoom(bad)).ParamName);
        Assert.Throws<ArgumentException>(() => Limits.GetRoom("world.programs", (CapacityWorldKind)1));
        Assert.Throws<ArgumentException>(() => Limits.GetRoom("body.gradients", CapacityWorldKind.Server));
    }

    [Fact]
    public void Missing_or_undersized_service_throws_kiln_unavailable()
    {
        var ex = Assert.Throws<KilnUnavailableException>(() => Limits.GetRoom("body.gradients"));
        Assert.Equal(Limits.ServiceName, ex.Capability);

        Capabilities.Reset();
        using var _ = new FakeLimitsService(Backend, sizeOverride: 8);
        var older = Assert.Throws<KilnUnavailableException>(() => Limits.GetRoom("body.gradients"));
        Assert.Equal(Limits.ServiceName, older.Capability);
    }
}
