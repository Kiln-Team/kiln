// SPDX-License-Identifier: MIT
// Host unit and integration tests for per-slot EMF world data isolation (src/world_slots.h + src/api_game.cpp +
// lua/src/lua_host/save_writer.h + src/io_worker.h).
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include "emf/emf.hpp"
#include "emf_internal.h"
#include "ini_lock.h"
#include "io_worker.h"
#include "lua_libraries.h"
#include "services/kiln_saves.h"
#include "services/kiln_settings.h"
#include "slow_parts.h"
#include "world_slots.h"
#include "../lua/src/lua_host/save_writer.h"

namespace fs = std::filesystem;

namespace kemf {
const KilnApi* g_api = nullptr;
KilnOwner g_owner = 7;
uint32_t g_side = KILN_SIDE_SERVER;
Services S;
Paths P;
thread_local Context t_ctx;
std::vector<std::unique_ptr<Mod>> g_mods;
std::mutex g_mods_mutex;
static Mod g_mod;
static std::mutex g_log_mu;
static std::vector<std::string> g_log_lines;
static std::unique_ptr<io::Worker> g_worker;

Mod* caller_mod(const void*) { return &g_mod; }
Mod* mod_of_address(const void*) { return &g_mod; }
Mod* find_mod(std::string_view) { return nullptr; }
const char* mod_name(const Mod*) { return "testmod"; }
bool valid_mod_id(std::string_view) { return true; }
void unsupported(const Mod*, const char* fn, const char* why) {
    std::lock_guard lk(g_log_mu);
    g_log_lines.push_back(std::string("unsupported: ") + fn + ": " + (why ? why : ""));
}
void refuse(const Mod*, const char* fn, const char* why, bool) {
    std::lock_guard lk(g_log_mu);
    g_log_lines.push_back(std::string("refuse: ") + fn + ": " + why);
}
void note_call(const char*) {}
void logf(int level, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const std::string s = vformat(fmt, ap);
    va_end(ap);
    std::lock_guard lk(g_log_mu);
    g_log_lines.push_back((level == KILN_LOG_WARN ? "W: " : "I: ") + s);
}
void mod_logf(const Mod*, int level, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const std::string s = vformat(fmt, ap);
    va_end(ap);
    std::lock_guard lk(g_log_mu);
    g_log_lines.push_back((level == KILN_LOG_WARN ? "W: " : "I: ") + s);
}
uint64_t now_ms() { return 1000; }
uint64_t qpc_ns() { return 0; }
static uint32_t g_session = 1;
uint32_t server_session() { return g_session; }
bool windows_want_frame() { return false; }
EmfWorld* world_of_kind(uint32_t kind) { return reinterpret_cast<EmfWorld*>(g_api ? g_api->world(kind) : 0); }
bool on_thread_of(EmfWorld* w) { return g_api && g_api->on_tick_thread() && w == world_of_kind(KILN_WORLD_SERVER); }
bool guarded(Mod*, const char*, ThunkFn fn, void* ctx) { return fn(ctx), true; }
uint32_t type_size(uint32_t) { return 0; }
std::wstring to_wide(std::string_view s) { return std::wstring(s.begin(), s.end()); }
std::string path_utf8(const fs::path& p) { return p.string(); }
void io_post(const char* what, std::function<void()> job) {
    if (g_worker) g_worker->post(what ? what : "job", std::move(job));
    else if (job) job();
}
static std::atomic<int> g_io_delay_ms{0};  // a slow disk, for everything kiln-emf writes
bool write_file_atomic(const fs::path& file, std::string_view text) {
    if (const int d = g_io_delay_ms.load()) std::this_thread::sleep_for(std::chrono::milliseconds(d));
    return world_slots::default_write_atomic(file, text);
}
void players_world_loaded() {}
uint32_t spawn_pickup_for(Mod*, uint32_t, uint32_t, KilnVec3) { return 0; }
std::string settings_summary(const Mod*) { return {}; }
bool settings_set_text(const char*, const char*, const char*, std::string*) { return false; }
void fill_spawn(EmfApi*) {}
}  // namespace kemf

using namespace kemf;

namespace {

int g_checks = 0, g_failures = 0;
void check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL: %s\n", what);
    }
}

void write_text(const fs::path& p, std::string_view s) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(s.data(), static_cast<std::streamsize>(s.size()));
}

std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return "";
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

struct TempDir {
    fs::path root;
    explicit TempDir(const char* tag) {
        static int seq = 0;
        root = fs::temp_directory_path() / ("kemf-world-slots-" + std::to_string(getpid()) + "-" + std::to_string(++seq) + "-" + tag);
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    world_slots::Paths paths() const {
        world_slots::Paths p;
        p.emf_config = root / "game" / "emf" / "config";
        p.world_settings = root / "config" / "emf" / "world_settings";
        p.record = p.emf_config / "emf" / "worlds.txt";
        p.move_journal = p.emf_config / "emf" / "worlds.move";
        return p;
    }
};

constexpr uint8_t kGuidA[16] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x01};
constexpr uint8_t kGuidB[16] = {0xaa, 0xbb, 0xcc, 0xdd, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0x00, 0x11, 0x02};
constexpr uint8_t kGuidC[16] = {0xde, 0xad, 0xbe, 0xef, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc, 0xde, 0xf0, 0x12, 0x34, 0x56, 0x03};
constexpr uint8_t kGuidD[16] = {0x0f, 0x1e, 0x2d, 0x3c, 0x4b, 0x5a, 0x69, 0x78, 0x87, 0x96, 0xa5, 0xb4, 0xc3, 0xd2, 0xe1, 0x04};
constexpr uint8_t kGuidZero[16] = {};

