// SPDX-License-Identifier: MIT
// gate: binder vfx (kiln.vfx sizes the effect texture loader's pool: reads its settings and the card's memory through
// kiln.hooks, and changes the pool size in its caller's frame for the length of the call; docs/re/vfx.md 10. While a world runs it
// clears the "no room" of a texture the game was about to give up, and throws out idle effects of mods; docs/re/effect-pictures.md 3)
// gate: raw-function function hooks on vfx/TextureLoaderCreate (the loader's constructor) and vfx/TextureTryCreate (makes one texture);
// the game code it calls is their own continuations and vfx/EffectEvict, which gives back what an idle effect holds
#include "texture_pool_hook.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>

#include "core.h"  // KV_I / KV_W / KV_E
#include "kiln_hook.hpp"
#include "texture_turns.h"

namespace kvx::texpool {
namespace {

constexpr char kFeature[] = "vfx.texture_pool", kMemory[] = "vfx.texture_memory", kTurnsFeature[] = "vfx.texture_turns";
constexpr uint64_t kSlotLineMs = 1000;  // the game writes its line about a full slot table every frame an effect waits: older is over

KilnStr ks(const char* s) { return KilnStr{s, std::strlen(s)}; }

struct Offsets {
    int64_t pool = 0, skip = 0, slots = 0;    // in the loader's config
    int64_t properties = 0, memory = 0;       // device -> its properties -> graphics memory (0: not known)
};

// Set by start() and the first set_mods() with textures, before the game's first instruction; then only read.
const KilnApi* g_api = nullptr;
KilnOwner g_owner = 0;
const KilnHooksApi* g_hooks = nullptr;
kiln::RawHook g_hook;
uintptr_t g_return = 0;  // the return address of the effects' call
Offsets g_at;
bool g_tried = false, g_on = false;  // install() ran; the loader is hooked
kiln::RawHook g_try_hook;
EvictFn g_evict = nullptr;
bool g_can_turn = false;  // install_turns() went through
Turns g_turns;

std::atomic<bool> g_mods{false};    // mods bring effect textures (the log callback's quick no)
std::atomic<bool> g_warned{false};  // a texture without room was answered

std::mutex g_mu;  // everything below
std::vector<Texture> g_textures;
std::vector<Effect> g_effects;
std::map<std::array<uint8_t, 16>, size_t> g_place;   // a GUID's place in g_effects
std::map<std::string, size_t> g_texture_at;           // an id's place in g_textures
std::set<size_t> g_held;                             // of g_textures, those a preload keeps
std::string g_missed;                                // the last texture the game's log named as without room
uint64_t g_slot_first_ms = 0, g_slot_last_ms = 0;    // its lines about a full slot table, without a break
Plan g_plan;          // what the effects' loader was made with
bool g_seen = false, g_made = false;  // the effects' call came by; it gave a loader, made as g_plan says

template <class T>
bool read(uintptr_t at, T* out) {
    return g_hooks->read(at, out, sizeof *out) == KILN_OK;
}

// The settings the effects' loader is about to be made with. false: they do not read as expected.
bool read_settings(uintptr_t config, Game* game) {
    uintptr_t device = 0;
    if (!read(config, &device) || !read(config + g_at.pool, &game->pool) || !read(config + g_at.skip, &game->skip) ||
        !read(config + g_at.slots, &game->slots) || !device || game->pool < kMiB || game->pool > (uint64_t{64} << 30) || game->skip > 16 ||
        !game->slots || game->slots > (1u << 20))
        return false;
    if (!g_at.properties || !read(device + g_at.properties + g_at.memory, &game->memory) || game->memory < 256 * kMiB ||
        game->memory > (uint64_t{1} << 40))
        game->memory = 0;  // not known: the small share
    return true;
}

// The loader's constructor: (allocator, config) -> a new loader, or null after cleaning up when the device refuses its pool. The
// config is a local of the caller, which nothing else sees (docs/re/vfx.md 10): the pool size is changed there for the length
// of the call and put back before anything else happens.
void* make_loader(void* allocator, void* config) {
    if (g_hook.caller() != g_return || !g_mods.load(std::memory_order_relaxed)) return g_hook.call<void*>(allocator, config);
    {
        std::lock_guard lock(g_mu);
        g_seen = true;
    }
    Game game;
    if (!read_settings(reinterpret_cast<uintptr_t>(config), &game)) {
        KV_W("effect textures: the loader's settings do not read as expected: Kiln leaves the pool as the game made it");
        return g_hook.call<void*>(allocator, config);
    }
    Plan p;
    {
        std::lock_guard lock(g_mu);
        p = plan(game, g_textures, g_effects, g_can_turn);
    }
    const auto set_pool = [&](uint64_t pool) { std::memcpy(static_cast<char*>(config) + g_at.pool, &pool, sizeof pool); };
    if (p.changes()) set_pool(p.pool);
    void* loader = g_hook.call<void*>(allocator, config);
    if (p.changes()) {
        set_pool(game.pool);
        if (!loader) {
            // The device has no room for the larger pool. Without a loader the game has no effects at all, so once more, now
            // exactly the game's own call: the first one gave everything back.
            p = refused(p);
            loader = g_hook.call<void*>(allocator, config);
        }
    }
    {
        std::lock_guard lock(g_mu);
        g_plan = p;
        g_made = loader != nullptr;
        if (g_can_turn) g_turns.begin(reinterpret_cast<uintptr_t>(loader), g_effects, g_textures, game.skip, p.ahead, p.turns);
    }
    const std::string line = boot_line(p, loader != nullptr);
    if (!loader)
        KV_E("%s", line.c_str());
    else if (p.refused || (!p.fits() && !p.turns))
        KV_W("%s", line.c_str());
    else
        KV_I("%s", line.c_str());
    return loader;
}

// The routine that makes one texture: (loader, its place) -> done, or again next frame. The game counts a texture without room as done
// and gives it up. Any thread of the game's that makes textures; other loaders than the effects' go straight through.
bool try_create(void* loader, uint32_t index) {
    const uintptr_t at = reinterpret_cast<uintptr_t>(loader);
    const uint64_t now = g_turns.active() ? now_ms() : 0;
    Turns::Attempt a;
    if (g_turns.again(at, index, now, &a)) return false;
    return g_turns.answer(at, index, now, a, g_try_hook.call<bool>(loader, index));
}

// The one warning a session has for a texture without room: the caller has taken g_warned.
void warn(const Miss& miss) {
    std::string line;
    {
        std::lock_guard lock(g_mu);
        line = warning(miss, g_made ? g_plan.need : sum(g_textures, 0), g_made ? g_plan.game.slots : 0);
    }
    KV_W("%s", line.c_str());
}

// The game's own line for a texture that found no room. Kiln's log thread, in batches. Where Kiln makes room the line alone means
// nothing yet: make_room warns when nothing helped.
void KILN_CALL on_game_log(int32_t, KilnStr text, void*) {
    Miss miss;
    if (!g_mods.load(std::memory_order_relaxed)) return;
    if (g_turns.active()) {
        if (g_warned.load(std::memory_order_relaxed) || !parse_game_line({text.ptr, text.len}, &miss)) return;
        const uint64_t now = now_ms();
        std::lock_guard lock(g_mu);
        if (!miss.slot) {
            g_missed = miss.name;
        } else {
            if (now - g_slot_last_ms > kSlotLineMs) g_slot_first_ms = now;
            g_slot_last_ms = now;
        }
        return;
    }
    if (first_miss({text.ptr, text.len}, g_warned, &miss)) warn(miss);
}

// Where the game keeps what turns and Vfx.LoadInfo read. false: not all of it is known on this build.
bool find_layout(TurnsLayout* to) {
    TurnsLayout at;
    const std::pair<const char*, int64_t*> constants[] = {
        {"vfx/sys.texture_loader", &at.loader}, {"vfx/sys.vfx_table", &at.table}, {"caps/vfx.table_stride", &at.stride},
        {"vfx/sys.idle_oldest", &at.idle_oldest}, {"vfx/sys.idle_count", &at.idle_count}, {"caps/vfx.pending", &at.pending},
        {"vfx/vfx_slot.next", &at.next}, {"vfx/vfx_slot.refs", &at.refs}, {"vfx/vfx_slot.state", &at.state}, {"vfx/vfx_slot.pictures", &at.pictures},
        {"vfx/texture_loader.records", &at.records}, {"vfx/texture_loader.page", &at.page}, {"vfx/texture_loader.pool", &at.pool},
        {"vfx/texture_loader.free_slots", &at.free_slots}, {"vfx/texture_record.error", &at.error},
        {"vfx/texture_record.generation", &at.generation}, {"vfx/gpu_pool.ring_head", &at.ring_head}, {"vfx/gpu_pool.ring_tail", &at.ring_tail}};
    bool known = g_api->feature(ks(kTurnsFeature)) != 0;
    for (const auto& [name, value] : constants) known = known && g_api->constant(ks(name), value) == KILN_OK && *value > 0;
    if (known) *to = at;
    return known;
}

// What it takes to make room while a world runs. Without it the pool is sized as before, and a texture without room stays away.
bool install_turns() {
    TurnsLayout at;
    uintptr_t create = 0, evict = 0;
    if (!find_layout(&at) || g_api->symbol(ks("vfx/TextureTryCreate"), &create) != KILN_OK ||
        g_api->symbol(ks("vfx/EffectEvict"), &evict) != KILN_OK || !evict) {
        KV_W("effect textures: effects can't take turns in the game's pool on this game build: what finds no room stays invisible");
        return false;
    }
    g_evict = reinterpret_cast<EvictFn>(evict);
    g_turns.set(at, {&guarded_read,
                     [](uintptr_t to, const void* from, size_t n) { return std::memcpy(reinterpret_cast<void*>(to), from, n), true; },  // read a moment before
                     [](uintptr_t sys, uint32_t index) { return guarded_evict(g_evict, sys, index); }});
    if (g_try_hook.install(g_api, g_owner, create, reinterpret_cast<void*>(&try_create), "vfx/TextureTryCreate")) return true;
    KV_W("effect textures: effects can't take turns in the game's pool: %s", g_try_hook.error());
    return false;
}

// Once, with the first textures of mods. false: the pool stays the game's.
bool install() {
    KilnHandle h = 0;
    if (g_api->size < offsetof(KilnApi, subscribe_log) + sizeof(void*) || !g_api->subscribe_log ||
        g_api->subscribe_log(g_owner, &on_game_log, nullptr, &h) != KILN_OK)
        KV_W("effect textures: the game's log is not readable: Kiln cannot say when a texture finds no room");
    g_hooks = kiln::hooks_v2(g_api);
    uintptr_t create = 0;
    if (!g_hooks || !g_api->feature(ks(kFeature)) || g_api->symbol(ks("vfx/TextureLoaderCreate"), &create) != KILN_OK ||
        g_api->symbol(ks("vfx/TextureLoaderEffectsReturn"), &g_return) != KILN_OK || !g_return ||
        g_api->constant(ks("vfx/texture_config.pool"), &g_at.pool) != KILN_OK ||
        g_api->constant(ks("vfx/texture_config.skip"), &g_at.skip) != KILN_OK ||
        g_api->constant(ks("vfx/texture_config.slots"), &g_at.slots) != KILN_OK)
        return false;
    // Without the card's memory the pool grows by the small share only.
    if (!g_api->feature(ks(kMemory)) || g_api->constant(ks("vfx/device.properties"), &g_at.properties) != KILN_OK ||
        g_api->constant(ks("vfx/device_properties.memory"), &g_at.memory) != KILN_OK)
        g_at.properties = g_at.memory = 0;
    if (!g_hook.install(g_api, g_owner, create, reinterpret_cast<void*>(&make_loader), "vfx/TextureLoaderCreate")) {
        KV_W("effect textures: %s", g_hook.error());
        return false;
    }
    g_can_turn = install_turns();
    return true;
}

}  // namespace

void start(const KilnApi* api, KilnOwner owner) {
    g_api = api;
    g_owner = owner;
}

void set_mods(std::vector<Texture> textures, std::vector<Effect> effects) {
    const bool any = !textures.empty();
    Need need;
    if (any) need = sum(textures, 0);
    {
        std::lock_guard lock(g_mu);
        g_textures = std::move(textures);
        g_effects = std::move(effects);
        g_place.clear();
        for (size_t i = 0; i < g_effects.size(); ++i) g_place.try_emplace(g_effects[i].guid, i);
        g_texture_at.clear();
        for (size_t i = 0; i < g_textures.size(); ++i) g_texture_at.try_emplace(g_textures[i].id, i);
        g_held.clear();
    }
    g_mods.store(any, std::memory_order_relaxed);
    if (!any || !g_api) return;  // no real game (the simulated one of labs): no pool
    if (!g_tried) {
        g_tried = true;
        g_on = install();
    }
    if (!g_on) KV_W("%s", off_line(need).c_str());
}

namespace {
// The effect of a mod (g_mu held), and the different textures it names.
auto find_effect(const uint8_t guid[16]) {
    std::array<uint8_t, 16> key;
    std::copy_n(guid, key.size(), key.begin());
    return g_place.find(key);
}
std::set<size_t> textures_of(const Effect& e) {
    std::set<size_t> out;
    for (const std::string& id : e.pictures)
        if (const auto it = g_texture_at.find(id); it != g_texture_at.end()) out.insert(it->second);
    return out;
}
uint64_t bytes_of(const std::set<size_t>& textures) {
    uint64_t bytes = 0;
    for (const size_t t : textures) bytes += texture_bytes(g_textures[t], g_plan.game.skip);
    return bytes;
}
}  // namespace

bool hold_textures() {
    bool unseen = false, hold = false;
    {
        std::lock_guard lock(g_mu);
        if (g_textures.empty()) return true;
        // In the game's own pool, after a larger one was refused, the game's 147 pictures take all there is, and only the game throws its
        // own effects out: when its data store is full. So that store has to stay as small as it is (data_store_hook.cpp asks here).
        hold = g_made && (g_plan.fits() || (g_plan.turns && !g_plan.refused));
        // Asked while a world runs, so the renderer is long up: its loader was made without the hook seeing it. Said once.
        unseen = g_on && !g_seen;
        g_seen = true;
    }
    if (unseen)
        KV_W("effect textures: the game made its pool without Kiln, so the mods' textures share the game's own. Some effects may be invisible");
    return hold;
}

bool holds(const uint8_t guid[16]) {
    std::lock_guard lock(g_mu);
    const auto it = find_effect(guid);
    if (it != g_place.end() && g_effects[it->second].load == Load::play) return false;
    if (g_textures.empty()) return true;
    if (!g_made) return false;
    // an effect Kiln did not build (the game's, or one a mod brings in another way) counts nowhere: only while everything fits
    return g_plan.fits() || (g_plan.turns && it != g_place.end() && it->second < g_plan.held.size() && g_plan.held[it->second]);
}

void note_held(const uint8_t guid[16]) {
    std::lock_guard lock(g_mu);
    if (const auto it = find_effect(guid); it != g_place.end()) g_held.merge(textures_of(g_effects[it->second]));
}

int load_state(uintptr_t sys, uint32_t index) {
    // Apart from g_turns: an effect's state is there to read without textures of mods too.
    static Turns reader;
    static const bool known = [] {
        TurnsLayout at;
        if (!g_api || !find_layout(&at)) return false;
        reader.set(at, {&guarded_read, {}, {}});
        return true;
    }();
    if (!known) return -1;
    switch (reader.loaded(sys, index)) {
        case Loaded::no: return KILN_VFX_UNLOADED;
        case Loaded::loading: return KILN_VFX_LOADING;
        case Loaded::yes: return KILN_VFX_LOADED;
        default: return -1;
    }
}

bool pictures_of(const uint8_t guid[16], uint32_t* count, uint64_t* bytes) {
    std::lock_guard lock(g_mu);
    const auto it = find_effect(guid);
    if (it == g_place.end()) return false;
    const std::set<size_t> textures = textures_of(g_effects[it->second]);
    if (!textures.empty() && !g_made) return false;  // how many levels this card leaves out is not known
    *count = static_cast<uint32_t>(textures.size());
    *bytes = bytes_of(textures);
    return true;
}

bool picture_use(KilnVfxPictureUse* out) {
    const Room room = g_turns.room();
    std::lock_guard lock(g_mu);
    if (!room.known || !g_made) return false;
    out->takes_turns = g_plan.turns;
    out->pool_bytes = g_plan.pool;
    out->free_bytes = room.free_bytes;
    out->mod_bytes = g_plan.need.bytes;
    out->held_bytes = bytes_of(g_held);
    out->slots = g_plan.game.slots;
    out->slots_used = g_plan.game.slots - std::min(g_plan.game.slots, room.free_slots);
    return true;
}

bool makes_room() { return g_turns.active(); }

void make_room(uintptr_t sys, uint32_t registered, const std::function<int64_t(const uint8_t guid[16])>& index_of) {
    const uint64_t now = now_ms();
    const Turns::Frame f = g_turns.frame(sys, now, registered, index_of);
    if (f.evicted) {
        static bool said = false;  // this thread's only
        if (!std::exchange(said, true))
            KV_I("effect textures: the pool is full: %u effect(s) nobody had played for longest made room, and load again when they play", f.evicted);
        else
            KV_D("effect textures: %u effect(s) made room", f.evicted);
    }
    if (f.overlap) KV_W("effect textures: the game loads effects on another thread than expected: Kiln makes no more room in the pool");
    if (f.fault) KV_W("effect textures: the game's effects do not read as expected: Kiln makes no more room in the pool");
    if (g_warned.load(std::memory_order_relaxed)) return;
    Miss miss;
    bool slots = false;
    {
        std::lock_guard lock(g_mu);
        miss.name = g_missed.empty() ? "unknown" : g_missed;
        const Room room = g_turns.room();
        slots = !f.evicted && room.known && !room.free_slots && g_slot_last_ms - g_slot_first_ms >= kWaitMs && now - g_slot_last_ms < kSlotLineMs;
    }
    if (!f.stuck && !slots) return;
    if (!f.stuck) miss = {true, {}};
    if (!g_warned.exchange(true)) warn(miss);
}

}  // namespace kvx::texpool
