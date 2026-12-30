// SPDX-License-Identifier: MIT
// Host + concurrency tests for PreGame's standalone ItemRegistry sync gate (pregame_registry.h).
#include <atomic>
#include <cassert>
#include <cstdio>
#include <thread>

#include "../pregame_registry.h"

int main() {
    kc::pregame::Gate g;

    constexpr uintptr_t kPreGame = 0x100000;
    constexpr uintptr_t kServer = 0x200000;
    constexpr uintptr_t kClient = 0x300000;
    constexpr uintptr_t kPred = 0x350000;
    constexpr uintptr_t kOther = 0x380000;
    constexpr uintptr_t kEarly = 0x400000;
    constexpr uintptr_t kUnknown = 0x500000;
    constexpr uintptr_t kWorldS = 0xA00000;
    constexpr uintptr_t kWorldC = 0xB00000;
    constexpr uintptr_t kWorldP = 0xC00000;
    constexpr uintptr_t kWorldO = 0xD00000;
    constexpr uintptr_t kWorldS2 = 0xA10000;

    // 1. No definitions yet (version 0) or RegisterSingleton unhooked: never syncs.
    assert(!g.needs_sync(kPreGame, 0, 500, false, true, 0, 0));
    assert(!g.needs_sync(kPreGame, 1, 500, false, false /* reg_singleton unhooked */, 0, 0));

    // 2. First PreGame frame with definitions ready: needs sync.
    assert(g.needs_sync(kPreGame, 1, 500, false, true, 0, 0));
    uint64_t ep = g.begin_sync();
    assert(g.still_allowed(kPreGame, ep, false, 0, 0));
    assert(g.try_mark_synced(kPreGame, 1, 512, ep, false, 0, 0));
    // Steady state on subsequent PreGame frames: zero work.
    assert(!g.needs_sync(kPreGame, 1, 512, false, true, 0, 0));

    assert(g.needs_sync(kPreGame, 1, 512, false, true, 0, 0, true));  // a missing model just became available
    assert(!g.needs_sync(kPreGame, 1, 512, true, true, 0, 0, true));  // the world still takes precedence

    // 3. New mod items defined (BlocksStartup tick 3 bumps version): re-syncs immediately.
    assert(g.needs_sync(kPreGame, 2, 512, false, true, 0, 0));
    ep = g.begin_sync();
    assert(g.try_mark_synced(kPreGame, 2, 620, ep, false, 0, 0));
    assert(!g.needs_sync(kPreGame, 2, 620, false, true, 0, 0));

    // 4. World registries (server/client/prediction/unexpected kind), early registry, and unknown-item registry are never treated as PreGame.
    g.note_world_registry(0 /* SERVER */, kWorldS, kServer);
    g.note_world_registry(1 /* PREDICTION */, kWorldC, kClient);
    g.note_world_registry(2 /* CLIENT */, kWorldP, kPred);
    g.note_world_registry(99 /* unexpected kind */, kWorldO, kOther);
    assert(!g.needs_sync(kServer, 2, 500, false, true, kEarly, kUnknown));
    assert(!g.needs_sync(kClient, 2, 500, false, true, kEarly, kUnknown));
    assert(!g.needs_sync(kPred, 2, 500, false, true, kEarly, kUnknown));
    assert(!g.needs_sync(kOther, 2, 500, false, true, kEarly, kUnknown));
    assert(!g.needs_sync(kEarly, 2, 500, false, true, kEarly, kUnknown));
    assert(!g.needs_sync(kUnknown, 2, 500, false, true, kEarly, kUnknown));
    // Any live world (even server-only during hosted startup) blocks PreGame sync.
    assert(!g.needs_sync(kPreGame, 2, 500, true /* has_any_world */, true, kEarly, kUnknown));

    // 5. Leaving the menu mid-sync: epoch bump immediately aborts the in-flight loop and refuses mark_synced.
    g.on_world_stopping(2, kWorldP);
    g.on_world_stopping(1, kWorldC);
    g.on_world_stopping(0, kWorldS);
    g.on_world_stopping(0, kWorldO);  // clears unexpected-kind entry by matching world pointer
    assert(g.needs_sync(kPred, 2, 500, false, true, 0, 0));  // prediction stop released its address
    assert(g.needs_sync(kPreGame, 2, 500, false, true, 0, 0));
    ep = g.begin_sync();
    assert(g.still_allowed(kPreGame, ep, false, 0, 0));
    // World starts while sync is mid-loop:
    g.note_world_registry(0, kWorldS, kServer);
    assert(!g.still_allowed(kPreGame, ep, false, 0, 0));
    assert(!g.try_mark_synced(kPreGame, 2, 620, ep, false, 0, 0));
    // Out-of-order stop for an older world pointer never clears a newer world's exclusion.
    g.note_world_registry(0, kWorldS2, kServer);
    g.on_world_stopping(0, kWorldS);
    assert(!g.needs_sync(kServer, 2, 500, false, true, 0, 0));
    // Also check clear_pregame() abort:
    g.on_world_stopping(0, kWorldS2);
    ep = g.begin_sync();
    g.clear_pregame();
    assert(!g.still_allowed(kPreGame, ep, false, 0, 0));
    assert(!g.try_mark_synced(kPreGame, 2, 620, ep, false, 0, 0));

    // 6. Entering a hosted world clears PreGame state without clearing world_iregs (server stays excluded).
    g.note_world_registry(0, kWorldS, kServer);
    g.clear_pregame();
    assert(!g.needs_sync(kServer, 2, 500, false, true, kEarly, 0));
    assert(!g.needs_sync(kPreGame, 2, 500, true, true, kEarly, 0));

    // 7. Leaving the world and returning to Main Menu: even if PreGame allocates at the SAME address, it re-syncs.
    g.on_world_stopping(0, kWorldS);
    assert(g.needs_sync(kPreGame, 2, 500, false, true, 0, 0));
    ep = g.begin_sync();
    assert(g.try_mark_synced(kPreGame, 2, 620, ep, false, 0, 0));
    assert(!g.needs_sync(kPreGame, 2, 620, false, true, 0, 0));

    // 8. Recreated PreGame registry at the same heap address (vanilla count drops below synced count): detects & re-syncs.
    assert(g.needs_sync(kPreGame, 2, 500, false, true, 0, 0));
    ep = g.begin_sync();
    assert(g.try_mark_synced(kPreGame, 2, 620, ep, false, 0, 0));

    // 9. World reuses PreGame's old address -> PreGame cache cleared; after world stops, PreGame at that address re-syncs.
    g.note_world_registry(1, kWorldC, kPreGame);
    assert(!g.needs_sync(kPreGame, 2, 500, false, true, 0, 0));
    g.on_world_stopping(1, kWorldC);
    assert(g.needs_sync(kPreGame, 2, 500, false, true, 0, 0));

    // 10. Concurrent menu-leave stress (TSan): world transitions never race with PreGame sync checks.
    g.reset();
    std::atomic<bool> stop{false};
    std::atomic<bool> world_live{false};
    std::thread world_thread([&] {
        for (int i = 0; i < 2000; ++i) {
            g.note_world_registry(0, kWorldS, kServer);
            g.note_world_registry(1, kWorldC, kClient);
            world_live.store(true, std::memory_order_release);
            g.clear_pregame();
            world_live.store(false, std::memory_order_release);
            g.on_world_stopping(1, kWorldC);
            g.on_world_stopping(0, kWorldS);
        }
        stop.store(true, std::memory_order_release);
    });
    while (!stop.load(std::memory_order_acquire)) {
        const bool live = world_live.load(std::memory_order_acquire);
        // Never allowed on a world registry.
        if (live) assert(!g.needs_sync(kPreGame, 1, 500, true, true, 0, 0));
        if (g.needs_sync(kPreGame, 1, 500, live, true, 0, 0)) {
            const uint64_t se = g.begin_sync();
            bool aborted = false;
            for (int item = 0; item < 16; ++item) {
                if (!g.still_allowed(kPreGame, se, world_live.load(std::memory_order_acquire), 0, 0)) {
                    aborted = true;
                    break;
                }
            }
            if (!aborted) (void)g.try_mark_synced(kPreGame, 1, 516, se, world_live.load(std::memory_order_acquire), 0, 0);
        }
    }
    world_thread.join();

    // 11. Fault disables only PreGame sync cleanly.
    g.mark_faulted();
    assert(!g.needs_sync(kPreGame, 3, 500, false, true, 0, 0));

    std::puts("pregame_registry_test: OK");
    return 0;
}