void test_basic_lifecycle_and_unknown_files() {
    TempDir td("basic");
    const auto p = td.paths();
    const std::string gA = world_slots::format_guid(kGuidA);
    const std::string gB = world_slots::format_guid(kGuidB);

    // Existing pre-update files for slot 0001 + unknown files that must stay untouched.
    write_text(p.emf_config / "mod_a" / "0001.txt", "worldA-modA");
    write_text(p.emf_config / "mod_a" / "0001.players.txt", "playersA-modA");
    write_text(p.emf_config / "mod_a" / "custom.dat", "keep-me");
    write_text(p.emf_config / "mod_a" / "0001.bak", "keep-bak");
    write_text(p.emf_config / "mod_a" / "sub" / "0001.txt", "keep-nested");
    write_text(p.emf_config / "mod_a.ini", "enabled=1\n");
    write_text(p.world_settings / "0001.txt", "resourceDropStackAmountFactor=2\n");
    write_text(p.world_settings / "notes.txt", "keep-ws-note");

    std::vector<std::pair<bool, std::string>> logs;
    int flushes = 0, renames = 0, writes = 0;
    world_slots::Hooks h;
    h.flush_writers = [&](std::string&) { ++flushes; return true; };
    h.rename_no_replace = [&](const fs::path& a, const fs::path& b) { ++renames; return world_slots::default_rename_no_replace(a, b); };
    h.write_atomic = [&](const fs::path& f, std::string_view t) { ++writes; return world_slots::default_write_atomic(f, t); };
    h.log = [&](bool w, const std::string& m) { logs.push_back({w, m}); };

    world_slots::Manager mgr(p, h);

    // Rule 2: no record yet, existing world loads -> adopt files, record GUID A.
    auto r1 = mgr.on_load(0x0001, true, kGuidA, false);
    check(r1.changed && !r1.failed && r1.stashed == 0 && r1.restored == 0, "first load adopts existing files");
    check(flushes == 0 && renames == 0 && writes == 1, "first load writes worlds.txt only");
    check(slurp(p.emf_config / "mod_a" / "0001.txt") == "worldA-modA", "first load keeps mod data in place");

    // Rule 1: same GUID again -> fast path: zero flushes, zero renames, zero writes.
    flushes = renames = writes = 0;
    auto r2 = mgr.on_load(0x0001, true, kGuidA, false);
    check(!r2.changed && !r2.failed && flushes == 0 && renames == 0 && writes == 0, "same GUID is a zero-cost no-op");

    // Rule 3: different GUID (World B) takes slot 0001 -> put aside World A's exact files.
    logs.clear();
    auto r3 = mgr.on_load(0x0001, true, kGuidB, false);
    check(r3.changed && !r3.failed && r3.stashed == 3 && r3.restored == 0 && r3.stash_tag == gA,
          "world B puts aside World A's 3 exact files under GUID A");
    check(flushes == 1, "switch flushes writers before renaming");
    check(!fs::exists(p.emf_config / "mod_a" / "0001.txt"), "active world file moved aside");
    check(!fs::exists(p.emf_config / "mod_a" / "0001.players.txt"), "active players file moved aside");
    check(!fs::exists(p.world_settings / "0001.txt"), "active world_settings file moved aside");
    check(slurp(p.emf_config / "mod_a" / ("0001." + gA + ".txt")) == "worldA-modA", "world A mod file stashed");
    check(slurp(p.emf_config / "mod_a" / ("0001." + gA + ".players.txt")) == "playersA-modA", "world A players file stashed");
    check(slurp(p.world_settings / ("0001." + gA + ".txt")) == "resourceDropStackAmountFactor=2\n", "world A ws stashed");
    check(slurp(p.emf_config / "mod_a" / "custom.dat") == "keep-me", "unknown file untouched");
    check(slurp(p.emf_config / "mod_a" / "0001.bak") == "keep-bak", "unknown slot prefix file untouched");
    check(slurp(p.emf_config / "mod_a" / "sub" / "0001.txt") == "keep-nested", "nested file untouched");
    check(slurp(p.emf_config / "mod_a.ini") == "enabled=1\n", "mod ini untouched");
    check(slurp(p.world_settings / "notes.txt") == "keep-ws-note", "unknown ws file untouched");
    check(logs.size() == 1 && !logs[0].first && logs[0].second.find("put aside 3 file(s) as 0001." + gA) != std::string::npos,
          "one plain info line logs count and archive name");
    check(!fs::exists(p.move_journal), "move journal removed on success");

    // World B writes its own data under the usual 0001.* names (downgrade-compatible).
    write_text(p.emf_config / "mod_a" / "0001.txt", "worldB-modA");
    write_text(p.world_settings / "0001.txt", "resourceDropStackAmountFactor=1.25\n");

    // World A returns to slot 0001 -> World B stashed, World A restored!
    logs.clear();
    auto r4 = mgr.on_load(0x0001, true, kGuidA, false);
    check(r4.changed && !r4.failed && r4.stashed == 2 && r4.restored == 3, "World A return stashes B and restores A");
    check(slurp(p.emf_config / "mod_a" / "0001.txt") == "worldA-modA", "World A mod file restored");
    check(slurp(p.emf_config / "mod_a" / "0001.players.txt") == "playersA-modA", "World A players file restored");
    check(slurp(p.world_settings / "0001.txt") == "resourceDropStackAmountFactor=2\n", "World A ws restored");
    check(slurp(p.emf_config / "mod_a" / ("0001." + gB + ".txt")) == "worldB-modA", "World B mod file stashed");
    check(slurp(p.world_settings / ("0001." + gB + ".txt")) == "resourceDropStackAmountFactor=1.25\n", "World B ws stashed");
    check(!fs::exists(p.emf_config / "mod_a" / ("0001." + gA + ".txt")), "World A archive moved back to active");
    check(logs.size() == 1 && !logs[0].first && logs[0].second.find("restored 3 file(s)") != std::string::npos,
          "one plain info line logs stash and restore");
}

void test_brand_new_world() {
    TempDir td("new_world");
    const auto p = td.paths();
    const std::string gA = world_slots::format_guid(kGuidA);
    const std::string gB = world_slots::format_guid(kGuidB);
    const fs::path file = p.emf_config / "mod_a" / "0001.txt";

    world_slots::Manager mgr(p);
    write_text(file, "worldA");
    check(mgr.on_load(0x0001, true, kGuidA, false).changed, "record World A");

    // The game has just made World B in slot 0001.
    auto r_new = mgr.on_load(0x0001, true, kGuidB, true);
    check(r_new.changed && !r_new.failed && r_new.stashed == 1 && r_new.stash_tag == gA, "a new world puts World A's files aside");
    check(!fs::exists(file) && slurp(p.emf_config / "mod_a" / ("0001." + gA + ".txt")) == "worldA", "the new world starts clean");
    check(slurp(p.record).find("0001=" + gB + "\n") != std::string::npos, "the new world's GUID is recorded at once");

    // World B was never saved by the game, but a mod wrote; World A comes back. Nothing is lost.
    write_text(file, "worldB");
    auto r_back = mgr.on_load(0x0001, true, kGuidA, false);
    check(r_back.stashed == 1 && r_back.restored == 1 && slurp(file) == "worldA" &&
              slurp(p.emf_config / "mod_a" / ("0001." + gB + ".txt")) == "worldB",
          "World A returns and World B's data is kept under its GUID");

    // The first start after the update: files nobody has a record for.
    //  - a brand-new world: they are an earlier world's, and nobody knows which one
    TempDir td2("preupdate_new");
    const auto p2 = td2.paths();
    const fs::path file2 = p2.emf_config / "mod_a" / "0001.txt";
    write_text(file2, "old-preupdate");
    write_text(p2.world_settings / "0001.txt", "old-settings");
    world_slots::Manager mgr2(p2);
    auto r_pre = mgr2.on_load(0x0001, true, kGuidB, true);
    check(r_pre.changed && !r_pre.failed && r_pre.stashed == 2 && r_pre.stash_tag == "unknown", "files without a record are put aside as unknown");
    check(!fs::exists(file2) && slurp(p2.emf_config / "mod_a" / "0001.unknown.txt") == "old-preupdate" &&
              !fs::exists(p2.world_settings / "0001.txt") && slurp(p2.world_settings / "0001.unknown.txt") == "old-settings",
          "a new world does not inherit files without a record, and they are kept");
    //  - and the same in another slot and again in this one: a taken name is never reused
    write_text(p2.emf_config / "mod_a" / "0002.txt", "old-2");
    fs::remove(p2.record);
    write_text(file2, "again");
    check(mgr2.on_load(0x0001, true, kGuidC, true).stash_tag == "unknown-2" &&
              slurp(p2.emf_config / "mod_a" / "0001.unknown.txt") == "old-preupdate" &&
              slurp(p2.emf_config / "mod_a" / "0001.unknown-2.txt") == "again",
          "a second unknown set gets a name of its own");
    //  - a world that has a save: they are taken for its own, as before
    check(mgr2.on_load(0x0002, true, kGuidD, false).stashed == 0 && slurp(p2.emf_config / "mod_a" / "0002.txt") == "old-2",
          "a saved world keeps files without a record");
}

