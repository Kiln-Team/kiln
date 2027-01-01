// SPDX-License-Identifier: MIT
// Host tests and benchmark for spring_motion_core.h (namespace ksp). Where a bone is gets worked out here with matrices as
// the engine makes them (rows, child times parent), so the core's own sums are not what checks them.
// - the closed form: under-, over- and critically damped, at even and uneven frame times
// - one path at 30, 60, 72, 144 and uneven frames a second, free and against the limits
// - which way it moves on a stop, a start, a jump, a landing and a turn, and how fast it settles
// - limits for any setting and wild input; the axes of the spring frame for any bind turn; x mirrored as the cook does it
// - from rest without a kick; standing still: the rest, bit for bit
// - springs on springs, springs under strands, tilt, squash, strength, gravity, wind, size, height, last(), refusals
// - 1, 8 and 40 springs (--bench)
#include "spring_motion_core.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace {
size_t g_allocated = 0;
}
// Never inlined: GCC takes one half of an inlined pair for a mismatch.
__attribute__((noinline)) void* operator new(size_t n) {
    ++g_allocated;
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
__attribute__((noinline)) void operator delete(void* p) noexcept { std::free(p); }
__attribute__((noinline)) void operator delete(void* p, size_t) noexcept { std::free(p); }

namespace {

int g_checks = 0, g_fail = 0;
std::map<int, int> g_told;  // failures by line: a loop's first three are enough
bool check(bool ok, const char* what, int line) {
    ++g_checks;
    if (ok) return false;
    ++g_fail;
    const bool tell = ++g_told[line] <= 3;
    if (tell) std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
    return tell;
}
#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)
// `a` is within `by` of `b`; says both when it isn't
#define NEAR(a, b, by) nears((a), (b), (by), #a, __LINE__)
void nears(double a, double b, double by, const char* what, int line) {
    if (check(std::fabs(a - b) <= by, what, line)) std::fprintf(stderr, "     %.9g, not %.9g (+- %.3g)\n", a, b, by);
}

constexpr double kPi = 3.14159265358979323846;
constexpr uint32_t kGame = ksp::kGameJoints;

// KRG1's record, flat for the tests and with the defaults a modder gets.
struct Spring : kst::SpringSettings {
    uint16_t joint = 0;
    bool sized = false;
    Spring() {
        omega = 16, damping = 0.85f, inertia = {1, 1, 1}, max_tilt = 10, max_squash = 0.05f;
        min_offset = {-0.02f, -0.02f, -0.02f}, max_offset = {0.02f, 0.02f, 0.02f};
    }
};
std::vector<kst::Spring> records(const std::vector<Spring>& springs) {
    std::vector<kst::Spring> out;
    for (const Spring& s : springs) out.push_back({s.joint, s.sized, s});
    return out;
}
const float (&three(const kst::Vec3& v))[3] { return reinterpret_cast<const float (&)[3]>(v); }

struct V {
    double x = 0, y = 0, z = 0;
};
V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V operator*(V a, double k) { return {a.x * k, a.y * k, a.z * k}; }
double dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double len(V a) { return std::sqrt(dot(a, a)); }

struct Q {
    double x = 0, y = 0, z = 0, w = 1;
};
Q operator*(Q a, Q b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
Q inv(Q q) { return {-q.x, -q.y, -q.z, q.w}; }
Q unit(Q q) {
    const double n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return {q.x / n, q.y / n, q.z / n, q.w / n};
}
V turned(Q q, V v) {
    const Q r = q * Q{v.x, v.y, v.z, 0} * inv(q);
    return {r.x, r.y, r.z};
}
Q about(V axis, double degrees) {
    const double h = degrees * kPi / 360, s = std::sin(h) / len(axis);
    return {axis.x * s, axis.y * s, axis.z * s, std::cos(h)};
}
double between(Q a, Q b) {  // degrees
    const Q d = unit(inv(a) * b);
    return 2 * std::atan2(std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z), std::fabs(d.w)) * 180 / kPi;
}

std::mt19937 g_random(20261231);
double any(double lo, double hi) { return std::uniform_real_distribution<double>(lo, hi)(g_random); }
Q any_turn() {
    std::normal_distribution<double> n;
    return unit({n(g_random), n(g_random), n(g_random), n(g_random)});
}

kop::Joint joint(V place, Q turn = {}, V size = {1, 1, 1}) {
    return {{float(turn.x), float(turn.y), float(turn.z), float(turn.w)},
            {float(place.x), float(place.y), float(place.z), 0},
            {float(size.x), float(size.y), float(size.z), 0}};
}
Q turn_of(const kop::Joint& j) { return unit({j.turn[0], j.turn[1], j.turn[2], j.turn[3]}); }
V place_of(const kop::Joint& j) { return {j.place[0], j.place[1], j.place[2]}; }

// Rows as the engine's: the axes times the sizes, then the place.
struct Matrix {
    V row[3], at;
};
V through(const Matrix& m, V v) { return m.row[0] * v.x + m.row[1] * v.y + m.row[2] * v.z; }
Matrix local(Q turn, V size, V at) {
    return {{turned(turn, {size.x, 0, 0}), turned(turn, {0, size.y, 0}), turned(turn, {0, 0, size.z})}, at};
}
Matrix times(const Matrix& child, const Matrix& parent) {
    return {{through(parent, child.row[0]), through(parent, child.row[1]), through(parent, child.row[2])},
            through(parent, child.at) + parent.at};
}

// A character with bones of its own. The player's bones stand where a body has them, each turned any way.
struct Character {
    uint16_t parents[kGame];
    kop::Set set;
    std::vector<kop::Joint> pose;
    std::vector<uint8_t> flags;
    ksm::Place world;
    std::vector<Q> bind;  // each joint's turn in the model
    std::vector<V> stands;

    explicit Character(bool turned_bones = true) : pose(kGame), bind(kGame), stands(kGame) {
        for (uint32_t j = 0; j < kGame; ++j) {
            parents[j] = j ? 0 : 0xffff;
            pose[j] = joint({});
        }
        auto put = [&](uint32_t j, uint32_t up, V at) {
            const Q turn = turned_bones ? any_turn() : Q{};
            parents[j] = uint16_t(up);
            bind[j] = turn, stands[j] = at;
            pose[j] = joint(turned(inv(bind[up]), at - stands[up]), inv(bind[up]) * turn);
        };
        put(1, 0, {0, 1.0, 0});  // the pelvis
        put(10, 1, {0, 1.1, -0.01});
        for (uint32_t j = 11; j <= 15; ++j) put(j, j - 1, {0, 1.1 + 0.07 * (j - 10), -0.02});
        put(16, 15, {0, 1.55, -0.03});
        put(17, 16, {0, 1.66, 0});  // the head
        put(20, 17, {0, 1.68, 0.05});
        put(39, 15, {-0.15, 1.45, -0.05});
        put(69, 15, {0.15, 1.45, -0.05});
        set.number = 7;
        set.name = "test:elf";
        set.skeleton = {1};
    }

    // An own bone at a place in the model, turned any way (or as told); returns its joint.
    uint16_t add(uint32_t up, V at, uint8_t flag = 0, const Q* turn_to = nullptr) {
        const Q turn = turn_to ? *turn_to : any_turn();
        const kop::Joint j = joint(turned(inv(bind[up]), at - stands[up]), inv(bind[up]) * turn);
        set.parents.push_back(uint16_t(up));
        set.swings.push_back(0);
        set.rest.push_back(j);
        flags.push_back(flag);
        pose.push_back(j);
        bind.push_back(turn), stands.push_back(at);
        return uint16_t(pose.size() - 1);
    }
    uint32_t parent(uint32_t j) const { return j < kGame ? parents[j] : set.parents[j - kGame]; }

    // The spring for a joint, with the frame as the cook bakes it: the anchor's turn in the model at the bind pose.
    Spring spring(uint16_t j) const {
        Spring s;
        s.joint = j;
        const Q a = bind[parent(j)];
        s.frame = {float(a.x), float(a.y), float(a.z), float(a.w)};
        return s;
    }

    Matrix matrix(const std::vector<kop::Joint>& p, uint32_t j) const {
        const Matrix m = local(turn_of(p[j]), {p[j].size[0], p[j].size[1], p[j].size[2]}, place_of(p[j]));
        if (parent(j) != 0xffff) return times(m, matrix(p, parent(j)));
        return times(m, local(unit({world.turn[0], world.turn[1], world.turn[2], world.turn[3]}),
                              {world.size[0], world.size[1], world.size[2]}, {}));  // beside the character's own place
    }
    Q turn_in_world(const std::vector<kop::Joint>& p, uint32_t j) const {
        const Q up = parent(j) != 0xffff ? turn_in_world(p, parent(j))
                                         : unit({world.turn[0], world.turn[1], world.turn[2], world.turn[3]});
        return up * turn_of(p[j]);
    }
    double height() const { return double(world.size[1]) * pose[0].size[1]; }
    void face(double degrees) {
        const Q q = about({0, 1, 0}, degrees);
        world.turn[0] = float(q.x), world.turn[1] = float(q.y), world.turn[2] = float(q.z), world.turn[3] = float(q.w);
    }
    void stand(V at) { world.at[0] = at.x, world.at[1] = at.y, world.at[2] = at.z; }
};

void wide(Spring& s) {
    s.min_offset = {-1, -1, -1}, s.max_offset = {1, 1, 1};
}

// A character, its springs and their motion.
struct Worn {
    Character& who;
    std::vector<Spring> springs;
    std::shared_ptr<const ksp::Style> style;
    ksp::Motion motion;
    ksm::Scratch scratch;
    ksp::Frame frame;
    std::vector<kop::Joint> out;  // the full pose after the step

    Worn(Character& c, std::vector<Spring> s) : who(c), springs(std::move(s)) {
        const char* why = nullptr;
        who.set.bone_flags = who.flags;
        style = ksp::Style::make(who.set, records(springs), who.set.rest, who.parents, false, &why);
        CHECK(style != nullptr);
        if (!style) std::fprintf(stderr, "     %s\n", why ? why : "no reason"), std::exit(1);
        motion = ksp::Motion(style);
        CHECK(motion.valid() && scratch.reserve(style->workspace_bytes()));
    }
    bool step(double seconds) {
        out = who.pose;
        frame.seconds = seconds;
        frame.pose = out.data();
        frame.count = uint32_t(out.size());
        frame.world = who.world;
        const size_t before = g_allocated;
        const bool ok = motion.step(frame, out.data() + kGame, scratch);
        CHECK(g_allocated == before);
        return ok;
    }
    // The bone beside the place the layers below gave it: world axes, metres of the character.
    V offset(uint32_t j) const {
        std::vector<kop::Joint> rest = out;
        rest[j] = who.pose[j];
        return (who.matrix(out, j).at - who.matrix(rest, j).at) * (1 / who.height());
    }
    V offset() const { return offset(springs[0].joint); }
    // The same in the spring frame.
    V framed(size_t i = 0) const {
        const Spring& s = springs[i];
        const Q upright = who.turn_in_world(out, who.parent(s.joint)) * inv(unit({s.frame.x, s.frame.y, s.frame.z, s.frame.w}));
        return turned(inv(upright), offset(s.joint));
    }
    bool at_rest() const { return std::memcmp(out.data(), who.pose.data(), out.size() * sizeof(kop::Joint)) == 0; }
};

// ---- the closed form ----

void test_closed_form() {
    double worst = 0;
    for (double omega : {0.5, 6.0, 18.0, 60.0, 200.0})
        for (double damping : {0.05, 0.3, 0.85, 0.9999999, 1.0, 1.0000001, 1.6, 4.0})
            for (double drag : {0.0, 3.0}) {
                Character c;
                Spring s = c.spring(c.add(17, {0.08, 1.7, 0.02}));
                wide(s);
                s.omega = float(omega), s.damping = float(damping), s.drag = float(drag);
                Worn w(c, {s});
                // at a steady speed, then it stops
                const V speed = V{0.3, -0.5, 0.8} * (0.2 * std::min(omega, 100.0));
                const V lag = speed * (-drag / (omega * omega));
                double t = 0;
                if (drag > 0 && omega < 5) continue;  // takes minutes to reach its lag
                for (int i = 0; i < 600; ++i) {
                    t += 0.1;
                    c.stand(speed * t + V{1000, 50, -2000});
                    CHECK(w.step(0.1));
                    if (drag == 0) CHECK(w.at_rest());
                }
                NEAR(len(w.offset() - lag), 0, 2e-6);
                // it goes on from there: y(0) = the lag, y'(0) = the speed that is gone
                const double c1 = s.damping * omega + drag / 2, d = omega * omega - c1 * c1, r = std::sqrt(std::fabs(d));
                double since = 0;
                for (int i = 0; i < 200; ++i) {
                    const double dt = i % 3 == 0 ? 1.0 / 30 : i % 3 == 1 ? 1.0 / 144 : any(0.001, 0.05);
                    since += dt;
                    CHECK(w.step(dt));
                    double p, v;
                    if (std::fabs(d) < 1e-9 * omega * omega) {
                        p = (1 + c1 * since) * std::exp(-c1 * since), v = since * std::exp(-c1 * since);
                    } else if (d > 0) {
                        p = std::exp(-c1 * since) * (std::cos(r * since) + c1 / r * std::sin(r * since));
                        v = std::exp(-c1 * since) * std::sin(r * since) / r;
                    } else {
                        const double a = std::exp((-c1 + r) * since), b = std::exp((-c1 - r) * since);
                        p = ((r + c1) * a + (r - c1) * b) / (2 * r), v = (a - b) / (2 * r);
                    }
                    const double miss = len(w.offset() - (lag * p + speed * v));
                    worst = std::max(worst, miss);
                    CHECK(miss < 2e-6);
                }
            }
    std::printf("closed form: at most %.2g mm beside it\n", worst * 1000);
}

// ---- one path at every frame rate ----

// A run of four seconds in steps of 1/14400 s: standing, off to 6 m/s with a bob, a turn of 120 degrees, a jump, a stop.
struct Run {
    static constexpr int kTicks = 14400, kSeconds = 4;
    std::vector<V> at;
    std::vector<double> yaw;
    static double ease(double t, double from, double to) {
        const double x = std::clamp((t - from) / (to - from), 0.0, 1.0);
        return x * x * (3 - 2 * x);
    }
    Run() {
        V p{300, 20, -500};
        for (int i = 0; i <= kTicks * kSeconds; ++i) {
            const double t = double(i) / kTicks, turn = 120 * ease(t, 1.2, 1.7);
            const double speed = 6 * (ease(t, 0.25, 0.7) - ease(t, 3.0, 3.15));
            const V way = turned(about({0, 1, 0}, turn), {0, 0, speed});
            p = p + way * (1.0 / kTicks);
            const double up = t > 2.0 && t < 2.5 ? 2.4525 * (t - 2.0) - 4.905 * (t - 2.0) * (t - 2.0) : 0;
            at.push_back(p + V{0, up + 0.03 * std::sin(16 * t) * std::sin(16 * t) * speed / 6, 0});
            yaw.push_back(turn);
        }
    }
    void put(Character& c, int tick, const std::vector<kop::Joint>& bind) const {
        c.stand(at[tick]);
        c.face(yaw[tick]);
        const double t = double(tick) / kTicks;
        c.pose[16] = bind[16];
        const Q nod = turn_of(bind[16]) * about({0.3, 1, 0.2}, 9 * std::sin(8 * t));
        c.pose[16] = joint(place_of(bind[16]), nod);
    }
};

void test_frame_rates() {
    const Run run;
    struct Case {
        const char* name;
        bool free, blown;
        double mean[4], worst[4];  // mm at 30, 60, 144 and at uneven 30 to 240 frames a second
    };
    // Free, what is allowed is what a straight line between two frames leaves out: it falls with the square of the frame's
    // time. Thrown from limit to limit it falls with the frame's time: a push is known once a frame, so how much of it is
    // still to come when the mass meets a limit is not, and it comes off a little early or late, to cross 4 cm at over 1 m/s.
    const Case cases[] = {{"free", true, false, {2, 0.5, 0.1, 1.2}, {7, 2, 0.4, 5}},
                          {"free, with drag and wind", true, true, {2, 0.5, 0.1, 1.2}, {7, 2, 0.4, 5}},
                          {"against limits of 2 cm", false, false, {5, 2.5, 0.7, 3.5}, {26, 17, 6, 20}}};
    for (const Case& k : cases) {
        // twenty springs on the head, the chest and the hips
        Character c;
        std::vector<Spring> springs;
        const uint32_t anchors[] = {17, 15, 1};
        for (int i = 0; i < 20; ++i) {
            const uint32_t up = anchors[i % 3];
            Spring s = c.spring(c.add(up, c.stands[up] + V{any(-.2, .2), any(-.1, .1), any(-.2, .2)}));
            if (k.free) wide(s);
            s.omega = float(any(9, 25)), s.damping = float(any(0.3, 1)), s.gravity = 0.5f;
            if (k.blown) s.drag = 1, s.wind = 1;
            springs.push_back(s);
        }
        const std::vector<kop::Joint> bind = c.pose;
        // every offset at every sixth of a second
        auto path = [&](const std::function<int()>& next) {
            Worn w(c, springs);
            w.frame.wind[0] = 3, w.frame.wind[2] = 2;
            std::vector<V> out;
            for (int tick = 0, last = -40; tick <= Run::kTicks * Run::kSeconds;) {
                run.put(c, tick, bind);
                CHECK(w.step(double(tick - last) / Run::kTicks));
                if (tick % 2400 == 0)
                    for (const Spring& s : springs) out.push_back(w.offset(s.joint));
                last = tick;
                tick = std::min(tick + next(), (tick / 2400 + 1) * 2400);  // every path stops at the sixths
            }
            return out;
        };
        const std::vector<V> exact = path([] { return 10; });
        double widest = 0;
        for (V o : exact) widest = std::max(widest, len(o));
        std::printf("%s: up to %.0f mm; beside 1440 frames a second, mean and worst in mm:", k.name, widest * 1000);
        const std::function<int()> rates[] = {[] { return 480; }, [] { return 240; }, [] { return 100; },
                                              [] { return std::uniform_int_distribution<int>(60, 480)(g_random); }};
        const char* names[] = {"30", "60", "144", "uneven"};
        for (int r = 0; r < 4; ++r) {
            const std::vector<V> got = path(rates[r]);
            double sum = 0, worst = 0;
            for (size_t i = 0; i < exact.size(); ++i) {
                const double miss = len(got[i] - exact[i]) * 1000;
                sum += miss * miss, worst = std::max(worst, miss);
            }
            const double mean = std::sqrt(sum / double(exact.size()));
            std::printf("  %s: %.2f %.2f", names[r], mean, worst);
            CHECK(mean < k.mean[r]);
            CHECK(worst < k.worst[r]);
        }
        std::printf("\n");
    }
}

// ---- which way ----

void test_ways() {
    constexpr double dt = 1.0 / 60;
    struct Case {
        const char* what;
        V before, after, to;
    };
    for (const Case& k : {Case{"a stop goes on ahead", {0, 0, 6}, {}, {0, 0, 1}}, Case{"a start stays behind", {}, {0, 0, 6}, {0, 0, -1}},
                          Case{"a jump pulls it down", {}, {0, 5, 0}, {0, -1, 0}}, Case{"a landing drops it", {0, -5, 0}, {}, {0, -1, 0}},
                          Case{"a step to the side", {}, {2, 0, 0}, {-1, 0, 0}}}) {
        Character c;
        Spring s = c.spring(c.add(17, {-0.08, 1.7, 0}));
        wide(s);
        s.omega = 18, s.damping = 0.85f;
        Worn w(c, {s});
        V at{};
        for (int i = 0; i < 30; ++i) at = at + k.before * dt, c.stand(at), w.step(dt);
        CHECK(w.at_rest());
        double most = 0;
        for (int i = 0; i < 6; ++i) {
            at = at + k.after * dt, c.stand(at), w.step(dt);
            const V o = w.offset();
            most = std::max(most, dot(o, k.to));
            NEAR(dot(o, k.to), len(o), 1e-6);  // straight that way
        }
        if (!(most > 0.03)) std::fprintf(stderr, "     %s: %.4f m\n", k.what, most);
        CHECK(most > 0.03);
        // settled to a thousandth after 7 / (damping omega) seconds, and at rest bit for bit later on
        for (int i = 0; i < int(7 / (0.85 * 18) / dt); ++i) at = at + k.after * dt, c.stand(at), w.step(dt);
        CHECK(len(w.offset()) < most * 2e-3);
        for (int i = 0; i < 120; ++i) at = at + k.after * dt, c.stand(at), w.step(dt);
        CHECK(w.at_rest());
    }

    // a turn on the spot: the bone at the character's left stays behind the way it is swept, by `angular` alone
    for (float angular : {1.f, 0.f}) {
        Character c;
        Spring s = c.spring(c.add(17, {-0.2, 1.66, 0}));
        wide(s);
        s.inertia = {0, 0, angular};
        Worn w(c, {s});
        for (int i = 0; i < 10; ++i) w.step(dt);
        c.face(6), w.step(dt);
        c.face(12), w.step(dt);
        const V swept = turned(about({0, 1, 0}, 12), {-0.2, 0, 0}) - V{-0.2, 0, 0};
        if (angular > 0)
            CHECK(dot(w.offset(), swept) < -0.9 * len(w.offset()) * len(swept) && len(w.offset()) > 0.005);
        else
            CHECK(w.at_rest());
    }
    // each share for itself: level, up and down
    for (int part = 0; part < 2; ++part) {
        Character c;
        Spring s = c.spring(c.add(17, {-0.08, 1.7, 0}));
        wide(s);
        s.inertia.x = part == 0 ? 1.f : 0.f, s.inertia.y = part == 1 ? 0.5f : 0.f;
        Worn w(c, {s});
        for (int i = 0; i < 5; ++i) w.step(dt);
        c.stand({0.05, 0.05, 0}), w.step(dt);
        const V o = w.offset();
        if (part == 0) CHECK(o.x < -0.01 && std::fabs(o.y) < 1e-6);
        if (part == 1) CHECK(o.y < -0.005 && std::fabs(o.x) < 1e-6);
    }
}

// Pressed against a limit for longer than a frame it lies there still, at any frame rate, and comes off when the push ends.
void test_pressed() {
    for (double dt : {1.0 / 30, 1.0 / 60, 1.0 / 144})
        for (float omega : {8.f, 18.f}) {
            Character c;
            Spring s = c.spring(c.add(17, {0.1, 1.7, 0}));
            s.omega = omega, s.damping = 0.3f;
            Worn w(c, {s});
            double t = 0;
            while (t < 2) {
                t += dt;
                c.stand({0, 0, 6 * t * t});  // 12 m/s^2 ahead; the spring at its limit pulls with 6.5 at most
                w.step(dt);
                if (t > 0.3) NEAR(w.offset().z, -0.02, 1e-6);
            }
            for (int i = 0; i < 8 / dt; ++i) t += dt, c.stand({0, 0, 24 + 24 * (t - 2)}), w.step(dt);
            CHECK(w.at_rest());
        }
}

// ---- limits, for anything ----

// DESIGN's table, written here once more.
constexpr std::pair<float, float> kRanges[18] = {
    {0.5f, 200.f}, {0.05f, 4.f}, {0.f, 10.f}, {0.f, 10.f}, {0.f, 10.f}, {-10.f, 10.f}, {0.f, 10.f}, {0.f, 50.f}, {0.f, 90.f},
    {0.f, 90.f},   {0.f, 1.f},   {0.f, 0.5f}, {-1.f, 0.f}, {-1.f, 0.f}, {-1.f, 0.f},   {0.f, 1.f},  {0.f, 1.f},  {0.f, 1.f}};

void test_wild() {
    int refused = 0, limited = 0;
    double past = 0;
    for (int round = 0; round < 400; ++round) {
        Character c;
        const uint16_t first = c.add(round % 3 ? 17 : 15, {any(-0.3, 0.3), any(1.2, 1.9), any(-0.2, 0.2)}, round & 1);
        const uint16_t second = c.add(first, c.stands[first] + V{any(-0.1, 0.1), 0.1, any(-0.1, 0.1)}, round & 1);
        std::vector<Spring> springs{c.spring(first), c.spring(second)};
        for (Spring& s : springs) {
            float v[22];
            for (size_t i = 0; i < 18; ++i) {
                const auto [low, high] = kRanges[i];
                const double u = any(-0.2, 1.2);  // the ends themselves too
                v[i] = std::clamp(float(low + (high - low) * (i < 12 && u > 0 && u < 1 ? u * u * u : u)), low, high);
                if (i >= 12 && round % 4) v[i] *= 0.05f;
            }
            v[18] = s.frame.x, v[19] = s.frame.y, v[20] = s.frame.z, v[21] = s.frame.w;
            CHECK(kst::detail::decode_spring(v, s, nullptr));
            s.sized = round % 5 == 0;
        }
        Worn w(c, springs);
        const std::vector<kop::Joint> bind = c.pose;
        std::vector<float> sizes(c.set.own() * 3, 1.f), thickness(kGame, float(any(0.5, 2)));
        for (float& f : sizes) f = float(any(0.5, 2));
        w.frame.shape_sizes = sizes.data(), w.frame.thickness = thickness.data();
        std::vector<kop::SpringTuning> tunings;
        V at{any(-5000, 5000), any(0, 500), any(-5000, 5000)};
        V speed{};
        for (int i = 0; i < 120; ++i) {
            const double dt = i % 17 == 16 ? any(0, 0.4) : any(0.002, 0.05);
            speed = speed * 0.7 + V{any(-1, 1), any(-1, 1), any(-1, 1)} * (i % 11 ? 5.0 : 60.0);
            at = at + speed * dt;
            c.stand(at);
            c.face(any(-180, 180));
            const double scale = round % 7 ? 1 : any(0.3, 3);
            c.pose[0] = joint({}, {}, {scale, scale, scale});
            for (uint32_t j : {15u, 17u, uint32_t(first)})
                c.pose[j] = joint(place_of(bind[j]) + V{any(-.02, .02), any(-.02, .02), 0},
                                  turn_of(bind[j]) * about({any(-1, 1), any(-1, 1), 1}, any(-40, 40)),
                                  {any(0.5, 2), any(0.5, 2), any(0.5, 2)});
            w.frame.strength = float(i % 13 ? any(0, 4) : 1);
            if (round % 2 && i % 5 == 0) {  // tuned as wildly as the C table lets anybody
                tunings.assign(springs.size(), {});
                for (kop::SpringTuning& by : tunings) by.each(by, [](float& f, float) { f = any(0, 1) < 0.2 ? 0.f : float(std::pow(10, any(-2, 2))); });
                w.frame.tunings = tunings.data();
            }
            w.frame.jumped = i % 29 == 28;
            for (float& f : w.frame.wind) f = float(any(-20, 20));
            if (!w.step(dt)) {
                ++refused;
                CHECK(w.at_rest());
                continue;
            }
            for (size_t k = 0; k < springs.size(); ++k) {
                const Spring& s = springs[k];
                const kop::Joint& got = w.out[s.joint];
                bool finite = true;
                for (float f : got.turn) finite = finite && std::isfinite(f);
                for (float f : got.place) finite = finite && std::isfinite(f);
                for (float f : got.size) finite = finite && std::isfinite(f) && f >= 0;
                CHECK(finite);
                double grows = 1;
                if (s.sized) {
                    double volume = 1;
                    for (size_t f = 0; f < (k + 1) * 3; ++f) volume *= sizes[f];
                    grows = std::cbrt(volume) * ((round & 1) || round % 3 ? thickness[17] : 1.f);
                }
                const V o = w.framed(k);
                const double at_axis[3] = {o.x, o.y, o.z};
                for (int a = 0; a < 3; ++a) {
                    const double over = std::max(at_axis[a] - three(s.max_offset)[a] * grows, three(s.min_offset)[a] * grows - at_axis[a]);
                    past = std::max(past, over);
                    limited += over > -1e-6;
                    CHECK(over < 5e-6);
                }
                CHECK(between(turn_of(c.pose[s.joint]), turn_of(got)) < s.max_tilt + 0.05);
                for (int a = 0; a < 3; ++a) {
                    const double r = double(got.size[a]) / c.pose[s.joint].size[a];
                    CHECK(r < std::max(1.0 + s.max_squash, 1 / std::sqrt(1.0 - s.max_squash)) + 1e-5 &&
                          r > std::min(1.0 - s.max_squash, 1 / std::sqrt(1.0 + s.max_squash)) - 1e-5);
                }
            }
        }
    }
    std::printf("wild: %d refused, %d times at a limit, at most %.2g mm past one\n", refused, limited, past * 1000);
    CHECK(refused == 0);
    CHECK(limited > 1000);

    // what no frame can be: false, the joints as they came, and from rest afterwards
    Character c;
    Spring s = c.spring(c.add(17, {0.1, 1.7, 0}));
    Worn w(c, {s});
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    const std::vector<kop::Joint> bind = c.pose;
    auto settle = [&] {
        c.pose = bind;
        c.world = {};
        w.frame = {};
        V at{};
        for (int i = 0; i < 4; ++i) at.z += 0.1 * (i == 3), c.stand(at), CHECK(w.step(1.0 / 60));
        CHECK(!w.at_rest());
    };
    const std::function<void()> bad[] = {
        [&] { c.pose[17].turn[1] = nan; },  [&] { c.pose[1].place[0] = inf; },   [&] { c.pose[15].size[2] = 0; },
        [&] { c.pose[102].turn[3] = nan; }, [&] { c.pose[102].place[2] = nan; }, [&] { c.world.at[1] = double(nan); },
        [&] { c.world.size[1] = -1; },      [&] { c.world.turn[0] = nan; },      [&] { w.frame.wind[1] = inf; },
        [&] { w.frame.female = true; }};
    for (const auto& spoil : bad) {
        settle();
        spoil();
        CHECK(!w.step(1.0 / 60) && w.at_rest());
        c.pose = bind, c.world = {}, w.frame = {};
        c.stand({0, 0, 1});
        CHECK(w.step(1.0 / 60) && w.at_rest());
    }
    for (double t : {double(nan), double(inf), -0.01}) {
        settle();
        CHECK(!w.step(t) && w.at_rest());
    }
    settle();
    w.frame.strength = nan;  // as 0: back in its place within 0.15 s
    for (int i = 0; i < 11; ++i) CHECK(w.step(1.0 / 60));
    CHECK(w.at_rest() && w.motion.at_rest());
}

// ---- the spring frame ----

void test_axes() {
    constexpr double dt = 1.0 / 60;
    for (int round = 0; round < 40; ++round) {
        // what a modder writes: x the character's left, y up, z the way the face looks
        const double lo[3] = {-0.010, -0.012, -0.014}, hi[3] = {0.020, 0.022, 0.024};
        Character c;
        const uint16_t j = c.add(round % 2 ? 17 : 15, {any(-.2, .2), 1.7, any(-.2, .2)});
        Spring s = c.spring(j);
        // the cook's part: x mirrored, so that min and max change places
        s.min_offset = {float(-hi[0]), float(lo[1]), float(lo[2])}, s.max_offset = {float(-lo[0]), float(hi[1]), float(hi[2])};
        const double yaw = any(-180, 180);
        c.face(yaw);
        // the character's left in the game is at -x
        const V ways[3] = {{-1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        for (int a = 0; a < 3; ++a)
            for (int sign : {1, -1}) {
                Worn w(c, {s});
                const V way = turned(about({0, 1, 0}, yaw), ways[a] * sign);
                V at{};
                for (int i = 0; i < 20; ++i) at = at + way * (8 * dt), c.stand(at), w.step(dt);
                CHECK(w.at_rest());
                double most = 0;
                for (int i = 0; i < 60; ++i) {  // short frames: it is at the limit for a moment only
                    w.step(0.0005);
                    const V o = w.offset();
                    most = std::max(most, dot(o, way));
                    NEAR(len(o), std::fabs(dot(o, way)), 1e-6);
                }
                NEAR(most, sign > 0 ? hi[a] : -lo[a], 2e-6);
            }
    }
    // carried along by the anchor: the head on its side has its "up" there
    Character c;
    Spring s = c.spring(c.add(17, {0, 1.8, 0}));
    s.min_offset.x = s.max_offset.x = s.min_offset.z = s.max_offset.z = 0;  // only up and down
    c.pose[1] = joint(place_of(c.pose[1]), about({0, 0, 1}, 90) * turn_of(c.pose[1]));  // up is now at -x
    Worn w(c, {s});
    for (int i = 0; i < 20; ++i) c.stand({i * 5 * dt, i * 5 * dt, 0}), w.step(dt);
    double most = 0;
    for (int i = 0; i < 60; ++i) {
        w.step(0.0005);
        CHECK(std::fabs(w.offset().y) < 1e-6 && std::fabs(w.offset().z) < 1e-6);
        most = std::max(most, w.offset().x);
    }
    NEAR(most, 0.02, 2e-6);
}

// ---- from rest ----

void test_no_kick() {
    constexpr double dt = 1.0 / 60;
    const V speed{2, 0, 6.5};
    // each case happens to a character that runs on at the same speed; nothing may move, neither then nor afterwards
    struct Case {
        const char* what;
        std::function<double(Worn&, V&)> happens;  // gives the frame's seconds
        bool kicks = false;
    };
    const Case cases[] = {
        {"nothing", [](Worn&, V&) { return dt; }},
        {"teleport told", [](Worn& w, V& at) { at.x += 1.2, w.frame.jumped = true; return dt; }},
        {"another world", [](Worn& w, V& at) { at = {}, w.frame.jumped = true; return dt; }},
        {"more than 3 m", [](Worn&, V& at) { at.x += 3.1; return 0.2; }},
        {"more than 60 m/s", [](Worn&, V& at) { at.y += 1.1; return dt; }},
        {"a pause", [](Worn&, V& at) { at.z += 0.9; return 0.26; }},
        {"another pose of the head", [](Worn& w, V&) { w.who.pose[17].place[0] += 0.05f, w.frame.jumped = true; return dt; }},
        {"a new shape", [](Worn& w, V&) { w.who.pose[102].place[0] += 0.05f, w.frame.look = 9; return dt; }},
        {"new proportions", [](Worn& w, V&) { w.who.pose[16].place[1] += 0.06f, w.frame.look = 9; return dt; }},
        {"another height", [](Worn& w, V&) { w.who.pose[0].size[0] = w.who.pose[0].size[1] = w.who.pose[0].size[2] = 1.3f; return dt; }},
        {"another drawn size", [](Worn& w, V&) { std::fill_n(w.who.world.size, 3, 0.7f); return dt; }},
        {"another motion", [](Worn& w, V&) { w.motion = ksp::Motion(w.style); return dt; }},
        {"a new shape nobody told of", [](Worn& w, V&) { w.who.pose[102].place[0] += 0.05f; return dt; }, true},
        {"a stop", [](Worn&, V& at) { at.z -= 6.5 * dt; return dt; }, true},
    };
    for (const Case& k : cases) {
        Character c;
        Spring s = c.spring(c.add(17, {0.1, 1.7, 0}));
        s.tilt = 5, s.squash = 0.05f;
        Worn w(c, {s});
        V at{100, 0, 100};
        double most = 0;
        for (int i = 0; i < 60; ++i) {
            at = at + speed * dt;
            double t = dt;
            if (i == 30) t = k.happens(w, at);
            c.stand(at);
            CHECK(w.step(t));
            w.frame.jumped = false;
            most = std::max(most, len(w.offset()));
            if (!k.kicks) CHECK(w.at_rest());
        }
        if ((most > 1e-3) != k.kicks) std::fprintf(stderr, "     %s: %.5f m\n", k.what, most);
        CHECK((most > 1e-3) == k.kicks);
    }

    // strength 0 to 1 on the run, and the same with the bone in the middle of a swing when it is switched off
    Character c;
    Spring s = c.spring(c.add(17, {0.1, 1.7, 0}));
    Worn w(c, {s});
    V at{};
    double before = 0;
    for (int i = 0; i < 90; ++i) {
        at = at + (i < 20 ? V{} : speed) * dt;
        c.stand(at);
        w.frame.strength = i >= 26 && i < 60 ? 0.f : 1.f;
        CHECK(w.step(dt));
        if (i < 34) CHECK(w.at_rest() == (i < 20));  // on its way for 0.15 s
        if (i >= 36) CHECK(w.at_rest() && w.motion.at_rest() == (i < 60));
        const double now = len(w.offset());
        if (i >= 26 && i < 60) CHECK(before - now < 0.25 * 0.035);  // in steps, not at once
        before = now;
    }

    // a new shape in the middle of a swing: the swing goes on, without a jump and without a kick
    Character a, b(a);
    const uint16_t j = a.add(17, {0.1, 1.7, 0});
    b = a;
    Spring soft = a.spring(j);
    wide(soft);
    Worn plain(a, {soft}), changed(b, {soft});
    at = {};
    for (int i = 0; i < 60; ++i) {
        at = at + V{0, 0, i < 10 ? 5.0 * dt : 0};
        if (i == 14) b.pose[j].place[1] += 0.04f, changed.frame.look = 1;
        a.stand(at), b.stand(at);
        plain.step(dt), changed.step(dt);
        NEAR(len(plain.offset() - changed.offset()), 0, 1e-6);
    }

    // half as many steps on the way there: as good as each
    const Run run;
    Character far_off;
    soft = far_off.spring(far_off.add(17, {0.1, 1.7, 0}));
    wide(soft);
    const std::vector<kop::Joint> bind = far_off.pose;
    Worn all(far_off, {soft}), half(far_off, {soft});
    double worst = 0;
    for (int i = 0; i < 4 * 120; ++i) {
        run.put(far_off, i * 120, bind);
        all.step(1.0 / 120);
        if (i % 2 == 0) half.step(i ? 1.0 / 60 : dt), worst = std::max(worst, len(half.offset() - all.offset()));
    }
    std::printf("half rate: at most %.2f mm beside every frame\n", worst * 1000);
    CHECK(worst < 3e-3);
}

// ---- standing still ----

void test_standing() {
    Character c;
    Spring s = c.spring(c.add(17, {0.1, 1.7, 0}));
    s.tilt = 8, s.squash = 0.5f, s.drag = 2, s.sized = true;
    Worn w(c, {s});
    c.stand({1234.567, 89.01, -4321.125});
    c.face(33);
    for (int i = 0; i < 300; ++i) CHECK(w.step(1.0 / 60) && w.at_rest());
    c.stand({1234.667, 89.01, -4321.125});
    CHECK(w.step(1.0 / 60) && !w.at_rest());
    for (int i = 0; i < 180; ++i) CHECK(w.step(1.0 / 60));
    for (int i = 0; i < 60000; ++i) w.step(1.0 / 60);
    CHECK(w.at_rest());
}

// ---- springs on springs ----

void test_chain() {
    Character c;
    const uint16_t base = c.add(17, {0.05, 1.8, 0}), tip = c.add(base, {0.08, 1.95, -0.02});
    Spring a = c.spring(base), b = c.spring(tip);
    a.tilt = 4, b.tilt = 6, b.omega = 25, b.squash = 0.02f;
    wide(b);
    Worn both(c, {a, b}), below(c, {a});
    // the second alone, on a pose that has the first one's motion in it already
    Character moved = c;
    Worn above(moved, {b});
    const Run run;
    const std::vector<kop::Joint> bind = c.pose;
    double most = 0;
    for (int i = 0; i < 4 * 60; ++i) {
        run.put(c, i * 240, bind);
        CHECK(both.step(1.0 / 60) && below.step(1.0 / 60));
        CHECK(std::memcmp(&both.out[base], &below.out[base], sizeof(kop::Joint)) == 0);
        moved.pose = below.out;
        moved.world = c.world;
        CHECK(above.step(1.0 / 60));
        for (int k = 0; k < 3; ++k) {
            NEAR(both.out[tip].place[k], above.out[tip].place[k], 1e-6);
            NEAR(both.out[tip].size[k], above.out[tip].size[k], 1e-6);
        }
        CHECK(between(turn_of(both.out[tip]), turn_of(above.out[tip])) < 0.01);
        most = std::max(most, len(both.offset(tip)));
    }
    CHECK(most > 0.02);
    // the tip feels what its parent does: with the parent's spring off it moves otherwise
    Worn alone(c, {b});
    double other = 0;
    both.motion.start_from_rest();
    for (int i = 0; i < 4 * 60; ++i) {
        run.put(c, i * 240, bind);
        both.step(1.0 / 60), alone.step(1.0 / 60);
        other = std::max(other, len(both.offset(tip) - alone.offset(tip)));
    }
    CHECK(other > 1e-3);
}

// ---- in a set with strands ----

void test_under_strands() {
    Character c(false);
    const Q straight{};
    const uint16_t ear = c.add(17, {0.08, 1.72, 0}, 0, &straight);
    kst::File file;
    file.has_strands = true;
    file.ext_version = kst::kExtVersion;
    file.solver_version = kst::kSolverVersion;
    file.bodies.resize(1);
    kst::Strand st;
    st.root_joint = uint16_t(kGame + 1), st.tip_joint = uint16_t(kGame + 3);
    st.settings.bend_stiffness = {14, 10, 7}, st.settings.damping = {9, 6, 4}, st.settings.lag = {0.85f, 1, 1.2f};
    st.settings.gravity_scale = st.settings.inertia = {1, 1, 1};
    st.settings.radius = {0.006f, 0.006f, 0.006f};
    st.settings.delay = 0.14f, st.settings.drag = st.settings.angular = 1, st.settings.max_slope = 0.8f;
    st.settings.axis_response = {1, 1, 1};
    file.bodies[0].strands.push_back(st);
    uint16_t up = ear;
    for (int i = 0; i < 3; ++i) up = c.add(up, {0.08, 1.70 - 0.05 * i, 0}, 0, &straight);
    file.set = c.set;
    file.bind = file.bodies[0].rest = c.set.rest;
    ksm::PlayerRest rest;
    std::copy_n(c.parents, kGame, rest.parents);
    std::copy_n(c.pose.data(), kGame, rest.bind);
    const char* why = nullptr;
    const auto strands = ksm::Style::make(file.set, file, rest, false, &why);
    CHECK(strands != nullptr);
    if (!strands) {
        std::fprintf(stderr, "     %s\n", why ? why : "no reason");
        return;
    }
    Spring s = c.spring(ear);
    s.tilt = 5;
    Worn with(c, {s});
    CHECK(with.scratch.reserve(*strands));  // one scratch for both
    ksm::Motion sprung(strands), plain(strands);
    std::vector<kop::Joint> a(c.set.own()), b(c.set.own());
    const std::vector<kop::Joint> bind = c.pose;
    const Run run;
    double apart = 0;
    for (int i = 0; i < 3 * 60; ++i) {
        run.put(c, i * 240, bind);
        CHECK(with.step(1.0 / 60));  // springs into the full input
        ksm::Frame f;
        f.seconds = 1.0 / 60;
        f.count = uint32_t(c.pose.size());
        f.world = c.world;
        f.pose = with.out.data();
        CHECK(sprung.step(f, a.data(), with.scratch));
        // the strands leave the spring's bone alone, and hang from where it is now
        CHECK(std::memcmp(&a[0], &with.out[ear], sizeof(kop::Joint)) == 0);
        f.pose = c.pose.data();
        CHECK(plain.step(f, b.data(), with.scratch));
        apart = std::max(apart, between(turn_of(a[1]), turn_of(b[1])));
        for (const kop::Joint& j : a) CHECK(ksm::detail::valid_joint(j));
    }
    CHECK(apart > 0.5);  // degrees: the ear's motion is in the strand's
    // the same bones in a set without strands: the spring moves the same
    Character bare(false);
    up = bare.add(17, {0.08, 1.72, 0}, 0, &straight);
    for (int i = 0; i < 3; ++i) up = bare.add(up, {0.08, 1.70 - 0.05 * i, 0}, 0, &straight);
    Worn alone(bare, {s});
    with.motion.start_from_rest();
    const std::vector<kop::Joint> bare_bind = bare.pose;
    for (int i = 0; i < 3 * 60; ++i) {
        run.put(c, i * 240, bind), run.put(bare, i * 240, bare_bind);
        CHECK(with.step(1.0 / 60) && alone.step(1.0 / 60));
        CHECK(std::memcmp(&with.out[ear], &alone.out[ear], sizeof(kop::Joint)) == 0);
    }
}

// ---- tilt, squash, strength ----

// A character that stops after a run, with one frame of the swing that follows.
struct Stop {
    Character c;
    uint16_t bone;
    Stop(V at, Q turn) : bone(c.add(17, at, 0, &turn)) {}
    Worn swing(Spring s, V speed, float strength = 1, int frames = 4, double each = 1.0 / 60) {
        Worn w(c, {s});
        w.frame.strength = strength;
        V at{};
        for (int i = 0; i < 6; ++i) at = at + speed * (1.0 / 60), c.stand(at), w.step(1.0 / 60);
        for (int i = 0; i < frames; ++i) w.step(each);
        return w;
    }
};

void test_tilt() {
    for (int round = 0; round < 30; ++round) {
        // a last bone points along its Y axis: here up in the model, whatever its X and Z do
        Stop k({0, 1.8, 0}, about({0, 1, 0}, any(-180, 180)));
        Spring s = k.c.spring(k.bone);
        wide(s);
        s.tilt = 3, s.max_tilt = 30;
        const V way = turned(about({0, 1, 0}, any(-180, 180)), {0, 0, 1});
        const Worn w = k.swing(s, way * 1.5);
        const double cm = len(w.offset()) * 100;
        CHECK(cm > 2 && dot(w.offset(), way) > 0);
        const Q was = k.c.turn_in_world(k.c.pose, k.bone), is = k.c.turn_in_world(w.out, k.bone);
        const V tip = turned(is, {0, 1, 0}), before = turned(was, {0, 1, 0});
        NEAR(len(before - V{0, 1, 0}), 0, 1e-6);
        NEAR(between(was, is), 3 * cm, 0.02);
        // it leans the way the mass went, and nowhere else
        NEAR(dot(tip, way), std::sin(3 * cm * kPi / 180), 1e-3);
        NEAR(tip.y, std::cos(3 * cm * kPi / 180), 1e-3);
        // no further than maxTilt
        s.max_tilt = 4;
        const Worn held = k.swing(s, way * 1.5);
        NEAR(between(was, k.c.turn_in_world(held.out, k.bone)), 4, 0.02);
        // along the bone there is no side to lean to
        s.max_tilt = 30;
        const Worn hop = k.swing(s, {0, 2, 0});
        CHECK(len(hop.offset()) > 0.02 && between(was, k.c.turn_in_world(hop.out, k.bone)) < 0.05);
    }
    // a bone with a child points at it: a tail that hangs back leans with its child
    Character c;
    const Q any_way = any_turn();
    const uint16_t tail = c.add(1, {0, 1.0, -0.1}, 0, &any_way);
    c.add(tail, {0, 1.0, -0.5});
    Spring s = c.spring(tail);
    wide(s);
    s.tilt = 5, s.max_tilt = 40;
    Worn w(c, {s});
    for (int i = 0; i < 6; ++i) c.stand({0.03 * i, 0, 0}), w.step(1.0 / 60);
    for (int i = 0; i < 3; ++i) w.step(1.0 / 60);
    CHECK(w.offset().x > 0.01);
    const V end = c.matrix(w.out, tail + 1).at - c.matrix(w.out, tail).at;
    NEAR(end.x, 0.4 * std::sin(5 * w.offset().x * 100 * kPi / 180), 1e-3);
    NEAR(end.y, 0, 1e-3);
}

void test_squash() {
    for (int axis = 0; axis < 3; ++axis) {
        // the bone's X, Y or Z is the one that stands up
        const Q turn = axis == 0 ? about({0, 0, 1}, 80) : axis == 1 ? about({0, 1, 0}, 50) : about({1, 0, 0}, -80);
        Stop k({0, 1.5, 0.1}, turn);
        Spring s = k.c.spring(k.bone);
        wide(s);
        s.squash = 0.04f, s.max_squash = 0.4f;
        for (double way : {1.5, -1.5}) {
            const Worn w = k.swing(s, {0, way, 0});
            const double cm = w.offset().y * 100;
            CHECK(cm * way > 0 && std::fabs(cm) > 2);
            const float* size = w.out[k.bone].size;
            NEAR(double(size[0]) * size[1] * size[2], 1, 1e-6);
            NEAR(size[axis], 1 + 0.04 * cm, 1e-5);  // longer while it is flung up, flat after a landing
            NEAR(size[(axis + 1) % 3], size[(axis + 2) % 3], 1e-6);
        }
        s.max_squash = 0.03f;
        NEAR(k.swing(s, {0, -1.5, 0}).out[k.bone].size[axis], 0.97, 1e-6);
        CHECK(k.swing(s, {1.5, 0, 0}).out[k.bone].size[axis] == 1.f);  // level: neither
    }
}

void test_strength() {
    Stop k({0, 1.8, 0}, Q{});
    Spring s = k.c.spring(k.bone);
    s.tilt = 2, s.max_tilt = 5, s.squash = 0.02f;
    const V slow{0, 0, 0.1}, fast{0, 0, 3};
    auto tilts = [&](const Worn& w) { return between(k.c.turn_in_world(k.c.pose, k.bone), k.c.turn_in_world(w.out, k.bone)); };
    const Worn one = k.swing(s, slow);
    CHECK(one.offset().z > 2e-3 && one.offset().z < 5e-3);
    for (float f : {0.25f, 0.5f, 2.f, 4.f}) {
        const Worn w = k.swing(s, slow, f);
        NEAR(w.offset().z, one.offset().z * f, 1e-6);
        NEAR(tilts(w), tilts(one) * f, 0.02);
    }
    // the bone's limits hold at any strength; under 1 it swings within less
    auto hits = [&](float f) { return k.swing(s, fast, f, 8, 0.001); };  // just arrived at its limit
    NEAR(hits(1).offset().z, 0.02, 1e-4);
    NEAR(hits(4).offset().z, 0.02, 1e-4);
    NEAR(hits(0.5f).offset().z, 0.01, 1e-4);
    NEAR(hits(9).offset().z, hits(4).offset().z, 1e-9);
    NEAR(tilts(hits(1)), 4, 0.03);
    NEAR(tilts(hits(0.5f)), 2, 0.03);
    s.max_tilt = 3;
    NEAR(tilts(hits(1)), 3, 0.03);
    NEAR(tilts(hits(0.5f)), 1.5, 0.03);
    NEAR(tilts(hits(4)), 3, 0.03);
    // 0: nothing
    const Worn none = k.swing(s, fast, 0);
    CHECK(none.at_rest());
}

// ---- tuning ----

// Each factor by itself: a name for what fails, where it is, and what it does to a cooked spring.
struct Factor {
    const char* name;
    float kop::SpringTuning::*of;
};
constexpr Factor kFactors[] = {{"strength", &kop::SpringTuning::strength}, {"stiffness", &kop::SpringTuning::stiffness},
                               {"damping", &kop::SpringTuning::damping},   {"gravity", &kop::SpringTuning::gravity},
                               {"inertia", &kop::SpringTuning::inertia},   {"tilt", &kop::SpringTuning::tilt},
                               {"squash", &kop::SpringTuning::squash}};

void test_tuned_as_cooked() {
    // A tuned spring moves exactly as one cooked with the products, each within what may be cooked; the strength as the frame's.
    int held = 0;
    for (int round = 0; round < 200; ++round) {
        Character c;
        const uint16_t j = c.add(17, {0.1, 1.7, 0});
        Spring s = c.spring(j);
        s.min_offset = {-0.2f, -0.2f, -0.2f}, s.max_offset = {0.2f, 0.2f, 0.2f};
        s.omega = float(any(4, 40)), s.damping = float(any(0.1, 1.5)), s.gravity = float(any(-1, 2)), s.drag = float(any(0, 2));
        s.inertia = {float(any(0, 2)), float(any(0, 2)), float(any(0, 2))};
        s.tilt = float(any(0, 5)), s.squash = float(any(0, 0.05));
        kop::SpringTuning by;
        for (const Factor& f : kFactors) by.*f.of = round % 7 == 0 ? 1.f : float(std::pow(10, any(-2, 2)));
        if (round % 5 == 0) by.gravity = by.damping = by.tilt = 0;
        by.strength = std::min(by.strength, 4.f);
        Spring twin = s;
        const auto product = [&](float& v, float f, int range) {
            const float full = v * f;
            v = std::clamp(full, kRanges[range].first, kRanges[range].second);
            held += v != full;
        };
        product(twin.omega, by.stiffness, 0), product(twin.damping, by.damping, 1);
        product(twin.inertia.x, by.inertia, 2), product(twin.inertia.y, by.inertia, 3), product(twin.inertia.z, by.inertia, 4);
        product(twin.gravity, by.gravity, 5), product(twin.tilt, by.tilt, 8), product(twin.squash, by.squash, 10);
        Character d = c;
        Worn tuned(c, {s}), cooked(d, {twin});
        tuned.frame.tunings = &by;
        cooked.frame.strength = by.strength;
        V at{};
        double most = 0;
        for (int i = 0; i < 60; ++i) {
            at = at + V{any(-0.05, 0.05), any(-0.02, 0.02), i % 20 < 10 ? 0.08 : 0.0};
            const Q nods = turn_of(c.pose[17]) * about({1, 0, 0}, any(-3, 3));
            c.pose[17] = d.pose[17] = joint(place_of(c.pose[17]), nods);
            c.stand(at), d.stand(at);
            const double dt = any(0.004, 0.04);
            CHECK(tuned.step(dt) && cooked.step(dt));
            CHECK(std::memcmp(tuned.out.data(), cooked.out.data(), tuned.out.size() * sizeof(kop::Joint)) == 0);
            most = std::max(most, len(tuned.offset()));
        }
        CHECK(most > 0);
    }
    CHECK(held > 50);
}

void test_tuning_eases() {
    // At its rest nothing moves, whatever is turned: standing, and on a run at one speed.
    Character c;
    Spring s = c.spring(c.add(17, {0.1, 1.7, 0}));
    s.gravity = 1, s.tilt = 5, s.squash = 0.05f;
    Worn w(c, {s});
    kop::SpringTuning by;
    w.frame.tunings = &by;
    V at{};
    for (int i = 0; i < 400; ++i) {
        at = at + V{0, 0, i < 200 ? 0.0 : 0.1};
        if (i >= 200 && i < 300) {  // the start of the run swings: let it end
            c.stand(at), w.step(1.0 / 60);
            continue;
        }
        if (i % 7 == 0) by.*kFactors[i % std::size(kFactors)].of = float(any(0, 1) < 0.3 ? 0 : std::pow(10, any(-1.5, 2)));
        if (i % 7 == 0 && by.strength == 0) by.strength = 1;
        c.stand(at);
        CHECK(w.step(1.0 / 60) && len(w.offset()) < 1e-6);
    }

    // In the middle of a swing: the picture of the change is close to the one without it, and nothing is flung about after it.
    for (const Factor& f : kFactors)
        for (float to : {0.f, 0.1f, 0.5f, 2.f, 10.f}) {
            Character a, b(a);
            const uint16_t j = a.add(17, {0.1, 1.7, 0});
            b = a;
            Spring t = a.spring(j);
            t.min_offset = {-0.1f, -0.1f, -0.1f}, t.max_offset = {0.1f, 0.1f, 0.1f};
            t.omega = 12, t.gravity = 0.5f, t.tilt = 2, t.squash = 0.02f, t.max_squash = 0.3f, t.max_tilt = 40;
            Worn plain(a, {t}), changed(b, {t});
            kop::SpringTuning factors;
            changed.frame.tunings = &factors;
            V walks{};
            double reach = 0, aside = 0, leans = 0, grows = 0;
            for (int i = 0; i < 90; ++i) {
                walks = walks + V{0, i < 10 ? 0.02 : 0, i < 10 ? 0.05 : 0};
                a.stand(walks), b.stand(walks);
                if (i == 14) factors.*f.of = to;
                CHECK(plain.step(1.0 / 60) && changed.step(1.0 / 60));
                if (i < 14) {
                    CHECK(std::memcmp(plain.out.data(), changed.out.data(), plain.out.size() * sizeof(kop::Joint)) == 0);
                    reach = std::max(reach, len(plain.offset()));
                }
                if (i == 14) {
                    aside = len(plain.offset() - changed.offset());
                    leans = between(turn_of(plain.out[j]), turn_of(changed.out[j]));
                    grows = std::fabs(plain.out[j].size[1] - changed.out[j].size[1]);
                }
                CHECK(len(changed.offset()) < 0.1 * std::sqrt(3.0) + 1e-6);
            }
            // a ninth of the way of what is drawn, at some 10 cm aside: 20 degrees and 0.2 in size
            const double way = 1.1 * std::fabs(to - 1) / 9;
            const bool close = aside < 0.35 * reach && leans < 21 * way + 1 && grows < 0.2 * way + 0.01;
            if (!(reach > 0.02 && close))
                std::fprintf(stderr, "     %s to %g: %.4f of %.4f m aside, %.2f degrees, %.3f in size\n", f.name, to, aside, reach, leans, grows);
            CHECK(reach > 0.02 && close);
            if (f.of != &kop::SpringTuning::stiffness && f.of != &kop::SpringTuning::damping) CHECK(len(changed.offset()) < 0.02);
        }

    // It takes 0.15 s in pictures of any length: a bone that hangs aside is drawn in between on the way to its double.
    for (double hz : {20.0, 30.0, 60.0, 144.0, 240.0, 500.0}) {
        Character side;
        Spring hangs = side.spring(side.add(17, {0.1, 1.7, 0}));
        wide(hangs);
        hangs.gravity = 1, hangs.omega = 20;
        side.pose[17] = joint(place_of(side.pose[17]), turn_of(side.pose[17]) * about({0, 0, 1}, 90));
        Worn x(side, {hangs});
        kop::SpringTuning twice;
        x.frame.tunings = &twice;
        for (int i = 0; i < 4 * hz; ++i) x.step(1 / hz);
        const double was = len(x.offset());
        CHECK(was > 0.01);
        twice.strength = 2;
        double t = 0;
        while (t < 0.3) {
            x.step(1 / hz), t += 1 / hz;
            NEAR(len(x.offset()) / was, 1 + std::min(1.0, t / 0.15), 2e-3);
        }
        // Changed in every frame, as by a slider being dragged: at most 0.15 s behind, and there 0.15 s after the last change.
        for (int i = 1; i <= 1.4 * hz; ++i) {
            const double asked = 2 + 2 * std::min(1.0, i / hz);
            twice.strength = float(asked);
            x.step(1 / hz);
            const double drawn = len(x.offset()) / was;
            CHECK(drawn < asked + 2e-3 && drawn > asked - 2 * 0.15 - 2e-3);
            if (i > 1.2 * hz) NEAR(drawn, 4, 2e-3);
        }
    }
}

// Changed together with a teleport, a pause or a way no frame has: from rest, and from there on as if it had never been otherwise.
void test_tuning_from_rest() {
    for (int how = 0; how < 3; ++how) {
        Character c;
        Spring s = c.spring(c.add(17, {0.1, 1.7, 0}));
        wide(s);
        s.gravity = 0.5f, s.tilt = 2;
        Worn changed(c, {s}), always(c, {s});
        kop::SpringTuning by;
        const kop::SpringTuning fresh{.strength = 2, .stiffness = 0.5f, .damping = 0.3f, .tilt = 3};
        changed.frame.tunings = &by, always.frame.tunings = &fresh;
        V at{};
        for (int i = 0; i < 60; ++i) {
            const bool now = i == 20;
            if (now) by = fresh;
            at = at + V{0, 0, now && how == 2 ? 4.0 : i % 15 < 6 ? 0.05 : 0.0};
            c.stand(at);
            changed.frame.jumped = always.frame.jumped = now && how == 0;
            const double dt = now && how == 1 ? 0.3 : 1.0 / 60;
            CHECK(changed.step(dt) && always.step(dt));
            const bool same = std::memcmp(changed.out.data(), always.out.data(), always.out.size() * sizeof(kop::Joint)) == 0;
            if (i == 19) CHECK(!same);
            if (i >= 20) CHECK(same);
        }
        CHECK(!always.at_rest());
    }
}

void test_tuning_of_one_bone() {
    // Two bones side by side, moved alike: one's own strength and stiffness are its own.
    Character c;
    const Q up{};
    const uint16_t a = c.add(17, {0.1, 1.7, 0}, 0, &up), b = c.add(17, {-0.1, 1.7, 0}, 0, &up);
    Spring s = c.spring(a), t = c.spring(b);
    wide(s), wide(t);
    Worn w(c, {s, t});
    std::vector<kop::SpringTuning> by;
    const auto swing = [&](std::vector<kop::TuningRow> rows) {
        w.style->tunings(rows, by);
        CHECK(by.size() == (rows.empty() ? 0 : 2));
        w.frame.tunings = by.empty() ? nullptr : by.data();
        w.motion.start_from_rest();
        std::pair<double, double> m{};
        V at{};
        for (int i = 0; i < 30; ++i) {
            at = at + V{0, 0, i > 3 && i < 9 ? 0.03 : 0};
            c.stand(at), w.step(1.0 / 60);
            m.first = std::max(m.first, len(w.offset(a))), m.second = std::max(m.second, len(w.offset(b)));
        }
        return m;
    };
    const auto cooked = swing({});
    CHECK(cooked.first > 0.02);
    NEAR(cooked.first, cooked.second, 1e-6);
    const auto off = swing({{b, 0, {.strength = 0}}});
    CHECK(off.first == cooked.first && off.second == 0);
    const auto half = swing({{0, 0, {.strength = 2}}, {b, 0, {.strength = 0.25f}}});  // the set's times the bone's
    NEAR(half.first, 2 * cooked.first, 1e-5);
    NEAR(half.second, 0.5 * cooked.second, 1e-5);
    const auto stiff = swing({{a, 0, {.stiffness = 3}}, {109, 0, {.stiffness = 9}}});  // a joint the set hasn't
    CHECK(stiff.first < 0.6 * cooked.first && stiff.second == cooked.second);
    const auto most = swing({{0, 0, {.strength = 3}}, {a, 0, {.strength = 3}}});  // never over 4
    NEAR(most.first, 4 * cooked.first, 1e-5);
    // every set's strength is on top: 0 is 0
    w.frame.strength = 0;
    const auto none = swing({{0, 0, {.strength = 4}}});
    CHECK(none.first == 0 && none.second == 0);
}

// ---- gravity, wind, sizes ----

void test_pulls() {
    // the head on its side: what hangs from it goes down in the world, by g / omega^2
    Character c;
    Spring s = c.spring(c.add(17, {0.1, 1.7, 0}));
    wide(s);
    s.gravity = 0.7f, s.omega = 14;
    Worn w(c, {s});
    for (int i = 0; i < 120; ++i) w.step(1.0 / 60);
    CHECK(len(w.offset()) < 1e-6);  // upright it is in its rest already
    c.pose[17] = joint(place_of(c.pose[17]), turn_of(c.pose[17]) * inv(c.bind[17]) * about({0, 0, 1}, 90) * c.bind[17]);
    for (int i = 0; i < 300; ++i) w.step(1.0 / 60);
    // the rest's down is at +x now
    const double sag = 0.7 * 9.81 / (14 * 14);
    NEAR(len(w.offset() - V{-sag, -sag, 0}), 0, 2e-6);

    // drag: behind on the run, and none of it with the wind at the same speed
    Character d;
    Spring t = d.spring(d.add(17, {0.1, 1.7, 0}));
    wide(t);
    t.drag = 3, t.omega = 12;
    Worn runs(d, {t});
    V at{};
    for (int i = 0; i < 300; ++i) at = at + V{0, 0, 5} * (1.0 / 60), d.stand(at), runs.step(1.0 / 60);
    NEAR(len(runs.offset() - V{0, 0, -3.0 * 5 / 144}), 0, 2e-6);

    t.wind = 1;
    Worn stands(d, {t});
    stands.frame.wind[0] = 4;
    double sum = 0, least = 1, most = 0;
    int n = 0;
    for (int i = 0; i < 60 * 240; ++i) {
        stands.step(1.0 / 60);
        const V o = stands.offset();
        CHECK(std::fabs(o.y) < 1e-6 && std::fabs(o.z) < 1e-6);
        if (i > 120) sum += o.x, ++n, least = std::min(least, o.x), most = std::max(most, o.x);
    }
    const double steady = 3.0 * 4 / 144;  // the breeze's mean, with gusts round it
    NEAR(sum / n, steady, steady * 0.05);
    CHECK(least > 0.3 * steady && least < 0.8 * steady && most > 1.2 * steady && most < 1.7 * steady);
}

void test_sizes() {
    // scaleWithBoneSize: the shape's size, handed down as the engine does, times the thickness the bone takes
    struct Case {
        uint32_t anchor;
        uint8_t follows;
        double thick;  // the factor its thickness gives
    };
    for (const Case& k : {Case{17, 0, 1.5}, Case{20, 1, 1.5}, Case{15, 1, 1.25}, Case{15, 0, 1}}) {
        Character c;
        const Q up{};
        const uint16_t base = c.add(k.anchor, {0, 1.75, 0}, k.follows, &up), tip = c.add(base, {0, 1.85, 0}, k.follows, &up);
        Spring s = c.spring(tip);
        s.tilt = 4;
        std::vector<float> sizes{2, 2, 2, 1, 2, 4}, thickness(kGame, 1.f);
        thickness[17] = 1.5f, thickness[20] = 9.f, thickness[15] = 1.25f;
        const double grows = 4 * k.thick;
        Worn plain(c, {s});
        s.sized = true;
        Worn sized(c, {s});
        sized.frame.shape_sizes = sizes.data(), sized.frame.thickness = thickness.data();
        V at{};
        for (int i = 0; i < 40; ++i) {
            at = at + V{0, 0, i > 4 && i < 12 ? 0.02 : 0};
            c.stand(at);
            plain.step(1.0 / 60), sized.step(1.0 / 60);
            NEAR(len(sized.offset() - plain.offset() * grows), 0, 2e-6);
            // the same bone, only larger: it leans as far as the small one
            CHECK(between(turn_of(sized.out[tip]), turn_of(plain.out[tip])) < 0.02);
        }
        CHECK(!sized.at_rest());
    }
    // a tall character moves like a short one: everything in metres of its own
    Character small, tall;
    small = Character(false), tall = Character(false);
    const Q up{};
    const uint16_t j = small.add(17, {0.1, 1.7, 0}, 0, &up);
    tall.add(17, {0.1, 1.7, 0}, 0, &up);
    tall.pose[0] = joint({}, {}, {1.5, 1.5, 1.5});
    std::fill_n(tall.world.size, 3, 2.f);
    Spring s = small.spring(j);
    Worn a(small, {s}), b(tall, {s});
    double most = 0;
    for (int i = 0; i < 60; ++i) {
        const double z = i > 5 && i < 25 ? 0.01 * (i - 5) : i >= 25 ? 0.2 : 0;
        small.stand({0, 0, z}), tall.stand({0, 0, 3 * z});
        a.step(1.0 / 60), b.step(1.0 / 60);
        NEAR(len(a.offset() - b.offset()), 0, 1e-6);
        most = std::max(most, len(a.offset()));
    }
    CHECK(most > 5e-3);
}

// ---- last(), memory, refusals ----

void test_last_and_memory() {
    Character c;
    Spring s = c.spring(c.add(17, {0.1, 1.7, 0}));
    s.tilt = 4, s.squash = 0.03f;
    c.add(17, {0, 1.8, 0});  // a bone without a spring
    Worn w(c, {s});
    const std::vector<kop::Joint> bind = c.pose;
    for (int i = 0; i < 8; ++i) c.stand({0.02 * i * (i < 5), 0.01 * i, 0}), w.step(1.0 / 60);
    CHECK(!w.at_rest());
    // last() on the same joints: the same bone, bit for bit
    std::vector<kop::Joint> own(c.pose.begin() + kGame, c.pose.end());
    w.motion.last(own.data());
    CHECK(std::memcmp(own.data(), w.out.data() + kGame, own.size() * sizeof(kop::Joint)) == 0);
    // no time gone by: the same again
    const std::vector<kop::Joint> then = w.out;
    CHECK(w.step(0) && std::memcmp(then.data(), w.out.data(), then.size() * sizeof(kop::Joint)) == 0);
    // on a clip's next frame: laid over it
    c.pose[102].place[0] += 0.1f;
    own.assign(c.pose.begin() + kGame, c.pose.end());
    w.motion.last(own.data());
    NEAR(own[0].place[0] - c.pose[102].place[0], then[102].place[0] - bind[102].place[0], 1e-7);
    // into other memory: every own joint is there, the pose is not touched
    c.pose = bind;
    Character d = c;
    Worn inside(c, {s}), beside(d, {s});
    for (int i = 0; i < 30; ++i) {
        const V at{0.03 * (i % 7), 0, 0};
        c.stand(at), d.stand(at);
        inside.step(1.0 / 60);
        std::vector<kop::Joint> pose = d.pose, got(d.set.own());
        beside.frame.seconds = 1.0 / 60, beside.frame.pose = pose.data(), beside.frame.count = uint32_t(pose.size());
        beside.frame.world = d.world;
        CHECK(beside.motion.step(beside.frame, got.data(), beside.scratch));
        CHECK(std::memcmp(got.data(), inside.out.data() + kGame, got.size() * sizeof(kop::Joint)) == 0);
        CHECK(std::memcmp(pose.data(), d.pose.data(), pose.size() * sizeof(kop::Joint)) == 0);
    }
    // what can't be a step
    ksp::Motion nothing;
    CHECK(!nothing.valid() && !nothing.step(w.frame, own.data(), w.scratch));
    ksm::Scratch small;
    CHECK(!w.motion.step(w.frame, own.data(), small));
    w.frame.count = 102;
    CHECK(!w.motion.step(w.frame, own.data(), w.scratch));
    CHECK(!w.motion.step(w.frame, nullptr, w.scratch));
}

void test_refusals() {
    Character c;
    const uint16_t a = c.add(17, {0.1, 1.7, 0}), b = c.add(a, {0.1, 1.8, 0});
    const std::vector<Spring> good{c.spring(a), c.spring(b)};
    std::string said;
    auto made = [&](const std::vector<Spring>& s, const kop::Set& set, const uint16_t* parents) {
        const char* why = nullptr;
        const auto style = ksp::Style::make(set, records(s), set.rest, parents, false, &why);
        CHECK((style == nullptr) == (why != nullptr));
        said = why ? why : "";
        return style != nullptr;
    };
    CHECK(made(good, c.set, c.parents));
    CHECK(!made({}, c.set, c.parents) && !made(good, c.set, nullptr));
    CHECK(!made({good[1], good[0]}, c.set, c.parents) && !made({good[0], good[0]}, c.set, c.parents));
    auto with = [&](const std::function<void(Spring&)>& change) {
        std::vector<Spring> s = good;
        change(s[1]);
        return made(s, c.set, c.parents);
    };
    CHECK(!with([](Spring& s) { s.joint = 17; }) && !with([](Spring& s) { s.joint = 104; }));
    CHECK(!with([](Spring& s) { s.omega = 0; }) && !with([](Spring& s) { s.damping = NAN; }));
    CHECK(!with([](Spring& s) { s.omega = 500; }) && said.find(" stiffness ") != said.npos);  // as a mod's file calls them
    CHECK(!with([](Spring& s) { s.gravity = 11; }) && said.find(" gravityScale ") != said.npos);
    CHECK(!with([](Spring& s) { s.min_offset.y = 0.01f; }) && !with([](Spring& s) { s.max_offset.z = 2; }));
    CHECK(!with([](Spring& s) { s.frame.w = 5; }) && !with([](Spring& s) { s.frame = {0, 0, 0, 0}; }));
    kop::Set swings = c.set;
    swings.swings[0] = 1;
    CHECK(!made(good, swings, c.parents));
}

// A set as the reader gives it: each body's own rest and springs, and a body without any.
void test_file() {
    Character c;
    const uint16_t ear = c.add(17, {0.1, 1.7, 0}), tail = c.add(1, {0, 1, -0.1});
    kst::File file;
    file.set = c.set;
    file.has_rig = true;
    file.bind = c.set.rest;
    file.bodies.resize(2);
    file.bodies[0].rest = file.bodies[1].rest = c.set.rest;
    file.bodies[1].rest[0].place[1] += 0.02f;
    file.bodies[0].springs = records({c.spring(ear), c.spring(tail)});
    file.bodies[1].springs = records({c.spring(tail)});
    const auto male = ksp::Style::make(file, c.parents, false), female = ksp::Style::make(file, c.parents, true);
    CHECK(male && female && male->spring_count() == 2 && female->spring_count() == 1);
    CHECK(!male->female() && female->female() && male->own_joints() == 2);
    file.bodies[1].springs.clear();
    CHECK(!ksp::Style::make(file, c.parents, true));
    file.bodies.pop_back();  // no female body: the one there is
    const auto shared = ksp::Style::make(file, c.parents, true);
    CHECK(shared && shared->female() && shared->spring_count() == 2);
}

// ---- what a step costs ----

void run_benchmark() {
    const Run run;
    for (int count : {0, 1, 8, 40}) {
        Character c;
        std::vector<Spring> springs;
        const uint32_t anchors[] = {17, 15, 1, 39, 69};
        for (int i = 0; i < std::max(count, 1); ++i) {
            const uint32_t up = anchors[i % 5];
            Spring s = c.spring(c.add(up, c.stands[up] + V{any(-.1, .1), any(-.1, .1), any(-.1, .1)}));
            s.omega = float(any(8, 25)), s.damping = float(any(0.4, 1.2)), s.tilt = 2, s.squash = 0.02f, s.gravity = 0.3f, s.drag = 1, s.wind = 0.5f;
            springs.push_back(s);
        }
        Worn w(c, springs);
        w.frame.strength = count ? 1.f : 0.f;
        w.frame.wind[0] = 3;
        const std::vector<kop::Joint> bind = c.pose;
        std::vector<double> us;
        for (int round = 0; round < 40; ++round)
            for (int i = 0; i < 4 * 60; ++i) {
                run.put(c, i * 240, bind);
                w.out = c.pose;
                w.frame.seconds = 1.0 / 60, w.frame.pose = w.out.data(), w.frame.count = uint32_t(w.out.size()), w.frame.world = c.world;
                const auto t0 = std::chrono::steady_clock::now();
                const bool ok = w.motion.step(w.frame, w.out.data() + kGame, w.scratch);
                const auto t1 = std::chrono::steady_clock::now();
                CHECK(ok);
                if (round) us.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
            }
        std::sort(us.begin(), us.end());
        double sum = 0;
        for (double u : us) sum += u;
        std::printf("BENCH %2d springs%s: scratch=%zu B, median=%.2f us, mean=%.2f us, p99=%.2f us\n", std::max(count, 1),
                    count ? "" : " at strength 0", w.style->workspace_bytes(), us[us.size() / 2], sum / us.size(), us[us.size() * 99 / 100]);
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--bench") == 0) {
        run_benchmark();
        return g_fail != 0;
    }
    test_closed_form();
    test_frame_rates();
    test_ways();
    test_pressed();
    test_wild();
    test_axes();
    test_no_kick();
    test_standing();
    test_chain();
    test_under_strands();
    test_tilt();
    test_squash();
    test_strength();
    test_tuned_as_cooked();
    test_tuning_eases();
    test_tuning_from_rest();
    test_tuning_of_one_bone();
    test_pulls();
    test_sizes();
    test_last_and_memory();
    test_refusals();
    test_file();
    if (g_fail) {
        std::fprintf(stderr, "spring_motion_test: FAIL (%d of %d checks)\n", g_fail, g_checks);
        return 1;
    }
    std::printf("spring_motion_test: PASS (%d checks)\n", g_checks);
    return 0;
}
