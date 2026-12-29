// SPDX-License-Identifier: MIT
// Standalone regression cases for the walker handoff. Keep each failure visible
// so a change in one scenario cannot mask a different one. The tuning cases
// exercise the corrections scheduled for the 16:30 ET walker on December 29.
#include <cstdio>
#include <cstring>
#include "../leg_plan.h"
#include "../leg_walk.h"

namespace {
using namespace kcr::legs;
constexpr Vec3 axis{-1,0,0};

struct Scene {
    Rig r{};
    Joint clip[4]{}, solved[4]{}, visible[4]{};
    FrameInput frame{};
    Plan last{}, current{};
    int rate = 60, sample = 0, rays = 0, misses = 0, swing = 0;
    float surface = 0, grade = 0, knee = 0;
    bool unknown = false;
    double ahead = 0, top = 0, floor = 0;
    LegConfig& leg() { return r.config.legs[0]; }
    LiveTuning& tune() { return r.config.leg_tuning[0]; }

    Scene() {
        r.count = 4;
        r.config.leg_count = 1;
        r.config.per_leg = true;
        auto& l = leg();
        l.joint_count = 3;
        l.ankle_index = 2;
        l.hinges[1] = {axis, -120, 0, -1};
        l.min_reach_m = 0;
        l.max_reach_m = 1;
        l.rest_foot_height_m = 0.125f;
        for (int k = 0; k < 3; ++k) {
            l.joints[k] = k + 1;
            clip[k + 1].parent = k;
            clip[k + 1].pos = k ? Vec3{0,-0.5f,0} : Vec3{0.24f,1.125f,0.30f};
        }
    }

    static GroundSample cast(void* raw, double, double y_top, double z, float span) {
        auto& s = *static_cast<Scene*>(raw);
        ++s.rays;
        if (s.unknown) return {};
        float y = static_cast<float>(s.surface + s.grade*z);
        if (y > y_top || y < y_top - span) {
            if (!s.misses++) {
                s.ahead = z - s.frame.body_pos.z;
                s.top = y_top - s.frame.body_pos.y;
                s.floor = y - s.frame.body_pos.y;
            }
            return {GroundStatus::Miss};
        }
        const float ny = 1/std::sqrt(1 + s.grade*s.grade);
        return {GroundStatus::Hit, y, {0,ny,-s.grade*ny}};
    }

