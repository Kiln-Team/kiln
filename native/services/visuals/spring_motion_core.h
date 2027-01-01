// SPDX-License-Identifier: MIT
// gate: binder visuals (springs on mods' own bones, the game-free part: one body's springs made ready, and one character's
// motion of them; docs/re/bone-layer.md, tests/spring_motion_test.cpp)
//
// Since 0.2.0-dev.33.46 (mod API 0.2.86). A spring is a mass that hangs on one own bone: it stays behind when the bone's
// place moves, swings back and takes the bone with it. It is the last layer of a pose before the strands: rest, clips,
// shape, turns by code and proportions are in the pose already, and the strands step on what comes out of here.
//
// P is where those layers put the bone in the world, y the mass's place beside P, in world axes and metres of the
// character (world metres divided by its height). Over one frame P moves in a straight line with the speed V:
//   y'' + (2 damping omega + drag) y' + omega^2 y = -drag (V - wind w) + gravity 9.81 (down - rest down)
// and at the frame's start y' changes by -(the weighted change of V). That is solved exactly, with the limits too: the
// moment the mass reaches one is found inside the frame. No frame is too long for it, and a free mass goes one way at every
// frame rate, but for what a straight line between two frames leaves out. A mass thrown from limit to limit comes off them a
// little earlier or later at another rate, as a push is only known once a frame (tests/spring_motion_test.cpp has the figures).
//
// The spring frame: limits, "up" and "level" at rest are in the character's upright axes at the bind pose, in the game's
// space, carried along by the anchor (the bone's parent). A spring's `frame` turns a vector in the anchor's own axes into that
// frame. It is the anchor's turn in the model at the bind pose. The records are KRG1's as strand_file_core.h reads them.
//
// Tuning (since 1.0.5): mods multiply a spring's numbers while it swings (kop::SpringTuning). The products stay within the ranges a
// cooked spring has, and the limits, max_tilt and max_squash are never touched. The mass keeps its place and its speed; the factors
// go over to new ones within kEases, as those of what is drawn (strength, tilt, squash) would make the bone jump otherwise.
#pragma once

#if defined(__FAST_MATH__) || defined(_M_FP_FAST)
#error "spring_motion_core.h requires strict floating point (no -ffast-math or /fp:fast)"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <utility>
#include <vector>

#include "body_proportions_core.h"
#include "own_pose_core.h"
#include "strand_file_core.h"
#include "strand_motion_core.h"

