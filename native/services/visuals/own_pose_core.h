// SPDX-License-Identifier: MIT
// gate: binder visuals (poses for mods' own bones, the game-free part: the .kbones reader, what each character wants and
// plays, and building, keeping and releasing its poses through the Game interface own_pose.cpp gives; tests/own_pose_test.cpp)
//
// A set is the player's 102 joints followed by the mod's own. For each character and set that something wants, one pose of
// the set's skeleton is created, filled every step with the game's 102 finished joints and the set's own joints (rest, then
// clips, then turns by code), submitted, and released when the character is gone or nothing wants it any more. A set whose
// bones all swing by themselves needs none: its models hang on the character's own pose.
//
// KBN1, little-endian (the cook writes it):
//   char[4] "KBN1"; u16 version (1); u16 game_joints (102); u16 own (1 to 153); u16 flags (1: every own bone swings);
//   u8 skeleton[16]; u8 cloth_collider[16] (all 0: none); u32 number                                               48 bytes
//   own x { u16 parent (a joint number before this one's); u16 flags (1: swings); f32 rot[4], pos[3], scale[3];
//           u32 name_offset }                                                                                     48 bytes
//   the names (native code reads none: mods' names are the managed side's)
//   blocks for strands (KST1) and for shapes, proportions and springs (KRG1): strand_file_core.h
#pragma once
#include "../owner_retire.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "bone_clip_core.h"
#include "own_pose.h"

namespace kop {

// kiln-game-value: kept: bone_clip_core.h's count of the player's joints
constexpr uint32_t kGameJoints = kbc::kGameJoints;
constexpr uint32_t kMaxOwn = kbc::kMaxJoints - kGameJoints;
// kiln-game-value: not a game value: the .kbones format's own sizes
constexpr size_t kSetHeaderBytes = 48, kSetBoneBytes = 48;
// kiln-game-value: not a game value: steps after a refused pose before the next try, twice as many after each one, up to
// the second (the game itself writes a line in its log for a skeleton it can't open)
constexpr uint64_t kRetrySteps = 60, kMaxRetrySteps = 3840;
// kiln-game-value: not a game value: steps a pose_for counts as wanting the pose
constexpr uint64_t kAskedSteps = 2;

// A joint as the game lays out a finished or submitted one.
struct Joint {
    float turn[4];
    float place[4];
    float size[4];
};
// kiln-game-value: sigdb ownpose/Submit (the pose table copies count x 48 bytes on all six builds: own_pose_sigdb_test)
static_assert(sizeof(Joint) == 48, "the game's joint is 48 bytes: turn, place, size");

using Uuid = std::array<uint8_t, 16>;

// kiln-game-value: not a game value: what a .kbones KRG1 says of an own bone (strand_file_core.h reads it)
constexpr uint8_t kFollows = 1, kAdjustable = 2;

struct Set {
    uint32_t number = 0;
    std::string name;  // "mod:set" from the managed side, for the log; empty: unknown
    bool swings_only = false;
    // Its file has strands or a rig block (KST1, KRG1): strand_slots_core.h makes its pose and swaps the companions of its
    // models in, and this table makes none.
    bool has_companions = false;
    Uuid skeleton{}, cloth{};
    std::vector<uint16_t> parents;  // one per own joint, numbers in the set's skeleton
    std::vector<uint8_t> swings;    // one per own joint
    std::vector<Joint> rest;        // one per own joint
    std::vector<uint8_t> bone_flags;  // kFollows | kAdjustable, one per own joint; empty: the set's file has no KRG1

    uint32_t own() const { return static_cast<uint32_t>(rest.size()); }
    const uint8_t* flags() const { return bone_flags.size() == own() && own() ? bone_flags.data() : nullptr; }
    bool has(uint32_t own_bone, uint8_t flag) const { return own_bone < bone_flags.size() && (bone_flags[own_bone] & flag); }
    std::string called() const { return name.empty() ? "number " + std::to_string(number) : name; }

