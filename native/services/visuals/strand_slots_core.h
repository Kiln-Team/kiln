// SPDX-License-Identifier: MIT
// gate: binder visuals (game-free world strand slot handoff: KST1 and KRG1 route resolution and conflict checking, two-stage pose
// preparation and solve scheduling via ksm::Budget, atomic visibility handoff for both the game's 24 equipment slots and
// mods' placed parts, explicit per-pose dependency counting, clean-up and independent Pre recovery; docs/re/bone-layer.md,
// tests/strand_slots_test.cpp)
//
// Option C (LOOK.md): the game's RenderEquipment arrays, selection and bindings are only read. For every routed source
// model (from KST1 bone set files), Kiln loads the companion model and drives an extended 102+own pose in two stages:
//   1. After update_animation_graph_pose_2: create the strand pose and prepare 102 finished joints + own rest/clips/turns
//      (starting from kst::File::body(female).rest) without submitting.
//   2. After render_equipment_models_ag2: corroborate against the base pose's 102 locals, step the strand solver once per
//      character and set under ksm::Budget using the placement the game just used, submit once, verify stored locals,
//      publish Drawn with that same placement, copy appearance every visit, and atomically switch visibility from the
//      original instance to the companion in the same visit.
// Since 0.2.0-dev.33.46 a set with a KRG1 and no strands goes the same way: the same routes, companions, one pose per
// character and set and the same switch, only without a solver, a budget and the player's resting pose. A body's springs
// (spring_motion_core.h) move their bones in stage 2 before the strands step, in either kind of set.
// On any miss, load delay, refusal, fault or stage loss: the original resting model shows. Never both, never none, never
// at the world's origin, and never release a pose while any companion is still linked to it.
#pragma once

#if defined(__FAST_MATH__) || defined(_M_FP_FAST)
#error "strand_slots_core.h requires strict floating point (no -ffast-math or /fp:fast)"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "body_places_core.h"
#include "body_regions_core.h"
#include "own_follow_core.h"
#include "own_pose_core.h"
#include "services/kiln_own_bones.h"
#include "spring_motion_core.h"
#include "strand_file_core.h"
#include "strand_motion_core.h"

namespace kss {

// kiln-game-value: kept: body_places_core.h's 24 equipment slots and body_regions_core.h's 4 blend entries
inline constexpr uint32_t kGameSlots = kpl::kSlots;
inline constexpr uint32_t kMaxBlends = kbr::kMaxRaised;
inline constexpr uint32_t kAllViews = kpl::kAllHidden;
// kiln-game-value: not a game value: Kiln's own handoff timing, retry, distance and watchdog bounds
inline constexpr uint32_t kStalePreSteps = 4;
// kiln-game-value: not a game value: Kiln's own absent-entity sweep threshold (complete equipment passes, never partial slices)
inline constexpr uint64_t kAbsentSweepPasses = 2;
// kiln-game-value: not a game value: Kiln's own exponential retry backoff steps for refused poses and failed model loads
inline constexpr uint64_t kPoseRetrySteps = kop::kRetrySteps, kMaxPoseRetrySteps = kop::kMaxRetrySteps;
// kiln-game-value: not a game value: Kiln's own retry backoff and slow-load warning steps for companion models
inline constexpr uint64_t kLoadRetrySteps = kpl::kRetrySteps, kMaxLoadRetrySteps = kpl::kMaxRetrySteps,
                          kLoadWarnSteps = kpl::kLoadSteps;
// kiln-game-value: not a game value: Kiln's own distance threshold (metres) beyond which non-local characters step at half rate
inline constexpr double kDistantMeters = 20.0;
// kiln-game-value: not a game value: maximum conflict and refusal log messages kept per session
inline constexpr size_t kMaxLogEntries = 64;

inline kpl::Guid to_guid(const kop::Uuid& u) noexcept { return kpl::Guid::of(u.data()); }

inline std::string mod_of_set_name(const std::string& name) {
    const size_t colon = name.find(':');
    return colon == std::string::npos ? name : name.substr(0, colon);
}

inline std::string guid_hex(const kpl::Guid& g) {
    static constexpr char kHex[] = "0123456789abcdef";
    uint8_t bytes[16];
    g.put(bytes);
    std::string out(32, '0');
    for (int i = 0; i < 16; ++i) {
        out[static_cast<size_t>(i * 2)] = kHex[bytes[i] >> 4];
        out[static_cast<size_t>(i * 2 + 1)] = kHex[bytes[i] & 0xf];
    }
    return out;
}

inline bool guid_less(const kpl::Guid& a, const kpl::Guid& b) noexcept {
    return a.lo != b.lo ? a.lo < b.lo : a.hi < b.hi;
}

inline bool valid_joints(const kop::Joint* joints, uint32_t count) noexcept {
    if (!joints || count == 0) return false;
    for (uint32_t i = 0; i < count; ++i)
        if (!ksm::detail::valid_joint(joints[i])) return false;
    return true;
}

// A pose for a set without strands: no solver reads it, so it may be anything the game can multiply (a clip may shrink a bone
// to nothing, a shape may make one large).
inline bool drawable_joints(const kop::Joint* joints, uint32_t count) noexcept {
    if (!joints || count == 0) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const kop::Joint& j = joints[i];
        float turn = 0;
        for (float f : j.turn) turn += f * f;
        bool ok = std::isfinite(turn) && turn > 0.25f && turn < 4.0f;
        for (int k = 0; k < 3; ++k) ok = ok && std::fabs(j.place[k]) <= 1e5f && std::fabs(j.size[k]) <= 1e6f;
        if (!ok) return false;  // not a number compares false
    }
    return true;
}
inline bool valid_pose_of(const kst::File& file, const std::vector<kop::Joint>& full) noexcept {
    const auto count = static_cast<uint32_t>(full.size());
    return count == kop::kGameJoints + file.own() &&
           (file.has_strands ? valid_joints(full.data(), count) : drawable_joints(full.data(), count));
}

inline ksm::Place place_of_transform(const kpl::Transform& t) noexcept {
    ksm::Place p{};
    // kiln-game-value: record keen::WorldPosition: metres in 32.32 fixed point
    constexpr double kInvFixed = 1.0 / 4294967296.0;
    for (int i = 0; i < 3; ++i) p.at[i] = static_cast<double>(t.xyz[i]) * kInvFixed;
    const kbc::Quat q = kbc::normalized(t.turn);
    p.turn[0] = q.x, p.turn[1] = q.y, p.turn[2] = q.z, p.turn[3] = q.w;
    p.size[0] = t.scale.x, p.size[1] = t.scale.y, p.size[2] = t.scale.z;
    return p;
}

inline bool valid_transform(const kpl::Transform& t) noexcept {
    const float q2 = t.turn.x * t.turn.x + t.turn.y * t.turn.y + t.turn.z * t.turn.z + t.turn.w * t.turn.w;
    if (!std::isfinite(q2) || !(q2 > 0.25f && q2 < 4.0f)) return false;
    for (float s : {t.scale.x, t.scale.y, t.scale.z})
        if (!std::isfinite(s) || !(s > 0.001f && s <= 1000.0f)) return false;
    return true;
}

// ---- Route table and conflict resolution ----

struct StrandSetRecord {
    uint32_t set_number = 0;
    uint64_t revision = 0;
    std::string name;  // "mod:set"
    std::string mod;   // prefix before ':'
    std::shared_ptr<const kst::File> file;
};

enum class SourceOwnerKind : uint8_t {
    Unknown = 0,  // kiln.assets unavailable or entry unreadable
    Game = 1,     // no mod layer serves source_guid (vanilla game model)
    Mod = 2,      // a specific mod serves source_guid
};

struct SourceOwner {
    SourceOwnerKind kind = SourceOwnerKind::Unknown;
    std::string mod;
};

enum class CompanionCheck : uint8_t {
    Ready = 0,     // companion RenderModel exists and matches set.skeleton (and jointCount != 0)
    NotReady = 1,  // resources or types not ready yet; retry later
    Invalid = 2,   // missing companion, wrong hierarchy GUID, or zero jointCount
};

struct ResolvedRoute {
    kpl::Guid source;
    kpl::Guid companion;
    uint32_t set_number = 0;
    uint64_t set_revision = 0;
    std::string set_name;
    std::string mod;
    std::shared_ptr<const kst::File> file;
};

struct RouteConflict {
    kpl::Guid source;
    std::string first_mod;
    std::string second_mod;
    std::string detail;
};

struct RouteSnapshot {
    uint64_t generation = 0;
    std::vector<ResolvedRoute> routes;  // sorted ascending by source GUID
    std::set<uint32_t> strand_sets;     // all registered strand set numbers (even if a route was unresolved/conflicted)

    const ResolvedRoute* find(const kpl::Guid& source) const noexcept {
        if (routes.empty() || source.zero()) return nullptr;
        const auto it = std::lower_bound(routes.begin(), routes.end(), source,
                                         [](const ResolvedRoute& r, const kpl::Guid& g) { return guid_less(r.source, g); });
        return it != routes.end() && it->source == source ? &*it : nullptr;
    }

    bool is_strand_set(uint32_t set_number) const noexcept {
        return set_number != 0 && strand_sets.count(set_number) != 0;
    }
};

// Thread-safe catalog of strand bone sets and their resolved source -> companion routes.
class RouteTable {
public:
    void set_sets(uint64_t owner, std::vector<StrandSetRecord> sets) {
        std::lock_guard lock(mu_);
        if (sets.empty() && !owners_.contains(owner)) return;
        auto& dst = owners_[owner];
        dst.clear();
        for (StrandSetRecord& rec : sets) {
            if (!rec.file || !rec.file->is_ours() || !rec.set_number) continue;
            rec.revision = ++revision_;
            if (rec.mod.empty()) rec.mod = mod_of_set_name(rec.name);
            dst[rec.set_number] = std::make_shared<const StrandSetRecord>(std::move(rec));
        }
        if (dst.empty()) owners_.erase(owner);
        update_flags_locked();
    }

    void retire(uint64_t owner) {
        std::lock_guard lock(mu_);
        if (owners_.erase(owner)) {
            update_flags_locked();
        }
    }

    void clear() {
        std::lock_guard lock(mu_);
        owners_.clear();
        ++epoch_;
        told_conflicts_.clear();
        snapshot_.reset();
        has_any_sets_.store(false, std::memory_order_release);
        has_routes_.store(false, std::memory_order_release);
        dirty_ = false;
    }

    bool has_any_sets() const noexcept { return has_any_sets_.load(std::memory_order_acquire); }
    bool has_routes() const noexcept { return has_routes_.load(std::memory_order_acquire); }

    bool dirty() const {
        std::lock_guard lock(mu_);
        return dirty_;
    }

    void mark_dirty() {
        std::lock_guard lock(mu_);
        ++epoch_;
        dirty_ = true;
    }

    std::shared_ptr<const RouteSnapshot> snapshot() const {
        std::lock_guard lock(mu_);
        return snapshot_;
    }

    bool is_strand_set(uint32_t set_number) const {
        if (!set_number || !has_any_sets()) return false;
        std::lock_guard lock(mu_);
        for (const auto& [owner, map] : owners_)
            if (map.count(set_number)) return true;
        return false;
    }

