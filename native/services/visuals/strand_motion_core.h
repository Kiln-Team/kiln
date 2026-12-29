// SPDX-License-Identifier: MIT
// gate: binder visuals (game-free strand motion runtime around kiln::strands::v1: Style, Motion, Scratch, body shapes,
// Budget, player rest pose store and wind velocity conversion; docs/re/bone-layer.md, tests/strand_motion_test.cpp)
//
// Builds solver state from cooked KBN1/KST1 bone sets (`kop::Set` + `kst::File`) and the player skeleton's rest pose,
// steps strands without game reads or per-step allocations, and schedules characters within a per-slice time budget.
#pragma once

#if defined(__FAST_MATH__) || defined(_M_FP_FAST)
#error "strand_motion_core.h requires strict floating point (no -ffast-math or /fp:fast)"
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "own_pose_core.h"
#include "strand_file_core.h"

// Windows SDK <minwindef.h> defines legacy empty macros `near` and `far`, which collide with
// `kiln::strands::v1::detail::Solver::Link::near` in the unchanged vendored core header.
#if defined(_WIN32)
#pragma push_macro("near")
#pragma push_macro("far")
#undef near
#undef far
#endif
#if defined(__has_include)
#if __has_include("strands/strand_pose.h")
#include "strands/strand_pose.h"
#else
#include "../../third_party/strands/strand_pose.h"
#endif
#else
#include "strands/strand_pose.h"
#endif
#if defined(_WIN32)
#pragma pop_macro("far")
#pragma pop_macro("near")
#endif

