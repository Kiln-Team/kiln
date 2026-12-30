// SPDX-License-Identifier: MIT
// Host boundary checks for row 128 (map.display.{normal,custom,labels,special}) against real
// kiln::limits::LimitsEngine, map_list.cpp, select.cpp, and game_rows.cpp.
#include "../game_rows.h"
#include "../map_display_watch.h"
#include "../map_list.h"
#include "../select.h"
#include "services/limits.h"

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

using namespace kmk;
using namespace kmk::displaywatch;

struct FakePlayData {
    // Four 40-byte headers + 1,024 * 160-byte inline storage each, packed with the exact 0x28028 pitch.
    static constexpr size_t kPitch = 0x28028;
    static constexpr int64_t kNormalHdr = 0x100;
    static constexpr int64_t kCustomHdr = kNormalHdr + static_cast<int64_t>(kPitch);
    static constexpr int64_t kLabelsHdr = kCustomHdr + static_cast<int64_t>(kPitch);
    static constexpr int64_t kSpecialHdr = kLabelsHdr + static_cast<int64_t>(kPitch);

    std::vector<uint8_t> mem;
    MapLayout normal_layout{};
    Layout disp_layout{};

    FakePlayData() : mem(static_cast<size_t>(kSpecialHdr) + kPitch + 64, 0) {
        normal_layout.header = kNormalHdr;
        normal_layout.capacity = 1024;
        normal_layout.entry_size = 160;
        normal_layout.position = 0x10;
        normal_layout.z = 0x20;
        normal_layout.type = 0x28;
        normal_layout.visibility = 0x30;
        normal_layout.label = 0x50;
        normal_layout.label_hash = 0x60;
        normal_layout.color = 0x80;

        const std::map<std::string, int64_t> cst = {
            {"maplist/stock.cap", 1024},
            {"maplist/hdr.cap", 16},
            {"maplist/hdr.buf", 40},
            {"maplist/normal.inline", kNormalHdr + 40},
            {"maplist/normal.count", kNormalHdr + 8},
            {"maplist/normal.cap", kNormalHdr + 16},
            {"maplist/custom.count", kCustomHdr + 8},
            {"maplist/custom.cap", kCustomHdr + 16},
            {"maplist/labels.count", kLabelsHdr + 8},
            {"maplist/labels.cap", kLabelsHdr + 16},
            {"maplist/special.count", kSpecialHdr + 8},
            {"maplist/special.cap", kSpecialHdr + 16},
        };
        disp_layout = resolve_layout([](const char* f) { return std::string(f) == "qualified/markers.map_lists"; },
                                     [&](const char* n, int64_t* out) {
                                         auto it = cst.find(n);
                                         if (it == cst.end()) return false;
                                         *out = it->second;
                                         return true;
                                     });
        CHECK(disp_layout.valid);
        for (size_t i = 0; i < kListCount; ++i) init_list(i, 0, 1024);
    }

    uint8_t* ui() { return mem.data(); }
    uintptr_t ui_addr() const { return reinterpret_cast<uintptr_t>(mem.data()); }

    void init_list(size_t kind, uint64_t count, uint64_t cap = 1024, int64_t ptr_delta = 0) {
        const int64_t hdr = disp_layout.hdrs[kind];
        uint8_t* h = mem.data() + hdr;
        const uint64_t data = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(h) + 40 + ptr_delta);
        std::memcpy(h + 0, &data, 8);
        std::memcpy(h + 8, &count, 8);
        std::memcpy(h + 16, &cap, 8);
    }

    void fill_game_normal(uint64_t count, uint8_t tag = 0x5A) {
        init_list(kNormal, count, 1024);
        uint8_t* base = mem.data() + kNormalHdr + 40;
        for (uint64_t i = 0; i < count && i < 1024; ++i) {
            uint8_t* e = base + i * 160;
            std::memset(e, tag, 160);
            const uint32_t ty = 0x100u + static_cast<uint32_t>(i & 0xffu);
            std::memcpy(e + normal_layout.type, &ty, 4);
            e[normal_layout.visibility] = 2;
        }
    }

    DisplaySample read_header(size_t kind) const {
        uintptr_t h = 0, inl = 0;
        if (!checked_header_addr(ui_addr(), disp_layout.hdrs[kind], disp_layout.hdr_buf, &h, &inl)) return {};
        HeaderWords w{};
        std::memcpy(&w, reinterpret_cast<const void*>(h), sizeof(w));
        return validate_header_read(inl, w, disp_layout.stock_cap);
    }
};