void test_both_storages_and_different_slots() {
    TempDir td("storages");
    const auto p = td.paths();
    world_slots::Manager mgr(p);

    // Local slot 0 (0x0001), Steam cloud slot 0 (0x0101), and Local slot 1 (0x0002).
    write_text(p.emf_config / "mod_a" / "0001.txt", "local-0-A");
    write_text(p.emf_config / "mod_a" / "0101.txt", "cloud-0-B");
    write_text(p.emf_config / "mod_a" / "0002.txt", "local-1-C");
    check(mgr.on_load(0x0001, true, kGuidA, false).changed, "adopt local 0001");
    check(mgr.on_load(0x0101, true, kGuidB, false).changed, "adopt cloud 0101");
    check(mgr.on_load(0x0002, true, kGuidC, false).changed, "adopt local 0002");

    // Replace local 0x0001 with a new world -> cloud 0x0101 and local 0x0002 completely untouched.
    auto r = mgr.on_load(0x0001, true, kGuidD, true);
    check(r.stashed == 1 && !fs::exists(p.emf_config / "mod_a" / "0001.txt"), "local 0001 isolated");
    check(slurp(p.emf_config / "mod_a" / "0101.txt") == "cloud-0-B", "cloud 0101 untouched");
    check(slurp(p.emf_config / "mod_a" / "0002.txt") == "local-1-C", "local 0002 untouched");

    // Replace cloud 0x0101 with GUID C -> local 0x0001 and 0x0002 untouched.
    write_text(p.emf_config / "mod_a" / "0001.txt", "local-0-new");
    auto r2 = mgr.on_load(0x0101, true, kGuidC, false);
    check(r2.stashed == 1 && !fs::exists(p.emf_config / "mod_a" / "0101.txt"), "cloud 0101 isolated");
    check(slurp(p.emf_config / "mod_a" / ("0101." + world_slots::format_guid(kGuidB) + ".txt")) == "cloud-0-B",
          "cloud 0101 stashed under GUID B");
    check(slurp(p.emf_config / "mod_a" / "0001.txt") == "local-0-new", "local 0001 untouched by cloud 0101 switch");
    check(slurp(p.emf_config / "mod_a" / "0002.txt") == "local-1-C", "local 0002 untouched by cloud 0101 switch");
}

