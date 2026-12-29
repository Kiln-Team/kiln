// SPDX-License-Identifier: MIT
// Tests for moving-target carry, zero-offset clip identity and mid-fade jump
// clamping in leg_plan.h::finish().
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include "../leg_plan.h"

namespace {
using namespace kcr::legs;

float deg_between(Quat a, Quat b) {
    return 2 * kRadToDeg * std::acos(std::min(1.f, std::abs(dot(normalized(a), normalized(b)))));
}

struct FadeRig {
    Rig rig{};
    Joint mixed[4]{}, post[4]{};
    Plan prev{}, cur{};
    FrameInput frame{};
    Stamp key{1, 2, 0, 42, 4, 5, 0, 1000000000};
    int hz = 60;

    explicit FadeRig(int rate, float blend_in = 0.22f, float blend_out = 0.14f) : hz(rate) {
        rig.count = 4;
        auto& c = rig.config;
        c.leg_count = 1;
        c.per_leg = true;
        c.leg_tuning[0].blend_in_s = blend_in;
        c.leg_tuning[0].blend_out_s = blend_out;
        auto& l = c.legs[0];
        l.joint_count = 3;
        l.ankle_index = 2;
        l.max_reach_m = 2;
        l.hinges[1] = {{-1, 0, 0}, -150, 150, -1};
        for (int k = 0; k < 3; ++k) {
            l.joints[k] = static_cast<int16_t>(k + 1);
            mixed[k + 1].parent = k;
            mixed[k + 1].pos.y = k == 0 ? 2.f : -1.f;
        }
        assert(valid_rig(rig));
    }

