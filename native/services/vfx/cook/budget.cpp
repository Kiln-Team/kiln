// SPDX-License-Identifier: MIT
// The budget: what the game's VFX and material tables can still take.
// Fatal pools (VFX, meshes, mesh memory, sounds, curves, decals, streamed textures) abort the game when exceeded (docs/re/vfx.md 4.3, 5.2),
// so a mod that does not fit those is refused. Pbr materials (4,096) and Grid transparent materials (128) come from a free list whose
// exhaustion only puts overflowed materials into state 4 so their models do not draw — nothing aborts (docs/re/vfx.md 5.1, MaterialAcquire
// 0xcf540 / MaterialUpdate 0xd1490) — so those warn and admit the mod.
#include "vfxcook.h"

#include <limits>
#include <map>
#include <set>

#include "services/kiln_limits_util.hpp"

namespace kvb {

uint64_t Budget::total_mesh_bytes() const {
    const uint64_t base = game_.mesh_bytes >= replaced_game_bytes_ ? game_.mesh_bytes - replaced_game_bytes_ : 0;
    uint64_t total = 0;
    if (!kiln::limits_util::checked_add(base, mesh_bytes_, &total)) return UINT64_MAX;
    return total;
}

uint64_t Budget::used_mesh_bytes() const {
    const uint64_t total = total_mesh_bytes();
    return total > game_.mesh_bytes ? total - game_.mesh_bytes : 0;
}

uint64_t Budget::room_mesh_bytes() const {
    const uint64_t total = total_mesh_bytes();
    uint64_t used = 0;
    if (!kiln::limits_util::checked_add(total, cap_.mesh_margin, &used)) return 0;
    return cap_.mesh_bytes > used ? cap_.mesh_bytes - used : 0;
}

bool Budget::seed_mesh(const StagedMesh& mesh) {
    if (mesh.override_game) {
        const bool first_override = game_mesh_overrides_.find(mesh.guid) == game_mesh_overrides_.end();
        uint64_t next_replaced = replaced_game_bytes_;
        if (first_override) {
            if (!kiln::limits_util::checked_add(next_replaced, mesh.replaced_bytes, &next_replaced) ||
                next_replaced > game_.mesh_bytes) {
                next_replaced = game_.mesh_bytes;
            }
        }
        uint64_t next_mod_bytes = mesh_bytes_;
        auto it = mesh_sizes_.find(mesh.guid);
        if (it != mesh_sizes_.end()) {
            next_mod_bytes -= it->second;
        }
        if (!kiln::limits_util::checked_add(next_mod_bytes, mesh.bytes, &next_mod_bytes)) return false;
        replaced_game_bytes_ = next_replaced;
        mesh_bytes_ = next_mod_bytes;
        mesh_sizes_[mesh.guid] = mesh.bytes;
        game_mesh_overrides_.insert(mesh.guid);
        return true;
    }
    uint64_t next_mod_bytes = mesh_bytes_;
    auto it = mesh_sizes_.find(mesh.guid);
    if (it != mesh_sizes_.end()) {
        next_mod_bytes -= it->second;
    }
    if (!kiln::limits_util::checked_add(next_mod_bytes, mesh.bytes, &next_mod_bytes)) return false;
    mesh_bytes_ = next_mod_bytes;
    mesh_sizes_[mesh.guid] = mesh.bytes;
    if (!game_mesh_overrides_.count(mesh.guid)) meshes_.insert(mesh.guid);
    return true;
}

BudgetCheck Budget::check_add(const BudgetNeed& need) const {
    BudgetCheck c{};
    c.new_vfx = need.vfx;
    c.new_materials = need.materials;

    for (const std::string& s : need.sounds) c.new_sounds += sounds_.count(s) ? 0 : 1;
    for (const Guid& g : need.curves) c.new_curves += curves_.count(g) ? 0 : 1;
    for (const std::string& t : need.streamed_textures) c.new_streamed += streamed_.count(t) ? 0 : 1;

    // Stage mesh entries nonmutatingly in loader order.
    uint64_t next_replaced = replaced_game_bytes_;
    uint64_t next_mod_bytes = mesh_bytes_;
    const uint64_t cur_total = total_mesh_bytes();

    if (!need.mesh_entries.empty()) {
        std::map<Guid, uint64_t> staged_sizes;
        std::set<Guid> staged_new_meshes;
        std::set<Guid> staged_overrides;
        for (const StagedMesh& e : need.mesh_entries) {
            const bool already_override = game_mesh_overrides_.count(e.guid) != 0 || staged_overrides.count(e.guid) != 0;
            const bool is_override = e.override_game || already_override;

            auto sit = staged_sizes.find(e.guid);
            bool has_prev = false;
            uint64_t prev_bytes = 0;
            if (sit != staged_sizes.end()) {
                has_prev = true;
                prev_bytes = sit->second;
            } else if (auto mit = mesh_sizes_.find(e.guid); mit != mesh_sizes_.end()) {
                has_prev = true;
                prev_bytes = mit->second;
            }

            if (is_override) {
                if (!already_override) {
                    if (!kiln::limits_util::checked_add(next_replaced, e.replaced_bytes, &next_replaced) ||
                        next_replaced > game_.mesh_bytes) {
                        next_replaced = game_.mesh_bytes;
                    }
                    staged_overrides.insert(e.guid);
                }
            } else if (!meshes_.count(e.guid) && staged_new_meshes.insert(e.guid).second) {
                ++c.new_meshes;
            }

            if (has_prev) {
                if (next_mod_bytes < prev_bytes) {
                    c.overflow = true;
                    break;
                }
                next_mod_bytes -= prev_bytes;
            }
            if (!kiln::limits_util::checked_add(next_mod_bytes, e.bytes, &next_mod_bytes)) {
                c.overflow = true;
                break;
            }
            staged_sizes[e.guid] = e.bytes;
        }
    } else {
        for (const Guid& g : need.meshes) {
            if (!meshes_.count(g) && !game_mesh_overrides_.count(g)) ++c.new_meshes;
        }
        if (!kiln::limits_util::checked_add(next_mod_bytes, need.mesh_bytes, &next_mod_bytes)) {
            c.overflow = true;
        }
    }

    uint64_t next_total = 0;
    uint64_t next_demand = 0;
    if (!c.overflow) {
        const uint64_t base = game_.mesh_bytes >= next_replaced ? game_.mesh_bytes - next_replaced : 0;
        if (!kiln::limits_util::checked_add(base, next_mod_bytes, &next_total) ||
            !kiln::limits_util::checked_add(next_total, cap_.mesh_margin, &next_demand)) {
            c.overflow = true;
        }
    }
    c.total_mesh_bytes = c.overflow ? UINT64_MAX : next_total;
    c.added_mesh_bytes = (!c.overflow && next_total > game_.mesh_bytes) ? (next_total - game_.mesh_bytes) : 0;

    if (c.overflow) {
        c.mesh_bytes_needed = UINT64_MAX;
        c.mesh_bytes_delta = std::numeric_limits<int64_t>::max();
    } else if (next_total >= cur_total) {
        const uint64_t diff = next_total - cur_total;
        c.mesh_bytes_needed = diff;
        c.mesh_bytes_delta = diff > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())
                                 ? std::numeric_limits<int64_t>::max()
                                 : static_cast<int64_t>(diff);
    } else {
        const uint64_t diff = cur_total - next_total;
        c.mesh_bytes_needed = 0;
        c.mesh_bytes_delta = diff > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())
                                 ? std::numeric_limits<int64_t>::min()
                                 : -static_cast<int64_t>(diff);
    }

    bool other_over = false;
    std::string over;
    auto line = [&](const char* what, uint64_t want, uint64_t room, bool is_mesh_bytes) {
        if (want <= room) return;
        if (is_mesh_bytes) c.mesh_bytes_over = true;
        else other_over = true;
        over += (over.empty() ? "" : ", ") + std::string(what) + ": needs " + std::to_string(want) + ", " +
                std::to_string(room) + " left";
    };
    line("VFX", c.new_vfx, room_vfx(), false);
    line("meshes", c.new_meshes, room_meshes(), false);
    if (c.overflow) {
        c.mesh_bytes_over = true;
        over += (over.empty() ? "" : ", ") + std::string("mesh memory (bytes): overflow");
    } else if (next_demand > cap_.mesh_bytes) {
        // When net_added > 0, report exact positive need against room; when already over (e.g. pre-staged), report
        // excess over capacity so refusal still fires clearly.
        const uint64_t room = room_mesh_bytes();
        const uint64_t report_need = c.mesh_bytes_needed > room ? c.mesh_bytes_needed : (next_demand - cap_.mesh_bytes + room);
        line("mesh memory (bytes)", report_need, room, true);
    }
    line("sounds in VFX", c.new_sounds, room_sounds(), false);
    line("curves", c.new_curves, room_curves(), false);
    line("decals (the game's decal material table)", need.decals, room_decals(), false);
    line("streamed textures", c.new_streamed, room_streamed_textures(), false);

    if (!over.empty()) {
        c.ok = false;
        c.only_mesh_bytes_over = c.mesh_bytes_over && !other_over;
        c.why = std::move(over);
        return c;
    }

    c.ok = true;
    if (need.materials > room_materials()) {
        const uint32_t total = game_.materials + materials_ + need.materials;
        c.warnings.push_back("materials: needs " + std::to_string(need.materials) + ", " + std::to_string(room_materials()) +
                             " left of the game's " + std::to_string(cap_.materials) + " Pbr material slots (" + std::to_string(total) +
                             " total); once they are taken, models that need another one do not draw, the game's own included");
    }
    if (need.grid_materials > room_grid_materials()) {
        const uint32_t total = game_.grid_materials + grid_materials_ + need.grid_materials;
        c.warnings.push_back("transparent materials (the game's Grid pool, which its building grid shares): needs " +
                             std::to_string(need.grid_materials) + ", " + std::to_string(room_grid_materials()) + " left of " +
                             std::to_string(cap_.grid_materials) + " (" + std::to_string(total) +
                             " total); once they are taken, what needs another one does not draw, the game's own included");
    }
    return c;
}

