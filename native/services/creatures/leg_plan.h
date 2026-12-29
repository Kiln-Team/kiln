// SPDX-License-Identifier: MIT
// The planner runs transactionally on private memory. Only a matching, accepted
// pass 1 advances history, by the time the animation itself went on. No game types, borrowed pointers or clocks in a Plan.
#pragma once
#include <cstring>
#include "leg_geometry.h"

namespace kcr::legs {
constexpr int max_joints = 256;
constexpr int max_turns = kMaxLegs * kMaxChainJoints;
struct Rig {
    RigConfig config{};
    int count = 0;
    Quat rest[max_joints]{};          // body space, from the graph sidecar
    int16_t slot[max_joints]{};       // 0 unowned, otherwise compact rotation index + 1
};

// Validate the effective per-leg values, including pairs with just one override.
inline bool valid_tuning(const LiveTuning& t) {
    const auto within = [](float v, float lo, float hi) { return v >= lo && v <= hi; };
    return within(t.plan_ahead_s, 0.15f, 1) && within(t.swing_clearance_m, 0, 2) &&
           t.max_aim_deg_per_s > 0 && t.max_aim_deg_per_s <= 3600 && within(t.blend_in_s, 0.04f, 5) &&
           within(t.blend_out_s, 0.04f, 5) && within(t.max_extra_lift_m, 0, 15) &&
           within(t.lift_threshold_m, 0, 15) && within(t.land_threshold_m, 0, t.lift_threshold_m) &&
           within(t.target_smooth_rate, 0.001f, 1000) && within(t.lock_phase, 0, 1) &&
           within(t.max_fold_deg_per_s, 0.001f, 3600) && within(t.max_foot_deg_per_s, 0.001f, 3600) &&
           within(t.level_deadzone_m, 0, 2) && within(t.max_target_up_m, 0, 15) &&
           within(t.max_target_down_m, 0, 15) && within(t.ray_start_above_m, 0, 30) &&
           within(t.ray_max_down_m, 0.001f, 60) && within(t.stance_xz_lock, 0, 1) &&
           within(t.max_stance_pull_m, 0, 15) && within(t.foot_smooth_rate, 0.001f, 1000) &&
           within(t.stance_ground_rate, 0.001f, 1000) && within(t.max_ground_delta_m, 0, 30) &&
           within(t.swing_arc_smooth, 0, 1) && within(t.crest_lift_taper, 0, 0.8f) &&
           t.stance_release_phase > 0 && t.stance_release_phase <= 0.5f &&
           t.foot_align_phase > 0 && t.foot_align_phase <= 0.5f && within(t.foot_slope_weight, 0, 1) &&
           within(t.clip_fold_speed_share, 0, 1) && within(t.min_fold_deg_per_s, 0, 3600) &&
           within(t.max_fold_delta_deg, 0, 180);
}

inline bool valid_rig(Rig& r) {
    const auto& c = r.config;
    if (r.count < 3 || r.count > max_joints || c.leg_count < 1 || c.leg_count > kMaxLegs ||
        c.off_state_count < 0 || c.off_state_count > kMaxOffStates) return false;
    for (int j = 0; j < r.count; ++j) {
        if (!unit(r.rest[j])) return false;
        r.slot[j] = 0;
    }
    int16_t slot = 0;
    for (int i = 0; i < c.leg_count; ++i) {
        const auto& leg = c.legs[i];
        const auto& t = c.for_leg(i);
        if (leg.joint_count < 2 || leg.joint_count > kMaxChainJoints || leg.ankle_index < 1 ||
            leg.ankle_index >= leg.joint_count || leg.pair_group > 3 || leg.side > 1 ||
            !(leg.min_reach_m >= 0 && leg.max_reach_m > 0 && leg.min_reach_m <= leg.max_reach_m &&
              leg.max_reach_m <= 100 && leg.max_hip_swing_deg >= 0 && leg.max_hip_swing_deg <= 180 &&
              leg.max_foot_pitch_deg >= 0 && leg.max_foot_pitch_deg <= 90 && leg.max_foot_roll_deg >= 0 &&
              leg.max_foot_roll_deg <= 90 && leg.stance_distal_fold_scale >= 0 && leg.stance_distal_fold_scale <= 1 &&
              std::abs(leg.rest_foot_height_m) <= 100 && valid_tuning(t))) return false;
        for (int k = 0; k < leg.joint_count; ++k) {
            const int j = leg.joints[k];
            if (j < 0 || j >= r.count || r.slot[j]) return false;
            r.slot[j] = ++slot;
            if (k && k + 1 < leg.joint_count) {
                const auto& h = leg.hinges[k];
                if (!unit(h.axis) || !(h.min_deg >= -180 && h.min_deg <= h.max_deg && h.max_deg <= 180 &&
                                      std::abs(h.fold_weight) <= 10)) return false;
            }
        }
    }
    return true;
}

struct Stamp {
    uint64_t instance = 0, generation = 0, step = 0;
    uint32_t entity = 0, graph = 0, rig = 0, counter = 0;
    int64_t ns = 0;
    bool operator==(const Stamp&) const = default;
};
struct Plan {
    Stamp key{};
    FrameInput frame{};
    CreatureState state{};
    Quat turns[max_turns]{}, targets[max_turns]{}, posts[max_turns]{};
    bool committed = false;
    float elapsed[kMaxLegs]{}, blend_weight[kMaxLegs]{};
    bool complete[kMaxLegs]{};
    StepOutput output{};
};
inline bool same_rig(const Stamp& a, const Stamp& b) {
    return a.instance == b.instance && a.generation == b.generation && a.entity == b.entity &&
           a.graph == b.graph && a.rig == b.rig;
}
// Whether this picture goes on from the last plan. The animation's own update counter and clock say so, never the number of
// client steps: the game draws pictures without a step above 60 a second and takes steps without a picture below it.
// No time gone by is the same moment drawn again (repeat below).
inline bool continuous(const Plan& prev, const Stamp& now, Vec3d pos) {
    const auto& p = prev.key;
    const uint32_t updates = now.counter - p.counter;
    if (!prev.committed || !same_rig(p, now) || updates > INT32_MAX || p.ns < 0 || now.ns < p.ns ||
        now.ns - p.ns > 250000000) return false;
    const auto& old = prev.frame.body_pos;
    const double x = pos.x - old.x, y = pos.y - old.y, z = pos.z - old.z;
    // The body can go on by a client step while the animation's clock stands.
    const double limit = std::min(3., 0.25 + 50.e-9 * static_cast<double>(std::max<int64_t>(now.ns - p.ns, 16666667)));
    return x*x + y*y + z*z <= limit*limit;
}
// A picture for which the animation's clock did not move keeps the turns on screen. The plan stays where it was in time,
// so the next step measures over both pictures: no speed from a time of zero, and no time counted twice.
inline void repeat(const Stamp& key, const Plan& last, Plan& p) {
    p = last;
    p.key.step = key.step;
    p.key.counter = key.counter;
}
// Compressed clips move each axis of a joint's scale on its own: 0.0005 in one clip, twice that in a blend of two.
inline bool uniform(Vec3 s) {
    const float slack = 0.005f * std::max(0.4f, s.x);  // the noise does not shrink with a small bone
    return std::min({s.x, s.y, s.z}) > 0.0001f && std::max({s.x, s.y, s.z}) <= 100 &&
           std::abs(s.x-s.y) <= slack && std::abs(s.x-s.z) <= slack;
}
inline bool valid_input(const Rig& r, const FrameInput& f, const Joint* in) {
    if (!finite(f.body_pos) || !unit(f.body_rot) || !uniform(f.body_scale) || !(f.weight > 0 && f.weight <= 1)) return false;
    for (int j = 0; j < r.count; ++j) {
        const auto& a = in[j];
        if (a.parent < -1 || a.parent >= j || !unit(a.rot) || !finite(a.pos) ||
            !(dot(a.pos, a.pos) <= 10000) || !finite(a.scale)) return false;
    }
    for (int i = 0; i < r.config.leg_count; ++i) {
        const auto& l = r.config.legs[i];
        int parent = in[l.joints[0]].parent;
        if (parent < 0) return false;  // never own a skeleton root
        int depth = l.joint_count;
        for (; parent >= 0; parent = in[parent].parent)
            if (r.slot[parent] || !uniform(in[parent].scale) || ++depth > kMaxParentWalk) return false;
        for (int k = 0; k < l.joint_count; ++k) {
            const auto& j = in[l.joints[k]];
            if (!uniform(j.scale) || (k && (j.parent != l.joints[k-1] || !(dot(j.pos, j.pos) > 1.e-12f)))) return false;
        }
    }
    return true;
}

// Keep the whole verifier independent of the planner implementation, including ray accounting.
struct Budget {
    GroundQueryFn cast;
    void* context;
    Vec3d origin;
    int used = 0;
    bool failed = false;
    static GroundSample down(void* raw, double x, double top, double z, float span) {
        auto& b = *static_cast<Budget*>(raw);
        if (!b.failed && b.used < kMaxRaysPerFrame && b.cast && span > 0 && span <= 100 &&
            std::abs(x-b.origin.x) <= 100 && std::abs(z-b.origin.z) <= 100 && std::abs(top-b.origin.y) <= 100) {
            ++b.used;
            const auto hit = b.cast(b.context, x, top, z, span);
            if (hit.status == GroundStatus::Unknown || hit.status == GroundStatus::Miss || (hit.status == GroundStatus::Hit && unit(hit.normal) &&
                hit.y <= top + 0.005 && hit.y >= top - span - 0.005)) return hit;
        }
        b.failed = true;
        return {};
    }
};
// History is part of the transaction too. A bad step cannot poison the next frame.
inline bool valid_history(const CreatureState& s, int count) {
    if (!finite(s.prev_body_pos) || !finite(s.smooth_body_pos) || !finite(s.vel_world) ||
        !(std::abs(s.prev_yaw) <= 100.f) || !std::isfinite(s.yaw_rate) || !std::isfinite(s.since_move_s) ||
        !std::isfinite(s.active_weight)) return false;
    for (int i = 0; i < count; ++i) {
        const auto& l = s.legs[i];
        if (!finite(l.land_world) || !finite(l.land_normal) || !finite(l.planted_world) || !finite(l.planted_normal) ||
            !unit(l.prev_aim_delta) || !unit(l.prev_foot_delta) || !std::isfinite(l.lift_world_x) ||
            !std::isfinite(l.lift_world_z)) return false;
        for (float v : {l.rest_foot_y, l.swing_time_s, l.est_swing_dur_s, l.clip_peak_lift_m, l.cur_swing_peak_m,
                        l.est_land_body_x, l.est_land_body_z, l.lift_world_y, l.max_mid_ground_y, l.planted_age_s,
                        l.prev_fold_s, l.smooth_y_err, l.smooth_ground_y})
            if (!std::isfinite(v)) return false;
    }
    return true;
}
inline bool valid_output(const Rig& r, const Plan& p, const Joint* in, const Joint* solved, const Budget& b) {
    const auto& out = p.output;
    if (b.failed || !out.active || !valid_history(p.state, r.config.leg_count) ||
        out.leg_count != r.config.leg_count || out.rays_used != b.used ||
        !std::isfinite(out.planned_body_dy) || !std::isfinite(out.planned_pitch_rad) || !std::isfinite(out.planned_roll_rad))
        return false;
    for (int j = 0; j < r.count; ++j) {
        Joint expected = in[j];
        if (r.slot[j]) expected.rot = solved[j].rot;
        if (!unit(solved[j].rot) || std::memcmp(&expected, &solved[j], sizeof(Joint))) return false;
    }
    const auto body = p.frame.body_pos;
    for (int i = 0; i < out.leg_count; ++i) {
        const auto& l = r.config.legs[i];
        const auto& a = out.legs[i];
        // A leg that lost its ground goes on without a landing, and the others keep theirs. Its turns are checked all the same.
        if (a.land_valid && (!unit(a.land_normal) || !finite(a.land_world) || std::abs(a.land_world.x-body.x) > 100 ||
            std::abs(a.land_world.z-body.z) > 100 || std::abs(a.land_world.y-body.y) > 100 ||
            !(std::abs(a.land_dy - (a.land_world.y-body.y)) < 0.01 && a.swing_phase >= 0 && a.swing_phase <= 1))) return false;
        if (!legal(l, r.rest, solved, model(in, l.joints[0]).q)) return false;
    }
    return true;
}

template<class Solve>
bool propose(const Rig& r, const Stamp& key, FrameInput frame, Joint* mixed, Joint* scratch,
             const Plan& last, Plan& p, GroundQueryFn cast, void* context, Solve solve) {
    if (key.ns < 0 || !valid_input(r, frame, mixed)) return false;
    // Only an accepted step hands on its history and its turns. After a rejection or a release the planner starts
    // fresh, and the fade in finish() alone brings the visible turns back: two fades on top of each other lag and jerk.
    frame.has_previous = last.output.active && continuous(last, key, frame.body_pos) && key.ns > last.key.ns;
    frame.dt_s = frame.has_previous ? std::min(0.1f, static_cast<float>(key.ns - last.key.ns) * 1.e-9f) : 1.f/60;
    p.key = {};
    p.frame = frame;
    p.state = frame.has_previous ? last.state : CreatureState{};
    for (int j = 0; j < r.count; ++j) {
        auto& m = mixed[j];
        m.rest = m.parent < 0 ? normalized(r.rest[j])
                              : normalized(product(inverse(normalized(r.rest[m.parent])), r.rest[j]));
        m.previous = frame.has_previous && r.slot[j] ? last.turns[r.slot[j]-1] : m.rot;
        scratch[j] = m;
    }
    Budget b{cast, context, frame.body_pos};
    p.output = solve(r.config, p.state, frame, scratch, r.count, &Budget::down, &b);
    if (!valid_output(r, p, mixed, scratch, b)) return false;
    for (int i = 0; i < r.config.leg_count; ++i) {
        const auto& leg = r.config.legs[i];
        for (int k = 0; k < leg.joint_count; ++k) {
            const int j = leg.joints[k];
            p.turns[r.slot[j]-1] = scratch[j].rot;
        }
    }
    p.key = key;
    return true;
}

inline Quat slerp(Quat from, Quat to, float t) {
    float cosine = dot(from, to);
    if (cosine < 0) {
        to = {-to.x, -to.y, -to.z, -to.w};
        cosine = -cosine;
    }
    const float angle = std::acos(std::min(1.f, cosine));
    if (angle < 1.e-6f || t >= 1) return to;
    if (t <= 0) return from;
    if (angle < 1.e-3f)
        return normalized({(1-t)*from.x+t*to.x, (1-t)*from.y+t*to.y, (1-t)*from.z+t*to.z, (1-t)*from.w+t*to.w});
    const float a = std::sin((1-t)*angle), b = std::sin(t*angle);
    return normalized({a*from.x+b*to.x, a*from.y+b*to.y, a*from.z+b*to.z, a*from.w+b*to.w});
}

inline bool same_turn(Quat a, Quat b) {
    const float s = dot(a, b) < 0 ? -1.f : 1.f;
    const float x = a.x - s*b.x, y = a.y - s*b.y, z = a.z - s*b.z, w = a.w - s*b.w;
    return x*x + y*y + z*z + w*w <= 1.e-10f;
}

// Shortest arc to the current target. A moving destination can extend a fade:
// never catch it by jumping farther than 180 degrees * dt / duration.
inline Quat approach(Quat from, Quat to, float fraction, float max_deg, float& progress) {
    if (!unit(from) || !unit(to)) return {0, 0, 0, 0};
    const Quat exact = to;
    from = normalized(from);
    to = normalized(to);
    if (same_turn(from, to)) return exact;
    const float cosine = std::abs(dot(from, to));
    const float angle = std::acos(std::min(1.f, cosine));
    if (angle < 1.e-6f) return exact;
    const float t = std::min(fraction, max_deg * (kDegToRad/2) / angle);
    if (t >= 1) return exact;
    progress = std::min(progress, t);
    return slerp(from, to, t);
}

// Never take a rotation from a rejected candidate. On release the only sources are
// the last actual commit and this frame's original game stack. A reversal starts
// a fresh fade from what was visible. Completed releases stop writing entirely.
inline bool finish(const Rig& r, const Stamp& key, FrameInput frame, const Plan& last,
                   Plan& p, const Joint* mixed, Joint* post, bool accepted) {
    const bool previous = continuous(last, key, frame.body_pos) && key.ns > last.key.ns;
    accepted = accepted && p.key == key;
    // Validate all chains against the actual post translations and scales before
    // mixing even one rotation. A rejected solution uses the release path below.
    for (int i = 0; i < r.config.leg_count; ++i) {
        const auto& l = r.config.legs[i];
        Quat game[kMaxChainJoints];
        for (int k = 0; k < l.joint_count; ++k) {
            const int j = l.joints[k];
            game[k] = post[j].rot;
            if (!unit(game[k])) return false;
        }
        if (!accepted) continue;
        for (int k = 0; k < l.joint_count; ++k) {
            const int j = l.joints[k];
            post[j].rot = p.turns[r.slot[j]-1];
            if (!unit(post[j].rot)) accepted = false;
        }
        // Evaluate mixed hip orientation under post's parent chain so pass-1 spine/pelvis turns
        // do not count against the planner's ball-joint aim limit.
        const int parent = post[l.joints[0]].parent;
        const Quat mixed_base = parent < 0 ? normalized(mixed[l.joints[0]].rot)
                                           : child(model(post, parent), mixed[l.joints[0]]).q;
        accepted = accepted && legal(l, r.rest, post, mixed_base);
        for (int k = 0; k < l.joint_count; ++k) post[l.joints[k]].rot = game[k];
    }
    if (!previous && !accepted) return false;
    // The first frame's length is unknown: a short one never makes a fade start too fast.
    frame.dt_s = previous ? std::min(0.1f, static_cast<float>(key.ns - last.key.ns)*1.e-9f) : 1.f/240;
    if (!accepted) p = {};
    p.key = key;
    p.frame = frame;
    p.committed = false;
    for (int i = 0; i < r.config.leg_count; ++i) {
        const auto& l = r.config.legs[i];
        const auto& t = r.config.for_leg(i);
        const float duration = accepted ? t.blend_in_s : t.blend_out_s;
        const bool same = previous && last.output.active == accepted;
        const float elapsed = same ? last.elapsed[i] : 0;
        const float dt = std::min(frame.dt_s, duration / 2);
        const float fraction = duration - elapsed <= dt + 1.e-6f ? 1 : dt / (duration - elapsed);
        const bool done = same && last.complete[i];
        // The leg envelope follows the slowest joint if an angular limit extends the fade.
        float progress = done ? 1.f : fraction;
        const float max_deg = 180 * dt / duration;
        for (int k = 0; k < l.joint_count; ++k) {
            const int j = l.joints[k], at = r.slot[j]-1;
            const Quat game = post[j].rot;
            const Quat target = accepted ? p.turns[at] : game;
            const Quat start = previous ? last.turns[at] : game;
            p.targets[at] = target;
            p.posts[at] = game;
            Quat q;
            if (done) {
                q = target;
            } else {
                const Quat ref_prev = same ? last.targets[at] : last.posts[at];
                const Quat ref_now = same ? target : game;
                Quat desired = target;
                float cap = max_deg;
                bool carried_motion = false;
                // Follow a moving animation target instead of freezing on its frame-0 pose
                // whenever the previous offset stays smaller than the raw gap. Allow the
                // target's own frame-to-frame motion up to 2400 deg/s so fast gaits do not
                // lag while sudden mid-fade jumps remain bounded.
                if (previous && unit(start) && unit(target) && unit(ref_prev) && unit(ref_now)) {
                    const Quat s = normalized(start), dst = normalized(target);
                    const Quat rp = normalized(ref_prev), rn = normalized(ref_now);
                    const Quat carried = same_turn(s, rp) ? rn : normalized(product(product(s, inverse(rp)), rn));
                    const bool zero_gap = same_turn(carried, dst);
                    if (zero_gap || std::abs(dot(carried, dst)) >= std::abs(dot(s, dst))) {
                        desired = zero_gap ? target : slerp(carried, dst, fraction);
                        const float step = 2 * kRadToDeg * std::acos(std::min(1.f, std::abs(dot(rp, rn))));
                        cap = max_deg + std::min(step, 2400.f * dt);
                        carried_motion = true;
                    }
                }
                if (carried_motion) {
                    float step_progress = 1.f;
                    q = approach(start, desired, 1.f, cap, step_progress);
                    if (step_progress < 1.f) progress = std::min(progress, fraction * step_progress);
                } else {
                    q = approach(start, target, fraction, max_deg, progress);
                }
            }
            if (!unit(q)) return false;
            p.turns[at] = q;
        }
        p.elapsed[i] = std::min(duration, elapsed + dt);
        p.complete[i] = progress == 1;
        const float start = previous ? last.blend_weight[i] : 0.f;
        const float goal = accepted ? 1.f : 0.f;
        p.blend_weight[i] = p.complete[i] ? goal : start + progress * (goal - start);
        p.committed |= accepted || !p.complete[i];
    }
    return p.committed;
}
}  // namespace kcr::legs
