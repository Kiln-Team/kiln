// SPDX-License-Identifier: MIT
// The budget: what the game's VFX and material tables can still take.
// Fatal pools (VFX, meshes, mesh memory, sounds, curves, decals, streamed textures) abort the game when exceeded (docs/re/vfx.md 4.3, 5.2),
// so a mod that does not fit those is refused. Pbr materials (4,096) and Grid transparent materials (128) come from a free list whose
// exhaustion only puts overflowed materials into state 4 so their models do not draw — nothing aborts (docs/re/vfx.md 5.1, MaterialAcquire
// 0xcf540 / MaterialUpdate 0xd1490) — so those warn and admit the mod.
#include "vfxcook.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <map>
#include <set>

#include "services/kiln_limits_util.hpp"

namespace kvb {
namespace {

// Exact OffsetAllocator 3-bit-mantissa minifloat rounding overshoot for a curve allocation of `size` bytes.
uint32_t curve_oa_slack(uint32_t size) noexcept {
    if (size < 8u) return 0u;
    const uint32_t msb = 31u - static_cast<uint32_t>(std::countl_zero(size));
    const uint32_t exp = msb - 3u;
    uint32_t mantissa = (size >> exp) & 7u;
    uint32_t out_exp = exp + 1u;
    if ((size & ((1u << exp) - 1u)) != 0u) {
        if (++mantissa == 8u) {
            mantissa = 0u;
            ++out_exp;
        }
    }
    const uint32_t f_exp = out_exp - 1u;
    const uint32_t rounded = f_exp >= 29u ? UINT32_MAX : ((mantissa | 8u) << f_exp);
    return rounded > size ? (rounded - size) : 0u;
}

}  // namespace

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

uint64_t Budget::total_curve_bytes() const {
    const uint64_t base =
        game_.curve_bytes >= replaced_game_curve_bytes_ ? game_.curve_bytes - replaced_game_curve_bytes_ : 0;
    uint64_t total = 0;
    if (!kiln::limits_util::checked_add(base, curve_bytes_, &total)) return UINT64_MAX;
    return total;
}

uint64_t Budget::used_curve_bytes() const {
    const uint64_t total = total_curve_bytes();
    return total > game_.curve_bytes ? total - game_.curve_bytes : 0;
}

uint64_t Budget::room_curve_bytes() const {
    const uint64_t total = total_curve_bytes();
    uint64_t used = 0;
    if (!kiln::limits_util::checked_add(total, uint64_t{max_curve_slack_}, &used)) return 0;
    return cap_.curve_bytes > used ? cap_.curve_bytes - used : 0;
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

bool Budget::seed_curve(const StagedCurve& curve) {
    if (curve.override_game) {
        const bool first_override = game_curve_overrides_.find(curve.guid) == game_curve_overrides_.end();
        uint64_t next_replaced = replaced_game_curve_bytes_;
        if (first_override) {
            if (!kiln::limits_util::checked_add(next_replaced, uint64_t{curve.replaced_bytes}, &next_replaced) ||
                next_replaced > game_.curve_bytes) {
                next_replaced = game_.curve_bytes;
            }
        }
        uint64_t next_mod_bytes = curve_bytes_;
        if (auto it = curve_sizes_.find(curve.guid); it != curve_sizes_.end()) {
            next_mod_bytes -= it->second;
        }
        if (!kiln::limits_util::checked_add(next_mod_bytes, uint64_t{curve.bytes}, &next_mod_bytes)) return false;
        replaced_game_curve_bytes_ = next_replaced;
        curve_bytes_ = next_mod_bytes;
        curve_sizes_[curve.guid] = curve.bytes;
        game_curve_overrides_.insert(curve.guid);
    } else {
        uint64_t next_mod_bytes = curve_bytes_;
        if (auto it = curve_sizes_.find(curve.guid); it != curve_sizes_.end()) {
            next_mod_bytes -= it->second;
        }
        if (!kiln::limits_util::checked_add(next_mod_bytes, uint64_t{curve.bytes}, &next_mod_bytes)) return false;
        curve_bytes_ = next_mod_bytes;
        curve_sizes_[curve.guid] = curve.bytes;
        if (!game_curve_overrides_.count(curve.guid)) curves_.insert(curve.guid);
    }
    max_curve_slack_ = 0;
    for (const auto& [g, sz] : curve_sizes_) max_curve_slack_ = std::max(max_curve_slack_, curve_oa_slack(sz));
    return true;
}

void Budget::seed_sound(const std::string& sound) {
    if (!sound.empty()) sounds_.insert(sound);
}

BudgetCheck Budget::check_add(const BudgetNeed& need) const {
    BudgetCheck c{};
    c.new_vfx = need.vfx;
    c.new_materials = need.materials;

    for (const std::string& s : need.sounds) c.new_sounds += sounds_.count(s) ? 0 : 1;
    for (const std::string& t : need.streamed_textures) c.new_streamed += streamed_.count(t) ? 0 : 1;

    uint64_t added_s64 = 0, total_s64 = 0;
    if (!kiln::limits_util::checked_add(uint64_t{sounds_.size()}, uint64_t{c.new_sounds}, &added_s64) ||
        !kiln::limits_util::checked_add(uint64_t{game_.sounds}, added_s64, &total_s64) ||
        added_s64 > UINT32_MAX || total_s64 > UINT32_MAX) {
        c.overflow = true;
    } else {
        c.added_sounds = static_cast<uint32_t>(added_s64);
        c.total_sounds = static_cast<uint32_t>(total_s64);
    }

    // ---- Stage mesh entries nonmutatingly in loader order ----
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
    bool mesh_overflow = c.overflow;
    if (!mesh_overflow) {
        const uint64_t base = game_.mesh_bytes >= next_replaced ? game_.mesh_bytes - next_replaced : 0;
        if (!kiln::limits_util::checked_add(base, next_mod_bytes, &next_total) ||
            !kiln::limits_util::checked_add(next_total, cap_.mesh_margin, &next_demand)) {
            mesh_overflow = true;
            c.overflow = true;
        }
    }
    c.total_mesh_bytes = mesh_overflow ? UINT64_MAX : next_total;
    c.added_mesh_bytes = (!mesh_overflow && next_total > game_.mesh_bytes) ? (next_total - game_.mesh_bytes) : 0;

    if (mesh_overflow) {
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

    // ---- Stage curve entries nonmutatingly in loader order ----
    uint64_t next_curve_replaced = replaced_game_curve_bytes_;
    uint64_t next_mod_curve_bytes = curve_bytes_;
    uint32_t next_max_slack = max_curve_slack_;
    const uint64_t cur_curve_total = total_curve_bytes();
    bool curve_overflow = false;

    if (!need.curve_entries.empty()) {
        std::map<Guid, uint32_t> staged_sizes;
        std::set<Guid> staged_new_curves;
        std::set<Guid> staged_overrides;
        for (const StagedCurve& e : need.curve_entries) {
            const bool already_override =
                game_curve_overrides_.count(e.guid) != 0 || staged_overrides.count(e.guid) != 0;
            const bool is_override = e.override_game || already_override;

            bool has_prev = false;
            uint32_t prev_bytes = 0;
            if (auto sit = staged_sizes.find(e.guid); sit != staged_sizes.end()) {
                has_prev = true;
                prev_bytes = sit->second;
            } else if (auto cit = curve_sizes_.find(e.guid); cit != curve_sizes_.end()) {
                has_prev = true;
                prev_bytes = cit->second;
            }

            if (is_override) {
                if (!already_override) {
                    if (!kiln::limits_util::checked_add(next_curve_replaced, uint64_t{e.replaced_bytes},
                                                        &next_curve_replaced) ||
                        next_curve_replaced > game_.curve_bytes) {
                        next_curve_replaced = game_.curve_bytes;
                    }
                    staged_overrides.insert(e.guid);
                }
            } else if (!curves_.count(e.guid) && staged_new_curves.insert(e.guid).second) {
                ++c.new_curves;
            }

            if (has_prev) {
                if (next_mod_curve_bytes < prev_bytes) {
                    curve_overflow = true;
                    break;
                }
                next_mod_curve_bytes -= prev_bytes;
            }
            if (!kiln::limits_util::checked_add(next_mod_curve_bytes, uint64_t{e.bytes}, &next_mod_curve_bytes)) {
                curve_overflow = true;
                break;
            }
            staged_sizes[e.guid] = e.bytes;
        }
        next_max_slack = 0;
        for (const auto& [g, sz] : curve_sizes_) {
            if (!staged_sizes.count(g)) next_max_slack = std::max(next_max_slack, curve_oa_slack(sz));
        }
        for (const auto& [g, sz] : staged_sizes) {
            next_max_slack = std::max(next_max_slack, curve_oa_slack(sz));
        }
    } else {
        for (const Guid& g : need.curves) {
            if (!curves_.count(g) && !game_curve_overrides_.count(g)) ++c.new_curves;
        }
        if (!kiln::limits_util::checked_add(next_mod_curve_bytes, need.curve_bytes, &next_mod_curve_bytes)) {
            curve_overflow = true;
        }
    }

    uint64_t added_c64 = 0, total_c64 = 0;
    if (!kiln::limits_util::checked_add(uint64_t{curves_.size()}, uint64_t{c.new_curves}, &added_c64) ||
        !kiln::limits_util::checked_add(uint64_t{game_.curves}, added_c64, &total_c64) ||
        added_c64 > UINT32_MAX || total_c64 > UINT32_MAX) {
        curve_overflow = true;
    } else {
        c.added_curves = static_cast<uint32_t>(added_c64);
        c.total_curves = static_cast<uint32_t>(total_c64);
    }

    uint64_t next_curve_total = 0;
    uint64_t next_curve_demand = 0;
    if (!curve_overflow) {
        const uint64_t base =
            game_.curve_bytes >= next_curve_replaced ? game_.curve_bytes - next_curve_replaced : 0;
        if (!kiln::limits_util::checked_add(base, next_mod_curve_bytes, &next_curve_total) ||
            !kiln::limits_util::checked_add(next_curve_total, uint64_t{next_max_slack}, &next_curve_demand)) {
            curve_overflow = true;
        }
    }
    if (curve_overflow) c.overflow = true;
    c.max_curve_slack = next_max_slack;
    c.total_curve_bytes = curve_overflow ? UINT64_MAX : next_curve_total;
    c.added_curve_bytes =
        (!curve_overflow && next_curve_total > game_.curve_bytes) ? (next_curve_total - game_.curve_bytes) : 0;
    if (curve_overflow) {
        c.curve_bytes_needed = UINT64_MAX;
        c.curve_bytes_delta = std::numeric_limits<int64_t>::max();
    } else if (next_curve_total >= cur_curve_total) {
        const uint64_t diff = next_curve_total - cur_curve_total;
        c.curve_bytes_needed = diff;
        c.curve_bytes_delta = diff > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())
                                  ? std::numeric_limits<int64_t>::max()
                                  : static_cast<int64_t>(diff);
    } else {
        const uint64_t diff = cur_curve_total - next_curve_total;
        c.curve_bytes_needed = 0;
        c.curve_bytes_delta = diff > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())
                                  ? std::numeric_limits<int64_t>::min()
                                  : -static_cast<int64_t>(diff);
    }

    // ---- Evaluate every fatal pool ----
    bool non_growable_over = false;
    std::string over;
    auto line = [&](const char* what, uint64_t want, uint64_t room, bool* flag) {
        if (want <= room) return;
        if (flag) *flag = true;
        else non_growable_over = true;
        over += (over.empty() ? "" : ", ") + std::string(what) + ": needs " + std::to_string(want) + ", " +
                std::to_string(room) + " left";
    };
    line("VFX", c.new_vfx, room_vfx(), nullptr);
    line("meshes", c.new_meshes, room_meshes(), nullptr);
    if (mesh_overflow) {
        c.mesh_bytes_over = true;
        over += (over.empty() ? "" : ", ") + std::string("mesh memory (bytes): overflow");
    } else if (next_demand > cap_.mesh_bytes) {
        const uint64_t room = room_mesh_bytes();
        const uint64_t report_need =
            c.mesh_bytes_needed > room ? c.mesh_bytes_needed : (next_demand - cap_.mesh_bytes + room);
        line("mesh memory (bytes)", report_need, room, &c.mesh_bytes_over);
    }
    line("sounds in VFX", c.new_sounds, room_sounds(), &c.sounds_over);
    line("curves", c.new_curves, room_curves(), &c.curves_over);
    if (curve_overflow) {
        c.curve_bytes_over = true;
        over += (over.empty() ? "" : ", ") + std::string("curve memory (bytes): overflow");
    } else if (next_curve_demand > cap_.curve_bytes &&
               (!need.curve_entries.empty() || need.curve_bytes > 0 || !need.curves.empty())) {
        const uint64_t room = room_curve_bytes();
        const uint64_t report_need =
            c.curve_bytes_needed > room ? c.curve_bytes_needed : (next_curve_demand - cap_.curve_bytes + room);
        line("curve memory (bytes)", report_need, room, &c.curve_bytes_over);
    }
    line("decals (the game's decal material table)", need.decals, room_decals(), nullptr);
    line("streamed textures", c.new_streamed, room_streamed_textures(), nullptr);

    if (!over.empty()) {
        c.ok = false;
        c.only_mesh_bytes_over =
            c.mesh_bytes_over && !non_growable_over && !c.sounds_over && !c.curves_over && !c.curve_bytes_over;
        c.growable_only_over =
            (c.mesh_bytes_over || c.sounds_over || c.curves_over || c.curve_bytes_over) && !non_growable_over;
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

    if (!need.mesh_entries.empty()) {
        for (const StagedMesh& e : need.mesh_entries) {
            if (!seed_mesh(e)) return false;
        }
    } else {
        mesh_bytes_ += need.mesh_bytes;
        meshes_.insert(need.meshes.begin(), need.meshes.end());
    }

    if (!need.curve_entries.empty()) {
        for (const StagedCurve& e : need.curve_entries) {
            if (!seed_curve(e)) return false;
        }
    } else {
        curve_bytes_ += need.curve_bytes;
        curves_.insert(need.curves.begin(), need.curves.end());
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