namespace ksp {

constexpr uint32_t kGameJoints = kop::kGameJoints;
constexpr uint32_t kMaxOwn = kop::kMaxOwn;
// kiln-game-value: not a game value: Kiln's own limit of a player's or a mod's strength
constexpr float kMaxStrength = 4.f;
// kiln-game-value: not a game value: gravity in m/s^2, which a spring's `gravity` counts in
constexpr double kGravity = 9.81;
// kiln-game-value: not a game value: from rest after a longer pause (s), a longer way (m) or a higher speed (m/s) in one frame
constexpr double kMaxPause = 0.25, kMaxJump = 3.0, kMaxSpeed = 60.0;
// kiln-game-value: not a game value: metres: an offset under kStill leaves the bone's joint as it came, bit for bit, and a
// mass nothing pulls is put to rest under kAsleep (its way there never ends, and gets slow in numbers near zero)
constexpr double kStill = 1e-7, kAsleep = 1e-9;
// kiln-game-value: not a game value: seconds in which a changed strength or tuning takes over
constexpr double kEases = 0.15;

struct Frame {
    double seconds = 0.0;              // real seconds since this Motion's last step, never capped by the caller
    const kop::Joint* pose = nullptr;  // the full input: 102 finished joints, then the own ones after layers 1 to 5
    uint32_t count = 0;                // 102 + own, else the step is refused
    ksm::Place world{};
    float wind[3]{0.f, 0.f, 0.f};      // the breeze in the world, m/s, as ksm::world_wind gives it: the gusts are added here
    float strength = 1.f;              // the player's setting times the mod's, 0 to 4
    const kop::SpringTuning* tunings = nullptr;  // one per spring of the style (Style::tunings), or null: as cooked
    const float* shape_sizes = nullptr;  // three per own joint: the scale of the character's shape, or null: no shape
    const float* thickness = nullptr;    // 102 factors, or null: the same as ksm::Frame's
    bool female = false;
    bool jumped = false;  // teleport, another world or pose: from rest
    uint64_t look = 0;    // any number that changes with the shape or the proportions: that moves P and is no movement
};

namespace detail {

struct Vec {
    double x = 0, y = 0, z = 0;
    double operator[](int i) const noexcept { return i == 0 ? x : i == 1 ? y : z; }
};
inline Vec operator+(const Vec& a, const Vec& b) noexcept { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec operator-(const Vec& a, const Vec& b) noexcept { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec operator*(const Vec& a, double k) noexcept { return {a.x * k, a.y * k, a.z * k}; }
inline double dot(const Vec& a, const Vec& b) noexcept { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec cross(const Vec& a, const Vec& b) noexcept {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline double length(const Vec& a) noexcept { return std::sqrt(dot(a, a)); }
inline Vec vec(const float* v) noexcept { return {v[0], v[1], v[2]}; }
inline Vec vec(const kst::Vec3& v) noexcept { return {v.x, v.y, v.z}; }
inline bool finite(const Vec& a) noexcept { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }

struct Turn {
    double x = 0, y = 0, z = 0, w = 1;
};
inline Turn turn(const float* q) noexcept {
    const double n = 1.0 / std::sqrt(double{q[0]} * q[0] + double{q[1]} * q[1] + double{q[2]} * q[2] + double{q[3]} * q[3]);
    return {q[0] * n, q[1] * n, q[2] * n, q[3] * n};
}
inline Turn back(const Turn& q) noexcept { return {-q.x, -q.y, -q.z, q.w}; }
inline Turn operator*(const Turn& a, const Turn& b) noexcept {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
// Half way from a to b, the short way.
inline Turn middle(const Turn& a, const Turn& b) noexcept {
    const double sign = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0 ? -1 : 1;
    const Turn q{a.x + b.x * sign, a.y + b.y * sign, a.z + b.z * sign, a.w + b.w * sign};
    const double n = 1.0 / std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);  // at least 1: they are 180 degrees apart at most
    return {q.x * n, q.y * n, q.z * n, q.w * n};
}
inline Vec rotate(const Turn& q, const Vec& v) noexcept {
    const Vec u{q.x, q.y, q.z};
    const Vec t = cross(u, v) * 2.0;
    return v + t * q.w + cross(u, t);
}

// Columns: where a joint's own axes point, times their sizes. A size of three numbers above a turned child shears it, as
// the engine's matrices do.
struct Axes {
    Vec x{1, 0, 0}, y{0, 1, 0}, z{0, 0, 1};
};
inline Vec operator*(const Axes& a, const Vec& v) noexcept { return a.x * v.x + a.y * v.y + a.z * v.z; }
inline Axes operator+(const Axes& a, const Axes& b) noexcept { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Axes operator-(const Axes& a, const Axes& b) noexcept { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Axes axes(const Turn& q, const Vec& size) noexcept {
    return {rotate(q, {size.x, 0, 0}), rotate(q, {0, size.y, 0}), rotate(q, {0, 0, size.z})};
}
// The v with a * v = to. False: the axes span no space a number can hold.
inline bool solve(const Axes& a, const Vec& to, Vec& v) noexcept {
    const Vec yz = cross(a.y, a.z);
    const double volume = dot(a.x, yz);
    if (!(std::fabs(volume) > 1e-200)) return false;
    v = Vec{dot(to, yz), dot(to, cross(a.z, a.x)), dot(to, cross(a.x, a.y))} * (1.0 / volume);
    return finite(v);
}

// A joint in the world: metres from the character's own place, world axes.
struct Placed {
    Vec at;
    Turn turn;
    Axes axes;
    double height = 1;  // the character's: its drawn scale times its root's
};

inline bool usable(const kop::Joint& j) noexcept {
    double n = 0;
    for (float f : j.turn) n += double{f} * f;
    bool fits = n > 0.25 && n < 4.0;
    for (int i = 0; i < 3; ++i) fits = fits && std::fabs(j.place[i]) <= 1e5f && j.size[i] > 1e-6f && j.size[i] <= 1e6f;
    return fits;  // not a number compares false
}

inline bool usable(const Frame& f) noexcept {
    double n = 0;
    for (float q : f.world.turn) n += double{q} * q;
    bool fits = n > 0.25 && n < 4.0;
    for (int i = 0; i < 3; ++i)
        fits = fits && std::fabs(f.world.at[i]) <= 1e15 && f.world.size[i] > 1e-6f && f.world.size[i] <= 1e6f &&
               std::fabs(f.wind[i]) <= 500.f;
    return fits;
}

// ---- one axis of a damped spring with a steady pull, solved in closed form ----

struct Decay {
    double loss = 0, pull = 0;  // half the damping term, omega squared
    double rate = 0;            // of the swing, or of the two ways of creeping back
    bool swings = false;

    Decay(double c, double omega) noexcept : loss(c), pull(omega * omega) {
        const double d = pull - loss * loss;
        swings = d > 0;
        rate = std::sqrt(std::fabs(d));
    }
};
// How much of the start's place and of its speed is left after t seconds.
struct Fade {
    double place = 1, speed = 0;
};
inline Fade after(const Decay& k, double t) noexcept {
    const double a = k.rate * t;
    if (k.swings) {
        const double e = std::exp(-k.loss * t);
        return {e * std::cos(a), a > 1e-8 ? e * std::sin(a) / k.rate : e * t};
    }
    const double e = std::exp(-k.pull / (k.loss + k.rate) * t), gone = -std::expm1(-2 * a);
    return {e * (1 - gone / 2), a > 1e-8 ? e * gone / (2 * k.rate) : e * t};
}
inline void move(const Decay& k, const Fade& l, double eq, double& x, double& v) noexcept {
    const double u = x - eq, push = v + k.loss * u;
    const double speed = v * l.place - (k.loss * v + k.pull * u) * l.speed;
    x = eq + u * l.place + push * l.speed;
    v = speed;
}

// When the path from (x, v) first leaves lo..hi within `end` seconds; below 0: it doesn't. The path goes one way up to its
// first turning point and the other way up to its second. The later ones are nearer to `eq` than these two.
inline double leaves(const Decay& k, double x, double v, double eq, double lo, double hi, double end) noexcept {
    constexpr double kPi = 3.14159265358979323846, kNever = 1e300;
    const double a = k.rate * v, b = k.loss * v + k.pull * (x - eq);
    double peaks[2] = {kNever, kNever};
    if (k.swings) {
        double angle = std::atan2(a, b);
        if (!(angle > 0)) angle += kPi;
        peaks[0] = angle / k.rate;
        peaks[1] = peaks[0] + kPi / k.rate;
    } else if (b != 0 && v / b > 0) {
        const double part = a / b;
        if (part < 1) peaks[0] = part > 1e-6 ? std::atanh(part) / k.rate : v / b;
    }
    double from = 0;
    for (double peak : peaks) {
        const double to = std::min(peak, end);
        double there = x, speed = v;
        move(k, after(k, to), eq, there, speed);
        if (there > hi || there < lo) {
            const double sign = there > hi ? 1 : -1, limit = there > hi ? hi : lo;
            double in = from, out = to, t = to;
            for (int i = 0; i < 60 && out - in > 1e-12; ++i) {
                const double miss = there - limit;
                (sign * miss > 0 ? out : in) = t;
                if (std::fabs(miss) < 1e-13) break;
                t -= miss / speed;
                if (!(t > in && t < out)) t = 0.5 * (in + out);
                there = x, speed = v;
                move(k, after(k, t), eq, there, speed);
            }
            return t;
        }
        if (to >= end) break;
        from = to;
    }
    return -1;
}

// One axis over a frame, between its limits: at one the speed into it is gone, and the mass stays there for as long as it is
// pulled that way. `push` is the frame's change of P's speed, which `v` has in it already. It stands for a push that lasted
// about a frame: a mass at a limit stays there until the spring's pull has used up what was pushing it on. Without that it
// would come off a little in every frame, and further the longer the frames are.
inline void advance(const Decay& k, const Fade& whole, double eq, double lo, double hi, double push, double seconds, double& x,
                    double& v) noexcept {
    if (!(lo < hi)) {
        x = lo, v = 0;
        return;
    }
    double left = seconds;
    // From one limit it can still swing over to the other, but not back again.
    for (int hits = 0; hits < 4; ++hits) {
        const double side = x >= hi ? 1 : x <= lo ? -1 : 0;
        if (side != 0 && side * v >= 0) {
            x = side > 0 ? hi : lo;
            const double pull = k.pull * side * (x - eq), pushed = std::min(side * v, std::max(side * push, 0.0));
            v = 0, push = 0;
            if (!(pull > 0)) return;
            left -= pushed / pull;
            if (!(left > 0)) return;
        }
        const double u = x - eq, reach = std::sqrt(u * u + v * v / k.pull);  // it never swings wider than this
        const double t = eq + reach <= hi && eq - reach >= lo ? -1 : leaves(k, x, v, eq, lo, hi, left);
        if (t < 0) {
            move(k, left == seconds ? whole : after(k, left), eq, x, v);
            x = std::clamp(x, lo, hi);
            return;
        }
        move(k, after(k, t), eq, x, v);
        x = hi - x < x - lo ? hi : lo;  // by its place: where it only touches one, its speed is about 0
        left -= t;
    }
}

// The breeze with its gusts: the three waves the game's own lines and the strands get, by the place it blows at.
inline Vec gust(const Vec& air, double seconds, const Vec& at) noexcept {
    const double speed = length(air);
    if (speed < 1e-6) return {};
    const Vec to = air * (1.0 / speed);
    const double t = (seconds - 0.125 * (at.x * to.x + at.z * to.z) - 0.1 * (at.x * to.z - at.z * to.x)) * 6.283185307179586;
    return air * (1 + (std::cos(t / 5.87214) + std::cos(t / 2.32711) + std::cos(t / 0.94484)) * (2.5 / 12));
}

// A share with its ceiling at a strength: under 1 both shrink, over 1 only the share grows.
inline double capped(double share, double most, double strength) noexcept {
    return std::min(share * strength, most * std::min(strength, 1.0));
}

}  // namespace detail

// One set's springs made ready for one body: immutable, shared by the motions of every character that wears it.
class Style {
public:
    // A set's springs for one of its bodies. `player_parents`: the player skeleton's 102, 0xffff: none. Null with a reason when
    // refused; also for a body without springs.
    static std::shared_ptr<const Style> make(const kst::File& file, const uint16_t* player_parents, bool female,
                                             const char** why = nullptr) noexcept {
        const kst::Body& body = file.body(female);
        return make(file.set, body.springs, body.rest, player_parents, female, why);
    }

    // `springs`: ascending by joint. `own_rest`: the body's, one per own bone.
    static std::shared_ptr<const Style> make(const kop::Set& set, const std::vector<kst::Spring>& springs,
                                             const std::vector<kop::Joint>& own_rest, const uint16_t* player_parents,
                                             bool female, const char** why = nullptr) noexcept {
        using namespace detail;
        if (why) *why = nullptr;
        auto refuse = [&](const char* reason) -> std::shared_ptr<const Style> {
            if (why) *why = reason;
            return nullptr;
        };
        const uint32_t own = set.own();
        if (!own || own > kMaxOwn || set.parents.size() != own || own_rest.size() != own)
            return refuse("the set's bones, parents and rests don't match");
        if (springs.empty() || springs.size() > own) return refuse("it has no spring, or more than it has bones");
        if (!player_parents) return refuse("the player skeleton's parents are not known yet");
        if (set.swings_only || std::any_of(set.swings.begin(), set.swings.end(), [](uint8_t s) { return s != 0; }))
            return refuse("a set with springs can't have bones that swing by themselves");
        for (uint32_t j = 0; j < kGameJoints; ++j)
            if (player_parents[j] != 0xffffu && player_parents[j] >= j) return refuse("a player bone's parent doesn't come before it");
        for (uint32_t j = 0; j < own; ++j)
            if (set.parents[j] >= kGameJoints + j || !usable(own_rest[j])) return refuse("a bone's parent or rest can't be used");
        auto parent_of = [&](uint32_t j) { return j < kGameJoints ? player_parents[j] : set.parents[j - kGameJoints]; };

        try {
            auto style = std::shared_ptr<Style>(new Style());
            style->own_ = own;
            style->female_ = female;

            // Every joint above a spring, parents first.
            std::vector<uint8_t> needed(kGameJoints + own);
            for (size_t i = 0; i < springs.size(); ++i) {
                const uint32_t joint = springs[i].joint;
                if (joint < kGameJoints || joint >= kGameJoints + own) return refuse("a spring's bone isn't one of the set's own");
                if (i && joint <= springs[i - 1].joint) return refuse("the springs aren't in their bones' order, or two share a bone");
                std::array<float, kst::kSpringFloats> values;
                kst::SpringSettings checked;
                const char* wrong = nullptr;
                kst::pack_spring(springs[i].settings, values);
                if (!kst::detail::decode_spring(values.data(), checked, &wrong)) return refuse(wrong);
                for (uint32_t j = parent_of(joint); j != 0xffffu && !needed[j]; j = parent_of(j)) needed[j] = 1;
            }
            std::vector<int16_t> index(kGameJoints + own, -1);
            for (uint32_t j = 0; j < kGameJoints + own; ++j) {
                if (!needed[j]) continue;
                const uint32_t up = parent_of(j);
                index[j] = static_cast<int16_t>(style->chain_.size());
                style->chain_.push_back({static_cast<uint16_t>(j), up == 0xffffu ? int16_t{-1} : index[up]});
            }

            style->bones_.reserve(springs.size());
            for (const kst::Spring& spring : springs) {
                const kst::SpringSettings& s = spring.settings;
                const uint32_t joint = spring.joint;
                const float upright[4] = {s.frame.x, s.frame.y, s.frame.z, s.frame.w};
                Bone b;
                b.joint = spring.joint;
                b.anchor = index[parent_of(joint)];
                b.settings = s;
                b.cooked = numbers(s);
                b.drag = s.drag, b.wind = s.wind;
                b.max_tilt = s.max_tilt * kRadians, b.max_squash = s.max_squash;
                b.lo = vec(s.min_offset), b.hi = vec(s.max_offset);
                b.from_frame = back(turn(upright));

                // The bone's own direction: to the bones that hang on it. A last bone points along its Y axis, as Blender
                // makes bones.
                for (uint32_t c = joint + 1; c < kGameJoints + own; ++c)
                    if (parent_of(c) == joint) b.along = b.along + vec(own_rest[c - kGameJoints].place);
                const double reach = length(b.along);
                b.along = reach > 1e-4 ? b.along * (1 / reach) : Vec{0, 1, 0};

                // The axis squash works along, chosen at rest: a clip that turns the bone must not make it jump to another.
                const Vec up = rotate(back(turn(own_rest[joint - kGameJoints].turn)), rotate(b.from_frame, {0, 1, 0}));
                for (int a = 1; a < 3; ++a)
                    if (std::fabs(up[a]) > std::fabs(up[b.up]) + 1e-6) b.up = a;

                // Its thickness is its nearest player bone's, if it takes one: a bone of the head's block always the head's.
                if (spring.scale_with_bone_size) {
                    b.scales = true;
                    uint32_t a = joint;
                    while (a >= kGameJoints) {
                        b.sized_by.push_back(static_cast<uint16_t>(a - kGameJoints));
                        a = parent_of(a);
                    }
                    if (kbl::in_head(a))
                        b.thick = kbl::kHead;
                    else if (set.has(joint - kGameJoints, kop::kFollows))
                        b.thick = static_cast<int16_t>(a);
                }
                style->bones_.push_back(std::move(b));
            }
            style->workspace_bytes_ = springs.size() * sizeof(kop::Joint) + style->chain_.size() * sizeof(Placed);
            return style;
        } catch (...) {
            return refuse("out of memory while preparing springs");
        }
    }

    uint32_t own_joints() const noexcept { return own_; }
    uint32_t spring_count() const noexcept { return static_cast<uint32_t>(bones_.size()); }
    bool female() const noexcept { return female_; }
    // The factors of each spring out of a set's rows, for Frame::tunings: the set's times the bone's. Empty without rows.
    void tunings(const std::vector<kop::TuningRow>& rows, std::vector<kop::SpringTuning>& out) const {
        out.assign(rows.empty() ? 0 : bones_.size(), {});
        for (size_t i = 0; i < out.size(); ++i)
            for (const kop::TuningRow& r : rows)
                if (!r.joint || r.joint == bones_[i].joint)
                    out[i].each(r.by, [](float& all, float one) { all = std::min(all * one, 1e6f); });
    }
    // What the Scratch given to step() needs to hold. The strands' can be the same one.
    size_t workspace_bytes() const noexcept { return workspace_bytes_; }

private:
    friend class Motion;
    Style() = default;

    static constexpr double kRadians = 3.14159265358979323846 / 180, kCentimetres = 100;
    // Those of a spring's numbers that a tuning changes, in the units of the motion.
    struct Numbers {
        double omega = 1, loss = 0, linear = 1, vertical = 1, angular = 1, gravity = 0;
        double tilt = 0, squash = 0;  // radians and shares per metre
    };
    static Numbers numbers(const kst::SpringSettings& s) noexcept {
        return {s.omega, double{s.damping} * s.omega + 0.5 * s.drag, s.inertia.x, s.inertia.y, s.inertia.z, kGravity * s.gravity,
                s.tilt * kRadians * kCentimetres, s.squash * kCentimetres};
    }
    static Numbers tuned(kst::SpringSettings s, const kop::SpringTuning& by) noexcept {
        s.omega *= by.stiffness, s.damping *= by.damping, s.gravity *= by.gravity;
        for (float* v : {&s.inertia.x, &s.inertia.y, &s.inertia.z}) *v *= by.inertia;
        s.tilt *= by.tilt, s.squash *= by.squash;
        kst::detail::clamp_spring(s);
        return numbers(s);
    }

    struct Link {
        uint16_t joint;
        int16_t up;  // in chain_, -1: the character's own place
    };
    struct Bone {
        uint16_t joint = 0;
        int16_t anchor = 0;  // in chain_
        int16_t thick = -1;  // the player bone whose thickness it takes, -1: none
        int up = 0;
        bool scales = false;
        kst::SpringSettings settings;
        Numbers cooked;
        double drag = 0, wind = 0, max_tilt = 0, max_squash = 0;  // radians and a share
        detail::Vec lo, hi, along;
        detail::Turn from_frame;          // the spring frame's vectors into the anchor's axes
        std::vector<uint16_t> sized_by;   // itself and the own bones above it: the engine hands a size down
    };

    uint32_t own_ = 0;
    bool female_ = false;
    size_t workspace_bytes_ = 0;
    std::vector<Link> chain_;
    std::vector<Bone> bones_;
};

// One per character and set, or per figure and set. Another set, body or Style needs a new one. Not for two threads at once.
class Motion {
public:
    Motion() noexcept = default;
    explicit Motion(std::shared_ptr<const Style> style) noexcept {
        if (!style) return;
        try {
            states_.resize(style->bones_.size());
        } catch (...) {
            return;
        }
        style_ = std::move(style);
    }

    explicit operator bool() const noexcept { return valid(); }
    bool valid() const noexcept { return style_ != nullptr; }
    const std::shared_ptr<const Style>& style() const noexcept { return style_; }

    // One frame, without allocating or throwing. `own` gets every own joint: the pose's, with the springs' bones moved. It may
    // be the pose's own memory (frame.pose + 102); then only the springs' bones are written. False: the frame can't be used,
    // `own` has the pose's joints and the next step starts from rest. At strength 0 the bones go back to their places within kEases;
    // after that a step does nothing at all, and more than 0 starts from rest.
    bool step(const Frame& frame, kop::Joint* own, ksm::Scratch& scratch) noexcept {
        using namespace detail;
        if (!valid()) return false;
        if (frame.jumped) start_from_rest();
        const uint32_t count = style_->own_;
        if (!own || !frame.pose || frame.count != kGameJoints + count) {
            start_from_rest();
            return false;
        }
        if (own != frame.pose + kGameJoints) std::memmove(own, frame.pose + kGameJoints, count * sizeof(kop::Joint));
        const double strength = frame.strength > 0 ? std::min(frame.strength, kMaxStrength) : 0.f;  // not a number: 0
        if (strength == 0 && at_rest()) return true;
        if (frame.female != style_->female_ || !(frame.seconds >= 0) || !std::isfinite(frame.seconds) || !usable(frame) ||
            !scratch.data() || scratch.capacity() < style_->workspace_bytes_) {
            start_from_rest();
            return false;
        }
        if (frame.seconds == 0) {
            last(own);
            return true;
        }
        if (frame.seconds > kMaxPause) start_from_rest();
        if (!settle(frame, strength)) {
            start_from_rest();
            return true;
        }

        auto* came = static_cast<kop::Joint*>(scratch.data());  // the springs' joints as they came, for a second pass
        auto* placed = reinterpret_cast<Placed*>(came + states_.size());
        Result r = pass(frame, own, came, placed);
        if (r == Result::kJumped) {
            put_back(own, came);
            start_from_rest();
            (void)settle(frame, strength);
            r = pass(frame, own, came, placed);
        }
        if (r != Result::kDone) {
            put_back(own, came);
            start_from_rest();
            return false;
        }
        std::copy_n(frame.world.at, 3, at_);
        look_ = frame.look;
        time_ += frame.seconds;
        known_ = std::min(known_ + 1, 2);
        return true;
    }

    // Lays the last step's motion over own joints as layers 1 to 5 give them now, for a frame without a step.
    void last(kop::Joint* own) const noexcept {
        if (!own || !valid()) return;
        for (size_t i = 0; i < states_.size(); ++i) lay(states_[i], own[style_->bones_[i].joint - kGameJoints]);
    }

    // The next step shows the rest and the one after it knows the speed: no kick, whatever the character does meanwhile.
    void start_from_rest() noexcept {
        if (!known_) return;
        known_ = 0;
        for (State& s : states_) s = State{};
    }
    // Nothing moves, and the next step starts from rest.
    bool at_rest() const noexcept { return !known_; }

private:
    enum class Result { kDone, kJumped, kRefused };
    struct State {
        detail::Vec offset, speed;      // the mass beside P: world axes, metres of the character
        detail::Vec turning, going;     // P's speed: by the anchor's turning, and the rest of it
        detail::Vec anchor, place;      // the anchor from the character's place, the bone's place in the anchor's axes
        detail::Axes axes;              // the anchor's
        detail::Turn upright;           // the spring frame in the world
        double height = 0;
        kop::SpringTuning by, asked;    // the factors in force, with the strength in them, and those they go over to
        double easing = 0;              // seconds until they are there
        // what the bone's joint gets
        bool moves = false;
        float shift[3]{}, size[3]{1, 1, 1};
        kbc::Quat turn{};
    };

    static void lay(const State& s, kop::Joint& j) noexcept {
        if (!s.moves) return;
        for (int i = 0; i < 3; ++i) j.place[i] += s.shift[i];
        if (s.turn.x != 0 || s.turn.y != 0 || s.turn.z != 0) {
            const kbc::Quat q = kbc::normalized(kbc::mul(s.turn, {j.turn[0], j.turn[1], j.turn[2], j.turn[3]}));
            j.turn[0] = q.x, j.turn[1] = q.y, j.turn[2] = q.z, j.turn[3] = q.w;
        }
        for (int i = 0; i < 3; ++i) j.size[i] *= s.size[i];
    }
    void put_back(kop::Joint* own, const kop::Joint* came) const noexcept {
        for (size_t i = 0; i < states_.size(); ++i) own[style_->bones_[i].joint - kGameJoints] = came[i];
    }

    // The factors each spring goes by in this frame: from rest what is asked, else on the way there. False: no spring has a strength.
    bool settle(const Frame& frame, double strength) noexcept {
        bool any = false;
        for (size_t i = 0; i < states_.size(); ++i) {
            State& s = states_[i];
            kop::SpringTuning want = frame.tunings ? frame.tunings[i] : kop::SpringTuning{};
            want.strength = std::min(want.strength * static_cast<float>(strength), kMaxStrength);
            if (!(want == s.asked)) s.asked = want, s.easing = kEases;
            if (known_ && s.easing > frame.seconds) {
                const float share = static_cast<float>(frame.seconds / s.easing);
                s.by.each(want, [&](float& now, float to) { now += (to - now) * share; });
                s.easing -= frame.seconds;
            } else {
                s.by = want, s.easing = 0;
            }
            any = any || s.by.strength > 0;
        }
        return any;
    }

    Result pass(const Frame& frame, kop::Joint* own, kop::Joint* came, detail::Placed* placed) noexcept {
        using namespace detail;
        for (size_t i = 0; i < states_.size(); ++i) came[i] = own[style_->bones_[i].joint - kGameJoints];
        const double dt = frame.seconds;
        const Vec walked{frame.world.at[0] - at_[0], frame.world.at[1] - at_[1], frame.world.at[2] - at_[2]};
        const Turn faces = turn(frame.world.turn);
        const Placed base{{}, faces, axes(faces, vec(frame.world.size)), frame.world.size[1]};
        size_t composed = 0;
        for (size_t i = 0; i < states_.size(); ++i) {
            const Style::Bone& b = style_->bones_[i];
            State& s = states_[i];
            const double strength = s.by.strength;
            const double wider = 1.0 / std::max(strength, 1.0);  // over 1 the mass gets less room, so that the bone keeps its limits
            const Style::Numbers n = s.by.only_strength() ? b.cooked : Style::tuned(b.settings, s.by);
            // the joints above it; a spring's bone among them has its motion already
            for (; composed < style_->chain_.size() && style_->chain_[composed].joint < b.joint; ++composed) {
                const Style::Link& link = style_->chain_[composed];
                const kop::Joint& j = link.joint < kGameJoints ? frame.pose[link.joint] : own[link.joint - kGameJoints];
                if (!usable(j)) return Result::kRefused;
                const Placed& up = link.up < 0 ? base : placed[link.up];
                const Turn q = turn(j.turn);
                const Axes local = axes(q, vec(j.size));
                ::new (static_cast<void*>(placed + composed)) Placed{
                    up.at + up.axes * vec(j.place), up.turn * q,
                    {up.axes * local.x, up.axes * local.y, up.axes * local.z}, link.up < 0 ? up.height * j.size[1] : up.height};
            }
            const Placed& anchor = placed[b.anchor];
            kop::Joint& joint = own[b.joint - kGameJoints];
            if (!usable(joint)) return Result::kRefused;
            const Vec place = vec(joint.place);
            const double height = anchor.height;
            const Turn upright = anchor.turn * b.from_frame;  // the spring frame in the world

            // How P moved. What a new shape or height does to it is no movement: it goes on as fast as before.
            const bool same = frame.look == look_ && std::fabs(height - s.height) <= 1e-4 * height;
            const double smaller = known_ ? s.height / height : 1;  // the same speed in metres of another length
            Vec turning = s.turning * smaller, going = s.going * smaller;
            Turn meanwhile = upright;  // the spring frame in the middle of the frame
            if (known_ && same) {
                const Vec swept = (anchor.axes - s.axes) * ((place + s.place) * 0.5);
                const Vec went = walked + (anchor.at - s.anchor) + ((anchor.axes + s.axes) * (place - s.place)) * 0.5;
                const double way = length(swept + went);
                if (!(way <= kMaxJump && way <= kMaxSpeed * dt)) return Result::kJumped;
                turning = swept * (1 / (dt * height)), going = went * (1 / (dt * height));
                meanwhile = middle(s.upright, upright);
            } else if (known_ == 1) {
                return Result::kJumped;  // no speed is known yet: from rest again
            }

            const Decay k(n.loss, n.omega);
            const double grows = b.scales ? factor(b, frame) : 1.0;
            if (known_) {
                Vec push;
                if (known_ > 1) {
                    const Vec a = turning - s.turning * smaller, g = going - s.going * smaller;
                    push = Vec{g.x * n.linear, g.y * n.vertical, g.z * n.linear} * -1.0 - a * n.angular;
                }
                Vec pull = (Vec{0, -1, 0} - rotate(meanwhile, {0, -1, 0})) * n.gravity;
                if (b.drag > 0) {
                    const Vec air = b.wind > 0 ? gust(vec(frame.wind), time_ + 0.5 * dt, anchor.at) * (b.wind / height) : Vec{};
                    pull = pull - (turning + going - air) * b.drag;
                }
                const Turn into = back(meanwhile);
                const Vec x = rotate(into, s.offset), v = rotate(into, s.speed + push), eq = rotate(into, pull * (1 / k.pull)),
                          pushed = rotate(into, push);
                double at[3], fast[3];
                const Fade whole = after(k, dt);
                for (int a = 0; a < 3; ++a) {
                    at[a] = x[a], fast[a] = v[a];
                    advance(k, whole, eq[a], b.lo[a] * wider, b.hi[a] * wider, pushed[a], dt, at[a], fast[a]);
                }
                // The limits turn with the anchor. What the mass did against them is solved with where they were half way,
                // or they would be half a frame ahead of it; it ends within them as they stand now.
                const Turn on = back(upright) * meanwhile;
                Vec now = rotate(on, {at[0], at[1], at[2]}), then = rotate(on, {fast[0], fast[1], fast[2]});
                for (int a = 0; a < 3; ++a) {
                    at[a] = std::clamp(now[a], b.lo[a] * wider, b.hi[a] * wider);
                    fast[a] = at[a] < now[a] ? std::min(then[a], 0.0) : at[a] > now[a] ? std::max(then[a], 0.0) : then[a];
                }
                now = {at[0], at[1], at[2]}, then = {fast[0], fast[1], fast[2]};
                if (dot(pull, pull) == 0 && dot(now, now) + dot(then, then) / k.pull < kAsleep * kAsleep)
                    now = {}, then = {};
                if (!show(b, n, anchor, joint, now, strength, grows, s)) return Result::kRefused;
                s.offset = rotate(upright, now), s.speed = rotate(upright, then);
                if (!finite(s.offset) || !finite(s.speed)) return Result::kRefused;
            }
            s.turning = turning, s.going = going;
            s.anchor = anchor.at, s.place = place, s.axes = anchor.axes, s.upright = upright, s.height = height;
            lay(s, joint);
        }
        return Result::kDone;
    }

    // scaleWithBoneSize: the bone's size as its shape makes it (the cube root of its volume) times its thickness.
    static double factor(const Style::Bone& b, const Frame& frame) noexcept {
        double volume = 1;
        if (frame.shape_sizes)
            for (uint16_t j : b.sized_by) {
                const float* size = frame.shape_sizes + size_t{j} * 3;
                volume *= double{size[0]} * size[1] * size[2];
            }
        const double f = std::cbrt(volume) * (frame.thickness && b.thick >= 0 ? frame.thickness[b.thick] : 1.f);
        return f > 0 && f <= 1e6 ? f : 1.0;
    }

    // What the bone's joint gets from the mass at `x` in the spring frame. False: no number a joint can have.
    static bool show(const Style::Bone& b, const Style::Numbers& n, const detail::Placed& anchor, const kop::Joint& joint,
                     const detail::Vec& x, double strength, double grows, State& s) noexcept {
        using namespace detail;
        s.moves = false;
        s.turn = {};
        std::fill_n(s.shift, 3, 0.f);
        std::fill_n(s.size, 3, 1.f);
        if (length(x) * strength < kStill) return true;
        const Vec leans = rotate(b.from_frame, x);  // in the anchor's axes
        Vec by;
        if (!solve(anchor.axes, rotate(anchor.turn, leans) * (strength * grows * anchor.height), by)) return false;
        s.shift[0] = static_cast<float>(by.x), s.shift[1] = static_cast<float>(by.y), s.shift[2] = static_cast<float>(by.z);
        if (n.tilt > 0) {
            // Only what lies square to the bone tilts it: along the bone there is no side to lean to.
            const Vec along = rotate(turn(joint.turn), b.along);
            const Vec aside = leans - along * dot(leans, along);
            const double off = length(aside);
            if (off > 0) {
                const double half = 0.5 * capped(off * n.tilt, b.max_tilt, strength);
                const Vec axis = cross(along, aside) * (std::sin(half) / off);
                s.turn = {static_cast<float>(axis.x), static_cast<float>(axis.y), static_cast<float>(axis.z),
                          static_cast<float>(std::cos(half))};
            }
        }
        if (n.squash > 0) {
            const double k = std::copysign(capped(std::fabs(x.y) * n.squash, b.max_squash, strength), x.y);
            const float across = static_cast<float>(1 / std::sqrt(1 + k));
            for (int a = 0; a < 3; ++a) s.size[a] = a == b.up ? static_cast<float>(1 + k) : across;
        }
        s.moves = std::isfinite(s.shift[0]) && std::isfinite(s.shift[1]) && std::isfinite(s.shift[2]);
        return s.moves;
    }

    std::shared_ptr<const Style> style_;
    std::vector<State> states_;
    double at_[3]{};
    double time_ = 0;
    uint64_t look_ = 0;
    int known_ = 0;  // 0: nothing, 1: P, 2: P and its speed
};

}  // namespace ksp
