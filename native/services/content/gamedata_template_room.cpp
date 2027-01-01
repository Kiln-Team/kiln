// SPDX-License-Identifier: MIT
// kiln.content: the template room over the running game (gamedata_template_room.h; 0.2.0-dev.33.29, without a fixed size since
// 1.1.2): the sigdb values, the player's switch, when a world's table grows, the capability row gamedata.template_room and what
// kiln.log is told.
// gate: binder definitions (reads the holder's storage pointer, the table's header and the templates' GUIDs through guarded reads and writes the table's data, capacity and GUID map limit; the map's grow is the gate's gamedata.templateMapGrow, the hooks are gamedata_span_arena.cpp's)
#include <windows.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>

#include "game_functions/gamedata.g.h"
#include "gamedata.h"
#include "gamedata_template_room.h"
#include "refs.h"
#include "services/kiln_caps.h"
#include "template_flags.h"

namespace kc::gd::template_room {
namespace {

namespace fs = std::filesystem;
namespace gf = kiln::gate::functions;
using json = nlohmann::json;

constexpr char kRow[] = "gamedata.template_room";
constexpr char kFeature[] = "gamedata.template_table_layout";
constexpr char kMapFeature[] = "gamedata.template_map_grow";

struct State {
    Manager* manager = nullptr;  // only with the layout verified and the hooks in; lives as long as the process
    Layout layout{};
    std::string off;  // why the larger table may not be used; empty: it may
    uint32_t off_reason = KILN_CAP_REASON_NONE;

    bool map_grows = false;  // the game's own grow of the GUID map is there: past half its slots

