// SPDX-License-Identifier: MIT
// gate: binder assets (the renderer's tables of materials, docs/re/vfx.md 5.1 "Room for more materials")
// gate: raw-function the material system's constructor, hooked only in a start that needs more places than the game has. It calls its own
// continuation, no other function.
#include "material_room.h"

#include <atomic>

#include "assets.h"
#include "kiln_hook.hpp"

namespace ka {
namespace {
using namespace material_room;

constexpr char kFeature[] = "assets.material_room", kQualified[] = "qualified/assets.material_room", kCreate[] = "assets/MaterialTableCreate";
kiln::RawHook g_create;
uintptr_t g_create_at = 0;
// What a start can get at most: set at service install, before any cook; from the renderer's start on what it was made with.
std::atomic<uint32_t> g_pbr{kStockPbr}, g_grid{kStockOther};
Want g_want;  // the renderer's thread, before and in the call
void most(const Want& w) { g_pbr.store(w.pbr, std::memory_order_release), g_grid.store(w.grid, std::memory_order_release); }

KilnStr str(const char* s) { return {s, std::strlen(s)}; }
void say(int32_t level, const std::string& line) { g_api->log(g_self, level, {line.data(), line.size()}); }

void* on_create(void* allocator, void* settings) {
    const char* why = nullptr;
    std::string heap;
    try {
        heap = renderer_heap(allocator);
    } catch (...) {
    }
    void* system = make(allocator, settings, g_want, [](void* a, void* s) { return g_create.call<void*>(a, s); }, &why);
    if (why) most({});
    try {
        say(why ? KILN_LOG_WARN : KILN_LOG_INFO, made_line(g_want, why) + heap);
    } catch (...) {
    }
    return system;
}

const char* missing() {
    if (!g_api->feature(str(kFeature)) || !g_api->feature(str(kQualified))) return "this client is not measured for it";
    constexpr std::pair<const char*, size_t> measured[] = {
        {"assets/material_room.pbr", kPbr},           {"assets/material_room.grid", kGrid},
        {"assets/material_room.pbr_places", kStockPbr}, {"assets/material_room.other_places", kStockOther},
        {"assets/material_room.kinds", kStock.size()}, {"assets/material_room.kinds_at", kKindsAt},
        {"assets/material_room.count_at", kCountAt},  {"assets/material_room.places_at", kPlacesAt},
    };
    for (const auto& [name, expected] : measured) {
        int64_t value = 0;
        if (g_api->constant(str(name), &value) != KILN_OK || value != static_cast<int64_t>(expected)) return "its tables read otherwise";
    }
    if (g_api->symbol(str(kCreate), &g_create_at) != KILN_OK || !g_create_at) return "a function is missing";
    return watch_renderer_start();
}
}  // namespace

void install_material_room() {
    const char* why = missing();
    if (why) LOGI("materials: the game's own room stays, %s", why);
    else most({kLargePbr, kLargeGrid});
}

// The entry of the renderer's constructor (stream_room.cpp), with every resource counted.
void renderer_needs_materials(const Needs& needs) {
    if (!materials_can_grow()) return;
    g_want = want(needs);
    most(g_want);
    if (!g_want.more()) return;
    say(KILN_LOG_INFO, counted(needs));
    if (g_create.install(g_api, g_self, g_create_at, reinterpret_cast<void*>(&on_create), kCreate)) return;
    most({});
    say(KILN_LOG_WARN, made_line(g_want, "a hook is missing"));
}

bool materials_can_grow() { return materials_most(kPbr) != kStockPbr; }
uint32_t materials_most(uint32_t kind) {
    return kind == kPbr ? g_pbr.load(std::memory_order_acquire) : kind == kGrid ? g_grid.load(std::memory_order_acquire) : kStockOther;
}
}  // namespace ka
