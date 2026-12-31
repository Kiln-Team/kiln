// SPDX-License-Identifier: MIT
// KilnCameraTurn's maths without a game or a renderer (turn.h): the way there at any frame rate, the player's own view that
// goes first, the limit up and down, the short way round, and asked values that change all the time. render_test.cpp has it
// inside the render transaction.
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

    explicit Player(const KilnCameraTurn& t = {}) {
        q.parts = KILN_CAMERA_PROFILE, q.turn = t;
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
        if (dt > 0 && s.runs) sharpest = std::fmax(sharpest, std::hypot(s.yaw_speed - before.yaw_speed, s.pitch_speed - before.pitch_speed) / dt);
        // never further in a frame than the rate allows (a turn that gives way to the player aside)
        if (dt > 0 && s.runs) CHECK(std::hypot(s.yaw - s.was_yaw, s.pitch - s.was_pitch) <= s.rate * dt + 1e-9);
    }
    void run(double seconds, int kind = 1, const std::function<void()>& each = {}) {
        const int64_t until = now + static_cast<int64_t>(seconds * 1e9);
        for (int i = 0; now < until; ++i) {
            if (each) each();
            frame(std::min(frame_ns(kind, i), until - now));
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
    test_hard_ends();
    std::printf("turn: %d checks\n", checks);
    return 0;
}