    std::mutex mu;  // what is below
    std::map<uintptr_t, std::string> refused;  // storage -> why that world's table did not grow although nothing was off
    bool row_faulted = false;                  // the capability row says so
    std::set<uintptr_t> told_full;
    std::map<std::string, uint64_t> held;  // mod -> clones not served, since the last line
    std::string held_why;                  // what the last refusal of a full table added
};
State& state() {
    static auto* s = new State;  // the hooks outlive static destruction
    return *s;
}

KilnStr ks(const char* s) { return {s, std::strlen(s)}; }

// ---- the player's switch ----------------------------------------------------------------------------------------------------
std::string folder(int kind) {
    char b[1024];
    size_t n = 0;
    if (!g_api->path || g_api->path(kind, b, sizeof b, &n) != KILN_OK || !n || n >= sizeof b) return {};
    return std::string(b, n);
}

fs::path utf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

bool read_text_file(const std::string& path, std::string* out) {
    std::ifstream f(utf8(path), std::ios::binary);
    if (!f) return false;
    out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

// kiln/config/content.json {"expandedRoom": false}. Missing or broken: on, and a broken file says so.
bool read_switch() {
    const std::string dir = folder(KILN_PATH_CONFIG);
    std::string text;
    if (dir.empty() || !read_text_file(dir + "\\content.json", &text)) return true;
    const json j = json::parse(text, nullptr, false, true);
    if (j.is_discarded() || !j.is_object()) {
        LOGW("gamedata: kiln/config/content.json is not valid JSON: using the defaults");
        return true;
    }
    const auto it = j.find("expandedRoom");
    return it == j.end() || !it->is_boolean() || it->get<bool>();
}

// ---- the capability row ---------------------------------------------------------------------------------------------------
void report(uint32_t reason, const std::string& text) {
    const auto* caps = static_cast<const KilnCapsApi*>(g_api->service(ks(KILN_CAPS_SERVICE), KILN_CAPS_VERSION));
    if (!caps || caps->header.size < offsetof(KilnCapsApi, report) + sizeof(caps->report) || !caps->report) return;
    caps->report(g_owner, ks(kRow), reason == KILN_CAP_REASON_NONE ? KILN_CAP_AVAILABLE : KILN_CAP_UNAVAILABLE, reason,
                 KilnStr{text.data(), text.size()});
}

std::string row_text() {
    const State& s = state();
    const std::string grows = "a world's template table grows when mods need more places than the game's " + std::to_string(s.layout.inline_cap);
    return s.map_grows ? grows + " (up to " + std::to_string(kMostPlaces) + ")"
                       : grows + ", as far as the template map the game made has room: how the game makes that one bigger was not found on this game build";
}

// ---- growing ----------------------------------------------------------------------------------------------------------------
bool grow_map(uintptr_t map, uint64_t slots) {
    const auto grown = gf::gamedata::templateMapGrow::call(g_owner, reinterpret_cast<void*>(map), slots);
    return grown.ok() && grown.value != 0;
}

// More places for the world's table (Manager::grow). *why: what the line about a full table adds, when it does not grow. A world
// whose growth failed keeps what it has: it is not tried again for the next template.
Growth grow_now(uintptr_t storage, bool quiet, std::string* why) {
    State& s = state();
    if (!s.manager || !s.off.empty()) {
        *why = "; the larger table is off: " + s.off;
        return Growth::Refused;
    }
    {
        std::lock_guard lock(s.mu);
        if (const auto it = s.refused.find(storage); it != s.refused.end()) {
            *why = it->second;
            return Growth::Refused;
        }
    }
    const Outcome o = s.manager->grow(storage, quiet);
    if (o.growth == Growth::Refused) {
        *why = o.bound ? "; " + o.why : "; it did not grow: " + o.why;
        if (o.bound) return o.growth;
        {
            std::lock_guard lock(s.mu);
            s.refused[storage] = *why, s.row_faulted = true;
        }
        report(KILN_CAP_REASON_FAULTED, o.why);
        return o.growth;
    }
    if (o.growth == Growth::Later) return o.growth;
    bool works_again = false;  // the row told of a world that is gone
    {
        std::lock_guard lock(s.mu);
        if (s.refused.empty()) works_again = std::exchange(s.row_faulted, false);
    }
    if (works_again) report(KILN_CAP_REASON_NONE, row_text());
    LOGI("gamedata: a world's template table grew for the mods' templates: it takes %llu now (%llu without Kiln)",
         static_cast<unsigned long long>(o.places), static_cast<unsigned long long>(s.layout.inline_cap));
    return o.growth;
}

// ---- the hooks (gamedata_span_arena.cpp) ------------------------------------------------------------------------------------
// Besides Kiln, which makes room before it registers a clone, only one place of the game registers templates: the loop that
// fills a new world once, at the start of its first frame (server 0x66b900, from 0x675000 and 0x6755e0). None of the world's
// programs has run yet, so its map may move too.
bool on_before_register(uintptr_t holder, uintptr_t guid_ptr) {
    State& s = state();
    Manager* m = s.manager;
    if (!m || !holder) return false;
    uintptr_t storage = 0;
    uint64_t count = 0, cap = 0;
    if (!rdv(holder, storage) || !storage) return false;
    const uintptr_t table = storage + static_cast<uintptr_t>(s.layout.tmpl_array);
    if (!rdv(table + static_cast<uintptr_t>(s.layout.count), count) || !rdv(table + static_cast<uintptr_t>(s.layout.cap), cap) || !cap ||
        count < cap)
        return false;
    try {
        Guid guid;
        if (!guid_ptr || !rd(guid_ptr, guid.data(), guid.size()) || !m->full_for(storage, guid)) return false;
        std::string why;
        if (grow_now(storage, true, &why) == Growth::Grown) return false;
        bool tell = false;
        {
            std::lock_guard lock(s.mu);
            tell = s.told_full.insert(storage).second;
        }
        if (tell)
            // the game's own come first in the list its loop walks (kiln.assets appends): what is past the table is mods'
            LOGW("gamedata: the world's template table is full (%llu of %llu): the mod templates past it are left out, the first %s%s",
                 static_cast<unsigned long long>(count), static_cast<unsigned long long>(cap), guid_text(guid.data()).c_str(), why.c_str());
    } catch (...) {  // no memory: the game's function must not run on a full table all the same
    }
    return true;
}

bool on_before_destroy(uintptr_t table) {
    State& s = state();
    Manager* m = s.manager;
    if (!m) return true;
    if (table >= static_cast<uintptr_t>(s.layout.tmpl_array)) {
        const uintptr_t storage = table - static_cast<uintptr_t>(s.layout.tmpl_array);
        std::lock_guard lock(s.mu);
        s.told_full.erase(storage);
        s.refused.erase(storage);
    }
    if (m->before_destroy(table)) return true;
    LOGE("gamedata: the game's own template table could not be put back: the world's template storage is not destroyed "
         "(its memory stays until the game closes)");
    return false;
}

// ---- what the clones ask ----------------------------------------------------------------------------------------------------
bool on_holds(uintptr_t storage, const uint8_t* guid) {
    Manager* m = state().manager;
    if (!m) return false;
    Guid g;
    std::memcpy(g.data(), guid, g.size());
    return m->holds(storage, g);
}

Growth on_grow(uintptr_t storage, bool quiet, std::string* why) {
    const Growth g = grow_now(storage, quiet, why);
    if (g == Growth::Refused) {
        State& s = state();
        std::lock_guard lock(s.mu);
        s.held_why = *why;
    }
    return g;
}

void on_held_back(const std::string& mod) {
    State& s = state();
    std::lock_guard lock(s.mu);
    ++s.held[mod.empty() ? std::string("another mod") : mod];
}

void on_world_registered() {
    State& s = state();
    std::string who, why;
    uint64_t n = 0;
    {
        std::lock_guard lock(s.mu);
        for (const auto& [mod, count] : s.held) who += (who.empty() ? "" : ", ") + mod + " " + std::to_string(count), n += count;
        s.held.clear();
        why = s.held_why;
    }
    if (n)
        LOGW("gamedata: %llu mod templates are held back, the world's template table is full: %s%s",
             static_cast<unsigned long long>(n), who.c_str(), why.c_str());
    if (n && g_templates_refused) g_templates_refused(n, why.rfind("; ", 0) == 0 ? why.substr(2) : why);
}

bool on_larger(uintptr_t storage) {
    Manager* m = state().manager;
    return m && m->larger(storage);
}

bool on_grows(uintptr_t storage) {
    State& s = state();
    if (!s.manager || !s.off.empty()) return false;
    {
        std::lock_guard lock(s.mu);
        if (s.refused.count(storage)) return false;
    }
    return s.manager->grows(storage);
}

uint64_t on_left_in_game_block(uintptr_t storage, uintptr_t* at) {
    Manager* m = state().manager;
    return m ? m->left_in_game_block(storage, at) : 0;
}

// The sigdb values; false: one is missing.
bool read_layout(const KilnApi* api, Layout* l) {
    const struct {
        const char* name;
        int64_t* out;
    } all[] = {{"gamedata/tmpl.array", &l->tmpl_array}, {"gamedata/tmap.map", &l->map},
               {"gamedata/tarr.count", &l->count},      {"gamedata/tarr.cap", &l->cap},
               {"gamedata/tarr.grow", &l->grow},        {"gamedata/tarr.alloc", &l->alloc},
               {"gamedata/tarr.inline_buf", &l->inline_buf}, {"gamedata/tmap.slots", &l->slots},
               {"gamedata/tmap.limit", &l->limit},      {"gamedata/tmap.count", &l->map_count},
               {"gamedata/tmap.slots_abs", &l->slots_abs}, {"gamedata/tmap.count_abs", &l->count_abs},
               {"gamedata/tmpl.inline_cap", &l->inline_cap}, {"gamedata/tinfo.size", &l->record}};
    for (const auto& c : all)
        if (api->constant(ks(c.name), c.out) != KILN_OK) return false;
    return true;
}

}  // namespace

void arm(const KilnApi* api, KilnOwner owner) {
    if (!api || !api->feature || !api->constant) return;
    State& s = state();
    if (s.manager) return;
    const bool on = read_switch();
    g_expanded_room.store(on, std::memory_order_release);
    const auto off = [&](uint32_t reason, std::string why) {
        if (s.off.empty()) s.off = std::move(why), s.off_reason = reason;
    };
    Layout l;
    if (!api->feature(ks(kFeature)) || !read_layout(api, &l))
        off(KILN_CAP_REASON_SYMBOL_MISSING, "the game's template table was not found on this game build");
    else if (!l.valid())
        off(KILN_CAP_REASON_FAULTED, "the game's template table is not laid out as Kiln expects");
    else if (!span_arena::active())  // its hooks: without the teardown one a larger table crashes the game
        off(KILN_CAP_REASON_SERVICE_MISSING, "the hooks of gamedata.template_span_overflow are not in");
    const bool machinery = s.off.empty();
    if (machinery) {
        s.layout = l;
        // the map's own grow is a feature of its own: without it a world's table stops at half the map's slots
        int64_t bits_alloc = -1;
        s.map_grows = api->feature(ks(kMapFeature)) && api->constant(ks("gamedata/tmap.bits_alloc"), &bits_alloc) == KILN_OK &&
                      gf::gamedata::templateMapGrow::is_resolved();
        if (s.map_grows) s.layout.bits_alloc = bits_alloc;
        s.map_grows = s.layout.map_grows();
        s.manager = new Manager(s.layout, s.map_grows ? &grow_map : nullptr);
        const auto* caps = static_cast<const KilnCapsApi*>(api->service(ks(KILN_CAPS_SERVICE), KILN_CAPS_VERSION));
        if (caps && kiln_caps_held(caps, ks(kRow))) off(KILN_CAP_REASON_POLICY, "held by the client gate");
        if (!on) off(KILN_CAP_REASON_POLICY, "\"expandedRoom\" is false in kiln/config/content.json");
    }

    Bridge& b = bridge();
    b.held_back.store(&on_held_back, std::memory_order_release);
    b.grow.store(&on_grow, std::memory_order_release);
    b.world_registered.store(&on_world_registered, std::memory_order_release);
    if (machinery) {
        b.holds.store(&on_holds, std::memory_order_release);
        b.larger.store(&on_larger, std::memory_order_release);
        b.grows.store(&on_grows, std::memory_order_release);
        template_flags::left_in_game_block.store(&on_left_in_game_block, std::memory_order_release);
        b.before_destroy.store(&on_before_destroy, std::memory_order_release);  // the way out first
        b.before_register.store(&on_before_register, std::memory_order_release);
    }

    // The row says why it is off. kiln.log says it only when mods have more templates than fit.
    report(s.off_reason, s.off.empty() ? row_text() : s.off);
}

}  // namespace kc::gd::template_room
