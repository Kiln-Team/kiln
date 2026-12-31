// SPDX-License-Identifier: MIT
// kiln.screen's effect list on its own: ranges, the envelope, order, the limit, and threads against the render thread. tests/run.sh builds it with
// sanitizers. The maths on a GPU: test_gpu.py.
#include <atomic>
#include <cmath>
#include <cstdio>
#include <thread>
#include <vector>

#include "../core.h"

using namespace kscreen;

static int g_fails = 0;
static void check(bool ok, const char* what) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_fails;
}
static bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }

static float weight_at(Mixer& m, double t) {
    GpuFrame f{};
    return m.compose(t, f) ? f.effects[0].shape[3] : 0.0f;
}

// effect_info's read, as the table gives it (since 1.0)
static bool info_of(const Mixer& m, uint32_t h, KilnScreenEffectInfo* i) {
    *i = KilnScreenEffectInfo{};
    i->size = sizeof *i;
    return m.info(h, i);
}

int main() {
    {
        KilnScreenEffect e = kiln_screen_effect_defaults();
        e.exposure = 100;
        e.contrast = NAN;
        e.saturation = -1;
        e.gamma = 0;
        e.temperature = INFINITY;
        e.strength = 2;
        e.tint[3] = 7;
        e.seconds = -5;
        e.fade_in = -1;
        e.vignette_softness = 0;
        const KilnScreenEffect s = sanitize(e);
        check(s.exposure == 8 && s.contrast == 1 && s.saturation == 0 && near(s.gamma, 0.1f), "values are clamped, and a NaN reads as no change");
        check(s.temperature == 0 && s.strength == 1 && s.tint[3] == 1 && s.seconds == -1 && s.fade_in == 0 && s.vignette_softness > 0, "the other ranges too");
    }
    {
        Mixer m;
        KilnScreenEffect e = kiln_screen_effect_defaults();
        e.fade_in = 1;
        e.seconds = 1;
        e.fade_out = 1;
        const uint32_t h = m.play(1, e);
        check(h != 0 && m.playing(h), "a play gives a handle");
        check(near(weight_at(m, 10.0), 0), "its clock starts at the first compose that sees it");
        check(near(weight_at(m, 10.5), 0.5f), "half way up the fade in");
        check(near(weight_at(m, 11.5), 1), "full");
        check(near(weight_at(m, 12.5), 0.5f), "half way down the fade out");
        check(m.playing(h), "it plays until it has faded");
        check(near(weight_at(m, 13.0), 0) && !m.playing(h) && m.count() == 0, "then it is gone");
        check(!m.stop(h, false), "stopping what ended says so");
    }
    {
        Mixer m;
        KilnScreenEffect e = kiln_screen_effect_defaults();
        e.fade_in = 1;
        e.fade_out = 2;
        const uint32_t h = m.play(1, e);
        weight_at(m, 0);
        check(near(weight_at(m, 0.5), 0.5f), "half way up");
        check(m.stop(h, false), "a stop in the fade in");
        check(near(weight_at(m, 0.5), 0.5f), "fades from where it was");
        check(near(weight_at(m, 1.5), 0.25f), "over its fade out");
        check(near(weight_at(m, 2.5), 0) && m.count() == 0, "and ends");
    }
    {
        Mixer m;
        KilnScreenEffect e = kiln_screen_effect_defaults();
        e.seconds = -1;
        const uint32_t h = m.play(1, e);
        check(near(weight_at(m, 0), 1), "no fade in: full at once");
        check(near(weight_at(m, 1000), 1), "until stopped means until stopped");
        check(m.set_strength(h, 0.25f) && near(weight_at(m, 1001), 0.25f), "strength changes while it plays");
        check(m.stop(h, false) && near(weight_at(m, 1001), 0) && m.count() == 0, "no fade out: gone at the stop");
    }
    {
        Mixer m;
        KilnScreenEffect e = kiln_screen_effect_defaults();
        e.fade_out = 1;
        const uint32_t h = m.play(1, e);
        check(m.stop(h, false) && m.count() == 0, "stopped before it was ever seen: never shows");
        const uint32_t h2 = m.play(1, e);
        weight_at(m, 0);
        check(m.stop(h2, true) && m.count() == 0, "immediate: gone");
    }
    {
        Mixer m;
        KilnScreenEffect e = kiln_screen_effect_defaults();
        e.order = 5;
        e.exposure = 1;
        m.play(1, e);
        e.order = -5;
        e.exposure = 2;
        m.play(1, e);
        e.order = 5;
        e.exposure = 3;
        m.play(1, e);
        GpuFrame f{};
        check(m.compose(0, f) == 3, "three play");
        check(near(f.effects[0].grade[0], 4) && near(f.effects[1].grade[0], 2) && near(f.effects[2].grade[0], 8), "lower order first, among equals the older first");
    }
    {
        Mixer m;
        KilnScreenEffect e = kiln_screen_effect_defaults();
        for (uint32_t i = 0; i < KILN_SCREEN_MAX_EFFECTS; ++i) m.play(i == 0 ? 2 : 1, e);
        check(m.play(1, e) == 0, "one beyond the limit is refused");
        check(m.stop_owner(1, true) == KILN_SCREEN_MAX_EFFECTS - 1 && m.count() == 1, "an owner's effects stop together, and no one else's");
    }
    {
        // grey stays as bright at any temperature, and the colours convert as sRGB says
        KilnScreenEffect e = kiln_screen_effect_defaults();
        e.temperature = 1;
        const GpuEffect g = to_gpu(sanitize(e), 1);
        check(near(0.2126f * g.balance[0] + 0.7152f * g.balance[1] + 0.0722f * g.balance[2], 1) && g.balance[0] > g.balance[2], "warm: more red, same brightness");
        check(near(srgb_to_linear(1), 1) && near(srgb_to_linear(0), 0) && near(srgb_to_linear(0.5f), 0.2140f, 0.001f), "sRGB to linear");
    }
    {
        // effect_info (since 1.0): the strength it plays at, and how much of it the last frame showed
        Mixer m;
        KilnScreenEffect e = kiln_screen_effect_defaults();
        e.strength = 0.6f;
        e.fade_in = 1;
        e.seconds = 1;
        e.fade_out = 1;
        const uint32_t h = m.play(1, e);
        KilnScreenEffectInfo i;
        check(info_of(m, h, &i) && near(i.strength, 0.6f), "info: the strength it was played with");
        check(i.shown == 0 && i.phase == KILN_SCREEN_PHASE_WAITING && i.seconds_in == 0 && i.size == sizeof i, "info: before its first frame nothing shown, waiting");
        check(m.set_strength(h, 0.5f) && info_of(m, h, &i) && near(i.strength, 0.5f) && i.shown == 0, "info: a set_strength reads back at once; shown waits for a frame");
        weight_at(m, 10.0);
        check(info_of(m, h, &i) && i.shown == 0 && i.phase == KILN_SCREEN_PHASE_FADING_IN && i.seconds_in == 0, "info: its first frame, fading in from 0");
        check(near(weight_at(m, 10.5), 0.25f) && info_of(m, h, &i) && near(i.shown, 0.25f) && i.phase == KILN_SCREEN_PHASE_FADING_IN &&
                  near(static_cast<float>(i.seconds_in), 0.5f),
              "info: half way up, shown is the strength times the fade");
        check(near(weight_at(m, 11.5), 0.5f) && info_of(m, h, &i) && near(i.shown, 0.5f) && i.phase == KILN_SCREEN_PHASE_HOLDING &&
                  near(static_cast<float>(i.seconds_in), 1.5f),
              "info: at full, shown is the strength");
        check(m.set_strength(h, 0.8f) && info_of(m, h, &i) && near(i.strength, 0.8f) && near(i.shown, 0.5f), "info: a new strength at once, shown as the last frame drew it");
        check(near(weight_at(m, 12.5), 0.4f) && info_of(m, h, &i) && near(i.shown, 0.4f) && near(i.strength, 0.8f) && i.phase == KILN_SCREEN_PHASE_FADING_OUT,
              "info: fading out it still answers, its strength not faded");
        weight_at(m, 13.0);
        check(!info_of(m, h, &i) && !m.playing(h), "info: none once it has faded out");
    }
    {
        Mixer m;
        KilnScreenEffect e = kiln_screen_effect_defaults();
        e.strength = 2;
        const uint32_t h = m.play(1, e);
        KilnScreenEffectInfo i;
        check(info_of(m, h, &i) && i.strength == 1, "info: the strength as play clamped it");
        check(m.set_strength(h, -1) && info_of(m, h, &i) && i.strength == 0, "info: and as set_strength clamped it");
        check(m.set_strength(h, NAN) && info_of(m, h, &i) && i.strength == 0, "info: a NaN strength changes nothing");
        check(near(weight_at(m, 0), 0) && info_of(m, h, &i) && i.shown == 0 && i.phase == KILN_SCREEN_PHASE_HOLDING, "info: no fade in: at full from its first frame; strength 0 shows nothing");
        check(m.stop(h, true) && !info_of(m, h, &i), "info: none after an immediate stop");
        check(!info_of(m, 9999, &i) && !info_of(m, 0, &i), "info: none for a handle that never played");
    }
    {
        Mixer m;
        KilnScreenEffect e = kiln_screen_effect_defaults();
        e.fade_out = 2;
        const uint32_t h = m.play(1, e);
        KilnScreenEffectInfo i;
        weight_at(m, 0);
        check(m.stop(h, false) && info_of(m, h, &i) && i.phase == KILN_SCREEN_PHASE_HOLDING, "info: a stop shows from the next frame");
        check(near(weight_at(m, 1), 1) && info_of(m, h, &i) && i.phase == KILN_SCREEN_PHASE_FADING_OUT && near(i.shown, 1), "info: that frame starts its fade out");
        check(near(weight_at(m, 2), 0.5f) && info_of(m, h, &i) && near(i.shown, 0.5f) && near(i.strength, 1) && near(static_cast<float>(i.seconds_in), 2),
              "info: half way down the fade out");
        check(m.stop(h, true) && !info_of(m, h, &i), "info: an immediate stop while it fades out: none");
        const uint32_t h2 = m.play(1, e);
        check(m.stop(h2, false) && !info_of(m, h2, &i), "info: stopped before its first frame: none");
    }
    {
        Mixer m;
        KilnScreenEffect e = kiln_screen_effect_defaults();
        e.seconds = 1;
        const uint32_t h = m.play(1, e);
        KilnScreenEffectInfo i;
        weight_at(m, 0);
        check(info_of(m, h, &i) && i.phase == KILN_SCREEN_PHASE_HOLDING, "info: at full for its seconds");
        weight_at(m, 1);
        check(!info_of(m, h, &i), "info: none once its length has run, with no fade out");
    }
    {
        // between the world and the UI (since 1.1.1): two places, each with frames of its own
        Mixer m;
        KilnScreenEffect e = kiln_screen_effect_defaults();
        e.exposure = 1;
        const uint32_t over = m.play(1, e);
        e.place = KILN_SCREEN_PLACE_WORLD;
        e.exposure = 2;
        e.fade_in = 1;
        e.fade_out = 1;
        const uint32_t under = m.play(1, e);
        check(m.count() == 2 && m.count(KILN_SCREEN_PLACE_WORLD) == 1 && m.count(KILN_SCREEN_PLACE_SCREEN) == 1, "place: one plays at each");
        GpuFrame f{};
        KilnScreenEffectInfo i;
        check(m.compose(5, f) == 1 && near(f.effects[0].grade[0], 2) && info_of(m, under, &i) && i.phase == KILN_SCREEN_PHASE_WAITING, "place: a present draws the one over everything alone");
        check(m.compose_world(10, {}, f) == 0 && m.compose_world(10.5, {}, f) == 1 && near(f.effects[0].grade[0], 4) && near(f.effects[0].shape[3], 0.5f),
              "place: the world's frame draws the other, its clock from its own first frame");
        m.pass_time_without_world(12);
        check(info_of(m, under, &i) && i.phase == KILN_SCREEN_PHASE_HOLDING, "no world: time goes on");
        check(m.stop(under, false), "no world: stopped");
        m.pass_time_without_world(12);
        m.pass_time_without_world(13.5);
        check(!m.playing(under) && m.playing(over), "no world: its fade out ends all the same");
        const uint32_t waits = m.play(1, e);
        m.pass_time_without_world(20);
        check(info_of(m, waits, &i) && i.phase == KILN_SCREEN_PHASE_WAITING, "no world: one that hasn't begun waits for it");
        check(m.clear(KILN_SCREEN_PLACE_WORLD) == 1 && m.count() == 1 && m.playing(over), "clear: one place alone");
        for (uint32_t k = 1; k < KILN_SCREEN_MAX_EFFECTS; ++k) m.play(1, e);
        check(m.play(1, e) == 0, "the limit counts both places together");
    }
    {
        // distances (since 1.1.1): effects with the same one share a layer, and one that a frame wasn't measured for isn't drawn in it
        Mixer m;
        KilnScreenEffect e = kiln_screen_effect_defaults();
        e.place = KILN_SCREEN_PLACE_WORLD;
        const uint32_t all = m.play(1, e);
        check(m.distances().count == 0, "distance: none of its own means none to measure");
        e.distance_from = 20;
        e.distance_full = 40;
        const uint32_t a = m.play(1, e), b = m.play(1, e);
        e.distance_around = KILN_SCREEN_AROUND_CAMERA;
        const uint32_t c = m.play(1, e);
        e.place = KILN_SCREEN_PLACE_SCREEN;
        const uint32_t over = m.play(1, e);
        const Layers need = m.distances();
        check(need.count == 2 && need.at[0] == Distance{20, 40, 1, KILN_SCREEN_AROUND_PLAYER} && need.at[1].around == KILN_SCREEN_AROUND_CAMERA && over,
              "distance: the different ones of the world's effects");
        GpuFrame f{};
        KilnScreenEffectInfo i;
        check(m.compose_world(1, {}, f) == 1 && f.effects[0].shape[2] == 0 && info_of(m, a, &i) && i.phase == KILN_SCREEN_PHASE_WAITING && info_of(m, all, &i) &&
                  i.phase == KILN_SCREEN_PHASE_HOLDING, "distance: a frame without depth draws the others, and one that hasn't begun waits");
        Layers held;  // as the pass keeps them: a layer nothing uses any more in front
        held.count = 3;
        held.at[0] = {-1, -1, 0, 0};
        held.at[1] = need.at[1];
        held.at[2] = need.at[0];
        check(m.compose_world(2, held, f) == 4 && f.effects[0].shape[2] == 0 && f.effects[1].shape[2] == 3 && f.effects[2].shape[2] == 3 && f.effects[3].shape[2] == 2,
              "distance: each draws through its layer");
        held.count = 2;
        check(m.compose_world(3, held, f) == 2 && f.effects[1].shape[2] == 2 && info_of(m, b, &i) && i.phase == KILN_SCREEN_PHASE_HOLDING && i.shown == 0, "distance: begun and not measured this time: left out and not shown, its time goes on");
        m.stop(a, true);
        m.stop(b, true);
        check(m.distances().count == 1 && m.playing(c), "distance: what ended needs none");
        // ranges
        const auto made_safe = [&](float from, float full, float sky, uint32_t around, uint32_t place = KILN_SCREEN_PLACE_WORLD) {
            KilnScreenEffect r = kiln_screen_effect_defaults();
            r.place = place;
            r.distance_from = from;
            r.distance_full = full;
            r.distance_sky = sky;
            r.distance_around = around;
            r = sanitize(r);
            return std::vector<float>{r.distance_from, r.distance_full, r.distance_sky, static_cast<float>(r.distance_around)};
        };
        const float nan = std::nanf("");
        const std::vector<float> none{0, -1, 1, KILN_SCREEN_AROUND_PLAYER};
        check(made_safe(5, 2, 0.5f, 1) == std::vector<float>({5, 2, 0.5f, 1}), "distance: full below from stays, it is the near side");
        check(made_safe(-5, 1e9f, 7, 9) == std::vector<float>({0, 10000, 1, 0}) && made_safe(nan, 3, nan, 0) == std::vector<float>({0, 3, 1, 0}), "distance: into its range");
        check(made_safe(5, -0.5f, 0, 1) == none && made_safe(5, nan, 0, 1) == none && made_safe(5, 6, 0, 1, KILN_SCREEN_PLACE_SCREEN) == none, "distance: none, and none over everything");
    }
    {
        // a distance no frame is measured for: no depth to read, or no memory for one more. It waits, and then its time runs
        Mixer m;
        GpuFrame f{};
        KilnScreenEffectInfo i;
        KilnScreenEffect e = kiln_screen_effect_defaults();
        e.place = KILN_SCREEN_PLACE_WORLD;
        e.seconds = 1;
        e.distance_from = 10;
        e.distance_full = 20;
        const uint32_t drawn = m.play(1, e);
        const Layers one = m.distances();
        e.distance_from = 5;
        const uint32_t left_out = m.play(1, e);
        const double patience = Mixer::kPatience;
        m.compose_world(10, one, f);
        check(f.count == 1 && info_of(m, drawn, &i) && i.phase == KILN_SCREEN_PHASE_HOLDING && i.shown == 1 && info_of(m, left_out, &i) && i.phase == KILN_SCREEN_PHASE_WAITING,
              "no room: the other one waits");
        m.compose_world(10 + patience - 0.1, one, f);
        check(info_of(m, left_out, &i) && i.phase == KILN_SCREEN_PHASE_WAITING && !m.playing(drawn), "no room: it waits its full patience");
        m.pass_time_without_world(30);  // a loading screen in between: the wait begins anew
        m.compose_world(40, one, f);
        check(info_of(m, left_out, &i) && i.phase == KILN_SCREEN_PHASE_WAITING, "no room: time without a world doesn't count");
        m.compose_world(40 + patience, one, f);
        check(f.count == 0 && info_of(m, left_out, &i) && i.phase == KILN_SCREEN_PHASE_HOLDING && i.shown == 0, "no room: then it runs, not drawn and not said to be");
        const uint32_t late = m.play(1, e);
        m.compose_world(40 + patience + 0.5, m.distances(), f);
        check(f.count == 2 && f.effects[1].shape[2] == 1 && info_of(m, left_out, &i) && i.shown == 1, "room again: drawn for what is left of its time");
        m.compose_world(41 + patience, {}, f);
        check(!m.playing(left_out) && m.playing(late), "no room: it ends and leaves its place to others");
        m.compose_world(42 + patience, m.distances(), f);
        check(!m.playing(late), "and one that was drawn ends as ever");
    }
    {
        // a caller from before 1.1.1 hands over 100 bytes; what lies behind them isn't read
        struct {
            KilnScreenEffect e;
            uint32_t behind;
        } old{kiln_screen_effect_defaults(), 1};
        old.e.size = 100;
        old.e.exposure = 2;
        old.e.place = KILN_SCREEN_PLACE_WORLD;
        KilnScreenEffect e;
        check(take_effect(&old.e, &e) && e.size == sizeof e && e.exposure == 2 && e.place == KILN_SCREEN_PLACE_SCREEN, "an older header's effect: over everything, as it was");
        old.e.size = 99;
        check(!take_effect(&old.e, &e) && !take_effect(nullptr, &e), "too small for one: refused");
        old.e.size = sizeof old;
        check(take_effect(&old.e, &e) && e.place == KILN_SCREEN_PLACE_WORLD && e.size == sizeof e, "a newer header's: what this Kiln knows of it");
        e.place = 7;
        check(sanitize(e).place == KILN_SCREEN_PLACE_SCREEN, "a place that isn't one: over everything");
    }
    {
        // effect_of (since 1.1.1): the whole effect as it plays
        Mixer m;
        KilnScreenEffect e = kiln_screen_effect_defaults(), got;
        e.exposure = 100;
        e.order = -3;
        e.fill[2] = 0.25f;
        e.place = KILN_SCREEN_PLACE_WORLD;
        const uint32_t h = m.play(1, e);
        m.set_strength(h, 0.5f);
        check(m.effect(h, &got) && got.exposure == 8 && got.order == -3 && got.fill[2] == 0.25f && got.place == KILN_SCREEN_PLACE_WORLD && got.strength == 0.5f,
              "effect: every number in its range, and the strength as last set");
        check(m.stop(h, true) && !m.effect(h, &got), "effect: none once it ended");
    }
    {
        // plays and stops from other threads against a render thread
        Mixer m;
        std::atomic<bool> stop{false};
        std::thread render([&] {
            GpuFrame f{};
            double t = 0;
            while (!stop) {
                m.compose(t, f);
                m.compose_world(t, m.distances(), f);
                t += 0.001;
            }
        });
        std::vector<std::thread> workers;
        std::atomic<int> played{0};
        for (int w = 0; w < 4; ++w)
            workers.emplace_back([&, w] {
                KilnScreenEffect e = kiln_screen_effect_defaults();
                e.fade_out = 0.01f;
                e.place = w & 1 ? KILN_SCREEN_PLACE_WORLD : KILN_SCREEN_PLACE_SCREEN;
                e.distance_full = w == 3 ? 10.0f : -1.0f;
                for (int i = 0; i < 20000; ++i) {
                    const uint32_t h = m.play(static_cast<KilnOwner>(w + 1), e);
                    if (h) ++played;
                    m.set_strength(h, 0.5f);
                    m.playing(h);
                    KilnScreenEffectInfo info;
                    info_of(m, h, &info);
                    m.stop(h, (i & 1) != 0);
                }
            });
        for (auto& t : workers) t.join();
        stop = true;
        render.join();
        m.clear();
        check(played > 0 && m.count() == 0, "threads against the render thread");
    }
    printf("%d failed\n", g_fails);
    return g_fails ? 1 : 0;
}
