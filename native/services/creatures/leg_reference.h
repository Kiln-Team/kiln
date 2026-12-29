// SPDX-License-Identifier: MIT
// A small one-ray reference implementation of leg_solver_api.h. Longer chains keep the
// clip's distal shape: solve the triangle base / first hinge / ankle, then aim the base.
#pragma once
#include "leg_geometry.h"

namespace kiln::leg_walk {
namespace reference {
using namespace kcr::legs;

inline bool aim(const LegConfig& leg, const LiveTuning& tune, const FrameInput& frame, Joint* joints,
                Transform* pose, float dy, LegState& state) {
    const int ankle = leg.ankle_index;
    const Quat base = pose[0].q;
    const Vec3 chord = sub(pose[ankle].p, pose[0].p);
    const Vec3 want = add(chord, rotate(inverse(frame.body_rot), {0, dy / frame.body_scale.y, 0}));
    if (!(length(want) > 1.e-5f)) return false;

    // A rotation about a skew axis preserves the axial component. Apply the cosine
    // rule in the perpendicular plane and take the branch selected by the clip.
    if (ankle >= 2) {
        const auto& h = leg.hinges[1];
        const Vec3 a = sub(pose[1].p, pose[0].p), b = sub(pose[ankle].p, pose[1].p);
        const float l = length(projected(a, h.axis)), r = length(projected(b, h.axis));
        const float d = std::clamp(length(want), leg.min_reach_m, leg.max_reach_m), z = dot(chord, h.axis);
        float start, joint;
        if (!bend(a, b, h.axis, start) || !bend(a, sub(pose[2].p, pose[1].p), h.axis, joint)) return false;
        const float cosine = (d*d - z*z - l*l - r*r) / (2*l*r);
        const float angle = std::acos(std::clamp(cosine, -1.f, 1.f)) * kRadToDeg;
        const float target = std::copysign(angle, std::abs(start) > 0.01f ? start : h.fold_weight);
        const float delta = std::clamp(joint + target - start, h.min_deg, h.max_deg) - joint;
        auto& knee = joints[leg.joints[1]];
        knee.rot = normalized(product(turn(rotate(inverse(base), h.axis), delta), knee.rot));
        chain_pose(leg, joints, pose);
    }
    const Vec3 have = sub(pose[ankle].p, pose[0].p), axis = cross(have, want);
    const float sine = length(axis);
    Quat delta{};
    if (sine > 1.e-7f) {
        const float angle = std::min(leg.max_hip_swing_deg, kRadToDeg * std::atan2(sine, dot(have, want)));
        delta = turn(mul(axis, 1/sine), angle);
    }
    // Rate-limit the correction in rig space. The clip itself is free to move.
    const Quat prior = state.prev_aim_delta;
    const float distance = 2 * kRadToDeg * std::acos(std::min(1.f, std::abs(dot(delta, prior))));
    const float limit = tune.max_aim_deg_per_s * frame.dt_s;
    if (distance > limit) {
        Quat offset = normalized(product(delta, inverse(prior)));
        if (offset.w < 0) offset = {-offset.x, -offset.y, -offset.z, -offset.w};
        const Vec3 v{offset.x, offset.y, offset.z};
        if (length(v) > 1.e-7f) delta = normalized(product(turn(mul(v, 1/length(v)), limit), prior));
    }
    state.prev_aim_delta = delta;
    auto& hip = joints[leg.joints[0]];
    const Quat parent = product(base, inverse(hip.rot));
    hip.rot = normalized(product(inverse(parent), product(delta, base)));

    // A ball aim can change the projection onto a rig plane. Recheck from proximal
    // to distal, so a later correction cannot undo one already made.
    pose[0] = model(joints, leg.joints[0]);
    for (int k = 1; k + 1 < leg.joint_count; ++k) {
        auto& j = joints[leg.joints[k]];
        pose[k] = child(pose[k-1], j);
        const auto& h = leg.hinges[k];
        float current;
        if (!bend(sub(pose[k].p, pose[k-1].p), rotate(pose[k].q, joints[leg.joints[k+1]].pos), h.axis, current))
            return false;
        const float correction = std::clamp(current, h.min_deg, h.max_deg) - current;
        if (correction != 0) {
            j.rot = normalized(product(turn(rotate(inverse(pose[k-1].q), h.axis), correction), j.rot));
            pose[k] = child(pose[k-1], j);
        }
    }
    return true;
}
}  // namespace reference

inline StepOutput step(const RigConfig& rig, CreatureState& state, const FrameInput& f, Joint* joints, int count,
                       GroundQueryFn query, void* ctx) noexcept {
    using namespace kcr::legs;
    StepOutput out;
    if (!query || !joints || !(f.dt_s > 0 && f.dt_s <= 0.1f) || !(f.weight > 0 && f.weight <= 1) ||
        rig.leg_count < 1 || rig.leg_count > kMaxLegs) return out;
    for (int i = 0; i < rig.off_state_count; ++i) if (rig.off_states[i] == f.state_id) return out;
    const double vx = state.initialized ? (f.body_pos.x - state.prev_body_pos.x) / f.dt_s : 0;
    const double vz = state.initialized ? (f.body_pos.z - state.prev_body_pos.z) / f.dt_s : 0;
    out.leg_count = rig.leg_count;
    for (int i = 0; i < rig.leg_count; ++i) {
        auto& ls = state.legs[i];
        const auto& leg = rig.legs[i];
        const auto& t = rig.for_leg(i);
        if (leg.joint_count < 2 || leg.joint_count > kMaxChainJoints || !leg.ankle_index ||
            leg.ankle_index >= leg.joint_count || !(leg.max_reach_m >= leg.min_reach_m)) return out;
        for (int k = 0; k < leg.joint_count; ++k)
            if (leg.joints[k] < 0 || leg.joints[k] >= count) return out;

        Transform pose[kMaxChainJoints];
        chain_pose(leg, joints, pose);
        const Vec3 local = pose[leg.joint_count - 1].p;
        const Vec3 p = rotate(f.body_rot, mul(local, f.body_scale.x));
        const float lift = local.y - leg.rest_foot_height_m;
        const bool planted = lift <= (ls.planted ? t.lift_threshold_m : t.land_threshold_m);
        const float swing = planted ? 0 : ls.swing_time_s + f.dt_s;
        const float ahead = planted ? 0 : std::max(0.f, t.plan_ahead_s - swing);
        const double x = f.body_pos.x + p.x + vx * ahead, z = f.body_pos.z + p.z + vz * ahead;
        const auto hit = query(ctx, x, f.body_pos.y + p.y + t.ray_start_above_m, z, t.ray_max_down_m);
        ++out.rays_used;
        // This simple planner uses planted_age_s as time without a ground answer.
        if (hit.status == GroundStatus::Hit) {
            ls.planted = planted;
            ls.swing_time_s = swing;
            ls.land_world = {x, hit.y, z};
            ls.land_normal = hit.normal;
            ls.land_valid = true;
            ls.planted_age_s = 0;
        } else {
            if (!ls.land_valid || (ls.planted_age_s += f.dt_s) > 0.25f + 1.e-6f) return out;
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
        if (!reference::aim(leg, t, f, joints, pose, ls.smooth_y_err, ls)) return out;
    }
    state.initialized = true;
    state.prev_body_pos = f.body_pos;
    out.active = true;
    return out;
}
}  // namespace kiln::leg_walk
