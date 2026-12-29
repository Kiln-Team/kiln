// SPDX-License-Identifier: MIT
// The same callback and plane used by kiln.creatures. This models the game's flat-plane blend, not bone IK.
#include <cassert>
#include <cstdio>
#include <limits>

#include "../foot_lead.h"

using namespace kcr::foot_lead;

namespace {
constexpr int64_t tick = 16666667;
constexpr Point up{0, 1, 0};
bool near(float a, float b) { return std::abs(a - b) < 0.00001f; }
Hit hit(Point p, float height, Point normal = up) { return {p, {p.x, height, p.z}, normal, 1, 1, 0}; }
Frame frame(int i, float z, float lead = 0.1f) {
    return {1000000000 + i * tick, {0, 0.15f, z}, {0, 0, z}, up, 0.08f, 0.7f, 1.f, 0.70710678f, lead, false, true};
}

void edge(float speed, float seconds) {
    int rays = 0;
    Track track;
    float y = 0, before = 0;
    auto surface = [](Point p) { return hit(p, p.z >= 0 ? 0.35f : 0.f); };
    for (int i = -9; i <= 0; ++i) {
        // Half a frame on either side keeps the expected count independent of rounding at z == 0.
        auto f = frame(i, speed * (i + 0.5f) / 60, seconds);
        f.from_body = true;
        const auto here = surface(f.foot);
        const auto answer = sample(track, f, here, [&](Point p) {
            ++rays;
            assert(near(p.z - f.foot.z, speed * seconds) && p.y == f.foot.y);
            return surface(p);
        });
        if (answer.replace) {
            assert(answer.target && near(*answer.target, answer.replace->point.y));
            assert(near(answer.replace->foot.z, f.foot.z) && near(answer.replace->point.z, f.foot.z));
        }
        const float aim = answer.replace.value_or(here).point.y;
        if ((i == -6 && seconds == 0.1f) || (i == -3 && seconds == 0.05f)) assert(aim > 0 && aim < 0.2f);
        if (!i) before = y;
        y += (aim - y) * 0.4f;
    }
    assert(rays == (seconds > 0 ? 9 : 0));
    assert(near(before, seconds == 0.1f ? 0.325535f : seconds == 0.05f ? 0.249200f : 0.f));
    assert(near(y, seconds == 0.1f ? 0.335321f : seconds == 0.05f ? 0.289520f : 0.14f));
    std::printf("%.1f m/s, %.2f s, edge -1 / 0: %.6f / %.6f m\n", speed, seconds, before, y);
}

void choice() {
    Track seed;
    const auto first = frame(0, 0);
    auto stone = [](Point p) { return hit(p, 0.35f); };
    assert(!sample(seed, first, hit(first.foot, 0), stone).replace);
    auto f = frame(1, 0.04f);
    const auto here = hit(f.foot, 0);
    const auto nothing = [](Point) { assert(false); return Hit{}; };
    for (int mode = 0; mode < 10; ++mode) {
        auto trial = f;
        auto track = seed;
        switch (mode) {
        case 0: trial.foot.z = 0; break;  // world plant on a moving body
        case 1: trial.foot.z = 0.0005f; break;
        case 2: trial.foot.y = trial.rest; break;  // sliding foot at rest height
        case 3: trial.enabled = false; break;     // jump, swim, fly
        case 4: trial.seconds = 0; break;
        case 5: trial.seconds = 0.61f; break;
        case 6: trial.ns = first.ns; break;
        case 7: trial.foot.z = 50; break;
        case 8: trial.from_body = true; trial.body.z = 0; break;
        case 9: trial.foot.x = std::numeric_limits<float>::quiet_NaN(); break;
        }
        const auto a = sample(track, trial, here, nothing);
        assert(!a.replace && !a.target);
    }
    for (const auto bad : {hit(f.foot, -0.5f), hit(f.foot, 0), hit(f.foot, 0.86f), hit(f.foot, 0.35f, {1, 0, 0}),
                           hit(f.foot, 0.35f, {1, 1, 0}), Hit{}}) {
        auto track = seed;
        assert(!sample(track, f, here, [bad](Point) { return bad; }).replace);
    }
    auto track = seed;
    assert(!sample(track, f, Hit{}, nothing).replace);
    track = seed;
    auto low = hit(f.foot, -0.9f);
    assert(!sample(track, f, here, [low](Point) { return low; }).replace);
    f.body = {0.03f, 0, 0};
    for (const bool body : {true, false}) {
        track = seed;
        f.from_body = body;
        f.seconds = 0.6f;
        auto a = sample(track, f, here, [&](Point p) {
            assert(near(p.x, body ? 1.08f : 0) && near(p.z, body ? 0.04f : 1.48f));
            return stone(p);
        });
        assert(a.replace && a.target);
        auto skip = track;
        a = sample(skip, frame(2, 0.04f), Hit{}, nothing);
        assert(a.replace && a.replace->point.y == 0 && !a.target);
        assert(!sample(skip, frame(3, 0.04f), Hit{}, nothing).replace);
        a = sample(track, frame(2, 0.08f), here, [](Point) { return std::optional<Hit>{}; });
        assert(!a.replace && !a.target);
    }
}

void descent() {
    Track track;
    for (int i = 0; i < 16; ++i) {
        auto f = frame(i, i * 0.04f);
        const auto here = hit(f.foot, i >= 10 && i < 13 ? 0.35f : 0.f);
        const auto a = sample(track, f, here, [i](Point p) {
            if (i >= 4 && i <= 8) return Hit{.updated = 1};  // a lost forward ray
            return hit(p, i == 9 || i < 4 ? 0.35f : 0.f);
        });
        if (i == 3) assert(a.target && near(*a.target, 0.35f));
        if (i == 4) assert(a.target && *a.target > 0.1f && *a.target < 0.35f);
        if ((i >= 6 && i <= 8) || i >= 10) assert(!a.target && !a.replace);  // no hold over the down edge
    }
}
}  // namespace

int main() {
    for (float speed : {2.4f, 8.f})
        for (float lead : {0.f, 0.05f, 0.1f}) edge(speed, lead);
    choice();
    descent();
}
