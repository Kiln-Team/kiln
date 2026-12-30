// SPDX-License-Identifier: MIT
// Standalone walker handoff checks. Run all cases before asserting the hard
// contracts. Keep motion, clearance and ray placement visible for comparison.
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include "../leg_plan.h"
#include "../leg_walk.h"

namespace {
using namespace kcr::legs;
constexpr Vec3 axis{-1, 0, 0};
constexpr int capacity = 1 + 3 * kMaxLegs;

// q and -q represent the same turn, including in a freshly started plan.
float knee_angle(Quat q) {
    return std::remainder(-2*std::atan2(q.x,q.w)*kRadToDeg,360.f);
}

struct Scene {
    Rig rig{};
    Joint clip[capacity]{}, solved[capacity]{}, post[capacity]{};
    FrameInput frame{};
    Plan last{};
    int fps = 60, number = 0, casts = 0, rear_casts = 0, misses = 0;
    float level = 0, grade = 0, right_step = 0;
    bool left_missing = false, all_missing = false, bridge = false, roof = false, step = false;
    bool obstacle = false, left_unknown = false;
    int obstacle_hits = 0;
    bool lanes[4]{};
    double first_top = 0, first_bottom = 0, first_z = 0;
    // The rider: a capsule that leans with the mount, from this height over the body's origin to 1.8 m above it. 0 is none.
    float rider = 0, rider_z = 0.30f;
    int rider_hits = 0;

    // How far a point is outside the rider, and the way out.
    float outside(Vec3 point, Vec3& out) const {
        const Vec3 at = rotate(inverse(frame.body_rot), point);
        const Vec3 off{at.x, at.y - std::clamp(at.y, rider + 0.35f, rider + 1.45f), at.z - rider_z};
        const float far = length(off);
        out = rotate(frame.body_rot, far > 1e-5f ? mul(off, 1/far) : Vec3{0,0,1});
        return far - 0.35f;
    }
    // Like the game: a ray that starts in the capsule hits it at its start, else its surface.
    bool on_rider(double x, double top, double z, float span, GroundSample& hit) const {
        const auto& b = frame.body_pos;
        Vec3 out;
        for (float down = 0; rider > 0 && down < span;) {
            const float d = outside({float(x-b.x), float(top-b.y) - down, float(z-b.z)}, out);
            if (d < 0.0005f) {
                hit = {GroundStatus::Hit, float(top - down), out};
                return true;
            }
            down += d;
        }
        return false;
    }

    explicit Scene(int count = 1) {
        rig.count = 1 + 3 * count;
        rig.config.leg_count = count;
        rig.config.per_leg = true;
        for (int i = 0; i < count; ++i) {
            auto& l = rig.config.legs[i];
            l.joint_count = 3;
            l.ankle_index = 2;
            l.side = i % 2;
            l.pair_group = i / 2;
            l.hinges[1] = {axis, -120, 0, -1};
            l.min_reach_m = 0;
            l.max_reach_m = 1;
            l.rest_foot_height_m = 0.125f;
            for (int k = 0; k < 3; ++k) {
                const int j = 3*i + k + 1;
                l.joints[k] = j;
                clip[j].parent = k ? j-1 : 0;
                clip[j].pos = k ? Vec3{0,-0.5f,0} : Vec3{l.side ? 0.24f : -0.24f,1.125f,0.30f};
            }
        }
    }

    void flex(int i, float angle) {
        clip[3*i+1].rot = clip[3*i+3].rot = turn(axis, -angle/2);
        clip[3*i+2].rot = turn(axis, angle);
    }

