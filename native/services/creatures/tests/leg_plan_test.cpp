// SPDX-License-Identifier: MIT
#include <cassert>
#include <limits>
#include <thread>
#include "../leg_plan.h"
#include "../leg_reference.h"

namespace {
using namespace kcr::legs;
constexpr float nan_value = std::numeric_limits<float>::quiet_NaN();
struct Course {
    Rig rig{};
    Joint mixed[max_joints]{}, scratch[max_joints]{}, post[max_joints]{};
    Plan prev{}, trial{};
    FrameInput frame{};
    Stamp key{1, 2, 1, 42, 4, 5, 1, 1000000000};
    GroundStatus status = GroundStatus::Hit;
    int casts = 0;

    explicit Course(int count = 1) {
        rig.count = 1 + 3*count;
        auto& c = rig.config;
        c.leg_count = count;
        c.per_leg = true;
        for (int i = 0; i < count; ++i) {
            auto& l = c.legs[i];
            l.joint_count = 3;
            l.ankle_index = 2;
            l.max_reach_m = 2;
            l.hinges[1] = {{-1, 0, 0}, -120, 0, -1};
            for (int j = 0; j < 3; ++j) {
                const int index = 1 + 3*i + j;
                l.joints[j] = static_cast<int16_t>(index);
                mixed[index].parent = j == 0 ? 0 : index-1;
                mixed[index].pos.y = j == 0 ? 2.f : -1.f;
            }
        }
        assert(valid_rig(rig));
    }
    static GroundSample query(void* ctx, double, double, double, float) {
        auto& c = *static_cast<Course*>(ctx);
        ++c.casts;
        return {c.status, 0.2f, {0, 1, 0}};
    }
    template<class Solve>
    bool run(Solve solver) {
        casts = 0;
        return propose(rig, key, frame, mixed, scratch, prev, trial, &query, this, solver);
    }
    bool run() { return run(&kiln::leg_walk::step); }
    bool commit(bool ok) {
        std::copy_n(mixed, rig.count, post);
        // Generic knee intentionally outside the planner's limit.
        post[2].rot = turn({-1, 0, 0}, 40);
        const auto before = prev.committed ? prev.turns[1] : post[2].rot;
        const bool blending = !prev.committed || prev.output.active != ok || !prev.complete[0];
        const bool wrote = finish(rig, key, frame, prev, trial, mixed, post, ok);
        const auto after = wrote ? trial.turns[1] : post[2].rot;
        if (blending) {
            const auto& t = rig.config.for_leg(0);
            const float duration = ok ? t.blend_in_s : t.blend_out_s;
            const float delta = 2*kRadToDeg*std::acos(std::min(1.f, std::abs(dot(before, after))));
            assert(delta <= 180.f/60/duration + 0.01f);
        }
        if (wrote) prev = trial;
        else prev = {};
        ++key.counter;
        ++key.step;
        key.ns += 16666667;
        return wrote;
    }
};

void checks() {
    Course c(8);
    assert(c.run() && c.casts == 8 && c.trial.output.leg_count == 8);
    for (int fault = 0; fault < 9; ++fault) {
        assert(!c.run([&](const RigConfig& r, CreatureState& s, const FrameInput& f, Joint* j, int n, GroundQueryFn q, void* ctx) {
            auto o = step(r, s, f, j, n, q, ctx);
            switch (fault) {
            case 0: j[n-1].rot.y = nan_value; break;
            case 1: j[0].rot.x = 0.01f; break;
            case 2: j[2].rot = turn({-1, 0, 0}, 30); break;
            case 3: j[3].pos.x = 1; break;
            case 4: ++o.leg_count; break;
            case 5: o.legs[7].land_world.x = nan_value; break;
            case 6: j[4].rot.w = 2; break;
            case 7: q(ctx, 0, 1, 0, 2); break;
            case 8: o.legs[5].land_valid = false; break;
            }
            return o;
        }));
        assert(c.casts == 8);
    }
    c.mixed[4].parent = 2;
    assert(!c.run() && !c.casts);
    c.mixed[4].parent = 0;
    c.frame.body_scale = {1, 2, 1};
    assert(!c.run() && !c.casts);
    c.frame.body_scale = {1, 1, 1};
    c.rig.config.legs[1].joints[0] = 1;
    assert(!valid_rig(c.rig));
    c.rig.config.legs[1].joints[0] = 4;
    c.rig.config.legs[0].hinges[1].axis.x = nan_value;
    assert(!valid_rig(c.rig));
}
void transient() {
    Course c;
    for (int i = 0; i < 24; ++i) {
        c.frame.body_pos.z += 0.16;
        assert(c.run() && c.commit(true));
    }
    assert(c.prev.complete[0]);
    const auto held = c.prev.output.legs[0].land_world;
    c.status = GroundStatus::Unknown;
    assert(c.run() && c.trial.output.legs[0].land_world.z == held.z && c.commit(true));
    c.status = GroundStatus::Hit;
    // Corruption in one output frame must never reach either the pose or planner history.
    assert(!c.run([](const RigConfig& r, CreatureState& s, const FrameInput& f, Joint* j, int n, GroundQueryFn q, void* ctx) {
        auto o = step(r, s, f, j, n, q, ctx);
        j[2].rot.w = nan_value;
        s.prev_body_pos.y = nan_value;
        return o;
    }));
    assert(c.commit(false) && unit(c.prev.turns[1]) && finite(c.prev.state.prev_body_pos));
    assert(c.run() && c.commit(true));
    c.status = GroundStatus::Unknown;
    bool active = false;
    for (int i = 0; i < 18; ++i) {
        active = c.run();
        if (i < 14) assert(active);
        assert(c.commit(active));
    }
    assert(!active && !c.prev.output.active);
    for (int i = 0; i < 12; ++i) c.commit(false);
    assert(!c.prev.committed);
    c.status = GroundStatus::Hit;
    assert(c.run() && c.commit(true));
    assert(continuous(c.prev, c.key, c.frame.body_pos));
    for (int field = 0; field < 8; ++field) {
        Stamp wrong = c.key;
        switch (field) {
        case 0: ++wrong.entity; break;
        case 1: ++wrong.step; break;
        case 2: ++wrong.generation; break;
        case 3: ++wrong.graph; break;
        case 4: ++wrong.rig; break;
        case 5: ++wrong.instance; break;
        case 6: ++wrong.counter; break;
        case 7: wrong.ns += 260000000; break;
        }
        assert(!continuous(c.prev, wrong, c.frame.body_pos));
    }
    assert(!continuous(c.prev, c.key, {100, 0, 0}));
    c.status = GroundStatus::Miss;
    assert(!c.run());
}
}  // namespace
int main() {
    checks();
    std::thread a(transient), b(transient);
    a.join();
    b.join();
}