namespace ksm {

namespace sv1 = kiln::strands::v1;

// kiln-game-value: kept: bone_clip_core.h's count of the player's joints
inline constexpr uint32_t kGameJoints = kop::kGameJoints;
inline constexpr uint32_t kMaxOwn = kop::kMaxOwn;
// kiln-game-value: not a game value: Kiln's own body shape catalog size and reserved slots (FOR-KILN.md)
inline constexpr uint32_t kBodyShapeCount = kst::kKnownBodyShapes;
// kiln-game-value: not a game value: 16 of the solver's 32 collider slots reserved for body shapes (14..15 reserved)
inline constexpr uint32_t kBodyShapeSlots = kst::kBodyColliderSlots;
// kiln-game-value: not a game value: solver state and scratch alignment (kiln::strands::v1::state_alignment)
inline constexpr size_t kStateAlignment = sv1::state_alignment;
// kiln-game-value: not a game value: per-slice time limit in microseconds (matches kbr::kSliceTime)
inline constexpr int64_t kBudgetLimitUs = 400;
// kiln-game-value: not a game value: unphased mean breeze speed in m/s (matches klw::kSpeed; solver adds gust phase)
inline constexpr float kWindSpeedMps = 4.0f;

static_assert(kStateAlignment == 16, "solver state and workspace require 16-byte alignment");
static_assert(kGameJoints == static_cast<uint32_t>(sv1::Game), "game joint count must match solver core");
static_assert(kMaxOwn == static_cast<uint32_t>(sv1::Own), "max own joint count must match solver core");
static_assert(sizeof(kop::Joint) == sizeof(sv1::Joint), "joint size must match solver core");
static_assert(std::is_trivially_copyable_v<kop::Joint> && std::is_trivially_copyable_v<sv1::Joint>,
              "joint structs must be trivially copyable");

struct PlayerRest {
    uint16_t parents[kop::kGameJoints]{};
    kop::Joint bind[kop::kGameJoints]{};
};  // parent-local, the game's space

struct Place {
    double at[3]{0.0, 0.0, 0.0};
    float turn[4]{0.0f, 0.0f, 0.0f, 1.0f};
    float size[3]{1.0f, 1.0f, 1.0f};
};  // the character or figure in the world

struct Frame {
    double seconds = 0.0;              // real seconds since this Motion's last step, never capped by the caller
    const kop::Joint* pose = nullptr;  // kop::build's result: 102 finished joints, then the own ones (rest, clips, turns)
    uint32_t count = 0;                // 102 + own, else the step is refused
    Place world{};
    float wind[3]{0.0f, 0.0f, 0.0f};   // air velocity in the world, m/s
    const float* thickness = nullptr;  // 102 factors, or null
    bool female = false;               // which radii the body shapes have
    bool jumped = false;               // teleport, or the first frame in this world: start from rest
};

// One runtime body capsule from the solver package's FOR-KILN.md table (v1, 14 shapes; slots 14..15 reserved).
// Endpoints are stored in upright game bind model space in metres (X mirrored once from FOR-KILN.md's glTF-axis table,
// matching tools/modelcook/cook/fabric.py to_game). Shape IDs stay fixed once shipped.
struct BodyShapeSpec {
    uint8_t id;
    const char* name;
    uint16_t joint_a;
    uint16_t joint_b;
    float a[3];
    float b[3];
    float male_radius;
    float female_radius;
    bool collides;  // true for ordinary collision shapes 0..8; false ("selected only") for support surfaces 9..13
};

// Single source of truth for Kiln's body shape numbers and geometry (source: native/third_party/strands/ FOR-KILN.md v1).
// kiln-game-value: not a game value: Kiln's own strand body capsule table (FOR-KILN.md v1, X mirrored to game bind space)
inline constexpr std::array<BodyShapeSpec, kBodyShapeCount> kBodyShapes = {{
    {0, "scalp", 17, 17, {0.0f, 1.718f, -0.013f}, {0.0f, 1.784f, -0.013f}, 0.092f, 0.090f, true},
    {1, "face", 17, 17, {0.0f, 1.679f, 0.037f}, {0.0f, 1.736f, 0.013f}, 0.067f, 0.067f, true},
    {2, "neck", 16, 17, {0.0f, 1.522f, -0.045f}, {0.0f, 1.659f, -0.023f}, 0.064f, 0.058f, true},
    {3, "back", 15, 15, {0.079f, 1.390f, -0.048f}, {-0.079f, 1.390f, -0.048f}, 0.103f, 0.095f, true},
    {4, "chest", 15, 15, {0.066f, 1.342f, 0.005f}, {-0.066f, 1.342f, 0.005f}, 0.106f, 0.121f, true},
    {5, "shoulder", 15, 40, {-0.058f, 1.470f, -0.046f}, {-0.177f, 1.446f, -0.067f}, 0.067f, 0.059f, true},
    {6, "upper arm", 40, 42, {-0.182f, 1.433f, -0.075f}, {-0.323f, 1.274f, -0.107f}, 0.059f, 0.052f, true},
    {7, "shoulder", 15, 70, {0.058f, 1.470f, -0.046f}, {0.177f, 1.446f, -0.067f}, 0.067f, 0.059f, true},
    {8, "upper arm", 70, 72, {0.182f, 1.433f, -0.075f}, {0.323f, 1.274f, -0.107f}, 0.059f, 0.052f, true},
    {9, "rear", 15, 15, {0.160f, 1.360f, 0.0f}, {-0.160f, 1.360f, 0.0f}, 0.234f, 0.214f, false},
    {10, "side", 15, 40, {-0.049f, 1.393f, -0.088f}, {-0.242f, 1.430f, -0.091f}, 0.093f, 0.093f, false},
    {11, "side", 15, 70, {0.049f, 1.393f, -0.088f}, {0.242f, 1.430f, -0.091f}, 0.093f, 0.093f, false},
    {12, "front", 15, 15, {0.180f, 1.365f, -0.085f}, {-0.180f, 1.365f, -0.085f}, 0.166f, 0.166f, false},
    {13, "curls", 15, 15, {0.160f, 1.360f, 0.0f}, {-0.160f, 1.360f, 0.0f}, 0.220f, 0.204f, false},
}};

namespace detail {

inline bool finite_f(float v) noexcept { return sv1::detail::finite(v); }

inline bool valid_joint(const kop::Joint& j) noexcept {
    for (int i = 0; i < 4; ++i)
        if (!finite_f(j.turn[i]) || std::fabs(j.turn[i]) > 2.0f) return false;
    const float q2 = j.turn[0] * j.turn[0] + j.turn[1] * j.turn[1] + j.turn[2] * j.turn[2] + j.turn[3] * j.turn[3];
    if (!(q2 > 0.25f && q2 < 4.0f)) return false;
    for (int i = 0; i < 3; ++i) {
        if (!finite_f(j.place[i]) || std::fabs(j.place[i]) > 100.0f) return false;
        if (!finite_f(j.size[i]) || !(j.size[i] > 0.0001f && j.size[i] <= 100.0f)) return false;
    }
    return true;
}

inline sv1::Joint to_solver_joint(const kop::Joint& src) noexcept {
    sv1::Joint dst{};
    for (int i = 0; i < 4; ++i) dst.turn[i] = src.turn[i];
    for (int i = 0; i < 3; ++i) dst.place[i] = src.place[i];
    dst.place[3] = 0.0f;
    for (int i = 0; i < 3; ++i) dst.size[i] = src.size[i];
    dst.size[3] = 0.0f;
    return dst;
}

inline kop::Joint from_solver_joint(const sv1::Joint& src) noexcept {
    kop::Joint dst{};
    for (int i = 0; i < 4; ++i) dst.turn[i] = src.turn[i];
    for (int i = 0; i < 3; ++i) dst.place[i] = src.place[i];
    dst.place[3] = 0.0f;
    for (int i = 0; i < 3; ++i) dst.size[i] = src.size[i];
    dst.size[3] = 0.0f;
    return dst;
}

inline sv1::Curve to_solver_curve(const kst::Curve& c) noexcept { return sv1::Curve{c.root, c.middle, c.tip}; }

inline sv1::Settings to_solver_settings(const kst::Settings& s) noexcept {
    sv1::Settings out{};
    out.bendStiffness = to_solver_curve(s.bend_stiffness);
    out.damping = to_solver_curve(s.damping);
    out.lag = to_solver_curve(s.lag);
    out.gravityScale = to_solver_curve(s.gravity_scale);
    out.inertia = to_solver_curve(s.inertia);
    out.wind = to_solver_curve(s.wind);
    out.radius = to_solver_curve(s.radius);
    out.cohesion = to_solver_curve(s.cohesion);
    out.delay = s.delay;
    out.drag = s.drag;
    out.angular = s.angular;
    out.maxSlope = s.max_slope;
    out.lift = s.lift;
    out.axisResponse = {s.axis_response.x, s.axis_response.y, s.axis_response.z};
    return out;
}

inline const char* solver_refusal_reason(const sv1::Check& c, bool from_configure = false) noexcept {
    if (!c.field) return "the strand solver refused the set";
    if (std::strcmp(c.field, "version") == 0) return "the strand solver refused the motion version";
    if (std::strcmp(c.field, "own") == 0) return "the strand solver refused the own bone count";
    if (std::strcmp(c.field, "count") == 0) return "the strand solver refused the strand count";
    if (std::strcmp(c.field, "colliderCount") == 0) return "the strand solver refused the collider count";
    if (std::strcmp(c.field, "parents") == 0) return "the strand solver refused the skeleton parent hierarchy";
    if (std::strcmp(c.field, "bind") == 0) return "the strand solver refused a bind joint transform";
    if (std::strcmp(c.field, "rest") == 0) {
        return from_configure
                   ? "the strand solver refused the rest pose (rest-scaled collider capsule is 10 m or thicker, or rest shape is invalid)"
                   : "the strand solver refused a rest joint transform";
    }
    if (std::strcmp(c.field, "bind.length") == 0) return "the strand solver refused a strand link bind length";
    if (std::strcmp(c.field, "rest.length") == 0) return "the strand solver refused a strand link rest length";
    if (std::strcmp(c.field, "rootJoint") == 0) return "the strand solver refused a strand root joint";
    if (std::strcmp(c.field, "tipJoint") == 0) return "the strand solver refused a strand tip joint";
    if (std::strcmp(c.field, "overlap") == 0) return "the strand solver refused overlapping strands";
    if (std::strcmp(c.field, "strandOrder") == 0) return "the strand solver refused strand dependency order";
    if (std::strcmp(c.field, "colliderOrder") == 0) return "the strand solver refused collider dependency order";
    if (std::strcmp(c.field, "support") == 0) return "the strand solver refused a strand support index";
    if (std::strcmp(c.field, "outward") == 0) return "the strand solver refused a strand outward vector";
    if (std::strcmp(c.field, "jointA") == 0 || std::strcmp(c.field, "jointB") == 0)
        return "the strand solver refused a collider joint index";
    if (std::strcmp(c.field, "a") == 0 || std::strcmp(c.field, "b") == 0)
        return "the strand solver refused a collider endpoint";
    if (std::strcmp(c.field, "colliders.radius") == 0) return "the strand solver refused a collider radius";
    return c.field;
}

inline size_t align_up(size_t bytes) noexcept { return (bytes + kStateAlignment - 1) & ~(kStateAlignment - 1); }

struct FileBodyView {
    const std::vector<kop::Joint>* bind = nullptr;
    const std::vector<kop::Joint>* rest = nullptr;
    const std::vector<kst::Strand>* strands = nullptr;
    const std::vector<kst::Collider>* colliders = nullptr;
};

// Bridge to kst::File: selects File::bind and File::body(female) once A2's reader layout is present,
// and falls back to the single-body pre-A2 fields until then.
template <class KstFile>
inline bool select_file_body(const kop::Set& set, const KstFile& file, bool female, FileBodyView& out,
                             const char** why) noexcept {
    if constexpr (requires { file.bind; file.bodies; file.body(female); }) {
        if (file.bodies.empty()) {
            if (why) *why = "the KST1 strand file has no body definitions";
            return false;
        }
        const auto& b = file.body(female);
        out = {&file.bind, &b.rest, &b.strands, &b.colliders};
        return true;
    } else {
        out = {&set.rest, &set.rest, &file.strands, &file.colliders};
        return true;
    }
}

struct PlayerRestStore {
    std::mutex mu;
    bool valid = false;
    PlayerRest rest{};
};

inline PlayerRestStore& rest_store() noexcept {
    static PlayerRestStore store;
    return store;
}

}  // namespace detail

// Validates parent hierarchy (0xffff or < i) and finite parent-local bind transforms for all 102 player joints.
inline bool valid_player_rest(const PlayerRest& rest) noexcept {
    for (uint32_t i = 0; i < kGameJoints; ++i) {
        if (rest.parents[i] != 0xffffu && rest.parents[i] >= i) return false;
        if (!detail::valid_joint(rest.bind[i])) return false;
    }
    return true;
}

// Stores the player skeleton's rest pose for Style construction. False if invalid (existing stored pose untouched).
inline bool set_player_rest(const PlayerRest& rest) noexcept {
    if (!valid_player_rest(rest)) return false;
    auto& s = detail::rest_store();
    std::lock_guard lock(s.mu);
    s.rest = rest;
    s.valid = true;
    return true;
}

inline void clear_player_rest() noexcept {
    auto& s = detail::rest_store();
    std::lock_guard lock(s.mu);
    s.valid = false;
    s.rest = {};
}

// Copies the stored player rest pose when available. False when not yet received (caller shows rest models).
inline bool player_rest(PlayerRest* out) noexcept {
    if (!out) return false;
    auto& s = detail::rest_store();
    std::lock_guard lock(s.mu);
    if (!s.valid) return false;
    *out = s.rest;
    return true;
}

// Converts the breeze direction read by line_wind.cpp (visuals/breezeDirection) into the unphased world air velocity
// in m/s expected by kiln::strands::v1::Input::wind (FOR-KILN.md). The solver adds the three-wave gust phase itself.
// Returns false and writes {0, 0, 0} when `direction` is invalid or has an unusable length.
inline bool world_wind(const float direction[3], float out_mps[3], float speed_mps = kWindSpeedMps) noexcept {
    if (out_mps) out_mps[0] = out_mps[1] = out_mps[2] = 0.0f;
    if (!direction || !out_mps) return false;
    if (!detail::finite_f(speed_mps) || speed_mps < 0.0f || speed_mps > 500.0f) return false;
    for (int i = 0; i < 3; ++i)
        if (!detail::finite_f(direction[i])) return false;
    const double x = direction[0], y = direction[1], z = direction[2];
    const double n = std::sqrt(x * x + y * y + z * z);
    if (!(n > 0.5 && n < 2.0)) return false;
    const double scale = static_cast<double>(speed_mps) / n;
    out_mps[0] = static_cast<float>(x * scale);
    out_mps[1] = static_cast<float>(y * scale);
    out_mps[2] = static_cast<float>(z * scale);
    return true;
}

class Style;
class Motion;

// One per calling thread: grown before the call, 16-byte aligned, reused across steps without per-step allocation.
class Scratch {
public:
    Scratch() noexcept = default;
    ~Scratch() noexcept { release(); }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    Scratch(Scratch&& other) noexcept
        : data_(std::exchange(other.data_, nullptr)), capacity_(std::exchange(other.capacity_, 0)) {}
    Scratch& operator=(Scratch&& other) noexcept {
        if (this != &other) {
            release();
            data_ = std::exchange(other.data_, nullptr);
            capacity_ = std::exchange(other.capacity_, 0);
        }
        return *this;
    }

