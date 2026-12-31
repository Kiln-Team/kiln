// SPDX-License-Identifier: MIT
// What Kiln does around the game's texture loader (texture_pool_hook.cpp), against a made-up constructor: whose call is
// touched, that the caller's settings come back, what a refused pool leaves, and that nothing happens without mods; and how the
// making of room (texture_turns.h, its own test) is put around the game's routines. The hook goes through the real kiln_hook.hpp and a
// made-up kiln.hooks. No game. Every case is a start of its own: a process of its own.
#include <sys/wait.h>
#include <unistd.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "../core.h"
#include "../texture_pool_hook.h"
#include "kiln_hook.hpp"

namespace tp = kvx::texpool;

namespace {

constexpr uint64_t MiB = tp::kMiB;
int g_failed = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    g_failed += !ok;
}

std::vector<std::pair<int, std::string>> g_said;
bool said(int level, const char* part) {
    for (const auto& [l, t] : g_said)
        if (l == level && t.find(part) != std::string::npos) return true;
    return false;
}

// ---- the game ----
struct Device {
    uint8_t pad[0x408] = {};
};
struct Config {  // as the effects' caller fills it on its stack
    Device* device;
    uint8_t before[0x18];
    uint64_t pool;
    uint32_t skip, slots;
    uint8_t after[8];
};
static_assert(offsetof(Config, pool) == 0x20 && offsetof(Config, skip) == 0x28 && offsetof(Config, slots) == 0x2c);

Device g_device;
uint64_t g_free = 0;             // the largest pool the device gives
std::vector<Config> g_calls;     // the settings of each call of the constructor
alignas(8) uint8_t g_loader[0x700] = {};
void* create(void* allocator, void* config) {
    check(allocator == &g_free, "the constructor gets the game's allocator");
    g_calls.push_back(*static_cast<Config*>(config));
    return g_calls.back().pool <= g_free ? &g_loader : nullptr;
}

// Two effects of mods and what the game keeps about them: the first is idle, the second waits for its picture. As
// docs/re/effect-pictures.md has it; k_constant says where.
alignas(8) uint8_t g_sys[0x2200] = {}, g_records[4 * 64] = {}, g_table[2 * 0xc0] = {}, g_bits[8] = {};
template <class T>
void put(uint8_t* at, size_t offset, T v) { std::memcpy(at + offset, &v, sizeof v); }
int g_made_pictures = 0;
bool g_room = false;
bool try_create(void*, uint32_t index) {  // the pool is full until somebody makes room
    ++g_made_pictures;
    if (!g_room) g_records[index * 64 + 0x38] = 0x27;
    return true;
}
std::vector<uint32_t> g_thrown;
void evict(void* sys, uint32_t index) {
    check(sys == g_sys, "the game's system goes along");
    g_thrown.push_back(index);
    put<uint64_t>(g_table + index * 0xc0, 0x98, 0);
    put<uint32_t>(g_sys, 0x2128, 0), put<uint32_t>(g_sys, 0x2130, 0);
    g_room = true;
    put<uint32_t>(g_loader, 0x48, 1100);  // more than in any case before
}
uint64_t g_ms = 1000;

// ---- kiln.hooks and Kiln's table ----
constexpr uintptr_t kEffects = 0x1234, kOther = 0x5678;
uintptr_t g_caller = 0;
void *g_handler = nullptr, *g_try_handler = nullptr;
int g_installs = 0, g_reads = 0, g_writes = 0, g_subscribed = 0;
uintptr_t g_unreadable = 0;
bool g_refuse_hook = false, g_no_feature = false, g_no_memory = false, g_no_log = false, g_no_turns = false, g_refuse_try = false;
KilnLogLineFn g_log = nullptr;