    // False with a reason: the file is refused whole and `out` is left as it was.
    static bool parse(const uint8_t* data, size_t size, Set& out, const char** why) {
        auto refuse = [&](const char* reason) {
            if (why) *why = reason;
            return false;
        };
        if (!data || size < kSetHeaderBytes) return refuse("the file is shorter than a bone set's header");
        if (std::memcmp(data, "KBN1", 4) != 0) return refuse("it isn't a bone set (no KBN1 at the start)");
        auto u16 = [&](size_t at) { return static_cast<uint16_t>(data[at] | data[at + 1] << 8); };
        auto u32 = [&](size_t at) { return static_cast<uint32_t>(u16(at)) | static_cast<uint32_t>(u16(at + 2)) << 16; };  // kiln-game-value: not a game value: .kbones' own
        if (u16(4) != 1) return refuse("it is a bone set of another version than 1");
        if (u16(6) != kGameJoints) return refuse("it was made for a skeleton with another number of joints than 102");
        const uint32_t own = u16(8), flags = u16(10);
        if (own < 1 || own > kMaxOwn) return refuse("it has no bone of its own, or more than 153");
        if (flags & ~1u) return refuse("it has flags this Kiln doesn't know");
        if (kSetHeaderBytes + uint64_t{own} * kSetBoneBytes > size) return refuse("its bones reach past the end of the file");
        Set s;
        s.swings_only = flags & 1;
        std::memcpy(s.skeleton.data(), data + 12, 16);
        std::memcpy(s.cloth.data(), data + 28, 16);
        s.number = u32(44);
        if (!s.number) return refuse("its number is 0");
        if (s.skeleton == Uuid{}) return refuse("it names no skeleton");
        for (uint32_t i = 0; i < own; ++i) {
            const size_t at = kSetHeaderBytes + i * kSetBoneBytes;
            const uint16_t parent = u16(at), bone = u16(at + 2);  // kiln-game-value: not a game value: .kbones' own
            if (parent >= kGameJoints + i) return refuse("a bone's parent doesn't come before it");
            if (bone & ~1u) return refuse("a bone has flags this Kiln doesn't know");
            float v[10];
            std::memcpy(v, data + at + 4, sizeof v);
            for (float f : v)
                // metres, factors and parts of a quaternion: nothing on a body is a thousand of any
                if (!(std::fabs(f) <= 1000.f)) return refuse("a bone's rest isn't a usable number");
            if (v[0] * v[0] + v[1] * v[1] + v[2] * v[2] + v[3] * v[3] < 0.25f) return refuse("a bone's rest turn has no direction");
            const kbc::Quat q = kbc::normalized({v[0], v[1], v[2], v[3]});
            s.parents.push_back(parent);
            s.swings.push_back(bone & 1);
            s.rest.push_back({{q.x, q.y, q.z, q.w}, {v[4], v[5], v[6], 0}, {v[7], v[8], v[9], 0}});
        }
        out = std::move(s);
        return true;
    }
};

// The rows of kiln.internal.own_bones (kiln_own_bones.h has the same layouts).
struct ClipRow {
    uint32_t clip;
    int32_t order;
    float weight, speed, place, fade_in, fade_out;
    int64_t start_ms, end_ms;
};
struct TurnRow {
    uint32_t set;
    uint16_t joint, flags;  // flags: kbc::kTurn | kPlace | kSize | kReplaces
    int32_t order;
    float weight;
    float turn[4], offset[3], scale[3];
};

// A character's own adjustment of an adjustable bone (since 0.2.0-dev.33.46).
struct ShapeRow {
    uint32_t set;
    uint16_t joint, reserved;
    float turn[4], offset[3], scale[3];
    friend bool operator==(const ShapeRow&, const ShapeRow&) = default;
};
// kiln-game-value: not a game value: Kiln's own limits for the adjusted bones of one character and the springs' strength
constexpr uint32_t kMaxShapes = 256;
constexpr float kMaxSpringStrength = 4.f;
constexpr int32_t kFigure = -1;  // the preview that is no save slot of the character list

// What a spring's cooked numbers are multiplied by (since 1.1.2; spring_motion_core.h does it, within a cooked spring's ranges).
struct SpringTuning {
    float strength = 1.f, stiffness = 1.f, damping = 1.f, gravity = 1.f, inertia = 1.f, tilt = 1.f, squash = 1.f;