    static GroundSample cast(void* raw, double x, double top, double z, float span) {
        auto& s = *static_cast<Scene*>(raw);
        if (!s.casts++) {
            s.first_top = top;
            s.first_bottom = top - span;
            s.first_z = z;
        }
        if (z < 0) ++s.rear_casts;
        float slope = s.grade;
        float y = static_cast<float>(slope*z) + (x > 0 ? s.right_step : s.level);
        if (s.bridge && z >= 0.5 && top >= 0.5*s.grade) {
            y = 0.5f*s.grade;
            slope = 0;
        }
        const bool block = s.obstacle && x > 0 && z > 0.40 && z < 0.68;
        if (block) y = 0.30f;
        if (s.step && z >= 0) y = 0.30f;
        if (s.roof && top >= 1.30) y = 1.30f;
        if (s.left_unknown && x < 0) return {};
        if (s.all_missing || (s.left_missing && x < 0) || y > top || y < top-span) {
            ++s.misses;
            return {GroundStatus::Miss};
        }
        if (block) {
            ++s.obstacle_hits;
            for (int i = 0; i < 4; ++i)
                if (std::abs(x - (0.10 + 0.20*i)) < 0.10) s.lanes[i] = true;
        }
        GroundSample body;
        if (s.on_rider(x, top, z, span, body) && body.y > y) {
            ++s.rider_hits;
            return body;
        }
        const float ny = 1/std::sqrt(1 + slope*slope);
        return {GroundStatus::Hit, y, {0,ny,-slope*ny}};
    }

    bool tick(bool refuse = false) {
        if (!number && !valid_rig(rig)) std::abort();
        const auto n = static_cast<uint32_t>(++number);
        Stamp key{1,1,n,42,1,1,n,1000000000 + std::llround(1.e9*n/fps)};
        Plan p{};
        casts = 0;
        const bool ok = !frame.state_id && propose(rig, key, frame, clip, solved, last, p, cast, this, &kiln::leg_walk::step);
        if (casts != p.output.rays_used || casts > kMaxRaysPerFrame || (!ok && p.output.active)) {
            std::fprintf(stderr, "invalid proposal at frame %u, active %d, rays %d reported %d\n",
                         n, p.output.active, casts, p.output.rays_used);
            std::abort();
        }
        std::copy_n(clip, rig.count, post);
        const bool wrote = finish(rig, key, frame, last, p, clip, post, ok && !refuse);
        last = wrote ? p : Plan{};
        return wrote && last.output.active;
    }