    bool reserve(size_t bytes) noexcept {
        if (bytes <= capacity_) return true;
        const size_t aligned = detail::align_up(bytes);
        if (aligned < bytes) return false;
        void* fresh = ::operator new(aligned, std::align_val_t{kStateAlignment}, std::nothrow);
        if (!fresh) return false;
        release();
        data_ = fresh;
        capacity_ = aligned;
        return true;
    }
    inline bool reserve(const Style& style) noexcept;

    void* data() noexcept { return data_; }
    const void* data() const noexcept { return data_; }
    size_t capacity() const noexcept { return capacity_; }

private:
    void release() noexcept {
        if (data_) ::operator delete(data_, std::align_val_t{kStateAlignment});
        data_ = nullptr;
        capacity_ = 0;
    }

    void* data_ = nullptr;
    size_t capacity_ = 0;
};

// One strands set made ready for one body (female or not): immutable and shared across Motion instances.
class Style {
public:
    Style(const Style&) = delete;
    Style& operator=(const Style&) = delete;

    // Builds a validated immutable Style. Returns nullptr and sets `*why` (if non-null) when refused.
    static std::shared_ptr<const Style> make(const kop::Set& set, const kst::File& file, const PlayerRest& rest,
                                             bool female, const char** why = nullptr) noexcept {
        if (why) *why = nullptr;
        auto refuse = [&](const char* reason) -> std::shared_ptr<const Style> {
            if (why) *why = reason;
            return nullptr;
        };
        if (!file.has_strands) return refuse("the bone set has no KST1 strand block");
        if (file.solver_version != kst::kSolverVersion) return refuse("the strand solver version is not supported");
        if (set.number != file.set.number || set.skeleton != file.set.skeleton ||
            set.own() != file.set.own() || set.parents != file.set.parents)
            return refuse("the bone set does not match the parsed KST1 file");

        detail::FileBodyView view{};
        if (!detail::select_file_body(set, file, female, view, why)) return nullptr;
        if (!view.bind || !view.rest || !view.strands || !view.colliders)
            return refuse("the strand file body is incomplete");
        if (view.bind->size() != set.own() || view.rest->size() != set.own())
            return refuse("the strand file bind or rest joint count does not match the set");
        return make_for_body(set, view.bind->data(), view.rest->data(), *view.strands, *view.colliders, rest, female,
                             why);
    }