    friend bool operator==(const SpringTuning&, const SpringTuning&) = default;
    bool only_strength() const { return *this == SpringTuning{.strength = strength}; }
    template <class F>
    void each(const SpringTuning& other, F&& f) {
        f(strength, other.strength), f(stiffness, other.stiffness), f(damping, other.damping), f(gravity, other.gravity);
        f(inertia, other.inertia), f(tilt, other.tilt), f(squash, other.squash);
    }
};
struct TuningRow {
    uint16_t joint, reserved;  // joint 0: every spring of the set
    SpringTuning by;
};
// kiln-game-value: not a game value: Kiln's own row, and its limits for one: a factor, and a row for each bone and one for the set
static_assert(sizeof(TuningRow) == 32, "KilnOwnBonesTuning's layout");
constexpr float kMaxTuning = 100.f;
constexpr uint32_t kMaxTunings = kMaxOwn + 1;

inline bool valid(const ClipRow& r) {
    return std::isfinite(r.weight) && std::isfinite(r.speed) && std::isfinite(r.fade_in) && std::isfinite(r.fade_out) &&
           (std::isnan(r.place) || std::isfinite(r.place));
}
inline bool valid(const TurnRow& r) {
    for (float f : {r.turn[0], r.turn[1], r.turn[2], r.turn[3], r.offset[0], r.offset[1], r.offset[2], r.scale[0], r.scale[1],
                    r.scale[2], r.weight})
        if (!(std::fabs(f) <= 1000.f)) return false;
    return !(r.flags & ~(kbc::kTurn | kbc::kPlace | kbc::kSize | kbc::kReplaces));
}

inline bool valid(const ShapeRow& r) {
    float length = 0;
    for (float f : r.turn) {
        if (!(std::fabs(f) <= 1000.f)) return false;
        length += f * f;
    }
    for (float f : r.offset)
        if (!(std::fabs(f) <= 100.f)) return false;
    for (float f : r.scale)
        if (!(f > 0.f && f <= 1000.f)) return false;
    return length >= 0.25f && r.set && !r.reserved && r.joint >= kGameJoints && r.joint < kGameJoints + kMaxOwn;
}

inline bool valid(TuningRow r) {
    bool fits = !r.reserved && (!r.joint || (r.joint >= kGameJoints && r.joint < kGameJoints + kMaxOwn));
    r.by.each(r.by, [&](float f, float) { fits = fits && f >= 0.f && f <= kMaxTuning; });  // not a number compares false
    return fits;
}

// Where a bone was last submitted, in the character's space and relative to its parent.
struct Drawn {
    float position[3], rotation[4], scale[3];
    float local_position[3], local_rotation[4], local_scale[3];
};

namespace detail {

// Turn and size as the engine's matrices hold them: row r is where the joint's axis r points, times its size.
struct Rows {
    double m[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
};
inline Rows rows_of(const Joint& j) {
    double x = j.turn[0], y = j.turn[1], z = j.turn[2], w = j.turn[3];
    const double length = x * x + y * y + z * z + w * w, n = length > 0 ? 1.0 / std::sqrt(length) : 0.0;
    x *= n, y *= n, z *= n, w = length > 0 ? w * n : 1.0;
    const double r[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w)},
                            {2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w)},
                            {2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)}};
    Rows out;
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) out.m[i][k] = r[i][k] * j.size[i];
    return out;
}
// Child times parent, as the engine composes.
inline Rows operator*(const Rows& a, const Rows& b) {
    Rows out;
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) out.m[i][k] = a.m[i][0] * b.m[0][k] + a.m[i][1] * b.m[1][k] + a.m[i][2] * b.m[2][k];
    return out;
}

}  // namespace detail

// Reads joint `joint` of a whole pose (the player's joints, then the set's own) the way the engine puts it together: a parent's
// size reaches the places of its children along the parent's own axes. `out->rotation` is the turns alone and `out->scale` the
// sizes multiplied up axis by axis.
inline void drawn_of(const std::vector<Joint>& pose, const uint16_t* player_parents, const uint16_t* own_parents, uint32_t joint,
                     Drawn* out) {
    // up to the root; a parent always has a smaller number, so this ends
    uint8_t chain[kbc::kMaxJoints];
    uint32_t n = 0;
    for (uint32_t j = joint;;) {
        chain[n++] = static_cast<uint8_t>(j);
        const uint16_t parent = j < kGameJoints ? player_parents[j] : own_parents[j - kGameJoints];
        if (parent >= j) break;
        j = parent;
    }
    double at[3] = {};
    detail::Rows axes;
    kbc::Quat turn{};
    kbc::Vec3 size{1, 1, 1};
    while (n) {
        const Joint& l = pose[chain[--n]];
        for (int i = 0; i < 3; ++i)
            at[i] += l.place[0] * axes.m[0][i] + l.place[1] * axes.m[1][i] + l.place[2] * axes.m[2][i];
        axes = detail::rows_of(l) * axes;
        turn = kbc::normalized(kbc::mul(turn, {l.turn[0], l.turn[1], l.turn[2], l.turn[3]}));
        size = {size.x * l.size[0], size.y * l.size[1], size.z * l.size[2]};
    }
    const Joint& l = pose[joint];
    *out = {{static_cast<float>(at[0]), static_cast<float>(at[1]), static_cast<float>(at[2])},
            {turn.x, turn.y, turn.z, turn.w},
            {size.x, size.y, size.z},
            {l.place[0], l.place[1], l.place[2]},
            {l.turn[0], l.turn[1], l.turn[2], l.turn[3]},
            {l.size[0], l.size[1], l.size[2]}};
}

struct Counts {
    uint32_t sets, clips, wanted, poses, refused;
};

// The clip a row names, when it moves this set's bones.
using Clips = std::map<uint32_t, std::shared_ptr<const kbc::Clip>>;

