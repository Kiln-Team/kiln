// SPDX-License-Identifier: MIT
// gate: binder assets (the renderer's texture feedback lists, docs/re/vfx.md 5.2 "Room for more texture feedback lists")
// The 18 numbers in the code of the streamed texture cache and the one in its settings, changed in the one moment before it is made
// (stream_room.cpp has the hook there, for both). Only in a start whose mods need more lists.
// gate: raw-function the addresses are instructions inside the cache's functions. Nothing is called or hooked here.
#include "feedback_code.h"

#include <windows.h>

#include <atomic>

#include "assets.h"
#include "kiln_hook.hpp"

namespace ka {
namespace {
using namespace feedback_room;

constexpr char kFeature[] = "assets.feedback_room", kQualified[] = "qualified/assets.feedback_room";
std::atomic<bool> g_possible{false};  // set at service install
bool g_grow = false;                  // the renderer's thread, before and in the constructor
Addresses g_at{};
Room g_room;

KilnStr str(const char* s) { return {s, std::strlen(s)}; }
void say(int32_t level, const std::string& line) { g_api->log(g_self, level, {line.data(), line.size()}); }
const KilnHooksInternalApi* code() {
    const auto* t = static_cast<const KilnHooksInternalApi*>(g_api->service(str(KILN_HOOKS_INTERNAL_SERVICE), KILN_HOOKS_INTERNAL_VERSION));
    return t && t->patch_code && t->unpatch_code ? t : nullptr;
}

// Nobody reads or makes a handle whom the signatures don't name. About 20 MB of code to look through, so only in a start that grows.
void look(bool* same) noexcept {
    try {
        const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        const auto* section = IMAGE_FIRST_SECTION(nt);
        Picture all;
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
            if (!(section[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            const uintptr_t at = base + section[i].VirtualAddress;
            const Picture here = sweep(reinterpret_cast<const uint8_t*>(at), section[i].Misc.VirtualSize, at);
            all.readers.insert(all.readers.end(), here.readers.begin(), here.readers.end());
            all.makers.insert(all.makers.end(), here.makers.begin(), here.makers.end());
        }
        *same = all == known(g_at);
    } catch (...) {
        *same = false;
    }
}
bool nobody_else() {
    bool same = false;
    __try {
        look(&same);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        same = false;
    }
    return same;
}

const char* missing() {
    if (!g_api->feature(str(kFeature)) || !g_api->feature(str(kQualified))) return "this client is not measured for it";
    constexpr std::pair<const char*, int64_t> measured[] = {
        {"assets/feedback_room.places", value(Part::Places, kStock)},
        {"assets/feedback_room.card_bytes", value(Part::CardBytes, kStock)},
        {"assets/feedback_room.most", value(Part::Free, kStock)},
        {"assets/feedback_room.place_mask", value(Part::PlaceMask, kStock)},
        {"assets/feedback_room.place_bits", value(Part::PlaceBits, kStock)},
        {"assets/feedback_room.times_mask", value(Part::TimesMask, kStock)},
        {"assets/feedback_room.places_at", kPlacesAt},
        {"assets/feedback_room.pool_blocks", 1},
        {"assets/feedback_room.images", kMostImages},
        {"assets/feedback_room.block_lists", kDecalImages + kListsBehind},
        {"assets/feedback_room.material_count", kMaterialImages + kListsBehind + 4},
        {"assets/feedback_room.material_entry", kMaterialEntry},
    };
    for (const auto& [name, expected] : measured) {
        int64_t v = 0;
        if (g_api->constant(str(name), &v) != KILN_OK || v != expected) return "its lists read otherwise";
    }
    for (size_t i = 0; i < kNumbers.size(); ++i)
        if (g_api->symbol(str(kNumbers[i].symbol), &g_at[i]) != KILN_OK || !g_at[i]) return "a place in its code is missing";
    if (!code()) return "kiln.hooks is not available";
    return watch_renderer_start();
}
}  // namespace

void install_feedback_room() {
    const char* why = missing();
    g_possible.store(!why, std::memory_order_release);
    if (why) LOGI("texture feedback lists: the game's own room stays, %s", why);
}
bool feedback_can_grow() { return g_possible.load(std::memory_order_acquire); }

// The entry of the renderer's constructor (stream_room.cpp), with every resource counted.
void renderer_needs_lists(const Lists& lists, bool more_materials) {
    if (!feedback_can_grow() || !more(lists.different(), lists.doubt(), more_materials)) return;
    say(KILN_LOG_INFO, counted(lists));
    const char* why = !nobody_else() ? "the game's code uses them in more places than are known" : !watch_cache() ? "a hook is missing" : nullptr;
    g_grow = !why;
    if (why) say(KILN_LOG_WARN, made_line(why));
}

// The cache's constructor. rest: the constructor itself, or the larger number of textures on the way to it.
void* make_lists(void* allocator, void* settings, void* (*rest)(void*, void*)) {
    if (!g_grow) return rest(allocator, settings);
    static Code target(kiln::hooks_v2(g_api), code(), g_api->owner_create(str("kiln.assets.feedback")));  // told to nobody
    const char* why = nullptr;
    void* cache = g_room.make(target, g_at, settings, [&] { return rest(allocator, settings); }, &why);
    try {
        say(why ? KILN_LOG_WARN : KILN_LOG_INFO, made_line(why));
    } catch (...) {
    }
    return cache;
}
}  // namespace ka
