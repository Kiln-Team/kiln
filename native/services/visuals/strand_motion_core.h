// SPDX-License-Identifier: MIT
// gate: binder visuals (game-free strand motion runtime around kiln::strands::v1: Style, Motion, Scratch, body shapes,
// Budget, player rest pose store and wind velocity conversion; docs/re/bone-layer.md, tests/strand_motion_test.cpp)
//
// Builds solver state from cooked KBN1/KST1 bone sets (`kop::Set` + `kst::File`) and the player skeleton's rest pose,
// steps strands without game reads or per-step allocations, and schedules characters within a per-slice time budget.
#pragma once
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
#include <unordered_map>
#include <utility>
#include <vector>

#include "own_pose_core.h"
#include "strand_file_core.h"

namespace ksm {

// kiln-game-value: kept: bone_clip_core.h's count of the player's joints
inline constexpr uint32_t kGameJoints = kop::kGameJoints;
inline constexpr uint32_t kMaxOwn = kop::kMaxOwn;
// kiln-game-value: not a game value: Kiln's own body shape catalog size and reserved slots (FOR-KILN.md)
inline constexpr uint32_t kBodyShapeCount = 14;
// kiln-game-value: not a game value: 16 of the solver's 32 collider slots reserved for body shapes (14..15 reserved)
inline constexpr uint32_t kBodyShapeSlots = kst::kBodyColliderSlots;
// kiln-game-value: not a game value: solver state and scratch alignment (kiln::strands::v1::state_alignment)
inline constexpr size_t kStateAlignment = 16;
// kiln-game-value: not a game value: per-slice time limit in microseconds (matches kbr::kSliceTime)
inline constexpr int64_t kBudgetLimitUs = 400;
// kiln-game-value: not a game value: unphased mean breeze speed in m/s (matches klw::kSpeed; solver adds gust phase)
inline constexpr float kWindSpeedMps = 4.0f;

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

inline bool finite_f(float v) noexcept { return std::isfinite(v); }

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
    if (!std::isfinite(speed_mps) || speed_mps < 0.0f || speed_mps > 500.0f) return false;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(direction[i])) return false;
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
        const size_t aligned = (bytes + kStateAlignment - 1) & ~(kStateAlignment - 1);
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
        auto refuse = [&](const char* reason) -> std::shared_ptr<const Style> {
            if (why) *why = reason;
            return nullptr;
        };
        if (!file.has_strands) return refuse("the bone set has no KST1 strand block");
        if (file.solver_version != kst::kSolverVersion) return refuse("the strand solver version is not supported");
        if (set.own() < 2 || set.own() > kMaxOwn) return refuse("the strand set must have between 2 and 153 own bones");
        if (set.own() != file.set.own() || set.parents != file.set.parents)
            return refuse("the bone set does not match the parsed KST1 file");
        if (set.swings_only) return refuse("a strand set cannot also use legacy swing");
        if (file.strands.empty() || file.strands.size() > kst::kMaxStrands)
            return refuse("the strand set has an invalid strand count");
        if (!valid_player_rest(rest)) return refuse("the player rest pose is invalid");

        try {
            auto style = std::shared_ptr<Style>(new Style());
            style->set_number_ = set.number;
            style->own_ = set.own();
            style->strand_count_ = static_cast<uint32_t>(file.strands.size());
            style->collider_count_ = static_cast<uint32_t>(file.colliders.size());
            style->female_ = female;
            style->rest_own_ = set.rest;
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
    uint32_t strand_count() const noexcept { return strand_count_; }
    uint32_t collider_count() const noexcept { return collider_count_; }
    bool female() const noexcept { return female_; }
    size_t state_bytes() const noexcept { return state_bytes_; }
    size_t workspace_bytes() const noexcept { return workspace_bytes_; }
    const kop::Joint* rest_own() const noexcept { return rest_own_.data(); }

private:
    Style() = default;

    uint32_t set_number_ = 0;
    uint32_t own_ = 0;
    uint32_t strand_count_ = 0;
    uint32_t collider_count_ = 0;
    bool female_ = false;
    size_t state_bytes_ = 0;
    size_t workspace_bytes_ = 0;
    std::vector<kop::Joint> rest_own_;
};

inline bool Scratch::reserve(const Style& style) noexcept { return reserve(style.workspace_bytes()); }

// One per character and set, or per figure and set: owns the aligned solver state and the last solved own joints.
// Change of `female`, set or style requires a new Motion instance.
class Motion {
public:
    Motion() noexcept = default;

    explicit Motion(std::shared_ptr<const Style> style) noexcept {
        if (!style || style->own_joints() == 0) return;
        try {
            last_.assign(style->rest_own(), style->rest_own() + style->own_joints());
        } catch (...) {
            return;
        }
        style_ = std::move(style);
        valid_ = true;
    }

