// SPDX-License-Identifier: MIT
// Host unit tests for kiln.build read-only watch limits (row 75 animation.graph.bytes, row 89 water.display.messages) against kiln::limits::LimitsEngine.
#include "../animation_graph_watch.h"
#include "../water_display_watch.h"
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

using namespace kb::vstore_dyn;
using namespace kb::watch;

void test_animation_graph_watch() {
    constexpr uint64_t kSrvStock = 44ULL << 20;
    constexpr uint64_t kCliStock = 25ULL << 20;
    constexpr uint64_t kPredStock = 16ULL << 20;

    // Consistency checks reject torn reads, undersized capacities, and out-of-range counters.
    {
        AllocatorStatsSnapshot a{}, b{};
        a.total_capacity_bytes = b.total_capacity_bytes = kSrvStock;
        a.used_bytes = b.used_bytes = 12ULL << 20;
        a.peak_used_bytes = b.peak_used_bytes = 18ULL << 20;
        AnimGraphSample out{};
        CHECK(anim_stats_consistent(a, b, kSrvStock, &out));
        CHECK(out.used_bytes == (12ULL << 20) && out.peak_bytes == (18ULL << 20) && out.capacity_bytes == kSrvStock);

        b.used_bytes += 64;
        CHECK(!anim_stats_consistent(a, b, kSrvStock, &out));

        b.used_bytes = a.used_bytes = kSrvStock + 1;
        CHECK(!anim_stats_consistent(a, b, kSrvStock, &out));

        a.used_bytes = b.used_bytes = 1ULL << 20;
        a.peak_used_bytes = b.peak_used_bytes = 1ULL << 20;
        a.total_capacity_bytes = b.total_capacity_bytes = kSrvStock - 1;
        CHECK(!anim_stats_consistent(a, b, kSrvStock, &out));
    }

    // Real LimitsEngine accepts server (world=server, inst=0), client display (world=client, inst=0),
    // and client prediction (world=client, inst=1) simultaneously without colliding!
    std::string last_json;
    kiln::limits::LimitsEngine eng([](KilnOwner) { return true; },
                                   [&](std::string j) { last_json = std::move(j); },
                                   []() { return std::string("2026-01-01T00:00:00Z"); });
    eng.set_runtime("0.2.0-test", 1, KILN_SIDE_CLIENT, "0000", true, true);
    eng.enable_reporting();

    constexpr KilnOwner kOwner = 11;
    AnimGraphWatchSlot srv(AnimRole::Server);
    AnimGraphWatchSlot cli(AnimRole::ClientDisplay);
    AnimGraphWatchSlot pred(AnimRole::ClientPrediction);

    // Server heap: 1 Hz gate, 85% once, spill/full once, clean end on world stop.
    CHECK(srv.due_to_read(1, 1000));
    auto s1 = srv.update(1, kSrvStock, {10ULL << 20, 14ULL << 20, kSrvStock, 0, 0}, 1000);
    CHECK(s1.should_observe && !s1.warn_high && !s1.warn_full && !s1.spilled);
    CHECK(!srv.due_to_read(1, 1500));
    CHECK(srv.due_to_read(1, 2000));

    char phase[64]{};
    const KilnLimitObserve os1 = AnimGraphWatchSlot::build_observe(kOwner, s1, phase);
    CHECK(eng.observe(&os1, nullptr) == KILN_OK);
    CHECK(last_json.find("\"phase\":\"server, peak 14 MiB\"") != std::string::npos);

    KilnCapacityInfo room{};
    room.size = sizeof room;
    CHECK(eng.get_room(KilnStr{"animation.graph.bytes", 21}, KILN_WORLD_SERVER, &room) == KILN_OK);
    CHECK(room.readiness == uint32_t{KILN_CAPACITY_VALID} && room.capacity == kSrvStock &&
          room.game_used == (10ULL << 20));

    // Unchanged sample at next tick: no redundant observe.
    auto s2 = srv.update(1, kSrvStock, {10ULL << 20, 14ULL << 20, kSrvStock, 0, 0}, 2000);
    CHECK(!s2.should_observe && !s2.warn_high && !s2.warn_full);

    // Cross 85% of 44 MiB (= 39,216,743 B) -> warn_high once, then not repeated.
    const uint64_t high44 = watch_85_threshold(kSrvStock);
    auto s3 = srv.update(1, kSrvStock, {high44 - 1, high44 - 1, kSrvStock, 0, 0}, 3000);
    CHECK(!s3.warn_high && !s3.warn_full);
    auto s4 = srv.update(1, kSrvStock, {high44, high44, kSrvStock, 0, 0}, 4000);
    CHECK(s4.warn_high && !s4.warn_full && s4.should_observe);
    auto s5 = srv.update(1, kSrvStock, {high44 + 4096, high44 + 4096, kSrvStock, 0, 0}, 5000);
    CHECK(!s5.warn_high && !s5.warn_full && s5.should_observe);

    // Fallback spill triggers warn_full once and records refusal in LimitsEngine.
    auto s6 = srv.update(1, kSrvStock, {high44 + 4096, kSrvStock, kSrvStock, 8192, 1}, 6000);
    CHECK(!s6.warn_high && s6.warn_full && s6.spilled && s6.should_observe);
    const KilnLimitObserve os6 = AnimGraphWatchSlot::build_observe(kOwner, s6, phase);
    CHECK(eng.observe(&os6, nullptr) == KILN_OK);
    CHECK(last_json.find("server, peak 44 MiB, fallback") != std::string::npos);
    CHECK(last_json.find("animation graph heap spilled to fallback memory") != std::string::npos);

    auto s7 = srv.update(1, kSrvStock, {high44 + 4096, kSrvStock, kSrvStock, 16384, 2}, 7000);
    CHECK(!s7.warn_high && !s7.warn_full && s7.spilled);

    // Client display (inst 0) and prediction (inst 1) coexist under KILN_WORLD_CLIENT.
    auto c1 = cli.update(1, kCliStock, {8ULL << 20, 12ULL << 20, kCliStock, 0, 0}, 1000);
    auto p1 = pred.update(1, kPredStock, {4ULL << 20, 6ULL << 20, kPredStock, 0, 0}, 1000);
    CHECK(c1.should_observe && p1.should_observe);
    const KilnLimitObserve oc1 = AnimGraphWatchSlot::build_observe(kOwner, c1, phase);
    CHECK(eng.observe(&oc1, nullptr) == KILN_OK);
    const KilnLimitObserve op1 = AnimGraphWatchSlot::build_observe(kOwner, p1, phase);
    CHECK(eng.observe(&op1, nullptr) == KILN_OK);
    CHECK(last_json.find("\"phase\":\"display, peak 12 MiB\"") != std::string::npos);
    CHECK(last_json.find("\"phase\":\"prediction, peak 6 MiB\"") != std::string::npos);

    // World stop ends generation 1; world 2 can warn again cleanly.
    const uint32_t prev_srv = srv.on_world_stop();
    CHECK(prev_srv == 1);
    const KilnLimitScope sc_prev = anim_scope(AnimRole::Server, prev_srv);
    CHECK(eng.end(kOwner, KilnStr{"animation.graph.bytes", 21}, &sc_prev) == KILN_OK);

    auto s_next = srv.update(2, kSrvStock, {high44, high44, kSrvStock, 0, 0}, 8000);
    CHECK(!s_next.need_end_prev && s_next.warn_high && !s_next.warn_full && s_next.generation == 2);
}