    bool warm() {
        for (int n = 0; n < fps; ++n) if (!tick()) return false;
        return true;
    }
};

bool knee(int fps) {
    Scene s;
    s.fps = fps;
    auto& leg = s.rig.config.legs[0];
    leg.hinges[1] = {axis, -120, 120, 1};
    leg.max_reach_m = std::cos(16*kDegToRad);
    leg.rest_foot_height_m = 1.125f - leg.max_reach_m;
    if (fps == 60) s.rig.config.leg_tuning[0].max_fold_deg_per_s = 60;
    s.flex(0, -32);
    if (!s.warm()) return false;
    auto bend = [&]() {
        return knee_angle(s.last.turns[s.rig.slot[2]-1]);
    };
    const float start = bend();
    s.flex(0, -30);
    if (!s.tick()) return false;
    const float jump = std::abs(bend()-start);
    std::printf("reach %d Hz knee %.4f to %.4f, visible %.1f deg/s, clip %d deg/s\n",
                fps, start, bend(), fps*jump, 2*fps);
    // The maximum reach excludes a straight knee. A continuous solution
    // cannot cross zero even though both endpoint angles are legal.
    return s.last.output.legs[0].land_valid && start < 0 && bend() < 0;
}

bool missing(bool locked, bool narrow) {
    Scene s(2);
    s.right_step = 0.20f;
    auto& t = s.rig.config.leg_tuning[0];
    if (narrow) t.max_ground_delta_m = 0.10f;
    if (locked) t.lock_phase = 0.12f;
    if (!s.warm()) return false;
    if (locked) {
        s.flex(0, -60);
        for (int k = 0; k < 4; ++k) if (!s.tick()) return false;
    }
    const auto before = s.last.output.legs[0];
    if (!before.land_valid) return false;
    s.left_missing = true;
    if (!s.tick() || !s.last.output.legs[1].land_valid) return false;
    const auto lost = s.last.output.legs[0];
    s.left_missing = false;
    if (!locked && !narrow) s.level = -1.30f;
    int active = 0, recovered = 0;
    for (int k = 0; k < 20; ++k) {
        active += s.tick();
        const auto& foot = s.last.output.legs[0];
        if (s.last.output.active && foot.land_valid &&
            std::abs(foot.land_world.y-s.level) < std::abs(foot.land_world.y-s.right_step)) ++recovered;
    }
    std::printf("missing %s valid %d y %.3f, restored %.3f active %d/20 recovered %d/20\n",
                locked ? "locked" : narrow ? "narrow" : "low", lost.land_valid, lost.land_world.y,
                s.level, active, recovered);
    // A short interruption may keep the measured point or use fallback.
    // A synthetic point at the other foot's height is never a measurement.
    const bool held = !lost.land_valid || std::abs(lost.land_world.y-before.land_world.y) < 0.001;
    return held && active == 20 && recovered > 0 && s.last.output.legs[0].land_valid;
}

bool prolonged_loss(bool unknown) {
    Scene s(2);
    s.right_step = 0.20f;
    if (!s.warm()) return false;
    s.left_unknown = unknown;
    s.left_missing = !unknown;
    int supported = 0, fallback = 0, invented = 0;
    for (int k = 0; k < 30; ++k) {
        if (!s.tick()) continue;
        const auto& left = s.last.output.legs[0];
        const auto& right = s.last.output.legs[1];
        if (right.land_valid) ++supported;
        if (left.land_valid && std::abs(left.land_world.y) > 0.001) ++invented;
        if (k >= 15 && !left.land_valid) ++fallback;
    }
    std::printf("long %s, right supported %d/30, left fallback after grace %d/15, invented %d\n",
                unknown ? "Unknown" : "Miss",supported,fallback,invented);
    return supported == 30 && fallback == 15 && invented == 0;
}

bool all_missing() {
    Scene s(8);
    for (int i = 0; i < 8; ++i) s.clip[3*i+1].pos.z = i < 4 ? 0.60f : -0.60f;
    if (!s.warm()) return false;
    s.rear_casts = s.misses = 0;
    s.all_missing = true;
    for (int i = 0; i < 4; ++i) s.clip[3*i+1].rot = turn(axis, -25);
    int active = 0, stale = 0;
    for (int k = 0; k < 60; ++k) {
        if (!s.tick()) continue;
        ++active;
        if (k >= 15) ++stale;
    }
    std::printf("no ground, active %d/60, Miss %d, rear queries %d, active past grace %d\n",
                active,s.misses,s.rear_casts,stale);
    return s.misses > 0 && stale == 0;
}

// Observe the rays reaching a block with four already locked targets.
// Different planners can distribute obstacle probes differently.
bool clearance() {
    Scene s(8);
    for (int i = 0; i < 8; ++i) {
        s.clip[3*i+1].pos.x = 0.20f * (i - 3.5f);
        if (i < 4) s.rig.config.leg_tuning[i].lock_phase = 0.10f;
    }
    if (!s.warm()) return false;
    for (int i = 0; i < 4; ++i) s.flex(i,-60);
    for (int k = 0; k < 5; ++k) if (!s.tick()) return false;
    s.obstacle = true;
    for (int i = 4; i < 8; ++i) s.flex(i,-60);
    for (int k = 0; k < 15; ++k) if (!s.tick()) return false;
    int lanes = 0;
    for (bool hit : s.lanes) lanes += hit;
    std::printf("locked clearance, block hits %d, lanes %d/4, phase %.3f\n",
                s.obstacle_hits,lanes,s.last.output.legs[4].swing_phase);
    for (const auto& a : s.last.output.legs) if (!a.land_valid) return false;
    return true;
}

enum class Terrain { bridge, back, side, step, roof };
bool terrain(Terrain mode) {
    Scene s;
    const bool deck = mode == Terrain::bridge, side = mode == Terrain::side;
    const bool step = mode == Terrain::step, roof = mode == Terrain::roof;
    s.bridge = deck;
    s.roof = roof;
    s.step = step;
    s.level = roof ? 0.20f : 0.f;
    const float pitch = deck ? -30.f : step || roof ? 0.f : 20.f;
    s.frame.body_rot = turn(axis, pitch);
    s.grade = std::tan(pitch*kDegToRad);
    const double speed = deck ? 12*std::cos(pitch*kDegToRad) : step ? 6 : roof ? 0 : side ? 12 : -9;
    for (int k = -2*s.fps; k <= 0; ++k) {
        const double d = k * speed / s.fps;
        const double z = side ? 0 : d;
        double y = z*s.grade;
        if (step && k >= -1) y = (k+2)*0.15;
        s.frame.body_pos = {side ? d : 0,y,z};
        if (!k && !roof) s.flex(0,-60);
        if (!s.tick() && k) return false;
    }
    const auto& a = s.last.output.legs[0];
    const double z = a.land_valid ? a.land_world.z : s.first_z;
    const double expected = deck && z >= 0.5 ? 0.5*s.grade : step && z >= 0 ? 0.30 : s.level + s.grade*z;
    const char* name = deck ? "bridge" : side ? "side" : step ? "step" : roof ? "roof" : "back";
    std::printf("%s active %d z %.4f first ray [%.4f,%.4f] expected %.4f planned %.4f\n",
                name,s.last.output.active,s.first_z,s.first_bottom,s.first_top,expected,a.land_world.y);
    if (!s.last.output.active || !a.land_valid) return false;
    // On two-layer terrain require the walkable surface. The solver can
    // choose its own lead distance and smooth the reported height.
    const double error = std::abs(a.land_world.y-expected);
    if (deck && z > 0.5) return error < std::abs(a.land_world.y-s.grade*z);
    if (roof) return error < std::abs(a.land_world.y-1.30);
    return true;
}

// Once bent, a wide hinge can shorten on either side of straight. A negative
// correction can be flexion when the signed clip bend is already negative.
bool swing_side(float weight) {
    Scene s;
    auto& leg = s.rig.config.legs[0];
    leg.hinges[1] = {axis,-120,120,weight};
    if (!s.warm()) return false;
    s.level = 0.18f;
    s.flex(0,-60);
    for (int k = 0; k <= 20; ++k) if (!s.tick()) return false;
    for (int j = 1; j <= 3; ++j) s.post[j].rot = s.last.turns[s.rig.slot[j]-1];
    const float sole = model(s.post,3).p.y - leg.rest_foot_height_m;
    const auto& a = s.last.output.legs[0];
    std::printf("swing weight %.0f, phase %.3f, sole %.4f, step %.4f\n",
                weight,a.swing_phase,sole,s.level);
    return a.land_valid && std::isfinite(sole);
}

// The rider sits over the feet: a landing ray starts inside them. They are never ground, not for one picture, and the feet stand
// and step on the ground below as if nobody sat there. The numbers are the pegasus's.
bool ridden(float pitch, float speed, float seat) {
    Scene s(2), bare(2);
    for (auto* one : {&s, &bare}) {
        auto& t = one->rig.config.leg_tuning[0];
        t.ray_start_above_m = t.max_ground_delta_m = 2.4f;
        t.ray_max_down_m = 5;
        one->rig.config.leg_tuning[1] = t;
        one->grade = std::tan(pitch*kDegToRad);
        one->frame.body_rot = turn(axis, pitch);
    }
    s.rider = seat;
    s.rider_z += 1.9f*s.grade;  // over these feet however the mount leans
    int refused = 0, high = 0, unlike = 0, lost = 0;
    float top = 0, apart = 0;
    for (int k = 0; k < 3*s.fps; ++k) {
        // One second at rest, one of steps, and a stop.
        const double z = std::clamp(k/double(s.fps) - 1, 0., 1.) * speed;
        for (auto* one : {&s, &bare}) {
            one->frame.body_pos = {0, z*one->grade, z};
            for (int i = 0; i < 2; ++i) {
                const bool steps = k >= s.fps && k < 2*s.fps;
                one->flex(i, steps ? -60*std::max(0.f, std::sin(2*kPi*(2.f*k/s.fps + 0.5f*i))) : 0);
            }
        }
        const bool a = s.tick(), b = bare.tick();
        if (!a || !b) { ++refused; continue; }
        for (int i = 0; i < 2; ++i) {
            const auto& foot = s.last.output.legs[i];
            const auto& same = bare.last.output.legs[i];
            if (!foot.land_valid || !same.land_valid) { ++lost; continue; }
            const float over = float(foot.land_world.y - same.land_world.y);
            top = std::max(top, std::abs(over));
            high += std::abs(over) > 0.02f;
            for (auto* one : {&s, &bare})
                for (int j = 1; j <= 3; ++j) one->post[3*i+j].rot = one->last.turns[one->rig.slot[3*i+j]-1];
            const float d = std::abs(model(s.post, 3*i+3).p.y - model(bare.post, 3*i+3).p.y);
            apart = std::max(apart, d);
            unlike += d > 0.01f;
        }
    }
    std::printf("rider %.2f m up, pitch %.0f, %.0f m/s: %d hits, landings up to %.3f m (%d) and feet up to %.3f m (%d) from an empty "
                "saddle's, without ground %d, refused %d\n", seat, pitch, speed, s.rider_hits, top, high, apart, unlike, lost, refused);
    return s.rider_hits > 0 && !high && !unlike && !lost && !refused;
}

// A solid so low that also the look below starts in it: nothing is known of the ground. The last landing holds for its short
// grace, then the leg stands as in its clip. Never on the solid.
bool ridden_low() {
    Scene s(2);
    auto& t = s.rig.config.leg_tuning[0];
    t.ray_start_above_m = t.max_ground_delta_m = 2.4f;
    t.ray_max_down_m = 5;
    s.rig.config.leg_tuning[1] = t;
    s.level = s.right_step = 0.10f;
    if (!s.warm()) return false;
    const auto before = s.last.output.legs[0];
    s.rider = 0.40f;
    int moved = 0, held = 0;
    for (int k = 0; k < 60; ++k) {
        s.tick();
        for (int i = 0; i < 2; ++i) {
            const auto& foot = s.last.output.legs[i];
            if (!s.last.output.active || !foot.land_valid) continue;
            ++held;
            moved += std::abs(foot.land_world.y - before.land_world.y) > 0.001;
        }
    }
    s.rider = 0;
    const bool back = s.tick() && s.tick() && s.last.output.legs[0].land_valid;
    std::printf("solid at the feet, %d hits, landing held %d of 120, moved %d, back at once %d\n", s.rider_hits, held, moved, back);
    return s.rider_hits > 0 && held > 0 && held < 60 && !moved && back;
}

// A creature walks up a slope and stops. Then it shifts one foot on the spot, as idle clips do. That step lands where the foot
// stood and not a stride up the hill: the foot leaves the ground no further than on level ground.
bool step_on_the_spot(float pitch, int fps) {
    Scene s, level;
    int late = 0;
    float ahead = -100, wrong = 0, apart = 0;
    for (auto* one : {&s, &level}) {
        one->fps = fps;
        one->grade = one == &s ? std::tan(pitch*kDegToRad) : 0;
        one->frame.body_rot = turn(axis, one == &s ? pitch : 0);
    }
    auto pose = [&](float hip, float knee) {
        for (auto* one : {&s, &level}) {
            one->clip[1].rot = turn(axis, hip + knee/2);
            one->clip[2].rot = turn(axis, -knee);
            one->clip[3].rot = turn(axis, -hip + knee/2);
        }
    };
    double z = 0, stands = 0;
    for (int k = 0; k < 9*fps; ++k) {
        const double t = double(k)/fps;
        const float walk = std::clamp((4 - float(t))/0.25f, 0.f, 1.f), step = float(std::fmod(t, 0.8)/0.8);
        // The foot swings forward for the last third of a stride, then goes back under the body.
        const float hip = walk * 22 * (step < 0.65f ? 1 - 2*step/0.65f : -1 + 2*(step-0.65f)/0.35f);
        const float swing = step < 0.65f ? 0 : std::sin(kPi*(step-0.65f)/0.35f);
        const float shift = t > 6 ? std::max(0.f, float(std::sin(2*kPi*(t-6)/1.5))) : 0;
        pose(hip, 60*std::max(walk*swing, shift));
        z += walk*1.6/fps;
        s.frame.body_pos = {0, z*std::cos(pitch*kDegToRad)*s.grade, z*std::cos(pitch*kDegToRad)};
        level.frame.body_pos = {0, 0, z};
        if (!s.tick() || !level.tick()) return false;
        const auto& foot = s.last.output.legs[0];
        if (t < 5.9) stands = s.frame.body_pos.z + rotate(s.frame.body_rot, model(s.clip,3).p).z;
        if (t < 3.7) ahead = std::max(ahead, float(foot.land_world.z - s.frame.body_pos.z));
        if (t < 6 || !foot.land_valid) continue;
        if (!foot.planted && foot.swing_phase > 0.5f) {
            ++late;
            wrong = std::max(wrong, float(std::abs(foot.land_world.y - stands*s.grade)));
        }
        for (auto* one : {&s, &level})
            for (int j = 1; j <= 3; ++j) one->post[j].rot = one->last.turns[one->rig.slot[j]-1];
        apart = std::max(apart, std::abs(model(s.post,3).p.y - model(level.post,3).p.y));
    }
    std::printf("step on the spot, slope %.0f, %d Hz: walking lands %.2f m ahead, %d pictures of steps, planned ground %.3f m wrong, "
                "foot %.3f m from the same step on level ground\n", pitch, fps, ahead, late, wrong, apart);
    return ahead > 0.3f && late > 0 && wrong < 0.05f && apart < 0.03f;
}

// A creature runs along a slope and brakes hard late in a step, with the landing spot already locked. The foot comes down near
// the body and not where the stride would have ended, so it must not wait up there until the lock runs out.
bool brake(float pitch, int fps) {
    Scene s, level;
    s.grade = std::tan(pitch*kDegToRad);
    s.frame.body_rot = turn(axis, pitch);
    s.fps = level.fps = fps;
    const double stop = 3*0.8 + 0.8*(0.65 + 0.35*0.85);
    double z = 0;
    float before = 0, wrong = 0, apart = 0;
    int held = 0;
    for (int k = 0; k < (stop + 0.45)*fps; ++k) {
        const double t = double(k)/fps, braked = std::clamp((t - stop)/0.1, 0., 1.);
        const float step = float(std::fmod(std::min(t, stop), 0.8)/0.8);  // the foot stays up while the body stops
        const float hip = 22 * (step < 0.65f ? 1 - 2*step/0.65f : -1 + 2*(step-0.65f)/0.35f);
        const float knee = step < 0.65f ? 0 : 60*std::sin(kPi*(step-0.65f)/0.35f);
        for (auto* one : {&s, &level}) {
            one->clip[1].rot = turn(axis, hip + knee/2);
            one->clip[2].rot = turn(axis, -knee);
            one->clip[3].rot = turn(axis, -hip + knee/2);
        }
        z += 8*(1 - braked)/fps;
        s.frame.body_pos = {0, z*std::cos(pitch*kDegToRad)*s.grade, z*std::cos(pitch*kDegToRad)};
        level.frame.body_pos = {0, 0, z};
        if (!s.tick() || !level.tick()) return false;
        const auto& foot = s.last.output.legs[0];
        for (auto* one : {&s, &level})
            for (int j = 1; j <= 3; ++j) one->post[j].rot = one->last.turns[one->rig.slot[j]-1];
        const float off = std::abs(model(s.post,3).p.y - model(level.post,3).p.y);
        const float far = std::abs(float(foot.land_world.z - s.frame.body_pos.z - rotate(s.frame.body_rot, model(s.clip,3).p).z));
        if (t < stop) before = foot.planted ? 0 : far;
        if (t < stop + 0.35) continue;
        held += !foot.planted;
        wrong = std::max(wrong, far);
        apart = std::max(apart, off);
    }
    std::printf("brake in a step, slope %.0f, %d Hz: spot %.2f m ahead of the foot, %d pictures later still in the air %.2f m, "
                "foot %.3f m from the same stop on level ground\n", pitch, fps, before, held, wrong, apart);
    return before > 0.3f && held > 0 && wrong < 0.3f && apart < 0.10f;
}

enum class Entry { baseline, refused, flicker, jump };

// The game pose equals the flat clip. Check ownership and finite output on
// each frame and report the visible lag and peak speed without a style limit.
bool entry(Entry mode, int fps) {
    Scene s;
    s.fps = fps;
    s.rig.config.off_state_count = 1;
    s.rig.config.off_states[0] = 11;
    s.rig.config.leg_tuning[0].swing_clearance_m = 0;
    s.flex(0, -80);
    if (!s.warm()) return false;
    if (mode == Entry::jump) {
        s.frame.state_id = 11;
        for (int k = 0; k < fps; ++k) if (s.tick() || s.casts) return false;
        s.frame.state_id = 0;
    }
    float previous = -80, error = 0, speed = 0;
    int peak = 0;
    for (int n = 0; n <= fps/2; ++n) {
        const float angle = -80 + std::min(30.f, 120.f*n/fps);
        s.flex(0, angle);
        const bool refuse = (mode == Entry::refused && n == 0) || (mode == Entry::flicker && n%2 == 0);
        const bool active = s.tick(refuse);
        if (active == refuse || (active && !s.last.output.legs[0].land_valid)) return false;
        const auto q = s.last.committed ? s.last.turns[s.rig.slot[2]-1] : s.clip[2].rot;
        if (!unit(q)) return false;
        const float knee = knee_angle(q);
        const float rate = fps*std::abs(knee-previous);
        if (rate > speed) {
            speed = rate;
            peak = n;
        }
        previous = knee;
        error = std::max(error, std::abs(knee-angle));
    }
    const char* name = mode == Entry::baseline ? "baseline" : mode == Entry::refused ? "one" :
                       mode == Entry::flicker ? "alternating" : "jump";
    std::printf("flat %s %d Hz, max error %.4f, knee peak %.2f deg/s at %d, clip 120 deg/s\n",
                name,fps,error,speed,peak);
    return true;
}
} // namespace

