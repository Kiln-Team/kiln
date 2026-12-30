// SPDX-License-Identifier: MIT
// Pure state machine for syncing mod item clones into PreGame's standalone ItemRegistry (main menu, before any world
// opens and after returning from a world). Used by newcontent.cpp::on_itemupdate_after; host-tested without Windows.
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>

namespace kc::pregame {

// Tracks world registries registered via RegisterSingleton so PreGame's ItemRegistry is never confused with a server,
// client, or prediction world's registry or the client unknown-item registry, and aborts safely if the player leaves
// the main menu while a sync pass is in progress.
struct Gate {
    static constexpr uint32_t kWorldKinds = 3;
    static constexpr uint32_t kWorldSlots = kWorldKinds + 1;  // 0..2 = server/prediction/client; 3 = unexpected kind

    std::mutex world_mu;
    uintptr_t world_ptrs[kWorldSlots]{};
    std::atomic<uintptr_t> world_iregs[kWorldSlots]{};
    std::atomic<uintptr_t> ireg{0};
    std::atomic<uint64_t> done_version{0};
    std::atomic<uint32_t> synced_map_count{0};
    std::atomic<uint64_t> epoch{1};
    std::atomic<bool> faulted{false};

    void note_world_registry(uint32_t kind, uintptr_t world, uintptr_t reg) noexcept {
        const uint32_t slot = kind < kWorldKinds ? kind : kWorldKinds;
        {
            std::lock_guard lock(world_mu);
            world_ptrs[slot] = world;
            world_iregs[slot].store(reg, std::memory_order_release);
        }
        epoch.fetch_add(1, std::memory_order_acq_rel);
        // If a world reused the exact address that PreGame held, drop PreGame's cache so returning later starts fresh.
        uintptr_t expected = reg;
        if (reg && ireg.compare_exchange_strong(expected, 0, std::memory_order_acq_rel)) {
            done_version.store(0, std::memory_order_release);
            synced_map_count.store(0, std::memory_order_release);
        }
    }

    void clear_pregame() noexcept {
        epoch.fetch_add(1, std::memory_order_acq_rel);
        ireg.store(0, std::memory_order_release);
        done_version.store(0, std::memory_order_release);
        synced_map_count.store(0, std::memory_order_release);
    }

    void on_world_stopping(uint32_t kind, uintptr_t world = 0) noexcept {
        {
            std::lock_guard lock(world_mu);
            if (kind < kWorldKinds && (world == 0 || world_ptrs[kind] == world)) {
                world_ptrs[kind] = 0;
                world_iregs[kind].store(0, std::memory_order_release);
            }
            if (world != 0 && world_ptrs[kWorldKinds] == world) {
                world_ptrs[kWorldKinds] = 0;
                world_iregs[kWorldKinds].store(0, std::memory_order_release);
            }
        }
        clear_pregame();
    }

    bool is_excluded_registry(uintptr_t reg, uintptr_t early_ireg, uintptr_t unknown_reg) const noexcept {
        if (!reg || reg == early_ireg || (unknown_reg && reg == unknown_reg)) return true;
        for (uint32_t k = 0; k < kWorldSlots; ++k)
            if (world_iregs[k].load(std::memory_order_acquire) == reg) return true;
        return false;
    }

    // Hot per-frame decision on ItemRegistryUpdate AFTER. Returns true only when a sync pass is needed and safe.
    // Requires reg_singleton_hooked so every world's ItemRegistry is recorded before its first update.
    bool needs_sync(uintptr_t reg, uint64_t def_version, uint32_t current_map_count, bool has_any_world,
                    bool reg_singleton_hooked, uintptr_t early_ireg, uintptr_t unknown_reg, bool retry = false) const noexcept {
        if (faulted.load(std::memory_order_acquire) || !reg_singleton_hooked || !reg || has_any_world || def_version == 0)
            return false;
        if (is_excluded_registry(reg, early_ireg, unknown_reg)) return false;
        if (retry || ireg.load(std::memory_order_acquire) != reg) return true;
        if (done_version.load(std::memory_order_acquire) != def_version) return true;
        // Catch a freshly recreated PreGame ItemRegistry reused at the same heap address (smaller item count).
        const uint32_t prev_count = synced_map_count.load(std::memory_order_acquire);
        return prev_count != 0 && current_map_count < prev_count;
    }

    uint64_t begin_sync() const noexcept { return epoch.load(std::memory_order_acquire); }

    // Checked before every item write in the sync loop: aborts immediately if a world started or registered a singleton.
    bool still_allowed(uintptr_t reg, uint64_t start_epoch, bool has_any_world, uintptr_t early_ireg,
                       uintptr_t unknown_reg) const noexcept {
        if (faulted.load(std::memory_order_acquire) || has_any_world) return false;
        if (epoch.load(std::memory_order_acquire) != start_epoch) return false;
        return !is_excluded_registry(reg, early_ireg, unknown_reg);
    }

    bool try_mark_synced(uintptr_t reg, uint64_t def_version, uint32_t map_count, uint64_t start_epoch,
                         bool has_any_world, uintptr_t early_ireg, uintptr_t unknown_reg) noexcept {
        if (!still_allowed(reg, start_epoch, has_any_world, early_ireg, unknown_reg)) return false;
        ireg.store(reg, std::memory_order_release);
        done_version.store(def_version, std::memory_order_release);
        synced_map_count.store(map_count, std::memory_order_release);
        // Re-check after publishing in case a world boundary crossed concurrently.
        if (epoch.load(std::memory_order_acquire) != start_epoch || has_any_world) {
            ireg.store(0, std::memory_order_release);
            done_version.store(0, std::memory_order_release);
            synced_map_count.store(0, std::memory_order_release);
            return false;
        }
        return true;
    }

    void mark_faulted() noexcept {
        faulted.store(true, std::memory_order_release);
        clear_pregame();
    }

    void reset() noexcept {
        {
            std::lock_guard lock(world_mu);
            for (uint32_t k = 0; k < kWorldSlots; ++k) {
                world_ptrs[k] = 0;
                world_iregs[k].store(0, std::memory_order_release);
            }
        }
        faulted.store(false, std::memory_order_release);
        clear_pregame();
    }
};

}  // namespace kc::pregame
