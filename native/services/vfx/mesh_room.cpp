// SPDX-License-Identifier: MIT
// gate: binder vfx (paired GPU buffer and MeshStore byte sizing for VFX mesh geometry; writes via kiln::limits_util::PatchGroup)
// gate: raw-function the two VFX mesh byte sites in VfxCreateSystem (instruction immediates, not functions to call)
#include "mesh_room.h"

#include <algorithm>
#include <limits>
#include <map>
#include <set>

namespace kvx::mesh_room {
namespace {

using namespace kiln::limits_util;

bool resolve_sites(Code& code, uint32_t target_bytes, std::array<PatchSite, 2>* out, const char** missing) {
    uintptr_t gpu_site = 0, store_site = 0;
    if (!code.symbol("vfx/MeshGpuBytesSite", &gpu_site) || !gpu_site) {
        if (missing) *missing = "vfx/MeshGpuBytesSite";
        return false;
    }
    if (!code.symbol("vfx/MeshStoreBytesSite", &store_site) || !store_site) {
        if (missing) *missing = "vfx/MeshStoreBytesSite";
        return false;
    }
    // The live operands alone do not identify a constructor. Check the two
    // instruction prefixes and the independent block count before either write.
    const auto matches = [&](uintptr_t at, std::initializer_list<uint8_t> expected) {
        uint8_t bytes[8]{};
        return expected.size() <= sizeof bytes && code.read_bytes(at, bytes, expected.size()) &&
               std::equal(expected.begin(), expected.end(), bytes);
    };
    // kiln-game-value: kept: constructor encodings checked on every client in mesh_room_sigdb_test.py
    if (!matches(gpu_site, {0x48, 0xc7, 0x44, 0x24, 0x78}) ||
        !matches(store_site, {0xc7, 0x44, 0x24, 0x7c}) ||
        !matches(store_site + 15, {0xc7, 0x45, 0x80, 0x00, 0x04, 0x00, 0x00})) {
        if (missing) *missing = "mesh constructor instructions";
        return false;
    }
    (*out)[0] = PatchSite::u32("mesh gpu bytes", gpu_site + kGpuBytesImmOffset, kStockMeshBytes, target_bytes);
    (*out)[1] = PatchSite::u32("mesh store bytes", store_site + kStoreBytesImmOffset, kStockMeshBytes, target_bytes);
    return true;
}

}  // namespace

uint64_t device_max_bytes(uint64_t vram_bytes) noexcept {
    if (vram_bytes == 0) return kMaxMeshBytes;
    const uint64_t share = checked_align_down(vram_bytes / 4, kMeshQuantumBytes);
    if (share < kStockMeshBytes) return kStockMeshBytes;
    return std::min<uint64_t>(share, kMaxMeshBytes);
}

bool offsets_fit(uint64_t capacity_bytes, uint64_t offset, uint64_t size, uint32_t vertex_count) noexcept {
    if (capacity_bytes < kStockMeshBytes || capacity_bytes > kMaxMeshBytes) return false;
    if (size > capacity_bytes || offset > capacity_bytes - size) return false;
    uint64_t end = 0;
    if (!checked_add(offset, size, &end) || end > capacity_bytes || end > UINT32_MAX) return false;
    if (vertex_count > 0) {
        if ((offset % kMeshVertexStride) != 0) return false;
        const uint64_t v_off = offset / kMeshVertexStride;
        if (v_off > UINT32_MAX) return false;
        uint64_t v_bytes = 0, idx_byte_off = 0;
        if (!checked_mul(uint64_t{vertex_count}, kMeshVertexStride, &v_bytes)) return false;
        if (v_bytes > size) return false;
        if (!checked_add(offset, v_bytes, &idx_byte_off)) return false;
        if ((idx_byte_off % 2u) != 0 || (idx_byte_off / 2u) > UINT32_MAX) return false;
    }
    return true;
}

PlanResult compute_plan(const PlanInput& in) noexcept {
    PlanResult r{};
    if (in.stock_bytes != kStockMeshBytes) {
        r.status = PlanStatus::InvalidStock;
        return r;
    }
    uint64_t eff_max = device_max_bytes(in.device_vram_bytes);
    if (in.max_override_bytes > 0) {
        const uint64_t aligned = checked_align_down(in.max_override_bytes, kMeshQuantumBytes);
        eff_max = std::min<uint64_t>(eff_max, aligned);
    }
    eff_max = std::min<uint64_t>(eff_max, kMaxMeshBytes);
    r.eff_max = eff_max;

    if (!in.archive_known) {
        if (in.mod_added_bytes == 0) {
            r.status = PlanStatus::Stock;
            r.capacity = kStockMeshBytes;
            return r;
        }
        r.status = PlanStatus::UnknownArchive;
        r.capacity = kStockMeshBytes;
        return r;
    }

    uint64_t occupancy = 0;
    if (!checked_add(in.game_bytes, in.mod_added_bytes, &occupancy) ||
        !checked_add(occupancy, in.reserve_bytes, &r.demand)) {
        r.status = PlanStatus::Overflow;
        r.capacity = kStockMeshBytes;
        return r;
    }

    // Clean or mods that fit stock: never patch or hook.
    if (r.demand <= kStockMeshBytes) {
        r.status = PlanStatus::Stock;
        r.capacity = kStockMeshBytes;
        r.expanded = false;
        return r;
    }

    if (in.foreign) {
        r.status = PlanStatus::Foreign;
        r.capacity = kStockMeshBytes;
        return r;
    }
    if (!in.qualified) {
        r.status = PlanStatus::Unqualified;
        r.capacity = kStockMeshBytes;
        return r;
    }
    if (eff_max < kStockMeshBytes || r.demand > eff_max) {
        r.status = PlanStatus::ExceedsMax;
        r.capacity = kStockMeshBytes;
        return r;
    }

    SizePolicy pol{};
    pol.stock = kStockMeshBytes;
    pol.floor = kStockMeshBytes;
    pol.max_representable = eff_max;
    pol.quantum = kMeshQuantumBytes;
    pol.added_bytes = in.mod_added_bytes;
    pol.changed = true;
    pol.byte_heap_margin = true;

    const SizeResult sr = compute_size(occupancy, in.reserve_bytes, pol);
    if (sr.status == SizeStatus::Overflow) {
        r.status = PlanStatus::Overflow;
        r.capacity = kStockMeshBytes;
        return r;
    }
    if (sr.status != SizeStatus::Ok || sr.capacity > kMaxMeshBytes) {
        r.status = PlanStatus::ExceedsMax;
        r.capacity = kStockMeshBytes;
        return r;
    }
    uint32_t target = 0;
    if (!checked_narrow(sr.capacity, &target) || target > kMaxMeshBytes || (target % kMeshQuantumBytes) != 0) {
        r.status = PlanStatus::ExceedsMax;
        r.capacity = kStockMeshBytes;
        return r;
    }
    r.status = sr.expanded ? PlanStatus::Expand : PlanStatus::Stock;
    r.capacity = target;
    r.expanded = sr.expanded;
    r.trimmed_headroom = sr.trimmed_headroom;
    return r;
}

PatchOutcome apply_pair(Code& code, uint32_t target_bytes, bool already_started, PairHandles& handles) {
    if (already_started) return {PatchStatus::Late, "resources already started"};
    if (target_bytes <= kStockMeshBytes || target_bytes > kMaxMeshBytes || (target_bytes % kMeshQuantumBytes) != 0) {
        return {PatchStatus::InvalidTarget, "target mesh bytes"};
    }
    int64_t gpu_stock = 0, store_stock = 0, blocks = 0;
    if (!code.constant("vfx/mesh.gpu_bytes", &gpu_stock) || gpu_stock != static_cast<int64_t>(kStockMeshBytes)) {
        return {PatchStatus::Differs, "vfx/mesh.gpu_bytes"};
    }
    if (!code.constant("vfx/mesh.store_bytes", &store_stock) || store_stock != static_cast<int64_t>(kStockMeshBytes)) {
        return {PatchStatus::Differs, "vfx/mesh.store_bytes"};
    }
    if (!code.constant("vfx/mesh.blocks", &blocks) || blocks != static_cast<int64_t>(kStockMeshBlocks)) {
        return {PatchStatus::Differs, "vfx/mesh.blocks"};
    }
    std::array<PatchSite, 2> sites{};
    const char* missing = nullptr;
    if (!resolve_sites(code, target_bytes, &sites, &missing)) {
        return {PatchStatus::Differs, missing};
    }
    const PatchResult pr = PatchGroup::apply(code, sites.data(), sites.size(), handles.data(), already_started);
    switch (pr.status) {
        case kiln::limits_util::PatchStatus::Installed: return {PatchStatus::Installed, nullptr};
        case kiln::limits_util::PatchStatus::Late: return {PatchStatus::Late, pr.site_name};
        case kiln::limits_util::PatchStatus::ForeignOrDiffers: return {PatchStatus::Foreign, pr.site_name};
        case kiln::limits_util::PatchStatus::WriteFailed: return {PatchStatus::WriteFailed, pr.site_name};
        case kiln::limits_util::PatchStatus::RollbackFailed: return {PatchStatus::RollbackFailed, pr.site_name};
        default: return {PatchStatus::Differs, pr.site_name};
    }
}

bool restore_pair(Code& code, uint32_t target_bytes, PairHandles& handles) {
    std::array<PatchSite, 2> sites{};
    if (!resolve_sites(code, target_bytes, &sites, nullptr)) return false;
    return PatchGroup::restore(code, sites.data(), sites.size(), handles.data());
}

bool pair_foreign(Code& code) {
    std::array<PatchSite, 2> sites{};
    if (!resolve_sites(code, kStockMeshBytes, &sites, nullptr)) return true;
    return PatchGroup::any_foreign(code, sites.data(), sites.size());
}

bool read_live_offsets(Code& code, LiveOffsets* out) {
    if (!out) return false;
    LiveOffsets o{};
    if (!code.constant("caps/vfx.init_state", &o.init_state) ||
        !code.constant("vfx/sys.mesh_buf", &o.mesh_buf) ||
        !code.constant("vfx/sys.mesh_store", &o.mesh_store) ||
        !code.constant("vfx/mesh_store.base_offset", &o.base_offset) ||
        !code.constant("vfx/mesh_store.alloc_offset", &o.alloc_offset)) {
        return false;
    }
    for (int64_t v : {o.init_state, o.mesh_buf, o.mesh_store, o.base_offset, o.alloc_offset}) {
        if (v <= 0 || v > 0x100000) return false;
    }
    *out = o;
    return true;
}

LiveStore read_live_store(Code& code, uintptr_t sys, const LiveOffsets& off) {
    LiveStore s{};
    if (!sys) return s;
    const uintptr_t store = sys + static_cast<uintptr_t>(off.mesh_store);
    const uintptr_t alloc = store + static_cast<uintptr_t>(off.alloc_offset);
    if (!code.read_bytes(sys + static_cast<uintptr_t>(off.mesh_buf), &s.gpu_buf, sizeof s.gpu_buf) ||
        !code.read_bytes(store + static_cast<uintptr_t>(off.base_offset), &s.base_offset, sizeof s.base_offset) ||
        !code.read_bytes(alloc + kAllocSizeFieldOffset, &s.alloc_size, sizeof s.alloc_size) ||
        !code.read_bytes(alloc + kAllocBlocksFieldOffset, &s.alloc_blocks_plus2, sizeof s.alloc_blocks_plus2)) {
        return LiveStore{};
    }
    s.readable = true;
    return s;
}

uint32_t verified_live_capacity(const LiveStore& live, uint32_t gpu_created_bytes) noexcept {
    if (!live.readable || !live.gpu_buf || !gpu_created_bytes || live.base_offset != 0 ||
        live.alloc_blocks_plus2 != kStockMeshBlocks + 2 || live.alloc_size < kStockMeshBytes ||
        gpu_created_bytes < kStockMeshBytes) return 0;
    return std::min({live.alloc_size, gpu_created_bytes, kMaxMeshBytes});
}

LateDecision admit_late(const LateInput& in) noexcept {
    LateDecision d{};
    uint64_t room = 0;
    if (checked_room(in.committed_capacity, in.game_bytes, in.committed_mod_bytes, in.reserve_bytes, &room)) {
        d.committed_room = room;
    }
    if (in.candidate_added_bytes <= d.committed_room) {
        d.status = LateStatus::FitsCommitted;
        d.next_start_capacity = static_cast<uint32_t>(std::min<uint64_t>(in.committed_capacity, kMaxMeshBytes));
        return d;
    }
    d.missing_bytes = in.candidate_added_bytes - d.committed_room;

    uint64_t total_mod = 0;
    if (!checked_add(in.committed_mod_bytes, in.candidate_added_bytes, &total_mod)) {
        d.status = LateStatus::Refused;
        return d;
    }
    PlanInput pi{};
    pi.stock_bytes = kStockMeshBytes;
    pi.game_bytes = in.game_bytes;
    pi.mod_added_bytes = total_mod;
    pi.reserve_bytes = in.reserve_bytes;
    pi.max_override_bytes = in.max_next_start_bytes;
    pi.archive_known = in.archive_known;
    pi.qualified = in.next_start_growable;
    const PlanResult pr = compute_plan(pi);
    if (in.allow_next_start && (pr.status == PlanStatus::Expand || pr.status == PlanStatus::Stock)) {
        d.status = LateStatus::WaitForNextStart;
        d.next_start_capacity = pr.capacity;
        return d;
    }
    d.status = LateStatus::Refused;
    d.next_start_capacity = static_cast<uint32_t>(std::min<uint64_t>(in.committed_capacity, kMaxMeshBytes));
    return d;
}

std::vector<std::string> plan_retraction(const std::vector<ModMeshGroup>& groups, uint64_t game_bytes,
                                         uint64_t live_capacity, uint64_t reserve_bytes, uint32_t game_meshes,
                                         uint32_t max_meshes, std::vector<ModRefusal>* refusals) {
    std::vector<std::string> retracted;
    if (refusals) refusals->clear();

    std::map<std::array<uint8_t, 16>, uint64_t> sizes;
    std::set<std::array<uint8_t, 16>> added_records;
    std::set<std::array<uint8_t, 16>> game_overrides;
    uint64_t mod_bytes = 0;
    uint64_t replaced_game = 0;

    for (const ModMeshGroup& g : groups) {
        std::map<std::array<uint8_t, 16>, uint64_t> staged_sizes;
        std::set<std::array<uint8_t, 16>> staged_new;
        std::set<std::array<uint8_t, 16>> staged_over;
        uint64_t next_mod_bytes = mod_bytes;
        uint64_t next_replaced = replaced_game;
        uint32_t new_records = 0;
        bool overflow = false;

        for (const MeshItem& item : g.items) {
            const bool already_over = game_overrides.count(item.guid) != 0 || staged_over.count(item.guid) != 0;
            const bool is_over = item.override_game || already_over;

            bool has_prev = false;
            uint64_t prev = 0;
            if (auto it = staged_sizes.find(item.guid); it != staged_sizes.end()) {
                has_prev = true;
                prev = it->second;
            } else if (auto it2 = sizes.find(item.guid); it2 != sizes.end()) {
                has_prev = true;
                prev = it2->second;
            }

            if (is_over) {
                if (!already_over) {
                    if (!checked_add(next_replaced, item.replaced_bytes, &next_replaced) || next_replaced > game_bytes) {
                        next_replaced = game_bytes;
                    }
                    staged_over.insert(item.guid);
                }
            } else if (!added_records.count(item.guid) && staged_new.insert(item.guid).second) {
                ++new_records;
            }

            if (has_prev) {
                if (next_mod_bytes < prev) {
                    overflow = true;
                    break;
                }
                next_mod_bytes -= prev;
            }
            if (!checked_add(next_mod_bytes, item.bytes, &next_mod_bytes)) {
                overflow = true;
                break;
            }
            staged_sizes[item.guid] = item.bytes;
        }

        const uint64_t cur_base = game_bytes >= replaced_game ? game_bytes - replaced_game : 0;
        uint64_t cur_total = 0;
        const bool cur_ok = checked_add(cur_base, mod_bytes, &cur_total);
        uint64_t cur_used = 0;
        const uint64_t room_bytes =
            (cur_ok && checked_add(cur_total, reserve_bytes, &cur_used) && live_capacity > cur_used)
                ? (live_capacity - cur_used)
                : 0;
        const uint32_t used_records = game_meshes + static_cast<uint32_t>(added_records.size());
        const uint32_t room_records = max_meshes > used_records ? max_meshes - used_records : 0;

        uint64_t next_total = 0, next_demand = 0;
        const uint64_t next_base = game_bytes >= next_replaced ? game_bytes - next_replaced : 0;
        if (!overflow && (!checked_add(next_base, next_mod_bytes, &next_total) ||
                          !checked_add(next_total, reserve_bytes, &next_demand))) {
            overflow = true;
        }

        const bool bytes_ok = !overflow && next_demand <= live_capacity;
        const bool records_ok = new_records <= room_records;
        if (bytes_ok && records_ok) {
            mod_bytes = next_mod_bytes;
            replaced_game = next_replaced;
            for (const auto& [k, v] : staged_sizes) sizes[k] = v;
            added_records.insert(staged_new.begin(), staged_new.end());
            game_overrides.insert(staged_over.begin(), staged_over.end());
            continue;
        }

        retracted.push_back(g.mod);
        if (refusals) {
            ModRefusal rf{};
            rf.mod = g.mod;
            rf.room_bytes = room_bytes;
            rf.records_over = !records_ok;
            rf.needed_records = new_records;
            rf.room_records = room_records;
            if (overflow) {
                rf.needed_bytes = UINT64_MAX;
                rf.missing_bytes = UINT64_MAX;
            } else if (!bytes_ok) {
                const uint64_t delta = next_total > cur_total ? next_total - cur_total : 0;
                const uint64_t deficit = next_demand - live_capacity;
                rf.needed_bytes = delta > room_bytes ? delta : (room_bytes + deficit);
                rf.missing_bytes = deficit;
            }
            refusals->push_back(std::move(rf));
        }
    }
    return retracted;
}

}  // namespace kvx::mesh_room