struct DeliverLog {
    int warnings = 0;
    int observes = 0;
    int ends = 0;
    uint64_t last_warn_denied = 0;
};

void deliver_end(kiln::limits::LimitsEngine* eng, KilnOwner owner, const EndBatch& eb, DeliverLog* log) {
    if (eb.generation == 0 || eb.count == 0) return;
    const KilnLimitScope sc = MapDisplayWatch::scope(eb.generation);
    for (size_t i = 0; i < eb.count; ++i) {
        if (eng) CHECK(eng->end(owner, KilnStr{eb.keys[i], std::strlen(eb.keys[i])}, &sc) == KILN_OK);
        if (log) ++log->ends;
    }
}

void deliver_batch(kiln::limits::LimitsEngine* eng, KilnOwner owner, const Batch& b, DeliverLog* log) {
    deliver_end(eng, owner, b.end_prev, log);
    for (const EntryAction& act : b.items) {
        if (!act.key) continue;
        if (act.warn_full && log) {
            ++log->warnings;
            log->last_warn_denied = act.attributed ? act.denied : 0;
        }
        if (act.should_observe) {
            if (eng) {
                const KilnLimitObserve obs = MapDisplayWatch::build_observe(owner, act);
                CHECK(eng->observe(&obs, nullptr) == KILN_OK);
            }
            if (log) ++log->observes;
        }
    }
}

std::vector<Candidate> make_candidates(size_t n, std::vector<std::string>& key_storage, bool ranged_out = false) {
    key_storage.resize(n);
    std::vector<Candidate> c(n);
    for (size_t i = 0; i < n; ++i) {
        char buf[24];
        std::snprintf(buf, sizeof buf, "k%04zu", i);
        key_storage[i] = buf;
        c[i].requested = KILN_MARKER_MAP;
        c[i].source_rank = 0;
        c[i].priority = static_cast<int32_t>(n - i);
        c[i].ns = "mod";
        c[i].key = key_storage[i];
        c[i].publisher_generation = 1;
        c[i].x = ranged_out ? 5000.0 : (100.0 + static_cast<double>(i));
        c[i].y = 10.0;
        c[i].z = 100.0;
        c[i].max_distance = ranged_out ? 10.0f : 0.0f;
    }
    return c;
}

