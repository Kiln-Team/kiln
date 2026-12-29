// SPDX-License-Identifier: MIT
// The planner runs transactionally on private memory. Only a matching, accepted
// pass 1 advances history. No game types, borrowed pointers or clocks in a Plan.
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
            leg.ankle_index >= leg.joint_count || !(leg.min_reach_m >= 0 && leg.max_reach_m > 0 &&
            leg.min_reach_m <= leg.max_reach_m && leg.max_reach_m <= 100 && leg.max_hip_swing_deg >= 0 &&
            leg.max_hip_swing_deg <= 180 && std::abs(leg.rest_foot_height_m) <= 100 &&
            t.plan_ahead_s >= 0.15f && t.plan_ahead_s <= 1 && t.swing_clearance_m >= 0 && t.swing_clearance_m <= 2 &&
            t.max_aim_deg_per_s > 0 && t.max_aim_deg_per_s <= 3600 && t.blend_in_s >= 0 && t.blend_in_s <= 5 &&
            t.blend_out_s >= 0 && t.blend_out_s <= 5)) return false;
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
    Quat turns[max_turns]{};
    float share[kMaxLegs]{};
    StepOutput output{};
};
inline bool continuous(const Plan& prev, const Stamp& now, Vec3d pos) {
    const auto& p = prev.key;
    if (!prev.output.active || p.instance != now.instance || p.generation != now.generation || p.entity != now.entity ||
        p.graph != now.graph || p.rig != now.rig || now.counter != p.counter + 1 || now.step != p.step + 1 ||
        p.ns < 0 || now.ns <= p.ns || now.ns - p.ns > 250000000) return false;
    const auto& old = prev.frame.body_pos;
    const double x = pos.x - old.x, y = pos.y - old.y, z = pos.z - old.z;
    const double limit = std::min(3., 0.25 + 50.e-9 * static_cast<double>(now.ns - p.ns));
    return x*x + y*y + z*z <= limit*limit;
}
inline bool uniform(Vec3 s) {
    return s.x > 0.0001f && s.x <= 100 && std::abs(s.x-s.y) < 0.0001f && std::abs(s.x-s.z) < 0.0001f;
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
            if (hit.status == GroundStatus::Miss || (hit.status == GroundStatus::Hit && unit(hit.normal) &&
                hit.y <= top + 0.005 && hit.y >= top - span - 0.005)) return hit;
        }
        b.failed = true;
        return {};
    }
};
inline bool valid_output(const Rig& r, const Plan& p, const Joint* in, const Joint* solved, const Budget& b) {
    const auto& out = p.output;
    if (b.failed || !out.active || out.leg_count != r.config.leg_count || out.rays_used != b.used ||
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
        if (!a.land_valid || !unit(a.land_normal) || !finite(a.land_world) || std::abs(a.land_world.x-body.x) > 100 ||
            std::abs(a.land_world.z-body.z) > 100 || std::abs(a.land_world.y-body.y) > 100 ||
            !(std::abs(a.land_dy - (a.land_world.y-body.y)) < 0.01 && a.swing_phase >= 0 && a.swing_phase <= 1) ||
            !legal(l, solved, model(in, l.joints[0]).q)) return false;
    }
    return true;
}

template<class Solve>
bool propose(const Rig& r, const Stamp& key, FrameInput frame, Joint* mixed, Joint* scratch,
             const Plan& last, Plan& p, GroundQueryFn cast, void* context, Solve solve) {
    if (key.ns < 0 || !valid_input(r, frame, mixed)) return false;
    frame.has_previous = continuous(last, key, frame.body_pos);
    frame.dt_s = frame.has_previous ? std::min(0.1f, static_cast<float>(key.ns - last.key.ns) * 1.e-9f) : 1.f/60;
    p.key = key;
    p.frame = frame;
    p.state = frame.has_previous ? last.state : CreatureState{};
    for (int j = 0; j < r.count; ++j) {
        auto& m = mixed[j];
        m.rest = m.parent < 0 ? r.rest[j] : normalized(product(inverse(r.rest[m.parent]), r.rest[j]));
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
        p.share[i] = frame.has_previous ? last.share[i] : 0;
    }
    return true;
}

// Blend against THIS frame's game pose. Do not ease an invalid game bend
// through a forbidden angle. In that case prefer the complete legal solution.
inline bool finish(const Rig& r, Plan& p, const Joint* mixed, Joint* post, float strength) {
    if (!(strength > 0 && strength <= 1) || !valid_input(r, p.frame, post)) return false;
    for (int i = 0; i < r.config.leg_count; ++i) {
        const auto& l = r.config.legs[i];
        const auto& t = r.config.for_leg(i);
        float& w = p.share[i];
        const float duration = strength > w ? t.blend_in_s : t.blend_out_s;
        const float delta = duration > 0 ? p.frame.dt_s / duration : 1;
        w += std::clamp(strength - w, -delta, delta);
        const Quat base = model(mixed, l.joints[0]).q;
        for (int k = 0; k < l.joint_count; ++k) {
            const int j = l.joints[k];
            post[j].rot = blend(post[j].rot, p.turns[r.slot[j]-1], w);
        }
        if (!legal(l, post, base)) {
            for (int k = 0; k < l.joint_count; ++k) {
                const int j = l.joints[k];
                post[j].rot = p.turns[r.slot[j]-1];
            }
            if (!legal(l, post, base)) return false;
        }
        for (int k = 0; k < l.joint_count; ++k) {
            const int j = l.joints[k];
            if (!unit(post[j].rot)) return false;
            p.turns[r.slot[j]-1] = post[j].rot;
        }
    }
    return true;
}
}  // namespace kcr::legs
