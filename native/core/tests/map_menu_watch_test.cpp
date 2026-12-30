// SPDX-License-Identifier: MIT
// Host unit tests for kiln.map read-only row 129 watch (map.menu.{altars,towers,water,npcs,seen}) against LimitsEngine.
#include "services/limits.h"
#include "services/map_menu_watch.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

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

using namespace kiln::uivalues::mapmenu;

void deliver(kiln::limits::LimitsEngine& eng, KilnOwner owner, const SubmenuBatch& batch) {
    for (const SubmenuAction& act : batch.items) {
        if (!act.key) continue;
        if (act.need_end_prev) {
            const KilnLimitScope prev = MapMenuWatch::instance_scope(act.prev_generation);
            CHECK(eng.end(owner, KilnStr{act.key, std::strlen(act.key)}, &prev) == KILN_OK);
        }
        if (act.should_observe) {
            const KilnLimitObserve obs = MapMenuWatch::build_observe(owner, act);
            CHECK(eng.observe(&obs, nullptr) == KILN_OK);
        }
    }
}

Layout make_good_layout(uintptr_t ui_app_addr, int64_t seen_uidata_off = 0x14640) {
    const std::map<std::string, int64_t> c = {
        {"map/uiapp.data_off", 0xd0},
        {"map/cache.dirty", 0xc1b4},
        {"mapmenu/stock.cap", 1024},
        {"mapmenu/altars.hdr", 0x110},
        {"mapmenu/towers.hdr", 0x2138},
        {"mapmenu/water.hdr", 0x4160},
        {"mapmenu/npcs.hdr", 0x6188},
        {"mapmenu/seen.buckets", 2048},
        {"mapmenu/seen.uidata_off", seen_uidata_off},
        {"mapmenu/seen.buckets_off", 0x10},
        {"mapmenu/seen.count_off", 0x38},
    };
    return resolve_layout(
        [](const char* f) { return std::string(f) == "markers.map_submenus"; },
        [&](const char* s, uintptr_t* out) {
            if (std::string(s) != "ui/MapUiApp") return false;
            *out = ui_app_addr;
            return true;
        },
        [&](const char* n, int64_t* out) {
            auto it = c.find(n);
            if (it == c.end()) return false;
            *out = it->second;
            return true;
        });
}

void write_u64(std::vector<uint8_t>& buf, size_t off, uint64_t v) { std::memcpy(buf.data() + off, &v, sizeof(v)); }
void write_u32(std::vector<uint8_t>& buf, size_t off, uint32_t v) { std::memcpy(buf.data() + off, &v, sizeof(v)); }