std::string str(KilnStr s) { return {s.ptr, s.len}; }
KilnResult KILN_CALL h_read(uintptr_t a, void* out, size_t n) {
    ++g_reads;
    if (a == g_unreadable) return KILN_ERR_NOT_FOUND;
    std::memcpy(out, reinterpret_cast<const void*>(a), n);
    return KILN_OK;
}
KilnResult KILN_CALL h_write(uintptr_t, const void*, size_t) { return ++g_writes, KILN_ERR_UNAVAILABLE; }
KilnResult KILN_CALL h_raw_detour(KilnOwner, uintptr_t target, const KilnHookOrder*, void* fn, void** original, KilnHandle* out) {
    if (g_refuse_hook) return KILN_ERR_UNAVAILABLE;
    if (target == reinterpret_cast<uintptr_t>(&try_create)) {
        if (g_refuse_try) return KILN_ERR_UNAVAILABLE;
        return g_try_handler = fn, *original = reinterpret_cast<void*>(target), *out = 8, KILN_OK;
    }
    check(target == reinterpret_cast<uintptr_t>(&create), "the loader's constructor is hooked");
    ++g_installs, g_handler = fn, *original = reinterpret_cast<void*>(target), *out = 7;
    return KILN_OK;
}
uintptr_t KILN_CALL h_caller(KilnHandle h) { return h == 7 ? g_caller : 0; }
KilnHooksApi g_hooks_table{};
const void* KILN_CALL k_service(KilnStr name, uint32_t) { return str(name) == KILN_HOOKS_SERVICE ? &g_hooks_table : nullptr; }
bool KILN_CALL k_feature(KilnStr name) {
    if (str(name) == "vfx.texture_turns") return !g_no_turns;
    return str(name) == "vfx.texture_pool" ? !g_no_feature : str(name) == "vfx.texture_memory" && !g_no_memory;
}
KilnResult KILN_CALL k_symbol(KilnStr name, uintptr_t* out) {
    if (str(name) == "vfx/TextureLoaderCreate") return *out = reinterpret_cast<uintptr_t>(&create), KILN_OK;
    if (str(name) == "vfx/TextureLoaderEffectsReturn") return *out = kEffects, KILN_OK;
    if (str(name) == "vfx/TextureTryCreate") return *out = reinterpret_cast<uintptr_t>(&try_create), KILN_OK;
    if (str(name) == "vfx/EffectEvict") return *out = reinterpret_cast<uintptr_t>(&evict), KILN_OK;
    return KILN_ERR_NOT_FOUND;
}
KilnResult KILN_CALL k_constant(KilnStr name, int64_t* out) {
    static const std::map<std::string, int64_t> values = {{"vfx/texture_config.pool", 0x20}, {"vfx/texture_config.skip", 0x28},
        {"vfx/texture_config.slots", 0x2c}, {"vfx/device.properties", 0x280}, {"vfx/device_properties.memory", 0x180},
        {"vfx/sys.texture_loader", 0x178}, {"vfx/sys.vfx_table", 0x1c38}, {"caps/vfx.table_stride", 0xc0}, {"vfx/sys.idle_oldest", 0x2128},
        {"vfx/sys.idle_count", 0x2130}, {"caps/vfx.pending", 0x20f8}, {"vfx/vfx_slot.next", 4}, {"vfx/vfx_slot.refs", 0xc},
        {"vfx/vfx_slot.state", 0xe}, {"vfx/vfx_slot.pictures", 0x98}, {"vfx/texture_loader.records", 0x5c8}, {"vfx/texture_loader.page", 0x20},
        {"vfx/texture_loader.pool", 0x30}, {"vfx/texture_loader.free_slots", 0x5a0}, {"vfx/texture_record.error", 0x38},
        {"vfx/texture_record.generation", 0x36}, {"vfx/gpu_pool.ring_head", 0x528}, {"vfx/gpu_pool.ring_tail", 0x530}};
    const auto it = values.find(str(name));
    return it == values.end() ? KILN_ERR_NOT_FOUND : (*out = it->second, KILN_OK);
}
KilnResult KILN_CALL k_subscribe_log(KilnOwner, KilnLogLineFn fn, void*, KilnHandle* out) {
    if (g_no_log) return KILN_ERR_UNAVAILABLE;
    return ++g_subscribed, g_log = fn, *out = 9, KILN_OK;
}
KilnApi g_api{};

void start(uint64_t memory = 8192 * MiB) {
    g_hooks_table.header = {sizeof(KilnHooksApi), KILN_HOOKS_VERSION};
    g_hooks_table.read = &h_read, g_hooks_table.write = &h_write, g_hooks_table.raw_detour = &h_raw_detour, g_hooks_table.caller = &h_caller;
    g_api.size = sizeof g_api;
    g_api.service = &k_service, g_api.feature = &k_feature, g_api.symbol = &k_symbol, g_api.constant = &k_constant;
    g_api.subscribe_log = &k_subscribe_log;
    std::memcpy(g_device.pad + 0x280 + 0x180, &memory, sizeof memory);
    g_free = memory;
    tp::start(&g_api, 1);
}

