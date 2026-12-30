// SPDX-License-Identifier: MIT
#include <cassert>
#include <limits>
#include <thread>
#include "../leg_plan.h"
#include "../leg_reference.h"

namespace {
using namespace kcr::legs;
constexpr float nan_value = std::numeric_limits<float>::quiet_NaN();
struct Course {
    Rig rig{};
    Joint mixed[max_joints]{}, scratch[max_joints]{}, post[max_joints]{};
    Plan prev{}, trial{};
    FrameInput frame{};
    Stamp key{1, 2, 1, 42, 4, 5, 1, 1000000000};
    GroundStatus status = GroundStatus::Hit;
    int casts = 0;

    explicit Course(int count = 1) {
        rig.count = 1 + 3*count;
        auto& c = rig.config;
        c.leg_count = count;
        c.per_leg = true;
        for (int i = 0; i < count; ++i) {
            auto& l = c.legs[i];
            l.joint_count = 3;
            l.ankle_index = 2;
            l.max_reach_m = 2;
            l.hinges[1] = {{-1, 0, 0}, -120, 0, -1};
            for (int j = 0; j < 3; ++j) {
                const int index = 1 + 3*i + j;
                l.joints[j] = static_cast<int16_t>(index);
                mixed[index].parent = j == 0 ? 0 : index-1;
                mixed[index].pos.y = j == 0 ? 2.f : -1.f;
            }
        }
        assert(valid_rig(rig));
    }
    static GroundSample query(void* ctx, double, double, double, float) {
        auto& c = *static_cast<Course*>(ctx);
        ++c.casts;
        return {c.status, 0.2f, {0, 1, 0}};
    }
    template<class Solve>
    bool run(Solve solver) {
        casts = 0;
        return propose(rig, key, frame, mixed, scratch, prev, trial, &query, this, solver);
    }
    bool run() { return run(&kiln::leg_walk::step); }
    bool commit(bool ok) {
        std::copy_n(mixed, rig.count, post);
        // Exercise every joint, including a deliberately out-of-range game knee.
        for (int i = 0; i < rig.config.leg_count; ++i) {
            const auto& leg = rig.config.legs[i];
            post[leg.joints[0]].rot = turn({0, 1, 0}, -65);
            post[leg.joints[1]].rot = turn({-1, 0, 0}, 40);
            post[leg.joints[2]].rot = turn({0, 0, 1}, 175);
        }
        const bool wrote = finish(rig, key, frame, prev, trial, mixed, post, ok);
        for (int i = 0; i < rig.config.leg_count; ++i) {
            const float weight = wrote ? trial.blend_weight[i] : 0;
            assert(weight >= 0 && weight <= 1);
            if (prev.committed) assert(ok ? weight >= prev.blend_weight[i] : weight <= prev.blend_weight[i]);
            if (prev.committed && prev.output.active == ok && prev.complete[i]) continue;
            const auto& t = rig.config.for_leg(i);
            const auto& leg = rig.config.legs[i];
            const float duration = ok ? t.blend_in_s : t.blend_out_s;
            for (int k = 0; k < leg.joint_count; ++k) {
                const int j = leg.joints[k], at = rig.slot[j]-1;
                const auto before = prev.committed ? prev.turns[at] : post[j].rot;
                const auto after = wrote ? trial.turns[at] : post[j].rot;
                const auto degrees = [](Quat a, Quat b) { return 2*kRadToDeg*std::acos(std::min(1.f, std::abs(dot(a, b)))); };
                // The fade's own share, plus what its target moved by itself since the last frame (up to 2400 degrees a second).
                const bool same = prev.output.active == ok;
                const float moved = !prev.committed ? 0.f
                    : same ? degrees(prev.targets[at], ok ? trial.targets[at] : post[j].rot) : degrees(prev.posts[at], post[j].rot);
                assert(unit(after) && degrees(before, after) <= 180.f/60/duration + std::min(moved, 40.f) + 0.05f);
            }
        }
        if (wrote) prev = trial;
        else prev = {};
        ++key.counter;
        ++key.step;
        key.ns += 16666667;
        return wrote;
    }
};

void checks() {
    Course c(8);
    assert(c.run() && c.casts == 8 && c.trial.output.leg_count == 8);
    for (int fault = 0; fault < 11; ++fault) {
        assert(!c.run([&](const RigConfig& r, CreatureState& s, const FrameInput& f, Joint* j, int n, GroundQueryFn q, void* ctx) {
            auto o = step(r, s, f, j, n, q, ctx);
            switch (fault) {
            case 0: j[n-1].rot.y = nan_value; break;
            case 1: j[0].rot.x = 0.01f; break;
            case 2: j[2].rot = turn({-1, 0, 0}, 30); break;
            case 3: j[3].pos.x = 1; break;
            case 4: ++o.leg_count; break;
            case 5: o.legs[7].land_world.x = nan_value; break;
            case 6: j[4].rot.w = 2; break;
            case 7: q(ctx, 0, 1, 0, 2); break;
            case 8: o.legs[5].land_normal = {}; break;
            case 9: s.legs[2].prev_foot_delta.x = nan_value; break;
            case 10: o.legs[1].swing_phase = 1.1f; break;
            }
            return o;
        }));
        assert(c.casts == 8);
    }
    // One foot without ground: the frame counts, whatever its landing says. Its turns still have to be legal.
    for (const bool bent : {false, true})
        assert(c.run([&](const RigConfig& r, CreatureState& s, const FrameInput& f, Joint* j, int n, GroundQueryFn q, void* ctx) {
            auto o = step(r, s, f, j, n, q, ctx);
            o.legs[5].land_valid = false;
            o.legs[5].land_normal = {};
            o.legs[5].land_world.y = nan_value;
            if (bent) j[17].rot = turn({-1, 0, 0}, 30);
            return o;
        }) == !bent);
    c.mixed[4].parent = 2;
    assert(!c.run() && !c.casts);
    c.mixed[4].parent = 0;
    c.frame.body_scale = {1, 2, 1};
    assert(!c.run() && !c.casts);
    c.frame.body_scale = {1, 1, 1};
    c.rig.config.legs[1].joints[0] = 1;
    assert(!valid_rig(c.rig));
    c.rig.config.legs[1].joints[0] = 4;
    c.rig.config.legs[0].hinges[1].axis.x = nan_value;
    assert(!valid_rig(c.rig));
    c.rig.config.legs[0].hinges[1].axis = {-1, 0, 0};
    c.rig.config.legs[0].max_foot_pitch_deg = -1;
    assert(!valid_rig(c.rig));
    c.rig.config.legs[0].max_foot_pitch_deg = 24;
    c.rig.config.legs[0].stance_distal_fold_scale = 1.5f;
    assert(!valid_rig(c.rig));
    c.rig.config.legs[0].stance_distal_fold_scale = 0.85f;
    assert(valid_rig(c.rig));
    CreatureState bad_yaw{};
    bad_yaw.prev_yaw = 1e9f;
    assert(!valid_history(bad_yaw, 1));
}
// The hinge axis turns with the joint above. A leg turned outward keeps its bends.
void carried_axis() {
    const Quat outward = turn({0, 1, 0}, 90), standing = turn({0, 0, 1}, 35);
    for (const Quat at_rest : {Quat{}, standing}) {
        Course c;
        auto& leg = c.rig.config.legs[0];
        // The author gives the axis in the rest pose's rig space.
        leg.hinges[1] = {rotate(at_rest, {-1, 0, 0}), -120, -30, -1};
        leg.max_hip_swing_deg = 60;
        for (int j = 1; j < 4; ++j) c.rig.rest[j] = at_rest;
        c.mixed[1].rot = normalized(product(outward, at_rest));
        c.mixed[2].rot = turn({-1, 0, 0}, -60);
        const auto mixed_base = model(c.mixed, 1).q;
        assert(legal(leg, c.rig.rest, c.mixed, mixed_base));
        float fixed;
        Transform pose[kMaxChainJoints];
        chain_pose(leg, c.mixed, pose);
        // About the unmoved rig axis the same upright leg would measure outside its range.
        const bool visible = bend(sub(pose[1].p, pose[0].p), sub(pose[2].p, pose[1].p), leg.hinges[1].axis, fixed);
        if (at_rest.z == 0) assert(!visible || fixed < -120 || fixed > -30);
        for (float bad : {-20.f, 30.f, -121.f}) {
            c.mixed[2].rot = turn({-1, 0, 0}, bad);
            assert(!legal(leg, c.rig.rest, c.mixed, mixed_base));
        }
        c.mixed[2].rot = turn({-1, 0, 0}, -60);
        assert(c.run());
        float solved;
        assert(hinge_bend(leg, c.scratch, pose, 1, {-1, 0, 0}, solved) && solved >= -120.01f && solved <= -29.99f);
        // A clip beyond its own limit comes back to the edge, about the same carried axis.
        c.mixed[2].rot = turn({-1, 0, 0}, -10);
        assert(c.run());
        assert(hinge_bend(leg, c.scratch, pose, 1, {-1, 0, 0}, solved) && solved >= -120.01f && solved <= -29.99f);
    }
}
// Real clips: compression leaves every joint's scale a little uneven. Such a frame must pass, and a knee
// that the planner put exactly on its limit, in the scaled pose, must pass the check afterwards.
void uneven_scales() {
    for (const float size : {1.f, 1.2f, 0.1f, 1.5f}) {
        Course c;
        auto& leg = c.rig.config.legs[0];
        leg.max_reach_m = 4;
        c.rig.config.leg_tuning[0].ray_max_down_m = 20;
        c.mixed[1].pos.y = 2 * size;
        for (int j = 0; j < c.rig.count; ++j) {
            const Vec3 noise[]{{1.0002263f, 0.9997488f, 0.9999764f}, {0.999f, 1.001f, 1}, {1.001f, 1, 0.999f}};
            c.mixed[j].scale = mul(noise[j % 3], j == 1 ? size : 1.f);
        }
        for (float bend_deg : {-60.f, -119.9999f, -150.f}) {
            c.mixed[2].rot = turn({-1, 0, 0}, bend_deg);
            c.mixed[3].pos = {0, -0.8f, 0.6f};
            assert(c.run([&](const RigConfig& r, CreatureState& s, const FrameInput& f, Joint* j, int n, GroundQueryFn q, void* ctx) {
                auto o = step(r, s, f, j, n, q, ctx);
                Transform pose[kMaxChainJoints];
                chain_pose(leg, j, pose);
                float now;
                assert(hinge_bend(leg, j, pose, 1, {-1, 0, 0}, now));
                j[2].rot = normalized(product(turn({-1, 0, 0}, -120 - now), j[2].rot));
                assert(hinge_bend(leg, j, pose, 1, {-1, 0, 0}, now) && std::abs(now + 120) < 0.001f);
                return o;
            }));
            assert(c.commit(true));
            // The final pose has noise of its own. The planned knee stands on its limit and is still taken.
            std::copy_n(c.mixed, c.rig.count, c.post);
            c.post[2].scale = {size > 1 ? 1.001f : 0.999f, 1, 1};
            c.post[3].pos.z *= 1.001f;
            assert(c.run() && finish(c.rig, c.key, c.frame, c.prev, c.trial, c.mixed, c.post, true) && c.trial.output.active);
        }
        c.mixed[2].scale.y *= 1.01f;
        assert(!c.run() && !c.casts);
    }
}
// A turn, rest orientation or hinge axis whose length is only just accepted is measured like the unit value it stands for.
void loose_turns() {
    Course c;
    auto& leg = c.rig.config.legs[0];
    leg.hinges[1] = {{1, 0, 0}, 0, 90, 1};
    const auto q = turn({1, 0, 0}, 90.35f);
    const float len = std::sqrt(0.9981f);
    c.mixed[2].rot = {q.x * len, q.y * len, q.z * len, q.w * len};
    assert(unit(c.mixed[2].rot));
    Transform pose[kMaxChainJoints];
    chain_pose(leg, c.mixed, pose);
    float bend_deg;
    assert(hinge_bend(leg, c.mixed, pose, 1, {1, 0, 0}, bend_deg) && std::abs(bend_deg - 90.35f) < 0.001f);
    assert(!legal(leg, c.rig.rest, c.mixed, pose[0].q));

    // Loose rest quaternion and loose skew axis must also measure accurately.
    leg.max_reach_m = 3;
    const auto rest = turn({0, 1, 0}, 90);
    c.rig.rest[1] = {rest.x * len, rest.y * len, rest.z * len, rest.w * len};
    const Vec3 ax = rotate(rest, {1, 0, 0});
    leg.hinges[1].axis = mul(ax, len);
    assert(unit(c.rig.rest[1]) && unit(leg.hinges[1].axis));
    c.mixed[2].rot = turn({1, 0, 0}, 90.35f);
    c.mixed[2].pos = {0.8f, -1.f, 0};
    c.mixed[3].pos = {0.8f, -1.f, 0};
    chain_pose(leg, c.mixed, pose);
    assert(hinge_bend(leg, c.mixed, pose, 1, carried(c.rig.rest[1], leg.hinges[1].axis), bend_deg) &&
           std::abs(bend_deg - 90.35f) < 0.01f);
    assert(!legal(leg, c.rig.rest, c.mixed, pose[0].q));

    // Zero/corrupt quaternions must never divide by zero or slip past a 180-degree hip limit.
    assert(!unit(normalized({0, 0, 0, 0})));
    assert(!unit(normalized({1e30f, 1e30f, 1e30f, 1e30f})));
    c.rig.rest[1] = {};
    leg.hinges[1] = {{-1, 0, 0}, -180, 0, -1};
    leg.max_hip_swing_deg = 180;
    c.mixed[2].pos = {0, -1, 0};
    c.mixed[3].pos = {0, -0.5f, 0};
    c.mixed[2].rot = turn({-1, 0, 0}, -90);
    assert(!legal(leg, c.rig.rest, c.mixed, {0, 0, 0, 0}));
    // -180 deg with tiny positive cross noise (atan2 -> +180) must still satisfy [-180, 0].
    c.mixed[2].rot = turn({-1, 0, 0}, 179.9999f);
    assert(legal(leg, c.rig.rest, c.mixed, model(c.mixed, 1).q));
    c.mixed[2].rot = turn({-1, 0, 0}, 179.f);
    assert(!legal(leg, c.rig.rest, c.mixed, model(c.mixed, 1).q));
}

// Pass-1 spine/pelvis turns, accumulated 6-joint clip compression, YZ skew, and small-scale uniformity.
void spine_and_rooms() {
    Course c;
    assert(c.run());
    std::copy_n(c.mixed, c.rig.count, c.post);
    // Pass-1 node rotates the root/pelvis by 50 deg (> max_hip_swing_deg = 40): legal hip delta must still pass.
    c.post[0].rot = turn({1, 0, 0}, 50);
    assert(finish(c.rig, c.key, c.frame, c.prev, c.trial, c.mixed, c.post, true) && c.trial.output.active);

    // Opposite +/-0.001 YZ scale skew across links on a 45-degree bone (~0.115 deg shift) stays within angle slack.
    c.mixed[2].pos = {0, -0.7f, -0.7f};
    c.mixed[3].pos = {0, -0.7f, 0.7f};
    c.mixed[2].rot = turn({-1, 0, 0}, -90);
    assert(c.run([](const RigConfig& r, CreatureState&, const FrameInput& fr, Joint*, int, GroundQueryFn, void*) {
        StepOutput o{};
        o.active = true;
        o.leg_count = r.leg_count;
        o.legs[0] = {{fr.body_pos.x, fr.body_pos.y, fr.body_pos.z}, {0, 1, 0}, 0, 0, true, true};
        return o;
    }));
    std::copy_n(c.mixed, c.rig.count, c.post);
    c.post[1].scale = {1, 1.001f, 0.999f};
    c.post[2].scale = {1, 1.001f, 0.999f};
    assert(finish(c.rig, c.key, c.frame, c.prev, c.trial, c.mixed, c.post, true) && c.trial.output.active);

    // 6 joints from root to ankle each at +0.001 scale (+0.6 % total reach) on a straight leg at max_reach_m.
    Rig six{};
    six.count = 7;
    six.config.leg_count = 1;
    six.config.per_leg = true;
    auto& sl = six.config.legs[0];
    sl.joint_count = 5;
    sl.ankle_index = 4;
    sl.min_reach_m = 0;
    sl.max_reach_m = 4;
    for (int k = 0; k < 5; ++k) sl.joints[k] = static_cast<int16_t>(2 + k);
    for (int k = 1; k < 4; ++k) sl.hinges[k] = {{-1, 0, 0}, -120, 0, -1};
    assert(valid_rig(six));
    Joint j[max_joints]{};
    for (int idx = 0; idx < 7; ++idx) {
        j[idx].parent = idx - 1;
        j[idx].pos = {0, idx <= 2 ? 1.f : -1.f, 0};
        j[idx].scale = {1.001f, 1.001f, 1.001f};
    }
    assert(legal(sl, six.rest, j, model(j, 2).q));

    // Small-scale uniformity rejects 2x squash while accepting 0.1 % clip noise.
    assert(!uniform({0.01f, 0.0051f, 0.01f}));
    assert(uniform({0.01f, 0.01001f, 0.00999f}));
    assert(uniform({0.1f, 0.101f, 0.099f}));  // the noise of a unit bone on a small one
    assert(!uniform({1.f, nan_value, 1.f}));
}

// Rejected step resets planner state, failed propose clears key, moving level-ground fade has no freeze,
// reversals start from visible pose, and 30..240 fps + one long frame stay within jump bounds.
void rejected_state_and_fades() {
    // 1. After rejected steps, CreatureState resets so recovery has no multi-frame velocity spike and cannot
    //    extend a pre-rejection landing past 0.25 s across rejections.
    {
        Course c;
        for (int i = 0; i < 6; ++i) {
            c.frame.body_pos.z += 0.2;
            assert(c.run() && c.commit(true));
        }
        // Failed propose must leave trial.key mismatched so a stale finish(..., true) cannot accept it.
        const Stamp bad_key = c.key;
        assert(!c.run([](const RigConfig&, CreatureState&, const FrameInput&, Joint*, int, GroundQueryFn, void*) {
            return StepOutput{};
        }));
        assert(c.trial.key != bad_key);
        // Reject 5 frames while moving forward 1.0 m total.
        for (int i = 0; i < 5; ++i) {
            c.frame.body_pos.z += 0.2;
            assert(c.commit(false));
        }
        // Unknown right after rejection must stay inactive instead of reusing the pre-rejection landing.
        c.status = GroundStatus::Unknown;
        assert(!c.run());
        // Recovery on Hit starts with fresh CreatureState (not 6x velocity spike) and without previous turns: the
        // planner answers at full strength at once, and only the host's fade brings the visible turns there.
        c.status = GroundStatus::Hit;
        bool no_prev = false, fresh_state = false;
        assert(c.run([&](const RigConfig& r, CreatureState& s, const FrameInput& f, Joint* j, int n, GroundQueryFn q, void* ctx) {
            no_prev = !f.has_previous && dot(j[2].previous, j[2].rot) > 0.999f;
            fresh_state = !s.initialized;
            return step(r, s, f, j, n, q, ctx);
        }));
        assert(no_prev && fresh_state);
    }

    // 2. Moving clip on level ground (game == planner) during blend_in_s = 0.22 s does not freeze/lag.
    {
        Course c;
        c.mixed[2].rot = turn({-1, 0, 0}, -30);
        double max_lag = 0;
        for (int f = 0; f < 16; ++f) {
            const float ang = -30.f - 5.f * f;
            c.mixed[2].rot = turn({-1, 0, 0}, ang);
            std::copy_n(c.mixed, c.rig.count, c.post);
            // Planner agrees with clip (level ground).
            assert(c.run([](const RigConfig& r, CreatureState&, const FrameInput& fr, Joint*, int, GroundQueryFn, void*) {
                StepOutput o{};
                o.active = true;
                o.leg_count = r.leg_count;
                o.legs[0] = {{fr.body_pos.x, fr.body_pos.y, fr.body_pos.z}, {0, 1, 0}, 0, 0, true, true};
                return o;
            }));
            assert(finish(c.rig, c.key, c.frame, c.prev, c.trial, c.mixed, c.post, true));
            const Quat diff = product(c.trial.turns[1], inverse(c.mixed[2].rot));
            const float lag = 2 * kRadToDeg * std::atan2(length({diff.x, diff.y, diff.z}), std::abs(diff.w));
            max_lag = std::max(max_lag, static_cast<double>(lag));
            c.prev = c.trial;
            ++c.key.counter;
            ++c.key.step;
            c.key.ns += 16666667;
        }
        assert(max_lag < 0.01 && c.prev.complete[0] && c.prev.blend_weight[0] == 1.f);
    }

    // 3. Reversal in the middle + frame times 30..240 fps + one 200 ms long frame (capped to 0.1 s and dur/2).
    for (const int64_t dt_ns : {int64_t{33333333}, int64_t{16666667}, int64_t{8333333}, int64_t{4166667}}) {
        Course c;
        c.rig.config.leg_tuning[0].blend_in_s = 0.08f;
        c.rig.config.leg_tuning[0].blend_out_s = 0.06f;
        auto step_frame = [&](bool ok, int64_t step_ns) {
            if (ok) assert(c.run());
            std::copy_n(c.mixed, c.rig.count, c.post);
            c.post[1].rot = turn({0, 1, 0}, -65);
            c.post[2].rot = turn({-1, 0, 0}, 40);
            c.post[3].rot = turn({0, 0, 1}, 175);
            const bool prev_committed = c.prev.committed;
            const bool prev_done = prev_committed && c.prev.output.active == ok && c.prev.complete[0];
            const float dt_eff = prev_committed ? std::min(0.1f, static_cast<float>(c.key.ns - c.prev.key.ns) * 1.e-9f) : 1.f / 60;
            const bool wrote = finish(c.rig, c.key, c.frame, c.prev, c.trial, c.mixed, c.post, ok);
            if (!prev_done) {
                const float dur = ok ? c.rig.config.leg_tuning[0].blend_in_s : c.rig.config.leg_tuning[0].blend_out_s;
                const float lim = 180.f * std::min(dt_eff, dur / 2) / dur + 0.2f;
                for (int k = 0; k < 3; ++k) {
                    const Quat before = prev_committed ? c.prev.turns[k] : c.post[1 + k].rot;
                    const Quat after = wrote ? c.trial.turns[k] : c.post[1 + k].rot;
                    const Quat diff = product(after, inverse(before));
                    const float deg = 2 * kRadToDeg * std::atan2(length({diff.x, diff.y, diff.z}), std::abs(diff.w));
                    assert(unit(after) && deg <= lim);
                }
            }
            if (prev_committed)
                assert(ok ? c.trial.blend_weight[0] >= c.prev.blend_weight[0]
                          : (wrote ? c.trial.blend_weight[0] : 0.f) <= c.prev.blend_weight[0]);
            c.prev = wrote ? c.trial : Plan{};
            ++c.key.counter;
            ++c.key.step;
            c.key.ns += step_ns;
        };
        // Fade in part way, reverse to release, reverse back to fade in, then one 200 ms long frame.
        step_frame(true, dt_ns);
        step_frame(true, dt_ns);
        assert(c.prev.blend_weight[0] > 0 && c.prev.blend_weight[0] < 1);
        step_frame(false, dt_ns);
        step_frame(true, 200000000);  // one long frame (200 ms <= 250 ms)
        for (int i = 0; i < 40 && !c.prev.complete[0]; ++i) step_frame(true, dt_ns);
        assert(c.prev.complete[0] && c.prev.blend_weight[0] == 1.f);
    }
}
// Reference walker cases: straight rest legs, outward legs, 4-joint distal clamping, level-ground bit identity,
// non-unit scale, wide hip-swing rate limiting, 240 fps lookahead & 0.25 s timeout, and direct NaN/div-zero safety.
void reference_cases() {
    // 1. Straight rest leg with zero fold_weight and with slight clip hyperextension must bend into [-110, 0].
    {
        Course c;
        auto& leg = c.rig.config.legs[0];
        leg.hinges[1] = {{-1, 0, 0}, -110, 0, 0};
        leg.max_reach_m = 1.95f;
        assert(c.run());
        Transform pose[kMaxChainJoints];
        chain_pose(leg, c.scratch, pose);
        float deg;
        assert(hinge_bend(leg, c.scratch, pose, 1, {-1, 0, 0}, deg) && deg < -20.f && deg >= -110.1f);
        // Clip slightly past 0 (+1 deg): must still bend into [-110, 0], not clamp stiff at 0.
        c.mixed[2].rot = turn({-1, 0, 0}, 1.f);
        assert(c.run());
        chain_pose(leg, c.scratch, pose);
        assert(hinge_bend(leg, c.scratch, pose, 1, {-1, 0, 0}, deg) && deg < -20.f && deg >= -110.1f);
    }

    // 2. Outward-pointing leg (+X with (0,0,-1) hinge axis, rotated rest and hip yaw).
    {
        Course c;
        auto& leg = c.rig.config.legs[0];
        const Quat standing = turn({0, 1, 0}, 35);
        for (int j = 1; j < 4; ++j) c.rig.rest[j] = standing;
        leg.hinges[1] = {rotate(standing, {0, 0, -1}), 30, 150, 1};
        leg.min_reach_m = 0.5f;
        leg.max_reach_m = 2.2f;
        leg.max_hip_swing_deg = 60;
        c.mixed[1].pos = {0.5f, 0.5f, 0};
        c.mixed[1].rot = normalized(product(turn({0, 1, 0}, 40), standing));
        c.mixed[2].pos = {1.0f, 0.5f, 0};
        c.mixed[3].pos = {0.5f, -1.0f, 0};
        for (int i = 0; i < 20; ++i) assert(c.run() && c.commit(true));
        Transform pose[kMaxChainJoints];
        chain_pose(leg, c.scratch, pose);
        float deg;
        assert(hinge_bend(leg, c.scratch, pose, 1, carried(c.rig.rest[1], leg.hinges[1].axis), deg) &&
               deg > 90.5f && deg <= 150.1f);
        assert(pose[2].p.y > 0.1f);
    }

    // 3. 4-joint leg (ankle = 3): out-of-range distal hinge k=2 clamped BEFORE triangle solve and across +/-180 seam.
    {
        Rig rig{};
        rig.count = 5;
        rig.config.leg_count = 1;
        rig.config.per_leg = true;
        auto& l = rig.config.legs[0];
        l.joint_count = 4;
        l.ankle_index = 3;
        l.max_reach_m = 1.95f;
        for (int k = 0; k < 4; ++k) l.joints[k] = static_cast<int16_t>(1 + k);
        l.hinges[1] = {{-1, 0, 0}, -120, 0, -1};
        l.hinges[2] = {{-1, 0, 0}, -160, -20, -1};
        assert(valid_rig(rig));
        Joint mixed[max_joints]{}, scratch[max_joints]{};
        mixed[1].parent = 0; mixed[1].pos = {0, 2.f, 0};
        mixed[2].parent = 1; mixed[2].pos = {0, -0.8f, 0};
        mixed[3].parent = 2; mixed[3].pos = {0, -0.6f, 0};
        mixed[4].parent = 3; mixed[4].pos = {0, -0.6f, 0};
        // Distal hinge k=2 out of range on the positive side (+20 deg).
        mixed[3].rot = turn({-1, 0, 0}, 20);
        Plan prev{}, trial{};
        Stamp key{1, 2, 1, 42, 4, 5, 1, 1000000000};
        FrameInput frame{};
        auto hit = [](void*, double, double, double, float) -> GroundSample { return {GroundStatus::Hit, 0.25f, {0, 1, 0}}; };
        assert(propose(rig, key, frame, mixed, scratch, prev, trial, hit, nullptr, &kiln::leg_walk::step));
        Transform pose[kMaxChainJoints];
        chain_pose(l, scratch, pose);
        float d1, d2;
        assert(hinge_bend(l, scratch, pose, 1, {-1, 0, 0}, d1) && d1 >= -120.1f && d1 <= 0.1f);
        assert(hinge_bend(l, scratch, pose, 2, {-1, 0, 0}, d2) && std::abs(d2 + 20.f) < 0.01f);
        // Hyperflexed distal hinge (+175 deg = -185 deg) must clamp 25 deg to -160, not pop 165 deg to -20.
        mixed[3].rot = turn({-1, 0, 0}, 175);
        assert(propose(rig, key, frame, mixed, scratch, prev, trial, hit, nullptr, &kiln::leg_walk::step));
        chain_pose(l, scratch, pose);
        assert(hinge_bend(l, scratch, pose, 2, {-1, 0, 0}, d2) && std::abs(d2 + 160.f) < 0.01f);
    }

    // 4. Level ground stays bit-exact as the clip has it (straight 0.6+0.7 leg, bent leg, scaled & yawed, and after dune).
    {
        Course c;
        c.mixed[1].pos = {0, 1.3f, 0};
        c.mixed[2].pos = {0, -0.6f, 0};
        c.mixed[3].pos = {0, -0.7f, 0};
        c.frame.body_rot = turn({0, 1, 0}, 37);
        c.frame.body_scale = {1.5f, 1.5f, 1.5f};
        float ground_y = 0.f;
        auto qfn = [](void* ctx, double, double, double, float) -> GroundSample {
            return {GroundStatus::Hit, *static_cast<float*>(ctx), {0, 1, 0}};
        };
        assert(propose(c.rig, c.key, c.frame, c.mixed, c.scratch, c.prev, c.trial, qfn, &ground_y, &kiln::leg_walk::step));
        for (int j = 1; j <= 3; ++j) assert(!std::memcmp(&c.scratch[j].rot, &c.mixed[j].rot, sizeof(Quat)));
        c.mixed[2].rot = turn({-1, 0, 0}, -45);
        assert(propose(c.rig, c.key, c.frame, c.mixed, c.scratch, c.prev, c.trial, qfn, &ground_y, &kiln::leg_walk::step));
        for (int j = 1; j <= 3; ++j) assert(!std::memcmp(&c.scratch[j].rot, &c.mixed[j].rot, sizeof(Quat)));
        // Step onto a dune, then return to level ground: must settle back to exact clip with zero drift.
        for (int i = 0; i < 120; ++i) {
            ground_y = i < 12 ? 0.25f : 0.f;
            assert(propose(c.rig, c.key, c.frame, c.mixed, c.scratch, c.prev, c.trial, qfn, &ground_y, &kiln::leg_walk::step));
            assert(c.commit(true));
        }
        assert(c.prev.state.legs[0].smooth_y_err == 0.f);
        for (int j = 1; j <= 3; ++j) assert(!std::memcmp(&c.scratch[j].rot, &c.mixed[j].rot, sizeof(Quat)));
    }

    // 5. Scale other than 1 (0.4 and 2.5): foot shifts by dy / body_scale.y in rig space to meet world height.
    for (const float scale : {0.4f, 2.5f}) {
        Course c;
        c.frame.body_scale = {scale, scale, scale};
        c.rig.config.leg_tuning[0].ray_max_down_m = 15;
        for (int i = 0; i < 40; ++i) assert(c.run() && c.commit(true));
        Transform pose[kMaxChainJoints];
        chain_pose(c.rig.config.legs[0], c.scratch, pose);
        const float world_y = pose[2].p.y * scale;
        assert(std::abs(world_y - 0.2f) < 0.02f);
    }

    // 6. Wide hip swing (> 90 deg) hemisphere rate limit, want passing through hip, and equal-link min_reach == 0.
    {
        Course c;
        auto& leg = c.rig.config.legs[0];
        leg.max_hip_swing_deg = 120;
        leg.hinges[1] = {{-1, 0, 0}, -180, 0, -1};
        c.rig.config.leg_tuning[0].max_aim_deg_per_s = 1800;  // 30 deg per 60 Hz frame
        c.mixed[2].rot = turn({-1, 0, 0}, -60);
        LegState ls{};
        ls.prev_aim_delta = turn({1, 0, 0}, 120);
        c.frame.body_rot = turn({1, 0, 0}, -45);  // tilts world +Y so want aims at -120 around +X
        for (int i = 0; i < 12; ++i) {
            std::copy_n(c.mixed, c.rig.count, c.scratch);
            Transform pose[kMaxChainJoints];
            chain_pose(leg, c.scratch, pose);
            assert(kiln::leg_walk::reference::aim(leg, c.rig.config.leg_tuning[0], c.frame, c.scratch, pose, 5.f, ls));
            assert(legal(leg, c.rig.rest, c.scratch, model(c.mixed, 1).q));
        }
        assert(ls.prev_aim_delta.x < 0);  // actually moved across 0 toward negative X, never stuck at +120
        // want == (0,0,0) through the hip and near-zero reach with min_reach_m == 0 both stay legal.
        c.frame.body_rot = {};
        c.mixed[2].rot = {};
        for (const float dy : {2.f, 1.99999f}) {
            std::copy_n(c.mixed, c.rig.count, c.scratch);
            LegState fresh{};
            Transform pose[kMaxChainJoints];
            chain_pose(leg, c.scratch, pose);
            assert(kiln::leg_walk::reference::aim(leg, c.rig.config.leg_tuning[0], c.frame, c.scratch, pose, dy, fresh));
            assert(legal(leg, c.rig.rest, c.scratch, model(c.mixed, 1).q));
        }
    }

    // 7. 240 fps packet-step lookahead stays inside the 100 m ray box, and 0.25 s Unknown holds at 30..240 fps.
    {
        Course c;
        c.rig.config.leg_tuning[0].plan_ahead_s = 1.f;
        c.mixed[3].pos.y = -0.8f;  // lifted into swing
        assert(c.run() && c.commit(true));
        c.key.ns = c.prev.key.ns + 4166667;  // 240 fps
        c.frame.body_pos.z += 0.44;          // legal under continuous(), 105.6 m/s raw velocity
        assert(c.run() && c.casts == 1);
    }
    const struct { int64_t dt_ns; int expected_active; } rates[] = {
        {33333333, 7}, {16666667, 15}, {8333333, 30}, {4166667, 60},
    };
    for (const auto& r : rates) {
        Course c;
        assert(c.run());
        std::copy_n(c.mixed, c.rig.count, c.post);
        assert(finish(c.rig, c.key, c.frame, c.prev, c.trial, c.mixed, c.post, true));
        c.prev = c.trial;
        c.status = GroundStatus::Unknown;
        for (int i = 0; i < r.expected_active + 2; ++i) {
            ++c.key.counter;
            ++c.key.step;
            c.key.ns += r.dt_ns;
            const bool active = c.run();
            assert(active == (i < r.expected_active));
            std::copy_n(c.mixed, c.rig.count, c.post);
            const bool wrote = finish(c.rig, c.key, c.frame, c.prev, c.trial, c.mixed, c.post, active);
            c.prev = wrote ? c.trial : Plan{};
        }
    }

    // 8. Direct step() calls with NaN / zero scale / zero plan_ahead / bad hit / zero rest return inactive cleanly.
    {
        Course c;
        CreatureState s{};
        auto ok_hit = [](void*, double, double, double, float) -> GroundSample { return {GroundStatus::Hit, 0.2f, {0, 1, 0}}; };
        auto bad_hit_y = [](void*, double, double, double, float) -> GroundSample { return {GroundStatus::Hit, nan_value, {0, 1, 0}}; };
        auto bad_hit_n = [](void*, double, double, double, float) -> GroundSample { return {GroundStatus::Hit, 0.2f, {0, 0, 0}}; };
        std::copy_n(c.mixed, c.rig.count, c.scratch);
        FrameInput bad_scale = c.frame;
        bad_scale.body_scale.y = 0;
        assert(!step(c.rig.config, s, bad_scale, c.scratch, c.rig.count, ok_hit, nullptr).active);
        FrameInput bad_pos = c.frame;
        bad_pos.body_pos.x = nan_value;
        assert(!step(c.rig.config, s, bad_pos, c.scratch, c.rig.count, ok_hit, nullptr).active);
        RigConfig bad_cfg = c.rig.config;
        bad_cfg.leg_tuning[0].plan_ahead_s = 0;
        assert(!step(bad_cfg, s, c.frame, c.scratch, c.rig.count, ok_hit, nullptr).active);
        assert(!step(c.rig.config, s, c.frame, c.scratch, c.rig.count, bad_hit_y, nullptr).active);
        assert(!step(c.rig.config, s, c.frame, c.scratch, c.rig.count, bad_hit_n, nullptr).active);
        c.scratch[1].rest = {0, 0, 0, 0};
        assert(!step(c.rig.config, s, c.frame, c.scratch, c.rig.count, ok_hit, nullptr).active);
    }
}
void cold_start() {
    Course c;
    c.status = GroundStatus::Unknown;
    assert(!c.run() && !c.commit(false));
    assert(!c.prev.committed && c.prev.blend_weight[0] == 0);
    c.status = GroundStatus::Hit;
    assert(c.run() && c.commit(true));
    assert(c.prev.blend_weight[0] > 0 && c.prev.blend_weight[0] < 1);
}

void transient() {
    Course c(4);
    c.rig.config.leg_tuning[1].blend_in_s = 0.07f;
    c.rig.config.leg_tuning[2].blend_out_s = 0.09f;
    for (int i = 0; i < 24; ++i) {
        c.frame.body_pos.z += 0.16;
        assert(c.run() && c.commit(true));
    }
    assert(c.prev.complete[0] && c.prev.blend_weight[0] == 1);
    const auto held = c.prev.output.legs[0].land_world;
    c.frame.body_pos.z += 0.16;
    c.status = GroundStatus::Unknown;
    assert(c.run() && c.trial.output.legs[0].land_world.z == held.z && c.commit(true));
    c.status = GroundStatus::Hit;
    c.frame.body_pos.z += 0.16;
    // Corruption in one output frame must never reach either the pose or planner history.
    assert(!c.run([](const RigConfig& r, CreatureState& s, const FrameInput& f, Joint* j, int n, GroundQueryFn q, void* ctx) {
        auto o = step(r, s, f, j, n, q, ctx);
        j[2].rot.w = nan_value;
        s.prev_body_pos.y = nan_value;
        return o;
    }));
    assert(c.commit(false) && unit(c.prev.turns[1]) && finite(c.prev.state.prev_body_pos));
    assert(c.prev.blend_weight[0] > 0 && c.prev.blend_weight[0] < 1);
    c.frame.body_pos.z += 0.16;
    assert(c.run() && c.commit(true));
    c.status = GroundStatus::Unknown;
    bool active = false;
    for (int i = 0; i < 18; ++i) {
        active = c.run();
        if (i < 15) assert(active);
        else assert(!active);
        assert(c.commit(active));
    }
    assert(!active && !c.prev.output.active);
    for (int i = 0; i < 12; ++i) c.commit(false);
    assert(!c.prev.committed);
    c.status = GroundStatus::Hit;
    assert(c.run() && c.commit(true));
    assert(continuous(c.prev, c.key, c.frame.body_pos));
    // Pictures and client steps do not go one to one, and a creature may miss some pictures.
    {
        Stamp other = c.key;
        other.step += 3;
        assert(continuous(c.prev, other, c.frame.body_pos));
        other.counter += 4;
        assert(continuous(c.prev, other, c.frame.body_pos));
        other.ns = c.prev.key.ns;  // the clock stands
        assert(continuous(c.prev, other, c.frame.body_pos));
        other.counter = c.prev.key.counter;  // the same moment again
        assert(continuous(c.prev, other, c.frame.body_pos));
        other.ns += 5000000;  // the counter stands
        assert(continuous(c.prev, other, c.frame.body_pos));
    }
    for (int field = 0; field < 8; ++field) {
        Stamp wrong = c.key;
        switch (field) {
        case 0: ++wrong.entity; break;
        case 1: wrong.ns = c.prev.key.ns - 1; break;
        case 2: ++wrong.generation; break;
        case 3: ++wrong.graph; break;
        case 4: ++wrong.rig; break;
        case 5: ++wrong.instance; break;
        case 6: wrong.counter = c.prev.key.counter - 1; break;
        case 7: wrong.ns += 260000000; break;
        }
        assert(!continuous(c.prev, wrong, c.frame.body_pos));
    }
    assert(!continuous(c.prev, c.key, {100, 0, 0}));
    c.status = GroundStatus::Miss;
    assert(c.run() && !c.trial.output.legs[0].planted);
    // A changed post translation invalidates an otherwise sound candidate.
    std::copy_n(c.mixed, c.rig.count, c.post);
    c.post[2].pos.y = -10;
    assert(finish(c.rig, c.key, c.frame, c.prev, c.trial, c.mixed, c.post, true));
    assert(!c.trial.output.active && c.trial.committed);
    c.prev = {};
    assert(!c.run());  // no last known landing to keep
}
}  // namespace
int main() {
    checks();
    carried_axis();
    uneven_scales();
    loose_turns();
    spine_and_rooms();
    rejected_state_and_fades();
    reference_cases();
    cold_start();
    std::thread a(transient), b(transient);
    a.join();
    b.join();
}
