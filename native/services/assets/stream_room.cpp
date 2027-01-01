// SPDX-License-Identifier: MIT
// gate: binder assets (the renderer's streamed texture cache, docs/re/texture-shapes.md "Room for more textures")
// gate: raw-function the cache's constructor, its pool's constructor and the device's take of a range of images, hooked only in a
// start that needs more than the game's 16,383 textures (the first also for more feedback lists, feedback_room.cpp). Each calls its own continuation, the range at most once more.
#include "stream_room.h"

#include <atomic>

#include "assets.h"
#include "feedback_room.h"
#include "game_functions/assets.g.h"
#include "game_functions/preview.g.h"
#include "kiln_hook.hpp"
#include "material_room.h"

namespace ka {
namespace gf = kiln::gate::functions;
namespace {
using namespace texture_room;

std::atomic<uint32_t> g_places{kStock};
bool g_possible = false;  // set at service install, before any cook and the renderer
bool g_larger = false;    // the renderer's thread: this start gets the larger cache
std::atomic<bool> g_decided{false};

KilnStr str(const char* s) { return {s, std::strlen(s)}; }
bool constant(const std::string& name, int64_t* value) { return g_api->constant(KilnStr{name.data(), name.size()}, value) == KILN_OK; }
bool measured(const std::string& name, int64_t expected) {
    int64_t value = 0;
    return constant(name, &value) && value == expected;
}
template <class T>
bool read(uintptr_t at, T* out, size_t n = sizeof(T)) {
    return kiln::hooks_v2(g_api)->read(at, out, n) == KILN_OK;
}

// ---- the three hooks ----
kiln::RawHook g_hook[kHooks];
uintptr_t g_target[kHooks]{};
thread_local bool tl_inside = false;
FreeList g_free;
struct HeapAt {
    int64_t heap = 0, used = 0, capacity = 0, name = 0, length = 0;
    bool known = false;
} g_heap;

struct Game {
    void* make(void* allocator, void* settings) { return g_hook[kCacheHook].call<void*>(allocator, settings); }
    void* pool(void* allocator, uint32_t n) { return g_hook[kPoolHook].call<void*>(allocator, n); }
    uint64_t take(void* device, uint8_t kind, uint32_t n) { return g_hook[kRangeHook].call<uint64_t>(device, kind, n); }
    bool& inside() { return tl_inside; }
    uint32_t free_images(uintptr_t device) {
        return longest_stretch(device, g_free, [](uintptr_t at, void* out, size_t n) { return read(at, static_cast<uint8_t*>(out), n); });
    }
    // Only of the heap that names itself Game_Render, so a layout that moved reads as unknown.
    Heap heap(void* allocator) {
        Heap h;
        const auto self = reinterpret_cast<uintptr_t>(allocator);
        if (!g_heap.known || !self) return h;
        const uintptr_t inner = self + static_cast<uintptr_t>(g_heap.heap);
        uintptr_t name = 0;
        uint64_t length = 0, used = 0, capacity = 0;
        char text[kHeapName.size()] = {};
        if (!read(inner + static_cast<uintptr_t>(g_heap.name), &name) || !read(inner + static_cast<uintptr_t>(g_heap.length), &length) || !name ||
            length != sizeof text || !read(name, text, sizeof text) || std::string_view(text, sizeof text) != kHeapName ||
            !read(self + static_cast<uintptr_t>(g_heap.used), &used) || !read(inner + static_cast<uintptr_t>(g_heap.capacity), &capacity) ||
            used > capacity || capacity > (uint64_t{1} << 40))
            return h;
        return {true, used, capacity};
    }
} g_game;
Cache<Game> g_cache{g_game, Layout{}};

// The cache's constructor: the larger number of textures, when this start needs it...
void* make_textures(void* allocator, void* settings) {
    if (!g_larger) return g_game.make(allocator, settings);
    Made made;
    void* cache = g_cache.make(allocator, settings, &made);
    g_places.store(made.places, std::memory_order_release);
    try {
        const std::string line = made_line(made);
        g_api->log(g_self, made.why ? KILN_LOG_WARN : KILN_LOG_INFO, {line.data(), line.size()});
    } catch (...) {
    }
    return cache;
}
// ... inside the larger number of feedback lists, when it needs that. Neither stops the other.
void* on_cache(void* allocator, void* settings) { return make_lists(allocator, settings, &make_textures); }
void* on_pool(void* allocator, uint32_t n) { return g_cache.pool(allocator, n); }
uint64_t on_range(void* device, uint8_t kind, uint32_t n) { return g_cache.take(device, kind, n); }

constexpr const char* kTargets[kHooks] = {"assets/StreamPoolCreate", "assets/StreamRangeTake", "assets/StreamCacheCreate"};
void* const kHandlers[kHooks] = {reinterpret_cast<void*>(&on_pool), reinterpret_cast<void*>(&on_range), reinterpret_cast<void*>(&on_cache)};
struct Steps {
    bool rows(uint32_t n) { return stream_rows(n); }
    // The cache's own may be there already, for the feedback lists, and is never taken out: it is the last one in.
    bool hook(int i) { return g_hook[i] || g_hook[i].install(g_api, g_self, g_target[i], kHandlers[i], kTargets[i]); }
    void unhook(int i) { g_hook[i].revoke(); }
};

// ---- the count ----
struct All {
    Count textures;
    material_room::Needs materials;
    feedback_room::Lists lists;
    void unsure() { textures.unsure(), materials.unsure(), lists.unsure(); }
};
void count_all(All* out) {
    const uintptr_t S = g_S.load(std::memory_order_acquire);
    if (!S) return out->unsure();
    auto* store = reinterpret_cast<void*>(S);
    // The whole chain, as the game's own question a moment later: with everything every mod and loader adds. A handle carries no
    // count (the game's own list gives it back into an empty slot), so taking one leaves nothing behind.
    out->textures = count(
        [&](uint32_t type, const uint8_t** keys, uint64_t* n) {
            TypeList r{};
            if (!gf::assets::resourcesByType::call(g_self, &r, store, type, nullptr).ok() || r.error) return false;
            *keys = r.keys;
            *n = r.count;
            return true;
        },
        [&](const uint8_t* key, const uint8_t** bytes, uint64_t* size) {
            uint32_t handle = 0;
            DataSpan d{};
            if (!gf::assets::resourceByKey::call(g_self, &handle, store, key).ok() || !handle ||
                !gf::assets::resourceData::call(g_self, &d, store, handle).ok())
                return false;
            *bytes = d.data;
            *size = d.size;
            return true;
        },
        out->materials, out->lists);
}
void count_or_doubt(All* out) noexcept {
    try {
        count_all(out);
    } catch (...) {
        out->unsure();
    }
}
// Every read is inside the size the game names. This is for a size that is wrong: the game ends at it a moment later, not here.
bool count_guarded(All* out) {
    __try {
        count_or_doubt(out);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The entry of the renderer's constructor: the one way to the cache and to the tables of materials, after everything that adds resources.
void on_renderer_init(const gf::preview::rendererInit::tap_entry::Event&) {
    if (g_decided.exchange(true) || (!g_possible && !materials_can_grow() && !feedback_can_grow())) return;
    try {
        All all;
        if (!count_guarded(&all)) all.unsure();
        renderer_needs_materials(all.materials);
        renderer_needs_lists(all.lists, materials_most(material_room::kPbr) != material_room::kStockPbr);
        const Count& n = all.textures;
        if (!g_possible || places_for(n.textures(), n.doubt()) == kStock) return;
        LOGI("%s", counted(n).c_str());
        Steps steps;
        const char* why = raise(steps);
        g_larger = !why;
        if (why) LOGW("streamed textures: the game's own number stays, %s", why);
    } catch (...) {
        LOGW("streamed textures: the game's own number stays, out of memory");
    }
}
gf::Subscription g_init;

// What the count leans on, and its moment.
const char* start_missing() {
    if (!g_api->feature(str("assets.stream_room")) || !g_api->feature(str("qualified/assets.stream_room"))) return "this client is not measured for it";
    if (!kiln::hooks_v2(g_api) || !kiln::hooks_v2(g_api)->read) return "kiln.hooks is not available";
    for (int i = 0; i < kHooks; ++i)
        if (g_api->symbol(str(kTargets[i]), &g_target[i]) != KILN_OK || !g_target[i]) return "a function is missing";
    if (!measured("assets/stream_list.entry", kEntry)) return "the texture list reads otherwise";
    for (const Walk& w : kWalks) {
        uintptr_t type = 0;
        uint32_t hash = 0;
        if (g_api->symbol(str((std::string("assets/StreamList.type_") + w.name).c_str()), &type) != KILN_OK || !read(type, &hash) || hash != w.type)
            return "the texture list reads otherwise";
        for (uint8_t i = 0; i < w.count; ++i) {
            const std::string name = std::string("assets/stream_list.") + w.name + (w.count > 1 ? std::string("_") + "abcd"[i] : std::string());
            if (!measured(name, w.places[i])) return "the texture list reads otherwise";
        }
        if (w.at && !measured(std::string("assets/stream_list.") + w.name + "_at", w.at)) return "the texture list reads otherwise";
    }
    // Without these the lines in the log don't say how full the heap is.
    g_heap.known = constant("build/tlsf.heap", &g_heap.heap) && constant("build/tlsf.stats_used", &g_heap.used) &&
                   constant("build/heap.capacity", &g_heap.capacity) && constant("build/heap.name_ptr", &g_heap.name) &&
                   constant("build/heap.name_len", &g_heap.length);
    g_init = gf::preview::rendererInit::tap_entry::observe<&on_renderer_init>(gf::bound(), g_self, 0, 0, "preview/RendererInit.textures");
    return g_init ? nullptr : "the renderer's start can't be watched";
}

// Everything the larger cache leans on, before the first change. Null: possible.
const char* missing() {
    if (const char* why = watch_renderer_start()) return why;
    if (!stream_rows_wide()) return "the rows for their shapes can't grow";
    const Layout at;
    if (!measured("assets/stream_room.places", kStock) || !measured("assets/stream_room.places_at", static_cast<int64_t>(at.places_at)) ||
        !measured("assets/stream_room.map", static_cast<int64_t>(at.map)) || !measured("assets/stream_room.map_limit", static_cast<int64_t>(at.map_limit)) ||
        !measured("assets/stream_room.ui_images", kUiImages))
        return "the cache reads otherwise";
    int64_t images = 0, head = 0, next = 0, range = 0;
    if (!constant("assets/stream_room.images", &images) || !constant("assets/stream_room.free_head", &head) ||
        !constant("assets/stream_room.free_next", &next) || !constant("assets/stream_room.free_range", &range))
        return "the device's images read otherwise";
    g_free = {static_cast<size_t>(images), static_cast<size_t>(head), static_cast<size_t>(next), static_cast<size_t>(range)};
    return nullptr;
}
}  // namespace

bool watch_cache() { return Steps{}.hook(kCacheHook); }
const char* watch_renderer_start() {
    static const char* const why = start_missing();
    return why;
}
std::string renderer_heap(void* allocator) { return heap_text(g_game.heap(allocator)); }

void install_stream_room() {
    const char* why = missing();
    g_possible = !why;
    if (why) LOGI("streamed textures: the game's own %s stay, %s", number(usable_textures()).c_str(), why);
}
uint32_t stream_places() { return g_places.load(std::memory_order_acquire); }
uint32_t stream_places_most() { return g_possible ? kLarge : kStock; }
}  // namespace ka