    // Rebuilds the published route table using `query_source_owner(source_guid)` and
    // `check_companion(companion_guid, skeleton_guid, own_joints)`.
    // Returns true if any companion returned CompanionCheck::NotReady (caller should retry once resources are ready).
    template <class SourceOwnerFn, class CompanionCheckFn>
    bool rebuild(SourceOwnerFn&& query_source_owner, CompanionCheckFn&& check_companion,
                 std::vector<RouteConflict>* new_conflicts = nullptr) {
        struct Candidate {
            kpl::Guid source;
            kpl::Guid companion;
            std::shared_ptr<const StrandSetRecord> rec;
        };
        std::vector<std::shared_ptr<const StrandSetRecord>> all_sets;
        std::set<uint32_t> set_numbers;
        uint64_t ticket;
        {
            std::lock_guard lock(mu_);
            ticket = ++epoch_;
            for (const auto& [owner, map] : owners_) {
                for (const auto& [num, rec] : map) {
                    all_sets.push_back(rec);
                    set_numbers.insert(num);
                }
            }
            dirty_ = false;
        }

        auto next = std::make_shared<RouteSnapshot>();
        next->strand_sets = std::move(set_numbers);
        if (all_sets.empty()) {
            std::lock_guard lock(mu_);
            if (ticket != epoch_) return dirty_;
            next->generation = ++generation_;
            snapshot_ = std::move(next);
            has_routes_.store(false, std::memory_order_release);
            return false;
        }

        // Group all candidates by source GUID (sorted deterministically by source, then set name/number).
        std::map<std::pair<uint64_t, uint64_t>, std::vector<Candidate>> by_source;
        for (const auto& rec : all_sets) {
            for (const kst::Route& rt : rec->file->routes) {
                const kpl::Guid src = to_guid(rt.source);
                const kpl::Guid comp = to_guid(rt.companion);
                if (src.zero() || comp.zero() || src == comp) continue;
                by_source[{src.lo, src.hi}].push_back({src, comp, rec});
            }
        }

        bool needs_recheck = false;
        std::vector<RouteConflict> conflicts;

        for (auto& [key, list] : by_source) {
            std::sort(list.begin(), list.end(), [](const Candidate& a, const Candidate& b) {
                if (a.rec->name != b.rec->name) return a.rec->name < b.rec->name;
                return a.rec->set_number < b.rec->set_number;
            });

            std::vector<const Candidate*> valid;
            valid.reserve(list.size());
            for (const Candidate& c : list) {
                const auto& skeleton = c.rec->file->set.skeleton;
                const auto own = c.rec->file->own();
                CompanionCheck cc;
                if constexpr (requires { check_companion(c.companion, skeleton, own, c.rec->name); })
                    cc = check_companion(c.companion, skeleton, own, c.rec->name);
                else
                    cc = check_companion(c.companion, skeleton, own);
                if (cc == CompanionCheck::NotReady) {
                    needs_recheck = true;
                } else if (cc == CompanionCheck::Ready) {
                    valid.push_back(&c);
                }
            }
            if (valid.empty()) continue;

            const kpl::Guid src = list[0].source;
            const SourceOwner owner = query_source_owner(src);
            const Candidate* winner = nullptr;
            bool ambiguous = false;
            std::string first_name, second_name, why;

            if (owner.kind == SourceOwnerKind::Mod) {
                std::vector<const Candidate*> matches;
                for (const Candidate& c : list)
                    if (c.rec->mod == owner.mod) matches.push_back(&c);
                if (matches.size() == 1) {
                    winner = matches[0];
                } else if (matches.size() >= 2) {
                    ambiguous = true;
                    first_name = matches[0]->rec->name;
                    second_name = matches[1]->rec->name;
                    why = first_name + ".kbones and " + second_name + ".kbones claim the same model";
                }
                // matches.empty(): another mod without a strand route replaced the source model -> keep REST as-is.
            } else if (owner.kind == SourceOwnerKind::Game) {
                if (list.size() == 1) {
                    winner = &list[0];
                } else {
                    ambiguous = true;
                    first_name = list[0].rec->mod.empty() ? list[0].rec->name : list[0].rec->mod;
                    second_name = list[1].rec->mod.empty() ? list[1].rec->name : list[1].rec->mod;
                    why = list[0].rec->name + ".kbones and " + list[1].rec->name + ".kbones claim the same game model";
                }
            } else {
                // SourceOwnerKind::Unknown: kiln.assets cannot identify the served owner.
                if (list.size() > 1) {
                    ambiguous = true;
                    first_name = list[0].rec->mod.empty() ? list[0].rec->name : list[0].rec->mod;
                    second_name = list[1].rec->mod.empty() ? list[1].rec->name : list[1].rec->mod;
                    why = "cannot tell whether " + list[0].rec->name + ".kbones or " + list[1].rec->name +
                          ".kbones owns this model";
                }
            }

            if (winner && std::find(valid.begin(), valid.end(), winner) != valid.end()) {
                next->routes.push_back({winner->source, winner->companion, winner->rec->set_number, winner->rec->revision,
                                        winner->rec->name, winner->rec->mod, winner->rec->file});
            } else if (ambiguous) {
                conflicts.push_back({src, first_name, second_name, why});
            }
        }

        std::sort(next->routes.begin(), next->routes.end(),
                  [](const ResolvedRoute& a, const ResolvedRoute& b) { return guid_less(a.source, b.source); });

        std::lock_guard lock(mu_);
        if (ticket != epoch_) return dirty_;
        next->generation = ++generation_;
        const bool any_routes = !next->routes.empty();
        snapshot_ = std::move(next);
        has_routes_.store(any_routes, std::memory_order_release);
        if (needs_recheck) dirty_ = true;

        if (new_conflicts) {
            for (RouteConflict& c : conflicts) {
                const std::string dedup = guid_hex(c.source) + "|" + c.first_mod + "|" + c.second_mod;
                if (told_conflicts_.size() < kMaxLogEntries && told_conflicts_.insert(dedup).second)
                    new_conflicts->push_back(std::move(c));
            }
        }
        return needs_recheck;
    }

private:
    void update_flags_locked() {
        // Revoke the snapshot synchronously. A callback in a previous rebuild may still be
        // checking the old models outside this lock and must never republish them.
        ++epoch_;
        snapshot_.reset();
        has_routes_.store(false, std::memory_order_release);
        dirty_ = true;
        bool any = false;
        for (const auto& [owner, map] : owners_) {
            if (!map.empty()) {
                any = true;
                break;
            }
        }
        has_any_sets_.store(any, std::memory_order_release);
    }

    mutable std::mutex mu_;
    std::map<uint64_t, std::map<uint32_t, std::shared_ptr<const StrandSetRecord>>> owners_;
    std::shared_ptr<const RouteSnapshot> snapshot_;
    std::set<std::string> told_conflicts_;
    uint64_t revision_ = 0;
    uint64_t epoch_ = 0;
    uint64_t generation_ = 0;
    bool dirty_ = false;
    std::atomic<bool> has_any_sets_{false};
    std::atomic<bool> has_routes_{false};
};

// ---- Slot identity, input and handoff states ----

enum class SlotKind : uint8_t {
    GameSlot = 0,    // RenderEquipment slot 0..23
    PlacedPart = 1,  // body_places mod place id
};

struct SlotKey {
    SlotKind kind = SlotKind::GameSlot;
    uint32_t id = 0;
    auto operator<=>(const SlotKey&) const = default;
};

enum class SlotState : uint8_t {
    Rest = 0,      // No companion; original REST instance untouched.
    Loading = 1,   // Companion model loading and/or pose/first solved step not ready yet; original untouched.
    Switched = 2,  // Companion verified bound to solved pose & synced; companion holds intended views, original suppressed.
    Fallback = 3,  // Load/create/bind/solve failed or refused; companion removed, original restored, retry backed off.
};

struct BlendEntry {
    uint8_t shape[16]{};
    float weight = 0.0f;
};
// kiln-game-value: sigdb body/InstanceSetBlendShapes (each blend entry is {GUID 16 B, float weight 4 B})
static_assert(sizeof(BlendEntry) == sizeof(kbr::Blend), "BlendEntry must match body_regions_core Blend layout");

struct SlotInput {
    SlotKey key{};
    kpl::Guid source_model{};
    uint32_t orig_handle = 0;
    uint32_t colors[3]{};
    bool has_colors = true;       // false for preview records with colored == 0 (skip InstanceSetColor)
    uint32_t gradient = 0;
    uint32_t blend_count = 0;
    BlendEntry blends[kMaxBlends]{};
    uint32_t intended_views = 0;  // GameSlot: read from orig instance BEFORE hiding; PlacedPart: shown ? kAllViews : 0
    bool views_valid = false;     // false -> never hide original or switch
};

struct EntityInput {
    uint32_t entity = 0;
    uint32_t base_pose = 0;
    uint32_t blend_mask = 0;      // bit 0: kpl::kFemale
    kpl::Transform transform{};   // exact placement the game just used in render_equipment_models_ag2
    bool teleport = false;
    std::vector<SlotInput> slots; // all routed slots/parts plus any slot currently holding a companion on this entity
};

struct StepOptions {
    bool create_poses_inline = false;          // single-stage figure: create missing poses inside finish_slice
    bool use_explicit_dt = false;              // figure: use explicit_dt_s instead of stepDelta/steady clock
    double explicit_dt_s = 0.0;                // figure: uncapped seconds from preview/Update clock
    bool step_nothing = false;                 // figure: repeated/zero update time -> keep last() on new 102 joints without stepping
    bool force_jumped = false;                 // figure: backward time or discontinuity -> start_from_rest
    bool zero_wind = false;                    // figure: indoors -> wind {0, 0, 0} without reading world breeze
    bool have_finished_102 = false;            // figure: corroborated 102 finished joints from preview (+e8/+f0)
    const kop::Joint* finished_102 = nullptr;  // must match base_pose's stored 102 locals
    bool require_finished_match = false;       // figure: reject pose step unless finished_102 matches base_pose locals
    bool reset_motion_on_style_change = false; // figure: switching style GUID on same set starts solver from rest
};

// Diagnostic messages produced by Runtime for one-time logging in kiln.log.
struct LogMessage {
    bool is_warn = true;
    std::string text;
};

// Counters for tests and diagnostics.
struct Stats {
    uint64_t solver_steps = 0;
    double solver_seconds = 0.0;  // sum of the uncapped intervals delivered to successful solves
    uint64_t solver_skips_budget = 0;
    uint64_t solver_skips_distant = 0;
    uint64_t solver_skips_hidden = 0;
    uint64_t spring_steps = 0;  // of all springs of a character and set together
    uint64_t pose_submits = 0;
    uint64_t pose_releases = 0;
    uint64_t companions_created = 0;
    uint64_t companions_removed = 0;
    uint64_t emergency_recoveries = 0;
    size_t live_companions = 0;
    size_t live_poses = 0;
    size_t retiring_poses = 0;
    size_t cached_styles = 0;
};

// ---- Runtime (two-stage world strand handoff engine, completely game-free) ----
class Runtime {
public:
    explicit Runtime(int64_t budget_limit_us = ksm::kBudgetLimitUs) : budget_(budget_limit_us) {}

    // ---- Lightweight queries (thread-safe via atomics / published_mu_) ----

    bool active() const noexcept { return active_.load(std::memory_order_acquire); }
    bool pose_stage_wanted() const noexcept { return pose_stage_wanted_.load(std::memory_order_acquire); }
    bool has_entity(uint32_t entity) const noexcept { return !entities_.empty() && entities_.count(entity) != 0; }

