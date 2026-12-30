// SPDX-License-Identifier: MIT
// Host unit test for LIMITS.md row 125 (knowledge.triggers) watch logic and real kiln::limits::LimitsEngine reporting.
#include "../knowledge_triggers_watch.h"
#include "services/limits.h"

#include <cstdio>
#include <cstdlib>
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

using namespace kiln::knowledge::watch;

void test_thresholds_warnings_and_limits_engine() {
    CHECK(threshold_85(2048) == 1741);
    CHECK(threshold_85(0) == 0);

    std::string last_json;
    kiln::limits::LimitsEngine eng([](KilnOwner) { return true; },
                                   [&](std::string j) { last_json = std::move(j); },
                                   []() { return std::string("2026-01-01T00:00:00Z"); });
    eng.set_runtime("0.2.0-test", 1, KILN_SIDE_SERVER, "0000", true, true);
    eng.enable_reporting();

    TriggersWatch w;
    constexpr KilnOwner kOwner = 9;
    constexpr uint32_t kCap = 2048;

    // Early burst recorded before first poll on world 1 is preserved.
    w.record_sample(42);
    auto a1 = w.poll(1, kCap, 1000);
    CHECK(!a1.need_end_prev && a1.should_observe && !a1.warn_high && !a1.warn_full);
    CHECK(a1.peak == 42 && a1.last == 42 && a1.generation == 1);
    const KilnLimitObserve o1 = TriggersWatch::build_observe(kOwner, a1);
    CHECK(eng.observe(&o1, nullptr) == KILN_OK);
    CHECK(last_json.find("\"key\":\"knowledge.triggers\"") != std::string::npos);
    CHECK(last_json.find("\"peakOnly\":true") != std::string::npos);
    CHECK(last_json.find("\"peakUsed\":42") != std::string::npos);
    CHECK(last_json.find("\"effectiveCapacity\":2048") != std::string::npos);

    // Below 1 Hz interval with a modest peak rise: throttled until 1,000 ms passes.
    w.record_sample(500);
    auto a2 = w.poll(1, kCap, 1500);
    CHECK(!a2.should_observe && !a2.warn_high && !a2.warn_full);
    auto a3 = w.poll(1, kCap, 2000);
    CHECK(a3.should_observe && a3.peak == 500 && !a3.warn_high && !a3.warn_full);

    // Unchanged peak after another second: no redundant observe().
    w.record_sample(100);
    auto a4 = w.poll(1, kCap, 3500);
    CHECK(!a4.should_observe && !a4.warn_high && !a4.warn_full);

    // Crossing 85% (1,741) fires warn_high immediately and only once in this world.
    w.record_sample(1740);
    auto a5 = w.poll(1, kCap, 3600);
    CHECK(!a5.warn_high && !a5.warn_full);
    w.record_sample(1741);
    auto a6 = w.poll(1, kCap, 3700);
    CHECK(a6.warn_high && !a6.warn_full && a6.should_observe && a6.peak == 1741);
    w.record_sample(1800);
    auto a7 = w.poll(1, kCap, 5000);
    CHECK(!a7.warn_high && !a7.warn_full && a7.should_observe && a7.peak == 1800);

    // Reaching full (2,048) or drop fires warn_full once per world.
    w.record_sample(2048);
    auto a8 = w.poll(1, kCap, 5100);
    CHECK(!a8.warn_high && a8.warn_full && a8.should_observe && a8.peak == 2048);
    w.record_dropped();
    auto a9 = w.poll(1, kCap, 6200);
    CHECK(!a9.warn_high && !a9.warn_full && a9.should_observe && a9.dropped);
    const KilnLimitObserve o9 = TriggersWatch::build_observe(kOwner, a9);
    CHECK(eng.observe(&o9, nullptr) == KILN_OK);
    CHECK(last_json.find("\"peakUsed\":2048") != std::string::npos);
    CHECK(last_json.find("\"phase\":\"dropped\"") != std::string::npos);
    CHECK(last_json.find("knowledge trigger queue filled and dropped triggers") != std::string::npos);

    // World stop ends generation 1 cleanly.
    const uint32_t ended = w.on_world_stop();
    CHECK(ended == 1);
    const KilnLimitScope prev_sc = TriggersWatch::world_scope(ended);
    CHECK(eng.end(kOwner, KilnStr{"knowledge.triggers", 18}, &prev_sc) == KILN_OK);

    // Next world (gen 2) starts fresh and can warn at 85% and full again.
    w.record_sample(1741);
    auto b1 = w.poll(2, kCap, 7000);
    CHECK(!b1.need_end_prev && b1.warn_high && !b1.warn_full && b1.should_observe && b1.generation == 2);
    const KilnLimitObserve ob1 = TriggersWatch::build_observe(kOwner, b1);
    CHECK(eng.observe(&ob1, nullptr) == KILN_OK);

    // World switch without explicit stop emits need_end_prev for gen 2 and starts gen 3 clean.
    auto b2 = w.poll(3, kCap, 8000);
    CHECK(b2.need_end_prev && b2.prev_generation == 2 && b2.should_observe && b2.peak == 0 && b2.generation == 3);
    const KilnLimitScope prev2 = TriggersWatch::world_scope(b2.prev_generation);
    CHECK(eng.end(kOwner, KilnStr{"knowledge.triggers", 18}, &prev2) == KILN_OK);
    const KilnLimitObserve ob2 = TriggersWatch::build_observe(kOwner, b2);
    CHECK(eng.observe(&ob2, nullptr) == KILN_OK);

    // Peak-only public room query reports NOT_READY (never fabricates positive room for a burst queue).
    KilnCapacityInfo info{};
    info.size = sizeof info;
    CHECK(eng.get_room(KilnStr{"knowledge.triggers", 18}, KILN_WORLD_SERVER, &info) == KILN_OK);
    CHECK(info.readiness == uint32_t{KILN_CAPACITY_NOT_READY});
}

}  // namespace

int main() {
    test_thresholds_warnings_and_limits_engine();
    std::printf("knowledge_triggers_watch_test: PASS (%d checks)\n", g_checks);
    return 0;
}
