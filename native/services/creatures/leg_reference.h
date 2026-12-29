// SPDX-License-Identifier: MIT
// A small one-ray reference implementation of leg_solver_api.h. Longer chains keep the
// clip's distal shape: solve the triangle base / first hinge / ankle, then aim the base.
#pragma once
#include "leg_geometry.h"

namespace kiln::leg_walk {
namespace reference {
using namespace kcr::legs;

inline float clamp_delta(float current, float lo, float hi) {
    if (current >= lo && current <= hi) return 0;
    const float to_lo = std::remainder(lo - current, 360.f);
    const float to_hi = std::remainder(hi - current, 360.f);
    return std::abs(to_lo) <= std::abs(to_hi) ? to_lo : to_hi;
}

inline bool clamp_hinge(const LegConfig& leg, Joint* joints, const Transform* pose, int k, bool& changed) {
    auto& j = joints[leg.joints[k]];
    const auto& h = leg.hinges[k];
    const Vec3 local = carried(rest_turn(joints, leg.joints[k-1]), h.axis);
    float current;
    if (!hinge_bend(leg, joints, pose, k, local, current)) return false;
    const float correction = clamp_delta(current, h.min_deg, h.max_deg);
    if (correction != 0) {
        j.rot = normalized(product(turn(local, correction), normalized(j.rot)));
        changed = true;
    }
    return true;
}

inline bool aim(const LegConfig& leg, const LiveTuning& tune, const FrameInput& frame, Joint* joints,
                Transform* pose, float dy, LegState& state) {
    const int ankle = leg.ankle_index;
    // Clamp distal hinges first (and hinge 1 when ankle < 2) so the triangle solve and
    // hip aim see the final clamped distal segment and reach.
    bool distal_changed = false;
    for (int k = ankle >= 2 ? 2 : 1; k + 1 < leg.joint_count; ++k)
        if (!clamp_hinge(leg, joints, pose, k, distal_changed)) return false;
    if (distal_changed) chain_pose(leg, joints, pose);

    const Quat base = pose[0].q;
    const Vec3 chord = sub(pose[ankle].p, pose[0].p);
    const float chord_len = length(chord);
    const float min_d = std::min(leg.max_reach_m, std::max(leg.min_reach_m, 1.e-4f));

    // Keep level ground bit-exact to the clip when no vertical shift is active and the clip is legal.
    const bool zero_y = std::abs(dy) < 1.e-6f;
    const bool reach_ok = chord_len >= min_d && chord_len <= leg.max_reach_m;
    bool knee_ok = ankle < 2;
    if (!knee_ok && zero_y && reach_ok) {
        const auto& h = leg.hinges[1];
        const Vec3 local = carried(rest_turn(joints, leg.joints[0]), h.axis);
        float current;
        if (!hinge_bend(leg, joints, pose, 1, local, current)) return false;
        knee_ok = current >= h.min_deg && current <= h.max_deg;
    }
    const bool no_aim = std::abs(dot(state.prev_aim_delta, {0, 0, 0, 1})) > 1.f - 1.e-6f;
    if (zero_y && reach_ok && knee_ok && no_aim) return true;

    const Quat body_rot = normalized(frame.body_rot);
    const Vec3 want = add(chord, rotate(inverse(body_rot), {0, dy / frame.body_scale.y, 0}));
    const float want_len = length(want);

    // A rotation about a skew axis preserves the axial component. Apply the cosine
    // rule in the perpendicular plane and pick the valid branch of +/-angle.
    if (ankle >= 2 && !(zero_y && reach_ok && knee_ok)) {
        const auto& h = leg.hinges[1];
        const Vec3 local = carried(rest_turn(joints, leg.joints[0]), h.axis), hinge = rotate(base, local);
        const Vec3 a = sub(pose[1].p, pose[0].p), b = sub(pose[ankle].p, pose[1].p);
        const float l = length(projected(a, hinge)), r = length(projected(b, hinge));
        const float d = std::clamp(want_len, min_d, leg.max_reach_m), z = dot(chord, hinge);
        float start, joint;
        if (!bend(a, b, hinge, start) || !hinge_bend(leg, joints, pose, 1, local, joint)) return false;
        const float cosine = (d*d - z*z - l*l - r*r) / (2*l*r);
        const float angle = std::acos(std::clamp(cosine, -1.f, 1.f)) * kRadToDeg;
        const float offset = std::remainder(start - joint, 360.f);
        const auto pick = [&](float signed_angle) {
            return std::clamp(std::remainder(signed_angle - offset, 360.f), h.min_deg, h.max_deg);
        };
        const float c_pos = pick(angle), c_neg = pick(-angle);
        const float err_pos = std::abs(std::abs(std::remainder(c_pos + offset, 360.f)) - angle);
        const float err_neg = std::abs(std::abs(std::remainder(c_neg + offset, 360.f)) - angle);
        float chosen;
        if (std::abs(err_pos - err_neg) > 1.e-3f) {
            chosen = err_pos < err_neg ? c_pos : c_neg;
        } else if (std::abs(start) > 0.01f) {
            chosen = std::abs(std::remainder(c_pos - joint, 360.f)) <= std::abs(std::remainder(c_neg - joint, 360.f))
                     ? c_pos : c_neg;
        } else if (h.fold_weight != 0.f) {
            chosen = h.fold_weight < 0.f ? c_neg : c_pos;
        } else {
            chosen = std::abs(h.min_deg) > std::abs(h.max_deg) ? c_neg : c_pos;
        }
        const float delta = std::remainder(chosen - joint, 360.f);
        if (delta != 0) {
            auto& knee = joints[leg.joints[1]];
            knee.rot = normalized(product(turn(local, delta), normalized(knee.rot)));
            chain_pose(leg, joints, pose);
        }
    }
    const Vec3 have = sub(pose[ankle].p, pose[0].p);
    const float have_len = length(have);
    Quat delta{};
    if (want_len > 1.e-5f && have_len > 1.e-5f) {
        const Vec3 axis = cross(have, want);
        const float sine = length(axis);
        if (sine > 1.e-7f) {
            const float angle = std::min(leg.max_hip_swing_deg, kRadToDeg * std::atan2(sine, dot(have, want)));
            delta = turn(mul(axis, 1/sine), angle);
        } else if (dot(have, want) < 0 && leg.max_hip_swing_deg > 0) {
            const Vec3 ref = std::abs(have.x) < 0.9f * have_len ? Vec3{1, 0, 0} : Vec3{0, 0, 1};
            const Vec3 perp = cross(have, ref);
            const float pl = length(perp);
            if (pl > 1.e-7f) delta = turn(mul(perp, 1/pl), leg.max_hip_swing_deg);
        }
    }
    // Rate-limit the correction in rig space inside the w >= 0 hemisphere so a move
    // between wide aims (max_hip_swing_deg > 90) never swings through 180 deg past the cap.
    Quat prior = normalized(state.prev_aim_delta);
    if (!unit(prior)) prior = {};
    if (prior.w < 0) prior = {-prior.x, -prior.y, -prior.z, -prior.w};
    if (delta.w < 0) delta = {-delta.x, -delta.y, -delta.z, -delta.w};
    const float limit = tune.max_aim_deg_per_s * frame.dt_s;
    const float c = std::clamp(dot(delta, prior), -1.f, 1.f);
    if (c < -0.9999f) {
        const float p_ang = 2 * kRadToDeg * std::acos(std::min(1.f, prior.w));
        const Vec3 v{prior.x, prior.y, prior.z};
        const float vl = length(v);
        delta = p_ang > limit && vl > 1.e-7f ? turn(mul(v, 1/vl), p_ang - limit) : Quat{};
    } else {
        const float half = std::acos(c);
        const float distance = 2 * kRadToDeg * half;
        if (distance > limit && half > 1.e-6f) {
            const float t = limit / distance;
            if (half < 1.e-3f) {
                delta = normalized({(1-t)*prior.x+t*delta.x, (1-t)*prior.y+t*delta.y,
                                    (1-t)*prior.z+t*delta.z, (1-t)*prior.w+t*delta.w});
            } else {
                const float a = std::sin((1-t)*half), b = std::sin(t*half);
                delta = normalized({a*prior.x+b*delta.x, a*prior.y+b*delta.y,
                                    a*prior.z+b*delta.z, a*prior.w+b*delta.w});
            }
        }
    }
    const float swing = 2 * kRadToDeg * std::acos(std::min(1.f, std::abs(delta.w)));
    if (swing > leg.max_hip_swing_deg) {
        if (delta.w < 0) delta = {-delta.x, -delta.y, -delta.z, -delta.w};
        const Vec3 v{delta.x, delta.y, delta.z};
        const float vl = length(v);
        delta = vl > 1.e-7f && leg.max_hip_swing_deg > 0 ? turn(mul(v, 1/vl), leg.max_hip_swing_deg) : Quat{};
    }
    state.prev_aim_delta = delta;
    auto& hip = joints[leg.joints[0]];
    const Quat hip_rot = normalized(hip.rot);
    const Quat parent = normalized(product(base, inverse(hip_rot)));
    hip.rot = normalized(product(inverse(parent), product(delta, base)));
    return true;
}
}  // namespace reference

inline StepOutput step(const RigConfig& rig, CreatureState& state, const FrameInput& f, Joint* joints, int count,
                       GroundQueryFn query, void* ctx) noexcept {
    using namespace kcr::legs;
    StepOutput out;
    if (!query || !joints || !finite(f.body_pos) || !unit(f.body_rot) || !finite(f.body_scale) ||
        !(f.body_scale.x > 1.e-4f && f.body_scale.y > 1.e-4f && f.body_scale.z > 1.e-4f) ||
        !(f.dt_s > 0 && f.dt_s <= 0.1f) || !(f.weight > 0 && f.weight <= 1) ||
        rig.leg_count < 1 || rig.leg_count > kMaxLegs) return out;
    for (int i = 0; i < rig.off_state_count; ++i) if (rig.off_states[i] == f.state_id) return out;
    double vx = state.initialized ? (f.body_pos.x - state.prev_body_pos.x) / f.dt_s : 0;
    double vz = state.initialized ? (f.body_pos.z - state.prev_body_pos.z) / f.dt_s : 0;
    // Cap velocity at continuous()'s 50 m/s ceiling so a high-FPS packet step stays inside the ray box.
    const double speed2 = vx * vx + vz * vz;
    if (speed2 > 2500.) {
        const double s = 50. / std::sqrt(speed2);
        vx *= s;
        vz *= s;
    }
    const Quat body_rot = normalized(f.body_rot);
    out.leg_count = rig.leg_count;
    for (int i = 0; i < rig.leg_count; ++i) {
        auto& ls = state.legs[i];
        const auto& leg = rig.legs[i];
        const auto& t = rig.for_leg(i);
        if (leg.joint_count < 2 || leg.joint_count > kMaxChainJoints || !leg.ankle_index ||
            leg.ankle_index >= leg.joint_count || !(leg.max_reach_m >= leg.min_reach_m && leg.max_reach_m > 0) ||
            !(t.plan_ahead_s > 0)) return out;
        for (int k = 0; k < leg.joint_count; ++k)
            if (leg.joints[k] < 0 || leg.joints[k] >= count) return out;

        Transform pose[kMaxChainJoints];
        chain_pose(leg, joints, pose);
        const Vec3 local = pose[leg.joint_count - 1].p;
        const Vec3 p = rotate(body_rot, mul(local, f.body_scale));
        const float lift = local.y - leg.rest_foot_height_m;
        const bool planted = lift <= (ls.planted ? t.lift_threshold_m : t.land_threshold_m);
        const float swing = planted ? 0 : ls.swing_time_s + f.dt_s;
        const float ahead = planted ? 0 : std::max(0.f, t.plan_ahead_s - swing);
        const double x = f.body_pos.x + p.x + vx * ahead, z = f.body_pos.z + p.z + vz * ahead;
        const auto hit = query(ctx, x, f.body_pos.y + p.y + t.ray_start_above_m, z, t.ray_max_down_m);
        ++out.rays_used;
        // This simple planner uses planted_age_s as time without a ground answer.
        if (hit.status == GroundStatus::Hit) {
            if (!std::isfinite(hit.y) || !unit(hit.normal)) return out;
            ls.planted = planted;
            ls.swing_time_s = swing;
            ls.land_world = {x, hit.y, z};
            ls.land_normal = hit.normal;
            ls.land_valid = true;
            ls.planted_age_s = 0;
        } else {
            if (!ls.land_valid || (ls.planted_age_s += f.dt_s) > 0.25f + 1.e-5f) return out;
            // A completed miss releases stance. An unavailable ray keeps the plan.
            if (hit.status == GroundStatus::Miss) ls.planted = false;
        }
        auto& plan = out.legs[i];
        plan.land_world = ls.land_world;
        plan.land_normal = ls.land_normal;
        plan.land_dy = static_cast<float>(ls.land_world.y - f.body_pos.y);
        plan.planted = ls.planted;
        plan.land_valid = true;
        plan.swing_phase = ls.planted ? 0 : std::min(1.f, ls.swing_time_s / t.plan_ahead_s);
        const float arc = 4 * plan.swing_phase * (1 - plan.swing_phase);
        const float surface = plan.land_dy + local.y * f.body_scale.y - p.y;
        const float rise = std::abs(surface) <= t.level_deadzone_m ? 0 :
            surface + arc * std::min(t.max_extra_lift_m, t.swing_clearance_m);
        const float goal = f.weight * std::clamp(rise, -t.max_target_down_m, t.max_target_up_m);
        ls.smooth_y_err += (goal - ls.smooth_y_err) * (1 - std::exp(-t.target_smooth_rate * f.dt_s));
        if (goal == 0 && std::abs(ls.smooth_y_err) < 1.e-5f) ls.smooth_y_err = 0;
        if (!reference::aim(leg, t, f, joints, pose, ls.smooth_y_err, ls)) return out;
    }
    state.initialized = true;
    state.prev_body_pos = f.body_pos;
    out.active = true;
    return out;
}
}  // namespace kiln::leg_walk