    ~Motion() noexcept = default;
    Motion(const Motion&) = delete;
    Motion& operator=(const Motion&) = delete;
    Motion(Motion&& other) noexcept
        : style_(std::move(other.style_)),
          last_(std::move(other.last_)),
          valid_(std::exchange(other.valid_, false)),
          has_last_(std::exchange(other.has_last_, false)) {}
    Motion& operator=(Motion&& other) noexcept {
        if (this != &other) {
            style_ = std::move(other.style_);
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
    // On refusal returns false and leaves `own_out` holding `frame.pose`'s own joints (or the style's rest when
    // `frame.pose` or `frame.count` cannot be read safely).
    bool step(const Frame& frame, kop::Joint* own_out, Scratch&) noexcept {
        if (!own_out || !valid_ || !style_) return false;
        const uint32_t own = style_->own_joints();
        const bool readable = frame.pose != nullptr && frame.count == kGameJoints + own;
        auto write_rest = [&]() noexcept {
            if (readable)
                std::memcpy(own_out, frame.pose + kGameJoints, static_cast<size_t>(own) * sizeof(kop::Joint));
            else
                std::memcpy(own_out, style_->rest_own(), static_cast<size_t>(own) * sizeof(kop::Joint));
        };
        if (!readable || frame.female != style_->female()) {
            write_rest();
            return false;
        }
        if (frame.jumped) start_from_rest();
        // Stand-in rest-shape path: replaced by the kiln::strands::v1 solver in the next commit.
        write_rest();
        std::memcpy(last_.data(), own_out, static_cast<size_t>(own) * sizeof(kop::Joint));
        has_last_ = true;
        return true;
    }

    // Copies the last solved own joints into `own_out` (or the configured rest pose before any solved step).
    void last(kop::Joint* own_out) const noexcept {
        if (!own_out || !valid_ || !style_) return;
        std::memcpy(own_out, last_.data(), static_cast<size_t>(style_->own_joints()) * sizeof(kop::Joint));
    }

    void start_from_rest() noexcept {
        if (!valid_ || !style_) return;
        std::memcpy(last_.data(), style_->rest_own(), static_cast<size_t>(style_->own_joints()) * sizeof(kop::Joint));
        has_last_ = false;
    }

private:
    std::shared_ptr<const Style> style_;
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
// - When time runs past `limit_us()` (default 400 us), whoever waited longest goes first; skipped characters keep
//   accumulating their real seconds and show `last()` on the new 102 joints.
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
    }

    // Schedules `candidates[0..count)` using `now_ns()` (monotonic nanoseconds).
    // Calls `on_step(id, real_seconds)` for each character chosen to step and `on_skip(id)` for each left out.
    template <class ClockNs, class OnStep, class OnSkip>
    Summary run(const Candidate* candidates, size_t count, ClockNs&& now_ns, OnStep&& on_step, OnSkip&& on_skip) {
        Summary summary{};
        if (!candidates || count == 0) return summary;
        const uint64_t run_id = ++tick_;
        own_indices_.clear();
        order_.clear();
        own_indices_.reserve(2);
        order_.reserve(count);

        for (size_t i = 0; i < count; ++i) {
            const Candidate& c = candidates[i];
            Track& tr = tracks_[c.id];
            tr.last_seen = run_id;
            if (std::isfinite(c.seconds) && c.seconds >= 0.0)
                tr.pending_seconds += c.seconds;
            else
                tr.pending_seconds = c.seconds;

            if (c.own_player) {
                own_indices_.push_back(i);
            } else if (c.distant && tr.last_stepped > 0 && tr.skip_next_distant) {
                tr.skip_next_distant = false;
                on_skip(c.id);
                ++summary.skipped_distant;
            } else {
                order_.push_back(i);
            }
        }

        std::stable_sort(order_.begin(), order_.end(), [&](size_t a, size_t b) {
            const Track& ta = tracks_[candidates[a].id];
            const Track& tb = tracks_[candidates[b].id];
            if (ta.last_stepped != tb.last_stepped) return ta.last_stepped < tb.last_stepped;
            return ta.waited > tb.waited;
        });

        const int64_t start_ns = now_ns();
        const int64_t limit_ns = limit_us_ * 1000;

        for (size_t idx : own_indices_) {
            const Candidate& c = candidates[idx];
            Track& tr = tracks_[c.id];
            const double dt = tr.pending_seconds;
            tr.pending_seconds = 0.0;
            tr.last_stepped = run_id;
            tr.waited = 0;
            tr.skip_next_distant = false;
            on_step(c.id, dt);
            ++summary.stepped;
        }

        for (size_t idx : order_) {
            const Candidate& c = candidates[idx];
            Track& tr = tracks_[c.id];
            const int64_t elapsed_ns = now_ns() - start_ns;
            if (summary.stepped > 0 && elapsed_ns >= limit_ns) {
                ++tr.waited;
                tr.skip_next_distant = false;
                on_skip(c.id);
                ++summary.skipped_budget;
                continue;
            }
            const double dt = tr.pending_seconds;
            tr.pending_seconds = 0.0;
            tr.last_stepped = run_id;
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
    std::unordered_map<uint64_t, Track> tracks_;
    std::vector<size_t> own_indices_;
    std::vector<size_t> order_;
};

}  // namespace ksm