void test_unknown_guid_and_errors() {
    TempDir td("errors");
    const auto p = td.paths();
    const std::string gA = world_slots::format_guid(kGuidA);
    write_text(p.emf_config / "mod_a" / "0001.txt", "worldA");
    write_text(p.emf_config / "mod_b" / "0001.txt", "worldA-b");

    std::vector<std::pair<bool, std::string>> logs;
    world_slots::Hooks h;
    h.log = [&](bool w, const std::string& m) { logs.push_back({w, m}); };
    world_slots::Manager mgr(p, h);
    check(mgr.on_load(0x0001, true, kGuidA, false).changed, "record A");

    // No GUID: an unknown world, whatever else is said about it -> warn once, change nothing.
    for (const bool fresh : {true, false}) {
        logs.clear();
        const auto r = mgr.on_load(0x0001, false, kGuidZero, fresh);
        check(r.failed && !r.changed && logs.size() == 1 && logs[0].second.find("no world GUID") != std::string::npos && slurp(p.emf_config / "mod_a" / "0001.txt") == "worldA" &&
                  slurp(p.record).find("0001=" + gA + "\n") != std::string::npos,
              "an unknown world is never treated as a new one");
    }
    logs.clear();
    auto r_noguid = mgr.on_load(0x0001, false, kGuidZero, false);
    check(r_noguid.failed && !r_noguid.changed && logs.size() == 1 && logs[0].first, "no GUID warns and changes nothing");
    check(slurp(p.emf_config / "mod_a" / "0001.txt") == "worldA", "files kept on no GUID");

    // All-zero GUID even with has_guid=true -> treated as no GUID.
    logs.clear();
    auto r_zero = mgr.on_load(0x0001, true, kGuidZero, false);
    check(r_zero.failed && !r_zero.changed && logs.size() == 1 && logs[0].first, "all-zero GUID warns and changes nothing");

    // Colliding stash destination -> refuse before renaming ANY file, never overwrite.
    write_text(p.emf_config / "mod_b" / ("0001." + gA + ".txt"), "do-not-overwrite");
    logs.clear();
    auto r_col = mgr.on_load(0x0001, true, kGuidB, false);
    check(r_col.failed && !r_col.changed && logs.size() == 1 && logs[0].first, "colliding destination refuses with warning");
    check(slurp(p.emf_config / "mod_a" / "0001.txt") == "worldA", "mod_a untouched on mod_b collision");
    check(slurp(p.emf_config / "mod_b" / "0001.txt") == "worldA-b", "mod_b untouched on collision");
    check(slurp(p.emf_config / "mod_b" / ("0001." + gA + ".txt")) == "do-not-overwrite", "existing archive untouched");
    fs::remove(p.emf_config / "mod_b" / ("0001." + gA + ".txt"));

    // Failing rename on 2nd stash -> rolls back 1st stash completely.
    int calls = 0;
    world_slots::Hooks hf = h;
    hf.rename_no_replace = [&](const fs::path& a, const fs::path& b) {
        if (++calls == 2) return false;
        return world_slots::default_rename_no_replace(a, b);
    };
    logs.clear();
    world_slots::Manager mgr_fail(p, hf);
    auto r_f1 = mgr_fail.on_load(0x0001, true, kGuidB, false);
    check(r_f1.failed && !r_f1.changed && logs.size() == 1 && logs[0].first, "2nd stash rename failure warns and fails");
    check(slurp(p.emf_config / "mod_a" / "0001.txt") == "worldA" && slurp(p.emf_config / "mod_b" / "0001.txt") == "worldA-b",
          "1st stash rename rolled back cleanly");
    check(!fs::exists(p.emf_config / "mod_a" / ("0001." + gA + ".txt")) && !fs::exists(p.move_journal),
          "no leftover stashed file or journal after rollback");
    check(slurp(p.record).find("0001=" + gA + "\n") != std::string::npos, "worlds.txt still records GUID A");

    // Failing rename on 2nd restore -> rolls back 1st restore AND all stashes.
    write_text(p.emf_config / "mod_a" / ("0001." + world_slots::format_guid(kGuidB) + ".txt"), "worldB-a");
    write_text(p.emf_config / "mod_b" / ("0001." + world_slots::format_guid(kGuidB) + ".txt"), "worldB-b");
    calls = 0;
    hf.rename_no_replace = [&](const fs::path& a, const fs::path& b) {
        if (++calls == 4) return false;  // 1,2 = stashes, 3 = 1st restore, 4 = 2nd restore fails
        return world_slots::default_rename_no_replace(a, b);
    };
    logs.clear();
    world_slots::Manager mgr_fail_r(p, hf);
    auto r_f2 = mgr_fail_r.on_load(0x0001, true, kGuidB, false);
    check(r_f2.failed && !r_f2.changed && logs.size() == 1 && logs[0].first, "2nd restore rename failure warns and fails");
    check(slurp(p.emf_config / "mod_a" / "0001.txt") == "worldA" && slurp(p.emf_config / "mod_b" / "0001.txt") == "worldA-b",
          "stashes rolled back after restore failure");
    check(slurp(p.emf_config / "mod_a" / ("0001." + world_slots::format_guid(kGuidB) + ".txt")) == "worldB-a" &&
              slurp(p.emf_config / "mod_b" / ("0001." + world_slots::format_guid(kGuidB) + ".txt")) == "worldB-b",
          "1st restore rolled back after 2nd restore failure");
    check(!fs::exists(p.move_journal), "journal removed after full rollback");

    // Failing worlds.txt write after all renames -> rolls back all restores and stashes.
    world_slots::Hooks hw = h;
    hw.write_atomic = [&](const fs::path& f, std::string_view t) {
        if (f == p.record) return false;
        return world_slots::default_write_atomic(f, t);
    };
    logs.clear();
    world_slots::Manager mgr_fail_w(p, hw);
    auto r_fw = mgr_fail_w.on_load(0x0001, true, kGuidB, false);
    check(r_fw.failed && !r_fw.changed && logs.size() == 1 && logs[0].first, "worlds.txt write failure warns and rolls back");
    check(slurp(p.emf_config / "mod_a" / "0001.txt") == "worldA" &&
              slurp(p.emf_config / "mod_a" / ("0001." + world_slots::format_guid(kGuidB) + ".txt")) == "worldB-a" &&
              !fs::exists(p.move_journal),
          "all renames rolled back when worlds.txt cannot be written");

    // Corrupt worlds.txt -> warns and leaves everything untouched.
    write_text(p.record, "not a valid record line\n");
    logs.clear();
    auto r_bad = mgr.on_load(0x0001, true, kGuidB, false);
    check(r_bad.failed && !r_bad.changed && logs.size() == 1 && logs[0].first, "corrupt worlds.txt warns and changes nothing");
    check(slurp(p.emf_config / "mod_a" / "0001.txt") == "worldA", "files untouched when worlds.txt is corrupt");

    // Symlinked slot file -> refused safely.
    TempDir td_sym("symlink");
    const auto ps = td_sym.paths();
    write_text(td_sym.root / "outside.txt", "secret");
    fs::create_directories(ps.emf_config / "mod_a");
    fs::create_symlink(td_sym.root / "outside.txt", ps.emf_config / "mod_a" / "0001.txt");
    world_slots::Manager mgr_s(ps, h);
    check(mgr_s.on_load(0x0001, true, kGuidA, false).changed, "record A before symlink check");
    logs.clear();
    auto r_sym = mgr_s.on_load(0x0001, true, kGuidB, false);
    check(r_sym.failed && !r_sym.changed, "symlinked slot file refused");
    check(slurp(td_sym.root / "outside.txt") == "secret", "symlink target untouched");

    // A mod folder that is a link (a player keeps it on another drive): the mod writes through it, so its files move too.
    TempDir td_dir("linked_folder");
    const auto pd = td_dir.paths();
    write_text(td_dir.root / "elsewhere" / "0001.txt", "worldA");
    fs::create_directories(pd.emf_config);
    fs::create_directory_symlink(td_dir.root / "elsewhere", pd.emf_config / "mod_a");
    fs::create_directory_symlink(td_dir.root / "gone", pd.emf_config / "mod_b");
    world_slots::Manager mgr_d(pd, h);
    check(mgr_d.on_load(0x0001, true, kGuidA, false).changed, "record A with a linked mod folder");
    const auto r_dir = mgr_d.on_load(0x0001, true, kGuidB, false);
    check(r_dir.stashed == 1 && !fs::exists(pd.emf_config / "mod_a" / "0001.txt") &&
              slurp(td_dir.root / "elsewhere" / ("0001." + gA + ".txt")) == "worldA",
          "a linked mod folder's file is put aside where it lies");
}