    void try_again() {
        for (auto& [e, es] : entities_) {
            for (auto& [k, sr] : es.slots) {
                sr.load_again_pass = 0;
                sr.load_retry = 0;
                sr.load_failed = false;
            }
        }
        for (auto& [k, pe] : poses_) {
            pe.retry_at_pass = 0;
            pe.retry_in = kPoseRetrySteps;
        }
    }

    bool needs_pose_prepare(uint32_t entity) const {
        std::lock_guard lock(demand_mu_);
        return demanded_entities_.count(entity) != 0;
    }

    // Enumerates ready strand poses for `entity` (called by bone_layer.cpp via own_pose::own_poses).
    bool own_poses(uint32_t entity, kop::OwnPoseRef* out, uint32_t capacity, uint32_t* count) const {
        std::lock_guard lock(published_mu_);
        uint32_t n = 0;
        for (auto it = published_.lower_bound({entity, 0}); it != published_.end() && it->first.first == entity; ++it) {
            const PublishedPose& p = it->second;
            if (!p.pose || p.locals.empty() || !p.file) continue;
            if (out && n < capacity)
                out[n] = {it->first.second, p.pose, p.file->own(), p.file->set.parents.data(), p.file, p.file->set.flags()};
            ++n;
        }
        if (count) *count = n;
        return true;
    }

    // Computes KilnOwnBonesDrawn for a strand pose using its exact submitted locals AND captured Stage 2 world placement.
    bool drawn(uint32_t entity, uint32_t set_number, uint32_t joint, const uint16_t* player_parents,
               KilnOwnBonesDrawn* out) const {
        if (!player_parents || !out) return false;
        PublishedPose snap;
        {
            std::lock_guard lock(published_mu_);
            const auto it = published_.find({entity, set_number});
            if (it == published_.end() || !it->second.file || it->second.locals.empty()) return false;
            snap = it->second;
        }
        if (snap.locals.size() != kop::kGameJoints + snap.file->own() || joint >= snap.locals.size()) return false;

        kop::Drawn at{};
        kop::drawn_of(snap.locals, player_parents, snap.file->set.parents.data(), joint, &at);
        const kbc::Vec3 pos{at.position[0], at.position[1], at.position[2]};
        const kbc::Quat rot{at.rotation[0], at.rotation[1], at.rotation[2], at.rotation[3]};
        std::memcpy(out->local_position, at.local_position, sizeof out->local_position);
        std::memcpy(out->local_rotation, at.local_rotation, sizeof out->local_rotation);
        std::memcpy(out->local_scale, at.local_scale, sizeof out->local_scale);

        const kbc::Quat world_turn{snap.placement.turn[0], snap.placement.turn[1], snap.placement.turn[2],
                                   snap.placement.turn[3]};
        const kbc::Vec3 offset = kop::Table::rotate(
            world_turn,
            {pos.x * snap.placement.size[0], pos.y * snap.placement.size[1], pos.z * snap.placement.size[2]});
        out->position[0] = snap.placement.at[0] + offset.x;
        out->position[1] = snap.placement.at[1] + offset.y;
        out->position[2] = snap.placement.at[2] + offset.z;
        const kbc::Quat world_rot = kbc::normalized(kbc::mul(world_turn, rot));
        out->rotation[0] = world_rot.x;
        out->rotation[1] = world_rot.y;
        out->rotation[2] = world_rot.z;
        out->rotation[3] = world_rot.w;
        return true;
    }

    // ---- Stage 1: after update_animation_graph_pose_2 (client world thread) ----
    // Creates missing poses and prepares 102 finished joints + own rest/clips/shape/turns (from body(female).rest) with the
    // body's proportions, WITHOUT calling Submit. Springs and strands need the character's placement: stage 2. Never releases any pose whose dep_count > 0.
    // A set that no slot showed on its last visit gets no joints here: stage 2 makes them itself on the first visit that shows it.
    template <class PoseGame>
    void prepare_pose_entity(PoseGame& game, uint64_t session, uintptr_t scene, uint32_t entity, uint32_t base_pose,
                             const kop::Joint* finished_102, bool has_finished, int64_t now_ms,
                             std::vector<LogMessage>* logs = nullptr) {
        if (!session || !scene || session != session_ || scene != scene_ || game.faulted()) return;
        stale_pose_ticks_ = 0;
        const bool finished_ok = has_finished && valid_joints(finished_102, kop::kGameJoints);
        for (auto it = poses_.lower_bound({entity, 0}); it != poses_.end() && it->first.first == entity; ++it) {
            PoseEntry& pe = it->second;
            if (!pe.file || !pe.demanded) continue;
            if (!pe.pose_handle && pass_id_ >= pe.retry_at_pass) {
                const uint32_t created = game.create_pose(pe.file->set.skeleton, pe.file->set.cloth);
                if (game.faulted()) return;
                if (!created) {
                    pe.retry_at_pass = pass_id_ + pe.retry_in;
                    pe.retry_in = std::min(pe.retry_in * 2, kMaxPoseRetrySteps);
                    if (told_pose_refused_.size() < kMaxLogEntries && told_pose_refused_.insert(pe.set_number).second && logs) {
                        logs->push_back({true, "strands: the game made no pose for bone set " + pe.set_name +
                                                   ".kbones (no room or inaccessible skeleton). Showing the rest model and retrying."});
                    }
                    continue;
                }
                pe.pose_handle = created;
                pe.ready_in_scene = false;
                pe.retry_at_pass = 0;
                pe.retry_in = kPoseRetrySteps;
            }
            if (!finished_ok || pe.hidden) {
                pe.prepared.valid = false;
                continue;
            }
            const kst::Body& body = pe.file->body(pe.wanted_female);
            if (body.rest.size() != pe.file->own()) {
                pe.prepared.valid = false;
                continue;
            }
            if (build_input(game, entity, *pe.file, body, finished_102, now_ms, pe.prepared.full)) {
                pe.prepared.session = session;
                pe.prepared.scene = scene;
                pe.prepared.base_pose = base_pose;
                pe.prepared.set_revision = pe.wanted_revision;
                pe.prepared.female = pe.wanted_female;
                std::memcpy(pe.prepared.finished_102, finished_102, sizeof(pe.prepared.finished_102));
                pe.prepared.valid = true;
            } else {
                pe.prepared.valid = false;
            }
        }
        flush_retiring_poses(game, session, scene);
    }

    template <class PoseGame>
    void flush_retiring_poses(PoseGame& game, uint64_t session, uintptr_t scene) {
        if (!session || !scene || session != session_ || scene != scene_ || game.faulted()) return;
        std::erase_if(retiring_poses_, [&](const RetiringPose& rp) {
            if (game.faulted() || !rp.dep_handles.empty()) return false;
            if (rp.pose) {
                game.release_pose(rp.pose);
                ++stats_.pose_releases;
            }
            return true;
        });
        update_activity_flags();
    }