void test_layout_and_header_validation() {
    // Unqualified build must stay invalid.
    CHECK(!resolve_layout([](const char*) { return false; }, [](const char*, int64_t*) { return true; }).valid);

    // Real 264 and 270+ build constants from sigdb/symbols/client.d/limits-map.json resolve cleanly.
    const std::map<std::string, int64_t> c270 = {
        {"maplist/stock.cap", 1024},       {"maplist/hdr.cap", 16},        {"maplist/hdr.buf", 40},
        {"maplist/normal.inline", 0x371ff8}, {"maplist/normal.count", 0x371fd8}, {"maplist/normal.cap", 0x371fe0},
        {"maplist/custom.count", 0x39a000}, {"maplist/custom.cap", 0x39a008},
        {"maplist/labels.count", 0x3c2028}, {"maplist/labels.cap", 0x3c2030},
        {"maplist/special.count", 0x3ea050}, {"maplist/special.cap", 0x3ea058},
    };
    auto l270 = resolve_layout([](const char* f) { return std::string(f) == "qualified/markers.map_lists"; },
                               [&](const char* n, int64_t* out) {
                                   auto it = c270.find(n);
                                   if (it == c270.end()) return false;
                                   *out = it->second;
                                   return true;
                               });
    CHECK(l270.valid && l270.hdrs[kNormal] == 0x371fd0 && l270.hdrs[kCustom] == 0x399ff8 &&
          l270.hdrs[kLabels] == 0x3c2020 && l270.hdrs[kSpecial] == 0x3ea048);

    // Client 264 offsets (where older markers.client_map writer is unavailable, yet passive observation works).
    const std::map<std::string, int64_t> c264 = {
        {"maplist/stock.cap", 1024},         {"maplist/hdr.cap", 16},           {"maplist/hdr.buf", 40},
        {"maplist/normal.inline", 0x36ea28}, {"maplist/normal.count", 0x36ea08}, {"maplist/normal.cap", 0x36ea10},
        {"maplist/custom.count", 0x396a30},  {"maplist/custom.cap", 0x396a38},
        {"maplist/labels.count", 0x3bea58},  {"maplist/labels.cap", 0x3bea60},
        {"maplist/special.count", 0x3e6a80}, {"maplist/special.cap", 0x3e6a88},
    };
    auto l264 = resolve_layout([](const char* f) { return std::string(f) == "qualified/markers.map_lists"; },
                               [&](const char* n, int64_t* out) {
                                   auto it = c264.find(n);
                                   if (it == c264.end()) return false;
                                   *out = it->second;
                                   return true;
                               });
    CHECK(l264.valid && l264.hdrs[kNormal] == 0x36ea00 && l264.hdrs[kCustom] == 0x396a28 &&
          l264.hdrs[kLabels] == 0x3bea50 && l264.hdrs[kSpecial] == 0x3e6a78);

    // Bad pointer, bad capacity, count == 1025 all stay unknown; valid counts 0, 833, 1023, 1024 pass.
    FakePlayData pd;
    for (uint64_t cnt : {0ULL, 833ULL, 1023ULL, 1024ULL}) {
        pd.init_list(kNormal, cnt, 1024, 0);
        auto s = pd.read_header(kNormal);
        CHECK(s.valid && !s.attributed && s.total == cnt);
    }
    pd.init_list(kNormal, 1025, 1024, 0);
    CHECK(!pd.read_header(kNormal).valid);
    pd.init_list(kNormal, 100, 2048, 0);
    CHECK(!pd.read_header(kNormal).valid);
    pd.init_list(kNormal, 100, 1024, 8);
    CHECK(!pd.read_header(kNormal).valid);
}

