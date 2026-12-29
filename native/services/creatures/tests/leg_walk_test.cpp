// SPDX-License-Identifier: MIT
// Drive the same mixed-clip -> proposal -> visible pose path at six client rates.
#include <cstdio>
#include "../leg_plan.h"
#ifdef KILN_TEST_LEG_REFERENCE
#include "../leg_reference.h"
#else
#include "../leg_walk.h"
#endif

namespace {
using namespace kcr::legs;
enum Ground { flat, dunes, crest, stairs };
constexpr const char* names[]{"flat", "dunes", "crest", "stairs"};
constexpr double start_z = -37;
constexpr float link = 0.62f, drop = 0.94f, sole = 0.035f;
constexpr Vec3 axis{-1, 0, 0};

struct Track {
    Ground ground;
    int legs, fps, frame = 0, casts = 0;

    // Keep the body path continuous on the stairs. The ray still hits individual treads.
    float height(float z, bool body = false) const {
        if (ground == dunes) return 0.14f * std::sin(1.9f * z);
        if (ground == crest) return std::max(0.f, 0.38f - 0.48f * std::abs(z - 3));
        if (ground == stairs) {
            const float step = std::clamp((z - 1) / 0.65f, 0.f, 6.f);
            return 0.085f * (body ? step : std::floor(step));
        }
        return 0;
    }

    static GroundSample ray(void* context, double, double top, double world_z, float span) {
        auto& t = *static_cast<Track*>(context);
        ++t.casts;
        const float z = static_cast<float>(world_z - start_z);
        const float y = t.height(z);
        if (y > top || y < top - span) return {GroundStatus::Miss};
        const float slope = t.ground == stairs ? 0 : (t.height(z + 0.001f) - t.height(z - 0.001f)) / 0.002f;
        const float inv = 1 / std::sqrt(1 + slope*slope);
        return {GroundStatus::Hit, y, {0, inv, -slope * inv}};
    }