// The pose of one set for one character: the game's finished joints, then the set's own at rest (or `own_rest` when a
// body-specific resting pose is supplied, e.g. kst::File::body(female).rest), its clips by order, the character's own shape
// (`shapes`, since 0.2.0-dev.33.46: only adjustable bones; of two rows for one the later) and the turns by code, where for one
// bone and channel the last by order wins. `clips` and `turns` are in order already. The shape lies between the two so that it
// holds while a clip plays.
inline void build(const Joint* game, const Set& set, const Clips& all, const std::vector<ClipRow>& clips,
                  const std::vector<TurnRow>& turns, int64_t now_ms, std::vector<Joint>& out,
                  const Joint* own_rest = nullptr, const std::vector<ShapeRow>& shapes = {}) {
    out.resize(kGameJoints + set.own());
    std::memcpy(out.data(), game, kGameJoints * sizeof(Joint));
    std::memcpy(out.data() + kGameJoints, own_rest ? own_rest : set.rest.data(), set.own() * sizeof(Joint));
    // an own joint that moves by a clip or a turn (a swinging one is the game's chain's)
    auto moves = [&](uint32_t joint) { return joint >= kGameJoints && joint < out.size() && !set.swings[joint - kGameJoints]; };
    for (const ClipRow& r : clips) {
        const auto found = all.find(r.clip);
        if (found == all.end()) continue;
        const kbc::Clip& clip = *found->second;
        if (!clip.has_set() || std::memcmp(clip.set_skeleton, set.skeleton.data(), 16) != 0) continue;
        const float weight = kbc::unit_range(r.weight) * kbc::fade_of(now_ms, r.start_ms, r.end_ms, r.fade_in, r.fade_out);
        if (!(weight > 0)) continue;
        const kbc::Frame frame = kbc::frame_of(clip, now_ms, r.start_ms, r.speed, r.place);
        for (const kbc::Track& t : clip.tracks) {
            if (!moves(t.joint)) continue;
            Joint& j = out[t.joint];
            kbc::blend(j.turn, j.place, j.size, clip.sample(t, frame), weight * t.weight);
        }
    }
    std::array<uint8_t, kbc::kMaxJoints> taken{};
    for (auto r = shapes.rbegin(); r != shapes.rend(); ++r) {
        if (r->set != set.number || !moves(r->joint) || !set.has(r->joint - kGameJoints, kAdjustable) || taken[r->joint]) continue;
        taken[r->joint] = 1;
        kbc::Value v;
        v.channels = kbc::kTurn | kbc::kPlace | kbc::kSize;
        v.turn = kbc::normalized({r->turn[0], r->turn[1], r->turn[2], r->turn[3]});
        v.place = {r->offset[0], r->offset[1], r->offset[2]};
        v.size = {r->scale[0], r->scale[1], r->scale[2]};
        Joint& j = out[r->joint];
        kbc::turn_by_code(j.turn, j.place, j.size, v, false, 1.f);
    }
    taken = {};
    for (auto r = turns.rbegin(); r != turns.rend(); ++r) {
        if (r->set != set.number || !moves(r->joint)) continue;
        const uint8_t mine = r->flags & (kbc::kTurn | kbc::kPlace | kbc::kSize) & static_cast<uint8_t>(~taken[r->joint]);
        if (!mine) continue;
        taken[r->joint] |= mine;
        kbc::Value v;
        v.channels = mine;
        v.turn = kbc::normalized({r->turn[0], r->turn[1], r->turn[2], r->turn[3]});
        v.place = {r->offset[0], r->offset[1], r->offset[2]};
        v.size = {r->scale[0], r->scale[1], r->scale[2]};
        Joint& j = out[r->joint];
        kbc::turn_by_code(j.turn, j.place, j.size, v, r->flags & kbc::kReplaces, r->weight);
    }
}

// The scales `shapes` gives the own bones of `set`, three for each, by build()'s rule: only adjustable bones, of two rows for one
// the later. False: it adjusts none.
inline bool shape_sizes(const Set& set, const std::vector<ShapeRow>& shapes, std::vector<float>& out) {
    out.assign(size_t{3} * set.own(), 1.f);
    bool any = false;
    for (const ShapeRow& r : shapes) {
        if (r.set != set.number || r.joint < kGameJoints || r.joint - kGameJoints >= set.own()) continue;
        const uint32_t own = r.joint - kGameJoints;
        if (set.swings[own] || !set.has(own, kAdjustable)) continue;
        std::copy_n(r.scale, 3, out.begin() + size_t{3} * own);
        any = true;
    }
    return any;
}