void test_water_display_queue_watch() {
    constexpr uint64_t kStock = 1024ULL;
    WaterQueueSample snap{};

    // Snapshot validation rejects torn reads (r1 != r2), bad capacities, write < read, and pending > cap.
    CHECK(water_queue_snapshot(kStock, 500, 620, 500, kStock, &snap));
    CHECK(snap.pending == 120 && snap.capacity == kStock);
    CHECK(!water_queue_snapshot(kStock, 500, 620, 501, kStock, &snap));
    CHECK(!water_queue_snapshot(kStock - 1, 500, 620, 500, kStock, &snap));
    CHECK(!water_queue_snapshot(kStock, 621, 620, 621, kStock, &snap));
    CHECK(!water_queue_snapshot(kStock, 100, 100 + kStock + 1, 100, kStock, &snap));
    CHECK(water_queue_snapshot(kStock, 100, 100 + kStock, 100, kStock, &snap));
    CHECK(snap.pending == kStock && snap.capacity == kStock);

    std::string last_json;
    kiln::limits::LimitsEngine eng([](KilnOwner) { return true; },
                                   [&](std::string j) { last_json = std::move(j); },
                                   []() { return std::string("2026-01-01T00:00:00Z"); });
    eng.set_runtime("0.2.0-test", 1, KILN_SIDE_CLIENT, "0000", true, true);
    eng.enable_reporting();

    constexpr KilnOwner kOwner = 12;
    WaterDisplayWatch w;

    // 1 Hz throttle, peak tracking, and LimitsEngine observation.
    CHECK(w.due_to_read(1, 1000));
    auto a1 = w.update(1, kStock, {120, kStock}, 1000);
    CHECK(a1.should_observe && !a1.warn_high && !a1.warn_full && a1.peak == 120 && a1.pending == 120);
    CHECK(!w.due_to_read(1, 1500));
    CHECK(w.due_to_read(1, 2000));

    const KilnLimitObserve o1 = WaterDisplayWatch::build_observe(kOwner, a1);
    CHECK(eng.observe(&o1, nullptr) == KILN_OK);
    CHECK(last_json.find("\"key\":\"water.display.messages\"") != std::string::npos);
    CHECK(last_json.find("\"peak_used\":120") != std::string::npos);

    // Unchanged peak at next second emits no redundant observe.
    auto a2 = w.update(1, kStock, {40, kStock}, 2000);
    CHECK(!a2.should_observe && !a2.warn_high && !a2.warn_full && a2.peak == 120);

    // Exact 85% threshold of 1,024 is 871 -> warn_high once only.
    const uint64_t high = watch_85_threshold(kStock);
    CHECK(high == 871);
    auto a3 = w.update(1, kStock, {870, kStock}, 3000);
    CHECK(a3.should_observe && !a3.warn_high && !a3.warn_full);
    auto a4 = w.update(1, kStock, {871, kStock}, 4000);
    CHECK(a4.should_observe && a4.warn_high && !a4.warn_full);
    auto a5 = w.update(1, kStock, {900, kStock}, 5000);
    CHECK(a5.should_observe && !a5.warn_high && !a5.warn_full);

    // Drop notice wakes immediately even inside the 1 s window, warns full once, and records refusal.
    w.note_dropped();
    CHECK(w.due_to_read(1, 5100));
    auto a6 = w.update(1, kStock, {50, kStock}, 5100);
    CHECK(a6.should_observe && !a6.warn_high && a6.warn_full && a6.dropped && a6.peak == kStock);
    CHECK(!w.due_to_read(1, 5200));
    const KilnLimitObserve o6 = WaterDisplayWatch::build_observe(kOwner, a6);
    CHECK(eng.observe(&o6, nullptr) == KILN_OK);
    CHECK(last_json.find("water display message queue filled and dropped updates") != std::string::npos);

    // Subsequent tick does not repeat full warning.
    auto a7 = w.update(1, kStock, {kStock, kStock}, 6200);
    CHECK(!a7.warn_high && !a7.warn_full);

    // Unreadable drop while never attached stays throttled at 1 Hz.
    WaterDisplayWatch w_unattached;
    auto u1 = w_unattached.note_unreadable(1, 1000);
    CHECK(!u1.need_end_prev && !u1.should_observe);
    w_unattached.note_dropped();
    CHECK(w_unattached.due_to_read(1, 1100));
    (void)w_unattached.note_unreadable(1, 1100);
    CHECK(!w_unattached.due_to_read(1, 1200));
    CHECK(w_unattached.due_to_read(1, 2100));
    CHECK(w_unattached.on_world_stop() == 0);

    // World stop ends generation 1; generation 2 resets warnings cleanly.
    const uint32_t ended_gen = w.on_world_stop();
    CHECK(ended_gen == 1);
    const KilnLimitScope sc1 = WaterDisplayWatch::scope(ended_gen);
    CHECK(eng.end(kOwner, KilnStr{"water.display.messages", 22}, &sc1) == KILN_OK);

    auto b1 = w.update(2, kStock, {871, kStock}, 7000);
    CHECK(!b1.need_end_prev && b1.warn_high && !b1.warn_full && !b1.dropped && b1.generation == 2);
}

}  // namespace

int main() {
    test_animation_graph_watch();
    test_water_display_queue_watch();
    std::printf("watch_limits_test: PASS (%d checks)\n", g_checks);
    return 0;
}
