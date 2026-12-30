// SPDX-License-Identifier: MIT
// Host unit tests for kiln.ui read-only watch limits (row 131 ui.widgets.*) against LimitsEngine.
#include "../ui_watch_limits.h"
#include "services/limits.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

int g_checks = 0;

#define CHECK(cond)                                                                                   \
    do {                                                                                              \
        ++g_checks;                                                                                   \
        if (!(cond)) {                                                                                \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                      \
            std::exit(1);                                                                             \
        }                                                                                             \
    } while (0)

using namespace kui::watch;

void deliver(kiln::limits::LimitsEngine& eng, KilnOwner owner, const WatchEntryAction& act) {
    if (!act.key) return;
    if (act.need_end_prev) {
        const KilnLimitScope prev = UiWatchState::instance_scope(act.prev_generation);
        CHECK(eng.end(owner, KilnStr{act.key, std::strlen(act.key)}, &prev) == KILN_OK);
    }
    if (act.should_observe) {
        const KilnLimitObserve obs = UiWatchState::build_observe(owner, act);
        CHECK(eng.observe(&obs, nullptr) == KILN_OK);
    }
}

void test_validation() {
    auto ok = validate_widget_map(256, 120, 256);
    CHECK(ok.valid && ok.count == 120 && ok.capacity == 256);
    CHECK(!validate_widget_map(255, 10, 256).valid);
    CHECK(!validate_widget_map(256, 257, 256).valid);
    CHECK(!validate_widget_map(70000, 10, 256).valid);
    CHECK(!validate_widget_map(256, 10, 0).valid);

    CHECK(threshold_85(128) == 109);
    CHECK(threshold_85(256) == 218);
    CHECK(threshold_85(1024) == 871);
    CHECK(threshold_85(1025) == 872);
}

void test_lifecycle_and_limits_engine() {
    std::string last_json;
    kiln::limits::LimitsEngine eng([](KilnOwner) { return true; },
                                   [&](std::string j) { last_json = std::move(j); },
                                   []() { return std::string("2026-01-01T00:00:00Z"); });
    eng.set_runtime("0.2.0-test", 1, KILN_SIDE_CLIENT, "0000", true, true);
    eng.enable_reporting();

    constexpr KilnOwner kOwner = 21;
    const std::array<uint32_t, kWidgetMapCount> stocks{{256, 256, 128, 1024, 1025}};
    UiWatchState watch;

    // 1. Main menu (in_world=false, session=0): widgets observe at gen 1.
    CHECK(watch.due_to_read(false, 0, 1000));
    const std::array<CountSample, kWidgetMapCount> menu_samples{{
        CountSample{true, 40, 256},
        CountSample{true, 35, 256},
        CountSample{true, 10, 128},
        CountSample{true, 90, 1024},
        CountSample{true, 50, 1025},
    }};
    auto b1 = watch.update(false, 0, stocks, menu_samples, 1000);
    for (size_t i = 0; i < kWidgetMapCount; ++i) {
        CHECK(b1.widgets[i].should_observe && !b1.widgets[i].need_end_prev && b1.widgets[i].generation == 1);
        deliver(eng, kOwner, b1.widgets[i]);
    }
    CHECK(last_json.find("\"key\":\"ui.widgets.styles\"") != std::string::npos);

    // 1 Hz gate in main menu.
    CHECK(!watch.due_to_read(false, 0, 1500));
    CHECK(watch.due_to_read(false, 0, 2000));

    // 2. Enter world 1 -> ends menu widget gen 1, bumps to gen 2.
    CHECK(watch.due_to_read(true, 1, 2100));
    const std::array<CountSample, kWidgetMapCount> w1_samples{{
        CountSample{true, 218, 256},   // exact 85% of 256
        CountSample{true, 256, 256},   // full
        CountSample{true, 108, 128},   // below 85% (109)
        CountSample{false, 0, 0},      // unreadable -> stays unknown
        CountSample{true, 872, 1025},  // exact 85% of 1,025
    }};
    auto b2 = watch.update(true, 1, stocks, w1_samples, 2100);
    CHECK(b2.widgets[0].need_end_prev && b2.widgets[0].prev_generation == 1 && b2.widgets[0].generation == 2);
    CHECK(b2.widgets[0].warn_high && !b2.widgets[0].warn_full);
    CHECK(b2.widgets[1].warn_full && !b2.widgets[1].warn_high);
    CHECK(!b2.widgets[2].warn_high && !b2.widgets[2].warn_full);
    CHECK(b2.widgets[3].need_end_prev && !b2.widgets[3].should_observe);
    CHECK(b2.widgets[4].warn_high && !b2.widgets[4].warn_full);
    for (size_t i = 0; i < kWidgetMapCount; ++i) deliver(eng, kOwner, b2.widgets[i]);

    // Repeating same/higher values in world 1 must not re-fire warnings.
    const std::array<CountSample, kWidgetMapCount> w1_next{{
        CountSample{true, 230, 256},
        CountSample{true, 256, 256},
        CountSample{true, 109, 128},  // crosses 85% now
        CountSample{false, 0, 0},
        CountSample{true, 900, 1025},
    }};
    auto b3 = watch.update(true, 1, stocks, w1_next, 3200);
    CHECK(!b3.widgets[0].warn_high && !b3.widgets[0].warn_full && b3.widgets[0].should_observe);
    CHECK(!b3.widgets[1].warn_high && !b3.widgets[1].warn_full && !b3.widgets[1].should_observe);
    CHECK(b3.widgets[2].warn_high && !b3.widgets[2].warn_full && b3.widgets[2].should_observe);
    for (size_t i = 0; i < kWidgetMapCount; ++i) deliver(eng, kOwner, b3.widgets[i]);

    // 3. Leave world 1 back to main menu, then enter world 2 -> monotonic generation (gen 3), warnings reset.
    auto b4 = watch.update(false, 0, stocks, menu_samples, 3300);
    for (size_t i = 0; i < kWidgetMapCount; ++i) deliver(eng, kOwner, b4.widgets[i]);
    auto b5 = watch.update(true, 2, stocks, w1_samples, 3400);
    CHECK(b5.widgets[0].need_end_prev && b5.widgets[0].prev_generation == 2 && b5.widgets[0].generation == 3);
    CHECK(b5.widgets[0].warn_high && !b5.widgets[0].warn_full);
    for (size_t i = 0; i < kWidgetMapCount; ++i) deliver(eng, kOwner, b5.widgets[i]);
}

}  // namespace

int main() {
    test_validation();
    test_lifecycle_and_limits_engine();
    std::printf("ui_watch_limits_test: PASS (%d checks)\n", g_checks);
    return 0;
}