// What the game does for one character, given by own_pose.cpp inside its stage (a fake in the tests):
//   uint32_t normal_pose();                                  the character's own pose handle
//   uint32_t joints(Joint* out, uint32_t capacity);          its finished joints: how many there are (0: not ready); copies
//                                                            them only when that is at most `capacity`
//   uint32_t create(const Uuid& skeleton, const Uuid& cloth) a new pose of that skeleton; 0: refused
//   void submit(uint32_t pose, const Joint*, uint32_t count)
// and, for any character, `void release(uint32_t pose)`. They are called with the lock held: every one of them comes back,
// also when the game's code faults (own_pose.cpp guards each), or the lock would never be free again.
//
// Every method takes the one lock: the stage (two slices of the program can run at once), the parts' stage and the service's
// callers all come here.
class Table {
public:
    // ---- the service (managed): whole lists, per owner ----

    bool set_sets(uint64_t owner, std::vector<std::shared_ptr<const Set>> sets) {
        std::lock_guard lock(mu_);
        if (kiln::retire::gone(owner)) return false;
        owners_[owner].sets.clear();
        for (auto& s : sets) owners_[owner].sets[s->number] = std::move(s);
        return true;
    }
    bool set_clips(uint64_t owner, Clips clips) {
        std::lock_guard lock(mu_);
        if (kiln::retire::gone(owner)) return false;
        owners_[owner].clips = std::move(clips);
        merge_clips();
        return true;
    }
    // The player skeleton's joint parents (0xffff: none), for where a bone is in the character's space.
    bool set_player_parents(const uint16_t* parents, uint32_t count) {
        if (count != kGameJoints) return false;
        for (uint32_t i = 0; i < count; ++i)
            if (parents[i] != 0xffff && parents[i] >= i) return false;
        std::lock_guard lock(mu_);
        player_.assign(parents, parents + count);
        return true;
    }
    bool playing(uint64_t owner, uint32_t entity, std::vector<ClipRow> rows) {
        std::lock_guard lock(mu_);
        if (kiln::retire::gone(owner)) return false;
        if (rows.empty())
            owners_[owner].playing.erase(entity);
        else
            owners_[owner].playing[entity] = std::move(rows);
        return true;
    }
    bool turns(uint64_t owner, uint32_t entity, std::vector<TurnRow> rows) {
        std::lock_guard lock(mu_);
        if (kiln::retire::gone(owner)) return false;
        if (rows.empty())
            owners_[owner].turns.erase(entity);
        else
            owners_[owner].turns[entity] = std::move(rows);
        return true;
    }
    bool shapes(uint64_t owner, uint32_t entity, std::vector<ShapeRow> rows) {
        std::lock_guard lock(mu_);
        if (kiln::retire::gone(owner)) return false;
        if (rows.empty())
            owners_[owner].shapes.erase(entity);
        else
            owners_[owner].shapes[entity] = std::move(rows);
        return true;
    }
    // `save_slot`: kFigure, or a character of the main menu's list.
    bool preview_shapes(uint64_t owner, int32_t save_slot, std::vector<ShapeRow> rows) {
        std::lock_guard lock(mu_);
        if (kiln::retire::gone(owner)) return false;
        if (rows.empty())
            owners_[owner].preview_shapes.erase(save_slot);
        else
            owners_[owner].preview_shapes[save_slot] = std::move(rows);
        return true;
    }
    // `set` 0: every set. 1 is what everybody has, so it is not kept.
    bool set_spring_strength(uint64_t owner, uint32_t set, float strength) {
        std::lock_guard lock(mu_);
        if (kiln::retire::gone(owner)) return false;
        if (strength == 1.f)
            owners_[owner].strengths.erase(set);
        else
            owners_[owner].strengths[set] = strength;
        return true;
    }
    // What the springs of `set` are multiplied by: everybody's for every set times everybody's for this one.
    float spring_strength(uint32_t set) {
        std::lock_guard lock(mu_);
        float all = 1.f;
        for (const auto& [owner, o] : owners_)
            for (uint32_t which : {0u, set})
                if (const auto s = o.strengths.find(which); s != o.strengths.end()) all *= s->second;
        return std::min(all, kMaxSpringStrength);
    }
    // How this owner tunes the springs of one set; no rows: as cooked.
    bool tune_springs(uint64_t owner, uint32_t set, std::vector<TuningRow> rows) {
        std::lock_guard lock(mu_);
        if (kiln::retire::gone(owner)) return false;
        if (rows.empty())
            owners_[owner].tunings.erase(set);
        else
            owners_[owner].tunings[set] = std::move(rows);
        tuned_.fetch_add(1, std::memory_order_release);
        return true;
    }
    // Everybody's rows for one set into `out`, and the number they stand at. Nothing is read, and `out` stays, while that is `known`
    // (0: nobody ever tuned one): what a step asks costs one load then.
    uint32_t spring_tunings(uint32_t set, uint32_t known, std::vector<TuningRow>& out) {
        if (tuned_.load(std::memory_order_acquire) == known) return known;
        std::lock_guard lock(mu_);
        out.clear();
        for (const auto& [owner, o] : owners_)
            if (const auto rows = o.tunings.find(set); rows != o.tunings.end()) out.insert(out.end(), rows->second.begin(), rows->second.end());
        return tuned_.load(std::memory_order_relaxed);
    }
    // The rows of one set, by the owners' and their lists' order.
    std::vector<ShapeRow> shapes_of(uint32_t entity, uint32_t set) {
        std::lock_guard lock(mu_);
        std::vector<ShapeRow> out;
        shape_rows(&Owner::shapes, entity, set, &out);
        return out;
    }
    std::vector<ShapeRow> preview_shapes_of(int32_t save_slot, uint32_t set) {
        std::lock_guard lock(mu_);
        std::vector<ShapeRow> out;
        shape_rows(&Owner::preview_shapes, save_slot, set, &out);
        return out;
    }
    void retire(uint64_t owner) {
        std::lock_guard lock(mu_);
        const auto it = owners_.find(owner);
        if (it == owners_.end()) return;
        if (!it->second.tunings.empty()) tuned_.fetch_add(1, std::memory_order_release);
        owners_.erase(it);
        merge_clips();
    }