    // ---- Stage 2: after render_equipment_models_ag2 (client world thread), or single-stage preview/Update (figure) ----
    template <class Game>
    void finish_slice(Game& game, const RouteSnapshot* routes, uint64_t session, uintptr_t scene, const void* models_mgr,
                      uint64_t step, int64_t step_delta_ns, bool have_step_delta, uint32_t local_player,
                      const double* local_player_pos, const std::vector<EntityInput>& entities,
                      std::vector<LogMessage>* logs = nullptr, const StepOptions& opts = {}) {
        if (!session || !scene || game.faulted()) return;

        // 1. World or scene change: forget everything from the gone scene without calling into it.
        if (session != session_ || scene != scene_) {
            world_gone_internal(models_mgr_);
            session_ = session;
            scene_ = scene;
            models_mgr_ = models_mgr;
        } else if (models_mgr && !models_mgr_) {
            models_mgr_ = models_mgr;
        }
        if (cleanup_pending_) return;

        // A new catalog invalidates only the retired styles. Keeping the others preserves
        // solver history when an unrelated mod reloads or a new companion becomes ready.
        if (!routes) {
            styles_.clear();
            spring_styles_.clear();
            style_generation_ = 0;
        } else if (style_generation_ != routes->generation) {
            style_generation_ = routes->generation;
            std::set<std::pair<uint32_t, uint64_t>> revisions;
            for (const auto& r : routes->routes) revisions.emplace(r.set_number, r.set_revision);
            const auto gone = [&](const auto& row) {
                return !revisions.contains({row.first.set_number, row.first.set_revision});
            };
            std::erase_if(styles_, gone);
            std::erase_if(spring_styles_, gone);
        }

        // 2. Release leftover model refs that belong to the still-live model manager.
        release_leftover_models(game, models_mgr);
        if (game.faulted()) return;

        // 3. Record Stage 2 liveness for Pre watchdog.
        stale_pre_ticks_ = 0;
        stage2_seen_ = true;

        // 4. Pass boundary detection (never double-advance across slices; advance once per real >60 Hz frame even on
        //    repeated Pre step numbers; never sweep missing entities on a partial slice).
        const int64_t now_ns = game.clock_ns();
        bool is_new_pass = !pass_started_ || (step != pass_step_);
        if (!is_new_pass && now_ns > pass_start_ns_) {
            for (const EntityInput& ei : entities) {
                if (seen_in_pass_.count(ei.entity)) {
                    is_new_pass = true;
                    break;
                }
            }
        }
        if (is_new_pass) {
            if (pass_started_) {
                sweep_absent_entities(game);
                if (game.faulted() || cleanup_pending_) return;
            }
            ++pass_id_;
            double dt_s = 0.0;
            // Client stepDelta is this picture's elapsed time, even without a Pre.
            // Mixing in callback times would subtract the work done only on ticked
            // pictures. A missed Pre interval still needs the full time between visits.
            if (opts.use_explicit_dt) {
                dt_s = opts.explicit_dt_s;
            } else if (have_step_delta && step_delta_ns >= 0 &&
                       (!pass_started_ || step == pass_step_ || step == pass_step_ + 1)) {
                dt_s = static_cast<double>(step_delta_ns) * 1e-9;
            } else if (has_prev_pass_ns_ && now_ns >= prev_pass_ns_) {
                dt_s = static_cast<double>(now_ns - prev_pass_ns_) * 1e-9;
            }
            if (!std::isfinite(dt_s) || dt_s < 0.0) dt_s = 0.0;
            pass_dt_s_ = dt_s;
            world_time_s_ += dt_s;
            prev_pass_ns_ = now_ns;
            has_prev_pass_ns_ = true;
            pass_step_ = step;
            pass_start_ns_ = now_ns;
            pass_started_ = true;
            seen_in_pass_.clear();
            // Budget counts slices, so even a visible character can be many runs old
            // by the end of one pass. Prune by pose lifetime via forget() at both erases.
        }

        // 5. Per-entity slot reconciliation, model loading, and pose demand collection.
        struct WorkSlot {
            size_t entity_idx = 0;
            size_t slot_idx = 0;
            ResolvedRoute route{};
        };
        struct WorkPose {
            uint32_t entity = 0;
            uint32_t set_number = 0;
            size_t entity_idx = 0;
            ResolvedRoute route{};
            bool female = false;
            bool any_visible = false;
            bool style_changed = false;
            bool can_step = false;
            bool jumped = false;
            std::shared_ptr<const ksm::Style> style;
            ksm::Place world_place{};
            std::vector<kop::Joint> full_input;
            float thickness[kop::kGameJoints]{};
            bool has_thickness = false;
        };

        std::vector<WorkSlot> work_slots;
        std::map<std::pair<uint32_t, uint32_t>, size_t> work_pose_idx;
        std::vector<WorkPose> work_poses;
        std::vector<uint32_t> visited_entities;
        visited_entities.reserve(entities.size());

        // The worker has already rewritten every game slot in this slice, including hidden ones.
        // Clear the old suppression before ANY per-slot call that could abort the handoff.
        for (const EntityInput& ei : entities) {
            if (seen_in_pass_.contains(ei.entity)) continue;
            const auto it = entities_.find(ei.entity);
            if (it == entities_.end()) continue;
            for (auto& [key, sr] : it->second.slots)
                if (key.kind == SlotKind::GameSlot) sr.suppressed_views = 0;
            for (const SlotInput& si : ei.slots) {
                if (si.key.kind != SlotKind::PlacedPart) continue;
                const auto prev = it->second.slots.find(si.key);
                if (prev != it->second.slots.end() && si.views_valid)
                    prev->second.suppressed_views &= si.intended_views;
            }
        }

        for (size_t ei_idx = 0; ei_idx < entities.size(); ++ei_idx) {
            const EntityInput& ei = entities[ei_idx];
            if (!ei.entity) continue;
            // Same entity repeated in the same pass at the same instant: never step twice or re-read our own hiding.
            if (seen_in_pass_.count(ei.entity)) continue;
            seen_in_pass_.insert(ei.entity);
            visited_entities.push_back(ei.entity);

            const auto existing_ent = entities_.find(ei.entity);

            // Identify which incoming slots match a live route.
            std::set<SlotKey> routed_keys;
            std::map<SlotKey, const SlotInput*> input_by_key;
            bool any_routed = false;
            for (size_t si_idx = 0; si_idx < ei.slots.size(); ++si_idx) {
                const SlotInput& si = ei.slots[si_idx];
                input_by_key[si.key] = &si;
                const ResolvedRoute* rt = routes ? routes->find(si.source_model) : nullptr;
                if (rt && si.orig_handle != 0) {
                    routed_keys.insert(si.key);
                    work_slots.push_back({ei_idx, si_idx, *rt});
                    any_routed = true;
                }
            }

            if (!any_routed && existing_ent == entities_.end()) continue;

            EntityState& es = entities_[ei.entity];
            es.last_seen_pass = pass_id_;

            // Clean up any existing slot on this entity that is no longer routed (hat/hood/unequip/unload).
            for (auto it = es.slots.begin(); it != es.slots.end();) {
                if (routed_keys.count(it->first)) {
                    ++it;
                    continue;
                }
                SlotRecord& sr = it->second;
                // Restore original visibility for a placed part whose handle is still the same and wants to be shown.
                if (it->first.kind == SlotKind::PlacedPart && sr.suppressed_views != 0 && sr.orig_handle != 0) {
                    const auto cur = input_by_key.find(it->first);
                    if (cur != input_by_key.end() && cur->second->orig_handle == sr.orig_handle && cur->second->views_valid) {
                        const uint32_t restore = sr.suppressed_views & cur->second->intended_views;
                        if (restore) game.set_visibility(sr.orig_handle, restore, true);
                    } else if (cur == input_by_key.end()) {
                        // A failed row read can leave the same placed instance live, with
                        // the runner still caching it as shown. There is no game rewrite.
                        restore_suppressed(game, ei.entity, it->first, sr);
                    }
                }
                if (game.faulted()) return;
                if (!detach_and_remove_slot(game, sr)) return;
                it = es.slots.erase(it);
            }
            if (es.slots.empty() && !any_routed) {
                entities_.erase(ei.entity);
                continue;
            }
        }

        // Start/poll model loading and prepare PoseEntry demand for every routed slot.
        for (const WorkSlot& ws : work_slots) {
            if (game.faulted()) return;
            const EntityInput& ei = entities[ws.entity_idx];
            const SlotInput& si = ei.slots[ws.slot_idx];
            const bool female = (ei.blend_mask & kpl::kFemale) != 0;
            EntityState& es = entities_[ei.entity];
            SlotRecord& sr = es.slots[si.key];
            // A call can fault before the normal end-of-slice activity update. Keep Pre armed.
            active_.store(true, std::memory_order_release);

            // If original instance was replaced by the game / body_places, forget old suppression on the destroyed handle.
            if (sr.orig_handle != si.orig_handle) {
                sr.orig_handle = si.orig_handle;
                sr.suppressed_views = 0;
            }

            // If selection/variant/set/revision/body changed while holding a companion, remove the stale companion immediately
            // so the old style is NEVER shown through a changed selection.
            if (sr.comp_handle != 0 &&
                (sr.companion_model != ws.route.companion || sr.set_number != ws.route.set_number ||
                 sr.set_revision != ws.route.set_revision || sr.female != female)) {
                restore_placed_if_needed(game, si, sr);
                if (game.faulted()) return;
                if (!unbind_and_remove_companion(game, sr)) return;
            }

            // If target companion model changed, drop any previous in-flight load and reset backoff.
            bool slot_style_changed = false;
            if (sr.wanted_model != ws.route.companion || sr.wanted_revision != ws.route.set_revision) {
                if (!sr.wanted_model.zero() && sr.wanted_model != ws.route.companion) slot_style_changed = true;
                release_held_model(game, sr);
                if (game.faulted()) return;
                sr.wanted_model = ws.route.companion;
                sr.wanted_revision = ws.route.set_revision;
                sr.load_again_pass = 0;
                sr.load_retry = 0;
                sr.load_failed = false;
                if (sr.comp_handle == 0) sr.state = SlotState::Loading;
            }

            // Poll / initiate companion model loading when no companion instance exists yet.
            if (sr.comp_handle == 0) {
                poll_companion_load(game, sr, ws.route, logs);
                if (game.faulted()) return;
            }

            // Register demand for (entity, set_number).
            const auto pkey = std::make_pair(ei.entity, ws.route.set_number);
            auto pit = work_pose_idx.find(pkey);
            if (pit == work_pose_idx.end()) {
                const size_t idx = work_poses.size();
                work_pose_idx[pkey] = idx;
                WorkPose wp{};
                wp.entity = ei.entity;
                wp.set_number = ws.route.set_number;
                wp.entity_idx = ws.entity_idx;
                wp.route = ws.route;
                wp.female = female;
                wp.any_visible = si.views_valid && si.intended_views != 0;
                wp.style_changed = slot_style_changed;
                work_poses.push_back(std::move(wp));
            } else {
                work_poses[pit->second].any_visible |= (si.views_valid && si.intended_views != 0);
                work_poses[pit->second].style_changed |= slot_style_changed;
            }
        }

        // 6. Prepare poses, run ksm::Budget once per distinct (entity, set), submit once, verify stored locals,
        //    publish Drawn with exact Stage 2 placement, and publish thickness before first visible use.
        ksm::PlayerRest player_rest{};
        const bool have_player_rest = game.player_rest(&player_rest);
        float wind_mps[3]{0.0f, 0.0f, 0.0f};
        if (!work_poses.empty() && !opts.zero_wind) game.world_wind(wind_mps);

        std::vector<ksm::BudgetCandidate> candidates;
        candidates.reserve(work_poses.size());
        std::map<uint64_t, size_t> candidate_to_work;
        std::vector<size_t> direct_work;  // submitted without a solver step: no strands, or strands held as they were

        for (size_t wi = 0; wi < work_poses.size(); ++wi) {
            if (game.faulted()) return;
            WorkPose& wp = work_poses[wi];
            const EntityInput& ei = entities[wp.entity_idx];
            const auto pkey = std::make_pair(wp.entity, wp.set_number);
            PoseEntry& pe = poses_[pkey];
            pe.entity = wp.entity;
            pe.set_number = wp.set_number;
            pe.set_name = wp.route.set_name;
            pe.demanded = true;
            pe.demanded_pass = pass_id_;
            pe.wanted_revision = wp.route.set_revision;
            pe.wanted_female = wp.female;
            pe.solved_this_pass = false;
            pe.pending_jump |= ei.teleport;
            pe.springs.jumped |= ei.teleport;
            // Latch a figure discontinuity even when this update has no usable joint span.
            // Discard only time from before the discontinuity, never a later scheduler skip.
            if (opts.force_jumped || (opts.reset_motion_on_style_change && wp.style_changed)) {
                pe.pending_jump = true;
                pe.springs.jumped = true;
                pe.has_last_visit_time = false;
                budget_.reset_pending(budget_key(wp.entity, wp.set_number));
            }
            // Consume even when hidden or refused. Identical player joints do not prove that
            // clips, turns and their sample time still match on a later visit.
            const bool prepared_this_visit = std::exchange(pe.prepared.valid, false);

            // If the set file reloaded (new revision), retire the old pose (never releasing while companions remain bound).
            if (pe.file && pe.pose_handle != 0 && pe.file_revision != wp.route.set_revision) {
                retire_pose_entry(game, pe);
                if (game.faulted()) return;
            }
            pe.file = wp.route.file;
            pe.file_revision = wp.route.set_revision;

            // Skip solver work when all slots using this pose are currently hidden (e.g. first person / Hide).
            pe.hidden = !wp.any_visible;
            if (pe.hidden) {
                ++stats_.solver_skips_hidden;
                continue;
            }
            const bool strands = pe.file->has_strands;
            if (!valid_transform(ei.transform) || !ei.base_pose || (strands && !have_player_rest)) continue;

            // Build or fetch cached immutable Style for (set_number, set_revision, female). Only strands have one.
            if (strands) {
                std::string refusal;
                wp.style = get_or_make_style(wp.route, wp.female, player_rest, &refusal);
                if (!refusal.empty() && logs) logs->push_back({true, std::move(refusal)});
                if (!wp.style) continue;
            }

            // Pose must exist (Stage 1 in world, or created inline in single-stage figure mode) and have initialized storage.
            if (!pe.pose_handle && opts.create_poses_inline && pass_id_ >= pe.retry_at_pass) {
                if constexpr (requires { game.create_pose(pe.file->set.skeleton, pe.file->set.cloth); }) {
                    const uint32_t created = game.create_pose(pe.file->set.skeleton, pe.file->set.cloth);
                    if (game.faulted()) return;
                    if (!created) {
                        pe.retry_at_pass = pass_id_ + pe.retry_in;
                        pe.retry_in = std::min(pe.retry_in * 2, kMaxPoseRetrySteps);
                        if (told_pose_refused_.size() < kMaxLogEntries && told_pose_refused_.insert(pe.set_number).second && logs) {
                            logs->push_back({true, "strands: the game made no pose for bone set " + pe.set_name +
                                                       " (no room, or a skeleton it can't open): showing rest model; Kiln keeps trying"});
                        }
                        continue;
                    }
                    pe.pose_handle = created;
                    pe.ready_in_scene = false;
                    pe.retry_at_pass = 0;
                    pe.retry_in = kPoseRetrySteps;
                }
            }
            if (!pe.pose_handle) continue;
            const uint32_t total_joints = kop::kGameJoints + pe.file->own();
            verify_buf_.resize(total_joints);
            if (!game.read_pose_locals(pe.pose_handle, verify_buf_.data(), total_joints)) {
                if (game.faulted()) return;
                // If it was previously initialized and vanished (stale handle), retire and wait for Stage 1 to recreate.
                if (pe.ready_in_scene) {
                    retire_pose_entry(game, pe);
                    if (game.faulted()) return;
                }
                continue;
            }
            pe.ready_in_scene = true;

            // Read and validate the base pose's current 102 locals.
            kop::Joint base_102[kop::kGameJoints]{};
            if (!game.read_pose_locals(ei.base_pose, base_102, kop::kGameJoints)) {
                if (game.faulted()) return;
                continue;
            }
            if (!valid_joints(base_102, kop::kGameJoints)) continue;
            if (opts.require_finished_match) {
                if (!opts.have_finished_102 || !opts.finished_102 ||
                    !valid_joints(opts.finished_102, kop::kGameJoints) ||
                    std::memcmp(opts.finished_102, base_102, sizeof(base_102)) != 0) {
                    continue;
                }
            }

            // Corroborate Stage 1's prepared input against base_102, or build directly when Stage 1 was skipped / body changed.
            const bool prepared_matches =
                prepared_this_visit && pe.prepared.session == session_ && pe.prepared.scene == scene_ &&
                pe.prepared.base_pose == ei.base_pose && pe.prepared.set_revision == wp.route.set_revision &&
                pe.prepared.female == wp.female && pe.prepared.full.size() == total_joints &&
                std::memcmp(pe.prepared.finished_102, base_102, sizeof(base_102)) == 0;
            if (prepared_matches) {
                wp.full_input = pe.prepared.full;
            } else {
                const kst::Body& body = pe.file->body(wp.female);
                if (body.rest.size() != pe.file->own() ||
                    !build_input(game, wp.entity, *pe.file, body, base_102, game.clock_ms(), wp.full_input))
                    continue;
            }

            wp.world_place = place_of_transform(ei.transform);
            wp.has_thickness = game.entity_thickness(wp.entity, wp.thickness);

            // Detect discontinuity triggers (ONLY: new world/char/set/revision/female/base_pose, body size change, teleport).
            const uint64_t bid = budget_key(wp.entity, wp.set_number);
            const bool need_new_motion = (strands && (!pe.motion.valid() || pe.motion.style() != wp.style)) ||
                                         pe.motion_revision != wp.route.set_revision || pe.motion_female != wp.female ||
                                         pe.base_pose != ei.base_pose;
            if (need_new_motion) {
                pe.motion = strands ? ksm::Motion(wp.style) : ksm::Motion{};
                pe.motion_revision = wp.route.set_revision;
                pe.motion_female = wp.female;
                pe.base_pose = ei.base_pose;
                pe.solved_once = false;
                pe.has_last_world_size = false;
                pe.has_last_visit_time = false;
                budget_.reset_pending(bid);
                pe.springs.jumped = true;
                if (strands && !pe.motion.valid()) continue;
                wp.jumped = true;
            }
            if (pe.has_last_world_size) {
                for (int axis = 0; axis < 3; ++axis) {
                    if (std::fabs(wp.world_place.size[axis] - pe.last_world_size[axis]) > 1e-4f) {
                        wp.jumped = true;
                        break;
                    }
                }
            }
            pe.pending_jump |= wp.jumped;
            wp.jumped = pe.pending_jump;
            auto springs = get_or_make_springs(game, wp.route, wp.female, logs);
            if (pe.springs.motion.style() != springs) pe.springs = SpringState{ksp::Motion(std::move(springs))};

            if (opts.step_nothing) {
                if (pe.springs.jumped) pe.springs.motion.start_from_rest();
                pe.springs.motion.last(wp.full_input.data() + kop::kGameJoints);
                if (!strands) {
                    direct_work.push_back(wi);
                } else if (wp.jumped) {
                    pe.motion.start_from_rest();
                    pe.solved_once = false;
                } else if (pe.solved_once && pe.motion.has_last()) {
                    direct_work.push_back(wi);
                }
                continue;
            }

            // Both clocks accumulate whole passes. A rejected pose or repeated preview
            // timestamp must not consume time that has not yet reached the scheduler.
            double visit_dt = pe.has_last_visit_time ? (world_time_s_ - pe.last_visit_time_s) : pass_dt_s_;
            if (!std::isfinite(visit_dt) || visit_dt < 0.0) visit_dt = 0.0;
            pe.last_visit_time_s = world_time_s_;
            pe.has_last_visit_time = true;

            // Layer 6, the springs, whatever else the set has: wp.full_input was layers 1 to 5 of this visit (rest, clips, shape,
            // turns, proportions). It is what the strands step on and what a set without strands submits.
            if (pe.springs.motion.valid())
                step_springs(game, pe, wp.world_place, visit_dt, wind_mps, wp.has_thickness ? wp.thickness : nullptr, wp.full_input);

            if (!strands) {
                direct_work.push_back(wi);
                continue;
            }

            bool distant = false;
            const bool own_player = (local_player != 0 && wp.entity == local_player);
            if (!own_player && local_player_pos) {
                const double dx = wp.world_place.at[0] - local_player_pos[0];
                const double dy = wp.world_place.at[1] - local_player_pos[1];
                const double dz = wp.world_place.at[2] - local_player_pos[2];
                distant = (dx * dx + dy * dy + dz * dz) > (kDistantMeters * kDistantMeters);
            }

            wp.can_step = true;
            candidate_to_work[bid] = wi;
            candidates.push_back({bid, own_player, distant, visit_dt});
        }

        if (!candidates.empty() || !direct_work.empty()) {
            const auto submit_and_publish = [&](WorkPose& wp, PoseEntry& pe, const std::vector<kop::Joint>& full_out) -> bool {
                const uint32_t total_joints = kop::kGameJoints + pe.file->own();
                if (!valid_pose_of(*pe.file, full_out)) return false;
                game.submit_pose(pe.pose_handle, full_out.data(), total_joints);
                ++stats_.pose_submits;
                if (game.faulted()) return false;

                verify_buf_.resize(total_joints);
                if (!game.read_pose_locals(pe.pose_handle, verify_buf_.data(), total_joints)) return false;
                if (std::memcmp(verify_buf_.data(), full_out.data(), static_cast<size_t>(total_joints) * sizeof(kop::Joint)) != 0)
                    return false;

                pe.solved_once = true;
                pe.solved_this_pass = true;
                pe.last_pass_id = pass_id_;
                for (int axis = 0; axis < 3; ++axis) pe.last_world_size[axis] = wp.world_place.size[axis];
                pe.has_last_world_size = true;

                // Publish Drawn with the exact submitted locals AND exact Stage 2 placement.
                {
                    std::lock_guard lock(published_mu_);
                    PublishedPose& pub = published_[{wp.entity, wp.set_number}];
                    pub.pose = pe.pose_handle;
                    pub.file = pe.file;
                    pub.locals = full_out;
                    pub.placement = wp.world_place;
                }
                // Publish thickness for this pose's locals BEFORE first visible use.
                game.publish_pose_thickness(wp.entity, pe.pose_handle, total_joints, pe.file->set.parents.data(),
                                            pe.file->set.flags(), pe.file, step);
                return !game.faulted();
            };

            for (size_t wi : direct_work) {
                if (game.faulted()) return;
                WorkPose& wp = work_poses[wi];
                PoseEntry& pe = poses_[{wp.entity, wp.set_number}];
                if (!pe.file->has_strands) {
                    if (submit_and_publish(wp, pe, wp.full_input)) pe.pending_jump = false;
                    continue;
                }
                last_strands(pe, wp.full_input);
                (void)submit_and_publish(wp, pe, full_out_);
            }
            if (game.faulted()) return;

            if (!candidates.empty()) {
                const auto summary = budget_.run(
                    candidates, [&] { return game.clock_ns(); },
                    [&](uint64_t bid, double real_seconds) {
                        if (game.faulted()) return;
                        WorkPose& wp = work_poses[candidate_to_work[bid]];
                        PoseEntry& pe = poses_[{wp.entity, wp.set_number}];
                        if (!scratch_.reserve(*wp.style)) return;

                        const uint32_t own = pe.file->own();
                        own_out_.resize(own);
                        ksm::Frame frame{};
                        frame.seconds = real_seconds;
                        frame.pose = wp.full_input.data();
                        frame.count = kop::kGameJoints + own;
                        frame.world = wp.world_place;
                        frame.wind[0] = wind_mps[0], frame.wind[1] = wind_mps[1], frame.wind[2] = wind_mps[2];
                        frame.thickness = wp.has_thickness ? wp.thickness : nullptr;
                        frame.female = wp.female;
                        frame.jumped = wp.jumped;

                        if (!pe.motion.step(frame, own_out_.data(), scratch_)) return;
                        if (!pe.motion.has_last()) return;  // wait for a real dt > 0 solved step before handing off
                        pe.pending_jump = false;
                        ++stats_.solver_steps;
                        stats_.solver_seconds += real_seconds;

                        full_out_ = wp.full_input;
                        std::memcpy(full_out_.data() + kop::kGameJoints, own_out_.data(),
                                    static_cast<size_t>(own) * sizeof(kop::Joint));
                        (void)submit_and_publish(wp, pe, full_out_);
                    },
                    [&](uint64_t bid) {
                        if (game.faulted()) return;
                        WorkPose& wp = work_poses[candidate_to_work[bid]];
                        PoseEntry& pe = poses_[{wp.entity, wp.set_number}];
                        // Out of time / distant skip: show last() on the NEW 102 joints, NEVER rest in the middle of movement.
                        // Never hand off before a first solved step or across a discontinuity jump.
                        if (!pe.solved_once || !pe.motion.has_last() || wp.jumped) return;
                        last_strands(pe, wp.full_input);
                        (void)submit_and_publish(wp, pe, full_out_);
                    });
                stats_.solver_skips_budget += summary.skipped_budget;
                stats_.solver_skips_distant += summary.skipped_distant;
                if (game.faulted()) return;
            }
        }

        // 7. Companion instance creation, appearance copying every visit, and atomic visibility handoff.
        for (const WorkSlot& ws : work_slots) {
            if (game.faulted()) return;
            const EntityInput& ei = entities[ws.entity_idx];
            const SlotInput& si = ei.slots[ws.slot_idx];
            const bool female = (ei.blend_mask & kpl::kFemale) != 0;
            EntityState& es = entities_[ei.entity];
            SlotRecord& sr = es.slots[si.key];
            PoseEntry& pe = poses_[{ei.entity, ws.route.set_number}];

            // Invalid views read: never hide original or show companion.
            if (!si.views_valid) {
                if (sr.comp_handle != 0) {
                    if (!unbind_and_remove_companion(game, sr)) return;
                }
                sr.suppressed_views = 0;
                sr.state = SlotState::Fallback;
                continue;
            }

            // Game wants this slot hidden (first person, Hide, helmet hides hair, etc.): hide companion, don't touch original.
            if (si.intended_views == 0) {
                if (sr.comp_handle != 0) {
                    game.set_visibility(sr.comp_handle, kAllViews, false);
                    if (game.faulted()) return;
                    if (!views_match(game, sr.comp_handle, 0)) {
                        if (game.faulted() || !unbind_and_remove_companion(game, sr)) return;
                        fail_companion_load(sr, ws.route, logs, "could not be hidden");
                    }
                }
                sr.suppressed_views = 0;
                continue;
            }

            // Pose not solved & verified for this pass: show original REST model.
            if (!pe.pose_handle || !pe.ready_in_scene || !pe.solved_once || !pe.solved_this_pass) {
                if (sr.comp_handle != 0) {
                    restore_placed_if_needed(game, si, sr);
                    if (game.faulted()) return;
                    if (!unbind_and_remove_companion(game, sr)) return;
                }
                sr.suppressed_views = 0;
                sr.state = sr.load_failed ? SlotState::Fallback : SlotState::Loading;
                continue;
            }

            // Recheck the full generation and bind before hiding a fresh original, and recreate if a preview
            // slot's colour flag cleared. The scene can discard a companion between visits without changing
            // the selected model or the character's pose.
            uint32_t current_pose = 0;
            if (sr.comp_handle != 0 &&
                (sr.bound_pose != pe.pose_handle || (sr.had_colors && !si.has_colors) ||
                 !game.read_instance_pose(sr.comp_handle, &current_pose) || current_pose != pe.pose_handle)) {
                if (game.faulted()) return;
                restore_placed_if_needed(game, si, sr);
                if (game.faulted()) return;
                if (!unbind_and_remove_companion(game, sr)) return;
                // Re-acquire model for immediate creation if needed.
                poll_companion_load(game, sr, ws.route, logs);
                if (game.faulted()) return;
            }

            // Create companion instance once the companion model is loaded and creation budget allows.
            if (sr.comp_handle == 0) {
                if (!sr.model_is_ready || pass_id_ < sr.load_again_pass) {
                    restore_placed_if_needed(game, si, sr);
                    sr.state = sr.load_failed ? SlotState::Fallback : SlotState::Loading;
                    continue;
                }
                if (!game.may_make()) {
                    restore_placed_if_needed(game, si, sr);
                    sr.state = SlotState::Loading;
                    continue;
                }
                // Always create at the character's current transform (never at world origin).
                const uint32_t h = game.create_instance(ws.route.companion, &ei.transform);
                if (game.faulted()) return;
                if (!h) {
                    fail_companion_load(sr, ws.route, logs, "was refused by the renderer");
                    restore_placed_if_needed(game, si, sr);
                    continue;
                }
                ++stats_.companions_created;
                // Own the instance before the first fallible call. Bind can fault AFTER linking it.
                sr.comp_handle = h;
                sr.bound_pose = pe.pose_handle;
                add_pose_dep(pe, h);
                // Keep hidden until bind + appearance are verified.
                game.set_visibility(h, kAllViews, false);
                if (game.faulted()) return;
                game.bind_pose(h, pe.pose_handle);
                if (game.faulted()) return;

                uint32_t actual_pose = 0;
                const bool bound_ok = game.read_instance_pose(h, &actual_pose) && actual_pose == pe.pose_handle;
                if (game.faulted()) return;
                if (!bound_ok) {
                    if (!unbind_and_remove_companion(game, sr)) return;
                    fail_companion_load(sr, ws.route, logs, "did not bind to the requested pose");
                    restore_placed_if_needed(game, si, sr);
                    continue;
                }

                release_held_model(game, sr);  // the live instance now owns its reference
                if (game.faulted()) return;
                sr.companion_model = ws.route.companion;
                sr.load_retry = sr.load_again_pass = 0;
                sr.load_failed = false;
                sr.set_number = ws.route.set_number;
                sr.set_revision = ws.route.set_revision;
                sr.female = female;
                sr.had_colors = false;
                sr.had_gradient = false;
                sr.had_blends = false;
            }

            // Copy full appearance every visit after the game wrote it.
            game.place_instance(sr.comp_handle, &ei.transform, ei.teleport);
            if (game.faulted()) return;
            if (si.has_colors) {
                for (uint32_t ci = 0; ci < 3; ++ci) {
                    game.set_color(sr.comp_handle, ci, si.colors[ci]);
                    if (game.faulted()) return;
                }
                sr.had_colors = true;
            }
            if (si.gradient != 0 || sr.had_gradient) {
                game.set_gradient(sr.comp_handle, si.gradient);
                if (game.faulted()) return;
                sr.had_gradient = (si.gradient != 0);
            }
            const uint32_t bc = std::min(si.blend_count, kMaxBlends);
            if (bc > 0 || sr.had_blends) {
                game.set_blends(sr.comp_handle, si.blends, bc);
                if (game.faulted()) return;
                sr.had_blends = (bc > 0);
            }

            // Atomic visibility handoff in the same visit: show companion with exact intended views, then hide original.
            const uint32_t clear_views = ~si.intended_views;
            if (clear_views != 0) {
                game.set_visibility(sr.comp_handle, clear_views, false);
                if (game.faulted()) return;
            }
            game.set_visibility(sr.comp_handle, si.intended_views, true);
            if (game.faulted()) return;
            // Both visibility calls return void. Do not hide a working original until
            // its replacement is visible, and roll back if the original stays visible.
            bool switched = views_match(game, sr.comp_handle, si.intended_views);
            if (switched) {
                sr.orig_handle = si.orig_handle;
                sr.suppressed_views = si.intended_views;
                game.set_visibility(si.orig_handle, si.intended_views, false);
                if (game.faulted()) return;
                switched = views_match(game, si.orig_handle, 0);
            }
            if (!switched) {
                if (game.faulted()) return;
                restore_suppressed(game, ei.entity, si.key, sr);
                if (game.faulted() || !unbind_and_remove_companion(game, sr)) return;
                fail_companion_load(sr, ws.route, logs, "could not take over the slot's views");
                continue;
            }
            sr.state = SlotState::Switched;
        }

        // 8. Retire undemanded poses on visited entities (and any aged-out poses), releasing only when dep_handles is empty.
        for (uint32_t entity : visited_entities) {
            for (auto it = poses_.lower_bound({entity, 0}); it != poses_.end() && it->first.first == entity;) {
                PoseEntry& pe = it->second;
                if (pe.demanded_pass == pass_id_) {
                    ++it;
                    continue;
                }
                pe.demanded = false;
                retire_pose_entry(game, pe);
                if (game.faulted()) return;
                budget_.forget(budget_key(pe.entity, pe.set_number));
                it = poses_.erase(it);
            }
        }
        flush_retiring_poses(game, session_, scene_);
        refresh_demanded_entities();
        update_activity_flags();
    }

