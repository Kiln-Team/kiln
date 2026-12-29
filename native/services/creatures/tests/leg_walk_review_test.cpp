// SPDX-License-Identifier: MIT
// Adversarial cases for the 41e956ab2 walker. Run this standalone until
// the pending fixes land. Each failure is independent of the other cases.
#include <cstdio>
#include <cstdlib>
#include "../leg_plan.h"
#include "../leg_walk.h"

namespace {
using namespace kcr::legs;
constexpr Vec3 axis{-1, 0, 0};
constexpr int capacity = 1 + 3 * kMaxLegs;

struct Scene {
    Rig rig{};
    Joint clip[capacity]{}, solved[capacity]{}, post[capacity]{};
    FrameInput frame{};
    Plan last{};
    int fps = 60, number = 0, casts = 0, rear_casts = 0, misses = 0;
    float level = 0, grade = 0, right_step = 0;
    bool left_missing = false, all_missing = false, bridge = false, roof = false, step = false;
    bool obstacle = false;
    int obstacle_hits = 0;
    double first_top = 0, first_bottom = 0, first_z = 0;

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
        if (s.obstacle && x > 0 && z > 0.40 && z < 0.68) {
            ++s.obstacle_hits;
            y = 0.30f;
        }
        if (s.step && z >= 0) y = 0.30f;
        if (s.roof && top >= 1.30) y = 1.30f;
        if (s.all_missing || (s.left_missing && x < 0) || y > top || y < top-span) {
            ++s.misses;
            return {GroundStatus::Miss};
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
        if (casts != p.output.rays_used || casts > kMaxRaysPerFrame) std::abort();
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
        const Quat q = s.last.turns[s.rig.slot[2]-1];
        return -2*std::atan2(q.x, q.w)*kRadToDeg;
    };
    const float start = bend();
    s.flex(0, -30);
    if (!s.tick()) return false;
    const float jump = std::abs(bend()-start);
    std::printf("reach %d Hz knee %.4f to %.4f, visible %.1f deg/s, clip %d deg/s\n",
                fps, start, bend(), fps*jump, 2*fps);
    return s.last.output.legs[0].planted && jump <= 2.1f;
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
    s.left_missing = true;
    if (!s.tick() || !s.last.output.legs[1].land_valid) return false;
    const auto lost = s.last.output.legs[0];
    s.left_missing = false;
    if (!locked && !narrow) s.level = -1.30f;
    int active = 0, recovered = 0;
    for (int k = 0; k < 20; ++k) {
        active += s.tick();
        const auto& foot = s.last.output.legs[0];
        if (s.last.output.active && foot.land_valid && std::abs(foot.land_world.y-s.level) < 0.01) ++recovered;
    }
    std::printf("missing %s valid %d y %.3f, restored %.3f active %d/20 recovered %d/20\n",
                locked ? "locked" : narrow ? "narrow" : "low", lost.land_valid, lost.land_world.y,
                s.level, active, recovered);
    return !lost.land_valid && active == 20 && recovered > 0;
}

bool all_missing() {
    Scene s(8);
    for (int i = 0; i < 8; ++i) s.clip[3*i+1].pos.z = i < 4 ? 0.60f : -0.60f;
    if (!s.warm()) return false;
    s.rear_casts = s.misses = 0;
    s.all_missing = true;
    for (int i = 0; i < 4; ++i) s.clip[3*i+1].rot = turn(axis, -25);
    int active = 0;
    for (int k = 0; k < 60; ++k) active += s.tick();
    std::printf("no ground, active %d/60, Miss %d, rear queries %d\n",active,s.misses,s.rear_casts);
    return active < 16 && !s.last.output.active;
}

// Four already locked targets must not consume every obstacle query for
// the other four legs throughout the entire early swing window.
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
    int detected = 0;
    for (int i = 4; i < 8; ++i) {
        const auto& a = s.last.state.legs[i];
        if (a.has_mid_ground && a.max_mid_ground_y > 0.29f) ++detected;
    }
    std::printf("locked clearance, block queries %d, detected %d/4, phase %.3f\n",
                s.obstacle_hits,detected,s.last.output.legs[4].swing_phase);
    return detected == 4;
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
    const double expected = deck ? 0.5*s.grade : step ? 0.30 : s.level + s.grade*s.first_z;
    const char* name = deck ? "bridge" : side ? "side" : step ? "step" : roof ? "roof" : "back";
    std::printf("%s active %d z %.4f first ray [%.4f,%.4f] expected %.4f planned %.4f\n",
                name,s.last.output.active,s.first_z,s.first_bottom,s.first_top,expected,a.land_world.y);
    return s.last.output.active && a.land_valid && std::abs(a.land_world.y-expected) < 0.02;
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
    return !a.planted && a.land_valid && sole > s.level;
}

enum class Entry { baseline, refused, flicker, jump };

// On level ground both the uncorrected walk and the game follow this clip.
// A reversal of the fade can therefore preserve its motion exactly.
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
        if (active == refuse) return false;
        const auto q = s.last.committed ? s.last.turns[s.rig.slot[2]-1] : s.clip[2].rot;
        const float knee = -2*std::atan2(q.x,q.w)*kRadToDeg;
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
    return error < 0.1f && speed < 121;
}
} // namespace

int main() {
    int failures = 0;
    for (int fps : {60,240}) failures += !knee(fps);
    failures += !missing(false,false);
    failures += !missing(false,true);
    failures += !missing(true,false);
    failures += !all_missing();
    failures += !clearance();
    for (auto mode : {Terrain::bridge,Terrain::back,Terrain::side,Terrain::step,Terrain::roof})
        failures += !terrain(mode);
    for (float weight : {-1.f,1.f}) failures += !swing_side(weight);
    for (int fps : {20,60,120,240})
        for (auto mode : {Entry::baseline,Entry::refused,Entry::flicker,Entry::jump})
            failures += !entry(mode,fps);
    std::printf("walker review failures %d\n",failures);
    return failures ? 1 : 0;
}