    // ---- the parts' stage and the drawing of thickness ----

    uint32_t pose_for(uint32_t entity, uint32_t set) {
        std::lock_guard lock(mu_);
        const auto s = find_set(set);
        if (!s) return 0;
        Entry& e = entries_[{entity, set}];
        e.asked = true;
        if (s->swings_only || s->has_companions) return e.normal;
        // one the game has no joints for yet would draw its skeleton's rest, far from the character
        return e.drawn.empty() ? 0 : e.pose;
    }
    bool own_poses(uint32_t entity, OwnPoseRef* out, uint32_t capacity, uint32_t* count) {
        std::lock_guard lock(mu_);
        uint32_t n = 0;
        for (auto it = entries_.lower_bound({entity, 0}); it != entries_.end() && it->first.first == entity; ++it) {
            const Entry& e = it->second;
            if (!e.pose || e.drawn.empty()) continue;  // none, or not filled yet (pose_for)
            if (out && n < capacity) out[n] = {it->first.second, e.pose, e.set->own(), e.set->parents.data(), e.set, e.set->flags()};
            ++n;
        }
        if (count) *count = n;
        return true;
    }

    // ---- the stage ----

    // Before the first character of every slice: in a new step, lets go of what nothing wants and what wasn't seen in the step
    // before. `world`: the client world's session, `scene`: its RenderScene; another one means every pose is gone already.
    template <class Game>
    void begin_step(Game& game, uint64_t step, uint64_t world, uintptr_t scene) {
        std::lock_guard lock(mu_);
        if (world != world_ || scene != scene_) {
            for (auto& [key, e] : entries_) forget(e);
            leaving_.clear();
            world_ = world;
            scene_ = scene;
            step_ = 0;
        }
        if (step == step_) return;
        const uint64_t last = step_;
        step_ = step;
        ++begun_;
        // The game doesn't unlink what is still bound to a pose it takes back (client 0x1096e0), and the parts' stage lets go
        // of one only as it runs next: a pose stays for kAskedSteps after it was last handed out.
        std::erase_if(leaving_, [&](const Leaving& l) {
            if (begun_ - l.since < kAskedSteps) return false;
            game.release(l.pose);
            return true;
        });
        for (auto it = entries_.begin(); it != entries_.end();) {
            Entry& e = it->second;
            if (e.asked) e.asked_at = step, e.asked = false;
            const auto set = find_set(it->first.second);
            const bool wanted = set && e.asked_at && step - e.asked_at <= kAskedSteps;
            // another file for the set (its mod was loaded again), or the character was not in the last step: the pose goes
            if (e.pose && (!wanted || set != e.set || e.seen < last)) {
                leaving_.push_back({e.pose, begun_});
                forget(e);
            }
            if (!wanted) {
                it = entries_.erase(it);
                continue;
            }
            if (e.set != set || e.seen < last) forget(e);
            e.set = set;
            ++it;
        }
    }
    // Every character of the slice that has an entry, whether or not there is time to update it.
    void seen(uint32_t entity, uint64_t step) {
        std::lock_guard lock(mu_);
        for (auto it = entries_.lower_bound({entity, 0}); it != entries_.end() && it->first.first == entity; ++it)
            it->second.seen = step;
    }
    bool has(uint32_t entity) {
        std::lock_guard lock(mu_);
        const auto it = entries_.lower_bound({entity, 0});
        return it != entries_.end() && it->first.first == entity;
    }
    // The step the character's poses were last updated in; ~0: it has none.
    uint64_t updated(uint32_t entity) {
        std::lock_guard lock(mu_);
        uint64_t oldest = ~uint64_t{0};
        for (auto it = entries_.lower_bound({entity, 0}); it != entries_.end() && it->first.first == entity; ++it)
            oldest = std::min(oldest, it->second.updated);
        return oldest;
    }
    // The sets whose pose the game refused since the last call, each once per life of the table, and every wanted set's name.
    std::vector<std::string> refused_sets() {
        std::lock_guard lock(mu_);
        return std::exchange(refused_, {});
    }
    std::string wanted_sets() {
        std::lock_guard lock(mu_);
        std::vector<std::string> names;
        for (const auto& [key, e] : entries_)
            if (e.set && std::find(names.begin(), names.end(), e.set->called()) == names.end()) names.push_back(e.set->called());
        std::string all;
        for (const std::string& n : names) all += (all.empty() ? "" : ", ") + n;
        return all;
    }
    // One character: creates, fills and submits its poses. `scratch` belongs to the calling slice.
    template <class Game>
    void update(Game& game, uint32_t entity, int64_t now_ms, std::vector<Joint>& scratch) {
        std::lock_guard lock(mu_);
        Joint finished[kGameJoints];
        int have = -1;  // the finished joints: not read yet
        for (auto it = entries_.lower_bound({entity, 0}); it != entries_.end() && it->first.first == entity; ++it) {
            Entry& e = it->second;
            e.updated = step_;
            if (!e.set) e.set = find_set(it->first.second);
            if (!e.set) continue;
            e.normal = game.normal_pose();
            if (e.set->swings_only || e.set->has_companions) continue;
            if (!e.pose) {
                if (step_ < e.retry_at) continue;
                e.pose = game.create(e.set->skeleton, e.set->cloth);
                if (!e.pose) {
                    e.retry_at = step_ + e.retry_in;
                    e.retry_in = std::min(e.retry_in * 2, kMaxRetrySteps);
                    if (told_.insert(e.set->number).second) refused_.push_back(e.set->called());
                    continue;
                }
            }
            if (have < 0) have = game.joints(finished, kGameJoints) == kGameJoints;
            if (!have) continue;  // not ready, or another skeleton than the player's: the pose keeps what it had
            std::vector<ClipRow> clips;
            std::vector<TurnRow> turns;
            rows(entity, &clips, &turns);
            build(finished, *e.set, clips_, clips, turns, now_ms, scratch);
            // the game ignores a list of another length without a word (0x114920): never send one
            if (scratch.size() != kGameJoints + e.set->own()) continue;
            game.submit(e.pose, scratch.data(), static_cast<uint32_t>(scratch.size()));
            e.drawn = scratch;
        }
    }
    bool idle() {
        std::lock_guard lock(mu_);
        return entries_.empty() && leaving_.empty();
    }
    // The world is gone or the service unloads: every handle is forgotten, none released.
    void forget_all() {
        std::lock_guard lock(mu_);
        entries_.clear();
        leaving_.clear();
        world_ = 0;
        scene_ = 0;
        step_ = 0;
    }