void test_crash_recovery_all_points() {
    const std::string gA = world_slots::format_guid(kGuidA);
    const std::string gB = world_slots::format_guid(kGuidB);

    // Test crashing at every step of a 2-stash + 2-restore move:
    //   crash_at = 0: after writing worlds.move, 0 renames done
    //   crash_at = 1: between stash 1 and stash 2
    //   crash_at = 2: after both stashes, 0 restores done
    //   crash_at = 3: between restore 1 and restore 2
    //   crash_at = 4: after all renames and worlds.txt commit, before removing worlds.move
    for (int crash_at = 0; crash_at <= 4; ++crash_at) {
        TempDir td("crash");
        const auto p = td.paths();
        write_text(p.emf_config / "mod_a" / "0001.txt", "A-a");
        write_text(p.emf_config / "mod_b" / "0001.txt", "A-b");
        write_text(p.emf_config / "mod_a" / ("0001." + gB + ".txt"), "B-a");
        write_text(p.emf_config / "mod_b" / ("0001." + gB + ".txt"), "B-b");

        world_slots::Manager init_mgr(p);
        check(init_mgr.on_load(0x0001, true, kGuidA, false).changed, "crash setup records A");

        // Construct the exact on-disk state left by a sudden process kill at `crash_at`.
        world_slots::MoveJournal j;
        j.slot = 0x0001;
        j.stash_tag = gA;
        j.to_id = gB;
        j.stash = {
            {p.emf_config / "mod_a" / "0001.txt", p.emf_config / "mod_a" / ("0001." + gA + ".txt")},
            {p.emf_config / "mod_b" / "0001.txt", p.emf_config / "mod_b" / ("0001." + gA + ".txt")},
        };
        j.restore = {
            {p.emf_config / "mod_a" / ("0001." + gB + ".txt"), p.emf_config / "mod_a" / "0001.txt"},
            {p.emf_config / "mod_b" / ("0001." + gB + ".txt"), p.emf_config / "mod_b" / "0001.txt"},
        };
        std::string jtext;
        check(world_slots::serialize_journal(j, jtext), "serialize crash journal");
        check(world_slots::default_write_atomic(p.move_journal, jtext), "write crash journal");
        if (crash_at >= 1) check(world_slots::default_rename_no_replace(j.stash[0].from, j.stash[0].to), "sim stash 0");
        if (crash_at >= 2) check(world_slots::default_rename_no_replace(j.stash[1].from, j.stash[1].to), "sim stash 1");
        if (crash_at >= 3) check(world_slots::default_rename_no_replace(j.restore[0].from, j.restore[0].to), "sim restore 0");
        if (crash_at >= 4) {
            check(world_slots::default_rename_no_replace(j.restore[1].from, j.restore[1].to), "sim restore 1");
            check(world_slots::default_write_atomic(p.record, world_slots::serialize_record({{0x0001, gB}})), "sim commit");
        }

        // Next load (World B) recovers cleanly and leaves World B active and World A stashed.
        world_slots::Manager rec_mgr(p);
        auto res = rec_mgr.on_load(0x0001, true, kGuidB, false);
        check(res.recovered_journal && !res.failed && !fs::exists(p.move_journal), "crash recovery completed and removed journal");
        check(slurp(p.emf_config / "mod_a" / "0001.txt") == "B-a" && slurp(p.emf_config / "mod_b" / "0001.txt") == "B-b",
              "crash recovery left World B active");
        check(slurp(p.emf_config / "mod_a" / ("0001." + gA + ".txt")) == "A-a" &&
                  slurp(p.emf_config / "mod_b" / ("0001." + gA + ".txt")) == "A-b",
              "crash recovery left World A stashed");
        check(slurp(p.record).find("0001=" + gB + "\n") != std::string::npos, "crash recovery committed GUID B");
    }

    // Also test: crash mid-move A->B, and on the NEXT load the player restored World A instead -> finishes A->B then moves B->A!
    {
        TempDir td("crash_then_revert");
        const auto p = td.paths();
        write_text(p.emf_config / "mod_a" / "0001.txt", "A-a");
        write_text(p.emf_config / "mod_b" / "0001.txt", "A-b");
        world_slots::Manager mgr(p);
        check(mgr.on_load(0x0001, true, kGuidA, false).changed, "record A");
        world_slots::MoveJournal j;
        j.slot = 0x0001;
        j.stash_tag = gA;
        j.to_id = gB;
        j.stash = {
            {p.emf_config / "mod_a" / "0001.txt", p.emf_config / "mod_a" / ("0001." + gA + ".txt")},
            {p.emf_config / "mod_b" / "0001.txt", p.emf_config / "mod_b" / ("0001." + gA + ".txt")},
        };
        std::string jtext;
        check(world_slots::serialize_journal(j, jtext) && world_slots::default_write_atomic(p.move_journal, jtext), "write j");
        check(world_slots::default_rename_no_replace(j.stash[0].from, j.stash[0].to), "partial stash 0");

        auto res = mgr.on_load(0x0001, true, kGuidA, false);
        check(res.recovered_journal && !res.failed && res.restored == 2, "recovery then restores World A cleanly");
        check(slurp(p.emf_config / "mod_a" / "0001.txt") == "A-a" && slurp(p.emf_config / "mod_b" / "0001.txt") == "A-b",
              "World A files intact after crash + revert");
    }

    // Corrupt journal -> refuses safely, leaves files untouched.
    {
        TempDir td("corrupt_journal");
        const auto p = td.paths();
        write_text(p.emf_config / "mod_a" / "0001.txt", "A-a");
        write_text(p.move_journal, "kiln-emf-move 1\nslot 0001\ntruncated");
        world_slots::Manager mgr(p);
        auto res = mgr.on_load(0x0001, true, kGuidB, false);
        check(res.failed && !res.changed && slurp(p.emf_config / "mod_a" / "0001.txt") == "A-a",
              "corrupt move journal refuses and leaves files untouched");
    }

    // Journal with duplicate stash_from path -> rejected safely.
    {
        TempDir td("dup_journal");
        const auto p = td.paths();
        const fs::path src = p.emf_config / "mod_a" / "0001.txt";
        write_text(src, "A-a");
        write_text(p.move_journal,
                   "kiln-emf-move 1\nslot 0001\ntag " + gA + "\nto " + gB + "\n" +
                       "stash_from " + world_slots::path_to_u8(src) + "\n" +
                       "stash_to " + world_slots::path_to_u8(p.emf_config / "mod_a" / ("0001." + gA + ".txt")) + "\n" +
                       "stash_from " + world_slots::path_to_u8(src) + "\n" +
                       "stash_to " + world_slots::path_to_u8(p.emf_config / "mod_a" / ("0001." + gB + ".txt")) + "\n" +
                       "end\n");
        world_slots::Manager mgr(p);
        auto res = mgr.on_load(0x0001, true, kGuidB, false);
        check(res.failed && !res.changed && slurp(src) == "A-a", "duplicate journal paths refused safely");
    }

    // A finished move whose journal could not be removed: World B has played on since. Only the journal goes.
    {
        TempDir td("finished_journal");
        const auto p = td.paths();
        const fs::path file = p.emf_config / "mod_a" / "0001.txt", file_b = p.emf_config / "mod_b" / "0001.txt";
        write_text(file, "A-a");
        write_text(file_b, "A-b");
        world_slots::Hooks h;
        h.remove_file = [](const fs::path&) { return false; };
        world_slots::Manager stuck(p, h), mgr(p);
        check(stuck.on_load(0x0001, true, kGuidA, false).changed && stuck.on_load(0x0001, true, kGuidB, false).stashed == 2 &&
                  fs::exists(p.move_journal),
              "a journal that cannot be removed does not undo the move");
        write_text(file, "B-a");
        const auto res = mgr.on_load(0x0001, true, kGuidB, false);
        check(!res.failed && !fs::exists(p.move_journal) && slurp(file) == "B-a" && !fs::exists(file_b) &&
                  slurp(p.emf_config / "mod_a" / ("0001." + gA + ".txt")) == "A-a",
              "the next load removes it and touches nothing else");
    }
}

