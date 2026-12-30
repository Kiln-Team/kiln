// SPDX-License-Identifier: MIT
// Pointer-free C++20 legged-locomotion planner and anatomical hinge solver.
// Implements kiln::leg_walk::step declared in leg_solver_api.h.
//
// Core guarantees:
//   - General: 1..8 legs, chains of 2..16 joints, per-leg tuning via rig.for_leg(i).
//   - Deterministic, thread-safe (caller owns CreatureState), zero allocations,
//     zero globals, zero clocks/RNG, dt handed in and bounded.
//   - Fixed hard ray budget: at most kMaxRaysPerFrame (8) ground queries per call,
//     with three-state GroundStatus (Hit, Miss, Unknown). A single Unknown ray
//     keeps that leg's last plan and stays active; reports inactive only after
//     0.25 s without support on any leg.
//   - Pure local xyzw rotation output on registered leg joints only (zero writes
//     to shared bones, sole joints, translations, or scales).
//   - Every interior joint (1..joint_count-2) finishes strictly within its hinge
//     [min_deg, max_deg] limits, even when the mixed clip exceeds them or reverses
//     under angular speed limits.
//   - Uses Joint.previous when FrameInput.has_previous is true for snap-free
//     re-entry from the game's native solver or off-states.
#pragma once

#include "leg_solver_api.h"

