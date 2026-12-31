// SPDX-License-Identifier: MIT
// A mod's own thread, timer or task can call Kiln after its unload. What Kiln keeps per mod is dropped by a cleanup that
// runs once, at the unload: one subscribed later never ran, so the entry of the mod that was gone stayed for good.
using Xunit;

namespace Kiln.Api.Tests;

public sealed class LateRetirementTests : IDisposable
{
    private readonly ModContext? _previous = HostAccess.Current;

    public void Dispose() => HostAccess.Current = _previous;

    private static ulong _owners = 9400;

    private static ModContext NewMod(string id) =>
        HostAccess.CreateContext(new ModInfo(id, id, "1.0", "."), Interlocked.Increment(ref _owners), ".");

    [Fact]
    public void A_shared_watch_refuses_after_retirement_even_before_its_cleanup_has_run()
    {
        var mod = NewMod("shared-watch");
        HashSet<ModContext> watched = [];
        var admitted = true;
        Assert.True(mod.TryOnRetiring(() => admitted = mod.TryWatchRetirement(watched, Remove)));
        Assert.True(mod.TryWatchRetirement(watched, Remove));
        Assert.True(mod.TryWatchRetirement(watched, Remove));
        Assert.Equal(2, mod.RetiringHandlers);
        mod.Retire();
        Assert.False(admitted);
        Assert.Empty(watched);
        Assert.False(mod.TryWatchRetirement(watched, Remove));
        Assert.Empty(watched);
        Assert.Equal(0, mod.RetiringHandlers);
        void Remove(ModContext m) => watched.Remove(m);
    }

    [Fact]
    public void A_retired_mod_cannot_subscribe_to_language_changes_or_leave_a_cleanup()
    {
        var gone = NewMod("late-language");
        gone.Retire();
        HostAccess.Current = gone;
        KilnLanguage.Changed += static () => Assert.Fail("retired handler");
        Assert.Equal(0, gone.RetiringHandlers);
    }
}