    // Builds a validated immutable Style from explicit own-bone bind and per-body rest/strands/colliders
    // (the exact A2 split: bind = File::bind, rest/strands/colliders = File::body(female)).
    static std::shared_ptr<const Style> make_for_body(const kop::Set& set, const kop::Joint* own_bind,
                                                      const kop::Joint* own_rest,
                                                      const std::vector<kst::Strand>& strands,
                                                      const std::vector<kst::Collider>& colliders,
                                                      const PlayerRest& rest, bool female,
                                                      const char** why = nullptr) noexcept {
        if (why) *why = nullptr;
        auto refuse = [&](const char* reason) -> std::shared_ptr<const Style> {
            if (why) *why = reason;
            return nullptr;
        };
        if (set.own() < 2 || set.own() > kMaxOwn) return refuse("the strand set must have between 2 and 153 own bones");
        if (set.parents.size() != set.own()) return refuse("the strand set needs one parent per own bone");
        if (!own_bind || !own_rest) return refuse("own bind and rest joints are required");
        if (set.swings_only) return refuse("a strand set cannot also use legacy swing");
        for (uint8_t sw : set.swings)
            if (sw != 0) return refuse("a strand set cannot mark own bones as swinging");
        if (strands.empty() || strands.size() > kst::kMaxStrands)
            return refuse("the strand set has an invalid strand count");
        if (!valid_player_rest(rest)) return refuse("the player rest pose is invalid");

        bool any_body = false;
        for (const kst::Strand& st : strands)
            if (st.uses_body()) any_body = true;

        const uint32_t own_colliders = static_cast<uint32_t>(colliders.size());
        if (any_body && own_colliders > kst::kMaxOwnCollidersWithBody)
            return refuse("a strand set using body shapes cannot have more than 16 own colliders");
        if (!any_body && own_colliders > kst::kMaxColliders)
            return refuse("a strand set cannot have more than 32 colliders");

        const uint32_t valid_own_mask =
            own_colliders == 32 ? 0xffffffffu : (own_colliders == 0 ? 0u : ((uint32_t{1} << own_colliders) - 1u));

        try {
            auto style = std::shared_ptr<Style>(new Style());
            style->set_number_ = set.number;
            style->own_ = set.own();
            style->female_ = female;
            style->rest_own_.assign(own_rest, own_rest + style->own_);

            // Combined 102 + own parents and parent-local bind joints (player bind + own File::bind),
            // plus settled rest joints for the selected body (File::body(female).rest).
            const uint32_t total = kGameJoints + style->own_;
            style->parents_.resize(total);
            style->bind_.resize(total);
            style->solver_rest_.resize(style->own_);
            for (uint32_t i = 0; i < kGameJoints; ++i) {
                style->parents_[i] = rest.parents[i] == 0xffffu ? int16_t{-1} : static_cast<int16_t>(rest.parents[i]);
                style->bind_[i] = detail::to_solver_joint(rest.bind[i]);
            }
            for (uint32_t i = 0; i < style->own_; ++i) {
                if (set.parents[i] >= kGameJoints + i)
                    return refuse("an own bone parent does not precede it");
                style->parents_[kGameJoints + i] = static_cast<int16_t>(set.parents[i]);
                style->bind_[kGameJoints + i] = detail::to_solver_joint(own_bind[i]);
                style->solver_rest_[i] = detail::to_solver_joint(own_rest[i]);
            }

            // Colliders: own colliders first, then Kiln's 14 body shapes (16 slots reserved in the 32-collider budget).
            style->colliders_.reserve(own_colliders + (any_body ? kBodyShapeCount : 0));
            for (const kst::Collider& col : colliders) {
                sv1::Collider sc{};
                sc.jointA = col.joint_a;
                sc.jointB = col.joint_b;
                sc.a = {col.a.x, col.a.y, col.a.z};
                sc.b = {col.b.x, col.b.y, col.b.z};
                sc.radius = col.radius;
                style->colliders_.push_back(sc);
            }
            if (any_body) {
                for (const BodyShapeSpec& shape : kBodyShapes) {
                    sv1::Collider sc{};
                    sc.jointA = shape.joint_a;
                    sc.jointB = shape.joint_b;
                    sc.a = {shape.a[0], shape.a[1], shape.a[2]};
                    sc.b = {shape.b[0], shape.b[1], shape.b[2]};
                    sc.radius = female ? shape.female_radius : shape.male_radius;
                    style->colliders_.push_back(sc);
                }
            }

            // Per strand: own collider mask + shifted "collides" body shapes in body_shapes + bit of its support.
            // Unknown body shape numbers (>= 14) are ignored; an unknown body support becomes none (-1).
            style->strands_.reserve(strands.size());
            for (const kst::Strand& st : strands) {
                if ((st.collider_mask & ~valid_own_mask) != 0)
                    return refuse("a strand collider mask references a collider past collider_count");

                uint32_t mask = st.collider_mask;
                if (st.uses_body()) {
                    for (uint32_t b = 0; b < kBodyShapeCount; ++b) {
                        if (kBodyShapes[b].collides && st.uses_body_shape(static_cast<uint8_t>(b)))
                            mask |= (uint32_t{1} << (own_colliders + b));
                    }
                }

                int16_t support = -1;
                if (st.support_kind == kst::kSupportNone) {
                    if (st.support_index != 0) return refuse("a strand without support has a non-zero support index");
                } else if (st.support_kind == kst::kSupportOwnCollider) {
                    if (st.support_index >= own_colliders)
                        return refuse("a strand support references a collider past collider_count");
                    support = static_cast<int16_t>(st.support_index);
                    mask |= (uint32_t{1} << static_cast<uint32_t>(support));
                } else if (st.support_kind == kst::kSupportBodyShape) {
                    if (!st.uses_body()) return refuse("a strand body support requires body_shapes != 0");
                    if (st.support_index < kBodyShapeCount) {
                        support = static_cast<int16_t>(own_colliders + st.support_index);
                        mask |= (uint32_t{1} << static_cast<uint32_t>(support));
                    } else {
                        support = -1;  // unknown future body shape number -> treated as none
                    }
                } else {
                    return refuse("a strand has an unknown support kind");
                }

                sv1::Strand out{};
                out.rootJoint = st.root_joint;
                out.tipJoint = st.tip_joint;
                out.settings = detail::to_solver_settings(st.settings);
                out.colliderMask = mask;
                out.support = support;
                out.outward = {st.outward.x, st.outward.y, st.outward.z};
                style->strands_.push_back(out);
            }

            style->solver_set_.own = static_cast<int>(style->own_);
            style->solver_set_.count = static_cast<int>(style->strands_.size());
            style->solver_set_.colliderCount = static_cast<int>(style->colliders_.size());
            style->solver_set_.parents = style->parents_.data();
            style->solver_set_.bind = style->bind_.data();
            style->solver_set_.strands = style->strands_.data();
            style->solver_set_.colliders = style->colliders_.empty() ? nullptr : style->colliders_.data();
            style->solver_set_.rest = style->solver_rest_.data();
            style->solver_set_.version = sv1::MotionVersion;

            const sv1::Check checked = sv1::check(style->solver_set_);
            if (checked.verdict == sv1::Verdict::refused) return refuse(detail::solver_refusal_reason(checked));

            const size_t state_sz = sv1::state_size(style->solver_set_);
            const size_t solver_ws = sv1::workspace_size(style->solver_set_);
            if (state_sz == 0 || solver_ws == 0) return refuse("the strand solver refused the set dimensions");

            // Probe configure() once so any rest/shape/contact failure is reported here with a clear reason.
            void* probe = ::operator new(state_sz, std::align_val_t{kStateAlignment}, std::nothrow);
            if (!probe) return refuse("out of memory while verifying strand style");
            const sv1::Check configured = sv1::configure(probe, state_sz, style->solver_set_);
            ::operator delete(probe, std::align_val_t{kStateAlignment});
            if (configured.verdict == sv1::Verdict::refused)
                return refuse(detail::solver_refusal_reason(configured, true));

            style->state_bytes_ = state_sz;
            style->solver_workspace_bytes_ = detail::align_up(solver_ws);
            const size_t io_bytes =
                (static_cast<size_t>(kGameJoints) + 2u * static_cast<size_t>(style->own_)) * sizeof(sv1::Joint);
            style->workspace_bytes_ = detail::align_up(style->solver_workspace_bytes_ + io_bytes);
            return style;
        } catch (...) {
            return refuse("out of memory while preparing strand style");
        }
    }

