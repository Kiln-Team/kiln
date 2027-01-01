// SPDX-License-Identifier: MIT
// gate: binder saves (more than 8,192 different templates in one save: the map of their numbers may grow, and no container of the file gets more than its loader takes)
// gate: raw-function mid-hooks at saves/GrowTemplateMap (its first instruction) and saves/ContainerChoice (a place inside the layout of the containers)
//
// Two hooks, put in at the start, both or none (docs/kiln/services/saves.md, docs/re/saves.md; the mechanism is save_templates.h):
//  - saves/ContainerChoice (mid): a group of things whose templates no longer fit the container in use gets a new one
//  - saves/GrowTemplateMap (mid): the full map of a save's numbers may grow, as the game's other maps do
// The second without the first would end the game all the same, only later: a container's own table takes no more than the loader does, and the
// game reads address 0 for a thing whose template is not in it, before the world file is opened. So no order of events leaves a bad file. Without
// both, a save with more than 8,192 different templates ends the game before the world file is opened, as it does without Kiln.
// In a world the game's own map has room for, the second never runs and the first reads two counts and changes nothing.
#include <windows.h>

#include "save_templates.h"

#include <atomic>
#include <cstring>
#include <string>
#include <string_view>

#include "kiln_hook.hpp"
#include "save_templates_arm.h"
#include "services/kiln_caps.h"