// ---------------------------------------------------------------------------------- api_game.cpp + threads -------
struct FakeSetting {
    std::string name;
    double value = 1.0, initial = 1.0;
};
FakeSetting g_loot{"resourceDropStackAmountFactor", 1.0, 1.0};
uint64_t g_ws_rev = 1;
KilnResult KILN_CALL ws_status(KilnSettingsStatus* out) { out->ready = 1; out->count = 1; out->revision = g_ws_rev; return KILN_OK; }
uint32_t KILN_CALL ws_count() { return 1; }
KilnResult KILN_CALL ws_info(uint32_t i, KilnSettingInfo* out) {
    if (i != 0) return KILN_ERR_NOT_FOUND;
    const uint32_t sz = out->size;
    *out = {};
    out->size = sz;
    out->index = 0;
    out->name = KilnStr{g_loot.name.data(), g_loot.name.size()};
    out->group = KilnStr{"Rates", 5};
    out->kind = KILN_SETTING_FLOAT;
    out->min = 0.25;
    out->max = 2.0;
    out->value.kind = KILN_SETTING_FLOAT;
    out->value.number = g_loot.value;
    out->initial.kind = KILN_SETTING_FLOAT;
    out->initial.number = g_loot.initial;
    return KILN_OK;
}
KilnResult KILN_CALL ws_set(KilnOwner, uint32_t i, const KilnSettingValue* v, uint32_t, KilnSettingValue*) {
    if (i != 0) return KILN_ERR_NOT_FOUND;
    g_loot.value = v->number;
    ++g_ws_rev;
    return KILN_OK;
}
KilnResult KILN_CALL ws_reset(KilnOwner, uint32_t, uint32_t) {
    g_loot.value = g_loot.initial;
    ++g_ws_rev;
    return KILN_OK;
}
KilnResult KILN_CALL ws_last_error(char* b, size_t c, size_t* l) {
    if (c) b[0] = 0;
    if (l) *l = 0;
    return KILN_OK;
}

std::vector<KilnSaveEvent> g_evs;
uint64_t g_ev_seq = 0;
KilnResult KILN_CALL sv_next(uint64_t after, KilnSaveEvent* out) {
    for (const auto& e : g_evs)
        if (e.seq > after) {
            *out = e;
            return KILN_OK;
        }
    return KILN_ERR_NOT_FOUND;
}
KilnResult KILN_CALL sv_status(KilnSavesStatus* out) {
    out->features = KILN_SAVES_CAN_LOAD | KILN_SAVES_CAN_WRITE;
    out->last_seq = g_ev_seq;
    return KILN_OK;
}
// `revision` 0: the game has just made this world (its flags never say so: NEW_WORLD is not set together with a GUID).
void push_loaded(uint16_t slot, bool has_guid, const uint8_t guid[16], uint32_t revision) {
    KilnSaveEvent e{};
    e.size = sizeof e;
    e.seq = ++g_ev_seq;
    e.kind = KILN_SAVE_EVENT_LOADED;
    e.slot = slot;
    if (has_guid) {
        e.flags |= KILN_SAVE_EVENT_HAS_GUID;
        std::memcpy(e.world_guid, guid, 16);
    }
    e.revision = revision;
    e.world_unix = revision ? 1000 + revision : 0;
    g_evs.push_back(e);
}
bool g_has_server_world = true;
uintptr_t KILN_CALL fake_world(uint32_t kind) { return (kind == KILN_WORLD_SERVER && g_has_server_world) ? uintptr_t{0x1000} : 0; }
bool KILN_CALL fake_on_tick() { return true; }
bool logged(const char* part) {
    std::lock_guard lk(g_log_mu);
    for (const auto& l : g_log_lines)
        if (l.find(part) != std::string::npos) return true;
    return false;
}