    bool fail(const char* what, int leg = -1, float got = 0, float limit = 0) const {
        std::fprintf(stderr, "%s %d legs %d Hz frame %d leg %d: %s (%.4f, limit %.4f)\n",
                     names[ground], legs, fps, frame, leg, what, got, limit);
        return false;
    }
};

// Analytic two-link clip, feet in diagonal pairs. The foot stays level as the
// knee flexes. Front and rear pairs bend in opposite directions.
void clip(const LegConfig& leg, Joint* joints, float angle) {
    const float swing = std::max(0.f, std::sin(angle));
    const float z = -0.18f * std::cos(angle), y = drop - 0.12f * swing * swing;
    const float half = leg.hinges[1].fold_weight * kRadToDeg * std::acos(std::sqrt(y*y + z*z) / (2 * link));
    const float aim = kRadToDeg * std::atan2(z, y);
    joints[leg.joints[0]].rot = turn(axis, aim - half);
    joints[leg.joints[1]].rot = turn(axis, 2 * half);
    joints[leg.joints[2]].rot = turn(axis, -aim - half);
}
float degrees(Quat a, Quat b) {
    const auto q = product(a, inverse(b));
    return 2 * kRadToDeg * std::atan2(length({q.x, q.y, q.z}), std::abs(q.w));
}

bool walk(Track t) {
    Rig rig{};
    auto& config = rig.config;
    config.leg_count = t.legs;
    config.per_leg = true;
    rig.count = 1 + 3 * t.legs;
    constexpr int capacity = 1 + 3 * kMaxLegs;
    Joint mixed[capacity]{}, scratch[capacity]{}, post[capacity]{};
    for (int i = 0; i < t.legs; ++i) {
        auto& l = config.legs[i];
        l.joint_count = 3;
        l.ankle_index = 2;
        l.side = i % 2;
        l.pair_group = i / 2;
        l.rest_foot_height_m = sole;
        l.min_reach_m = 0.3f;
        l.max_reach_m = 2 * link;
        const float forward = 0.30f * (t.legs / 2 - 1 - 2 * l.pair_group);
        l.hinges[1] = forward > 0 ? HingeLimit{axis, 0, 145, 1} : HingeLimit{axis, -145, 0, -1};
        for (int k = 0; k < 3; ++k) {
            const int j = 1 + 3*i + k;
            l.joints[k] = static_cast<int16_t>(j);
            mixed[j].parent = k ? j-1 : 0;
            mixed[j].pos = k ? Vec3{0, -link, 0} : Vec3{l.side ? 0.24f : -0.24f, drop + sole, forward};
        }
        clip(l, mixed, 0);
        for (int j : {l.joints[0], l.joints[1], l.joints[2]}) rig.rest[j] = model(mixed, j).q;
    }
    if (!valid_rig(rig)) return t.fail("fixture");
    Plan last{};
    Quat previous_clip[capacity]{};
    bool stance[kMaxLegs]{}, swing[kMaxLegs]{};
    float peak = 0, highest = -100, lowest = 100;
    for (; t.frame <= 5 * t.fps; ++t.frame) {
        const double time = double(t.frame) / t.fps;
        const auto n = static_cast<uint32_t>(t.frame + 1);
        const Stamp key{1, 1, n, 42, 1, 1, n, 1000000000 + std::llround(time * 1.e9)};
        FrameInput frame{};
        frame.body_pos = {12, t.height(static_cast<float>(1.2 * time), true), start_z + 1.2 * time};
        for (int i = 0; i < t.legs; ++i)
            clip(config.legs[i], mixed, kPi * (2.5f * static_cast<float>(time) + ((i/2 ^ i) & 1)));
        Plan p{};
        t.casts = 0;
        // propose validates every reported ray, landing, finite state, rotation, limit and scratch write.
        if (!propose(rig, key, frame, mixed, scratch, last, p, &Track::ray, &t, &kiln::leg_walk::step))
            return t.fail(p.output.active ? "invalid proposal" : "inactive on known ground", -1, t.casts, 8);
        if (p.output.rays_used != t.casts || t.casts > kMaxRaysPerFrame)
            return t.fail("ray accounting", -1, t.casts, p.output.rays_used);
        std::copy_n(mixed, rig.count, post);
        if (!finish(rig, key, frame, last, p, mixed, post, true) || !p.output.active)
            return t.fail("pose rejected");
        for (int i = 0; i < t.legs; ++i) {
            const auto& l = config.legs[i];
            const auto& a = p.output.legs[i];
            const auto& tune = config.for_leg(i);
            stance[i] |= a.planted;
            swing[i] |= !a.planted && a.swing_phase > 0;
            highest = std::max(highest, static_cast<float>(a.land_world.y));
            lowest = std::min(lowest, static_cast<float>(a.land_world.y));
            if (a.land_normal.y <= 0 || (a.planted && a.swing_phase != 0)) return t.fail("landing", i);
            const float rates[]{tune.max_aim_deg_per_s, tune.max_fold_deg_per_s, tune.max_foot_deg_per_s};
            for (int k = 0; k < 3; ++k) {
                const int j = l.joints[k], at = rig.slot[j] - 1;
                const auto visible = post[j].rot = p.turns[at];
                if (!unit(visible)) return t.fail("invalid visible turn", i);
                if (t.frame) {
                    // The clip itself can turn freely. Bound the extra motion, including during takeover.
                    const float speed = last.complete[i] ? rates[k] : 180 / tune.blend_in_s;
                    const float bound = degrees(previous_clip[j], mixed[j].rot) + speed * p.frame.dt_s + 0.1f;
                    const float change = degrees(last.turns[at], visible);
                    if (change > bound) {
                        const char* reason[]{"hip jump", "knee jump", "foot jump"};
                        return t.fail(reason[k], i, change, bound);
                    }
                }
                previous_clip[j] = mixed[j].rot;
                peak = std::max(peak, degrees(mixed[j].rot, visible));
            }
            if (!legal(l, rig.rest, post, model(mixed, l.joints[0]).q)) return t.fail("visible limits", i);
        }
        last = p;
    }
    for (int i = 0; i < t.legs; ++i)
        if (!stance[i] || !swing[i]) return t.fail("missing gait phase", i);
    if (t.ground != flat && (highest - lowest < 0.04f || peak < 0.1f)) return t.fail("ignored terrain");
    std::printf("%s %d legs %d Hz: %d frames, peak correction %.2f degrees\n",
                names[t.ground], t.legs, t.fps, t.frame, peak);
    return true;
}
}  // namespace

int main() {
    int failed = 0;
    for (auto ground : {flat, dunes, crest, stairs})
        for (int legs : {4, 8})
            for (int fps : {20, 30, 60, 120, 144, 240})
                if (!walk({ground, legs, fps})) ++failed;
    return failed ? 1 : 0;
}
