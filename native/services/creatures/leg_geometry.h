// SPDX-License-Identifier: MIT
// Rig-space checks shared by the host and the reference planner. Hamilton xyzw, parent * child.
#pragma once
#include "leg_solver_api.h"

namespace kcr::legs {
using namespace kiln::leg_walk;

inline Vec3 add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 mul(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline Vec3 mul(Vec3 a, Vec3 b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
inline float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline float length(Vec3 v) { return std::sqrt(dot(v, v)); }
inline bool unit(Vec3 v) { return std::abs(dot(v, v) - 1) <= 0.002f; }
inline bool finite(Vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
inline bool finite(Vec3d v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
inline float dot(Quat a, Quat b) { return a.x*b.x + a.y*b.y + a.z*b.z + a.w*b.w; }
inline bool unit(Quat q) { return std::abs(dot(q, q) - 1) <= 0.002f; }
inline Quat inverse(Quat q) { return {-q.x, -q.y, -q.z, q.w}; }
inline Quat normalized(Quat q) {
    const float s = 1 / std::sqrt(dot(q, q));
    return {q.x*s, q.y*s, q.z*s, q.w*s};
}
inline Quat product(Quat a, Quat b) {
    return {a.w*b.x + a.x*b.w + a.y*b.z - a.z*b.y, a.w*b.y - a.x*b.z + a.y*b.w + a.z*b.x,
            a.w*b.z + a.x*b.y - a.y*b.x + a.z*b.w, a.w*b.w - a.x*b.x - a.y*b.y - a.z*b.z};
}
inline Vec3 rotate(Quat q, Vec3 p) {
    const Vec3 u{q.x, q.y, q.z}, t = mul(cross(u, p), 2);
    return add(p, add(mul(t, q.w), cross(u, t)));
}
inline Quat turn(Vec3 axis, float degrees) {
    const float a = degrees * (0.5f * kDegToRad), s = std::sin(a);
    return {s * axis.x, s * axis.y, s * axis.z, std::cos(a)};
}
inline Vec3 projected(Vec3 v, Vec3 axis) { return sub(v, mul(axis, dot(v, axis))); }
inline bool bend(Vec3 a, Vec3 b, Vec3 axis, float& deg) {
    a = projected(a, axis);
    b = projected(b, axis);
    if (!(dot(a, a) > 1.e-12f && dot(b, b) > 1.e-12f)) return false;
    deg = kRadToDeg * std::atan2(dot(cross(a, b), axis), dot(a, b));
    return std::isfinite(deg);
}
struct Transform {
    Vec3 p{};
    Quat q{};
    Vec3 scale{1, 1, 1};
};
// Scales go per axis, as the planner composes them: compressed clips leave each axis a little apart.
inline Transform child(Transform parent, const Joint& j) {
    return {add(parent.p, rotate(parent.q, mul(j.pos, parent.scale))), normalized(product(parent.q, j.rot)),
            mul(parent.scale, j.scale)};
}
// Parents and traversal length have already been checked by the adapter.
inline Transform model(const Joint* joints, int index) {
    int chain[kMaxParentWalk], depth = 0;
    for (int i = index; i >= 0 && depth < kMaxParentWalk; i = joints[i].parent) chain[depth++] = i;
    Transform t;
    while (depth) t = child(t, joints[chain[--depth]]);
    return t;
}
// Joint::rest is parent-local. The product down to index is its rest rotation in rig space.
inline Quat rest_turn(const Joint* joints, int index) {
    Quat q = joints[index].rest;
    int i = joints[index].parent;
    for (int depth = 1; i >= 0 && depth < kMaxParentWalk; i = joints[i].parent, ++depth) q = product(joints[i].rest, q);
    return normalized(q);
}
// The hinge axis belongs to the rest pose and is carried by the joint above, so in that joint's own
// frame it never moves. A bend then depends on the joint's own turn alone, whatever the base does.
inline Vec3 carried(Quat above_rest, Vec3 axis) { return rotate(inverse(above_rest), axis); }
// pose: this chain's chain_pose, for the scale each segment has there.
inline bool hinge_bend(const LegConfig& leg, const Joint* joints, const Transform* pose, int k, Vec3 local_axis, float& deg) {
    const Joint& j = joints[leg.joints[k]];
    return bend(mul(j.pos, pose[k-1].scale), rotate(normalized(j.rot), mul(joints[leg.joints[k+1]].pos, pose[k].scale)),
                local_axis, deg);
}
inline void chain_pose(const LegConfig& leg, const Joint* joints, Transform* out) {
    out[0] = model(joints, leg.joints[0]);
    for (int k = 1; k < leg.joint_count; ++k) out[k] = child(out[k-1], joints[leg.joints[k]]);
}
// Room for the last check. The planner sees the pose before the other nodes, the check the one after them, and
// compression moves lengths and scales by up to 0.1 % in between. Nobody sees a tenth of a degree.
constexpr float kAngleSlackDeg = 0.1f, kReachSlack = 0.003f;
// rest: every joint's rest rotation in rig space, the host's own copy.
inline bool legal(const LegConfig& leg, const Quat* rest, const Joint* joints, Quat mixed_base) {
    Transform pose[kMaxChainJoints];
    chain_pose(leg, joints, pose);
    const float cosine = std::abs(dot(normalized(mixed_base), pose[0].q)); // mixed_base is in rig space
    if (!(cosine + 1.e-6f >= std::cos((leg.max_hip_swing_deg + kAngleSlackDeg) * (kDegToRad / 2)))) return false;
    const float reach = length(sub(pose[leg.ankle_index].p, pose[0].p));
    const float room = 0.001f + kReachSlack * reach;
    if (!(reach > 0 && reach + room >= leg.min_reach_m && reach <= leg.max_reach_m + room)) return false;
    for (int k = 1; k + 1 < leg.joint_count; ++k) {
        const auto& h = leg.hinges[k];
        float deg;
        if (!hinge_bend(leg, joints, pose, k, carried(rest[leg.joints[k-1]], h.axis), deg) ||
            deg < h.min_deg - kAngleSlackDeg || deg > h.max_deg + kAngleSlackDeg) return false;
    }
    return true;
}
}  // namespace kcr::legs