int main() {
    int failures = 0;
    const auto check = [&](bool ok, const char* scenario) {
        if (!ok) {
            std::fprintf(stderr, "walker contract failed in %s\n",scenario);
            ++failures;
        }
    };
    for (int fps : {60,240}) check(knee(fps),"reach continuity");
    check(missing(false,false),"low floor reacquisition");
    check(missing(false,true),"narrow ground tolerance");
    check(missing(true,false),"locked target recovery");
    check(prolonged_loss(false),"one leg over a gap");
    check(prolonged_loss(true),"one leg with an unavailable query");
    check(all_missing(),"all ground removed");
    check(clearance(),"eight supported legs");
    for (auto mode : {Terrain::bridge,Terrain::back,Terrain::side,Terrain::step,Terrain::roof})
        check(terrain(mode),"terrain support");
    for (float pitch : {0.f,-30.f,-15.f,15.f,30.f})
        for (float speed : {0.f,3.f,-3.f,9.f}) check(ridden(pitch,speed,1.3f),"ground under the rider");
    check(ridden_low(),"a solid at the feet");
    for (float pitch : {-25.f,25.f}) for (int fps : {60,144}) {
        check(step_on_the_spot(pitch,fps),"a step while standing");
        check(brake(pitch,fps),"a stop in the middle of a step");
    }
    for (float weight : {-1.f,1.f}) check(swing_side(weight),"wide swing");
    for (int fps : {20,60,120,240})
        for (auto mode : {Entry::baseline,Entry::refused,Entry::flicker,Entry::jump})
            check(entry(mode,fps),"fade ownership");
    std::printf("walker review contract failures %d\n",failures);
    std::fflush(stdout);
    assert(failures == 0);
    return failures ? 1 : 0;
}