    // ---- Independent Client Pre Watchdog & Emergency Recovery ----

    // Called from Client Pre on every tick while strands are active or live.
    // Returns true when Pre must immediately run emergency_recover() to restore originals and remove companions.
    bool pre_check(uint64_t session, uint64_t pre_step, bool stage1_healthy, bool stage2_healthy) {
        if (session != session_) {
            world_gone_internal(models_mgr_);
            session_ = session;
            scene_ = 0;
            has_pre_step_ = false;
            last_pre_step_ = 0;
            stale_pre_ticks_ = 0;
            return false;
        }
        const bool advanced = !has_pre_step_ || pre_step != last_pre_step_;
        has_pre_step_ = true;
        last_pre_step_ = pre_step;
        if (cleanup_pending_) return true;
        if (!has_live_resources()) {
            stale_pre_ticks_ = stale_pose_ticks_ = 0;
            return false;
        }
        if (!stage1_healthy || !stage2_healthy) return true;
        if (stage2_seen_ && advanced) {
            ++stale_pre_ticks_;
            if (stale_pre_ticks_ >= kStalePreSteps) return true;
            if (pose_stage_wanted() && ++stale_pose_ticks_ >= kStalePreSteps) return true;
        }
        return false;
    }

    // Independent way out on the client world thread (Client Pre): restores every live suppressed original, unbinds and
    // removes every companion, releases held model refs, and releases every pose with empty dependency list.
    template <class Game>
    void emergency_recover(Game& game, uint64_t session, uintptr_t scene) {
        ++stats_.emergency_recoveries;
        if (!session || !scene || session != session_ || scene != scene_) {
            world_gone_internal(models_mgr_);
            return;
        }
        // A refused removal keeps its slot and dependency for the next live Pre.
        cleanup_pending_ = true;
        if (game.faulted()) return;
        // Step 1: restore suppressed originals that are still alive in the renderer.
        for (auto& [entity, es] : entities_) {
            for (auto& [key, sr] : es.slots) {
                if (game.faulted()) break;
                restore_suppressed(game, entity, key, sr);
                if (game.faulted()) return;
            }
        }
        // Step 2: unbind every companion from its pose, then remove it; release held model refs.
        for (auto& [entity, es] : entities_) {
            for (auto& [key, sr] : es.slots) {
                if (!detach_and_remove_slot(game, sr)) return;
            }
        }
        // Step 3: retire all active poses and release every pose whose dependency list is empty.
        if (!game.faulted()) {
            for (auto& [pkey, pe] : poses_) {
                if (game.faulted()) break;
                retire_pose_entry(game, pe);
            }
            flush_retiring_poses(game, session, scene);
        }
        // Step 4: release any leftover model refs for this manager.
        if (!game.faulted() && models_mgr_) {
            for (const auto& [model, mgr] : leftover_models_) {
                if (game.faulted()) break;
                if (mgr == models_mgr_) game.release_model(model);
            }
            leftover_models_.clear();
        }
        if (game.faulted()) return;
        cleanup_pending_ = false;
        entities_.clear();
        poses_.clear();
        styles_.clear();
        spring_styles_.clear();
        retiring_poses_.clear();
        seen_in_pass_.clear();
        pass_started_ = false;
        stage2_seen_ = false;
        stale_pre_ticks_ = stale_pose_ticks_ = 0;
        budget_.clear();
        {
            std::lock_guard lock(published_mu_);
            published_.clear();
        }
        refresh_demanded_entities();
        update_activity_flags();
    }