void test_resolve_and_memory_sampling() {
    uintptr_t app_slot = 0;
    const auto fake_sym = [&](const char* s, uintptr_t* out) {
        if (std::string(s) != "ui/MapUiApp") return false;
        *out = reinterpret_cast<uintptr_t>(&app_slot);
        return true;
    };
    const std::map<std::string, int64_t> good = {
        {"map/uiapp.data_off", 0xd0},
        {"map/cache.dirty", 0xc1b4},
        {"mapmenu/stock.cap", 1024},
        {"mapmenu/altars.hdr", 0x110},
        {"mapmenu/towers.hdr", 0x2138},
        {"mapmenu/water.hdr", 0x4160},
        {"mapmenu/npcs.hdr", 0x6188},
        {"mapmenu/seen.buckets", 2048},
        {"mapmenu/seen.uidata_off", 0x14640},
        {"mapmenu/seen.buckets_off", 0x10},
        {"mapmenu/seen.count_off", 0x38},
    };
    const auto lookup = [&](const char* name, int64_t* out) {
        auto it = good.find(name);
        if (it == good.end()) return false;
        *out = it->second;
        return true;
    };

    // Unqualified build stays unknown.
    CHECK(!resolve_layout([](const char*) { return false; }, fake_sym, lookup).valid);

    // Qualified build resolves cleanly on both 264 (0x140e8) and 270+ (0x14640) seen offsets.
    const Layout l264 = make_good_layout(reinterpret_cast<uintptr_t>(&app_slot), 0x140e8);
    CHECK(l264.valid && l264.seen_uidata_off == 0x140e8);
    const Layout l = make_good_layout(reinterpret_cast<uintptr_t>(&app_slot), 0x14640);
    CHECK(l.valid && l.hdrs[0] == 0x110 && l.hdrs[1] == 0x2138 && l.hdrs[2] == 0x4160 && l.hdrs[3] == 0x6188);

    // Synthetic MapScreenState, UiApp, and GameUiData buffers.
    std::vector<uint8_t> state(0x10000, 0);
    std::vector<uint8_t> app_obj(0x100, 0);
    std::vector<uint8_t> ui_data(0x15000, 0);

    // Populate headers: altars=12, towers=20, water=30, npcs=15 (all cap 1024).
    write_u64(state, 0x110 + 8, 12);
    write_u64(state, 0x110 + 16, 1024);
    write_u64(state, 0x2138 + 8, 20);
    write_u64(state, 0x2138 + 16, 1024);
    write_u64(state, 0x4160 + 8, 30);
    write_u64(state, 0x4160 + 16, 1024);
    write_u64(state, 0x6188 + 8, 15);
    write_u64(state, 0x6188 + 16, 1024);

    // Wire *ui/MapUiApp -> app_obj -> +0xd0 ui_data; *ui_data = live state pointer; seen set = 2048 buckets, 400 count.
    app_slot = reinterpret_cast<uintptr_t>(app_obj.data());
    write_u64(app_obj, 0xd0, reinterpret_cast<uintptr_t>(ui_data.data()));
    write_u64(ui_data, 0, 0xdeadbeefULL);
    write_u64(ui_data, 0x14640 + 0x10, 2048);
    write_u32(ui_data, 0x14640 + 0x38, 400);

    const auto mem_read = [](void* dst, uintptr_t src, size_t n) {
        if (src < 0x10000u) return false;
        std::memcpy(dst, reinterpret_cast<const void*>(src), n);
        return true;
    };

    // Unbuilt / dirty screen (dirty == 1): altars/towers/water MUST be skipped, while npcs & seen are sampled.
    state[0xc1b4] = 1;
    bool clean = true;
    auto s_dirty = sample_memory(l, reinterpret_cast<uintptr_t>(state.data()), mem_read, &clean);
    CHECK(!clean);
    CHECK(!s_dirty[0].valid && !s_dirty[1].valid && !s_dirty[2].valid);
    CHECK(s_dirty[3].valid && s_dirty[3].count == 15 && s_dirty[3].capacity == 1024);
    CHECK(s_dirty[4].valid && s_dirty[4].count == 400 && s_dirty[4].capacity == 1024);

    // Clean screen (dirty == 0): all 5 counters are sampled cleanly.
    state[0xc1b4] = 0;
    auto s_clean = sample_memory(l, reinterpret_cast<uintptr_t>(state.data()), mem_read, &clean);
    CHECK(clean);
    CHECK(s_clean[0].valid && s_clean[0].count == 12);
    CHECK(s_clean[1].valid && s_clean[1].count == 20);
    CHECK(s_clean[2].valid && s_clean[2].count == 30);
    CHECK(s_clean[3].valid && s_clean[3].count == 15);
    CHECK(s_clean[4].valid && s_clean[4].count == 400);

    // Bad count > 1024 or bad capacity or dead *d or wrong seen buckets stays unknown.
    write_u64(state, 0x110 + 8, 1025);
    write_u64(state, 0x2138 + 16, 2048);
    write_u64(ui_data, 0, 0);  // *d == 0 -> seen unknown
    auto s_bad = sample_memory(l, reinterpret_cast<uintptr_t>(state.data()), mem_read);
    CHECK(!s_bad[0].valid && !s_bad[1].valid && s_bad[2].valid && s_bad[3].valid && !s_bad[4].valid);

    write_u64(ui_data, 0, 0xdeadbeefULL);
    write_u64(ui_data, 0x14640 + 0x10, 4096);  // buckets != 2048 -> seen unknown
    CHECK(!sample_memory(l, reinterpret_cast<uintptr_t>(state.data()), mem_read)[4].valid);

    write_u64(ui_data, 0x14640 + 0x10, 2048);
    write_u32(ui_data, 0x14640 + 0x38, 1025);  // count > 1024 -> seen unknown
    CHECK(!sample_memory(l, reinterpret_cast<uintptr_t>(state.data()), mem_read)[4].valid);

    CHECK(threshold_85(1024) == 871);
}

