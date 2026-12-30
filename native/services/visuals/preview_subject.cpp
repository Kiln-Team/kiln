// SPDX-License-Identifier: MIT
// gate: binder visuals (after preview.appearancePrefix: a mark in the records of the figure that is meant; client drawing only)
// gate: raw-function resolves return-address anchors preview/LocalAppearancePrefixRet, ui/TintingAppearancePrefixRet, ui/BarberAppearancePrefixRet and ui/CharSelAppearancePrefixRet via api->symbol
#include "preview_subject.h"

#include <atomic>
#include <cstddef>
#include <cstring>
#include <mutex>

#include "game_functions/preview.g.h"
#ifdef _WIN32
#include "kiln_call_site.hpp"
#endif
#include "seh.h"

namespace kpw {
namespace {

namespace gf = kiln::gate::functions;
using kvis::seh::guarded;

const KilnCharacterEditorApi* g_editor = nullptr;
KilnOwner g_owner = 0;
struct At {
    uint32_t stride = 0, records = 0, slot = 0;
    uintptr_t local = 0, tinting = 0, barber = 0, selection = 0;
} g_at;
uintptr_t g_game_from = 0, g_game_to = 0;  // the game's own code

std::mutex g_mu;  // the link and who uses it
gf::Subscription& g_link = *new gf::Subscription();
uint32_t g_used = 0;
std::atomic<Lost> g_lost[kUsers]{};
std::atomic<bool> g_dead{false};
std::atomic<uint32_t> g_round{0};  // of the link

KilnStr ks(const char* s) { return KilnStr{s, std::strlen(s)}; }
void lost() {
    g_dead.store(true);
    for (auto& one : g_lost)
        if (const Lost tell = one.load()) tell();
}
void link_disabled(KilnHandle) { lost(); }

// The game copies the appearance, sometimes through several buffers. Even identical outfits on the same preview
// can belong to different characters. Carry the producer through those copies in two bytes of padding after the
// last (one-byte) flag in each of six records. No setup, item, save or pointer is changed. See docs/re/bone-layer.md.
constexpr char kMark[] = "Kiln";
uint64_t encode_mark(const Subject& sub) {
    const uint16_t slot = (sub.kind == Kind::Creator || sub.kind == Kind::Selection) ? sub.slot : 0u;
    const uint64_t flags = sub.tinting ? 1u : 0u;
    return (uint64_t{g_round.load(std::memory_order_acquire)} << 32) | (flags << 24) |
           (uint64_t{static_cast<uint8_t>(sub.kind)} << 16) | uint64_t{slot};
}
uint16_t read16(const uint8_t* at) {
    uint16_t v;
    std::memcpy(&v, at, sizeof v);
    return v;
}
bool marked(const uint8_t* records) {
    return !std::memcmp(records + 5 * g_at.stride - 2, kMark, 2) && !std::memcmp(records + 6 * g_at.stride - 2, kMark + 2, 2);
}
uint64_t marker(const uint8_t* records) {
    uint64_t value = 0;
    for (unsigned i = 1; i <= 4; ++i) value = (value << 16) | read16(records + i * g_at.stride - sizeof(uint16_t));
    return value;
}
bool current(KilnCharEditorState* state) {
    *state = {};
    state->size = sizeof *state;
    return g_editor->state(state) == KILN_OK;
}

// Resolve a raw slot while filling or a copied display key while drawing. The snapshot contains no game pointers.
const KilnCharEditorSlot* selection(uint16_t key, bool by_display_id) {
    if (g_editor->header.size < sizeof(KilnCharacterEditorApi) || !g_editor->get_slots) return nullptr;
    thread_local KilnCharEditorSlot slots[KILN_CHAR_EDITOR_MAX_SLOTS]{};
    thread_local uint64_t generation = 0;
    thread_local uint32_t count = 0;
    uint64_t now = 0;
    if (g_editor->get_slots(&now, nullptr, nullptr, 0, nullptr) != KILN_OK || !now) return nullptr;
    if (generation != now) {
        if (g_editor->get_slots(&now, nullptr, slots, KILN_CHAR_EDITOR_MAX_SLOTS, &count) != KILN_OK ||
            count > KILN_CHAR_EDITOR_MAX_SLOTS) return nullptr;
        generation = now;
    }
    for (uint32_t i = 0; i < count; ++i)
        if ((by_display_id ? slots[i].display_id : slots[i].slot) == key) return &slots[i];
    return nullptr;
}

void on_prefix(gf::preview::appearancePrefix::AfterEvent& ev) {
    if (g_dead.load() || !ev.out || ev.cancelled() || ev.unwinding() || ev.caller() < g_game_from || ev.caller() >= g_game_to) return;
    KilnCharEditorState state;
    Subject sub{};
    const bool own = produced(ev.caller(), ev.out, &sub, &state);
    if (!guarded([&] {
            auto* records = static_cast<uint8_t*>(ev.out);
            // The producer can reuse a buffer without clearing its padding.
            if (!own && !marked(records)) return;
            uint64_t value = own ? encode_mark(sub) : 0;
            std::memcpy(records + 5 * g_at.stride - 2, own ? kMark : "\0\0", 2);
            std::memcpy(records + 6 * g_at.stride - 2, own ? kMark + 2 : "\0\0", 2);
            for (unsigned i = 4; i; --i, value >>= 16) {
                const auto part = static_cast<uint16_t>(value);
                std::memcpy(records + i * g_at.stride - sizeof part, &part, sizeof part);
            }
        }))
        lost();
}

bool resolve(const KilnApi* api) {
    const auto address = [api](const char* name) {
        uintptr_t at = 0;
        return api->symbol(ks(name), &at) == KILN_OK ? at : uintptr_t{};
    };
    const auto cst = [api](const char* name, uint32_t* out) {
        int64_t v = -1;
        if (api->constant(ks(name), &v) != KILN_OK || v < 0 || v > UINT32_MAX) return false;
        *out = static_cast<uint32_t>(v);
        return true;
    };
    if (!api->service || !api->symbol || !api->constant) return false;
    g_at = {};
    g_editor = static_cast<const KilnCharacterEditorApi*>(api->service(ks(KILN_CHARACTER_EDITOR_SERVICE), KILN_CHARACTER_EDITOR_VERSION));
    // Each producer is independent. Only the selection caller needs the enclosing entry layout.
    g_at.local = address("preview/LocalAppearancePrefixRet");
    g_at.tinting = address("ui/TintingAppearancePrefixRet");
    g_at.barber = address("ui/BarberAppearancePrefixRet");
    if (cst("ui/selection_preview.records", &g_at.records) && cst("ui/selection_preview.slot", &g_at.slot) &&
        uint64_t{g_at.slot} + sizeof(uint16_t) <= g_at.records)
        g_at.selection = address("ui/CharSelAppearancePrefixRet");
    uint32_t base, flag, bytes, valid;
    return g_editor && g_editor->header.size >= offsetof(KilnCharacterEditorApi, state) + sizeof g_editor->state && g_editor->state &&
           gf::preview::appearancePrefix::is_resolved() && (g_at.local || g_at.tinting || g_at.barber || g_at.selection) &&
           cst("preview/prefix.stride", &g_at.stride) && cst("preview/prefix.base", &base) && cst("preview/prefix.flag_disp", &flag) &&
           cst("preview/play.prefix_bytes", &bytes) && cst("preview/options.valid", &valid) &&
           uint64_t{base} + flag + 4 == g_at.stride && g_at.stride <= bytes / 6 && bytes <= valid;
}

}  // namespace

bool ready(const KilnApi* api, KilnOwner owner) {
    g_owner = owner;
#ifdef _WIN32
    kiln::game_image(&g_game_from, &g_game_to);
#else
    // kiln-game-value: not a game value: the host tests' stand-in for the game's code
    g_game_from = 0x1000, g_game_to = 0x2000;
#endif
    return resolve(api);
}

KilnResult use(User user, bool on, Lost tell) {
    std::lock_guard lock(g_mu);
    if (!on) {
        g_lost[user].store(nullptr);
        g_used &= ~(1u << user);
        if (g_used || !g_link) return KILN_OK;
        g_round.fetch_add(1);
        g_link.reset();
        return KILN_OK;
    }
    if (g_dead.load()) return KILN_ERR_UNAVAILABLE;
    if (!g_link) {
        g_link = gf::preview::appearancePrefix::after<&on_prefix>(g_owner, 0, 0, "visuals/PreviewSubject", &link_disabled);
        if (!g_link) return static_cast<KilnResult>(g_link.status());
    }
    g_lost[user].store(tell);
    g_used |= 1u << user;
    return KILN_OK;
}

bool produced(uintptr_t caller, const void* records, Subject* out, KilnCharEditorState* state) {
    if (out) *out = {};
    if (!caller || !current(state)) return false;
    if (caller == g_at.local) {
        if (state->mode != KILN_CHAR_EDITOR_MODE_NONE) return false;
        if (out) *out = {Kind::Own, 0, false};
        return true;
    }
    if (g_at.tinting && caller == g_at.tinting) {
        if (state->mode != KILN_CHAR_EDITOR_MODE_NONE) return false;
        if (out) *out = {Kind::Own, 0, true};
        return true;
    }
    if (caller == g_at.barber) {
        if (state->mode != KILN_CHAR_EDITOR_MODE_BARBER) return false;
        if (out) *out = {Kind::Barber, 0, false};
        return true;
    }
    if (caller != g_at.selection || !records) return false;
    uint16_t slot = 0;
    if (!guarded([&] { slot = read16(static_cast<const uint8_t*>(records) - g_at.records + g_at.slot); })) return false;
    if (state->mode == KILN_CHAR_EDITOR_MODE_CREATOR && state->slot != UINT16_MAX && slot == state->slot) {
        if (out) *out = {Kind::Creator, slot, false};
        return true;
    }
    // Every other save slot in ui/CharacterSelectionPreviews gets its own Selection subject.
    if (state->mode == KILN_CHAR_EDITOR_MODE_BARBER) return false;
    const auto* row = selection(slot, false);
    if (!row) return false;
    if (out) *out = {Kind::Selection, static_cast<uint16_t>(row->display_id), false};
    return true;
}

bool shows(const void* records, Subject* out, KilnCharEditorState* state, bool* faulted) {
    if (out) *out = {};
    *faulted = false;
    if (g_dead.load() || !records || !current(state)) return false;
    bool has = false;
    uint64_t val = 0;
    *faulted = !guarded([&] {
        const auto* at = static_cast<const uint8_t*>(records);
        has = marked(at);
        if (has) val = marker(at);
    });
    if (*faulted || !has) return false;
    if (static_cast<uint32_t>(val >> 32) != g_round.load(std::memory_order_acquire)) return false;
    const auto flags = static_cast<uint8_t>((val >> 24) & 0xffu);
    const auto kind = static_cast<Kind>((val >> 16) & 0xffu);
    const auto slot = static_cast<uint16_t>(val & 0xffffu);
    switch (kind) {
        case Kind::Own:
            if (state->mode != KILN_CHAR_EDITOR_MODE_NONE || slot != 0) return false;
            break;
        case Kind::Barber:
            if (state->mode != KILN_CHAR_EDITOR_MODE_BARBER || slot != 0) return false;
            break;
        case Kind::Creator:
            if (state->mode != KILN_CHAR_EDITOR_MODE_CREATOR || state->slot == UINT16_MAX || slot != state->slot) return false;
            break;
        case Kind::Selection: {
            const auto* row = selection(slot, true);
            if (!row || state->mode == KILN_CHAR_EDITOR_MODE_BARBER) return false;
            if (state->mode == KILN_CHAR_EDITOR_MODE_CREATOR && row->slot == state->slot) return false;
            break;
        }
        default:
            return false;
    }
    if (out) *out = {kind, slot, (flags & 1u) != 0};
    return true;
}

uint32_t current_round() { return g_round.load(std::memory_order_acquire); }

}  // namespace kpw