    // World is gone or unloading off-world: forget all scene handles/poses without calling into the gone scene.
    void world_gone() { world_gone_internal(models_mgr_); }

    template <class Game>
    void release_leftover_models(Game& game, const void* models_mgr) {
        if (!models_mgr || leftover_models_.empty() || game.faulted()) return;
        for (const auto& [model, mgr] : leftover_models_) {
            if (game.faulted()) break;
            if (mgr == models_mgr) game.release_model(model);
        }
        leftover_models_.clear();
        update_activity_flags();
    }

    void clear_style_cache() {
        styles_.clear();
        spring_styles_.clear();
    }

    // Preview updates have no world Pre watchdog. Retry on the next matched live BEFORE.
    void request_cleanup() { cleanup_pending_ = true; }
    bool cleanup_pending() const { return cleanup_pending_; }

    // Inspection helpers for tests.
    SlotState slot_state(uint32_t entity, SlotKey key) const {
        const auto ei = entities_.find(entity);
        if (ei == entities_.end()) return SlotState::Rest;
        const auto si = ei->second.slots.find(key);
        return si == ei->second.slots.end() ? SlotState::Rest : si->second.state;
    }

    uint32_t companion_handle(uint32_t entity, SlotKey key) const {
        const auto ei = entities_.find(entity);
        if (ei == entities_.end()) return 0;
        const auto si = ei->second.slots.find(key);
        return si == ei->second.slots.end() ? 0 : si->second.comp_handle;
    }

    uint32_t pose_handle(uint32_t entity, uint32_t set_number) const {
        const auto it = poses_.find({entity, set_number});
        return it == poses_.end() ? 0 : it->second.pose_handle;
    }

    uint32_t pose_dep_count(uint32_t pose) const {
        if (!pose) return 0;
        for (const auto& [k, pe] : poses_)
            if (pe.pose_handle == pose) return static_cast<uint32_t>(pe.dep_handles.size());
        for (const RetiringPose& rp : retiring_poses_)
            if (rp.pose == pose) return static_cast<uint32_t>(rp.dep_handles.size());
        return 0;
    }