    static std::shared_ptr<const Style> make(const kst::File& file, const PlayerRest& rest, bool female,
                                             const char** why = nullptr) noexcept {
        return make(file.set, file, rest, female, why);
    }

    uint32_t set_number() const noexcept { return set_number_; }
    uint32_t own_joints() const noexcept { return own_; }
    uint32_t strand_count() const noexcept { return static_cast<uint32_t>(strands_.size()); }
    uint32_t collider_count() const noexcept { return static_cast<uint32_t>(colliders_.size()); }
    bool female() const noexcept { return female_; }
    size_t state_bytes() const noexcept { return state_bytes_; }
    size_t workspace_bytes() const noexcept { return workspace_bytes_; }
    // The resting pose of the own joints for this Style's body (File::body(female).rest).
    // Callers building Frame::pose should seed own joints from rest_own() before applying clips or turns.
    const kop::Joint* rest_own() const noexcept { return rest_own_.data(); }

private:
    friend class Motion;
    Style() = default;

    const sv1::Set& solver_set() const noexcept { return solver_set_; }
    size_t solver_workspace_bytes() const noexcept { return solver_workspace_bytes_; }

    uint32_t set_number_ = 0;
    uint32_t own_ = 0;
    bool female_ = false;
    size_t state_bytes_ = 0;
    size_t solver_workspace_bytes_ = 0;
    size_t workspace_bytes_ = 0;
    std::vector<int16_t> parents_;
    std::vector<sv1::Joint> bind_;
    std::vector<sv1::Joint> solver_rest_;
    std::vector<sv1::Strand> strands_;
    std::vector<sv1::Collider> colliders_;
    std::vector<kop::Joint> rest_own_;
    sv1::Set solver_set_{};
};

inline bool Scratch::reserve(const Style& style) noexcept { return reserve(style.workspace_bytes()); }

// One per character and set, or per figure and set: owns the aligned solver state and the last solved own joints.
// Change of `female`, set or style requires a new Motion instance.
class Motion {
public:
    Motion() noexcept = default;