void test_empty_mod_path_and_independent_lists() {
    std::string last_json;
    kiln::limits::LimitsEngine eng([](KilnOwner) { return true; },
                                   [&](std::string j) { last_json = std::move(j); },
                                   []() { return std::string("2026-01-01T00:00:00Z"); });
    eng.set_runtime("0.2.0-test", 1, KILN_SIDE_CLIENT, "0000", true, true);
    eng.enable_reporting();

    constexpr KilnOwner kOwner = 41;
    FakePlayData pd;
    MapDisplayWatch w;
    DeliverLog log{};

    // Empty-mod path (header reads only): normal=833, custom=0 (lazy pin cache), labels=6, special=1.
    pd.fill_game_normal(833);
    pd.init_list(kCustom, 0);
    pd.init_list(kLabels, 6);
    pd.init_list(kSpecial, 1);

    CHECK(w.due_for_extra_read(1, 1000));
    std::array<DisplaySample, kListCount> s1{{pd.read_header(kNormal), pd.read_header(kCustom),
                                              pd.read_header(kLabels), pd.read_header(kSpecial)}};
    w.mark_extra_read(1000);
    deliver_batch(&eng, kOwner, w.record(1, 1024, s1, 1000), &log);
    CHECK(log.warnings == 0 && log.observes == 4);
    CHECK(!w.due_for_extra_read(1, 1500));
    CHECK(w.due_for_extra_read(1, 2000));
    CHECK(last_json.find("\"key\":\"map.display.normal\"") != std::string::npos);
    CHECK(last_json.find("\"peakUsed\":833") != std::string::npos);
    CHECK(last_json.find("\"key\":\"map.display.custom\"") != std::string::npos);
    CHECK(last_json.find("\"key\":\"map.display.labels\"") != std::string::npos);
    CHECK(last_json.find("\"key\":\"map.display.special\"") != std::string::npos);
    // Split unknown on header-only reads: gameUsed == 0, kilnUsed == 0.
    CHECK(last_json.find("\"phase\":\"header read\"") != std::string::npos);

    const auto sample_all = [&]() {
        return std::array<DisplaySample, kListCount>{{pd.read_header(kNormal), pd.read_header(kCustom),
                                                      pd.read_header(kLabels), pd.read_header(kSpecial)}};
    };

    // Lazy pin cache grows 0 -> 528, map closes (drops to 0), reopens (600), then fills to 1,024:
    // peak stays monotonic across close/reopen and MUST NOT warn (warning is normal list only).
    pd.init_list(kCustom, 528);
    deliver_batch(&eng, kOwner, w.record(1, 1024, sample_all(), 2000), &log);
    CHECK(log.warnings == 0);
    pd.init_list(kCustom, 0);  // map closed
    deliver_batch(&eng, kOwner, w.record(1, 1024, sample_all(), 3000), &log);
    CHECK(log.warnings == 0);
    pd.init_list(kCustom, 600);  // map reopened
    deliver_batch(&eng, kOwner, w.record(1, 1024, sample_all(), 4000), &log);
    CHECK(log.warnings == 0);
    CHECK(last_json.find("\"peakUsed\":600") != std::string::npos);
    pd.init_list(kCustom, 1024);
    deliver_batch(&eng, kOwner, w.record(1, 1024, sample_all(), 5000), &log);
    CHECK(log.warnings == 0);
    CHECK(last_json.find("\"peakUsed\":1024") != std::string::npos);

    // Invalid normal count 1,025 leaves prior valid peak 833 intact and triggers zero warning.
    pd.init_list(kNormal, 1025);
    deliver_batch(&eng, kOwner, w.record(1, 1024, sample_all(), 6000), &log);
    CHECK(log.warnings == 0);

    // Normal reaches 1,024 on header-only path -> warns ONCE promptly (with no guessed omission count).
    pd.init_list(kNormal, 1024);
    deliver_batch(&eng, kOwner, w.record(1, 1024, sample_all(), 6100), &log);
    CHECK(log.warnings == 1 && log.last_warn_denied == 0);

    // Repeating 1,024 never warns a second time in the same world.
    deliver_batch(&eng, kOwner, w.record(1, 1024, sample_all(), 7200), &log);
    CHECK(log.warnings == 1);

    // Clean world stop ends all 4 keys; world 2 reusing the exact same PlayData address resets peaks & warning latch.
    deliver_end(&eng, kOwner, w.end_world(), &log);
    CHECK(log.ends == 4);
    pd.init_list(kNormal, 1024);
    deliver_batch(&eng, kOwner, w.record(2, 1024, sample_all(), 8000), &log);
    CHECK(log.warnings == 2);

    // World replacement without prior STOPPING (STARTED replacing world 2 -> world 3 at same address):
    // record() returns end_prev for generation 2 and resets the warning latch for generation 3.
    const Batch repl = w.record(3, 1024, sample_all(), 9000);
    CHECK(repl.end_prev.generation == 2 && repl.end_prev.count == 4);
    deliver_batch(&eng, kOwner, repl, &log);
    CHECK(log.ends == 8 && log.warnings == 3);
    // Hosted client always scopes display lists strictly to KILN_WORLD_CLIENT (never server world).
    const KilnLimitScope sc = MapDisplayWatch::scope(3);
    CHECK(sc.scope_kind == KILN_LIMIT_SCOPE_INSTANCE && sc.world_kind == KILN_WORLD_CLIENT && sc.generation == 3 &&
          sc.instance_id == 0);
}