    // Builds 102 finished joints + own rest/clips/shape/turns for one entity and set, starting from `own_rest` when non-null.
    void build_for_entity(uint32_t entity, const Set& set, const Joint* game_102, const Joint* own_rest, int64_t now_ms,
                          std::vector<Joint>& out) {
        std::lock_guard lock(mu_);
        std::vector<ClipRow> clips;
        std::vector<TurnRow> turns;
        std::vector<ShapeRow> shapes;
        rows(entity, &clips, &turns);
        if (set.flags()) shape_rows(&Owner::shapes, entity, set.number, &shapes);
        build(game_102, set, clips_, clips, turns, now_ms, out, own_rest, shapes);
    }
    // The same for a preview's figure: the rest and the shape set for it. A figure plays no clip and nothing turns its bones.
    void build_for_preview(int32_t save_slot, const Set& set, const Joint* game_102, const Joint* own_rest, std::vector<Joint>& out) {
        std::lock_guard lock(mu_);
        std::vector<ShapeRow> shapes;
        if (set.flags()) shape_rows(&Owner::preview_shapes, save_slot, set.number, &shapes);
        build(game_102, set, {}, {}, {}, 0, out, own_rest, shapes);
    }
    bool copy_player_parents(uint16_t out[kGameJoints]) {
        std::lock_guard lock(mu_);
        if (player_.size() != kGameJoints) return false;
        std::memcpy(out, player_.data(), kGameJoints * sizeof(uint16_t));
        return true;
    }

    // ---- reading ----