// The game makes a loader from `from`: through Kiln's handler where the constructor is hooked. The settings must be the caller's own after.
void* game_makes(uintptr_t from, uint64_t pool = 256 * MiB, uint32_t skip = 0) {
    Config config;
    std::memset(&config, 0xa5, sizeof config);
    config.device = &g_device, config.pool = pool, config.skip = skip, config.slots = 512;
    const Config was = config;
    g_caller = from;
    void* loader = g_handler ? reinterpret_cast<void* (*)(void*, void*)>(g_handler)(&g_free, &config) : create(&g_free, &config);
    check(!std::memcmp(&config, &was, sizeof config), "the caller's settings are its own again");
    return loader;
}
bool own_call(const Config& c, uint64_t pool = 256 * MiB) { return c.pool == pool && c.slots == 512 && c.device == &g_device; }

// 1024x1024 BC7 textures of 1.375 MiB each: `n` of them
std::vector<tp::Texture> textures(int n) {
    std::vector<tp::Texture> out;
    for (int i = 0; i < n; ++i) out.push_back({"More Spells", "t" + std::to_string(i), 1024, 1024, 11, 5, 16});
    return out;
}
// an effect for each of them
std::vector<tp::Effect> effects(int n) {
    std::vector<tp::Effect> out;
    for (int i = 0; i < n; ++i) out.push_back({"More Spells", {static_cast<uint8_t>(i), static_cast<uint8_t>(i >> 8), 1}, {"t" + std::to_string(i)}});
    return out;
}
const uint8_t* guid(int i) {
    static uint8_t g[16];
    std::memset(g, 0, sizeof g);
    g[0] = static_cast<uint8_t>(i), g[1] = static_cast<uint8_t>(i >> 8), g[2] = 1;
    return g;
}
// A frame of the game's: the effects' update, then its loader tries the waiting picture. true: that is done.
bool frame(bool waits = true) {
    g_ms += 16;
    if (tp::makes_room())
        tp::make_room(reinterpret_cast<uintptr_t>(g_sys), 2, [](const uint8_t g[16]) { return g[1] || g[0] > 1 ? int64_t{-1} : int64_t{g[0]}; });
    return waits && reinterpret_cast<bool (*)(void*, uint32_t)>(g_try_handler)(g_loader, 1);
}
void a_world() {
    put<uint64_t>(g_loader, 0x20, 4096), put<uint64_t>(g_loader, 0x5a0, 100), put<uint32_t>(g_loader, 0x48, 3);
    put(g_loader, 0x5c8, reinterpret_cast<uintptr_t>(g_records));
    put(g_sys, 0x178, reinterpret_cast<uintptr_t>(g_loader)), put(g_sys, 0x1c38, reinterpret_cast<uintptr_t>(g_table));
    put(g_sys, 0x20f8, reinterpret_cast<uintptr_t>(g_bits));
    put<uint32_t>(g_sys, 0x2128, 1), put<uint32_t>(g_sys, 0x2130, 1);           // effect 0 is idle
    put<uint64_t>(g_table, 0x98, 1), put<uint64_t>(g_table + 0xc0, 0x98, 1);  // both have pictures
    put<uint16_t>(g_table + 0xc0, 0xc, 1);                                   // effect 1 plays
    g_bits[0] = 2;
}
void game_logs(const char* line) { g_log(KILN_LOG_ERROR, KilnStr{line, std::strlen(line)}, nullptr); }