    Quat step(float clip_deg, float offset_deg, bool accepted, bool warp = false) {
        ++key.step;
        ++key.counter;
        key.ns += std::llround(1.e9 / hz);
        if (warp) frame.body_pos.z += 5.0;
        mixed[2].rot = turn({-1, 0, 0}, clip_deg);
        std::copy_n(mixed, rig.count, post);
        cur = {};
        if (accepted) {
            cur.key = key;
            cur.output.active = true;
            cur.output.leg_count = 1;
            cur.turns[0] = mixed[1].rot;
            cur.turns[1] = turn({-1, 0, 0}, clip_deg + offset_deg);
            cur.turns[2] = mixed[3].rot;
        }
        const bool wrote = finish(rig, key, frame, prev, cur, mixed, post, accepted);
        const Quat shown = wrote ? cur.turns[1] : post[2].rot;
        assert(unit(shown));
        prev = wrote ? cur : Plan{};
        return shown;
    }
};

// Zero offset on a fast-moving clip (2200 deg/s, near horse gallop peak) stays bit-exact
// through spawn, warp, leaving an off state, release, and frame-by-frame reversal.
void zero_offset_moving_clip() {
    constexpr float rate_deg_s = 2200.f;
    for (int hz : {30, 60, 144, 240}) {
        auto clip_at = [&](int i) { return -75.f + 50.f * std::sin(i * (rate_deg_s / 50.f) * kDegToRad / hz); };

        // Spawn (cold start) -> steady -> warp -> steady -> release -> leave-off -> flicker.
        FadeRig f(hz);
        int i = 0;
        for (int n = 0; n < hz / 2; ++n, ++i) {
            const float c = clip_at(i);
            const Quat q = f.step(c, 0.f, true);
            assert(std::memcmp(&q, &f.post[2].rot, sizeof(Quat)) == 0);
        }
        assert(f.prev.complete[0] && f.prev.blend_weight[0] == 1.f);

        // Warp (continuity break) followed by full fade-in.
        for (int n = 0; n < hz / 2; ++n, ++i) {
            const float c = clip_at(i);
            const Quat q = f.step(c, 0.f, true, n == 0);
            assert(std::memcmp(&q, &f.post[2].rot, sizeof(Quat)) == 0);
        }
        assert(f.prev.complete[0] && f.prev.blend_weight[0] == 1.f);

        // Full release through an off state, then cold re-entry on leaving the off state.
        for (int n = 0; n < hz / 2; ++n, ++i) {
            const float c = clip_at(i);
            const Quat q = f.step(c, 0.f, false);
            assert(std::memcmp(&q, &f.post[2].rot, sizeof(Quat)) == 0);
        }
        assert(!f.prev.committed);
        for (int n = 0; n < hz / 2; ++n, ++i) {
            const float c = clip_at(i);
            const Quat q = f.step(c, 0.f, true);
            assert(std::memcmp(&q, &f.post[2].rot, sizeof(Quat)) == 0);
        }
        assert(f.prev.complete[0] && f.prev.blend_weight[0] == 1.f);

        // Frame-by-frame release/accept flicker on level ground never introduces lag.
        for (int n = 0; n < hz / 2; ++n, ++i) {
            const float c = clip_at(i);
            const Quat q = f.step(c, 0.f, (n % 2) != 0);
            assert(std::memcmp(&q, &f.post[2].rot, sizeof(Quat)) == 0);
        }
    }
}

// Releasing from a real non-zero planner offset on a fast moving clip must not snap
// to the clip on frame 0; the offset fades smoothly while carrying the clip's motion.
void uneven_moving_release() {
    for (int hz : {30, 60, 144, 240}) {
        FadeRig f(hz, 0.22f, 0.14f);
        auto clip_at = [&](int i) { return -60.f + 35.f * std::sin(i * (1800.f / 35.f) * kDegToRad / hz); };
        int i = 0;
        for (int n = 0; n < hz; ++n, ++i) f.step(clip_at(i), 20.f, true);
        assert(f.prev.complete[0]);

        float prev_gap = 20.f;
        for (int n = 0; n < hz; ++n, ++i) {
            const float c = clip_at(i);
            const Quat q = f.step(c, 0.f, false);
            const float gap = deg_between(q, f.post[2].rot);
            if (n == 0) assert(gap > 10.f && gap < 20.f);  // carried, never snapped to 0
            assert(gap <= prev_gap + 0.05f);
            prev_gap = gap;
            if (!f.prev.committed) break;
        }
        assert(!f.prev.committed && prev_gap < 0.01f);
    }
}

// A 60-degree jump of the target in mid-fade stays capped at max_deg + min(60, 2400*dt),
// keeping peak speed bounded at 180/duration + 2400 deg/s across 60, 144 and 240 Hz.
void mid_fade_jump_capped() {
    constexpr float duration = 0.22f;
    for (int hz : {30, 60, 144, 240}) {
        for (float off0 : {25.f, 0.f}) {
            FadeRig f(hz, duration, 0.14f);
            const int jump_at = std::max(2, hz / 15);
            const float dt = std::min(1.f / hz, duration / 2);
            const float max_deg = 180.f * dt / duration;
            const float expected_cap = max_deg + std::min(60.f, 2400.f * dt);

            Quat before{};
            float target = off0;
            bool jumped = false;
            for (int n = 0; n < hz * 2; ++n) {
                if (n == jump_at) {
                    target += 60.f;
                    jumped = true;
                }
                const Quat q = f.step(0.f, target, true);
                if (n == jump_at) {
                    const float moved = deg_between(before, q);
                    assert(moved <= expected_cap + 0.05f);
                    if (hz >= 60) assert(moved < 59.f);  // must catch the 60-deg jump
                    if (hz >= 60) assert(moved * hz <= (180.f / duration + 2400.f) + 5.f);
                }
                before = q;
                if (jumped && f.prev.complete[0]) break;
            }
            assert(f.prev.complete[0] && deg_between(before, turn({-1, 0, 0}, target)) < 0.01f);
        }
    }
}
}  // namespace

int main() {
    zero_offset_moving_clip();
    uneven_moving_release();
    mid_fade_jump_capped();
    return 0;
}