void test_real_admission_append_tail_and_invariants() {
    std::string last_json;
    kiln::limits::LimitsEngine eng([](KilnOwner) { return true; },
                                   [&](std::string j) { last_json = std::move(j); },
                                   []() { return std::string("2026-01-01T00:00:00Z"); });
    eng.set_runtime("0.2.0-test", 1, KILN_SIDE_CLIENT, "0000", true, true);
    eng.enable_reporting();

    constexpr KilnOwner kOwner = 42;
    FakePlayData pd_obs, pd_plain;
    Appended last_obs{}, last_plain{};
    MapKeep keep{};
    MapDisplayWatch watch;
    DeliverLog log{};

    const auto run_post = [&](FakePlayData& pd, Appended& last, const std::vector<Candidate>& cands,
                              bool observe_on, uint64_t epoch, uint64_t now_ms, uint32_t* out_admitted,
                              uint32_t* out_denied, std::vector<uint32_t>* out_order = nullptr) {
        uint64_t count = 0, room = 0;
        CHECK(read_append_room(pd.ui(), pd.normal_layout, last, &count, &room) == ListState::Ok);
        View v{};
        v.world_active = true;
        v.cap[kSurfMap] = true;
        v.camera = true;
        v.viewport = true;
        v.map_room = static_cast<uint32_t>(room);

        std::vector<Admitted> adm;
        std::vector<uint32_t> order[3];
        uint32_t eligible = 0;
        admit(v, cands, &adm, order, observe_on ? &eligible : nullptr);

        std::vector<MapRow> mrows;
        mrows.reserve(order[kSurfMap].size());
        for (uint32_t idx : order[kSurfMap]) {
            mrows.push_back(map_row(cands[idx].x, cands[idx].y, cands[idx].z, 1001,
                                    KILN_MARKER_LABEL_NATIVE_TOOLTIP, cands[idx].key, true, 0xff00ff00u, true));
        }

        const bool had_prior = (last.n != 0);
        ListState st = ListState::Ok;
        bool attempted = false;
        uint32_t written = 0;
        if (!order[kSurfMap].empty() || had_prior) {
            attempted = true;
            written = append_rows(pd.ui(), pd.normal_layout, mrows.data(), static_cast<uint32_t>(mrows.size()), &last, &st);
            CHECK(st == ListState::Ok);
            keep.set(epoch, mrows.data(), written);
        }

        if (out_admitted) *out_admitted = static_cast<uint32_t>(order[kSurfMap].size());
        if (out_order) *out_order = order[kSurfMap];
        uint32_t cap_denied = 0;
        for (const auto& a : adm) {
            if (a.reason[kSurfMap] == KILN_MARKER_MAP_CAPACITY) ++cap_denied;
        }
        if (out_denied) *out_denied = cap_denied;

        if (observe_on) {
            NormalAdmissionInput in{};
            in.have_read = true;
            in.read_ui = pd.ui_addr();
            in.read_count = count;
            in.read_room = room;
            in.eligible = eligible;
            in.order_count = static_cast<uint32_t>(order[kSurfMap].size());
            in.had_prior_tail = had_prior;
            in.attempted_append = attempted;
            in.append_ok = (st == ListState::Ok);
            in.append_ui = pd.ui_addr();
            in.append_written = written;
            in.append_base = last.base;
            const DisplaySample ns = resolve_normal_admission(in, 1024);
            CHECK(ns.valid && ns.attributed && ns.denied == cap_denied);
            deliver_batch(&eng, kOwner,
                          watch.record(epoch, 1024, std::array<DisplaySample, kListCount>{{ns, {}, {}, {}}}, now_ms),
                          &log);
        }
    };

    // 1. Demand 833 + 190 = 1,023: all 190 admitted, zero displacement, zero warning; bytes identical with observer off.
    pd_obs.fill_game_normal(833);
    pd_plain.fill_game_normal(833);
    const std::vector<uint8_t> game_prefix(pd_obs.ui() + FakePlayData::kNormalHdr + 40,
                                           pd_obs.ui() + FakePlayData::kNormalHdr + 40 + 833 * 160);
    std::vector<std::string> keys;
    auto c190 = make_candidates(190, keys);
    uint32_t adm1 = 0, den1 = 0, adm1p = 0, den1p = 0;
    std::vector<uint32_t> ord1;
    run_post(pd_obs, last_obs, c190, true, 1, 1000, &adm1, &den1, &ord1);
    run_post(pd_plain, last_plain, c190, false, 1, 1000, &adm1p, &den1p);
    CHECK(adm1 == 190 && den1 == 0 && adm1p == 190 && den1p == 0 && log.warnings == 0);
    CHECK(std::memcmp(pd_obs.ui() + FakePlayData::kNormalHdr + 40, game_prefix.data(), game_prefix.size()) == 0);
    // Game bytes identical (ignoring the self-referential header data pointer at +0).
    CHECK(std::memcmp(pd_obs.ui() + FakePlayData::kNormalHdr + 8, pd_plain.ui() + FakePlayData::kNormalHdr + 8,
                      FakePlayData::kPitch - 8) == 0);
    // Verify appended_row_of (Remove) & tooltip label bytes preserved intact on slot 0.
    const uint8_t* first_kiln = pd_obs.ui() + FakePlayData::kNormalHdr + 40 + 833 * 160;
    CHECK(appended_row_of(pd_obs.ui(), pd_obs.normal_layout, last_obs, 1023, first_kiln) == 0);
    uint64_t lbl_len = 0;
    std::memcpy(&lbl_len, first_kiln + pd_obs.normal_layout.label + 8, 8);
    CHECK(lbl_len == 5);

    // 2. Identical old tail without game clear -> read_append_room reclaims 190 slots (base stays 833!),
    //    now demand 833 + 191 = 1,024 -> all 191 admitted, peak 1,024, ONE warning, 0 omitted.
    auto c191 = make_candidates(191, keys);
    uint32_t adm2 = 0, den2 = 0;
    std::vector<uint32_t> ord2;
    run_post(pd_obs, last_obs, c191, true, 1, 2000, &adm2, &den2, &ord2);
    CHECK(adm2 == 191 && den2 == 0 && log.warnings == 1 && log.last_warn_denied == 0);
    // Stable slot order: keys k0000..k0190 in lexicographic order; verify Remove & tooltip at slot 1,023 (index 190).
    for (size_t i = 1; i < ord2.size(); ++i) CHECK(c191[ord2[i - 1]].key < c191[ord2[i]].key);
    const uint8_t* last_kiln = pd_obs.ui() + FakePlayData::kNormalHdr + 40 + 1023 * 160;
    CHECK(appended_row_of(pd_obs.ui(), pd_obs.normal_layout, last_obs, 1024, last_kiln) == 190);
    uint64_t last_lbl_len = 0;
    std::memcpy(&last_lbl_len, last_kiln + pd_obs.normal_layout.label + 8, 8);
    CHECK(last_lbl_len == 5 && last_kiln[pd_obs.normal_layout.visibility] == 2);

    // Unticked step_end rewrite_kept does NOT double-count or mutate observer.
    ListState rw_st = ListState::Ok;
    pd_obs.fill_game_normal(833);
    const uint32_t rw = rewrite_kept(pd_obs.ui(), pd_obs.normal_layout, keep, 1, &last_obs, &rw_st);
    CHECK(rw_st == ListState::Ok && rw == 191 && log.warnings == 1);

    // SHOW then HIDE on the game prefix via real GameRowPass: compacts/restores cleanly without confusing observer.
    {
        GameRowPass pass;
        GameVisibility vis{};
        vis.bytes = {0, 1, 2, 3};
        RuleSet show_rules{};
        show_rules.show = true;
        show_rules.rules.push_back(GameRule{0x100u, KILN_MARKER_GAME_SHOW, KILN_MARKER_GAME_VISIBLE});
        uint8_t* data = pd_obs.ui() + FakePlayData::kNormalHdr + 40;
        // Mark row 0 as game-hidden (byte 0) of type 0x100u.
        data[pd_obs.normal_layout.visibility] = 0;
        uint64_t kept_show = 0;
        bool changed_show = false;
        const uint64_t total_show =
            pass.apply(data, 833, 1024, pd_obs.normal_layout, 0x38, show_rules, vis, &kept_show, &changed_show);
        CHECK(total_show == 1024 && kept_show == 833 && changed_show && data[pd_obs.normal_layout.visibility] == 2);
        // Switch rule to HIDE for type 0x100u: GameRowPass restores source and removes type 0x100u rows cleanly.
        RuleSet hide_rules{};
        hide_rules.rules.push_back(GameRule{0x100u, KILN_MARKER_GAME_HIDE, 0});
        uint64_t kept_hide = 0;
        bool changed_hide = false;
        const uint64_t total_hide =
            pass.apply(data, 833, 1024, pd_obs.normal_layout, 0x38, hide_rules, vis, &kept_hide, &changed_hide);
        CHECK(total_hide < 1024 && kept_hide < 833 && changed_hide);
    }

    // 3. Demand 833 + 192 = 1,025 -> 191 admitted, 1 denied (MapCapacity), peak capped at 1,024, refusal recorded, still 1 warning.
    pd_obs.fill_game_normal(833);
    auto c192 = make_candidates(192, keys);
    uint32_t adm3 = 0, den3 = 0;
    run_post(pd_obs, last_obs, c192, true, 1, 2100, &adm3, &den3);
    CHECK(adm3 == 191 && den3 == 1 && log.warnings == 1);
    CHECK(last_json.find("\"peakUsed\":1024") != std::string::npos);
    CHECK(last_json.find("\"requestedAdd\":1") != std::string::npos);
    CHECK(last_json.find("MapCapacity") != std::string::npos);

    // 4. Later return when game rows drop to 830 -> all 192 fit (denied == 0).
    pd_obs.fill_game_normal(830);
    uint32_t adm4 = 0, den4 = 0;
    run_post(pd_obs, last_obs, c192, true, 1, 3200, &adm4, &den4);
    CHECK(adm4 == 192 && den4 == 0);

    // 5. Same count with DIFFERENT game rows (game overwrote tail with different bytes):
    //    read_append_room must NOT reclaim the old tail!
    pd_obs.fill_game_normal(1022, 0x77);
    uint64_t c_same = 0, r_same = 0;
    CHECK(read_append_room(pd_obs.ui(), pd_obs.normal_layout, last_obs, &c_same, &r_same) == ListState::Ok);
    CHECK(c_same == 1022 && r_same == 2);

    // 6. World 2: 1,024 game rows + 1 eligible mod -> 0 admitted, 1 denied, ONE warning reporting 1 omitted icon!
    deliver_end(&eng, kOwner, watch.end_world(), &log);
    last_obs = Appended{};
    pd_obs.fill_game_normal(1024);
    auto c1 = make_candidates(1, keys);
    uint32_t adm5 = 0, den5 = 0;
    run_post(pd_obs, last_obs, c1, true, 2, 4000, &adm5, &den5);
    CHECK(adm5 == 0 && den5 == 1 && log.warnings == 2 && log.last_warn_denied == 1);

    // 7. World 3: nominations rejected by range filter MUST NOT trigger warning or capacity omission!
    deliver_end(&eng, kOwner, watch.end_world(), &log);
    last_obs = Appended{};
    pd_obs.fill_game_normal(833);
    auto c_far = make_candidates(250, keys, /*ranged_out=*/true);
    uint32_t adm6 = 0, den6 = 0;
    run_post(pd_obs, last_obs, c_far, true, 3, 5000, &adm6, &den6);
    CHECK(adm6 == 0 && den6 == 0 && log.warnings == 2);

    // 8. Attribution invalidation checks: changed object, base mismatch, failed write, or short write.
    NormalAdmissionInput bad{};
    bad.have_read = true;
    bad.read_ui = pd_obs.ui_addr();
    bad.read_count = 833;
    bad.read_room = 191;
    bad.eligible = 10;
    bad.order_count = 10;
    bad.attempted_append = true;
    bad.append_ok = true;
    bad.append_ui = pd_obs.ui_addr();
    bad.append_written = 10;
    bad.append_base = 833;
    CHECK(resolve_normal_admission(bad, 1024).attributed);

    auto bad_obj = bad;
    bad_obj.append_ui += 16;
    CHECK(!resolve_normal_admission(bad_obj, 1024).valid);

    auto bad_short = bad;
    bad_short.append_written = 9;
    CHECK(!resolve_normal_admission(bad_short, 1024).valid);

    auto bad_base = bad;
    bad_base.append_base = 834;
    CHECK(!resolve_normal_admission(bad_base, 1024).valid);

    auto bad_fail = bad;
    bad_fail.append_ok = false;
    CHECK(!resolve_normal_admission(bad_fail, 1024).valid);

    // 9. Observer unavailable (null LimitsEngine) leaves everything clean and non-crashing.
    DeliverLog null_log{};
    deliver_batch(nullptr, kOwner,
                  watch.record(4, 1024, std::array<DisplaySample, kListCount>{{pd_obs.read_header(kNormal), {}, {}, {}}},
                               6000),
                  &null_log);
    CHECK(null_log.observes == 1);
}

}  // namespace

int main() {
    test_layout_and_header_validation();
    test_empty_mod_path_and_independent_lists();
    test_real_admission_append_tail_and_invariants();
    std::printf("map_display_watch_test: PASS (%d checks)\n", g_checks);
    return 0;
}