    Stats stats() const {
        Stats s = stats_;
        s.live_companions = 0;
        for (const auto& [e, es] : entities_)
            for (const auto& [k, sr] : es.slots) s.live_companions += (sr.comp_handle != 0);
        s.live_poses = 0;
        for (const auto& [k, pe] : poses_) s.live_poses += (pe.pose_handle != 0);
        s.retiring_poses = retiring_poses_.size();
        s.cached_styles = styles_.size();
        return s;
    }

    bool has_live_resources() const {
        for (const auto& [e, es] : entities_)
            for (const auto& [k, sr] : es.slots)
                if (sr.comp_handle != 0 || sr.suppressed_views != 0 || sr.held_model != nullptr) return true;
        for (const auto& [k, pe] : poses_)
            if (pe.pose_handle != 0) return true;
        return !retiring_poses_.empty() || !leftover_models_.empty();
    }

private:
    struct PreparedPose {
        bool valid = false;
        uint64_t session = 0;
        uintptr_t scene = 0;
        uint32_t base_pose = 0;
        uint64_t set_revision = 0;
        bool female = false;
        kop::Joint finished_102[kop::kGameJoints]{};
        std::vector<kop::Joint> full;
    };

    // The springs of one character and set. They wait for no budget, so what they start from rest for is kept apart from the
    // strands'.
    struct SpringState {
        ksp::Motion motion{};
        bool jumped = false;  // carried through a hidden slot or a late pose, like pending_jump
        // What moves a bone without being a movement, as of the last step: the character's shape and proportions.
        std::vector<kop::ShapeRow> shape{};
        kbl::Sizes sizes{};
        uint32_t settling = 0;  // steps in which the pose may still follow a change of the two
        uint64_t look = 0;
        // How mods tune them, one per spring (empty: as cooked), as of the table's number `tuned`.
        std::vector<kop::SpringTuning> tunings{};
        uint32_t tuned = 0;
    };

    struct PoseEntry {
        uint32_t entity = 0;
        uint32_t set_number = 0;
        std::string set_name;
        std::shared_ptr<const kst::File> file;
        uint64_t file_revision = 0;
        uint64_t wanted_revision = 0;
        bool wanted_female = false;
        bool demanded = false;
        bool hidden = false;  // no slot showed it on its last visit: stage 1 has nothing to prepare
        uint64_t demanded_pass = 0;

        uint32_t pose_handle = 0;
        bool ready_in_scene = false;
        uint64_t retry_at_pass = 0;
        uint64_t retry_in = kPoseRetrySteps;
        std::vector<uint32_t> dep_handles;  // explicit list of companion handles currently bound to pose_handle

        uint32_t base_pose = 0;
        uint64_t motion_revision = 0;
        bool motion_female = false;
        ksm::Motion motion;
        bool solved_once = false;
        bool solved_this_pass = false;
        bool pending_jump = false;  // carried through a hidden slot, late pose or scheduling skip
        uint64_t last_pass_id = 0;
        bool has_last_world_size = false;
        float last_world_size[3]{1.0f, 1.0f, 1.0f};
        bool has_last_visit_time = false;
        double last_visit_time_s = 0.0;
        SpringState springs;

        PreparedPose prepared;
    };

    struct RetiringPose {
        uint32_t pose = 0;
        std::vector<uint32_t> dep_handles;
    };

    struct SlotRecord {
        SlotState state = SlotState::Rest;
        uint32_t orig_handle = 0;
        uint32_t suppressed_views = 0;

        uint32_t comp_handle = 0;
        uint32_t bound_pose = 0;
        kpl::Guid companion_model{};
        uint32_t set_number = 0;
        uint64_t set_revision = 0;
        bool female = false;
        bool had_colors = false;
        bool had_gradient = false;
        bool had_blends = false;

        kpl::Guid wanted_model{};
        uint64_t wanted_revision = 0;
        const void* held_model = nullptr;
        bool model_is_ready = false;
        bool load_failed = false;
        uint64_t load_waiting_pass = 0;
        uint64_t load_again_pass = 0;
        uint64_t load_retry = 0;
    };

    struct EntityState {
        uint64_t last_seen_pass = 0;
        std::map<SlotKey, SlotRecord> slots;
    };

    struct PublishedPose {
        uint32_t pose = 0;
        std::shared_ptr<const kst::File> file;
        std::vector<kop::Joint> locals;
        ksm::Place placement{};
    };

    struct StyleKey {
        uint32_t set_number = 0;
        uint64_t set_revision = 0;
        bool female = false;
        auto operator<=>(const StyleKey&) const = default;
    };

    static uint64_t budget_key(uint32_t entity, uint32_t set_number) noexcept {
        return (static_cast<uint64_t>(entity) << 32) | static_cast<uint64_t>(set_number);
    }

    std::shared_ptr<const ksm::Style> get_or_make_style(const ResolvedRoute& route, bool female,
                                                        const ksm::PlayerRest& rest, std::string* refusal_out) {
        const StyleKey sk{route.set_number, route.set_revision, female};
        if (const auto it = styles_.find(sk); it != styles_.end()) return it->second;
        const char* why = nullptr;
        auto built = ksm::Style::make(route.file->set, *route.file, rest, female, &why);
        styles_[sk] = built;
        if (!built && refusal_out) {
            const std::string dedup = route.set_name + "|" + (female ? "F" : "M") + "|" + std::to_string(route.set_revision);
            if (told_style_refused_.size() < kMaxLogEntries && told_style_refused_.insert(dedup).second) {
                *refusal_out = "strands: bone set " + route.set_name + ".kbones (" + (female ? "female" : "default") +
                               ") refused by solver (" + (why ? why : "unknown reason") + "): showing rest model";
            }
        }
        return built;
    }

    // The springs of a route's body. Null: it has none, or they can't be used (said once), or nobody has said yet how the
    // player's joints hang together; then it is asked again on the next visit.
    template <class Game>
    std::shared_ptr<const ksp::Style> get_or_make_springs(Game& game, const ResolvedRoute& route, bool female,
                                                          std::vector<LogMessage>* logs) {
        if (route.file->body(female).springs.empty()) return nullptr;
        const StyleKey sk{route.set_number, route.set_revision, female};
        if (const auto it = spring_styles_.find(sk); it != spring_styles_.end()) return it->second;
        uint16_t parents[kop::kGameJoints];
        if (!game.player_parents(parents)) return nullptr;
        const char* why = nullptr;
        auto built = ksp::Style::make(*route.file, parents, female, &why);
        if (!built && logs && told_springs_refused_.size() < kMaxLogEntries && told_springs_refused_.insert(sk).second)
            logs->push_back({true, "springs: bone set " + route.set_name + ".kbones (" + (female ? "female" : "default") +
                                       ") keeps its bones at rest: " + (why ? why : "unknown reason")});
        return spring_styles_[sk] = std::move(built);
    }

    // One step of a character's springs, once a visit whoever it is and however far: `full` is the pose they move their bones in.
    // At strength 0 nothing else is asked or made once the bones are back in their places, and they start from rest once it is more.
    template <class Game>
    void step_springs(Game& game, PoseEntry& pe, const ksm::Place& world, double seconds, const float wind[3],
                      const float* thickness, std::vector<kop::Joint>& full) {
        SpringState& s = pe.springs;
        ksp::Frame frame{};
        frame.strength = game.spring_strength(pe.set_number);
        if (!(frame.strength > 0) && s.motion.at_rest()) return;
        if (const uint32_t tuned = game.spring_tunings(pe.set_number, s.tuned, tuning_rows_); tuned != s.tuned) {
            s.tuned = tuned;
            s.motion.style()->tunings(tuning_rows_, s.tunings);
        }
        frame.tunings = s.tunings.empty() ? nullptr : s.tunings.data();
        std::vector<kop::ShapeRow> shape = game.shapes(pe.entity, pe.set_number);
        kbl::Sizes sizes;
        if (!game.entity_sizes(pe.entity, &sizes)) sizes = {};
        if (shape != s.shape || std::memcmp(&sizes, &s.sizes, sizeof sizes) != 0) {
            s.shape = std::move(shape);
            s.sizes = sizes;
            s.settling = 2;  // the pose of this visit may have been made just before the change
        }
        if (s.settling) --s.settling, ++s.look;

        frame.seconds = seconds;
        frame.pose = full.data();
        frame.count = static_cast<uint32_t>(full.size());
        frame.world = world;
        std::copy_n(wind, 3, frame.wind);
        frame.shape_sizes = kop::shape_sizes(pe.file->set, s.shape, shape_sizes_) ? shape_sizes_.data() : nullptr;
        frame.thickness = thickness;
        frame.female = pe.motion_female;
        frame.jumped = std::exchange(s.jumped, false);
        frame.look = s.look;
        if (!scratch_.reserve(s.motion.style()->workspace_bytes())) return;
        if (s.motion.step(frame, full.data() + kop::kGameJoints, scratch_)) ++stats_.spring_steps;
    }

    // Into full_out_: this visit's joints with the strands as they were last solved. A spring's bone has moved on without them.
    void last_strands(const PoseEntry& pe, const std::vector<kop::Joint>& full_input) {
        const uint32_t own = pe.file->own();
        own_out_.resize(own);
        pe.motion.last(own_out_.data());
        for (const kst::Spring& s : pe.file->body(pe.motion_female).springs)
            own_out_[s.joint - kop::kGameJoints] = full_input[s.joint];
        full_out_ = full_input;
        std::memcpy(full_out_.data() + kop::kGameJoints, own_out_.data(), static_cast<size_t>(own) * sizeof(kop::Joint));
    }

    // Layers 1 to 5 of a pose, the same for both stages: the player's finished joints, then the set's own at the body's rest, with
    // clips, shape and turns by code (the game adapter's), and with their places where the character's proportions put them. False:
    // it can't be drawn.
    template <class Game>
    static bool build_input(Game& game, uint32_t entity, const kst::File& file, const kst::Body& body, const kop::Joint* game_102,
                            int64_t now_ms, std::vector<kop::Joint>& full) {
        full.clear();
        game.build_own_rest(entity, file.set, game_102, body.rest.data(), now_ms, full);
        if (full.size() != kop::kGameJoints + file.own()) return false;
        if (kbl::Sizes sizes; file.set.flags() && game.entity_sizes(entity, &sizes)) {
            uint16_t parents[kop::kGameJoints];
            const bool known = game.player_parents(parents);
            kop::follow_places(file.set, body.inner.size() == file.own() ? body.inner.data() : nullptr, sizes,
                               known ? parents : nullptr, full);
        }
        return valid_pose_of(file, full);
    }

    void add_pose_dep(PoseEntry& pe, uint32_t comp_handle) {
        if (std::find(pe.dep_handles.begin(), pe.dep_handles.end(), comp_handle) == pe.dep_handles.end())
            pe.dep_handles.push_back(comp_handle);
    }

    void remove_pose_dep(uint32_t pose_handle, uint32_t comp_handle) {
        if (!pose_handle || !comp_handle) return;
        for (auto& [k, pe] : poses_) {
            if (pe.pose_handle == pose_handle) {
                std::erase(pe.dep_handles, comp_handle);
                return;
            }
        }
        for (RetiringPose& rp : retiring_poses_) {
            if (rp.pose == pose_handle) {
                std::erase(rp.dep_handles, comp_handle);
                return;
            }
        }
    }

