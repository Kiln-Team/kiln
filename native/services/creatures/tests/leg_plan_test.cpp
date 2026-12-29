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
                const float delta = 2*kRadToDeg*std::acos(std::min(1.f, std::abs(dot(before, after))));
                assert(unit(after) && delta <= 180.f/60/duration + 0.01f);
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
            case 8: o.legs[5].land_valid = false; break;
            case 9: s.legs[2].prev_foot_delta.x = nan_value; break;
            case 10: o.legs[1].swing_phase = 1.1f; break;
            }
            return o;
        }));
        assert(c.casts == 8);
    }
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
    for (const float size : {1.f, 1.2f, 0.5f, 1.5f}) {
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
        // Recovery on Hit starts with fresh CreatureState (not 6x velocity spike), while still exposing previous turns.
        c.status = GroundStatus::Hit;
        bool saw_prev = false, fresh_state = false;
        assert(c.run([&](const RigConfig& r, CreatureState& s, const FrameInput& f, Joint* j, int n, GroundQueryFn q, void* ctx) {
            saw_prev = f.has_previous && dot(j[2].previous, c.prev.turns[1]) > 0.999f;
            fresh_state = !s.initialized;
            return step(r, s, f, j, n, q, ctx);
        }));
        assert(saw_prev && fresh_state);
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
    for (int field = 0; field < 8; ++field) {
        Stamp wrong = c.key;
        switch (field) {
        case 0: ++wrong.entity; break;
        case 1: ++wrong.step; break;
        case 2: ++wrong.generation; break;
        case 3: ++wrong.graph; break;
        case 4: ++wrong.rig; break;
        case 5: ++wrong.instance; break;
        case 6: ++wrong.counter; break;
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
    cold_start();
    std::thread a(transient), b(transient);
    a.join();
    b.join();
}