namespace ksaves::templates {
namespace {

constexpr const char* kFeature = "saves.many_templates_layout";
constexpr const char* kRow = "saves.many_templates";

// The 8 bytes at saves/ContainerChoice: add eax,[r14]; cmp eax,100000h. Nothing jumps between them, none depends on where it stands.
// kiln-game-value: sigdb saves/ContainerChoice
constexpr uint8_t kChoice[] = {0x41, 0x03, 0x06, 0x3D, 0x00, 0x00, 0x10, 0x00};
// The first 10 bytes of saves/GrowTemplateMap: push rbp; push rdi; push r15; lea rbp,[rsp-47h].
// kiln-game-value: sigdb saves/GrowTemplateMap
constexpr uint8_t kGrow[] = {0x40, 0x55, 0x57, 0x41, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0xB9};

const KilnApi* g_api = nullptr;
KilnOwner g_owner = 0;
Layout g_l;
uint32_t g_full_bytes = 0, g_containers = 0;  // the size that makes the game start a new container, and how many a file can have
std::atomic<bool> g_grown{false};
std::atomic<uint8_t> g_refused{0};  // which reasons for a failed save were said
// The world write this thread is in: the map that grew in it (the save's own, gone when the write is over) and how many it has.
thread_local const uint8_t* tl_map = nullptr;
thread_local uint32_t tl_needed = 0;

KilnStr ks(std::string_view s) { return KilnStr{s.data(), s.size()}; }
void say(int level, std::string_view text) { g_api->log(g_owner, level, ks(text)); }

void row(uint32_t state, uint32_t reason, const std::string& text) {
    const auto* caps = static_cast<const KilnCapsApi*>(g_api->service(ks(KILN_CAPS_SERVICE), KILN_CAPS_VERSION));
    if (caps && caps->report) caps->report(g_owner, ks(kRow), state, reason, KilnStr{text.data(), text.size()});
}

bool number(const char* name, uint32_t* out) {
    int64_t v = 0;
    if (g_api->constant(ks(name), &v) != KILN_OK || v < 0 || v > 0x7FFFFFFF) return false;
    *out = static_cast<uint32_t>(v);
    return true;
}
bool address(const char* name, uintptr_t* out) { return g_api->symbol(ks(name), out) == KILN_OK && *out; }

// Empty: everything the running build needs is known. Else why not.
std::string layout(uintptr_t* grow, uintptr_t* choice) {
    if (!g_api->feature(ks(kFeature))) return "this game build's save code is another one (saves.many_templates_layout)";
    Layout l;
    const bool ok =
        number("saves/tables.map", &l.tables_map) && number("saves/tables.guids", &l.tables_guids) && number("saves/tables.room", &l.room) &&
        number("saves/number_map.limit", &l.map_limit) && number("saves/number_map.count", &l.map_count) &&
        number("saves/number_map.keys_allocator", &l.map_keys_allocator) && number("saves/number_map.values_allocator", &l.map_values_allocator) &&
        number("saves/families", &l.families) && number("saves/family.first", &l.family_first) && number("saves/family.groups", &l.family_groups) &&
        number("saves/layout.groups", &l.groups) && number("saves/layout.groups_count", &l.groups_count) &&
        number("saves/layout.groups_cap", &l.groups_cap) && number("saves/layout.groups_grow", &l.groups_grow) &&
        number("saves/group.bytes", &l.group_bytes) && number("saves/group.records", &l.group_records) && number("saves/group.count", &l.group_count) &&
        number("saves/group_record.number", &l.record_number) && number("saves/group_record.size", &l.record_size) &&
        number("saves/entity_container.used", &l.container_used) && number("saves/entity_container.slots", &l.container_slots) &&
        number("saves/entity_container.numbers", &l.container_numbers) && number("saves/entity_container.count", &l.container_count) &&
        number("saves/entity_container.templates", &l.templates) && number("saves/entity_container.bytes", &g_full_bytes) &&
        number("saves/entity_containers.max", &g_containers) && address("saves/GrowTemplateMap", grow) && address("saves/ContainerChoice", choice);
    if (!ok || !l.valid() || !g_containers) return "a place in this game build's save code is not known";
    g_l = l;
    return {};
}

std::string same_code(const KilnHooksApi* h, uintptr_t at, const uint8_t* want, size_t size) {
    uint32_t code = KILN_CODE_UNKNOWN;
    uint64_t generation = 0;
    uint8_t bytes[16]{};
    if (h->code_state(at, size, &code, &generation) != KILN_OK || code != KILN_CODE_ORIGINAL) return "another program changed the game's save code";
    if (h->read_original(at, bytes, size) != KILN_OK || std::memcmp(bytes, want, size) != 0) return "the game's save code is another one";
    return {};
}

// ---- the hooks: the game's save thread ----

bool guarded_grow(uint8_t* map) {
    __try {
        return let_grow(g_l, map);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;  // the game goes on as it would without Kiln
    }
}
// A fault may have come between two writes: the list of groups is not to be trusted then, and the save must not reach the file.
Placed guarded_choose(uint8_t* layout, uint8_t* group, const uint8_t* container) {
    __try {
        return choose(g_l, layout, group, container);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return {Choice::None, group, 0, false};
    }
}

uint32_t guarded_count(const uint8_t* map, uint32_t known) {
    __try {
        return counted(g_l, map, known);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return known;
    }
}

void KILN_CALL on_grow(KilnRegisters* r, void*) {
    if (!r || !guarded_grow(reinterpret_cast<uint8_t*>(r->rcx))) return;
    tl_map = reinterpret_cast<const uint8_t*>(r->rcx);
    tl_needed = g_l.room + 1;  // it asks for one more than it holds
    if (g_grown.exchange(true, std::memory_order_relaxed)) return;
    say(KILN_LOG_INFO, laid_out(g_l.room));
}

// rsi the layout, r8 the group, eax its size, r14 the container in use, edx how many containers there are. The game's next
// instructions add that container's size to eax, start a new one past 1 MiB, and fail the save when edx says there is none left.
void KILN_CALL on_choice(KilnRegisters* r, void*) {
    if (!r) return;
    if (tl_map) tl_needed = guarded_count(tl_map, tl_needed);  // the numbers are all given out before the containers are laid out
    const Answer a = answer(guarded_choose(reinterpret_cast<uint8_t*>(r->rsi), reinterpret_cast<uint8_t*>(r->r8), reinterpret_cast<const uint8_t*>(r->r14)),
                            static_cast<uint32_t>(r->rdx), g_containers, g_full_bytes);
    if (!a.change) return;
    r->r8 = reinterpret_cast<uintptr_t>(a.group);
    r->rax = a.bytes;
    r->rdx = a.containers;
    const auto bit = static_cast<uint8_t>(1u << static_cast<uint8_t>(a.why));
    if (a.why != Fails::No && !(g_refused.fetch_or(bit, std::memory_order_relaxed) & bit)) say(KILN_LOG_ERROR, refusal(a.why, g_containers));
}

std::string arm() {
    uintptr_t grow = 0, choice = 0;
    if (auto why = layout(&grow, &choice); !why.empty()) return why;
    const KilnHooksApi* h = kiln::hooks_v2(g_api);
    if (!h || h->header.size < offsetof(KilnHooksApi, code_state) + sizeof h->code_state || !h->code_state || !h->read_original || !h->mid2_checked || !h->revoke)
        return "kiln.hooks is older than this needs";
    if (auto why = same_code(h, choice, kChoice, sizeof kChoice); !why.empty()) return why;
    if (auto why = same_code(h, grow, kGrow, sizeof kGrow); !why.empty()) return why;
    const auto put = [&](uintptr_t at, const char* label, KilnMidFn fn, KilnHandle* out) {
        KilnHookOrder order{};
        order.size = sizeof order;
        order.label = ks(label);
        uint32_t unchecked = 0;
        return h->mid2_checked(g_owner, at, &order, fn, nullptr, out, &unchecked) == KILN_OK && *out;
    };
    KilnHandle first = 0, second = 0;
    if (!put(choice, "saves/ContainerChoice", &on_choice, &first)) return "the hook in the game's save can't be put in";
    if (!put(grow, "saves/GrowTemplateMap", &on_grow, &second)) {
        h->revoke(first);
        return "the hook in the game's save can't be put in";
    }
    return {};
}

}  // namespace

void write_begins() {
    tl_map = nullptr;
    tl_needed = 0;
}

uint32_t write_ends() {
    const uint32_t n = tl_needed;
    write_begins();
    return n;
}

void start(const KilnApi* api, KilnOwner owner) {
    g_api = api;
    g_owner = owner;
    KilnBuildInfo build{};
    build.size = sizeof build;
    const bool off = api->build_info(&build) != KILN_OK || !build.hooks_enabled;
    const std::string why = off ? "Kiln's hooks are off" : arm();
    if (why.empty()) {
        row(KILN_CAP_AVAILABLE, KILN_CAP_REASON_NONE, "a world with more than " + std::to_string(g_l.room) + " different things can be saved, in the game's own format");
        return;
    }
    row(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SYMBOL_MISSING, why);
    if (!off) say(KILN_LOG_WARN, "saves: a world can hold up to 8,192 different things here, as without Kiln: " + why);
}

}  // namespace ksaves::templates