    explicit Motion(std::shared_ptr<const Style> style) noexcept {
        if (!style || style->own_joints() == 0 || style->state_bytes() == 0) return;
        void* mem = ::operator new(style->state_bytes(), std::align_val_t{kStateAlignment}, std::nothrow);
        if (!mem) return;
        const sv1::Check c = sv1::configure(mem, style->state_bytes(), style->solver_set());
        if (c.verdict == sv1::Verdict::refused) {
            ::operator delete(mem, std::align_val_t{kStateAlignment});
            return;
        }
        try {
            last_.assign(style->rest_own(), style->rest_own() + style->own_joints());
        } catch (...) {
            ::operator delete(mem, std::align_val_t{kStateAlignment});
            return;
        }
        state_ = mem;
        style_ = std::move(style);
        valid_ = true;
        has_last_ = false;
    }

    ~Motion() noexcept { release(); }
    Motion(const Motion&) = delete;
    Motion& operator=(const Motion&) = delete;
    Motion(Motion&& other) noexcept
        : style_(std::move(other.style_)),
          state_(std::exchange(other.state_, nullptr)),
          last_(std::move(other.last_)),
          valid_(std::exchange(other.valid_, false)),
          has_last_(std::exchange(other.has_last_, false)) {}
    Motion& operator=(Motion&& other) noexcept {
        if (this != &other) {
            release();
            style_ = std::move(other.style_);
            state_ = std::exchange(other.state_, nullptr);
            last_ = std::move(other.last_);
            valid_ = std::exchange(other.valid_, false);
            has_last_ = std::exchange(other.has_last_, false);
        }
        return *this;
    }

    explicit operator bool() const noexcept { return valid_; }
    bool valid() const noexcept { return valid_; }
    const std::shared_ptr<const Style>& style() const noexcept { return style_; }
    uint32_t own_joints() const noexcept { return style_ ? style_->own_joints() : 0; }
    size_t workspace_bytes() const noexcept { return style_ ? style_->workspace_bytes() : 0; }
    bool has_last() const noexcept { return has_last_; }

