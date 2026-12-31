// SPDX-License-Identifier: MIT
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Xunit;

namespace Kiln.PlayerTests;

/// <summary>What a player reads whose skill tree gave levels back at a join (kiln.internal.skills).</summary>
public sealed unsafe class LoginNoticeTests : IDisposable
{
    private sealed class FakeBackend : IKilnBackend
    {
        public Dictionary<string, nint> Tables { get; } = new(StringComparer.Ordinal);
        public string Version => "test";
        public bool IsTickThread => true;
        public bool OnServerWorldThread => true;
        public bool HasFeature(string name) => false;
        public void Log(ulong owner, LogLevel level, string text) { }
        public nint Service(string name, uint minVersion) => Tables.TryGetValue(name, out var p) ? p : 0;
    }

    private readonly IKilnBackend _savedBackend = Backend.Current;
    private readonly FakeBackend _backend = new();
    private static uint _left, _next;

    public LoginNoticeTests() => Backend.Current = _backend;

    public void Dispose() => Backend.Current = _savedBackend;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static uint TakeTrims(LoginNotice.Trim* o, uint cap)
    {
        uint n = 0;
        for (; n < cap && _left > 0; ++n, --_left) o[n] = new LoginNotice.Trim { Entity = ++_next, Levels = _next * 2 };
        return n;
    }

    [Fact]
    public void Every_player_whose_tree_gave_levels_back_is_taken_once()
    {
        Assert.Empty(LoginNotice.Take());  // no such table
        var table = new LoginNotice.Api
        {
            Header = new ServiceHeader { Version = 1, Size = (uint)sizeof(LoginNotice.Api) },
            LayoutSize = (uint)sizeof(LoginNotice.Api),
            TakeTrims = &TakeTrims,
        };
        Assert.Equal(24, sizeof(LoginNotice.Api));
        _backend.Tables[LoginNotice.Service] = (nint)(&table);
        _next = 0;
        _left = 20;
        Assert.Equal(Enumerable.Range(1, 20).Select(i => (new EntityId((uint)i), i * 2)), LoginNotice.Take());
        Assert.Empty(LoginNotice.Take());
        _left = 16;  // a full buffer and nothing after it
        Assert.Equal(16, LoginNotice.Take().Count);
        _backend.Tables.Clear();
    }

    [Fact]
    public void The_player_reads_how_many_levels()
    {
        KilnText.ResetForTests();
        Assert.Equal("Your skills now cost more than your skill points, so 1 skill level was given back. The rest stays as it is.",
            LoginNotice.Words(1));
        Assert.Equal("Your skills now cost more than your skill points, so 12 skill levels were given back. The rest stays as it is.",
            LoginNotice.Words(12));
    }
}
