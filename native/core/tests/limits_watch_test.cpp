// SPDX-License-Identifier: MIT
// limits_watch.h with the real LimitsEngine: when a counted table reports, what it writes into the log, and whose world a
// count belongs to.
#include "limits_watch_check.h"

using namespace kiln::limits;
using watchtest::Host;

namespace {

constexpr WatchText kText{"the list", " rows", 1, "Near.", "Full."};
Watch icons(WatchText text = {}) { return Watch("map.display.normal", KILN_LIMIT_SCOPE_INSTANCE, KILN_WORLD_CLIENT, 0, text); }
WatchSample rows(uint64_t used, uint64_t lost = 0) { return {1024, used, 0, 0, lost}; }

void a_count_that_moves_all_the_time_reports_twice_a_minute() {
    Host h;
    Watch w = icons();
    int reports = 0;
    for (uint64_t s = 0; s < 60; ++s) reports += w.note(h, 1, rows(100 + s), 1000 + s * 1000);
    CHECK(reports == 2);  // the first count and the one 30 seconds later
    CHECK(h.files == 2);
    CHECK(h.has("\"peakUsed\":130"));
    w.end(h, 1);  // the last peak goes in as the world ends
    CHECK(h.has("\"peakUsed\":159"));
    CHECK(h.refused == 0);
    CHECK(h.lines.empty());
}

void a_lower_count_is_no_news() {
    Host h;
    Watch w = icons();
    CHECK(w.note(h, 1, rows(500), 1000));
    for (uint64_t s = 1; s < 100; ++s) CHECK(!w.note(h, 1, rows(400), 1000 + s * 1000));
    CHECK(h.files == 1);
}

void a_full_table_reports_at_once_and_says_it_once() {
    Host h;
    Watch w = icons(kText);
    CHECK(w.note(h, 1, rows(900), 1000));
    CHECK(h.lines.empty());  // 87% is a normal evening
    CHECK(!w.note(h, 1, rows(980), 2000));
    CHECK(h.lines.size() == 1 && h.lines[0] == "the list is 95% full (980 of 1024 rows). Near.");
    CHECK(w.note(h, 1, rows(1024, 3), 3000));  // not half a minute later
    CHECK(h.lines.size() == 2 && h.lines[1] == "the list is full (1024 of 1024 rows). Full.");
    CHECK(h.has("it had no room"));
    for (uint64_t s = 0; s < 20; ++s) w.note(h, 1, rows(1024, 3), 4000 + s * 1000);
    CHECK(h.lines.size() == 2);
    w.end(h, 1);
    CHECK(w.note(h, 2, rows(1024), 60'000));  // the next world says it again
    CHECK(h.lines.size() == 3);
    CHECK(h.refused == 0);
}

void a_refusal_with_places_left_is_told_as_that() {
    Host h;
    Watch w = icons(kText);
    w.note(h, 1, rows(700, 1), 1000);
    CHECK(h.lines.size() == 1 && h.lines[0] == "the list ran out of room at 700 of 1024 rows. Full.");
}

void a_table_without_text_is_only_counted() {
    Host h;
    Watch w = icons();
    w.note(h, 1, rows(1024, 9), 1000);
    CHECK(h.lines.empty() && h.files == 1);
}

void the_games_own_peak_counts() {
    Host h;
    Watch w("animation.graph.bytes", KILN_LIMIT_SCOPE_WORLD, KILN_WORLD_SERVER);
    CHECK(w.note(h, 1, {44u << 20, 10u << 20, 0, 14u << 20, 0}, 1000));
    CHECK(h.has("\"peakUsed\":" + std::to_string(14u << 20)));
}

void one_pass_builds_one_report() {
    Host h;
    Watch a = icons();
    Watch b("map.display.custom", KILN_LIMIT_SCOPE_INSTANCE, KILN_WORLD_CLIENT);
    bool reported = a.note(h, 1, rows(10), 1000);
    reported |= b.note(h, 1, rows(10), 1000, !reported);
    CHECK(reported && h.files == 1);
    reported = a.note(h, 1, rows(10), 2000);
    CHECK(b.note(h, 1, rows(10), 2000, !reported));  // its turn at the next count
    CHECK(h.files == 2);
}

void the_late_stop_of_an_older_world_ends_nothing() {
    Host h;
    Watch w = icons(kText);
    w.note(h, 1, rows(100), 1000);
    CHECK(w.note(h, 2, rows(200), 2000));
    w.end(h, 1);
    CHECK(!w.note(h, 1, rows(1024), 3000));  // a late count of the old world neither
    CHECK(h.lines.empty());
    CHECK(w.note(h, 2, rows(300), 40'000));
    CHECK(h.has("\"peakUsed\":300"));
    w.end(h, 2);
    CHECK(!w.note(h, 2, rows(400), 80'000));  // its world is over
    CHECK(h.refused == 0);
}

void a_peak_never_says_how_much_room_there_is() {
    Host h;
    Watch w("water.display.messages", KILN_LIMIT_SCOPE_WORLD, KILN_WORLD_CLIENT);
    w.note(h, 1, {1024, 5, 0, 0, 0}, 1000);
    KilnCapacityInfo room{};
    room.size = sizeof room;
    CHECK(h.engine.get_room(KilnStr{"water.display.messages", 22}, KILN_WORLD_CLIENT, &room) == KILN_OK);
    CHECK(room.readiness != uint32_t{KILN_CAPACITY_VALID});
}

void nothing_to_report_to_is_fine() {
    static int lines;
    lines = 0;
    const WatchHost log_only{nullptr, 0, [](const char*) { ++lines; }};
    Watch w = icons(kText);
    w.note(log_only, 1, rows(1024), 1000);
    w.end(log_only, 1);
    CHECK(lines == 1);
    CHECK(watch_api(nullptr) == nullptr);
    KilnApi old{};
    old.size = 8;
    CHECK(watch_api(&old) == nullptr);
}

void one_question_a_second() {
    EverySecond second;
    CHECK(second.due(5000));
    CHECK(!second.due(5000) && !second.due(5999));
    CHECK(second.due(6000));
}

void a_line_nobody_could_hear_is_still_due() {
    Host h;
    Watch w = icons(kText);
    WatchHost quiet = h;
    quiet.warn = nullptr;
    w.note(quiet, 1, rows(1000), 1000);
    CHECK(h.lines.empty() && h.files == 1);
    w.note(h, 1, rows(1000), 2000);
    CHECK(h.lines.size() == 1 && h.lines[0] == "the list is 97% full (1000 of 1024 rows). Near.");
    w.note(quiet, 1, rows(1024), 3000);
    w.note(h, 1, rows(1024), 4000);
    CHECK(h.lines.size() == 2 && h.lines[1] == "the list is full (1024 of 1024 rows). Full.");
}

void a_growing_table_speaks_of_its_real_size() {
    Host h;
    constexpr uint64_t kMiB = 1u << 20;
    Watch w("animation.graph.bytes", KILN_LIMIT_SCOPE_WORLD, KILN_WORLD_SERVER, 0,
            {"the world's animation memory", " MiB", kMiB, "Near.", "Full."});
    CHECK(w.note(h, 1, {88 * kMiB, 43 * kMiB, 0, 43 * kMiB, 0, 44 * kMiB}, 1000));
    CHECK(h.lines.empty());  // 43 of 88 MiB is 48%, even though stock was 44 MiB
    CHECK(h.has("\"stockCapacity\":" + std::to_string(44 * kMiB)));
    CHECK(h.has("\"effectiveCapacity\":" + std::to_string(88 * kMiB)));
    CHECK(h.has("\"expanded\":true"));
    w.note(h, 1, {88 * kMiB, 84 * kMiB, 0, 84 * kMiB, 0, 44 * kMiB}, 2000);
    CHECK(h.lines.size() == 1 && h.lines[0] == "the world's animation memory is 95% full (84 of 88 MiB). Near.");
    // Capacity growing on its own reports the new size at the next 30 s boundary without marking full.
    CHECK(w.note(h, 1, {152 * kMiB, 84 * kMiB, 0, 84 * kMiB, 0, 44 * kMiB}, 40'000));
    CHECK(h.has("\"effectiveCapacity\":" + std::to_string(152 * kMiB)));
    CHECK(h.refused == 0);
}

}  // namespace

int main() {
    a_count_that_moves_all_the_time_reports_twice_a_minute();
    a_lower_count_is_no_news();
    a_full_table_reports_at_once_and_says_it_once();
    a_refusal_with_places_left_is_told_as_that();
    a_table_without_text_is_only_counted();
    the_games_own_peak_counts();
    one_pass_builds_one_report();
    the_late_stop_of_an_older_world_ends_nothing();
    a_peak_never_says_how_much_room_there_is();
    nothing_to_report_to_is_fine();
    one_question_a_second();
    a_line_nobody_could_hear_is_still_due();
    a_growing_table_speaks_of_its_real_size();
    return watchtest::done("limits_watch_test");
}