    // Steps the strand solver without allocating or throwing.
    // On refusal returns false and leaves `own_out` holding `frame.pose`'s own joints (when readable and finite,
    // else the style's configured rest pose).
    bool step(const Frame& frame, kop::Joint* own_out, Scratch& scratch) noexcept {
        if (!valid_ || !style_ || !state_) return false;
        // Even if this frame cannot be drawn, last() must never return joints from the previous world.
        if (frame.jumped) start_from_rest();
        if (!own_out) return false;
        const uint32_t own = style_->own_joints();
        const size_t own_bytes = static_cast<size_t>(own) * sizeof(kop::Joint);
        const bool readable = frame.pose != nullptr && frame.count == kGameJoints + own;

        auto write_fallback = [&]() noexcept {
            if (readable) {
                const kop::Joint* src = frame.pose + kGameJoints;
                bool all_valid = true;
                for (uint32_t i = 0; i < own; ++i) {
                    if (!detail::valid_joint(src[i])) {
                        all_valid = false;
                        break;
                    }
                }
                if (all_valid) {
                    std::memmove(own_out, src, own_bytes);
                    return;
                }
            }
            std::memcpy(own_out, style_->rest_own(), own_bytes);
        };

        if (!readable || frame.female != style_->female()) {
            write_fallback();
            return false;
        }
        if (!scratch.data() || scratch.capacity() < style_->workspace_bytes() ||
            (reinterpret_cast<uintptr_t>(scratch.data()) % kStateAlignment) != 0) {
            write_fallback();
            return false;
        }

        // Inspect raw IEEE-754 bits before any FP comparison (handles NaN, Inf, negative and signed zero).
        uint64_t sec_bits = 0;
        std::memcpy(&sec_bits, &frame.seconds, sizeof sec_bits);
        const uint64_t sec_mag = sec_bits & 0x7fffffffffffffffULL;
        const bool sec_neg = (sec_bits >> 63) != 0;
        if (sec_mag >= 0x7ff0000000000000ULL || (sec_neg && sec_mag != 0)) {
            start_from_rest();
            write_fallback();
            return false;
        }

        if (sec_mag == 0) {
            if (has_last_) {
                std::memcpy(own_out, last_.data(), own_bytes);
            } else {
                write_fallback();
                std::memcpy(last_.data(), own_out, own_bytes);
            }
            return true;
        }

        // Lay out transient solver-joint I/O arrays after the solver workspace inside Scratch (zero stack pressure).
        unsigned char* ws_base = static_cast<unsigned char*>(scratch.data());
        unsigned char* io_base = ws_base + style_->solver_workspace_bytes();
        auto* game_buf = ::new (static_cast<void*>(io_base)) sv1::Joint[kGameJoints];
        for (uint32_t i = 0; i < kGameJoints; ++i) game_buf[i] = detail::to_solver_joint(frame.pose[i]);

        const kop::Joint* own_in = frame.pose + kGameJoints;
        const kop::Joint* base_rest = style_->rest_own();
        bool custom_rest = false;
        for (uint32_t i = 0; i < own; ++i) {
            if (std::memcmp(&own_in[i], &base_rest[i], sizeof(kop::Joint)) != 0) {
                custom_rest = true;
                break;
            }
        }
        sv1::Joint* rest_buf = nullptr;
        if (custom_rest) {
            rest_buf = ::new (static_cast<void*>(io_base + static_cast<size_t>(kGameJoints) * sizeof(sv1::Joint)))
                sv1::Joint[own];
            for (uint32_t i = 0; i < own; ++i) rest_buf[i] = detail::to_solver_joint(own_in[i]);
        }
        auto* out_buf =
            ::new (static_cast<void*>(io_base + static_cast<size_t>(kGameJoints + own) * sizeof(sv1::Joint)))
                sv1::Joint[own];

        sv1::Input in{};
        in.seconds = frame.seconds;
        in.game = game_buf;
        in.rest = custom_rest ? rest_buf : nullptr;
        in.world.place[0] = frame.world.at[0];
        in.world.place[1] = frame.world.at[1];
        in.world.place[2] = frame.world.at[2];
        for (int i = 0; i < 4; ++i) in.world.turn[i] = frame.world.turn[i];
        for (int i = 0; i < 3; ++i) in.world.size[i] = frame.world.size[i];
        in.wind = {frame.wind[0], frame.wind[1], frame.wind[2]};
        in.thickness = frame.thickness;

        if (!sv1::step(state_, in, out_buf, ws_base)) {
            std::memcpy(last_.data(), style_->rest_own(), own_bytes);
            has_last_ = false;
            write_fallback();
            return false;
        }

        for (uint32_t i = 0; i < own; ++i) {
            const kop::Joint j = detail::from_solver_joint(out_buf[i]);
            last_[i] = j;
            own_out[i] = j;
        }
        has_last_ = true;
        return true;
    }

    // Copies the last solved own joints into `own_out` (or the configured rest pose before any solved step).
    void last(kop::Joint* own_out) const noexcept {
        if (!own_out || !valid_ || !style_) return;
        std::memcpy(own_out, last_.data(), static_cast<size_t>(style_->own_joints()) * sizeof(kop::Joint));
    }

    void start_from_rest() noexcept {
        if (!valid_ || !style_ || !state_) return;
        sv1::start_from_rest(state_);
        std::memcpy(last_.data(), style_->rest_own(), static_cast<size_t>(style_->own_joints()) * sizeof(kop::Joint));
        has_last_ = false;
    }

private:
    void release() noexcept {
        if (state_) ::operator delete(state_, std::align_val_t{kStateAlignment});
        state_ = nullptr;
        valid_ = false;
        has_last_ = false;
    }

    std::shared_ptr<const Style> style_;
    void* state_ = nullptr;
    std::vector<kop::Joint> last_;
    bool valid_ = false;
    bool has_last_ = false;
};

inline int64_t steady_clock_ns() noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct BudgetCandidate {
    uint64_t id = 0;         // stable key per character (or character + set)
    bool own_player = false; // the local player's character: always steps
    bool distant = false;    // distant character: stepped every second visit
    double seconds = 0.0;    // elapsed real seconds for this frame
};

struct BudgetSummary {
    uint32_t stepped = 0;
    uint32_t skipped_budget = 0;
    uint32_t skipped_distant = 0;
};

// Game-free slice scheduler for strand motions:
// - The player's own character always steps.
// - Distant characters step every second visit and receive their accumulated real seconds on the next step.
// - Longest wait first. If the player alone exhausts the slice, allow one already waiting
//   character through. Skipped characters accumulate real seconds and show last() on the new 102 joints.
class Budget {
public:
    using Candidate = BudgetCandidate;
    using Summary = BudgetSummary;