bool Budget::commit_add(const BudgetNeed& need, const BudgetCheck* checked) {
    BudgetCheck local;
    const BudgetCheck* c = checked;
    if (!c) {
        local = check_add(need);
        c = &local;
    }
    if (!c->ok || c->overflow) return false;

    vfx_ += need.vfx;
    materials_ += need.materials;
    grid_materials_ += need.grid_materials;
    decals_ += need.decals;
    streamed_.insert(need.streamed_textures.begin(), need.streamed_textures.end());
    sounds_.insert(need.sounds.begin(), need.sounds.end());
    curves_.insert(need.curves.begin(), need.curves.end());

    if (!need.mesh_entries.empty()) {
        for (const StagedMesh& e : need.mesh_entries) {
            if (!seed_mesh(e)) return false;
        }
    } else {
        mesh_bytes_ += need.mesh_bytes;
        meshes_.insert(need.meshes.begin(), need.meshes.end());
    }
    return true;
}

bool Budget::try_add(const BudgetNeed& need, std::string* why, std::vector<std::string>* warnings) {
    BudgetCheck c = check_add(need);
    if (!c.ok) {
        if (why) *why = c.why;
        return false;
    }
    if (warnings) warnings->insert(warnings->end(), c.warnings.begin(), c.warnings.end());
    return commit_add(need, &c);
}

}  // namespace kvb