void test_watch_and_limits_engine() {
    std::string last_json;
    kiln::limits::LimitsEngine eng([](KilnOwner) { return true; },
                                   [&](std::string j) { last_json = std::move(j); },
                                   []() { return std::string("2026-01-01T00:00:00Z"); });
    eng.set_runtime("0.2.0-test", 1, KILN_SIDE_CLIENT, "0000", true, true);
    eng.enable_reporting();

    constexpr KilnOwner kOwner = 31;
    MapMenuWatch watch;

    CHECK(!watch.due_to_read(0, 1000));
    CHECK(watch.due_to_read(1, 1000));

    // World 1 first pass: altars 85% (871), towers full (1024), water 50, npcs unknown, seen 871 (85%).
    auto b1 = watch.update(1,
                           std::array<SubmenuSample, kSubmenuCount>{{SubmenuSample{true, 871, 1024},
                                                                     SubmenuSample{true, 1024, 1024},
                                                                     SubmenuSample{true, 50, 1024},
                                                                     SubmenuSample{false, 0, 0},
                                                                     SubmenuSample{true, 871, 1024}}},
                           1000);
    CHECK(b1.items[0].should_observe && b1.items[0].warn_high && !b1.items[0].warn_full && b1.items[0].generation == 1);
    CHECK(b1.items[1].should_observe && b1.items[1].warn_full && !b1.items[1].warn_high && b1.items[1].generation == 1);
    CHECK(b1.items[2].should_observe && !b1.items[2].warn_high && !b1.items[2].warn_full);
    CHECK(!b1.items[3].should_observe);
    CHECK(b1.items[4].should_observe && b1.items[4].warn_high && !b1.items[4].warn_full);
    deliver(eng, kOwner, b1);
    CHECK(last_json.find("\"key\":\"map.menu.altars\"") != std::string::npos);
    CHECK(last_json.find("\"key\":\"map.menu.towers\"") != std::string::npos);
    CHECK(last_json.find("\"key\":\"map.menu.water\"") != std::string::npos);
    CHECK(last_json.find("\"key\":\"map.menu.npcs\"") == std::string::npos);
    CHECK(last_json.find("\"key\":\"map.menu.seen\"") != std::string::npos);
    // No skip refusal inferred when full.
    CHECK(last_json.find("\"refusals\": []") != std::string::npos);

    // 1 Hz throttle inside same world.
    CHECK(!watch.due_to_read(1, 1500));
    CHECK(watch.due_to_read(1, 2000));

    // Next sample: no duplicate warnings; npcs observed; seen hits 1024 -> warn_full once.
    auto b2 = watch.update(1,
                           std::array<SubmenuSample, kSubmenuCount>{{SubmenuSample{true, 900, 1024},
                                                                     SubmenuSample{true, 1024, 1024},
                                                                     SubmenuSample{true, 50, 1024},
                                                                     SubmenuSample{true, 40, 1024},
                                                                     SubmenuSample{true, 1024, 1024}}},
                           2000);
    CHECK(b2.items[0].should_observe && !b2.items[0].warn_high && !b2.items[0].warn_full && b2.items[0].peak == 900);
    CHECK(!b2.items[1].should_observe && !b2.items[1].warn_full);
    CHECK(!b2.items[2].should_observe);
    CHECK(b2.items[3].should_observe && !b2.items[3].warn_high && b2.items[3].peak == 40);
    CHECK(b2.items[4].should_observe && !b2.items[4].warn_high && b2.items[4].warn_full && b2.items[4].peak == 1024);
    deliver(eng, kOwner, b2);
    CHECK(last_json.find("\"key\":\"map.menu.npcs\"") != std::string::npos);

    // World 1 stops -> ends all 5 entries at gen 1 and bumps epoch to 2.
    auto end1 = watch.on_session_ended(0);
    for (size_t i = 0; i < kSubmenuCount; ++i) {
        CHECK(end1.items[i].need_end_prev && end1.items[i].prev_generation == 1 && !end1.items[i].should_observe);
    }
    deliver(eng, kOwner, end1);

    // World 2 starts -> gen 2, warnings fire cleanly again.
    CHECK(watch.due_to_read(2, 2100));
    auto b3 = watch.update(2,
                           std::array<SubmenuSample, kSubmenuCount>{{SubmenuSample{true, 871, 1024},
                                                                     SubmenuSample{true, 10, 1024},
                                                                     SubmenuSample{true, 10, 1024},
                                                                     SubmenuSample{true, 10, 1024},
                                                                     SubmenuSample{true, 871, 1024}}},
                           2100);
    CHECK(!b3.items[0].need_end_prev && b3.items[0].warn_high && b3.items[0].generation == 2);
    CHECK(!b3.items[4].need_end_prev && b3.items[4].warn_high && b3.items[4].generation == 2);
    deliver(eng, kOwner, b3);
}

}  // namespace

int main() {
    test_resolve_and_memory_sampling();
    test_watch_and_limits_engine();
    std::printf("map_menu_watch_test: PASS (%d checks)\n", g_checks);
    return 0;
}