    bool drawn(uint32_t entity, uint32_t set, uint32_t joint, Drawn* out) {
        std::lock_guard lock(mu_);
        const auto it = entries_.find({entity, set});
        if (it == entries_.end() || !it->second.set || player_.empty()) return false;
        const Entry& e = it->second;
        if (e.drawn.size() != kGameJoints + e.set->own() || joint >= e.drawn.size()) return false;
        drawn_of(e.drawn, player_.data(), e.set->parents.data(), joint, out);
        return true;
    }
    Counts counts() {
        std::lock_guard lock(mu_);
        Counts c{};
        for (const auto& [owner, o] : owners_) c.sets += static_cast<uint32_t>(o.sets.size());
        c.clips = static_cast<uint32_t>(clips_.size());
        c.wanted = static_cast<uint32_t>(entries_.size());
        for (const auto& [key, e] : entries_) {
            c.poses += e.pose != 0;
            c.refused += !e.pose && e.retry_at > step_;
        }
        return c;
    }

    static kbc::Vec3 rotate(const kbc::Quat& q, const kbc::Vec3& v) {
        const kbc::Vec3 t{2 * (q.y * v.z - q.z * v.y), 2 * (q.z * v.x - q.x * v.z), 2 * (q.x * v.y - q.y * v.x)};
        return {v.x + q.w * t.x + (q.y * t.z - q.z * t.y), v.y + q.w * t.y + (q.z * t.x - q.x * t.z),
                v.z + q.w * t.z + (q.x * t.y - q.y * t.x)};
    }

private:
    using Key = std::pair<uint32_t, uint32_t>;  // character, set
    struct Owner {
        std::map<uint32_t, std::shared_ptr<const Set>> sets;
        Clips clips;
        std::map<uint32_t, std::vector<ClipRow>> playing;  // by character
        std::map<uint32_t, std::vector<TurnRow>> turns;
        std::map<uint32_t, std::vector<ShapeRow>> shapes;
        std::map<int32_t, std::vector<ShapeRow>> preview_shapes;  // by save slot; kFigure
        std::map<uint32_t, float> strengths;                      // by set; 0: every one
        std::map<uint32_t, std::vector<TuningRow>> tunings;       // by set
    };
    struct Entry {
        std::shared_ptr<const Set> set;  // as of this step: own_poses hands out its parents
        uint32_t pose = 0, normal = 0;
        bool asked = false;
        uint64_t asked_at = 0, seen = 0, updated = 0, retry_at = 0, retry_in = kRetrySteps;
        std::vector<Joint> drawn;
    };

    struct Leaving {  // a pose nothing gets any more, and the step it left in
        uint32_t pose;
        uint64_t since;
    };

    static void forget(Entry& e) {
        e.pose = 0;
        e.normal = 0;
        e.retry_at = 0;
        e.retry_in = kRetrySteps;
        e.drawn.clear();
    }
    std::shared_ptr<const Set> find_set(uint32_t number) const {
        for (auto o = owners_.rbegin(); o != owners_.rend(); ++o)
            if (const auto found = o->second.sets.find(number); found != o->second.sets.end()) return found->second;
        return nullptr;
    }
    void merge_clips() {
        clips_.clear();
        for (const auto& [owner, o] : owners_)
            for (const auto& [number, clip] : o.clips) clips_[number] = clip;
    }
    // Every owner's rows of one character, by order; ties keep the owners' and their lists' order.
    void rows(uint32_t entity, std::vector<ClipRow>* clips, std::vector<TurnRow>* turns) const {
        for (const auto& [owner, o] : owners_) {
            if (const auto p = o.playing.find(entity); p != o.playing.end()) clips->insert(clips->end(), p->second.begin(), p->second.end());
            if (const auto t = o.turns.find(entity); t != o.turns.end()) turns->insert(turns->end(), t->second.begin(), t->second.end());
        }
        std::stable_sort(clips->begin(), clips->end(), [](const ClipRow& a, const ClipRow& b) { return a.order < b.order; });
        std::stable_sort(turns->begin(), turns->end(), [](const TurnRow& a, const TurnRow& b) { return a.order < b.order; });
    }

    template <class Lists, class Key>
    void shape_rows(Lists Owner::*lists, Key key, uint32_t set, std::vector<ShapeRow>* out) const {
        for (const auto& [owner, o] : owners_)
            if (const auto list = (o.*lists).find(key); list != (o.*lists).end())
                for (const ShapeRow& r : list->second)
                    if (r.set == set) out->push_back(r);
    }

    std::mutex mu_;
    std::map<uint64_t, Owner> owners_;
    std::atomic<uint32_t> tuned_{0};  // how often a tuning changed
    Clips clips_;  // every owner's
    std::vector<uint16_t> player_;
    std::map<Key, Entry> entries_;
    std::set<uint32_t> told_;  // sets in refused_ once
    std::vector<std::string> refused_;
    std::vector<Leaving> leaving_;
    uint64_t world_ = 0, step_ = 0, begun_ = 0;  // begun_: how many steps the stage has run in
    uintptr_t scene_ = 0;
};

}  // namespace kop
