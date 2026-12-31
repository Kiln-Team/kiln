// SPDX-License-Identifier: MIT
// KilnCameraTurn's maths without a game or a renderer (turn.h): the way there at any frame rate, the player's own view that
// goes first, the limit up and down, the short way round, asked values that change all the time, and a turn that goes on while
// the player looks around (turn_while_looking). render_test.cpp has it inside the render transaction.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <vector>

#include "../turn.h"

static int checks;
#define CHECK(x)                                                       \
    do {                                                               \
        ++checks;                                                      \
        if (!(x)) {                                                    \
            std::fprintf(stderr, "FAIL turn:%d: %s\n", __LINE__, #x);  \
            std::exit(1);                                              \
        }                                                              \
    } while (0)

using namespace kcam;

// The turn as it was before turn_while_looking, word for word (turn.h of 1.0.3): without a share nothing may differ from it.
namespace before {

// `dt` seconds of the way to (yaw, pitch).
inline void run_turn(TurnState* s, double yaw, double pitch, double dt) {
    while (dt > 0) {  // until the point is there, and what is left of the time after that
        const double way = std::hypot(yaw - s->to_yaw, pitch - s->to_pitch), needs = way / s->rate;
        const bool arrives = needs <= dt;
        const double step = way > 0 ? std::min(dt, needs) : dt;
        const double yaw_rate = way > 0 ? (yaw - s->to_yaw) / way * s->rate : 0, pitch_rate = way > 0 ? (pitch - s->to_pitch) / way * s->rate : 0;
        trail(&s->yaw, &s->yaw_speed, s->to_yaw, yaw_rate, step, kTurnSeconds);
        trail(&s->pitch, &s->pitch_speed, s->to_pitch, pitch_rate, step, kTurnSeconds);
        s->to_yaw = arrives ? yaw : s->to_yaw + yaw_rate * step;
        s->to_pitch = arrives ? pitch : s->to_pitch + pitch_rate * step;
        dt -= step;
    }
}

// One frame, `dt` seconds after the last one, with the player's own view at `stock`.
inline void follow_turn(TurnState* s, const KilnCameraTurn& t, const Quat& stock, double dt, int64_t now) {
    const bool asked = t.degrees_per_second > 0;
    if (asked) s->rate = t.degrees_per_second, s->rest = t.rests_ms / 1000.0;
    const double own = pitch_of(stock), off = apart(s->seen, stock);
    if (off > kCutDegrees && off > kCutSpeed * dt) {  // another camera of the game's
        s->yaw = s->pitch = s->to_yaw = s->to_pitch = 0, s->yaw_speed = s->pitch_speed = 0, s->own = own;
    }
    const bool moved = off > kStillDegrees;
    if (moved) s->seen = stock, s->moved_ns = now, s->runs = false;
    s->was_yaw = s->yaw, s->was_pitch = s->pitch;

    double down, up, was_down, was_up;
    pitch_room(own, asked, &down, &up);
    pitch_room(s->own, asked, &was_down, &was_up);
    // a player who looked further up or down than a turn may go before there was one is led back softly, not at once
    const double under = std::max(0.0, was_down - s->pitch), over = std::max(0.0, s->pitch - was_up);
    s->own = own;

    const double yaw = s->to_yaw + std::remainder((asked ? t.yaw_degrees : 0.0) - s->to_yaw, 360.0);  // the short way round
    const double pitch = std::clamp(asked ? static_cast<double>(t.pitch_degrees) : 0.0, down, up);
    const double rested = static_cast<double>(now - s->moved_ns) / 1e9 - std::max(s->rest, kLeastRest);
    if (s->rate > 0 && !moved && (s->runs || rested > 0)) {
        run_turn(s, yaw, pitch, s->runs ? dt : std::min(dt, rested));
        s->runs = true;
    } else {
        s->to_yaw = s->yaw, s->to_pitch = s->pitch, s->yaw_speed = s->pitch_speed = 0;
    }

    // the player looks further up or down than there is room for: the turn gives way, and keeps what is left of it
    const double least = down - under, most = up + over;
    if (s->pitch < least) s->pitch = least, s->pitch_speed = std::max(s->pitch_speed, 0.0);
    if (s->pitch > most) s->pitch = most, s->pitch_speed = std::min(s->pitch_speed, 0.0);
    s->to_pitch = std::clamp(s->to_pitch, least, most);

    if (s->to_yaw == yaw && s->to_pitch == pitch && std::hypot(s->yaw - yaw, s->pitch - pitch) < kThereDegrees &&
        std::hypot(s->yaw_speed, s->pitch_speed) < kThereSpeed) {
        s->was_yaw -= yaw - (asked ? t.yaw_degrees : 0.0);  // it is counted from -180 to 180 again
        s->yaw = s->to_yaw = asked ? t.yaw_degrees : 0.0, s->pitch = s->to_pitch = pitch, s->yaw_speed = s->pitch_speed = 0;
    }
    if (std::fabs(s->to_yaw) > 360) {  // round and round
        const double rounds = 360 * std::round(s->to_yaw / 360);
        s->yaw -= rounds, s->to_yaw -= rounds, s->was_yaw -= rounds;
    }
}

}  // namespace before

namespace {

bool near(double a, double b, double eps = 1e-9) { return std::fabs(a - b) <= eps; }
Quat about_y(double degrees) { return {0, std::sin(radians(degrees) / 2), 0, std::cos(radians(degrees) / 2)}; }
// The player's own view: a heading, and up.
Quat view(double yaw, double up) { return normalize(mul(about_y(yaw), Quat{std::sin(radians(-up) / 2), 0, 0, std::cos(radians(-up) / 2)})); }
double heading(const Quat& q) {
    const Vec3 f = rotate(q, {0, 0, 1});
    return std::atan2(f.x, f.z) * 180 / kPi;
}
KilnCameraTurn ask(double yaw, double pitch, double rate = 25, uint32_t rest = 600) { return {static_cast<float>(yaw), static_cast<float>(pitch), static_cast<float>(rate), rest}; }

// Frames of 30, 60 and 144 a second, and uneven ones (3 to 70 ms).
constexpr int kKinds = 4;
int64_t frame_ns(int kind, int i) {
    static const int kUneven[] = {16, 3, 41, 7, 22, 70, 5, 11, 33, 8, 17, 9};  // ms
    switch (kind) {
    case 0: return (i + 1) * 1'000'000'000LL / 30 - i * 1'000'000'000LL / 30;
    case 1: return (i + 1) * 1'000'000'000LL / 60 - i * 1'000'000'000LL / 60;
    case 2: return (i + 1) * 1'000'000'000LL / 144 - i * 1'000'000'000LL / 144;
    default: return kUneven[i % 12] * 1'000'000LL;
    }
}

struct Player {
    TurnCamera camera;
    KilnCameraRequest q{};
    int64_t now = 9'000'000'000;
    Quat own = view(20, -10);
    TurnState s;
    int frames = 0;
    double fastest = 0, sharpest = 0;  // degrees a second, and how much that changes in a second (while it runs)
    double bends = 0;                  //   and in every frame, whatever the view does
    double mouse = 0, at = 20;         // degrees a second to the right in `run`, and where that is by now
    bool gives_way = false;            // the player looks past the limit in moves too small to count as one: then it is quicker

    explicit Player(const KilnCameraTurn& t = {}, float looking = 0) {
        q.parts = KILN_CAMERA_PROFILE, q.turn = t, q.turn_while_looking = looking;
        frame(0);
    }
    void frame(int64_t ns) {
        now += ns;
        const TurnState before = s;
        s = camera.follow(q, 7, 5, own, frames > 0, false, now);
        camera.shown(s);
        ++frames;
        const double dt = static_cast<double>(ns) / 1e9;
        fastest = std::fmax(fastest, std::hypot(s.yaw_speed, s.pitch_speed));
        if (dt > 0) bends = std::fmax(bends, std::hypot(s.yaw_speed - before.yaw_speed, s.pitch_speed - before.pitch_speed) / dt);
        if (dt > 0 && s.runs) sharpest = std::fmax(sharpest, std::hypot(s.yaw_speed - before.yaw_speed, s.pitch_speed - before.pitch_speed) / dt);
        // never further in a frame than the rate allows (a turn that gives way to the player aside)
        if (dt > 0 && s.runs && !gives_way) CHECK(std::hypot(s.yaw - s.was_yaw, s.pitch - s.was_pitch) <= s.rate * dt + 1e-9);
    }
    void run(double seconds, int kind = 1, const std::function<void()>& each = {}) {
        const int64_t until = now + static_cast<int64_t>(seconds * 1e9);
        for (int i = 0; now < until; ++i) {
            if (each) each();
            const int64_t ns = std::min(frame_ns(kind, i), until - now);
            if (mouse != 0) at += mouse * static_cast<double>(ns) / 1e9, own = view(at, -10);
            frame(ns);
        }
    }
    Quat picture() const { return turned(own, s); }
};

// The turn after `seconds` at 60 degrees right and 20 up, all in one go: what every frame rate has to give.
void test_the_same_path_at_any_frame_rate() {
    std::vector<double> yaw[kKinds + 1], pitch[kKinds + 1];
    for (int kind = 0; kind <= kKinds; ++kind) {
        Player p(ask(60, 20));
        for (double t = 0; t < 6; t += 0.25) {
            if (kind == kKinds) {
                // one frame for all of it, from the start
                Player once(ask(60, 20));
                once.frame(static_cast<int64_t>((t + 0.25) * 1e9));
                yaw[kind].push_back(once.s.yaw), pitch[kind].push_back(once.s.pitch);
                continue;
            }
            const double before = p.s.yaw;
            p.run(0.25, kind);
            yaw[kind].push_back(p.s.yaw), pitch[kind].push_back(p.s.pitch);
            CHECK(p.s.yaw >= before && p.s.yaw <= 60 && near(p.s.pitch, p.s.yaw / 3, 1e-3));  // straight there, never past it
        }
        CHECK(p.fastest <= 25 + 1e-9 && (kind == kKinds || p.fastest > 24.5));
    }
    for (int kind = 0; kind < kKinds; ++kind)
        for (size_t i = 0; i < yaw[kKinds].size(); ++i) CHECK(near(yaw[kind][i], yaw[kKinds][i], 2e-4) && near(pitch[kind][i], pitch[kKinds][i], 2e-4));
    const std::vector<double>& y = yaw[kKinds];
    CHECK(y[1] == 0 && y[2] > 0 && y[2] < 0.6);          // 0.6 s of rest, then softly
    CHECK(near((y[9] - y[8]) * 4 * std::hypot(1, 1.0 / 3), 25, 0.1));  // the rate in the middle
    CHECK(y[13] < 60 && y[15] > 59 && y.back() == 60);    // 63 degrees at 25 a second: there after 0.6 + 2.5 s and the soft end
}

void test_soft_at_both_ends() {
    Player p(ask(-50, 0));
    p.run(0.6, 2);
    CHECK(p.s.yaw == 0);
    double speed = 0;
    p.run(5, 2, [&] {  // the speed grows and falls without a step: at most 0.4 degrees a second from frame to frame
        CHECK(std::fabs(p.s.yaw_speed - speed) < 0.4 && p.s.yaw_speed <= 1e-12);
        speed = p.s.yaw_speed;
    });
    CHECK(p.s.yaw == -50 && p.s.yaw_speed == 0);
    // every rate there is
    for (double rate : {5.0, 25.0, 90.0}) {
        Player r(ask(160, -30, rate));
        r.run(163 / rate + 4);
        CHECK(r.s.yaw == 160 && r.s.pitch == -30 && r.fastest <= rate + 1e-9 && r.fastest > rate * 0.9);
    }
}

void test_only_while_the_view_rests() {
    for (uint32_t rest : {0u, 50u, 500u, 800u, 5000u}) {
        Player p(ask(30, 0, 25, rest));
        const double seen = std::fmax(rest / 1000.0, kLeastRest);
        p.run(seen, 2);
        CHECK(p.s.yaw == 0);
        p.run(0.05, 2);
        CHECK(p.s.yaw > 0 && p.s.yaw < 0.2);
    }
    for (int kind = 0; kind < kKinds; ++kind) {
        Player p(ask(60, 20));
        p.run(2, kind);
        const double yaw = p.s.yaw, pitch = p.s.pitch;
        CHECK(yaw > 10 && yaw < 50);
        // the player looks round: the turn stands, and the picture goes with the mouse, degree for degree
        double at = 20;
        const double before = heading(p.picture());
        p.run(1, kind, [&] { at += 0.5, p.own = view(at, -10); });
        CHECK(p.s.yaw == yaw && p.s.pitch == pitch && p.s.yaw_speed == 0);
        CHECK(near(std::remainder(heading(p.picture()) - before - (at - 20), 360), 0, 1e-6));
        // and lets go: it rests again first, then goes on
        p.run(0.59, kind);
        CHECK(p.s.yaw == yaw);
        p.run(5, kind);
        CHECK(p.s.yaw == 60 && p.s.pitch == 20);
    }
    // a slow drag is one (half a degree a second), a hand that rests on the mouse is not
    Player slow(ask(60, 0)), hand(ask(60, 0)), none(ask(60, 0));
    double at = 20;
    int i = 0;
    slow.run(4, 2, [&] { at += 0.5 / 144, slow.own = view(at, -10); });
    hand.run(4, 2, [&] { hand.own = view(20 + (i++ % 2 ? 0.03 : -0.03), -10); });
    none.run(4, 2);
    CHECK(slow.s.yaw == 0 && near(hand.s.yaw, none.s.yaw, 1e-9) && none.s.yaw > 50);
}

void test_the_limit_up_and_down() {
    // whatever the player looks at and whatever is asked: the whole pitch ends inside 85 degrees, and was never outside
    for (int own = -89; own <= 89; own += 1)
        for (double asked : {-85.0, -40.0, 0.0, 40.0, 85.0}) {
            Player p;
            p.own = view(130, own);
            p.frame(0);
            p.q.turn = ask(35, asked, 90, 0);
            const double most = std::fmax(85, std::abs(own));  // a player who looks further than that already is led back softly
            p.run(4.5, 0, [&] { CHECK(std::fabs(pitch_of(p.picture())) <= most + 1e-6); });
            CHECK(near(pitch_of(p.picture()), std::clamp(own + asked, -85.0, 85.0), 1e-4) && p.fastest <= 90 + 1e-9);
            CHECK(near(std::remainder(heading(p.picture()) - 165, 360), 0, 1e-4));
        }
    // the player looks further up against a turn that is up already: it gives way at once and nothing jumps
    Player p(ask(0, 60));
    p.run(6);
    CHECK(p.s.pitch == 60);
    double up = -10, before = 50;
    for (int i = 0; i < 216; ++i) {
        up += 0.4, p.own = view(20, up);
        p.frame(frame_ns(2, i));
        const double now = pitch_of(p.picture());
        CHECK(now <= 85 + 1e-6 && now >= before - 1e-6 && now - before < 0.41);
        before = now;
    }
    CHECK(up > 70 && near(before, 85, 1e-5));
    // and down again: the picture goes down with the first bit of it, with what was left of the turn
    const double left = p.s.pitch;
    CHECK(left < 15);
    p.run(0.5, 2, [&] { up -= 0.4, p.own = view(20, up); });
    CHECK(p.s.pitch == left && near(pitch_of(p.picture()), up + left, 1e-6));
    // when it rests, the turn comes back as far as there is room
    p.run(5);
    CHECK(near(pitch_of(p.picture()), 85, 1e-4) && near(p.s.pitch, 85 - up, 1e-3));
}

void test_a_level_horizon() {
    for (int own = -84; own <= 84; own += 12)
        for (int yaw = -180; yaw <= 180; yaw += 30)
            for (int pitch = -84 - own; pitch <= 84 - own; pitch += 21) {
                const Quat q = turned(view(77, own), yaw, pitch);
                CHECK(near(rotate(q, {1, 0, 0}).y, 0, 1e-12) && rotate(q, {0, 1, 0}).y > 0 && near(norm2(q), 1, 1e-12));
                CHECK(near(pitch_of(q), own + pitch, 1e-6) && near(std::remainder(heading(q) - 77 - yaw, 360), 0, 1e-6));
            }
    // to the right is toward +X from +Z, up is +Y
    CHECK(rotate(turned({}, 10, 0), {0, 0, 1}).x > 0 && rotate(turned({}, 0, 10), {0, 0, 1}).y > 0);
    // nothing is nothing, bit for bit
    const Quat q = view(12.345, -6.789), same = turned(q, 0, 0);
    CHECK(!std::memcmp(&q, &same, sizeof q));
}

void test_the_short_way_round() {
    // 179 becomes -179 while the slope goes on: two degrees further, no swing all the way round
    Player p(ask(179, 0, 90));
    p.run(6);
    CHECK(p.s.yaw == 179);
    p.q.turn = ask(-179, 0, 90);
    p.run(3, 1, [&] { CHECK(std::fabs(std::remainder(p.s.yaw - 180, 360)) <= 1 + 1e-6); });
    CHECK(p.s.yaw == -179);
    // to and fro across it, five times a second, on its way there and there
    Player f(ask(170, 0, 45, 500));
    int i = 0;
    double before = 0;
    f.run(8, 1, [&] {
        if (i % 12 == 0) f.q.turn = ask(i / 12 % 2 ? 178 : -178, 0, 45, 500);
        ++i;
        CHECK(std::fabs(f.s.yaw - before) < 0.76);
        before = f.s.yaw;
    });
    CHECK(near(std::fabs(std::remainder(f.s.yaw, 360)), 180, 2.1));
    // from there back to nothing by the nearer side
    for (double at : {-170.0, 170.0}) {
        Player b(ask(at, 0, 90));
        b.run(4);
        b.q.turn = ask(at > 0 ? -170 : 170, 0, 90);  // across: 190
        b.run(3);
        b.q.turn = {};
        double most = 0;
        b.run(6, 1, [&] { most = std::fmax(most, std::fabs(std::remainder(b.s.yaw, 360))); });
        CHECK(b.s.yaw == 0 && most <= 180);
        Player c(ask(at, 0, 90));  // and one that did not cross it goes back the way it came
        c.run(4);
        c.q.turn = {};
        c.run(5, 1, [&] { CHECK(c.s.yaw * at >= 0); });
        CHECK(c.s.yaw == 0);
    }
    // round and round for a minute: it follows evenly
    Player r(ask(0, 0, 60, 0));
    double asked = 0;
    r.run(60, 0, [&] { asked = std::remainder(asked + 1, 360), r.q.turn = ask(asked, 0, 60, 0); });
    CHECK(std::fabs(r.s.to_yaw) <= 540 && r.s.yaw_speed > 29 && r.fastest <= 60 + 1e-9);
}

void test_values_that_change_all_the_time() {
    // The slope under it grows by 10 degrees a second and the mod says so five times a second: the turn goes by 10 degrees a
    // second, evenly, at any frame rate.
    const double soft = 2 * 25 * kSettles / kTurnSeconds / std::exp(1.0);  // the sharpest a point that jumps about can make it
    std::vector<double> ends;
    for (int kind = 0; kind < kKinds; ++kind) {
        Player p(ask(0, 0));
        double least = 1e9, most = 0, t = 0;
        const int64_t start = p.now;
        int said = -1;
        p.run(7, kind, [&] {
            t = static_cast<double>(p.now - start) / 1e9;
            if (static_cast<int>(t * 5) != said) said = static_cast<int>(t * 5), p.q.turn = ask(0, -10 * (said / 5.0));
            if (t < 2.5) return;
            least = std::fmin(least, -p.s.pitch_speed), most = std::fmax(most, -p.s.pitch_speed);
        });
        const double even = kind == 3 ? 1.5 : 1;  // in uneven frames the values come at uneven times too
        CHECK(least > 10 - even && most < 10 + even && p.fastest <= 25 + 1e-9 && p.sharpest <= soft);
        ends.push_back(p.s.pitch);
    }
    for (double e : ends) CHECK(near(e, ends[0], 0.5) && e < -60 && e > -69);
    // further away each time than it can go: at its rate all the time, not a hair of a new start
    for (int kind = 0; kind < kKinds; ++kind) {
        Player p(ask(20, 0));
        double t = 0;
        const int64_t start = p.now;
        int said = -1;
        p.run(6, kind, [&] {
            t = static_cast<double>(p.now - start) / 1e9;
            if (static_cast<int>(t * 5) != said) said = static_cast<int>(t * 5), p.q.turn = ask(20 + 6 * said, 0);
            if (t > 2.6) CHECK(p.s.yaw_speed > 24.9);
        });
        CHECK(p.fastest <= 25 + 1e-9 && p.sharpest <= soft);
    }
    // to and fro and about: never faster, never a step in the speed
    for (int kind = 0; kind < kKinds; ++kind) {
        Player p(ask(60, 30));
        int said = -1;
        const int64_t start = p.now;
        uint32_t dice = 77;
        p.run(20, kind, [&] {
            const int s = static_cast<int>(static_cast<double>(p.now - start) / 2e8);
            if (s == said) return;
            said = s, dice = dice * 1664525u + 1013904223u;
            p.q.turn = dice % 5 ? ask(static_cast<int>(dice >> 8) % 120 - 60, static_cast<int>(dice >> 16) % 80 - 40) : KilnCameraTurn{};
        });
        CHECK(p.fastest <= 25 + 1e-9 && p.fastest > 5 && p.sharpest <= soft);
    }
    // the same value said again changes nothing at all
    Player once(ask(60, 20)), again(ask(60, 20));
    once.run(3, 3);
    again.run(3, 3, [&] { again.q.turn = ask(60, 20); });
    CHECK(once.s.yaw == again.s.yaw && once.s.yaw_speed == again.s.yaw_speed);
    // another rate or rest in the middle: it goes on from the speed it has
    Player w(ask(80, 0, 25, 500));
    w.run(1.5);
    const double speed = w.s.yaw_speed;
    w.q.turn = ask(80, 0, 40, 5000);
    w.run(0.1, 2, [&] { CHECK(w.s.yaw_speed >= speed && w.s.yaw_speed <= 40); });
    CHECK(speed > 20 && w.s.yaw_speed > speed);
}

void test_back_to_nothing() {
    for (const KilnCameraTurn& none : {KilnCameraTurn{}, ask(0, 0)})
        for (int kind = 0; kind < kKinds; ++kind) {
            Player p(ask(-60, 20));
            p.run(6, kind);
            CHECK(p.s.yaw == -60 && p.s.pitch == 20);
            // at the rate it had, only while the view rests, softly
            p.q.turn = none;
            double at = 20;
            p.run(0.5, kind, [&] { at += 0.4, p.own = view(at, -10); });
            CHECK(p.s.yaw == -60);
            p.run(0.55, kind);
            CHECK(p.s.yaw == -60);
            p.fastest = 0;
            p.run(1.55, kind);
            CHECK(p.s.yaw < -20 && p.s.yaw > -50 && p.fastest > 24 && p.fastest <= 25 + 1e-9);
            p.run(4, kind);
            CHECK(p.s.yaw == 0 && p.s.pitch == 0 && p.s.yaw_speed == 0);
            const Quat q = p.picture();
            CHECK(!std::memcmp(&q, &p.own, sizeof q));
        }
    // stopped by the mouse in the middle of the way back: the rate and the rest are still the ones it had
    Player p(ask(60, 0, 50, 1000));
    p.run(5);
    p.q.turn = {};
    p.run(0.5);
    p.own = view(50, 0);
    p.run(1);
    const double yaw = p.s.yaw;
    CHECK(yaw > 40 && yaw < 60);
    p.run(0.5);
    CHECK(p.s.yaw < yaw && p.s.rate == 50);
    // where the player looks straight up in the meantime there is always room to get back to nothing
    Player h(ask(0, 70));
    h.run(6);
    h.q.turn = {};
    h.own = view(20, 88);
    h.run(3);
    CHECK(h.s.pitch == 0 && near(pitch_of(h.picture()), 88, 1e-6));
}

// ---- while the player looks around (turn_while_looking) ----

// The sharpest a point that changes its pace by this much can make the turn, however often it does.
double soft(double degrees_per_second) { return degrees_per_second * kSettles / kTurnSeconds / std::exp(1.0) * (1 + 1e-6); }

bool same(const TurnState& a, const TurnState& b) {
    return a.lease == b.lease && a.entity == b.entity && a.ns == b.ns && a.yaw == b.yaw && a.pitch == b.pitch && a.yaw_speed == b.yaw_speed &&
           a.pitch_speed == b.pitch_speed && a.to_yaw == b.to_yaw && a.to_pitch == b.to_pitch && a.rate == b.rate && a.rest == b.rest && a.was_yaw == b.was_yaw &&
           a.was_pitch == b.was_pitch && a.own == b.own && !std::memcmp(&a.seen, &b.seen, sizeof a.seen) && a.moved_ns == b.moved_ns && a.runs == b.runs;
}

void test_no_share_is_as_before() {
    // a minute of a mouse that moves, drags, rests and looks up and down past the limit, and of asked values that change, end and
    // come back: every number of every frame is the one it was, bit for bit
    for (int kind = 0; kind < kKinds; ++kind)
        for (uint32_t seed = 1; seed <= 8; ++seed) {
            Player p(ask(60, 20));
            p.gives_way = true;
            TurnState was = p.s;
            uint32_t dice = seed * 7919;
            const auto roll = [&](uint32_t n) {
                dice = dice * 1664525u + 1013904223u;
                return (dice >> 8) % n;
            };
            double yaw = 20, up = -10, yaw_speed = 0, up_speed = 0;
            int stood = 0, moved = 0, ran = 0;
            for (int64_t t = 0, i = 0, hand = 0, slope = 0; t < 60'000'000'000; ++i) {
                const int64_t ns = frame_ns(kind, static_cast<int>(i));
                t += ns;
                if (t > hand) {
                    hand = t + 200'000'000 + roll(1800) * 1'000'000LL;
                    const uint32_t what = roll(4);
                    yaw_speed = what == 0 ? 0 : what == 1 ? 0.7 : static_cast<double>(roll(200)) - 100;
                    up_speed = what < 2 ? 0 : static_cast<double>(roll(160)) - 80;
                }
                if (t > slope) {
                    slope = t + 100'000'000 + roll(3000) * 1'000'000LL;
                    p.q.turn = roll(5) ? ask(static_cast<int>(roll(360)) - 180, static_cast<int>(roll(341)) - 170, 5 + roll(86), roll(900)) : KilnCameraTurn{};
                }
                const double dt = static_cast<double>(ns) / 1e9;
                yaw += yaw_speed * dt, up = std::clamp(up + up_speed * dt, -89.0, 89.0);
                p.own = view(yaw, up);
                p.frame(ns);
                was.ns = p.now;
                before::follow_turn(&was, p.q.turn, p.own, dt, p.now);
                CHECK(same(p.s, was) && p.s.looking == 0);
                ++(p.s.moved_ns == p.now ? moved : p.s.runs ? ran : stood);
            }
            CHECK(moved > 100 && ran > 100 && stood > 100);  // all three were there
        }
}

void test_the_full_share() {
    // as if the view rested: the path of a turn that nobody disturbs, without the wait before it
    for (int kind = 0; kind < kKinds; ++kind) {
        Player p(ask(60, 20), 1), still(ask(60, 20), 1), today(ask(60, 20));
        p.mouse = 60;
        today.run(0.6, kind);
        CHECK(today.s.yaw == 0);
        for (int i = 0; i < 36; ++i) {
            p.run(1.0 / 6, kind), still.run(1.0 / 6, kind), today.run(1.0 / 6, kind);
            CHECK(p.s.moved_ns > p.now - 20'000'000 && !p.s.runs);  // it never rests
            CHECK(near(p.s.yaw, today.s.yaw, 2e-4) && near(p.s.pitch, today.s.pitch, 2e-4) && near(p.s.yaw_speed, today.s.yaw_speed, 2e-3));
            CHECK(near(still.s.yaw, today.s.yaw, 2e-4) && near(still.s.pitch, today.s.pitch, 2e-4));
            // the mouse counts in full, and the turn on top of it
            CHECK(near(std::remainder(heading(p.picture()) - p.at - p.s.yaw, 360), 0, 1e-6) && near(pitch_of(p.picture()), p.s.pitch - 10, 1e-6));
        }
        CHECK(p.s.yaw == 60 && p.s.pitch == 20 && p.fastest <= 25 + 1e-9 && p.fastest > 24.5 && p.bends <= soft(25));
        // it is there, and stays there while the mouse moves on
        p.run(1, kind, [&] { CHECK(p.s.yaw == 60 && p.s.pitch == 20 && p.s.yaw_speed == 0); });
    }
}

void test_a_share_of_the_rate() {
    // 25 degrees a second, and 10 while the player looks around. The mouse starts and stops on whole sixths of a second, where a
    // frame ends at 30, 60 and 144 a second: the same path at each of them.
    std::vector<double> path[kKinds];
    for (int kind = 0; kind < kKinds; ++kind) {
        Player p(ask(170, 0), 0.4f);
        const auto go = [&](int sixths, double mouse, const std::function<void()>& each = {}) {
            p.mouse = mouse;
            for (int i = 0; i < sixths; ++i) p.run(1.0 / 6, kind, each), path[kind].push_back(p.s.yaw);
        };
        go(3, 0);  // a new one has not rested yet: it starts at once, at its share
        CHECK(p.s.yaw > 1 && !p.s.runs && p.fastest <= 10 + 1e-6);
        go(15, 0);
        CHECK(p.s.runs && p.s.yaw_speed > 24.9 && p.s.yaw_speed <= 25 + 1e-9 && p.bends <= soft(25));
        // the mouse starts: down to its share, evenly, never slower than that
        p.bends = 0;
        double speed = p.s.yaw_speed;
        go(12, 60, [&] { CHECK(p.s.yaw_speed <= speed + 1e-9 && p.s.yaw_speed >= 10 - 1e-6); speed = p.s.yaw_speed; });
        CHECK(!p.s.runs && near(p.s.yaw_speed, 10, 0.01));
        // the mouse stops: at its share until the view has rested for 0.6 s, then up to the rate again
        p.mouse = 0;
        p.run(0.59, kind, [&] { CHECK(near(p.s.yaw_speed, 10, 0.01)); });
        p.run(1.0 / 6 * 4 - 0.59, kind);
        for (int i = 0; i < 4; ++i) path[kind].push_back(p.s.yaw);
        speed = p.s.yaw_speed;
        go(8, 0, [&] { CHECK(p.s.yaw_speed >= speed - 1e-9); speed = p.s.yaw_speed; });
        CHECK(p.s.runs && p.s.yaw_speed > 24.8 && p.s.yaw_speed <= 25 + 1e-9);
        CHECK(p.bends <= soft(15) && p.bends > soft(15) * 0.8);  // the softest there is for 15 degrees a second more or less
        // on and off all the time, some rests long enough and some not
        for (int i = 0; i < 3; ++i) go(1, 90), go(1 + i * 2, 0);
        CHECK(p.bends <= soft(15) && p.s.yaw > 100 && p.s.yaw < 165);
        // and it arrives as softly as any other
        go(24, 0);
        CHECK(p.s.yaw == 170 && p.s.yaw_speed == 0 && p.bends <= soft(25) && p.fastest <= 25 + 1e-9);
    }
    for (int kind = 1; kind < kKinds; ++kind)
        for (size_t i = 0; i < path[0].size(); ++i) CHECK(near(path[kind][i], path[0][i], kind == 3 ? 0.2 : 2e-4));  // in uneven frames the mouse stops a frame sooner or later
}

void test_a_mouse_that_never_rests() {
    for (int kind = 0; kind < kKinds; ++kind) {
        // the whole way at its share, as a turn that is asked at that rate; a mouse that stops too shortly to count is the same
        Player p(ask(60, 20), 0.4f), slower(ask(60, 20, 10), 1), tugs(ask(60, 20), 0.4f), drag(ask(60, 20), 0.4f);
        p.mouse = slower.mouse = 60;
        drag.mouse = 0.5;  // half a degree a second is no rest either
        for (int i = 0; i < 66; ++i) {
            tugs.mouse = i % 3 ? 0 : -80;
            for (Player* one : {&p, &slower, &tugs, &drag}) {
                one->run(1.0 / 6, kind);
                CHECK(!one->s.runs && near(one->s.yaw, p.s.yaw, 2e-4) && near(one->s.pitch, p.s.pitch, 2e-4));
            }
        }
        for (const Player* one : {&p, &slower, &tugs, &drag}) CHECK(one->s.yaw == 60 && one->s.pitch == 20 && one->fastest <= 10 + 1e-6 && one->fastest > 9.9 && one->bends <= soft(10));
        // round and round, asked anew five times a second as a mod does it: at its share all the time
        Player r(ask(0, 0), 0.4f);
        r.mouse = 45;
        double asked = 0;
        for (int i = 0; i < 60; ++i) asked += 4, r.q.turn = ask(std::remainder(asked, 360), 0), r.run(0.2, kind);
        CHECK(near(r.s.yaw_speed, 10, 0.01) && r.fastest <= 10 + 1e-6 && r.bends <= soft(10));
    }
}

void test_the_limit_while_looking() {
    // the player looks up and down all the time, with and against the turn: the whole pitch never leaves 85 degrees, and the
    // picture never moves further in a frame than the mouse and the turn together
    for (int kind = 0; kind < kKinds; ++kind)
        for (float share : {0.1f, 0.4f, 1.0f})
            for (double asked : {-170.0, -85.0, -40.0, 0.0, 40.0, 85.0, 120.0})
                for (double rate : {25.0, 90.0}) {
                    Player p(ask(35, asked, rate), share);
                    p.gives_way = true;
                    double own = -10, seen = pitch_of(p.picture()), t = 0;
                    double least = 90, most = -90;
                    for (int i = 0; t < 12; ++i) {
                        const int64_t ns = frame_ns(kind, i);
                        const double dt = static_cast<double>(ns) / 1e9, next = 84 * std::sin((t += dt) * 1.3 - 0.12);
                        const double moved = std::fabs(next - own);
                        own = next, p.own = view(20, own);
                        p.frame(ns);
                        const double now = pitch_of(p.picture());
                        CHECK(std::fabs(now) <= 85 + 1e-6 && std::fabs(now - seen) <= moved + rate * dt + 1e-6);
                        CHECK(near(now, own + p.s.pitch, 1e-6) && std::fabs(p.s.yaw) <= 35 + 1e-9);
                        seen = now, least = std::fmin(least, now), most = std::fmax(most, now);
                    }
                    CHECK(p.s.yaw > 0 && (p.s.yaw == 35 || share < 0.4f || asked != 0));  // up and down take their part of the rate
                    if (share == 1 && asked != 0) CHECK(asked > 0 ? most > 84.9 : least < -84.9);  // it was there
                }
    // up against a turn that is up already, at every share: it gives way at once, the picture stands at the limit and never turns back
    for (float share : {0.1f, 0.4f, 1.0f})
        for (int way : {1, -1}) {
            Player p(ask(0, 60 * way), share);
            p.own = view(20, -10 * way);
            p.run(6);
            CHECK(near(p.s.pitch, 60 * way, 1e-9));
            double up = -10, before = 50;
            for (int i = 0; i < 216; ++i) {
                up += 0.4, p.own = view(20, up * way);
                p.frame(frame_ns(2, i));
                const double now = pitch_of(p.picture()) * way;
                CHECK(now <= 85 + 1e-6 && now >= before - 1e-6 && now - before < 0.41);
                before = now;
            }
            CHECK(up > 70 && near(before, 85, 1e-5) && p.s.pitch * way < 15);
            // and down again: the mouse counts at once, and the turn bends from giving way to coming back, at no more than its share
            const double left = p.s.pitch * way;
            double most = 0;
            for (int i = 0; i < 288; ++i) {
                const double was = p.s.pitch * way;
                up -= 0.2, p.own = view(20, up * way);
                p.frame(frame_ns(2, i));
                most = std::fmax(most, (p.s.pitch * way - was) * 144);
                CHECK(p.s.pitch * way >= (i < 6 ? left - 0.5 : was) - 1e-9 && pitch_of(p.picture()) * way <= 85 + 1e-6);
            }
            CHECK(p.s.pitch * way > left + 25 * share && most <= 25 * share + 1e-4 && most > 25 * share * 0.9);
            p.run(6);
            CHECK(near(p.s.pitch, 60 * way, 1e-6));
        }
}

void test_more_than_is_shown() {
    // up to 170 may be asked for: the picture stops at 85 in all, wherever the player looks, and is never outside
    for (int own = -80; own <= 80; own += 5)
        for (double asked : {-170.0, -150.0, -120.0, 120.0, 150.0, 170.0}) {
            Player p;
            p.own = view(130, own);
            p.frame(0);
            p.q.turn = ask(35, asked, 90, 0);
            p.run(4.5, 0, [&] { CHECK(std::fabs(pitch_of(p.picture())) <= 85 + 1e-6); });
            CHECK(near(pitch_of(p.picture()), std::clamp(own + asked, -85.0, 85.0), 1e-4) && near(p.s.pitch, std::clamp(own + asked, -85.0, 85.0) - own, 1e-4));
            CHECK(near(std::remainder(heading(p.picture()) - 165, 360), 0, 1e-4) && near(rotate(p.picture(), {1, 0, 0}).y, 0, 1e-9) && p.fastest <= 90 + 1e-9);
        }
    // a player who has pulled their view up by 75 against a turn that goes down: with 85 it ends 10 degrees down, now where it is needed
    const auto shown = [](double own, double asked) {
        Player p(ask(0, asked));
        p.own = view(20, own);
        p.run(12);
        return pitch_of(p.picture());
    };
    CHECK(near(shown(75, -85), -10, 1e-4) && near(shown(75, -150), -75, 1e-4) && near(shown(75, -170), -85, 1e-4) && near(shown(-75, -150), -85, 1e-4) && near(shown(0, 120), 85, 1e-4));
    // and when they let the view down again, it gives way: the picture stays where it was, at the limit
    for (float share : {0.0f, 0.4f, 1.0f}) {
        Player p(ask(0, -160), share);
        p.own = view(20, 75);
        p.run(12);
        CHECK(near(p.s.pitch, -160, 1e-9) && near(pitch_of(p.picture()), -85, 1e-6));
        double own = 75;
        p.run(1, 2, [&] {
            CHECK(near(pitch_of(p.picture()), -85, 1e-5));
            own -= 0.5, p.own = view(20, own);
        });
        CHECK(own < 5 && near(p.s.pitch, -85 - own, 1e-5));
        // up once more: the mouse counts in full, and the turn bends from giving way to going down, never faster than it may
        double before = pitch_of(p.picture());
        p.run(1, 2, [&] {
            const double now = pitch_of(p.picture());
            CHECK(now == before || std::fabs(now - before - 0.5) <= 25 * share / 144 + 1e-4);
            before = now, own += 0.5, p.own = view(20, own);
        });
        CHECK(share > 0 ? pitch_of(p.picture()) < -13 - 15 * share : near(pitch_of(p.picture()), -85 + 72, 0.6));
    }
}

void test_the_share_changes() {
    for (int kind = 0; kind < kKinds; ++kind) {
        // the way back to nothing keeps the share, as it keeps the rate and the rest (a request without a turn has none to say)
        Player p(ask(-60, 20), 0.4f);
        p.run(8, kind);
        CHECK(p.s.yaw == -60 && p.s.pitch == 20);
        p.q.turn = {}, p.q.turn_while_looking = 0;
        p.mouse = 60, p.fastest = p.bends = 0;
        p.run(3, kind);
        CHECK(p.s.yaw > -50 && p.s.yaw < -20 && p.fastest > 9.9 && p.fastest <= 10 + 1e-6 && p.bends <= soft(10));
        p.run(6, kind);
        CHECK(p.s.yaw == 0 && p.s.pitch == 0 && p.s.yaw_speed == 0);
        const Quat q = p.picture();
        CHECK(!std::memcmp(&q, &p.own, sizeof q));
        // another share in the middle of it: it bends to that
        Player c(ask(170, 0), 0.4f);
        c.mouse = 60;
        c.run(3, kind);
        c.bends = 0, c.q.turn_while_looking = 1;
        c.run(2, kind);
        CHECK(near(c.s.yaw_speed, 25, 0.01) && c.bends <= soft(15));
        c.q.turn_while_looking = 0.4f;
        c.run(2, kind);
        CHECK(near(c.s.yaw_speed, 10, 0.01) && c.bends <= soft(15));
        // none any more: it stands while the player looks around, as without one
        c.q.turn_while_looking = 0;
        const double yaw = c.s.yaw;
        c.run(1, kind);
        CHECK(c.s.yaw == yaw && c.s.yaw_speed == 0);
        // and the first mouse movement after a turn with a share does not touch the view's own numbers
        CHECK(near(std::remainder(heading(c.picture()) - c.at - yaw, 360), 0, 1e-6));
    }
}

void test_hard_ends() {
    const auto turned_by = [](const std::function<TurnState(Player&)>& next) {
        Player p(ask(60, 20));
        p.run(6);
        CHECK(p.s.yaw == 60);
        return next(p);
    };
    const int64_t f = 16'000'000;
    CHECK(turned_by([&](Player& p) { return p.camera.follow(p.q, 7, 5, p.own, true, false, p.now + f); }).yaw == 60);
    CHECK(turned_by([&](Player& p) { return p.camera.follow(p.q, 8, 5, p.own, true, false, p.now + f); }).yaw == 0);   // another lease
    CHECK(turned_by([&](Player& p) { return p.camera.follow(p.q, 7, 6, p.own, true, false, p.now + f); }).yaw == 0);   // another target
    CHECK(turned_by([&](Player& p) { return p.camera.follow(p.q, 7, 5, p.own, false, false, p.now + f); }).yaw == 0);  // a frame of the game's own
    CHECK(turned_by([&](Player& p) { return p.camera.follow(p.q, 7, 5, p.own, true, true, p.now + f); }).yaw == 0);    // put somewhere else
    CHECK(turned_by([&](Player& p) { return p.camera.follow(p.q, 7, 5, view(200, -10), true, false, p.now + f); }).yaw == 0);  // the game cuts to another camera
    CHECK(turned_by([&](Player& p) { return p.camera.follow(p.q, 7, 5, view(60, -10), true, false, p.now + f); }).yaw == 60);  // a flick of the mouse does not
    CHECK(turned_by([&](Player& p) { return p.camera.follow(p.q, 7, 5, view(170, -10), true, false, p.now + 8 * f); }).yaw == 60);  // nor one in a long frame
    CHECK(turned_by([&](Player& p) {
              p.q.profile.rotation_mode = KILN_CAMERA_FOLLOW_HEADING, p.q.turn = {};
              return p.camera.follow(p.q, 7, 5, p.own, true, false, p.now + f);
          }).yaw == 0);
    // and the next one waits and starts like the first
    Player p(ask(60, 20)), q(ask(60, 20));
    p.run(6);
    p.s = p.camera.follow(p.q, 9, 5, p.own, true, false, p.now);
    p.camera.shown(p.s);
    KilnCameraLease lease = 9;
    for (int i = 0; i < 90; ++i) p.now += f, p.s = p.camera.follow(p.q, lease, 5, p.own, true, false, p.now), p.camera.shown(p.s), q.frame(f);
    CHECK(near(p.s.yaw, q.s.yaw, 1e-9) && q.s.yaw > 5);
}

}  // namespace

int main() {
    test_the_same_path_at_any_frame_rate();
    test_soft_at_both_ends();
    test_only_while_the_view_rests();
    test_the_limit_up_and_down();
    test_a_level_horizon();
    test_the_short_way_round();
    test_values_that_change_all_the_time();
    test_back_to_nothing();
    test_no_share_is_as_before();
    test_the_full_share();
    test_a_share_of_the_rate();
    test_a_mouse_that_never_rests();
    test_the_limit_while_looking();
    test_more_than_is_shown();
    test_the_share_changes();
    test_hard_ends();
    std::printf("turn: %d checks\n", checks);
    return 0;
}