// ---- the cases ----
void without_mods() {
    start();
    check(tp::hold_textures(), "no mod textures: preloads hold");
    tp::set_mods({});
    check(game_makes(kEffects) == &g_loader && g_calls.size() == 1 && own_call(g_calls[0]), "the game's own call, once");
    check(!g_installs && !g_subscribed && !g_reads && g_said.empty() && tp::hold_textures(), "nothing hooked, watched, read or said");
}
void with_mods() {
    start();
    tp::set_mods(textures(40));  // 55 MiB + 5 for the driver + 16
    check(g_installs == 1 && g_subscribed == 1, "hooked and watched once");
    check(game_makes(kOther, 128 * MiB) == &g_loader && g_calls.size() == 1 && own_call(g_calls[0], 128 * MiB), "the other loader is made as it was");
    check(game_makes(kEffects) == &g_loader && g_calls.size() == 2 && own_call(g_calls[1], (256 + 76) * MiB), "the effects' loader gets the larger pool, nothing else changes");
    check(said(KILN_LOG_INFO, "and 55 MiB of mods (More Spells 55) in a pool of 332 MiB"), "the boot line");
    check(tp::holds(guid(3)) && tp::holds(guid(999)), "every one of them, whoever brings it");
    check(tp::hold_textures() && !g_writes, "preloads hold; nothing goes through the raw tier");
}
void refused() {
    start();
    tp::set_mods(textures(40));
    g_free = 300 * MiB;
    check(game_makes(kEffects) == &g_loader && g_calls.size() == 2 && own_call(g_calls[0], 332 * MiB) && own_call(g_calls[1]),
          "refused: once more, exactly as the game asked");
    check(said(KILN_LOG_WARN, "could not make a pool of 332 MiB: it has its own 256 MiB") && !tp::hold_textures() && !tp::holds(guid(0)), "said, and nothing is held");
}
void refused_twice() {
    start();
    tp::set_mods(textures(40));
    g_free = 100 * MiB;
    check(game_makes(kEffects) == nullptr && g_calls.size() == 2 && own_call(g_calls[1]), "the game's own pool refused too: null, as without Kiln, after one more try");
    check(said(KILN_LOG_ERROR, "nor its own of 256 MiB") && !tp::hold_textures() && !said(KILN_LOG_WARN, "without Kiln"), "said");
}
void no_room_on_the_card() {
    g_no_turns = true;
    start();
    uint64_t memory = 256 * MiB;  // a sixteenth: 16 MiB
    std::memcpy(g_device.pad + 0x400, &memory, sizeof memory);
    tp::set_mods(textures(40));
    game_makes(kEffects);
    check(g_calls.size() == 1 && own_call(g_calls[0], 272 * MiB) && said(KILN_LOG_WARN, "may not fit") && !tp::hold_textures(), "the bound holds, and is said");
}
void memory_unknown() {
    g_no_memory = g_no_turns = true;
    start(4096 * MiB);
    tp::set_mods(textures(400));
    game_makes(kEffects, 80 * MiB, 1);
    check(g_calls.size() == 1 && own_call(g_calls[0], 112 * MiB) && said(KILN_LOG_WARN, "graphics memory is not known"), "the small share");
}
void unreadable() {
    start();
    tp::set_mods(textures(40));
    Config config{};
    config.device = &g_device, config.pool = 256 * MiB, config.slots = 512;
    g_caller = kEffects, g_unreadable = reinterpret_cast<uintptr_t>(&config.pool);
    void* loader = reinterpret_cast<void* (*)(void*, void*)>(g_handler)(&g_free, &config);
    check(loader == &g_loader && g_calls.size() == 1 && own_call(g_calls[0]), "settings that do not read: the game's own call");
    check(said(KILN_LOG_WARN, "do not read as expected") && !tp::hold_textures(), "said, and nothing is held");
}
void strange_settings() {
    start();
    tp::set_mods(textures(40));
    game_makes(kEffects, 5);
    check(g_calls.size() == 1 && own_call(g_calls[0], 5) && said(KILN_LOG_WARN, "do not read as expected"), "a pool of 5 bytes is no pool: left alone");
}
void taken_back() {
    start();
    tp::set_mods(textures(40));
    tp::set_mods({});
    game_makes(kEffects);
    check(g_calls.size() == 1 && own_call(g_calls[0]) && g_said.empty() && tp::hold_textures(), "a build taken back: the game's own call, nothing said");
    game_logs("[graphics] Could not create texture 'one'");
    check(g_said.empty(), "nor a warning");
    tp::set_mods(textures(40));
    check(g_installs == 1 && g_subscribed == 1, "built again: still one hook");
    game_makes(kEffects);
    check(own_call(g_calls[1], 332 * MiB), "and the larger pool");
    game_logs("[graphics] Could not create texture 'one'");
    check(said(KILN_LOG_WARN, "no room in the game's pool for 'one'"), "and the warning, which the first line had not used up");
}
void hook_refused() {
    g_refuse_hook = true;
    start();
    tp::set_mods(textures(40));
    check(game_makes(kEffects) == &g_loader && own_call(g_calls[0]), "no hook: the game's own call");
    check(said(KILN_LOG_WARN, "can't enlarge the game's pool in this start") && !tp::hold_textures(), "said, and nothing is held");
}
void unknown_build() {
    g_no_feature = true;
    start();
    tp::set_mods(textures(40));
    check(!g_installs && said(KILN_LOG_WARN, "can't enlarge the game's pool in this start"), "a build without the signatures: not hooked, said");
    game_logs("[texture_loader] Failed to create texture id '0f3a', out of (free list) memory!");
    check(said(KILN_LOG_WARN, "all of the game's texture slots"), "a full table is still said");
}
void never_seen() {
    start();
    tp::set_mods(textures(40));
    check(!tp::hold_textures() && said(KILN_LOG_WARN, "made its pool without Kiln"), "a world runs and the loader never came by: said, nothing held");
    g_said.clear();
    check(!tp::hold_textures() && g_said.empty(), "once");
}
void a_texture_without_room() {
    start();
    tp::set_mods(textures(40));
    game_makes(kEffects);
    g_said.clear();
    game_logs("[graphics] another line");
    check(g_said.empty(), "another line of the game's");
    game_logs("[graphics] Could not create texture 'one'");
    game_logs("[graphics] Could not create texture 'two'");
    check(g_said.size() == 1 && said(KILN_LOG_WARN, "'one': effects that use it are invisible. Most used by More Spells 55 MiB"), "the first one is answered, once");
}
void takes_turns() {
    start();
    a_world();
    put<uint32_t>(g_loader, 0x48, 1000);  // the working room is free, but in pieces: nobody is thrown out before a picture finds none
    tp::set_mods(textures(400), effects(400));  // 550 MiB: more than the card's share
    game_makes(kEffects);
    check(tp::makes_room() && !g_writes, "effects take turns");
    // 512 slots, 147 of them for the game's and 64 for the turns: 301 stay
    check(tp::hold_textures() && tp::holds(guid(0)) && tp::holds(guid(300)) && !tp::holds(guid(301)) && !tp::holds(guid(999)), "preloads hold what the plan keeps, and nothing Kiln did not count");
    check(own_call(g_calls[0], (256 + 474) * MiB) && said(KILN_LOG_INFO, "in a pool of 730 MiB: 301 of the mods' 400 effects load at the start and stay") && !said(KILN_LOG_WARN, "effect textures"),
          "the pool is what they and the turns take; said, and no warning");
    check(!frame() && g_made_pictures == 1 && g_records[64 + 0x38] == 0, "a picture without room: tried once, its error gone, again next frame");
    game_logs("[graphics] Could not create texture 'one'");
    check(!said(KILN_LOG_WARN, "invisible. Most used"), "the game's line alone is no warning");
    check(frame() && g_thrown == std::vector<uint32_t>{0} && g_made_pictures == 2, "the idle effect makes room, and the picture is made");
    check(said(KILN_LOG_INFO, "1 effect(s) nobody had played for longest made room"), "said the first time");
    g_said.clear();
    for (int i = 0; i < 200; ++i) frame(false);
    check(!said(KILN_LOG_WARN, "effect textures"), "and no warning comes later");
}
void room_ahead() {
    start();
    a_world();  // three pages are free
    tp::set_mods(textures(400), effects(400));
    game_makes(kEffects);
    check(frame() && g_thrown == std::vector<uint32_t>{0} && g_made_pictures == 1, "the working room is made before a picture asks: made at its first try");
}
void nothing_left() {
    start();
    a_world();
    put<uint32_t>(g_sys, 0x2128, 0), put<uint32_t>(g_sys, 0x2130, 0), put<uint16_t>(g_table, 0xc, 1);  // both play
    tp::set_mods(textures(400), effects(400));
    game_makes(kEffects);
    g_said.clear();
    for (int i = 0; i < 60; ++i) frame();
    game_logs("[graphics] Could not create texture 'one'");
    check(g_said.empty() && g_made_pictures == 1, "nobody can make room: tried once, and nothing said for a second");
    for (int i = 0; i < 100; ++i) frame();
    check(g_said.size() == 1 && said(KILN_LOG_WARN, "no room in the game's pool for 'one': effects that use it are invisible. Most used by More Spells"), "then the one warning, with the name from the game's line");
    check(g_thrown.empty(), "and nobody was thrown out");
}
void slots_full() {
    start();
    a_world();
    put<uint32_t>(g_sys, 0x2128, 0), put<uint32_t>(g_sys, 0x2130, 0), put<uint16_t>(g_table, 0xc, 1);
    put<uint64_t>(g_loader, 0x5a0, 0), put<uint32_t>(g_loader, 0x48, 1000000);
    tp::set_mods(textures(400), effects(400));
    game_makes(kEffects);
    g_said.clear();
    game_logs("[texture_loader] Failed to create texture id '0f3a', out of (free list) memory!");
    frame(false);
    check(g_said.empty(), "one line about a full slot table: the game's own throwing out may heal it");
    for (int i = 0; i < 120; ++i) game_logs("[texture_loader] Failed to create texture id '0f3a', out of (free list) memory!"), frame(false);
    check(g_said.size() == 1 && said(KILN_LOG_WARN, "all 512 of the game's texture slots are in use"), "every frame for 1.5 s, and none free: said once");
}
void cannot_turn() {
    g_no_turns = true;
    start();
    tp::set_mods(textures(400), effects(400));
    check(said(KILN_LOG_WARN, "can't take turns") && !g_try_handler, "a build without what it takes: said, nothing hooked");
    game_makes(kEffects);
    check(!tp::makes_room() && !tp::hold_textures() && own_call(g_calls[0], 768 * MiB), "the pool grows as before, and nothing is held");
    game_logs("[graphics] Could not create texture 'one'");
    check(said(KILN_LOG_WARN, "no room in the game's pool for 'one'"), "and the first texture without room is said at once, as before");
}
void turns_refused() {
    g_refuse_try = true;
    start();
    tp::set_mods(textures(40), effects(40));
    game_makes(kEffects);
    check(said(KILN_LOG_WARN, "can't take turns") && !tp::makes_room() && own_call(g_calls[0], 332 * MiB) && tp::hold_textures(), "the second hook refused: the pool is as before");
}
void no_log() {
    g_no_log = true;
    start();
    tp::set_mods(textures(40));
    game_makes(kEffects);
    check(own_call(g_calls[0], 332 * MiB) && said(KILN_LOG_WARN, "log is not readable"), "without the game's log the pool still grows");
}
void when_it_plays() {
    start();
    auto e = effects(40);
    e[3].load = tp::Load::play;
    tp::set_mods(textures(40), e);
    check(!tp::holds(guid(4)), "before the pool is made nothing is held");
    game_makes(kEffects);
    check(own_call(g_calls[0], 332 * MiB) && tp::hold_textures() && !tp::holds(guid(3)) && tp::holds(guid(4)), "one that loads when it plays is not held");
    tp::set_mods({}, e);
    check(tp::hold_textures() && !tp::holds(guid(3)) && tp::holds(guid(4)), "nor without textures of mods");
}
void what_is_read() {
    start();
    a_world();
    auto e = effects(40);
    e.push_back({"More Spells", {40, 0, 1}, {"t0", "t1", "t1"}});
    e.push_back({"More Spells", {41, 0, 1}, {}});
    tp::set_mods(textures(40), e);
    uint32_t count = 9;
    uint64_t bytes = 9;
    KilnVfxPictureUse use{};
    check(!tp::pictures_of(guid(0), &count, &bytes) && tp::pictures_of(guid(41), &count, &bytes) && !count && !bytes, "before the pool is made: only that one has none");
    game_makes(kEffects);
    check(tp::pictures_of(guid(0), &count, &bytes) && count == 1 && bytes == 1408 * 1024, "a texture's bytes, without the driver's room");
    check(tp::pictures_of(guid(40), &count, &bytes) && count == 2 && bytes == 2816 * 1024, "one it names twice counts once");
    check(!tp::pictures_of(guid(999), &count, &bytes) && !tp::picture_use(&use), "not an effect of Kiln's; and no frame has read the pool yet");
    frame(false);
    check(tp::picture_use(&use) && !use.takes_turns && use.pool_bytes == 332 * MiB && use.free_bytes == 3 * 4096 && use.mod_bytes == 55 * MiB && !use.held_bytes &&
              use.slots == 512 && use.slots_used == 412, "the pool's numbers");
    tp::note_held(guid(0)), tp::note_held(guid(0)), tp::note_held(guid(40)), tp::note_held(guid(999));
    check(tp::picture_use(&use) && use.held_bytes == 2816 * 1024, "what is held: each texture once");
    put<uint8_t>(g_table, 0xe, 2);
    const uintptr_t sys = reinterpret_cast<uintptr_t>(g_sys);
    check(tp::load_state(sys, 0) == KILN_VFX_LOADED && tp::load_state(sys, 1) == KILN_VFX_LOADING, "there, and on its way");
}
void read_without_mods() {
    start();
    a_world();
    const uintptr_t sys = reinterpret_cast<uintptr_t>(g_sys);
    check(tp::load_state(sys, 0) == KILN_VFX_UNLOADED && tp::load_state(0, 0) == -1 && !g_installs && !g_try_handler, "an effect's state is there to read without mods, and nothing is hooked for it");
}
void read_unknown_build() {
    g_no_turns = true;
    start();
    a_world();
    check(tp::load_state(reinterpret_cast<uintptr_t>(g_sys), 0) == -1, "a build where the places are not known: not known");
}
void turns_in_the_games_pool() {
    start();
    auto e = effects(40);
    e.push_back({"More Spells", {40, 0, 1}, {}});
    tp::set_mods(textures(40), e);
    g_free = 300 * MiB;
    game_makes(kEffects);
    check(tp::makes_room() && own_call(g_calls[1]) && said(KILN_LOG_WARN, "take turns in it"), "the larger pool refused: they take turns in the game's own");
    check(!tp::hold_textures() && !tp::holds(guid(0)) && !tp::holds(guid(40)), "nothing is held, and the data store stays the game's: only a full one makes the game throw out its own");
}

}  // namespace