    template <class Game>
    void retire_pose_entry(Game& game, PoseEntry& pe) {
        erase_published(pe.entity, pe.set_number);
        if (pe.pose_handle != 0) {
            if constexpr (requires { game.unpublish_pose_thickness(pe.pose_handle); }) {
                game.unpublish_pose_thickness(pe.pose_handle);
            }
            // Matrix thickening indexes locals by address. A release can return that
            // address to a different model before the next bone-layer pass.
            if constexpr (requires { game.withdraw_pose_thickness(pe.entity, pe.file.get()); })
                game.withdraw_pose_thickness(pe.entity, pe.file.get());
            if (pe.dep_handles.empty() && !game.faulted()) {
                game.release_pose(pe.pose_handle);
                ++stats_.pose_releases;
            } else {
                retiring_poses_.push_back({pe.pose_handle, std::move(pe.dep_handles)});
            }
        }
        pe.pose_handle = 0;
        pe.ready_in_scene = false;
        pe.solved_once = false;
        pe.solved_this_pass = false;
        pe.dep_handles.clear();
        pe.prepared.valid = false;
        pe.motion = ksm::Motion{};
        pe.motion_revision = 0;  // another pose starts anew, also without strands
        pe.springs = {};
    }

    template <class Game>
    static bool views_match(Game& game, uint32_t handle, uint32_t expected) {
        if constexpr (requires { game.instance_has_views(handle, expected); })
            return game.instance_has_views(handle, expected);
        return true;
    }

    template <class Game>
    void restore_suppressed(Game& game, uint32_t entity, SlotKey key, SlotRecord& sr) {
        if (sr.suppressed_views && sr.orig_handle && game.instance_alive(sr.orig_handle)) {
            bool restore = true;
            if constexpr (requires { game.may_restore(session_, entity, key, sr.orig_handle); })
                restore = game.may_restore(session_, entity, key, sr.orig_handle);
            if (restore) game.set_visibility(sr.orig_handle, sr.suppressed_views, true);
        }
        if (!game.faulted()) sr.suppressed_views = 0;
    }

    template <class Game>
    void restore_placed_if_needed(Game& game, const SlotInput& si, SlotRecord& sr) {
        if (si.key.kind == SlotKind::PlacedPart && sr.suppressed_views != 0 && sr.orig_handle != 0 &&
            sr.orig_handle == si.orig_handle && si.views_valid) {
            const uint32_t restore = sr.suppressed_views & si.intended_views;
            if (restore) game.set_visibility(sr.orig_handle, restore, true);
            sr.suppressed_views = 0;
        }
    }

    template <class Game>
    bool unbind_and_remove_companion(Game& game, SlotRecord& sr) {
        if (!sr.comp_handle) return true;
        const uint32_t h = sr.comp_handle;
        const uint32_t p = sr.bound_pose;
        // A stale generation is already gone. Otherwise keep the dependency through BOTH void calls
        // and the postcondition check, including when a call faults after partially taking effect.
        if (game.instance_alive(h)) {
            game.set_visibility(h, kAllViews, false);
            if (game.faulted()) return false;
            game.bind_pose(h, 0);
            if (game.faulted()) return false;
            game.remove_instance(h);
            if (game.faulted()) return false;
            if (game.instance_alive(h)) {
                cleanup_pending_ = true;
                return false;
            }
        }
        if (game.faulted()) return false;
        remove_pose_dep(p, h);
        ++stats_.companions_removed;
        sr.comp_handle = 0;
        sr.bound_pose = 0;
        sr.companion_model = {};
        sr.had_colors = false;
        sr.had_gradient = false;
        sr.had_blends = false;
        return true;
    }

    template <class Game>
    void release_held_model(Game& game, SlotRecord& sr) {
        if (sr.held_model) {
            game.release_model(sr.held_model);
            sr.held_model = nullptr;
        }
        sr.model_is_ready = false;
        sr.load_waiting_pass = 0;
    }

    template <class Game>
    bool detach_and_remove_slot(Game& game, SlotRecord& sr) {
        if (!unbind_and_remove_companion(game, sr)) return false;
        release_held_model(game, sr);
        return !game.faulted();
    }

    template <class Game>
    void poll_companion_load(Game& game, SlotRecord& sr, const ResolvedRoute& route, std::vector<LogMessage>* logs) {
        if (sr.model_is_ready && sr.held_model) return;
        if (sr.load_again_pass && pass_id_ < sr.load_again_pass) return;
        if (!sr.held_model) {
            sr.held_model = game.acquire_model(route.companion);
            if (game.faulted()) return;
            sr.load_waiting_pass = pass_id_;
            if (!sr.held_model) {
                fail_companion_load(sr, route, logs);
                return;
            }
        }
        bool failed = false;
        if (game.model_ready(sr.held_model, &failed)) {
            sr.model_is_ready = true;
            sr.load_failed = false;
            sr.load_retry = 0;
            sr.load_again_pass = 0;
            return;
        }
        if (game.faulted()) return;
        if (failed) {
            release_held_model(game, sr);
            fail_companion_load(sr, route, logs);
        } else if (pass_id_ - sr.load_waiting_pass > kLoadWarnSteps && !sr.load_failed) {
            sr.load_failed = true;
            if (told_load_failed_.size() < kMaxLogEntries && told_load_failed_.insert(guid_hex(route.companion)).second && logs) {
                logs->push_back({true, "strands: companion model " + guid_hex(route.companion) + " of " + route.set_name +
                                           ".kbones has not loaded yet. Showing the rest model while waiting."});
            }
        }
    }

    void fail_companion_load(SlotRecord& sr, const ResolvedRoute& route, std::vector<LogMessage>* logs,
                             const char* why = "is missing or failed to load") {
        sr.load_retry = sr.load_retry ? std::min(sr.load_retry * 2, kMaxLoadRetrySteps) : kLoadRetrySteps;
        sr.load_again_pass = pass_id_ + sr.load_retry;
        sr.load_failed = true;
        sr.state = SlotState::Fallback;
        if (told_load_failed_.size() < kMaxLogEntries && told_load_failed_.insert(guid_hex(route.companion)).second && logs) {
            logs->push_back({true, "strands: companion model " + guid_hex(route.companion) + " of " + route.set_name +
                                       ".kbones " + why + " while loading. Showing the rest model and retrying."});
        }
    }

    // Sweeps entities absent for >= kAbsentSweepPasses COMPLETE equipment passes (never on a partial slice).
    template <class Game>
    void sweep_absent_entities(Game& game) {
        std::vector<uint32_t> gone;
        for (const auto& [entity, es] : entities_) {
            if (pass_id_ >= es.last_seen_pass + kAbsentSweepPasses) gone.push_back(entity);
        }
        for (uint32_t entity : gone) {
            auto eit = entities_.find(entity);
            if (eit != entities_.end()) {
                for (auto& [key, sr] : eit->second.slots) {
                    // If the original handle is still alive (e.g. entity temporarily culled/skipped, or a placed part
                    // whose cached visibility stayed true), restore our suppressed view bits before removing the
                    // companion so neither version is left invisible. Dead despawned handles fail instance_alive.
                    restore_suppressed(game, entity, key, sr);
                    if (game.faulted()) return;
                    if (!detach_and_remove_slot(game, sr)) return;
                }
                entities_.erase(eit);
            }
            for (auto pit = poses_.lower_bound({entity, 0}); pit != poses_.end() && pit->first.first == entity;) {
                retire_pose_entry(game, pit->second);
                if (game.faulted()) return;
                budget_.forget(budget_key(entity, pit->second.set_number));
                pit = poses_.erase(pit);
            }
        }
        flush_retiring_poses(game, session_, scene_);
        refresh_demanded_entities();
        update_activity_flags();
    }

    void erase_published(uint32_t entity, uint32_t set_number) {
        std::lock_guard lock(published_mu_);
        published_.erase({entity, set_number});
    }

    void world_gone_internal(const void* old_models_mgr) {
        cleanup_pending_ = false;
        for (auto& [entity, es] : entities_) {
            for (auto& [key, sr] : es.slots) {
                if (sr.held_model && old_models_mgr) leftover_models_.emplace_back(sr.held_model, old_models_mgr);
                sr.held_model = nullptr;
            }
        }
        entities_.clear();
        poses_.clear();
        retiring_poses_.clear();
        seen_in_pass_.clear();
        budget_.clear();
        styles_.clear();
        spring_styles_.clear();
        pass_started_ = false;
        pass_step_ = 0;
        pass_start_ns_ = 0;
        has_prev_pass_ns_ = false;
        world_time_s_ = 0.0;
        stage2_seen_ = false;
        stale_pre_ticks_ = stale_pose_ticks_ = 0;
        has_pre_step_ = false;
        session_ = 0;
        scene_ = 0;
        models_mgr_ = nullptr;
        {
            std::lock_guard lock(published_mu_);
            published_.clear();
        }
        refresh_demanded_entities();
        update_activity_flags();
    }

    void refresh_demanded_entities() {
        std::lock_guard lock(demand_mu_);
        demanded_entities_.clear();
        for (const auto& [k, pe] : poses_)
            if (pe.demanded) demanded_entities_.insert(pe.entity);
    }

    void update_activity_flags() {
        active_.store(has_live_resources() || !entities_.empty() || !poses_.empty(), std::memory_order_release);
        bool want_pose = !retiring_poses_.empty();
        if (!want_pose) {
            for (const auto& [k, pe] : poses_) {
                if (pe.demanded) {
                    want_pose = true;
                    break;
                }
            }
        }
        pose_stage_wanted_.store(want_pose, std::memory_order_release);
    }

    uint64_t session_ = 0;
    uintptr_t scene_ = 0;
    const void* models_mgr_ = nullptr;

    uint64_t pass_id_ = 0;
    uint64_t pass_step_ = 0;
    int64_t pass_start_ns_ = 0;
    int64_t prev_pass_ns_ = 0;
    bool pass_started_ = false;
    bool has_prev_pass_ns_ = false;
    double pass_dt_s_ = 0.0;
    double world_time_s_ = 0.0;
    std::set<uint32_t> seen_in_pass_;

    uint64_t last_pre_step_ = 0;
    uint32_t stale_pre_ticks_ = 0;
    uint32_t stale_pose_ticks_ = 0;
    bool has_pre_step_ = false;
    bool stage2_seen_ = false;
    bool cleanup_pending_ = false;

    std::map<uint32_t, EntityState> entities_;
    std::map<std::pair<uint32_t, uint32_t>, PoseEntry> poses_;
    std::vector<RetiringPose> retiring_poses_;
    std::vector<std::pair<const void*, const void*>> leftover_models_;
    uint64_t style_generation_ = 0;
    std::map<StyleKey, std::shared_ptr<const ksm::Style>> styles_;
    std::map<StyleKey, std::shared_ptr<const ksp::Style>> spring_styles_;

    std::set<uint32_t> told_pose_refused_;
    std::set<std::string> told_load_failed_;
    std::set<std::string> told_style_refused_;
    std::set<StyleKey> told_springs_refused_;

    ksm::Budget budget_;
    ksm::Scratch scratch_;
    std::vector<kop::Joint> own_out_;
    std::vector<kop::Joint> full_out_;
    std::vector<kop::Joint> verify_buf_;
    std::vector<float> shape_sizes_;
    std::vector<kop::TuningRow> tuning_rows_;
    Stats stats_{};

    mutable std::mutex published_mu_;
    std::map<std::pair<uint32_t, uint32_t>, PublishedPose> published_;

    mutable std::mutex demand_mu_;
    std::set<uint32_t> demanded_entities_;

    std::atomic<bool> active_{false};
    std::atomic<bool> pose_stage_wanted_{false};
};

}  // namespace kss