namespace kiln::leg_walk {

namespace detail {

inline constexpr float kUnknownTimeoutS = 0.25f;

inline bool finite3(Vec3 v) noexcept {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

inline bool finite3d(Vec3d v) noexcept {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

inline bool finiteq(Quat q) noexcept {
    return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
}

inline bool validq(Quat q) noexcept {
    if (!finiteq(q)) return false;
    float l2 = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    return l2 > 0.25f && l2 < 4.0f;
}

inline Vec3 add(Vec3 a, Vec3 b) noexcept { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 sub(Vec3 a, Vec3 b) noexcept { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 mul(Vec3 a, float s) noexcept { return {a.x * s, a.y * s, a.z * s}; }
inline Vec3 mul3(Vec3 a, Vec3 b) noexcept { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
inline float dot(Vec3 a, Vec3 b) noexcept { return a.x * b.x + a.y * b.y + a.z * b.z; }

inline Vec3 cross(Vec3 a, Vec3 b) noexcept {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

inline float len_sq(Vec3 v) noexcept { return dot(v, v); }
inline float len(Vec3 v) noexcept { return std::sqrt(std::max(0.0f, len_sq(v))); }

inline Vec3 norm_or(Vec3 v, Vec3 fallback) noexcept {
    float l = len(v);
    if (l < 1e-6f || !std::isfinite(l)) return fallback;
    return {v.x / l, v.y / l, v.z / l};
}

inline Quat qconj(Quat q) noexcept { return {-q.x, -q.y, -q.z, q.w}; }

inline Quat qnorm(Quat q) noexcept {
    float l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (l < 1e-7f || !std::isfinite(l)) return {0.0f, 0.0f, 0.0f, 1.0f};
    float inv = 1.0f / l;
    return {q.x * inv, q.y * inv, q.z * inv, q.w * inv};
}

inline Quat qmul(Quat a, Quat b) noexcept {
    return {
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    };
}

inline Vec3 qrot(Quat q, Vec3 v) noexcept {
    Vec3 u{q.x, q.y, q.z};
    Vec3 t = mul(cross(u, v), 2.0f);
    return add(add(v, mul(t, q.w)), cross(u, t));
}

inline Quat qaxis_angle(Vec3 axis, float rad) noexcept {
    if (std::fabs(rad) < 1e-7f) return {0.0f, 0.0f, 0.0f, 1.0f};
    Vec3 a = norm_or(axis, {1.0f, 0.0f, 0.0f});
    float h = 0.5f * rad;
    float s = std::sin(h);
    return {a.x * s, a.y * s, a.z * s, std::cos(h)};
}

inline Quat qfrom_to(Vec3 from, Vec3 to, float max_rad) noexcept {
    Vec3 a = norm_or(from, {0.0f, -1.0f, 0.0f});
    Vec3 b = norm_or(to, {0.0f, -1.0f, 0.0f});
    float c = std::clamp(dot(a, b), -1.0f, 1.0f);
    float ang = std::acos(c);
    if (ang < 1e-6f) return {0.0f, 0.0f, 0.0f, 1.0f};
    Vec3 ax = cross(a, b);
    if (len_sq(ax) < 1e-10f) {
        Vec3 ref = (std::fabs(a.x) < 0.9f) ? Vec3{1.0f, 0.0f, 0.0f} : Vec3{0.0f, 0.0f, 1.0f};
        ax = cross(a, ref);
    }
    if (ang > max_rad) ang = max_rad;
    return qaxis_angle(ax, ang);
}

inline float qangle(Quat a, Quat b) noexcept {
    Quat an = qnorm(a);
    Quat bn = qnorm(b);
    float d = std::fabs(an.x * bn.x + an.y * bn.y + an.z * bn.z + an.w * bn.w);
    d = std::clamp(d, 0.0f, 1.0f);
    return 2.0f * std::acos(d);
}

inline Quat qslerp(Quat a, Quat b, float t) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    float d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (d < 0.0f) {
        b = {-b.x, -b.y, -b.z, -b.w};
        d = -d;
    }
    if (d > 0.9995f) {
        return qnorm({
            a.x + t * (b.x - a.x),
            a.y + t * (b.y - a.y),
            a.z + t * (b.z - a.z),
            a.w + t * (b.w - a.w),
        });
    }
    float th = std::acos(std::clamp(d, -1.0f, 1.0f));
    float s = std::sin(th);
    float wa = std::sin((1.0f - t) * th) / s;
    float wb = std::sin(t * th) / s;
    return qnorm({
        wa * a.x + wb * b.x,
        wa * a.y + wb * b.y,
        wa * a.z + wb * b.z,
        wa * a.w + wb * b.w,
    });
}

inline Quat qstep_toward(Quat cur, Quat target, float max_rad) noexcept {
    float ang = qangle(cur, target);
    if (ang <= max_rad || ang < 1e-6f) return qnorm(target);
    return qslerp(cur, target, max_rad / ang);
}

inline Quat qclamp_angle(Quat q, float max_rad) noexcept {
    Quat qn = qnorm(q);
    float ang = qangle({0.0f, 0.0f, 0.0f, 1.0f}, qn);
    if (ang <= max_rad || ang < 1e-6f) return qn;
    return qslerp({0.0f, 0.0f, 0.0f, 1.0f}, qn, max_rad / ang);
}

inline float smoothstep(float u) noexcept {
    u = std::clamp(u, 0.0f, 1.0f);
    return u * u * (3.0f - 2.0f * u);
}

inline float exp_alpha(float rate, float dt) noexcept {
    if (rate <= 0.0f || dt <= 0.0f) return 0.0f;
    return 1.0f - std::exp(-rate * dt);
}

inline float wrap_pi(float a) noexcept {
    while (a > kPi) a -= 2.0f * kPi;
    while (a < -kPi) a += 2.0f * kPi;
    return a;
}

inline float body_yaw_of(Quat q) noexcept {
    Vec3 fwd = qrot(q, {0.0f, 0.0f, 1.0f});
    return std::atan2(fwd.x, fwd.z);
}

struct BodyTransform {
    Vec3 pos = {0.0f, 0.0f, 0.0f};
    Quat rot = {0.0f, 0.0f, 0.0f, 1.0f};
    Vec3 scale = {1.0f, 1.0f, 1.0f};
};

// Compose a single joint's body-space transform by walking up its parent chain.
// rot_mode: 0 = clip (j.rot), 1 = previous (j.previous), 2 = rest (j.rest).
inline BodyTransform compose_body(const Joint* joints, int joint_count, int idx, int rot_mode = 0) noexcept {
    int chain[kMaxParentWalk];
    int depth = 0;
    int cur = idx;
    while (cur >= 0 && cur < joint_count && depth < kMaxParentWalk) {
        chain[depth++] = cur;
        int p = joints[cur].parent;
        if (p == cur) break;
        cur = p;
    }
    BodyTransform out{};
    for (int i = depth - 1; i >= 0; --i) {
        const Joint& j = joints[chain[i]];
        Quat jr = qnorm(j.rot);
        if (rot_mode == 1 && validq(j.previous)) {
            jr = qnorm(j.previous);
        } else if (rot_mode == 2 && validq(j.rest)) {
            jr = qnorm(j.rest);
        }
        Vec3 sp = mul3(out.scale, j.pos);
        out.pos = add(out.pos, qrot(out.rot, sp));
        out.rot = qnorm(qmul(out.rot, jr));
        out.scale = mul3(out.scale, j.scale);
    }
    return out;
}

inline Vec3d body_to_world(const FrameInput& f, Vec3 p_body) noexcept {
    Vec3 s = mul3(p_body, f.body_scale);
    Vec3 r = qrot(f.body_rot, s);
    return {f.body_pos.x + static_cast<double>(r.x),
            f.body_pos.y + static_cast<double>(r.y),
            f.body_pos.z + static_cast<double>(r.z)};
}

inline Vec3 world_to_body(const FrameInput& f, Vec3d p_world) noexcept {
    Vec3 d{static_cast<float>(p_world.x - f.body_pos.x),
           static_cast<float>(p_world.y - f.body_pos.y),
           static_cast<float>(p_world.z - f.body_pos.z)};
    Vec3 u = qrot(qconj(f.body_rot), d);
    float ix = (std::fabs(f.body_scale.x) > 1e-5f) ? (1.0f / f.body_scale.x) : 1.0f;
    float iy = (std::fabs(f.body_scale.y) > 1e-5f) ? (1.0f / f.body_scale.y) : 1.0f;
    float iz = (std::fabs(f.body_scale.z) > 1e-5f) ? (1.0f / f.body_scale.z) : 1.0f;
    return {u.x * ix, u.y * iy, u.z * iz};
}

inline float signed_planar_angle_deg(Vec3 seg_in, Vec3 seg_out, Vec3 hinge_axis) noexcept {
    Vec3 a = norm_or(seg_in, {0.0f, -1.0f, 0.0f});
    Vec3 b = norm_or(seg_out, {0.0f, -1.0f, 0.0f});
    a = sub(a, mul(hinge_axis, dot(a, hinge_axis)));
    b = sub(b, mul(hinge_axis, dot(b, hinge_axis)));
    float la = len(a);
    float lb = len(b);
    if (la < 1e-5f || lb < 1e-5f) return 0.0f;
    a = mul(a, 1.0f / la);
    b = mul(b, 1.0f / lb);
    float sin_v = dot(hinge_axis, cross(a, b));
    float cos_v = std::clamp(dot(a, b), -1.0f, 1.0f);
    return std::atan2(sin_v, cos_v) * kRadToDeg;
}

inline bool is_off_state(const RigConfig& rig, uint32_t state_id) noexcept {
    int n = std::clamp(rig.off_state_count, 0, kMaxOffStates);
    for (int i = 0; i < n; ++i) {
        if (rig.off_states[i] == state_id) return true;
    }
    return false;
}

}  // namespace detail

inline void reset(CreatureState& state) noexcept {
    state = CreatureState{};
}

// Main per-creature, per-frame solver declared in leg_solver_api.h.
// Mutates joints[i].rot ONLY on registered leg chain joints.
inline StepOutput step(
    const RigConfig& rig,
    CreatureState& state,
    const FrameInput& frame,
    Joint* joints,
    int joint_count,
    GroundQueryFn query,
    void* query_ctx) noexcept {
    using namespace detail;

    StepOutput out{};
    const int nlegs = std::clamp(rig.leg_count, 0, kMaxLegs);
    out.leg_count = nlegs;
    for (int i = 0; i < nlegs; ++i) {
        out.legs[i].land_normal = {0.0f, 1.0f, 0.0f};
    }
    if (nlegs != rig.leg_count || nlegs <= 0 || !joints || joint_count <= 0 || !std::isfinite(frame.weight)) return out;
    if (!finite3d(frame.body_pos) || !validq(frame.body_rot) || !finite3(frame.body_scale)) return out;

    const float raw_dt = frame.dt_s;
    if (!std::isfinite(raw_dt) || raw_dt < 0.0f || raw_dt > 0.5f) {
        reset(state);
    }
    const float dt = (std::isfinite(raw_dt) && raw_dt > 0.0f) ? std::min(raw_dt, 0.1f) : 0.0f;

    FrameInput f = frame;
    f.body_rot = qnorm(f.body_rot);
    if (std::fabs(f.body_scale.x) < 1e-4f) f.body_scale.x = 1.0f;
    if (std::fabs(f.body_scale.y) < 1e-4f) f.body_scale.y = 1.0f;
    if (std::fabs(f.body_scale.z) < 1e-4f) f.body_scale.z = 1.0f;

    const float cur_yaw = body_yaw_of(f.body_rot);

    // Detect teleport or discontinuity.
    if (state.initialized) {
        double dx = f.body_pos.x - state.prev_body_pos.x;
        double dy = f.body_pos.y - state.prev_body_pos.y;
        double dz = f.body_pos.z - state.prev_body_pos.z;
        if (dx * dx + dy * dy + dz * dz > 9.0) {
            reset(state);
        }
    }

    const bool fresh_state = !state.initialized;
    const bool off_now = is_off_state(rig, f.state_id) || f.weight <= 1e-4f;
    const float target_w = off_now ? 0.0f : std::clamp(f.weight, 0.0f, 1.0f);
    const bool leaving_off = !fresh_state && !off_now &&
        (is_off_state(rig, state.prev_state_id) || !state.legs[0].initialized);
    // Fresh state (cold start, warp, refusal, or leaving an off state): start cleanly
    // from the clip and move into the plan within the normal speed caps; never drag from
    // Joint::previous (Kiln's own fade carries any visual transition with clip motion).
    if (fresh_state || leaving_off) {
        if (leaving_off) reset(state);
        f.has_previous = false;
    }
    const float prev_active_weight = state.initialized ? state.active_weight : target_w;

    if (!state.initialized) {
        state.initialized = true;
        state.prev_body_pos = f.body_pos;
        state.smooth_body_pos = {f.body_pos.x, 0.0, f.body_pos.z};  // .y stores time since last yaw step (s).
        state.vel_world = {0.0f, 0.0f, 0.0f};
        state.prev_yaw = cur_yaw;
        state.yaw_rate = 0.0f;
        state.since_move_s = 0.0f;
        state.prev_state_id = f.state_id;
        state.active_weight = target_w;
    } else if (dt > 0.0f) {
        state.since_move_s = std::clamp(state.since_move_s, 0.0f, 10.0f) + dt;
        double dx = f.body_pos.x - state.prev_body_pos.x;
        double dz = f.body_pos.z - state.prev_body_pos.z;
        double dy = f.body_pos.y - state.prev_body_pos.y;
        double horiz_d = std::sqrt(dx * dx + dz * dz);
        if (horiz_d > 1e-4) {
            float span = std::clamp(state.since_move_s, dt, 0.25f);
            Vec3 inst{
                static_cast<float>(dx / span),
                static_cast<float>(dy / span),
                static_cast<float>(dz / span),
            };
            float a = exp_alpha(10.0f, span);
            state.vel_world = add(state.vel_world, mul(sub(inst, state.vel_world), a));
            float v_len = len(state.vel_world);
            if (v_len > 35.0f) {
                state.vel_world = mul(state.vel_world, 35.0f / v_len);
            }
            state.prev_body_pos = f.body_pos;
            state.since_move_s = 0.0f;
        } else if (state.since_move_s > 0.14f) {
            float decay = std::exp(-dt / 0.08f);
            state.vel_world = mul(state.vel_world, decay);
            if (len_sq(state.vel_world) < 1e-4f) state.vel_world = {0.0f, 0.0f, 0.0f};
        }
        // Track yaw rate independently of horizontal translation so standing turns work
        // and stepped positions never corrupt smooth yaw (or vice versa).
        float since_yaw = std::clamp(static_cast<float>(state.smooth_body_pos.y), 0.0f, 10.0f) + dt;
        float dyaw = wrap_pi(cur_yaw - state.prev_yaw);
        if (std::fabs(dyaw) > 1e-5f) {
            float yspan = std::clamp(since_yaw, dt, 0.25f);
            float inst_yaw = std::clamp(dyaw / yspan, -6.0f, 6.0f);
            float ay = exp_alpha(10.0f, yspan);
            state.yaw_rate += (inst_yaw - state.yaw_rate) * ay;
            state.prev_yaw = cur_yaw;
            since_yaw = 0.0f;
        } else if (since_yaw > 0.14f) {
            state.yaw_rate *= std::exp(-dt / 0.08f);
            if (std::fabs(state.yaw_rate) < 1e-4f) state.yaw_rate = 0.0f;
        }
        state.smooth_body_pos = {
            state.smooth_body_pos.x + static_cast<double>(state.vel_world.x * dt),
            static_cast<double>(since_yaw),
            state.smooth_body_pos.z + static_cast<double>(state.vel_world.z * dt),
        };
        double err_x = f.body_pos.x - state.smooth_body_pos.x;
        double err_z = f.body_pos.z - state.smooth_body_pos.z;
        float pull = exp_alpha(18.0f, dt);
        state.smooth_body_pos.x += err_x * pull;
        state.smooth_body_pos.z += err_z * pull;
    }

    // Smooth blend on off-states and dynamic external weight changes.
    // Kiln accepts one pose for the creature. Finish the slowest requested fade
    // before releasing it, even if some other legs have already caught up.
    const bool fading_out = target_w < state.active_weight;
    float duration = 0.0f;
    for (int li = 0; li < nlegs; ++li) {
        const auto& t = rig.for_leg(li);
        duration = std::max(duration, fading_out ? t.blend_out_s : t.blend_in_s);
    }
    const float change = dt > 0 && duration > 1e-4f ? dt / duration : 1.0f;
    state.active_weight += std::clamp(target_w - state.active_weight, -change, change);
    state.prev_state_id = f.state_id;

    if (state.active_weight <= 1e-4f || (off_now && !f.has_previous)) {
        out.active = false;
        return out;
    }

    // Step 1: Read clip FK (and previous FK if has_previous) for every leg chain and update step phase.
    struct LegWork {
        bool valid = false;
        bool was_init = false;
        int count = 0;
        int ankle = 0;
        BodyTransform clip_xform[kMaxChainJoints] = {};
        BodyTransform prev_xform[kMaxChainJoints] = {};
        Quat rest_body_rot[kMaxChainJoints] = {};
        BodyTransform root_parent = {};
        bool has_prev_chain = false;
        Vec3 clip_foot_body = {};
        Vec3d clip_foot_world = {};
        double smooth_foot_x = 0.0;
        double smooth_foot_z = 0.0;
        float clip_lift = 0.0f;
        bool just_lifted = false;
        bool just_landed = false;
        float swing_u = 0.0f;
        Vec3d pred_land_world = {};
        Vec3 hinge_axes_par_loc[kMaxChainJoints] = {};
        Vec3 hinge_axes_body[kMaxChainJoints] = {};
    };
    LegWork work[kMaxLegs] = {};

    // Where a foot lands in a gait is learned from its last steps. A body that stands takes its steps on the spot: they land
    // where the clip has the foot, not a stride ahead, and teach the gait nothing.
    const float moving = std::max(smoothstep((std::hypot(state.vel_world.x, state.vel_world.z) - 0.1f) / 0.4f),
                                  smoothstep((std::fabs(state.yaw_rate) - 0.1f) / 0.4f));

    int valid_legs = 0;

    for (int li = 0; li < nlegs; ++li) {
        const LegConfig& lc = rig.legs[li];
        const LiveTuning& lt = rig.for_leg(li);
        LegState& ls = state.legs[li];
        LegWork& lw = work[li];
        if (lc.joint_count < 2 || lc.joint_count > kMaxChainJoints) continue;
        bool ok = true;
        for (int k = 0; k < lc.joint_count; ++k) {
            if (lc.joints[k] < 0 || lc.joints[k] >= joint_count) {
                ok = false;
                break;
            }
        }
        if (!ok) continue;

        // An off clip may take the feet anywhere. Restart phase detection
        // and collect fresh contacts when the clip hands the legs back.
        if (!off_now && !ls.initialized) ls = LegState{};
        lw.valid = true;
        lw.was_init = ls.initialized;
        ++valid_legs;
        lw.count = lc.joint_count;
        lw.ankle = std::clamp(static_cast<int>(lc.ankle_index), 1, lw.count - 1);

        int top_parent = joints[lc.joints[0]].parent;
        Quat rest_parent_rot = {0.0f, 0.0f, 0.0f, 1.0f};
        if (top_parent >= 0 && top_parent < joint_count) {
            lw.root_parent = compose_body(joints, joint_count, top_parent, 0);
            rest_parent_rot = compose_body(joints, joint_count, top_parent, 2).rot;
        }
        bool prev_ok = f.has_previous;
        BodyTransform prev_parent{};
        if (prev_ok && top_parent >= 0 && top_parent < joint_count) {
            prev_parent = compose_body(joints, joint_count, top_parent, 1);
        }
        for (int k = 0; k < lw.count; ++k) {
            const int jid = lc.joints[k];
            const Joint& jk = joints[jid];
            if (!validq(jk.rot) || !finite3(jk.pos) || !finite3(jk.scale)) return out;
            Quat jr_rest = validq(jk.rest) ? qnorm(jk.rest) : qnorm(jk.rot);
            if (k == 0 || jk.parent != lc.joints[k - 1]) {
                lw.clip_xform[k] = (k == 0)
                    ? BodyTransform{
                          add(lw.root_parent.pos, qrot(lw.root_parent.rot, mul3(lw.root_parent.scale, jk.pos))),
                          qnorm(qmul(lw.root_parent.rot, qnorm(jk.rot))),
                          mul3(lw.root_parent.scale, jk.scale)}
                    : compose_body(joints, joint_count, jid, 0);
                lw.rest_body_rot[k] = (k == 0)
                    ? qnorm(qmul(rest_parent_rot, jr_rest))
                    : compose_body(joints, joint_count, jid, 2).rot;
            } else {
                const BodyTransform& par = lw.clip_xform[k - 1];
                lw.clip_xform[k] = {
                    add(par.pos, qrot(par.rot, mul3(par.scale, jk.pos))),
                    qnorm(qmul(par.rot, qnorm(jk.rot))),
                    mul3(par.scale, jk.scale)};
                lw.rest_body_rot[k] = qnorm(qmul(lw.rest_body_rot[k - 1], jr_rest));
            }
            if (prev_ok) {
                if (!validq(jk.previous)) {
                    prev_ok = false;
                } else if (k == 0 || jk.parent != lc.joints[k - 1]) {
                    lw.prev_xform[k] = (k == 0)
                        ? BodyTransform{
                              add(prev_parent.pos, qrot(prev_parent.rot, mul3(prev_parent.scale, jk.pos))),
                              qnorm(qmul(prev_parent.rot, qnorm(jk.previous))),
                              mul3(prev_parent.scale, jk.scale)}
                        : compose_body(joints, joint_count, jid, 1);
                } else {
                    const BodyTransform& par = lw.prev_xform[k - 1];
                    lw.prev_xform[k] = {
                        add(par.pos, qrot(par.rot, mul3(par.scale, jk.pos))),
                        qnorm(qmul(par.rot, qnorm(jk.previous))),
                        mul3(par.scale, jk.scale)};
                }
            }
        }
        lw.has_prev_chain = prev_ok;
        if (off_now) {
            if (!prev_ok || !ls.land_valid) return out;
            ls.initialized = false;
            continue;
        }

        lw.clip_foot_body = (lc.sole_joint >= 0 && lc.sole_joint < joint_count)
            ? compose_body(joints, joint_count, lc.sole_joint, 0).pos
            : lw.clip_xform[lw.count - 1].pos;
        lw.clip_foot_world = body_to_world(f, lw.clip_foot_body);
        Vec3 clip_foot_rot_w = qrot(f.body_rot, mul3(lw.clip_foot_body, f.body_scale));
        lw.smooth_foot_x = state.smooth_body_pos.x + static_cast<double>(clip_foot_rot_w.x);
        lw.smooth_foot_z = state.smooth_body_pos.z + static_cast<double>(clip_foot_rot_w.z);

        if (!ls.initialized) {
            ls.initialized = true;
            ls.rest_foot_y = (lc.rest_foot_height_m > 1e-4f) ? lc.rest_foot_height_m : lw.clip_foot_body.y;
            ls.est_swing_dur_s = std::clamp(lt.plan_ahead_s, 0.15f, 1.0f);
            ls.planted = (lw.clip_foot_body.y - ls.rest_foot_y) <= lt.lift_threshold_m;
            ls.lift_world_x = lw.smooth_foot_x;
            ls.lift_world_z = lw.smooth_foot_z;
            ls.lift_world_y = static_cast<float>(f.body_pos.y);
            ls.planted_world = {lw.smooth_foot_x, f.body_pos.y, lw.smooth_foot_z};
            ls.land_world = {lw.smooth_foot_x, f.body_pos.y, lw.smooth_foot_z};
            ls.est_land_body_x = lw.clip_foot_body.x;
            ls.est_land_body_z = lw.clip_xform[0].pos.z + (lc.pair_group == 0 ? 0.50f : 0.45f);
            ls.smooth_ground_y = 0.0f;  // Time since the last measured contact (s).
            ls.has_smooth_ground = false;
        } else if (lc.rest_foot_height_m <= 1e-4f && lw.clip_foot_body.y < ls.rest_foot_y) {
            ls.rest_foot_y = lw.clip_foot_body.y;
        }

        lw.clip_lift = std::max(0.0f, lw.clip_foot_body.y - ls.rest_foot_y);

        // Stance / swing transitions from clip foot height alone (zero clip-time dependency).
        if (ls.planted) {
            if (lw.clip_lift > lt.lift_threshold_m) {
                // Capture actual applied stance XZ offset cleanly into planted_world relative to lift_world
                // using smooth_body_pos so 30 Hz packet steps never induce hip/thigh sawtooth.
                double ox = 0.0;
                double oz = 0.0;
                if (ls.planted_valid) {
                    float raw_dy_st = static_cast<float>(ls.planted_world.y) + lw.clip_foot_body.y * f.body_scale.y
                                      - static_cast<float>(lw.clip_foot_world.y);
                    float tilt_st = std::hypot(ls.planted_normal.x, ls.planted_normal.z);
                    float uneven_st = std::max(
                        smoothstep((std::fabs(raw_dy_st) - lt.level_deadzone_m) / 0.05f),
                        smoothstep((tilt_st - 0.015f) / 0.08f));
                    double px = ls.planted_world.x - lw.smooth_foot_x;
                    double pz = ls.planted_world.z - lw.smooth_foot_z;
                    double pl = std::hypot(px, pz);
                    if (pl > static_cast<double>(lt.max_stance_pull_m)) {
                        double sc = static_cast<double>(lt.max_stance_pull_m) / pl;
                        px *= sc;
                        pz *= sc;
                    }
                    double lock_k = static_cast<double>(lt.stance_xz_lock * uneven_st * state.active_weight);
                    ox = px * lock_k;
                    oz = pz * lock_k;
                }
                ls.planted = false;
                lw.just_lifted = true;
                ls.has_smooth_ground = false;  // Next Hit on this swing snaps XZ and Y atomically.
                ls.swing_time_s = 0.0f;
                ls.cur_swing_peak_m = lw.clip_lift;
                ls.max_mid_ground_y = -1e6f;
                ls.has_mid_ground = false;
                ls.probe_step = 0;
                ls.lift_world_x = lw.smooth_foot_x;
                ls.lift_world_z = lw.smooth_foot_z;
                ls.lift_world_y = ls.planted_valid
                    ? static_cast<float>(ls.planted_world.y)
                    : static_cast<float>(f.body_pos.y);
                // Store lift-off XZ anchor offset as planted_world.xz - lift_world.xz.
                ls.planted_world.x = lw.smooth_foot_x + ox;
                ls.planted_world.z = lw.smooth_foot_z + oz;
            }
        } else {
            ls.swing_time_s += dt;
            if (lw.clip_lift > ls.cur_swing_peak_m) ls.cur_swing_peak_m = lw.clip_lift;
            if (lw.clip_lift <= lt.land_threshold_m && ls.swing_time_s > 0.06f) {
                ls.planted = true;
                lw.just_landed = true;
                if (ls.swing_time_s >= 0.12f && ls.swing_time_s <= 1.2f) {
                    ls.est_swing_dur_s += (ls.swing_time_s - ls.est_swing_dur_s) * 0.35f;
                }
                if (ls.cur_swing_peak_m > 0.04f) {
                    ls.clip_peak_lift_m += (ls.cur_swing_peak_m - ls.clip_peak_lift_m) * 0.35f;
                }
                if (!ls.has_land_body_xz && moving > 0.0f) {
                    ls.est_land_body_x = lw.clip_foot_body.x;
                    ls.est_land_body_z = lw.clip_foot_body.z;
                    ls.has_land_body_xz = true;
                } else {
                    ls.est_land_body_x += (lw.clip_foot_body.x - ls.est_land_body_x) * 0.45f * moving;
                    ls.est_land_body_z += (lw.clip_foot_body.z - ls.est_land_body_z) * 0.45f * moving;
                }
                ls.planted_world.x = lw.smooth_foot_x;
                ls.planted_world.z = lw.smooth_foot_z;
                if (ls.land_valid) {
                    ls.planted_world.y = ls.land_world.y;
                    ls.planted_normal = ls.land_normal;
                    ls.planted_valid = true;
                } else {
                    ls.planted_world.y = lw.clip_foot_world.y - static_cast<double>(ls.rest_foot_y * f.body_scale.y);
                    ls.planted_normal = {0.0f, 1.0f, 0.0f};
                    ls.planted_valid = false;
                }
            }
        }

        lw.swing_u = ls.planted ? 0.0f : std::clamp(ls.swing_time_s / std::max(ls.est_swing_dur_s, 0.15f), 0.0f, 1.0f);

        // Predict world landing XZ using smoothed velocity and yaw rate.
        const float t_rem = ls.planted ? 0.0f : std::max(0.0f, ls.est_swing_dur_s - ls.swing_time_s);
        const float pred_yaw = cur_yaw + state.yaw_rate * t_rem;
        const float cy = std::cos(pred_yaw);
        const float sy = std::sin(pred_yaw);
        const float ahead = ls.planted ? 0.0f : moving;
        const float lx = std::lerp(lw.clip_foot_body.x, ls.est_land_body_x, ahead) * f.body_scale.x;
        const float lz = std::lerp(lw.clip_foot_body.z, ls.est_land_body_z, ahead) * f.body_scale.z;
        const double pred_bx = state.smooth_body_pos.x + static_cast<double>(state.vel_world.x * t_rem);
        const double pred_bz = state.smooth_body_pos.z + static_cast<double>(state.vel_world.z * t_rem);
        lw.pred_land_world = {
            pred_bx + static_cast<double>(lx * cy + lz * sy),
            f.body_pos.y,
            pred_bz + static_cast<double>(-lx * sy + lz * cy),
        };
    }

    if (valid_legs != nlegs) {
        out.active = false;
        return out;
    }

    // Step 2. A landing ray covers both the body-level search and the
    // projected surface. Spend the budget on new steps before routine refreshes.
    struct Probe {
        double x, z, low, high, top, bottom;
        Vec3 high_normal;
        GroundSample hit;
        bool locked, sampled;
    };
    Probe probes[kMaxLegs]{};
    bool leg_on_clip_fallback[kMaxLegs]{};
    const double body_y = f.body_pos.y;
    auto cast_ray = [&](double x, double z, double top, double bottom) -> GroundSample {
        if (!query || out.rays_used >= kMaxRaysPerFrame || top <= bottom) return {};
        ++out.rays_used;
        GroundSample hit = query(query_ctx, x, top, z, static_cast<float>(std::min(100.0, top - bottom)));
        if (hit.status == GroundStatus::Hit) {
            if (!std::isfinite(hit.y) || !finite3(hit.normal)) return {};
            hit.normal = norm_or(hit.normal, {0, 1, 0});
            if (hit.normal.y < 0) hit.normal = mul(hit.normal, -1.0f);
        }
        return hit;
    };

    // Use only contacts measured before this frame. A leg with its own ground
    // uses its own plane; other planted legs contribute only their slope grade
    // around body_y so a ledge under one leg never widens another leg's band.
    auto include_plane = [&](Probe& p, const LegState& source, bool slope_only) {
        if (!source.land_valid) return;
        const Vec3& n = source.land_normal;
        double y = slope_only ? body_y : source.land_world.y;
        const double sx = slope_only ? f.body_pos.x : source.land_world.x;
        const double sz = slope_only ? f.body_pos.z : source.land_world.z;
        if (n.y > 0.5f) {
            y -= ((p.x - sx) * n.x + (p.z - sz) * n.z) / n.y;
        }
        y = std::clamp(y, body_y - 20.0, body_y + 20.0);
        p.low = std::min(p.low, y);
        if (y > p.high) {
            p.high = y;
            p.high_normal = n;
        }
    };
    auto in_band = [](const Probe& p, const GroundSample& hit, const LiveTuning& lt) {
        return hit.status == GroundStatus::Hit &&
               hit.y >= p.low - lt.max_ground_delta_m - 1e-5 &&
               hit.y <= p.high + lt.max_ground_delta_m + 1e-5;
    };
    // A surface lower than ~75% of this leg's standing hip height (capped below
    // a 1.05 m low roof on tall mounts) is a walkable step/platform, not a roof.
    auto roof_up = [&](int li) -> double {
        const auto& lt = rig.for_leg(li);
        const float hip_h = std::max(0.0f, (work[li].clip_xform[0].pos.y - state.legs[li].rest_foot_y) * f.body_scale.y);
        return static_cast<double>(std::max(lt.max_target_up_m, std::min(0.75f * hip_h, 0.98f * f.body_scale.y)));
    };

    // Prepare all search intervals before changing any contact history.
    for (int li = 0; !off_now && li < nlegs; ++li) {
        const auto& ls = state.legs[li];
        const auto& lw = work[li];
        const auto& lt = rig.for_leg(li);
        auto& p = probes[li];
        const float lock_limit_s = std::max(ls.est_swing_dur_s, lt.plan_ahead_s) + 0.5f;
        const double lock_dist = std::hypot(ls.land_world.x - f.body_pos.x, ls.land_world.z - f.body_pos.z);
        // A creature that brakes late in a step does not get as far as the locked spot. On a slope the foot would hang over
        // ground it never reaches, until after the stop. Behind the prediction the spot stays: the clip is only late.
        const double stride_x = ls.land_world.x - ls.lift_world_x, stride_z = ls.land_world.z - ls.lift_world_z;
        const double beyond = (ls.land_world.x - lw.pred_land_world.x) * stride_x + (ls.land_world.z - lw.pred_land_world.z) * stride_z;
        p.locked = !ls.planted && ls.land_valid && ls.has_smooth_ground &&
                   lw.swing_u >= lt.lock_phase && ls.swing_time_s <= lock_limit_s && lock_dist <= 5.5 &&
                   beyond <= 0.2 * std::hypot(stride_x, stride_z);
        const Vec3d& point = ls.planted ? lw.clip_foot_world : (p.locked ? ls.land_world : lw.pred_land_world);
        p.x = std::clamp(point.x, f.body_pos.x - 90.0, f.body_pos.x + 90.0);
        p.z = std::clamp(point.z, f.body_pos.z - 90.0, f.body_pos.z + 90.0);
        p.low = p.high = body_y;
        p.high_normal = {0.0f, 1.0f, 0.0f};
        if (ls.land_valid) include_plane(p, ls, false);
        for (int j = 0; j < nlegs; ++j) {
            if (j != li && state.legs[j].planted) include_plane(p, state.legs[j], true);
        }
        p.bottom = p.low + lt.ray_start_above_m - lt.ray_max_down_m;
    }
    auto spare = [&]() { return !off_now && out.rays_used < kMaxRaysPerFrame; };
    auto next_leg = [&](int k) { return (state.rr_cursor + k) % nlegs; };
    // The slope this creature is climbing is no roof: the hit lies on the plane of the leg's
    // own last ground, and that plane runs on down to the ground under the body. Looking
    // below it again every frame would cost each leg a second ray on every long climb.
    auto on_own_slope = [&](int li) {
        const auto& ls = state.legs[li];
        const auto& p = probes[li];
        const Vec3& n = ls.land_normal;
        if (!ls.land_valid || n.y < 0.5f || dot(p.hit.normal, n) < 0.99f) return false;
        auto plane_y = [&](double x, double z) {
            return ls.land_world.y - ((x - ls.land_world.x) * n.x + (z - ls.land_world.z) * n.z) / n.y;
        };
        return std::fabs(p.hit.y - plane_y(p.x, p.z)) < 0.10 &&
               std::fabs(plane_y(f.body_pos.x, f.body_pos.z) - body_y) < 0.5 * roof_up(li);
    };
    // Every main ray resolves potential roofs immediately before anything uses it:
    //  1. hit <= body_y + roof_up, or on the slope being climbed: ground.
    //  2. Otherwise cast below: if no ray left, defer (never accept unchecked roof).
    //  3. Below in band: prefer the surface nearer expected ground (continuing slope
    //     at p.high when normal matches, or floor near body_y).
    //  4. Below Miss -> solid hill; below Unknown -> keep only near p.high.
    // A solid over the body (a mount's rider) moves with it over the feet. A ray that starts in
    // one hits it right at its start: that is no surface, whatever lies below. So the look below
    // starts at the highest place this foot could stand on, under the rider and not 2 cm under
    // the hit, still in the rider.
    // The main ray. Returns true when its hit still needs the look below before it counts.
    auto at_start = [](const GroundSample& hit, double top) {
        return hit.status == GroundStatus::Hit && hit.y > top - 0.005;
    };
    auto look_down = [&](int li) {
        auto& p = probes[li];
        p.top = p.high + rig.for_leg(li).ray_start_above_m;
        p.hit = cast_ray(p.x, p.z, p.top, p.bottom);
        p.sampled = true;
        return p.hit.status == GroundStatus::Hit && p.hit.y > body_y + roof_up(li) && !on_own_slope(li);
    };
    auto look_below = [&](int li) {
        auto& p = probes[li];
        const auto& lt = rig.for_leg(li);
        const double ru = roof_up(li);
        if (!spare()) {
            p.hit = {};
            return;
        }
        const double under = std::min(p.hit.y - 0.02, p.high + ru);
        const GroundSample below = cast_ray(p.x, p.z, under, p.bottom);
        if (at_start(below, under)) {
            p.hit = {};
        } else if (at_start(p.hit, p.top)) {
            p.hit = in_band(p, below, lt) ? below : GroundSample{};
        } else if (in_band(p, below, lt)) {
            const bool on_slope = p.high > body_y + ru &&
                                  (dot(p.hit.normal, p.high_normal) > 0.992f || below.y < body_y - ru);
            const double d_top = on_slope
                ? std::min(std::fabs(p.hit.y - body_y), std::fabs(p.hit.y - p.high))
                : std::fabs(p.hit.y - body_y);
            const double d_bot = on_slope
                ? std::min(std::fabs(below.y - body_y), std::fabs(below.y - p.high))
                : std::fabs(below.y - body_y);
            if (d_bot + 1e-4 < d_top) p.hit = below;
        } else if (below.status == GroundStatus::Unknown &&
                   std::fabs(p.hit.y - p.high) > lt.max_target_up_m) {
            p.hit = {};
        }
    };
    auto measure = [&](int li) {
        if (look_down(li)) look_below(li);
    };

    // Nothing is known yet. As soon as one look below has found no ground, the other legs get
    // their main rays before anybody looks twice again. An idle frame keeps no state, so a
    // start that spends every ray on the same few hopeless legs would do so forever.
    bool any_ground = false;
    for (int li = 0; li < nlegs; ++li) any_ground = any_ground || state.legs[li].land_valid;
    if (!any_ground) {
        bool waiting[kMaxLegs]{};
        bool worth_it = true;
        for (int k = 0; k < nlegs && spare(); ++k) {
            const int li = next_leg(k);
            waiting[li] = look_down(li);
            if (!waiting[li] || !worth_it) continue;
            waiting[li] = false;
            look_below(li);
            worth_it = in_band(probes[li], probes[li].hit, rig.for_leg(li));
        }
        for (int k = 0; k < nlegs; ++k) {
            const int li = next_leg(k);
            if (waiting[li]) look_below(li);
        }
    }

    // A standing leg that has not seen its ground for a tenth of a second looks first.
    // Lifted legs can take two rays a frame each on steep ground (the ground, then the look
    // for a roof), and four of them would leave the standing legs of eight without any.
    for (int k = 0; k < nlegs && spare(); ++k) {
        const int li = next_leg(k);
        const auto& ls = state.legs[li];
        if (!probes[li].sampled && ls.planted && ls.land_valid && ls.smooth_ground_y > 0.09f) measure(li);
    }

    // 2a. New and moving landings, including first contact after a reset.
    // Prioritize legs without a fresh contact so 8-leg climbs alternate every frame.
    auto needs_2a = [&](int li) {
        return !work[li].was_init || work[li].just_landed ||
               (!state.legs[li].planted && !probes[li].locked);
    };
    for (int pass = 0; pass < 2 && spare(); ++pass) {
        for (int k = 0; k < nlegs && spare(); ++k) {
            const int li = next_leg(k);
            if (probes[li].sampled || !needs_2a(li)) continue;
            const bool stale = !work[li].was_init || !state.legs[li].land_valid ||
                               state.legs[li].smooth_ground_y > 0.0f;
            if ((pass == 0) == stale) measure(li);
        }
    }

    // 2b. Check clearance early, before locked feet can spend the budget.
    // One point per swinging leg per pass, rotating the first leg each frame.
    auto clearance = [&]() {
        static constexpr float fraction[3] = {0.30f, 0.55f, 0.75f};
        for (int k = 0; k < nlegs && spare(); ++k) {
            const int li = next_leg(k);
            auto& ls = state.legs[li];
            const auto& p = probes[li];
            const auto& lt = rig.for_leg(li);
            if (ls.planted || p.locked || !p.sampled || !in_band(p, p.hit, lt) ||
                ls.probe_step >= 3 || work[li].swing_u >= 0.45f) continue;
            const float u = fraction[ls.probe_step++];
            const double x = ls.lift_world_x + (p.x - ls.lift_world_x) * u;
            const double z = ls.lift_world_z + (p.z - ls.lift_world_z) * u;
            const double y = ls.lift_world_y + (p.hit.y - ls.lift_world_y) * u;
            // What is higher than a step never counts here, so the ray starts there, under the rider too.
            const double top = std::max(body_y, y) + std::min<double>(lt.ray_start_above_m, roof_up(li));
            const auto hit = cast_ray(x, z, top, std::min(body_y, y) + lt.ray_start_above_m - lt.ray_max_down_m);
            if (hit.status == GroundStatus::Hit && !at_start(hit, top) &&
                std::fabs(hit.y - y) <= lt.max_ground_delta_m && (!ls.has_mid_ground || hit.y > ls.max_mid_ground_y)) {
                ls.max_mid_ground_y = hit.y;
                ls.has_mid_ground = true;
            }
        }
    };
    clearance();

    // 2c. Reacquire lost or aging support, then confirm locked swings and
    // refresh planted contacts with the remaining rays.
    for (int k = 0; k < nlegs && spare(); ++k) {
        const int li = next_leg(k);
        const auto& ls = state.legs[li];
        if (!probes[li].sampled && (!ls.land_valid || ls.smooth_ground_y > 0.0f)) measure(li);
    }
    for (int k = 0; k < nlegs && spare(); ++k) {
        const int li = next_leg(k);
        if (!probes[li].sampled) measure(li);
    }
    clearance();
    clearance();
    state.rr_cursor = static_cast<uint8_t>((state.rr_cursor + 1) % nlegs);

    // 2d. A Miss immediately withdraws the published contact. The pose may
    // coast on the last measured support for the same grace time as Unknown.
    // An expired or cold-unsupported leg stays on its clip while neighbours work.
    bool supported = false;
    for (int li = 0; !off_now && li < nlegs; ++li) {
        auto& ls = state.legs[li];
        const auto& lw = work[li];
        const auto& lt = rig.for_leg(li);
        const auto& p = probes[li];
        const auto& hit = p.hit;
        if (!in_band(p, hit, lt)) {
            if (hit.status == GroundStatus::Miss) ls.land_valid = false;
            ls.smooth_ground_y += dt > 0.0f ? dt : 1.0f / 60.0f;
            if (!lw.was_init || ls.smooth_ground_y > kUnknownTimeoutS + 1e-6f) {
                ls.smooth_ground_y = kUnknownTimeoutS + 0.01f;
                ls.land_valid = ls.planted_valid = ls.has_smooth_ground = false;
                ls.land_world = {lw.clip_foot_world.x, body_y, lw.clip_foot_world.z};
                ls.land_normal = {0, 1, 0};
                leg_on_clip_fallback[li] = true;
            } else {
                supported = true;
            }
            continue;
        }
        supported = true;
        ls.smooth_ground_y = 0.0f;
        if (ls.planted) {
            if (!ls.planted_valid || !ls.land_valid || lw.just_landed) {
                ls.planted_world = {lw.smooth_foot_x, hit.y, lw.smooth_foot_z};
                ls.planted_normal = hit.normal;
            } else {
                const float a = exp_alpha(lt.stance_ground_rate, dt);
                ls.planted_world.y += (hit.y - ls.planted_world.y) * a;
                ls.planted_normal = norm_or(add(ls.planted_normal, mul(sub(hit.normal, ls.planted_normal), a)), {0, 1, 0});
            }
            ls.planted_valid = true;
            ls.land_world = {p.x, hit.y, p.z};
            ls.land_normal = hit.normal;
        } else if (!p.locked) {
            // Publish a single consistent first contact. The existing vertical
            // filter and the angular limits below move the actual foot to it.
            const float fade = (lt.lock_phase > 1e-5f && lw.swing_u < lt.lock_phase)
                ? std::max(0.0f, 1.0f - lw.swing_u / lt.lock_phase) : 1.0f;
            const float a = ls.land_valid && ls.has_smooth_ground ? exp_alpha(lt.target_smooth_rate * fade, dt) : 1.0f;
            // When the spot moves on, its height moves along the ground. Only what the ground has more than that is eased.
            double y = ls.land_world.y;
            if (ls.land_normal.y > 0.5f)
                y -= ((p.x - ls.land_world.x) * ls.land_normal.x + (p.z - ls.land_world.z) * ls.land_normal.z) / ls.land_normal.y;
            ls.land_world = {p.x, y + (hit.y - y) * a, p.z};
            ls.land_normal = norm_or(add(ls.land_normal, mul(sub(hit.normal, ls.land_normal), a)), {0, 1, 0});
            ls.has_smooth_ground = true;
        }
        ls.land_valid = true;
    }
    if (!off_now && !supported) return out;


    out.active = true;

    // Step 3: Solve each leg's target trajectory and anatomical coupled hinges.
    uint8_t max_pair_group = 0;
    for (int li = 0; li < nlegs; ++li) {
        if (work[li].valid && rig.legs[li].pair_group > max_pair_group) {
            max_pair_group = rig.legs[li].pair_group;
        }
    }
    float fore_y_sum = 0.0f, fore_z_sum = 0.0f;
    int fore_n = 0;
    float hind_y_sum = 0.0f, hind_z_sum = 0.0f;
    int hind_n = 0;
    float leg_land_dy[kMaxLegs] = {};
    float leg_land_x[kMaxLegs] = {};
    float leg_land_z[kMaxLegs] = {};
    bool leg_in_plan[kMaxLegs] = {};

    for (int li = 0; li < nlegs; ++li) {
        const LegConfig& lc = rig.legs[li];
        const LiveTuning& lt = rig.for_leg(li);
        LegState& ls = state.legs[li];
        LegWork& lw = work[li];
        LegOutput& lo = out.legs[li];
        if (!lw.valid) continue;

        lo.planted = !off_now && ls.planted;
        lo.swing_phase = lw.swing_u;
        lo.land_valid = ls.land_valid;
        lo.land_world = ls.land_world;
        lo.land_normal = norm_or(ls.land_normal, {0.0f, 1.0f, 0.0f});
        lo.land_dy = static_cast<float>(ls.land_world.y - f.body_pos.y);

        if (!off_now && ls.land_valid && !leg_on_clip_fallback[li]) {
            Vec3 land_b = world_to_body(f, ls.land_world);
            leg_land_dy[li] = lo.land_dy;
            leg_land_x[li] = land_b.x;
            leg_land_z[li] = land_b.z;
            leg_in_plan[li] = true;
            // Symmetric fore/hind split across 2..8 legs: 0 vs 1 for 4-leg mounts, 0,1 vs 2,3 for 8-leg mounts.
            const bool is_fore = (static_cast<int>(lc.pair_group) * 2 < static_cast<int>(max_pair_group)) ||
                                 (static_cast<int>(lc.pair_group) * 2 == static_cast<int>(max_pair_group) && land_b.z >= 0.0f);
            if (is_fore) {
                fore_y_sum += lo.land_dy;
                fore_z_sum += land_b.z;
                ++fore_n;
            } else {
                hind_y_sum += lo.land_dy;
                hind_z_sum += land_b.z;
                ++hind_n;
            }
        }

        // Compute parent-carried hinge axes and clip bend angles for ALL interior joints 1..count-2.
        // Each fixed unit rest-space axis hl.axis is converted once into parent (k-1)'s local frame
        // via rest_body_rot[k-1], so it rides rigidly with the joint above it across turns, slopes,
        // and sprawling ball-hip yaw/roll (invariant under 3D hip aim and during transitions!).
        const Vec3 hip_body = lw.clip_xform[0].pos;
        const Vec3 clip_ankle_body = lw.clip_xform[lw.ankle].pos;
        // Fallback only if a legacy caller leaves hl.axis zero-length.
        Vec3 radial_horiz = sub(lw.clip_xform[1].pos, hip_body);
        radial_horiz.y = 0.0f;
        if (len_sq(radial_horiz) < 0.0025f) {
            radial_horiz = sub(clip_ankle_body, hip_body);
            radial_horiz.y = 0.0f;
        }
        Vec3 fallback_axis = norm_or(cross({0.0f, 1.0f, 0.0f}, radial_horiz), {-1.0f, 0.0f, 0.0f});

        float clip_ang_deg[kMaxChainJoints] = {};
        float prev_ang_deg[kMaxChainJoints] = {};
        float eff_weight[kMaxChainJoints] = {};
        bool has_fold_dof = false;
        bool clip_violates_limit = false;

        // Clip contact can change in one frame. Accumulate stance load in planted_age_s
        // across both lift-off and touchdown edges, bounded by the available distal angular speed.
        const float load_span = std::max(lt.stance_release_phase * lt.plan_ahead_s, 0.001f);
        const float distal_w = (lw.ankle >= 3) ? lc.hinges[2].fold_weight : 0.0f;
        const float load_swing_deg = std::fabs(ls.prev_fold_s * distal_w * (1.0f - lc.stance_distal_fold_scale));
        const float load_rate = std::min(1.0f, lt.max_fold_deg_per_s * load_span / std::max(load_swing_deg, 0.001f));
        if (!lw.was_init) ls.planted_age_s = ls.planted ? load_span : 0.0f;
        ls.planted_age_s = std::clamp(ls.planted_age_s + (ls.planted ? dt : -dt) * load_rate, 0.0f, load_span);
        const float load_f = ls.planted_age_s / load_span;

        const auto in_reach = [&](float d) noexcept {
            return d + 0.0005f >= lc.min_reach_m && (lc.max_reach_m <= 0.0f || d <= lc.max_reach_m + 0.0005f);
        };
        const float clip_reach_m = len(sub(clip_ankle_body, hip_body));
        if (!in_reach(clip_reach_m)) {
            clip_violates_limit = true;
        }

        for (int k = 1; k <= lw.count - 2; ++k) {
            const HingeLimit& hl = lc.hinges[k];
            Vec3 ax_rest = (len_sq(hl.axis) > 0.25f) ? norm_or(hl.axis, {-1.0f, 0.0f, 0.0f}) : fallback_axis;
            // Express rest-space axis in parent (k-1)'s local frame and carry it with parent (k-1).
            Vec3 ax_par_loc = norm_or(qrot(qconj(lw.rest_body_rot[k - 1]), ax_rest), {0.0f, 0.0f, 1.0f});
            lw.hinge_axes_par_loc[k] = ax_par_loc;
            Vec3 ax_clip = norm_or(qrot(lw.clip_xform[k - 1].rot, ax_par_loc), ax_rest);
            lw.hinge_axes_body[k] = ax_clip;

            Vec3 seg_in = sub(lw.clip_xform[k].pos, lw.clip_xform[k - 1].pos);
            Vec3 seg_out = sub(lw.clip_xform[k + 1].pos, lw.clip_xform[k].pos);
            clip_ang_deg[k] = signed_planar_angle_deg(seg_in, seg_out, ax_clip);
            float lo_lim = std::min(hl.min_deg, hl.max_deg);
            float hi_lim = std::max(hl.min_deg, hl.max_deg);
            if (clip_ang_deg[k] < lo_lim - 1e-3f || clip_ang_deg[k] > hi_lim + 1e-3f) {
                clip_violates_limit = true;
            }
            if (lw.has_prev_chain) {
                Vec3 ax_prev = norm_or(qrot(lw.prev_xform[k - 1].rot, ax_par_loc), ax_rest);
                Vec3 p_in = sub(lw.prev_xform[k].pos, lw.prev_xform[k - 1].pos);
                Vec3 p_out = sub(lw.prev_xform[k + 1].pos, lw.prev_xform[k].pos);
                prev_ang_deg[k] = signed_planar_angle_deg(p_in, p_out, ax_prev);
            }
            if (k < lw.ankle) {
                float w = hl.fold_weight;
                if (k == 2 && lw.ankle >= 3) {
                    float dsc = 1.0f + (lc.stance_distal_fold_scale - 1.0f) * load_f;
                    w *= dsc;
                }
                eff_weight[k] = w;
                if (std::fabs(w) > 1e-4f) has_fold_dof = true;
            }
        }

        if (off_now) {
            const float part = (prev_active_weight > 1e-6f)
                ? std::clamp(1.0f - state.active_weight / prev_active_weight, 0.0f, 1.0f)
                : 1.0f;
            const int last = std::max(lw.ankle, lw.count - 2);
            for (int k = 0; k <= last; ++k) {
                Joint& j = joints[lc.joints[k]];
                Quat q = qslerp(j.previous, j.rot, part);
                if (k == 0) {
                    float hip_lim = (lc.max_hip_swing_deg > 0.05f ? lc.max_hip_swing_deg - 0.02f : lc.max_hip_swing_deg) * kDegToRad;
                    q = qmul(qclamp_angle(qmul(q, qconj(j.rot)), hip_lim), j.rot);
                } else if (k + 1 < lw.count) {
                    const auto& lim = lc.hinges[k];
                    Vec3 axis = lw.hinge_axes_par_loc[k];
                    Vec3 incoming = mul3(lw.clip_xform[k - 1].scale, j.pos);
                    Vec3 outgoing = qrot(q, mul3(lw.clip_xform[k].scale, joints[lc.joints[k + 1]].pos));
                    float a = signed_planar_angle_deg(incoming, outgoing, axis);
                    float lo = std::min(lim.min_deg, lim.max_deg);
                    float hi = std::max(lim.min_deg, lim.max_deg);
                    float eps = std::min(0.005f, 0.25f * (hi - lo));
                    float safe = std::clamp(a, lo + eps, hi - eps);
                    q = qmul(qaxis_angle(axis, (safe - a) * kDegToRad), q);
                }
                j.rot = qnorm(q);
            }
            continue;
        }

        // Determine desired world foot position, ground normal, and continuous slope_blend.
        const float sole_h_world = ls.rest_foot_y * f.body_scale.y;
        // A blended clip can dip below its measured rest height. Keep that signed
        // offset so flat ground does not create artificial lift or stance pull.
        const float clip_lift_world = (lw.clip_foot_body.y - ls.rest_foot_y) * f.body_scale.y;

        Vec3d target_foot_world = lw.clip_foot_world;
        Vec3 target_normal = {0.0f, 1.0f, 0.0f};
        float slope_blend = 0.0f;

        if (!leg_on_clip_fallback[li] && ls.planted && ls.planted_valid) {
            float desired_y = static_cast<float>(ls.planted_world.y) + sole_h_world + clip_lift_world;
            float raw_dy = desired_y - static_cast<float>(lw.clip_foot_world.y);
            float tilt_sin = std::hypot(ls.planted_normal.x, ls.planted_normal.z);
            float uneven = std::max(
                smoothstep((std::fabs(raw_dy) - lt.level_deadzone_m) / 0.05f),
                smoothstep((tilt_sin - 0.015f) / 0.08f));

            if (uneven < 1e-4f) {
                desired_y = static_cast<float>(lw.clip_foot_world.y);
                target_normal = {0.0f, 1.0f, 0.0f};
                slope_blend = 0.0f;
                // Keep planted_world.xz synced on flat ground so lift-off never pulls XZ.
                ls.planted_world.x = lw.smooth_foot_x;
                ls.planted_world.z = lw.smooth_foot_z;
            } else {
                target_normal = ls.planted_normal;
                // Keep slope_blend continuous across lift-off (swing fades it smoothly over u in [0..0.35]).
                slope_blend = uneven;

                float xz_lock = lt.stance_xz_lock * uneven * state.active_weight;
                double pull_x = ls.planted_world.x - lw.smooth_foot_x;
                double pull_z = ls.planted_world.z - lw.smooth_foot_z;
                double pull_len = std::hypot(pull_x, pull_z);
                if (pull_len > static_cast<double>(lt.max_stance_pull_m)) {
                    double sc = static_cast<double>(lt.max_stance_pull_m) / pull_len;
                    pull_x *= sc;
                    pull_z *= sc;
                    ls.planted_world.x = lw.smooth_foot_x + pull_x;
                    ls.planted_world.z = lw.smooth_foot_z + pull_z;
                }
                target_foot_world.x = lw.clip_foot_world.x + pull_x * static_cast<double>(xz_lock);
                target_foot_world.z = lw.clip_foot_world.z + pull_z * static_cast<double>(xz_lock);
            }
            target_foot_world.y = static_cast<double>(desired_y);
        } else if (!leg_on_clip_fallback[li] && !ls.planted) {
            const float u = lw.swing_u;
            const float arc_sm = std::clamp(lt.swing_arc_smooth, 0.0f, 1.0f);
            const float arc_u = (1.0f - arc_sm) * u + arc_sm * smoothstep(u);
            const float y_base = ls.lift_world_y + (static_cast<float>(ls.land_world.y) - ls.lift_world_y) * arc_u;
            float extra_clear = 0.0f;
            if (ls.has_mid_ground) {
                float mid_base = 0.5f * (ls.lift_world_y + static_cast<float>(ls.land_world.y));
                float clip_peak_w = std::max(ls.clip_peak_lift_m, 0.14f) * f.body_scale.y;
                float need = (ls.max_mid_ground_y + lt.swing_clearance_m) - (mid_base + clip_peak_w);
                if (need > 0.0f) {
                    extra_clear = std::min(need, lt.max_extra_lift_m);
                }
            }
            float sin_u = std::sin(kPi * u);
            // When stepping up onto a steep bump, gently taper redundant flat-ground clip lift
            // (still guaranteeing swing_clearance_m above any mid-swing obstacle) so legs don't
            // tuck horizontally under the chest over crests.
            float up_step = y_base - static_cast<float>(f.body_pos.y);
            float up_ref = std::max(0.25f, lt.max_target_up_m);
            float taper = std::clamp(lt.crest_lift_taper, 0.0f, 0.8f);
            float lift_scale = 1.0f - taper * smoothstep((up_step - 0.24f * up_ref) / (0.70f * up_ref));
            float desired_y = y_base + sole_h_world + clip_lift_world * lift_scale + extra_clear * (sin_u * sin_u);
            if (lift_scale < 0.999f && ls.has_mid_ground) {
                float min_clear = ls.max_mid_ground_y + lt.swing_clearance_m + sole_h_world;
                float floor_y = y_base + sole_h_world + std::max(0.0f, min_clear - (y_base + sole_h_world)) * (sin_u * sin_u);
                if (floor_y > desired_y) desired_y = floor_y;
            }
            float raw_dy = desired_y - static_cast<float>(lw.clip_foot_world.y);
            float tilt_sin = std::hypot(ls.land_normal.x, ls.land_normal.z);
            float uneven = std::max(
                smoothstep((std::fabs(raw_dy) - lt.level_deadzone_m) / 0.05f),
                smoothstep((tilt_sin - 0.015f) / 0.08f));
            if (uneven < 1e-4f && extra_clear < 1e-4f) {
                desired_y = static_cast<float>(lw.clip_foot_world.y);
                target_normal = {0.0f, 1.0f, 0.0f};
                slope_blend = 0.0f;
            } else {
                // Fade out lift-off stance alignment over first foot_align_phase of swing,
                // ease into landing slope over last foot_align_phase of swing.
                float align_p = std::clamp(lt.foot_align_phase, 1e-5f, 0.5f);
                float lift_slope_fade = 1.0f - smoothstep(u / align_p);
                float land_slope_fade = smoothstep((u - (1.0f - align_p)) / align_p);
                slope_blend = uneven * std::max(lift_slope_fade, land_slope_fade);
                if (lift_slope_fade > land_slope_fade && ls.planted_valid) {
                    target_normal = ls.planted_normal;
                } else {
                    target_normal = ls.land_normal;
                }
            }
            // Smoothly release the exact lift-off XZ offset stored in planted_world - lift_world.
            float rel_p = std::clamp(lt.stance_release_phase, 1e-5f, 0.5f);
            float lift_fade = 1.0f - smoothstep(u / rel_p);
            if (lift_fade > 1e-4f) {
                double ox = ls.planted_world.x - ls.lift_world_x;
                double oz = ls.planted_world.z - ls.lift_world_z;
                target_foot_world.x = lw.clip_foot_world.x + ox * static_cast<double>(lift_fade);
                target_foot_world.z = lw.clip_foot_world.z + oz * static_cast<double>(lift_fade);
            }
            target_foot_world.y = static_cast<double>(desired_y);
        }

        slope_blend *= std::clamp(lt.foot_slope_weight, 0.0f, 1.0f);

        // A real non-sprawling swinging leg stays gathered through mid-swing and opens toward
        // a lower target smoothly in the final stretch before touchdown, while keeping lift-off
        // continuous with any existing downward stance offset (no 1 -> 0 snap at u = 0).
        // Start opening earlier only when the landing itself is below the body (trough/descent),
        // never when climbing onto a higher landing where early opening fights touchdown flexion.
        // Sprawling legs step continuously toward y_base across the whole swing.
        float swing_open_w = 1.0f;
        if (!ls.planted && !lc.sprawling) {
            float rel_p = std::clamp(lt.stance_release_phase, 1e-5f, 0.5f);
            float lift_open = (1.0f - smoothstep(lw.swing_u / rel_p)) * smoothstep(-ls.smooth_y_err / 0.04f);
            float lock_p = std::clamp(lt.lock_phase, 0.0f, 0.95f);
            float lower_w = ls.land_valid
                ? smoothstep((static_cast<float>(f.body_pos.y - ls.land_world.y) - 0.02f) / 0.08f)
                : 0.0f;
            float early_start = std::clamp(lock_p * 0.72f, rel_p, 0.85f);
            float open_start = lock_p + (early_start - lock_p) * lower_w;
            float open_end = 1.0f - 0.05f * lower_w;
            float land_open = smoothstep((lw.swing_u - open_start) / std::max(open_end - open_start, 0.05f));
            swing_open_w = std::max(lift_open, land_open);
        }

        // Soft cap and filter vertical delta relative to clip foot.
        float y_err = static_cast<float>(target_foot_world.y - lw.clip_foot_world.y);
        if (!ls.planted && y_err < 0.0f) {
            y_err *= swing_open_w;
        }
        y_err = std::clamp(y_err, -std::max(0.0f, lt.max_target_down_m), std::max(0.0f, lt.max_target_up_m));
        y_err *= state.active_weight;
        if (dt > 0.0f) {
            float a = exp_alpha(std::max(0.0f, lt.foot_smooth_rate), dt);
            ls.smooth_y_err += (y_err - ls.smooth_y_err) * a;
        } else {
            ls.smooth_y_err = y_err;
        }
        target_foot_world.y = lw.clip_foot_world.y + static_cast<double>(ls.smooth_y_err);

        // Fast exact bypass on level ground ONLY when:
        //   - target matches clip,
        //   - solver state is settled at zero,
        //   - AND every interior joint of the clip is already within its hard limits!
        float total_pos_err = static_cast<float>(std::sqrt(
            (target_foot_world.x - lw.clip_foot_world.x) * (target_foot_world.x - lw.clip_foot_world.x) +
            (target_foot_world.y - lw.clip_foot_world.y) * (target_foot_world.y - lw.clip_foot_world.y) +
            (target_foot_world.z - lw.clip_foot_world.z) * (target_foot_world.z - lw.clip_foot_world.z)));
        if (!clip_violates_limit &&
            total_pos_err < 1e-4f && slope_blend < 1e-4f &&
            std::fabs(ls.prev_fold_s) < 1e-3f &&
            qangle(ls.prev_aim_delta, {0, 0, 0, 1}) < 1e-4f &&
            qangle(ls.prev_foot_delta, {0, 0, 0, 1}) < 1e-4f) {
            continue;
        }

        // Convert target foot position into body space.
        Vec3 target_foot_body = world_to_body(f, target_foot_world);

        // Compute desired ankle target in body space.
        Vec3 target_ankle_body = target_foot_body;
        if (lw.ankle < lw.count - 1 || (lc.sole_joint >= 0 && lc.sole_joint < joint_count)) {
            Vec3 hoof_offset_clip = sub(lw.clip_foot_body, lw.clip_xform[lw.ankle].pos);
            Vec3 normal_body = norm_or(qrot(qconj(f.body_rot), target_normal), {0.0f, 1.0f, 0.0f});
            float pitch_n = std::clamp(std::atan2(normal_body.z, std::max(0.2f, normal_body.y)),
                                       -lc.max_foot_pitch_deg * kDegToRad, lc.max_foot_pitch_deg * kDegToRad);
            float roll_n = std::clamp(std::atan2(-normal_body.x, std::max(0.2f, normal_body.y)),
                                      -lc.max_foot_roll_deg * kDegToRad, lc.max_foot_roll_deg * kDegToRad);
            Quat q_slope_off = qmul(qaxis_angle({1.0f, 0.0f, 0.0f}, pitch_n * slope_blend * state.active_weight),
                                    qaxis_angle({0.0f, 0.0f, 1.0f}, roll_n * slope_blend * state.active_weight));
            target_ankle_body = sub(target_foot_body, qrot(q_slope_off, hoof_offset_clip));
        }

        Vec3 want_vec = sub(target_ankle_body, hip_body);
        const float want_dist_raw = len(want_vec);

        float total_chain_len = 0.0f;
        for (int k = 0; k < lw.ankle; ++k) {
            total_chain_len += len(sub(lw.clip_xform[k + 1].pos, lw.clip_xform[k].pos));
        }

        // Exact non-saturated fold bracket [s_open_sat, s_fold_sat] so target_s never winds up past clamp!
        float s_open_sat = -140.0f;
        float s_fold_sat = 160.0f;
        if (has_fold_dof) {
            bool first_w = true;
            for (int k = 1; k < lw.ankle; ++k) {
                float w = eff_weight[k];
                if (std::fabs(w) <= 1e-4f) continue;
                const HingeLimit& hl = lc.hinges[k];
                float lo = std::min(hl.min_deg, hl.max_deg);
                float hi = std::max(hl.min_deg, hl.max_deg);
                float s_lo = (w > 0.0f) ? ((lo - clip_ang_deg[k]) / w) : ((hi - clip_ang_deg[k]) / w);
                float s_hi = (w > 0.0f) ? ((hi - clip_ang_deg[k]) / w) : ((lo - clip_ang_deg[k]) / w);
                if (first_w) {
                    s_open_sat = s_lo;
                    s_fold_sat = s_hi;
                    first_w = false;
                } else {
                    s_open_sat = std::min(s_open_sat, s_lo);
                    s_fold_sat = std::max(s_fold_sat, s_hi);
                }
            }
            float lim_s = std::clamp(lt.max_fold_delta_deg, 0.0f, 180.0f);
            s_open_sat = std::clamp(s_open_sat, -lim_s, lim_s);
            s_fold_sat = std::clamp(s_fold_sat, -lim_s, lim_s);
            if (s_open_sat > s_fold_sat) {
                float m = 0.5f * (s_open_sat + s_fold_sat);
                s_open_sat = s_fold_sat = m;
            }
        }

        // Precompute scaled child offsets for eval_fold.
        // Because each hinge axis is carried rigidly in parent (k-1)'s local frame (hinge_axes_par_loc[k]),
        // clip_ang_deg[k] is strictly invariant to ancestor rotations — zero atan2 needed inside bisection!
        Vec3 scaled_child_pos[kMaxChainJoints] = {};
        for (int k = 1; k <= lw.ankle; ++k) {
            scaled_child_pos[k] = mul3(lw.clip_xform[k - 1].scale, joints[lc.joints[k]].pos);
        }

        // Evaluate coupled fold for scalar `s`, strictly enforcing [min_deg, max_deg] on EVERY
        // interior joint 1..ankle-1 around its parent-carried hinge axis.
        auto eval_fold = [&](float s, Vec3 out_pos[kMaxChainJoints], Quat out_rot[kMaxChainJoints],
                             Quat out_local[kMaxChainJoints]) -> float {
            out_pos[0] = lw.clip_xform[0].pos;
            out_rot[0] = lw.clip_xform[0].rot;
            out_local[0] = qnorm(joints[lc.joints[0]].rot);

            for (int k = 1; k <= lw.ankle; ++k) {
                const Joint& jk = joints[lc.joints[k]];
                Quat q_loc = qnorm(jk.rot);
                out_pos[k] = add(out_pos[k - 1], qrot(out_rot[k - 1], scaled_child_pos[k]));

                if (k < lw.ankle) {
                    const HingeLimit& hl = lc.hinges[k];
                    float lo = std::min(hl.min_deg, hl.max_deg);
                    float hi = std::max(hl.min_deg, hl.max_deg);
                    float eps = std::min(0.005f, 0.25f * (hi - lo));
                    float desired_deg = (std::fabs(eff_weight[k]) > 1e-4f)
                        ? std::clamp(clip_ang_deg[k] + eff_weight[k] * s, lo + eps, hi - eps)
                        : std::clamp(clip_ang_deg[k], lo + eps, hi - eps);
                    float delta_rad = (desired_deg - clip_ang_deg[k]) * kDegToRad;
                    if (std::fabs(delta_rad) > 1e-6f) {
                        q_loc = qnorm(qmul(qaxis_angle(lw.hinge_axes_par_loc[k], delta_rad), q_loc));
                    }
                }
                out_local[k] = q_loc;
                out_rot[k] = qnorm(qmul(out_rot[k - 1], q_loc));
            }
            return len(sub(out_pos[lw.ankle], out_pos[0]));
        };

        Vec3 f_pos[kMaxChainJoints] = {};
        Quat f_rot[kMaxChainJoints] = {};
        Quat f_loc[kMaxChainJoints] = {};

        float target_s = 0.0f;
        if (has_fold_dof) {
            float s_zero = std::clamp(0.0f, s_open_sat, s_fold_sat);
            float d_clip = eval_fold(s_zero, f_pos, f_rot, f_loc);
            float open_s = s_open_sat;
            float fold_s = s_fold_sat;
            if (lw.ankle == 2 && std::fabs(eff_weight[1]) > 1e-4f) {
                // A single knee reaches farthest at straight (0 deg). Stay on the clip's
                // side of straight, using the configured fold sign when starting straight.
                open_s = std::clamp(-clip_ang_deg[1] / eff_weight[1], s_open_sat, s_fold_sat);
                if (open_s > s_zero + 0.001f || open_s == s_fold_sat) {
                    fold_s = s_open_sat;
                }
            }
            float d_open = eval_fold(open_s, f_pos, f_rot, f_loc);
            float d_fold = eval_fold(fold_s, f_pos, f_rot, f_loc);

            // The neutral pose is attainable even when both ends are shorter (e.g. [-120, +120]).
            float d_lo = std::min(d_clip, d_fold);
            float d_hi = std::max(d_clip, d_open);
            if (lc.min_reach_m > 1e-4f) d_lo = std::max(d_lo, lc.min_reach_m);
            if (lc.max_reach_m > 1e-4f) d_hi = std::min(d_hi, lc.max_reach_m);
            d_hi = std::min(d_hi, std::max({lc.min_reach_m, d_clip, total_chain_len * 0.992f}));
            if (d_lo > d_hi) d_lo = d_hi;

            float d_want = std::clamp(want_dist_raw, d_lo, d_hi);
            if (std::fabs(d_want - d_clip) < 1e-4f) {
                target_s = s_zero;
            } else if (d_want < d_clip && d_clip > d_fold + 1e-4f) {
                float lo_s = s_zero;
                float hi_s = fold_s;
                for (int iter = 0; iter < 10; ++iter) {
                    float mid = 0.5f * (lo_s + hi_s);
                    float d_mid = eval_fold(mid, f_pos, f_rot, f_loc);
                    if (d_mid > d_want) {
                        lo_s = mid;
                    } else {
                        hi_s = mid;
                    }
                }
                target_s = 0.5f * (lo_s + hi_s);
            } else if (d_want > d_clip && d_open > d_clip + 1e-4f) {
                float lo_s = open_s;
                float hi_s = s_zero;
                for (int iter = 0; iter < 10; ++iter) {
                    float mid = 0.5f * (lo_s + hi_s);
                    float d_mid = eval_fold(mid, f_pos, f_rot, f_loc);
                    if (d_mid > d_want) {
                        lo_s = mid;
                    } else {
                        hi_s = mid;
                    }
                }
                target_s = 0.5f * (lo_s + hi_s);
            } else {
                target_s = s_zero;
            }
            // Do not lengthen beyond clip reach in mid-swing; decide strictly by reach
            // (d_want > d_clip), not sign of target_s, so a reversed wide hinge still folds!
            if (!ls.planted && d_want > d_clip + 1e-4f) {
                target_s = s_zero + (target_s - s_zero) * swing_open_w;
            }
            target_s = std::clamp(target_s, s_open_sat, s_fold_sat);
        }

        // Rate-limit coupled fold delta `s`. Same-direction motion always obeys
        // clip_fold_speed_share so Walk/Trot joint speeds stay calm; opposite-direction
        // motion (e.g. closing while the clip opens over a crest) uses full max_fold_deg_per_s.
        if (dt > 0.0f) {
            float max_ds = lt.max_fold_deg_per_s * dt;
            if (lw.has_prev_chain && has_fold_dof) {
                float dir_s = target_s - ls.prev_fold_s;
                for (int k = 1; k < lw.ankle; ++k) {
                    float w = eff_weight[k];
                    if (std::fabs(w) <= 1e-4f) continue;
                    float est_prev_clip = prev_ang_deg[k] - w * ls.prev_fold_s;
                    float d_clip_k = clip_ang_deg[k] - est_prev_clip;
                    if (w * dir_s * d_clip_k > 0.0f && std::fabs(d_clip_k) > 10.0f * dt) {
                        float min_rate = std::max(0.0f, lt.min_fold_deg_per_s);
                        float clip_share = std::clamp(lt.clip_fold_speed_share, 0.0f, 1.0f);
                        float budget = std::max(
                            min_rate * dt,
                            clip_share * std::fabs(d_clip_k) / std::max(std::fabs(w), 0.5f));
                        max_ds = std::min(max_ds, budget);
                    }
                }
            }
            ls.prev_fold_s = std::clamp(target_s, ls.prev_fold_s - max_ds, ls.prev_fold_s + max_ds);
        } else {
            ls.prev_fold_s = target_s;
        }
        ls.prev_fold_s = std::clamp(ls.prev_fold_s, s_open_sat, s_fold_sat);
        // A legal fold retained from the previous clip can be too short or long on this frame.
        // Back off only as far as necessary to restore reach, keeping the clamped result in history.
        const float actual_reach = eval_fold(ls.prev_fold_s, f_pos, f_rot, f_loc);
        if (has_fold_dof && !in_reach(actual_reach)) {
            float bad = ls.prev_fold_s;
            float good = std::clamp(0.0f, s_open_sat, s_fold_sat);
            if (lw.ankle == 2) {
                // Both bends may reach the same point. For an overextended knee,
                // bracket the root on the side last displayed, even if the clip
                // just crossed straight. Open a short leg only toward straight.
                const float w = eff_weight[1];
                if (actual_reach < lc.min_reach_m) {
                    good = std::clamp(-clip_ang_deg[1] / w, s_open_sat, s_fold_sat);
                } else {
                    const float prior = lw.has_prev_chain && std::fabs(prev_ang_deg[1]) > 0.001f
                        ? prev_ang_deg[1] : clip_ang_deg[1];
                    const bool lower = prior * w < 0.0f;
                    good = lower ? s_open_sat : s_fold_sat;
                    if (eval_fold(good, f_pos, f_rot, f_loc) > lc.max_reach_m + 0.0005f)
                        good = lower ? s_fold_sat : s_open_sat;
                }
            } else if (!in_reach(eval_fold(good, f_pos, f_rot, f_loc))) {
                good = (actual_reach < lc.min_reach_m) ? s_open_sat : s_fold_sat;
            }
            for (int iter = 0; iter < 12; ++iter) {
                float mid = 0.5f * (bad + good);
                float reach = eval_fold(mid, f_pos, f_rot, f_loc);
                if (actual_reach < lc.min_reach_m ? (reach < lc.min_reach_m) : (reach > lc.max_reach_m)) {
                    bad = mid;
                } else {
                    good = mid;
                }
            }
            ls.prev_fold_s = good;
            eval_fold(good, f_pos, f_rot, f_loc);
        }

        // Step 3b: Aim hip/shoulder (joint 0) to point the folded chord at want_vec.
        // Uses min-step between delta-space and body-space (from Joint.previous) so:
        //   - Saturated hinges never dip when clip shoulder swings,
        //   - Fast Gallop clips never lag,
        //   - Re-entry from game solver never snaps,
        //   - max_hip_swing_deg relative to mixed clip ALWAYS holds even on clip reversal.
        Vec3 folded_vec = sub(f_pos[lw.ankle], f_pos[0]);
        float max_hip_rad = (lc.max_hip_swing_deg > 0.05f ? lc.max_hip_swing_deg - 0.02f : lc.max_hip_swing_deg) * kDegToRad;
        Quat target_aim = qfrom_to(folded_vec, want_vec, max_hip_rad);
        if (lc.sprawling && lw.count >= 3) {
            // Keep sprawling elbows/knees rotated outward around the aimed hip-to-ankle chord
            // so qfrom_to never rolls a reptile/arachnid upper limb inward into the shell/belly.
            // Twisting strictly around u_aim leaves ankle position, reach, and hinge bends invariant.
            const float side_sgn = (lc.side != 0) ? 1.0f : -1.0f;
            Vec3 side_vec{side_sgn, 0.0f, 0.0f};
            Vec3 e_clip = sub(lw.clip_xform[1].pos, lw.clip_xform[0].pos);
            Vec3 e_aimed = qrot(target_aim, sub(f_pos[1], f_pos[0]));
            float min_out = e_clip.x * side_sgn;
            float cur_out = e_aimed.x * side_sgn;
            if (cur_out < min_out - 1e-4f) {
                Vec3 u_aim = norm_or(qrot(target_aim, folded_vec), norm_or(want_vec, {0.0f, -1.0f, 0.0f}));
                float base_out = dot(u_aim, e_aimed) * (u_aim.x * side_sgn);
                Vec3 ea_p = sub(e_aimed, mul(u_aim, dot(e_aimed, u_aim)));
                Vec3 es_p = sub(side_vec, mul(u_aim, dot(side_vec, u_aim)));
                float len_ea = len(ea_p);
                float len_es = len(es_p);
                float amp = len_ea * len_es;
                if (len_ea > 1e-3f && len_es > 1e-3f && amp > 1e-4f) {
                    Vec3 ea_n = mul(ea_p, 1.0f / len_ea);
                    Vec3 es_n = mul(es_p, 1.0f / len_es);
                    float ang_to_max = std::atan2(dot(u_aim, cross(ea_n, es_n)), std::clamp(dot(ea_n, es_n), -1.0f, 1.0f));
                    float c_want = std::clamp((min_out - base_out) / amp, -1.0f, 1.0f);
                    float offset_from_max = std::acos(c_want);
                    float twist = (ang_to_max >= 0.0f)
                        ? std::max(0.0f, ang_to_max - offset_from_max)
                        : std::min(0.0f, ang_to_max + offset_from_max);
                    float cur_aim_ang = qangle({0, 0, 0, 1}, target_aim);
                    float twist_room = std::max(0.0f, max_hip_rad - cur_aim_ang);
                    twist = std::clamp(twist, -std::min(twist_room, 0.45f), std::min(twist_room, 0.45f));
                    if (std::fabs(twist) > 1e-5f) {
                        target_aim = qclamp_angle(qnorm(qmul(qaxis_angle(u_aim, twist), target_aim)), max_hip_rad);
                    }
                }
            }
        }
        if (state.active_weight < 0.999f) {
            target_aim = qslerp({0, 0, 0, 1}, target_aim, state.active_weight);
        }
        Quat q0_body_target = qnorm(qmul(target_aim, lw.clip_xform[0].rot));
        Quat q0_body_new = q0_body_target;
        if (dt > 0.0f) {
            float max_aim_rad = lt.max_aim_deg_per_s * kDegToRad * dt;
            Quat q_by_delta = qstep_toward(ls.prev_aim_delta, target_aim, max_aim_rad);
            Quat q0_by_delta = qnorm(qmul(q_by_delta, lw.clip_xform[0].rot));
            if (lw.has_prev_chain) {
                Quat q0_by_body = qstep_toward(lw.prev_xform[0].rot, q0_body_target, max_aim_rad);
                float body_err = qangle(lw.prev_xform[0].rot, q0_body_target);
                float delta_err = qangle(ls.prev_aim_delta, target_aim);
                if (body_err < delta_err) {
                    q0_body_new = q0_by_body;
                } else {
                    q0_body_new = q0_by_delta;
                }
            } else {
                q0_body_new = q0_by_delta;
            }
        }
        // Hard hip orientation bound relative to mixed clip (always wins, including clip reversal!).
        Quat aim_final = qclamp_angle(qmul(q0_body_new, qconj(lw.clip_xform[0].rot)), max_hip_rad);
        q0_body_new = qnorm(qmul(aim_final, lw.clip_xform[0].rot));
        ls.prev_aim_delta = aim_final;
        f_loc[0] = qnorm(qmul(qconj(lw.root_parent.rot), q0_body_new));

        // Recompute body-space transforms of 0..ankle after hip aim and update carried body-space axes.
        // Because every interior hinge 1..ankle-1 is already clamped around its parent-carried axis,
        // its signed planar angle is strictly invariant under 3D hip aim!
        Quat aimed_rot[kMaxChainJoints] = {};
        Vec3 aimed_pos[kMaxChainJoints] = {};
        aimed_pos[0] = lw.clip_xform[0].pos;
        aimed_rot[0] = q0_body_new;
        for (int k = 1; k <= lw.ankle; ++k) {
            aimed_pos[k] = add(aimed_pos[k - 1], qrot(aimed_rot[k - 1], scaled_child_pos[k]));
            aimed_rot[k] = qnorm(qmul(aimed_rot[k - 1], f_loc[k]));
            if (k <= lw.count - 2) {
                lw.hinge_axes_body[k] = norm_or(qrot(aimed_rot[k - 1], lw.hinge_axes_par_loc[k]), lw.hinge_axes_body[k]);
            }
        }

        // Step 3c: Fetlock / foot orientation at ankle + any extra interior joints ankle+1..count-2.
        // In mid-swing (slope_blend == 0), hoof keeps its clip LOCAL angle relative to the cannon
        // (relaxed swinging hoof, zero cannon-delta whip). When planted (slope_blend -> 1), blends
        // smoothly to ground normal, strictly clamped inside lc.hinges[ankle].
        Quat target_foot_delta = {0.0f, 0.0f, 0.0f, 1.0f};
        if (lw.ankle < lw.count) {
            Vec3 normal_body = norm_or(qrot(qconj(f.body_rot), target_normal), {0.0f, 1.0f, 0.0f});
            float pitch_n = std::clamp(std::atan2(normal_body.z, std::max(0.2f, normal_body.y)),
                                       -lc.max_foot_pitch_deg * kDegToRad, lc.max_foot_pitch_deg * kDegToRad);
            float roll_n = std::clamp(std::atan2(-normal_body.x, std::max(0.2f, normal_body.y)),
                                      -lc.max_foot_roll_deg * kDegToRad, lc.max_foot_roll_deg * kDegToRad);
            Quat q_ground_tilt = qnorm(qmul(
                qaxis_angle({1.0f, 0.0f, 0.0f}, pitch_n),
                qaxis_angle({0.0f, 0.0f, 1.0f}, roll_n)));
            Quat q_ground_foot_body = qnorm(qmul(q_ground_tilt, lw.clip_xform[lw.ankle].rot));
            // Blend from clip-local (aimed_rot[ankle]) toward ground-aligned hoof, capping total
            // delta from clip-local so a deeply bent cannon on a steep crest never hyper-flexes
            // the fetlock into its hard stop and twitches back on lift-off.
            Quat q_want_foot_body = qslerp(
                aimed_rot[lw.ankle],
                q_ground_foot_body,
                slope_blend * state.active_weight);
            float max_foot_delta_rad = std::max(lc.max_foot_pitch_deg, lc.max_foot_roll_deg) * kDegToRad;
            target_foot_delta = qclamp_angle(
                qnorm(qmul(q_want_foot_body, qconj(aimed_rot[lw.ankle]))),
                max_foot_delta_rad);

            if (lw.ankle <= lw.count - 2) {
                const HingeLimit& fl = lc.hinges[lw.ankle];
                Vec3 f_ax = lw.hinge_axes_body[lw.ankle];
                Vec3 cannon_dir = sub(aimed_pos[lw.ankle], aimed_pos[lw.ankle - 1]);
                Vec3 pastern_local = mul3(lw.clip_xform[lw.ankle].scale, joints[lc.joints[lw.ankle + 1]].pos);
                Quat q_cand_body = qnorm(qmul(target_foot_delta, aimed_rot[lw.ankle]));
                Vec3 pastern_dir = qrot(q_cand_body, pastern_local);
                float fet_deg = signed_planar_angle_deg(cannon_dir, pastern_dir, f_ax);
                float lo = std::min(fl.min_deg, fl.max_deg);
                float hi = std::max(fl.min_deg, fl.max_deg);
                float eps = std::min(0.005f, 0.25f * (hi - lo));
                if (fet_deg < lo + eps || fet_deg > hi - eps) {
                    float clamp_deg = std::clamp(fet_deg, lo + eps, hi - eps);
                    Quat q_fix = qaxis_angle(f_ax, (clamp_deg - fet_deg) * kDegToRad);
                    target_foot_delta = qnorm(qmul(q_fix, target_foot_delta));
                }
            }
        }

        if (dt > 0.0f) {
            ls.prev_foot_delta = qstep_toward(ls.prev_foot_delta, target_foot_delta, lt.max_foot_deg_per_s * kDegToRad * dt);
        } else {
            ls.prev_foot_delta = target_foot_delta;
        }

        Quat q_ankle_body_new = qnorm(qmul(ls.prev_foot_delta, aimed_rot[lw.ankle]));
        if (lw.ankle <= lw.count - 2) {
            const HingeLimit& fl = lc.hinges[lw.ankle];
            Vec3 f_ax = lw.hinge_axes_body[lw.ankle];
            Vec3 cannon_dir = sub(aimed_pos[lw.ankle], aimed_pos[lw.ankle - 1]);
            Vec3 pastern_local = mul3(lw.clip_xform[lw.ankle].scale, joints[lc.joints[lw.ankle + 1]].pos);
            Vec3 pastern_dir = qrot(q_ankle_body_new, pastern_local);
            float fet_deg = signed_planar_angle_deg(cannon_dir, pastern_dir, f_ax);
            float lo = std::min(fl.min_deg, fl.max_deg);
            float hi = std::max(fl.min_deg, fl.max_deg);
            float eps = std::min(0.005f, 0.25f * (hi - lo));
            if (fet_deg < lo + eps || fet_deg > hi - eps) {
                float clamp_deg = std::clamp(fet_deg, lo + eps, hi - eps);
                q_ankle_body_new = qnorm(qmul(qaxis_angle(f_ax, (clamp_deg - fet_deg) * kDegToRad), q_ankle_body_new));
                // Keep prev_foot_delta synced to the clamped orientation so it never winds up on clip reversal!
                ls.prev_foot_delta = qnorm(qmul(q_ankle_body_new, qconj(aimed_rot[lw.ankle])));
            }
        }
        f_loc[lw.ankle] = qnorm(qmul(qconj(aimed_rot[lw.ankle - 1]), q_ankle_body_new));
        aimed_rot[lw.ankle] = q_ankle_body_new;

        // Enforce hard hinge bounds on any extra interior joints beyond ankle (chains up to 16 joints).
        int last_written = lw.ankle;
        for (int k = lw.ankle + 1; k <= lw.count - 2; ++k) {
            const Joint& jk = joints[lc.joints[k]];
            Vec3 sp = mul3(lw.clip_xform[k - 1].scale, jk.pos);
            aimed_pos[k] = add(aimed_pos[k - 1], qrot(aimed_rot[k - 1], sp));
            Quat q_loc = qnorm(jk.rot);
            Quat q_body = qnorm(qmul(aimed_rot[k - 1], q_loc));
            const HingeLimit& hl = lc.hinges[k];
            Vec3 ax = norm_or(qrot(aimed_rot[k - 1], lw.hinge_axes_par_loc[k]), lw.hinge_axes_body[k]);
            Vec3 seg_in = sub(aimed_pos[k], aimed_pos[k - 1]);
            Vec3 child_local = mul3(lw.clip_xform[k].scale, joints[lc.joints[k + 1]].pos);
            Vec3 seg_out = qrot(q_body, child_local);
            float cur_deg = signed_planar_angle_deg(seg_in, seg_out, ax);
            float lo = std::min(hl.min_deg, hl.max_deg);
            float hi = std::max(hl.min_deg, hl.max_deg);
            float eps = std::min(0.005f, 0.25f * (hi - lo));
            if (cur_deg < lo + eps || cur_deg > hi - eps) {
                float clamp_deg = std::clamp(cur_deg, lo + eps, hi - eps);
                q_loc = qnorm(qmul(qaxis_angle(lw.hinge_axes_par_loc[k], (clamp_deg - cur_deg) * kDegToRad), q_loc));
                q_body = qnorm(qmul(aimed_rot[k - 1], q_loc));
            }
            f_loc[k] = q_loc;
            aimed_rot[k] = q_body;
            last_written = k;
        }

        // Step 3d: Write ONLY validated local xyzw unit rotations on registered leg chain joints.
        for (int k = 0; k <= last_written; ++k) {
            if (!validq(f_loc[k])) {
                out.active = false;
                return out;
            }
        }
        for (int k = 0; k <= last_written; ++k) {
            joints[lc.joints[k]].rot = qnorm(f_loc[k]);
        }
    }

    // Step 4: Planned body summary from fore/hind and left/right landing targets (for HorseSprings / Kiln getter).
    float pitch_slope = 0.0f;
    float mid_z = 0.0f;
    if (fore_n > 0 && hind_n > 0) {
        float fy = fore_y_sum / static_cast<float>(fore_n);
        float fz = fore_z_sum / static_cast<float>(fore_n);
        float hy = hind_y_sum / static_cast<float>(hind_n);
        float hz = hind_z_sum / static_cast<float>(hind_n);
        float span_z = std::max(0.4f, fz - hz);
        pitch_slope = (fy - hy) / span_z;
        mid_z = 0.5f * (fz + hz);
        out.planned_body_dy = 0.5f * (fy + hy);
        out.planned_pitch_rad = std::atan2(fy - hy, span_z);
        out.plan_valid = true;
    } else if (fore_n > 0 || hind_n > 0) {
        out.planned_body_dy = (fore_n > 0) ? (fore_y_sum / fore_n) : (hind_y_sum / hind_n);
        out.planned_pitch_rad = 0.0f;
        out.plan_valid = true;
    }
    // Subtract the longitudinal slope from each leg's height before averaging left vs right
    // so alternating stride Z-stagger on a laterally flat hill never produces phantom roll.
    float left_y_sum = 0.0f, left_x_sum = 0.0f;
    int left_n = 0;
    float right_y_sum = 0.0f, right_x_sum = 0.0f;
    int right_n = 0;
    for (int li = 0; li < nlegs; ++li) {
        if (!leg_in_plan[li]) continue;
        float y_debiased = leg_land_dy[li] - pitch_slope * (leg_land_z[li] - mid_z);
        if (rig.legs[li].side == 0) {
            left_y_sum += y_debiased;
            left_x_sum += leg_land_x[li];
            ++left_n;
        } else {
            right_y_sum += y_debiased;
            right_x_sum += leg_land_x[li];
            ++right_n;
        }
    }
    if (left_n > 0 && right_n > 0) {
        float ly = left_y_sum / static_cast<float>(left_n);
        float lx = left_x_sum / static_cast<float>(left_n);
        float ry = right_y_sum / static_cast<float>(right_n);
        float rx = right_x_sum / static_cast<float>(right_n);
        float span_x = std::max(0.25f, std::fabs(rx - lx));
        out.planned_roll_rad = std::atan2(ry - ly, span_x);
    }

    return out;
}

}  // namespace kiln::leg_walk