uint64_t kvx::now_ms() { return g_ms; }
bool tp::guarded_read(uintptr_t at, void* out, size_t n) { return std::memcpy(out, reinterpret_cast<const void*>(at), n), true; }
bool tp::guarded_evict(EvictFn fn, uintptr_t sys, uint32_t index) { return fn(reinterpret_cast<void*>(sys), index), true; }
void kvx::vlog(int level, const char* fmt, ...) {
    char text[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    g_said.emplace_back(level, text);
}

int main() {
    const std::pair<const char*, void (*)()> cases[] = {{"without mods", without_mods}, {"with mods", with_mods}, {"refused", refused},
        {"refused twice", refused_twice}, {"no room on the card", no_room_on_the_card}, {"memory unknown", memory_unknown}, {"unreadable", unreadable},
        {"strange settings", strange_settings}, {"taken back", taken_back}, {"hook refused", hook_refused}, {"unknown build", unknown_build},
        {"never seen", never_seen}, {"a texture without room", a_texture_without_room}, {"no log", no_log}, {"when it plays", when_it_plays}, {"turns in the game's pool", turns_in_the_games_pool}, {"what is read", what_is_read},
        {"read without mods", read_without_mods}, {"read on an unknown build", read_unknown_build},
        {"takes turns", takes_turns}, {"room ahead", room_ahead}, {"nothing left", nothing_left}, {"slots full", slots_full}, {"cannot turn", cannot_turn}, {"turns refused", turns_refused}};
    int failed = 0;
    for (const auto& [name, run] : cases) {
        std::printf("-- %s\n", name);
        std::fflush(stdout);
        const pid_t child = fork();
        if (!child) {
            run();
            std::fflush(stdout);
            _exit(g_failed != 0);
        }
        int status = 1;
        if (child < 0 || waitpid(child, &status, 0) != child || status) ++failed, std::printf("FAIL %s: status %d\n", name, status);
    }
    std::printf("texture-pool-hook-test: %s\n", failed ? "FAILED" : "all passed");
    return failed ? 1 : 0;
}