    explicit Budget(int64_t limit_us = kBudgetLimitUs) noexcept : limit_us_(limit_us < 0 ? 0 : limit_us) {}

    int64_t limit_us() const noexcept { return limit_us_; }
    size_t tracked_count() const noexcept { return tracks_.size(); }

    void reset_pending(uint64_t id) noexcept {
        if (auto it = tracks_.find(id); it != tracks_.end()) it->second.pending_seconds = 0.0;
    }

    void forget(uint64_t id) noexcept { tracks_.erase(id); }

    void prune_unseen(uint64_t max_age_runs = 2) noexcept {
        for (auto it = tracks_.begin(); it != tracks_.end();) {
            if (tick_ > it->second.last_seen && (tick_ - it->second.last_seen) > max_age_runs)
                it = tracks_.erase(it);
            else
                ++it;
        }
    }

    void clear() noexcept {
        tracks_.clear();
        order_.clear();
        own_indices_.clear();
        tick_ = 0;
        step_seq_ = 0;
    }

    // Schedules `candidates[0..count)` using `now_ns()` (monotonic nanoseconds).
    // Calls `on_step(id, real_seconds)` for each character chosen to step and `on_skip(id)` for each left out.
    template <class ClockNs, class OnStep, class OnSkip>
    Summary run(const Candidate* candidates, size_t count, ClockNs&& now_ns, OnStep&& on_step, OnSkip&& on_skip) {
        Summary summary{};
        const uint64_t run_id = ++tick_;
        if (!candidates || count == 0) return summary;
        own_indices_.clear();
        order_.clear();
        own_indices_.reserve(2);
        order_.reserve(count);

        for (size_t i = 0; i < count; ++i) {
            const Candidate& c = candidates[i];
            Track& tr = tracks_[c.id];
            tr.last_seen = run_id;
            if (sv1::detail::finite(c.seconds) && c.seconds >= 0.0)
                tr.pending_seconds += c.seconds;
            else
                tr.pending_seconds = c.seconds;

            if (c.own_player) {
                own_indices_.push_back(i);
            } else if (c.distant && tr.last_stepped > 0 && tr.skip_next_distant) {
                ++tr.waited;
                ++summary.skipped_distant;
            } else {
                order_.push_back(i);
            }
        }

        const int64_t start_ns = now_ns();
        const int64_t limit_ns = limit_us_ > INT64_MAX / 1000 ? INT64_MAX : limit_us_ * 1000;

        for (size_t idx : own_indices_) {
            const Candidate& c = candidates[idx];
            Track& tr = tracks_[c.id];
            const double dt = tr.pending_seconds;
            tr.pending_seconds = 0.0;
            tr.last_stepped = ++step_seq_;
            tr.waited = 0;
            tr.skip_next_distant = false;
            on_step(c.id, dt);
            ++summary.stepped;
        }

        if (summary.skipped_distant) {
            for (size_t i = 0; i < count; ++i) {
                const Candidate& c = candidates[i];
                if (c.own_player || !c.distant) continue;
                Track& tr = tracks_[c.id];
                if (!tr.skip_next_distant) continue;
                tr.skip_next_distant = false;
                on_skip(c.id);
            }
        }

        // Break ties by input order without stable_sort's per-frame temporary buffer.
        std::sort(order_.begin(), order_.end(), [&](size_t a, size_t b) {
            const Track& ta = tracks_.at(candidates[a].id);
            const Track& tb = tracks_.at(candidates[b].id);
            if (ta.waited != tb.waited) return ta.waited > tb.waited;
            if (ta.last_stepped != tb.last_stepped) return ta.last_stepped < tb.last_stepped;
            return a < b;
        });

        for (size_t idx : order_) {
            const Candidate& c = candidates[idx];
            Track& tr = tracks_[c.id];
            const int64_t elapsed_ns = now_ns() - start_ns;
            const bool overdue = summary.stepped == own_indices_.size() && tr.waited > 0;
            if (summary.stepped > 0 && elapsed_ns >= limit_ns && !overdue) {
                ++tr.waited;
                tr.skip_next_distant = false;
                on_skip(c.id);
                ++summary.skipped_budget;
                continue;
            }
            const double dt = tr.pending_seconds;
            tr.pending_seconds = 0.0;
            tr.last_stepped = ++step_seq_;
            tr.waited = 0;
            tr.skip_next_distant = c.distant;
            on_step(c.id, dt);
            ++summary.stepped;
        }

        return summary;
    }

    template <class ClockNs, class OnStep, class OnSkip>
    Summary run(const std::vector<Candidate>& candidates, ClockNs&& now_ns, OnStep&& on_step, OnSkip&& on_skip) {
        return run(candidates.data(), candidates.size(), std::forward<ClockNs>(now_ns), std::forward<OnStep>(on_step),
                   std::forward<OnSkip>(on_skip));
    }

private:
    struct Track {
        double pending_seconds = 0.0;
        uint64_t last_stepped = 0;
        uint64_t last_seen = 0;
        uint64_t waited = 0;
        bool skip_next_distant = false;
    };

    int64_t limit_us_ = kBudgetLimitUs;
    uint64_t tick_ = 0;
    uint64_t step_seq_ = 0;
    std::unordered_map<uint64_t, Track> tracks_;
    std::vector<size_t> own_indices_;
    std::vector<size_t> order_;
};

}  // namespace ksm
