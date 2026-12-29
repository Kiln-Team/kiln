// SPDX-License-Identifier: MIT
// One foot, before the game's plane blend. The game adapter and the walking harness supply the same data.
// All points are in world metres, Y up. The ray callback takes the predicted joint position (not the ray start).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace kcr::foot_lead {

struct Point {
    float x, y, z;
};
struct Hit {
    Point foot, point, normal;
    uint8_t valid, updated;
    uint16_t padding;
};
struct Frame {
    int64_t ns;                    // graph time, nanoseconds
    Point foot, body, up;          // animated joint, entity origin and the transform's Y column
    float rest;                    // foot joint's model-space Y in the standing rig
    float above, below, cosine;    // startOffset, maxFootHeightDifferenceAllowedStand and cos(angleValidityThreshold)
    float seconds;
    bool from_body, enabled;
};
struct Track {
    Point foot{}, body{};
    int64_t ns = 0, last_high = 0;
    float floor = 0, lift = 0, from = 0, to = 0, progress = 0;
    Point normal{};
    Hit original{};                // for a distanceThreshold skip after an override
    bool replaced = false;
};
struct Answer {
    std::optional<Hit> replace;     // empty: leave every byte of the game's result alone
    std::optional<float> target;    // world Y of the preview plane at the foot, or none
};

constexpr float max_seconds = 0.6f;
inline bool finite(Point p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }
inline float dot(Point a, Point b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Point difference(Point a, Point b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline float elapsed(int64_t now, int64_t then) {
    return then > 0 && now > then ? static_cast<float>(now - then) * 1.e-9f : 0.f;
}
inline bool reachable(const Hit& h, const Frame& f) {
    if (!h.updated || !h.valid || !finite(h.point) || !finite(h.normal)) return false;
    const float dy = h.point.y - f.foot.y;
    const float length = std::sqrt(dot(f.up, f.up) * dot(h.normal, h.normal));
    return dy <= f.above && dy >= -f.below && length > 0 && std::isfinite(length) && dot(f.up, h.normal) / length > f.cosine;
}
inline bool moving(Point delta, float dt) {
    // Suppress sub-plant jitter and discontinuities (e.g. a warp) independently of frame rate.
    const float d2 = delta.x * delta.x + delta.z * delta.z;
    return d2 > 0.1f * 0.1f * dt * dt && d2 <= 50.f * 50.f * dt * dt;
}

// cast(Point) -> optional<Hit>. No answer (unavailable) and a completed ray with no contact are distinct.
// Keep the animated joint separate from the point on the surface: the game needs it for its next distance check.
template <class Cast>
Answer sample(Track& track, const Frame& f, const Hit& here, Cast&& cast) {
    const Track old = track;
    track = {};
    if (!f.enabled || !(f.seconds > 0 && f.seconds <= max_seconds) || !here.updated || !finite(f.foot) ||
        !finite(f.body) || !finite(f.up) || !(f.above >= 0 && f.below >= 0 && f.cosine >= -1 && f.cosine <= 1)) {
        // A skipped ray normally reuses the cached plane. If that was ours, put back the actual underfoot hit once.
        if (!here.updated && old.replaced) return {old.original, {}};
        return {};
    }
    track.ns = f.ns;
    track.foot = f.foot;
    track.body = f.body;
    const float dt = elapsed(f.ns, old.ns);
    const Point foot_motion = difference(f.foot, old.foot);
    const Point travel = f.from_body ? difference(f.body, old.body) : foot_motion;
    const float scale2 = dot(f.up, f.up);
    // Model height, even when the body tilts. A joint sliding at standing height is still planted.
    if (!(dt > 0 && dt <= 0.25f && scale2 > 0 && dot(difference(f.foot, f.body), f.up) > (f.rest + 0.005f) * scale2) ||
        !moving(foot_motion, dt) || !moving(travel, dt))
        return {};
    const float scale = f.seconds / dt;
    const Point ahead{f.foot.x + travel.x * scale, f.foot.y, f.foot.z + travel.z * scale};
    const std::optional<Hit> next = cast(ahead);
    if (!next || !next->updated) return {};
    const bool supported = reachable(here, f);
    const float floor = supported ? here.point.y : f.body.y;  // the generic solver falls back to the root plane
    float want = 0;
    if (reachable(*next, f) && next->point.y > floor) {
        want = next->point.y - floor;
        track.normal = next->normal;
        track.last_high = f.ns;
    } else {
        // Ease out a lost preview, never the stone already underfoot. Once we have reached the top there is
        // nothing to carry down the other side. An invalid or missing current plane cannot support a fade.
        if (!supported || !old.last_high || elapsed(f.ns, old.last_high) >= f.seconds || floor >= old.floor + old.lift)
            return {};
        track.normal = old.normal;
        track.last_high = old.last_high;
    }
    // A new edge, even a second step while already rising, starts at the previous height. Ease both ways over
    // at most 40 ms (half a short lead). Small changes on a slope must not keep restarting the ramp.
    const float prior = old.replaced ? std::max(0.f, old.floor + old.lift - floor) : 0.f;
    const bool change = !old.replaced || std::abs(want - old.to) > 0.01f || (want == 0 && old.to > 0);
    track.from = change ? prior : old.from;
    track.to = want;
    const float advance = std::min(0.5f, dt / std::min(0.04f, f.seconds * 0.5f));
    const float t = track.progress = std::min(1.f, (change ? 0.f : old.progress) + advance);
    track.lift = track.from + (want - track.from) * (t * t * (3 - 2 * t));
    if (!(track.lift > 0)) return {};
    // A tilted plane through the forward point would extrapolate its slope all the way back to the foot.
    Hit result{f.foot, {f.foot.x, floor + track.lift, f.foot.z}, track.normal, 1, 1, 0};
    if (!reachable(result, f)) return {};
    track.floor = floor;
    track.original = here;
    track.replaced = true;
    return {result, result.point.y};
}

}  // namespace kcr::foot_lead