void test_api_game_waiting_writes_and_sessions() {
    TempDir td("integration");
    P.emf = td.root / "game" / "emf";
    P.config = td.root / "config";
    fs::create_directories(P.emf / "config" / "petmod");
    fs::create_directories(P.config / "emf" / "world_settings");

    // The real io::Worker thread.
    io::Worker::Hooks wh;
    wh.write = [](const fs::path& p, const std::string& t) { return write_file_atomic(p, t); };
    g_worker = std::make_unique<io::Worker>(std::move(wh));
    check(g_worker->start(), "io worker thread started");
    g_io_flush = [](uint64_t ms) { return g_worker && g_worker->flush(ms); };

    // Start real Lua SaveWriter thread with controllable delay and failure flag.
    emf::lua::SaveWriter sw;
    std::atomic<int> sw_delay_ms{0};
    std::atomic<bool> sw_fail{false};
    emf::lua::SaveHooks sh;
    sh.write = [&](const std::wstring& file, const std::string& text) {
        if (const int d = sw_delay_ms.load()) std::this_thread::sleep_for(std::chrono::milliseconds(d));
        if (sw_fail.load()) return false;
        const std::string u8(file.begin(), file.end());
        return world_slots::default_write_atomic(fs::path(u8), text);
    };
    sh.retry_ms = sh.flush_retry_ms = 10;
    sh.retry_max_ms = 20;
    check(sw.start(sh), "SaveWriter thread started");

    emf::lua::SavesApi saves_api{
        sizeof(emf::lua::SavesApi), 1, &sw,
        [](void*) -> int32_t { return 1; },
        [](void* s, uint32_t ms) -> uint32_t { return static_cast<uint32_t>(static_cast<emf::lua::SaveWriter*>(s)->flush(ms, true)); },
        [](void* s, uint32_t ms) -> uint32_t { return static_cast<uint32_t>(static_cast<emf::lua::SaveWriter*>(s)->stop(ms)); },
    };
    lua_saves.store(&saves_api, std::memory_order_release);

    KilnApi kapi{};
    kapi.size = sizeof kapi;
    kapi.world = &fake_world;
    kapi.on_tick_thread = &fake_on_tick;
    g_api = &kapi;

    KilnSettingsApi kset{};
    kset.header = {sizeof kset, KILN_SETTINGS_VERSION};
    kset.status = &ws_status;
    kset.count = &ws_count;
    kset.info = &ws_info;
    kset.set = &ws_set;
    kset.reset = &ws_reset;
    kset.last_error = &ws_last_error;
    S.settings = &kset;

    KilnSavesApi ksav{};
    ksav.header = {sizeof ksav, KILN_SAVES_VERSION};
    ksav.status = &sv_status;
    ksav.next_event = &sv_next;
    S.saves = &ksav;

    EmfApi table{};
    table.size = sizeof table;
    table.version = EMF_API_VERSION;
    fill_game(&table);

    auto step = [&] {
        SlowParts parts;
        game_server_pre(&parts);
    };

    // 1. Joined client (no server world) does nothing even if poll_saves runs.
    g_has_server_world = false;
    g_session = 1;
    saves_world_started(1);
    push_loaded(0x0001, true, kGuidA, 7);
    step();
    check(!fs::exists(P.emf / "config" / "emf" / "worlds.txt"), "joined client does not write worlds.txt");

    // 2. Hosted World A in slot 0001: saves Lua data slowly and persists world_settings loot=2.0.
    g_has_server_world = true;
    g_session = 2;
    saves_world_started(2);
    push_loaded(0x0001, true, kGuidA, 7);
    step();
    check(g_worker->flush(5000), "drain initial load");
    const fs::path rec_mods = P.emf / "config" / "emf" / "worlds.txt", rec_ws = P.config / "emf" / "world_settings" / "worlds.txt";
    check(fs::exists(rec_mods) && fs::exists(rec_ws), "a hosted world is recorded beside the mods' data and beside the kept settings");

    // Queue delayed Lua SaveWriter write for World A (0001.txt and 0001.players.txt).
    sw_delay_ms = 30;
    const fs::path mod_w = P.emf / "config" / "petmod" / "0001.txt";
    const fs::path mod_p = P.emf / "config" / "petmod" / "0001.players.txt";
    const std::string mw_s = mod_w.string(), mp_s = mod_p.string();
    check(sw.put("petmod", std::wstring(mw_s.begin(), mw_s.end()), "worldA-pet=99"), "queue delayed Lua world write");
    check(sw.put("petmod", std::wstring(mp_s.begin(), mp_s.end()), "worldA-player=77"), "queue delayed Lua player write");

    // Persist loot = 2.0 on World A, and ALSO queue a second non-applied change that must not leak on stop.
    g_io_delay_ms = 300;  // longer than both Lua writes together: only the flush of this queue can wait for it
    check(table.world_setting_set("loot", 2.0, EMF_WS_PERSIST), "queue loot=2.0 persist");
    step();  // applies loot=2.0 and queues delayed write to world_settings/0001.txt
    check(g_loot.value == 2.0, "World A loot set to 2.0");

    // Leave World A: its stop waits for nothing here. World B's load does, before it moves anything.
    check(table.world_setting_set("loot", 1.75, 0), "queue a change that no step applies any more");
    const auto stop_at = std::chrono::steady_clock::now();
    saves_world_stopping();
    check(std::chrono::steady_clock::now() - stop_at < std::chrono::milliseconds(60), "the world's stop does not wait for kiln-emf's disk queue");
    check(!table.world_setting_set("loot", 1.5, EMF_WS_PERSIST), "nothing is kept between two worlds");

    // 3. Brand-new World B in slot 0001 in the SAME process!
    g_loot.value = 1.0;
    ++g_ws_rev;
    g_session = 3;
    saves_world_started(3);
    push_loaded(0x0001, true, kGuidB, 0);
    step();  // flushes delayed SaveWriter writes to disk FIRST, then renames World A's files aside!
    check(g_worker->flush(5000), "drain World B settings read");
    step();  // apply any queued settings (must be none!)

    const std::string gA = world_slots::format_guid(kGuidA);
    const std::string gB = world_slots::format_guid(kGuidB);
    check(sw.closed(), "SaveWriter closed during switch so late World A writes are refused");
    bool late_failed = false;
    check(!sw.put("petmod", std::wstring(mw_s.begin(), mw_s.end()), "late-worldA", &late_failed) && late_failed,
          "late write from World A after switch is refused");
    check(!fs::exists(mod_w) && !fs::exists(mod_p), "World B sees empty mod files");
    check(slurp(P.emf / "config" / "petmod" / ("0001." + gA + ".txt")) == "worldA-pet=99",
          "delayed SaveWriter world data reached disk BEFORE rename");
    check(slurp(P.emf / "config" / "petmod" / ("0001." + gA + ".players.txt")) == "worldA-player=77",
          "delayed SaveWriter player data reached disk BEFORE rename");
    check(!fs::exists(P.config / "emf" / "world_settings" / "0001.txt"), "World B sees no persisted world_settings");
    check(slurp(P.config / "emf" / "world_settings" / ("0001." + gA + ".txt")).find("resourceDropStackAmountFactor=2") != std::string::npos,
          "delayed World A world_settings reached disk BEFORE rename");
    check(g_loot.value == 1.0, "World B did not inherit World A's persisted loot=2.0");

    g_io_delay_ms = 0;
    check(slurp(rec_mods).find("0001=" + gB + "\n") != std::string::npos && slurp(rec_ws) == slurp(rec_mods), "both records name World B");

    // World B saves its own data.
    sw.server_step();
    sw_delay_ms = 0;
    check(sw.put("petmod", std::wstring(mw_s.begin(), mw_s.end()), "worldB-pet=5"), "World B saves mod data");
    check(sw.flush(5000, false) == 0, "World B mod data flushed");

    // 4. Switch to DIFFERENT slot 0002 (new world) in same process -> slot 0001 untouched, no leakage!
    saves_world_stopping();
    g_loot.value = 1.0;
    ++g_ws_rev;
    g_session = 4;
    saves_world_started(4);
    push_loaded(0x0002, true, kGuidC, 0);
    step();
    check(g_worker->flush(5000), "drain slot 0002 load");
    step();
    check(slurp(mod_w) == "worldB-pet=5", "loading slot 0002 left slot 0001 untouched");
    check(g_loot.value == 1.0, "slot 0002 did not inherit slot 0001 world settings");

    // 5. Return to World A in slot 0001 -> World B stashed, World A mod data & world_settings restored and re-applied!
    saves_world_stopping();
    g_loot.value = 1.0;
    ++g_ws_rev;
    g_session = 5;
    saves_world_started(5);
    push_loaded(0x0001, true, kGuidA, 7);
    step();
    check(g_worker->flush(5000), "drain World A settings read");
    step();  // applies restored loot=2.0
    check(slurp(mod_w) == "worldA-pet=99" && slurp(mod_p) == "worldA-player=77", "World A mod & player data restored");
    check(slurp(P.emf / "config" / "petmod" / ("0001." + gB + ".txt")) == "worldB-pet=5", "World B stashed under GUID B");
    check(g_loot.value == 2.0, "World A persisted world_settings restored and applied");

    // 6. World A's settings are still being written when it stops and ANOTHER slot loads: they reach World A's own file.
    g_io_delay_ms = 60;
    check(table.world_setting_set("loot", 1.5, EMF_WS_PERSIST), "keep loot=1.5 in World A");
    step();
    saves_world_stopping();
    g_loot.value = 1.0;
    ++g_ws_rev;
    g_session = 6;
    saves_world_started(6);
    push_loaded(0x0002, true, kGuidC, 2);
    step();
    g_io_delay_ms = 0;
    check(g_worker->flush(5000), "drain World A's late write");
    step();
    const fs::path ws1 = P.config / "emf" / "world_settings" / "0001.txt", ws2 = P.config / "emf" / "world_settings" / "0002.txt";
    check(slurp(ws1).find("resourceDropStackAmountFactor=1.5") != std::string::npos && !fs::exists(ws2) && g_loot.value == 1.0,
          "a late write of World A's settings goes to World A's slot only");
    saves_world_stopping();
    g_session = 7;
    saves_world_started(7);
    push_loaded(0x0001, true, kGuidA, 8);
    step();
    check(g_worker->flush(5000), "drain World A");
    step();
    check(g_loot.value == 1.5, "World A has its kept value again");
    // The disk is so slow that World A's settings are read only after World A has stopped and another world runs.
    saves_world_stopping();
    g_worker->post("a slow disk", [] { std::this_thread::sleep_for(std::chrono::milliseconds(80)); });
    saves_world_started(7);
    push_loaded(0x0001, true, kGuidA, 8);
    step();
    saves_world_stopping();
    g_loot.value = 1.0;
    ++g_ws_rev;
    saves_world_started(7);
    push_loaded(0x0002, true, kGuidC, 3);
    step();
    check(g_worker->flush(5000), "drain the late read");
    step();
    check(g_loot.value == 1.0, "a late read of World A's settings does not reach the next world");

    // 7. Another profile has kept settings of its own for slot 0001, while the mods' data in the game's folder is shared.
    saves_world_stopping();
    const fs::path first_profile = P.config;
    P.config = td.root / "config2";
    write_text(P.config / "emf" / "world_settings" / "0001.txt", "resourceDropStackAmountFactor=1.25\n");
    g_loot.value = 1.0;
    ++g_ws_rev;
    g_session = 8;
    saves_world_started(8);
    push_loaded(0x0001, true, kGuidB, 4);
    step();
    check(g_worker->flush(5000), "drain the second profile's settings");
    step();
    check(slurp(mod_w) == "worldB-pet=5" && g_loot.value == 1.25, "World B has its mods' data and the second profile's settings");
    check(slurp(ws1).find("resourceDropStackAmountFactor=1.5") != std::string::npos, "the first profile's settings are untouched");
    saves_world_stopping();
    P.config = first_profile;
    g_loot.value = 1.0;
    ++g_ws_rev;
    g_session = 9;
    saves_world_started(9);
    push_loaded(0x0001, true, kGuidB, 5);
    step();
    check(g_worker->flush(5000), "drain the first profile's settings");
    step();
    check(slurp(mod_w) == "worldB-pet=5" && g_loot.value == 1.0 && !fs::exists(ws1) &&
              slurp(ws1.parent_path() / ("0001." + gA + ".txt")).find("resourceDropStackAmountFactor=1.5") != std::string::npos,
          "back in the first profile, World B does not get the settings World A kept there");
    saves_world_stopping();
    g_session = 10;
    saves_world_started(10);
    push_loaded(0x0001, true, kGuidA, 9);
    step();
    check(g_worker->flush(5000), "drain World A");
    step();
    check(slurp(mod_w) == "worldA-pet=99" && g_loot.value == 1.5, "World A has both again");

    // 8. Stuck/failing SaveWriter -> refuses to rename, leaves World A files untouched, logs warning.
    sw.server_step();
    sw_fail = true;
    check(sw.put("petmod", std::wstring(mw_s.begin(), mw_s.end()), "unsaved-stuck"), "queue failing write");
    {
        std::lock_guard lk(g_log_mu);
        g_log_lines.clear();
    }
    g_session = 11;
    saves_world_started(11);
    push_loaded(0x0001, true, kGuidB, 6);
    step();
    check(logged("W: EMF world data for slot 0x0001: waiting writes did not finish"), "failing SaveWriter logs warning and refuses switch");
    check(slurp(mod_w) == "worldA-pet=99", "failing SaveWriter leaves World A files untouched");
    sw_fail = false;
    sw.server_step();
    check(sw.stop(5000) == 0, "stop SaveWriter cleanly");

    // 9. Another server already looks after this game folder: its world's files stay where they are, said once per load.
    P.emf = td.root / "shared" / "emf";
    const fs::path shared = P.emf / "config" / "petmod" / "0001.txt";
    write_text(shared, "the other server's");
    {
        ini_io::Lock other(P.emf / "config" / "emf" / "worlds.txt");
        check(static_cast<bool>(other), "the other server holds the folder");
        g_session = 12;
        saves_world_started(12);
        push_loaded(0x0001, true, kGuidD, 0);
        step();
        check(slurp(shared) == "the other server's" && !fs::exists(P.emf / "config" / "emf" / "worlds.txt") && logged("in use by another server"),
              "two servers on one game folder: the second one moves nothing");
    }
    g_session = 13;
    saves_world_started(13);
    push_loaded(0x0001, true, kGuidC, 0);
    step();
    check(!fs::exists(shared) && slurp(shared.parent_path() / "0001.unknown.txt") == "the other server's", "it does once the other one has ended");
    check(!ini_io::Lock(P.emf / "config" / "emf" / "worlds.txt", std::chrono::milliseconds(0)), "the folder is held from then on");

    lua_saves.store(nullptr, std::memory_order_release);
    g_io_flush = nullptr;
    g_worker->stop(5000);
    g_worker.reset();
    S.settings = nullptr;
    S.saves = nullptr;
    g_api = nullptr;
    P = {};
}

}  // namespace

int main() {
    test_basic_lifecycle_and_unknown_files();
    test_brand_new_world();
    test_both_storages_and_different_slots();
    test_unknown_guid_and_errors();
    test_crash_recovery_all_points();
    test_api_game_waiting_writes_and_sessions();
    std::printf("world_slots_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures != 0;
}