    bool tick(float fold = 0) {
        if (!sample && !valid_rig(r)) return false;
        clip[1].rot = clip[3].rot = turn(axis, -fold/2);
        clip[2].rot = turn(axis, fold);
        const auto n = static_cast<uint32_t>(++sample);
        Stamp key{1,1,n,42,1,1,n,1000000000 + std::llround(1.e9*n/rate)};
        current = {};
        rays = 0;
        if (!propose(r, key, frame, clip, solved, last, current, &Scene::cast, this, &kiln::leg_walk::step)) return false;
        std::copy_n(clip, 4, visible);
        if (!finish(r, key, frame, last, current, clip, visible, true) || !current.output.active) return false;
        float bend_deg;
        Transform pose[kMaxChainJoints];
        chain_pose(leg(), solved, pose);
        if (!hinge_bend(leg(), solved, pose, 1, axis, bend_deg)) return false;
        knee = std::max(knee, std::abs(bend_deg - fold));
        if (!current.output.legs[0].planted) ++swing;
        last = current;
        return true;
    }
};

bool climb(int fps, float speed, float ahead) {
    Scene s;
    s.rate = fps;
    s.tune().plan_ahead_s = ahead;
    const float angle = 20 * kDegToRad;
    s.grade = std::tan(angle);
    s.frame.body_rot = turn(axis, 20);
    for (int k = 0; k <= 2*fps; ++k) {
        const double time = double(k)/fps;
        s.frame.body_pos.z = speed * time * std::cos(angle);
        s.frame.body_pos.y = s.frame.body_pos.z * s.grade;
        // One second of measured grade before the first lift. Flex smoothly, then return to rest.
        const float phase = std::clamp((static_cast<float>(time)-1)/0.45f, 0.f, 1.f);
        const float v = std::sin(kPi*phase);
        if (!s.tick(-70*v*v)) {
            std::printf("climb %d Hz speed %.1f ahead %.2f rejected frame %d active %d miss %d forward %.4f top %.4f surface %.4f\n",
                        fps, speed, ahead, k, s.current.output.active, s.misses, s.ahead, s.top, s.floor);
            return false;
        }
    }
    std::printf("climb %d Hz speed %.1f ahead %.2f passed, misses %d\n",fps,speed,ahead,s.misses);
    return s.swing > 0 && s.last.output.legs[0].planted;
}

// At 144 Hz the frame after lift is at 0.01543 of a 0.45 s swing, between
// the two requested windows. A clamped 0.02 floor makes both poses identical.
bool window(bool align) {
    Quat after[2]{};
    for (int i = 0; i < 2; ++i) {
        Scene s;
        s.rate = 144;
        s.surface = 0.08f;
        s.grade = align ? 0.12f : 0;
        s.tune().max_aim_deg_per_s = s.tune().max_foot_deg_per_s = 3600;
        const float phase = i ? 0.02f : 0.01f;
        if (align) s.tune().foot_align_phase = phase;
        else s.tune().stance_release_phase = phase;
        for (int k = 0; k < 60; ++k) {
            if (!align) s.frame.body_pos.z = k * 0.002;
            if (!s.tick()) return false;
        }
        if (!s.tick(-60) || !s.tick(-60)) return false;
        float u = s.last.output.legs[0].swing_phase;
        if (!(u > 0.01f && u < 0.02f)) return false;
        after[i] = s.solved[align ? 3 : 1].rot;
    }
    const auto q = product(after[0], inverse(after[1]));
    float d = 2 * kRadToDeg * std::atan2(length({q.x,q.y,q.z}), std::abs(q.w));
    std::printf("%s window difference %.5f degrees\n",align ? "alignment" : "release",d);
    return d > 0.001f;
}

int boundaries() {
    int failures = 0;
    for (float threshold : {0.02f,0.f}) {
        Scene s;
        s.tune().land_threshold_m = threshold;
        bool ok = true;
        for (int k=0; k<90; ++k) ok &= s.tick(k>=6 && k<18 ? -60.f : 0.f);
        const auto& a=s.last.output.legs[0];
        std::printf("threshold %.2f active %d swinging %d/90 final planted %d phase %.3f\n",threshold,ok,s.swing,a.planted,a.swing_phase);
        if (!ok || !s.swing || !a.planted || a.swing_phase != 0) ++failures;
    }
    for (float cap : {90.f,0.f,0.01f}) {
        Scene s;
        s.leg().rest_foot_height_m = 1.125f - std::cos(30 * kDegToRad);
        s.tune().max_fold_delta_deg = cap;
        s.surface = 0.12f;
        bool ok = true;
        for (int k=0; k<90; ++k) ok &= s.tick(-60);
        std::printf("fold cap %.3f active %d peak %.4f\n",cap,ok,s.knee);
        if (!ok || s.knee > cap+0.001f || (cap == 90 && s.knee < 1)) ++failures;
    }
    for (float delta : {0.05f,0.25f}) {
        Scene s;
        s.surface = 0.12f;
        s.tune().max_ground_delta_m = delta;
        const bool ok = s.tick();
        std::printf("ground delta %.2f active %d\n",delta,ok);
        if (ok != (delta >= s.surface)) ++failures;
    }
    failures += !window(true);
    failures += !window(false);
    return failures;
}

int main_cases() {
    int failures = 0;
    for (int fps : {30,60,144}) {
        failures += !climb(fps,6,0.30f);
        for (float ahead : {0.18f,0.30f,0.45f}) failures += !climb(fps,12,ahead);
    }
    for (float y : {0.f,0.1f}) {
        Scene s;
        s.leg().max_reach_m = 0.95f;
        s.surface = y;
        const bool ok=s.tick();
        const auto delta = sub(model(s.solved,3).p,model(s.solved,1).p);
        std::printf("reach 0.95 ground %.2f active %d accepted %d actual %.6f\n",y,s.current.output.active,ok,length(delta));
        if (!ok) ++failures;
    }
    for (float lo : {0.f,-120.f}) {
        Scene s;
        s.leg().hinges[1] = {axis,lo,120,1};
        s.surface = 0.1f;
        bool ok=true;
        for (int k=0;k<90;++k) ok &= s.tick();
        std::printf("fold [%.0f,120] active %d peak %.4f sole error %.5f\n",lo,ok,s.knee,model(s.solved,3).p.y - s.leg().rest_foot_height_m - s.surface);
        if (!ok || s.knee < 1) ++failures;
    }
    for (float lock : {0.12f,1.f}) {
        Scene s;
        s.tune().lock_phase = lock;
        int unanswered = 0;
        for (int k=0;k<50;++k) {
            s.unknown = k>=8;
            const bool ok=s.tick(k>=7 ? -60.f : 0.f);
            if (s.unknown) unanswered += s.rays;
            if (!ok) break;
        }
        std::printf("lock %.2f at frame %d active %d unknown rays %d timer %.4f\n",lock,s.sample,s.current.output.active,unanswered,s.current.state.legs[0].smooth_ground_y);
        if (s.sample > 24) ++failures;
    }
    return failures;
}
} // namespace

int main(int argc, char** argv) {
    const int ordinary = argc > 1 && std::strcmp(argv[1], "tuning") == 0 ? 0 : main_cases();
    const int pending = argc > 1 && std::strcmp(argv[1], "motion") == 0 ? 0 : boundaries();
    std::printf("walker failures %d, boundary cases for 16:30 ET %d\n",ordinary,pending);
    return (ordinary || pending) ? 1 : 0;
}
