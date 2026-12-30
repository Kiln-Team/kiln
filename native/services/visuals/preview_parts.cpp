// SPDX-License-Identifier: MIT
// gate: binder visuals (the figure in the game's own character preview: before and after preview.appearancePrefix, which
// fills its models, before and after preview.update, which draws them, and optional modify tap preview.update.hairGradient;
// client drawing only)
// kiln.visuals preview parts (KilnVisualsFigureApi.figure / selection_figure; docs/re/building.md 3.2.5). Managed code says
// which figure or main-menu character-selection slots are up and what they wear; here it is put on:
//  - The game's 15 body slots: the call that fills the figure's records gets a registry with a copy of the character's
//    preset in it, the mod's items in place of the game's (preview_parts_core.h). A part whose model is not loaded yet keeps
//    the game's own; the models are asked for and held in the preview's update.
//  - Body tints on item tinting and main-menu selection slots, and hair/beard gradient overrides in all covered previews
//    via preview.update.hairGradient (runs before strand_figure's observer).
//  - Parts in mods' places and hidden regions: after the preview's update, by the rules of the world, on each preview's own
//    scene and pose (body_places.cpp, preview_step), isolated per preview pointer so concurrent previews (e.g. inventory
//    and local Ui.CreateCharacterPreview, or main-menu selection cards) never collide.
// Only the figure that is meant is touched: its records carry the mark of preview_subject.cpp, and are the ones Kiln filled.
// The links are in only while at least one figure wears something, and until what was on it is off again.
#include "preview_parts.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "../owner_retire.h"
#include "body_places.h"
#include "game_functions/preview.g.h"
#include "kiln_game_enum.hpp"
#include "preview_subject.h"
#ifdef _WIN32
#include "kiln_call_site.hpp"
#endif
#include "seh.h"

namespace kpp {
namespace {

namespace gf = kiln::gate::functions;
using Prefix = gf::preview::appearancePrefix::BeforeEvent;
using Update = gf::preview::update::BeforeEvent;

constexpr char kRow[] = "visuals.preview_parts";
constexpr uint32_t kSlots = kpl::kSlots;
// kiln-game-value: not a game value: room for a copy of the update's options; updates with older records of the figure before
// it counts as gone (they are filled a step before they are drawn)
constexpr uint32_t kMaxOptions = 0x1000, kMaxMisses = 3;
// kiln-game-value: not a game value: updates of any preview without one of the figure's before stale entries drop on disarm
constexpr uint64_t kQuiet = 8;
constexpr uint32_t kMaxSetup = 64;
// kiln-game-value: not a game value: Gate visits higher priorities first in taps (runs before strand_figure's -100 observer)
constexpr int32_t kGradTapPriority = 50;
constexpr uint32_t kValidSlotFlags =
    KILN_VISUALS_SLOT_SKIN_COLOR | KILN_VISUALS_SLOT_EYEBROW_COLOR | KILN_VISUALS_SLOT_EYE_COLOR |
    KILN_VISUALS_SLOT_HAIR_GRADIENT | KILN_VISUALS_SLOT_BEARD_GRADIENT | KILN_VISUALS_SLOT_BASE_PRESET;

const KilnApi* g_api = nullptr;
KilnOwner g_owner = 0;
const KilnCapsApi* g_caps = nullptr;
Knows g_knows{};
Layout g_l;
struct At {
    uint32_t selections = 0, selection_stride = 0;
    uint32_t valid = 0, hide = 0, blend = 0, hair_color = 0, beard_color = 0, turn = 0;  // in the options
    uint32_t handles = 0, models = 0, stride = 0, pose = 0, scene = 0, gradients = 0;     // in the preview
} g_at;
uintptr_t g_game_from = 0, g_game_to = 0;
std::atomic<bool> g_can{false};

struct SubjectKey {
    kpw::Kind kind = kpw::Kind::None;
    uint16_t slot = 0;
    auto operator<=>(const SubjectKey&) const = default;
};

struct Figure {
    uint32_t kind = KILN_VISUALS_FIGURE_NONE, entity = 0, list = 0, save_slot = 0;
    uint64_t sequence = 0;
    bool rows = false;
    Outfit outfit{};
    bool operator==(const Figure&) const = default;
};

struct SelectionSlot {
    KilnOwner owner = 0;
    uint32_t flags = 0;
    uint32_t list = 0;
    uint64_t sequence = 0;
    uint64_t revision = 0;
    uint32_t preset_id = 0;
    uint32_t colors[3]{};        // skin, eyebrow, eye (0xAABBGGRR)
    uint32_t hair_color_id = 0;  // ColorPresetId
    uint32_t beard_color_id = 0;
    Outfit outfit{};
    bool has_outfit() const {
        for (const Worn& w : outfit)
            if (w.set) return true;
        return false;
    }
    bool active() const { return flags != 0 || list != 0 || has_outfit(); }
    bool same_content(const SelectionSlot& o) const {
        return owner == o.owner && flags == o.flags && list == o.list && sequence == o.sequence &&
               preset_id == o.preset_id && std::memcmp(colors, o.colors, sizeof colors) == 0 &&
               hair_color_id == o.hair_color_id && beard_color_id == o.beard_color_id &&
               std::equal(std::begin(outfit), std::end(outfit), std::begin(o.outfit));
    }
};

std::mutex g_mu;  // everything down to g_arm_mu; never held over the game or g_knows calls
KilnOwner g_figure_owner = 0;
Figure g_figure;
uint64_t g_next_rev = 0;
uint64_t g_figure_rev = 0;
std::map<uint16_t, SelectionSlot>& g_selection = *new std::map<uint16_t, SelectionSlot>();

struct Filled {  // by the last call for one SubjectKey
    bool there = false;
    uint8_t models[kSlots][16]{};
    uint32_t worn_hide = 0;
    kpl::PreviewItems items{};
};
// Allocate entries in the setters. The render and UI hooks only update existing storage.
std::map<SubjectKey, Filled>& g_filled = *new std::map<SubjectKey, Filled>();

std::mutex g_loads_mu;  // taken before body_places' lock
Loads& g_loads = *new Loads();
// Each live preview that shows a Kiln figure (isolated per preview pointer for concurrent previews).
struct Shown {
    SubjectKey key{};
    uint64_t revision = 0;
    uint32_t misses = 0;
    uint64_t seen = 0;  // the update it was last seen in
    bool dropping = false;
    kpl::PreviewMasks masks{};
};
std::mutex g_shown_mu;
uint64_t g_updates = 0;  // of game and local UI previews, while the link is in
using ShownList = std::vector<std::pair<const uint8_t*, Shown>>;
ShownList& g_shown = *new ShownList();
auto shown_for(const uint8_t* preview) {
    return std::find_if(g_shown.begin(), g_shown.end(), [preview](const auto& row) { return row.first == preview; });
}

std::mutex g_arm_mu;
gf::Subscription& g_prefix_before = *new gf::Subscription();
gf::Subscription& g_prefix_after = *new gf::Subscription();
gf::Subscription& g_update_before = *new gf::Subscription();
gf::Subscription& g_update_after = *new gf::Subscription();
gf::Subscription& g_grad_tap = *new gf::Subscription();
std::atomic<bool> g_on{false};
std::atomic<bool> g_fault_cleanup{false}, g_update_lost{false}, g_grad_tap_faulted{false};
bool g_said = false;

struct Call {
    bool active = false;
    SubjectKey key{};
    uint64_t revision = 0;
    uint32_t list = 0;
    uint32_t color_mask = 0;
    uint32_t colors[3]{};
    uint32_t override_preset = 0;
    Outfit outfit{};
    uint32_t setup_beard_was = 0, setup_hair_was = 0;
    alignas(16) uint8_t setup[kMaxSetup]{};
    Table table;
    uint32_t preset = 0;
    const void* registry = nullptr;
};
thread_local Call t_call;
struct Drawing {
    const uint8_t* preview = nullptr;
    SubjectKey key{};
    uint64_t revision = 0;
    uint32_t hide = 0, blend = 0;  // as the game asked for them
    const uint8_t* grad_preview = nullptr;
    uint32_t grad_hair_tex = 0, grad_beard_tex = 0;
    uint32_t grad_hair_id = 0, grad_beard_id = 0;
    alignas(16) uint8_t options[kMaxOptions];
};
thread_local Drawing t_draw;

KilnStr ks(const char* s) { return KilnStr{s, std::strlen(s)}; }
void say(int level, const std::string& text) {
    if (g_api && g_api->log) g_api->log(g_owner, level, KilnStr{text.data(), text.size()});
}
void report(uint32_t state, uint32_t reason, const std::string& text) {
    if (g_caps && g_caps->report) g_caps->report(g_owner, ks(kRow), state, reason, KilnStr{text.data(), text.size()});
}
void fail(const std::string& why) {
    g_on.store(false, std::memory_order_release);
    if (!g_can.exchange(false)) return;
    g_fault_cleanup.store(true);
    say(KILN_LOG_WARN, std::string("visuals: ") + kRow + " is off here: " + why);
    report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_FAULTED, why);
}
void faulted() { fail("a link faulted; the character preview shows the game's body"); }
void link_disabled(KilnHandle) { faulted(); }
void update_disabled(KilnHandle) {
    g_update_lost.store(true);
    faulted();
}
void grad_tap_disabled(KilnHandle) { g_grad_tap_faulted.store(true, std::memory_order_release); }

bool copy(uintptr_t at, void* out, size_t bytes) { return kvis::seh::copy_in(at, out, bytes); }
template <class T>
bool read(uintptr_t at, T* out) {
    return copy(at, out, sizeof *out);
}

// Whether the figure managed code told of is the one the game has open now.
bool of(const Figure& f, const KilnCharEditorState& now) {
    if (now.mode == KILN_CHAR_EDITOR_MODE_NONE) return f.kind == KILN_VISUALS_FIGURE_OWN;
    if (f.kind != KILN_VISUALS_FIGURE_EDITOR) return false;
    return now.mode == KILN_CHAR_EDITOR_MODE_BARBER ? f.save_slot == KILN_VISUALS_FIGURE_BARBER : f.save_slot == now.slot;
}

// Caller holds g_mu.
bool subject_matches_revision_locked(const SubjectKey& key, uint64_t rev) {
    if (key.kind == kpw::Kind::Selection) {
        const auto it = g_selection.find(key.slot);
        return it != g_selection.end() && it->second.revision == rev;
    }
    return g_figure.kind != KILN_VISUALS_FIGURE_NONE && g_figure_rev == rev;
}

// ---- the figure's records ----
void on_prefix(Prefix& ev) {
    t_call.active = false;
    if (!g_on.load(std::memory_order_acquire) || !ev.out || !ev.characterSetup || !ev.selections || !ev.presetRegistry || !ev.itemRegistry)
        return;
    KilnCharEditorState state{};
    kpw::Subject sub{};
    if (!kpw::produced(ev.caller(), ev.out, &sub, &state)) return;

    Call& c = t_call;
    c.key = {sub.kind, sub.slot};
    c.color_mask = 0;
    std::memset(c.colors, 0, sizeof c.colors);
    c.override_preset = 0;
    for (Worn& w : c.outfit) w = {};

    bool use_entity = false;
    uint32_t entity = 0;
    if (sub.kind == kpw::Kind::Selection) {
        std::lock_guard lock(g_mu);
        const auto it = g_selection.find(sub.slot);
        if (it == g_selection.end()) return;
        const SelectionSlot& s = it->second;
        c.revision = s.revision;
        c.list = s.list;
        c.color_mask = s.flags & (KILN_VISUALS_SLOT_SKIN_COLOR | KILN_VISUALS_SLOT_EYEBROW_COLOR | KILN_VISUALS_SLOT_EYE_COLOR);
        std::memcpy(c.colors, s.colors, sizeof c.colors);
        c.override_preset = (s.flags & KILN_VISUALS_SLOT_BASE_PRESET) ? s.preset_id : 0u;
        std::memcpy(c.outfit, s.outfit, sizeof c.outfit);
    } else {
        Figure f;
        {
            std::lock_guard lock(g_mu);
            f = g_figure;
            c.revision = g_figure_rev;
        }
        if (f.kind == KILN_VISUALS_FIGURE_NONE || !of(f, state)) return;
        c.list = f.list;
        if (f.rows) {
            std::memcpy(c.outfit, f.outfit, sizeof c.outfit);
        } else if (f.entity) {
            use_entity = true;
            entity = f.entity;
        }
    }

    if (use_entity) {
        (void)g_knows.worn(entity, c.outfit);
        if (sub.kind == kpw::Kind::Own && sub.tinting && g_knows.body_colors) {
            const BodyColors bc = g_knows.body_colors(entity);
            c.color_mask = bc.mask & 7u;
            std::memcpy(c.colors, bc.color, sizeof c.colors);
        }
    }
    if (!copy(reinterpret_cast<uintptr_t>(ev.characterSetup), c.setup, g_l.setup_bytes)) return;
    for (Worn& w : c.outfit)
        if (w.set && w.item && !g_knows.there(w.item, ev.itemRegistry)) w = {};  // the game's part, as in the world

    const uint32_t orig_preset = u32(c.setup + g_l.setup_preset);
    c.preset = orig_preset;
    c.registry = ev.presetRegistry;
    bool filled_table = false;
    if (c.override_preset && c.override_preset != orig_preset) {
        if (c.table.fill(g_l, c.registry, c.override_preset, &copy)) {
            c.preset = c.override_preset;
            put(c.setup + g_l.setup_preset, c.preset);
            filled_table = true;
        }
    }
    if (!filled_table && !c.table.fill(g_l, c.registry, c.preset, &copy)) return;
    c.setup_hair_was = u32(c.setup + g_l.setup_hair);
    c.setup_beard_was = u32(c.setup + g_l.setup_beard);
    for (uint32_t s = 0; s < kBodySlots; ++s) c.table.wear(g_l, c.setup, s, c.outfit[s]);
    ev.presetRegistry = c.table.registry;
    ev.characterSetup = c.setup;
    c.active = true;
}

void on_prefix_done(gf::preview::appearancePrefix::AfterEvent& ev) {
    Call& c = t_call;
    if (!c.active) return;
    c.active = false;
    if (ev.unwinding() || ev.cancelled() || !ev.out) return;
    // kiln-game-value: not a game value: room for a copy of the records (resolve() refuses a larger stride)
    alignas(16) uint8_t records[kSlots * 0x100];
    const size_t bytes = size_t{g_l.slots} * g_l.stride;
    const auto out = reinterpret_cast<uintptr_t>(ev.out);
    if (bytes > sizeof records || !copy(out, records, bytes)) return;

    const auto still_current = [&]() -> bool {
        if (!g_on.load(std::memory_order_acquire)) return false;
        std::lock_guard lock(g_mu);
        return subject_matches_revision_locked(c.key, c.revision);
    };

    uint32_t held = 0;
    {
        std::lock_guard lock(g_loads_mu);
        if (!still_current()) return;
        for (uint32_t s = 0; s < kBodySlots; ++s) {
            if (s == g_l.eyebrow || !c.outfit[s].set || !c.outfit[s].item) continue;
            const Guid model = guid_of(records, g_l, s);
            if (!model.zero() && !g_loads.want(model)) held |= 1u << s;
        }
    }
    if (held) {  // the same call once more, with the game's part where a mod's isn't loaded
        if (!c.table.fill(g_l, c.registry, c.preset, &copy)) return;
        put(c.setup + g_l.setup_hair, c.setup_hair_was);
        put(c.setup + g_l.setup_beard, c.setup_beard_was);
        for (uint32_t s = 0; s < kBodySlots; ++s)
            if (!(held >> s & 1u)) c.table.wear(g_l, c.setup, s, c.outfit[s]);
        const auto again = gf::preview::appearancePrefix::call_unhooked(g_owner, ev.out, ev.outMask, c.setup, ev.selections,
                                                                        ev.itemRegistry, c.table.registry);
        if (!again.ok()) return fail("the preview's records could not be filled again");
        if (!copy(out, records, bytes)) return;
    }

    // What everything worn hides, the way the world adds it up.
    uint32_t hide = 0;
    for (uint32_t s = 0; s < kSlots; ++s) {
        uint32_t item = 0;
        if (s >= kBodySlots)
            (void)read(reinterpret_cast<uintptr_t>(ev.selections) + size_t{s} * g_at.selection_stride + g_at.selections, &item);
        else if (s == g_l.hair)
            item = u32(c.setup + g_l.setup_hair);
        else if (s == g_l.beard)
            item = u32(c.setup + g_l.setup_beard);
        else if (const uint8_t* at = item_of(c.table.preset, g_l, s))
            item = u32(at);  // hair and beard always come from the supplied setup, even when hidden
        if (item) hide |= g_knows.hides(item, ev.itemRegistry);
    }
    uint32_t blend = 0;
    if (ev.outMask) (void)read(reinterpret_cast<uintptr_t>(ev.outMask), &blend);
    bool dirty = false;
    // The eyebrows are the one slot the game leaves out here.
    if (const Worn& w = c.outfit[g_l.eyebrow]; w.set && w.item && w.when_empty) {
        uint8_t model[16]{};
        const uint32_t own = g_knows.hides(w.item, ev.itemRegistry);
        if (!(hide >> g_l.eyebrow & 1u) && kpl::preview_model(ev.itemRegistry, w.item, blend, model)) {
            bool loaded = false;
            {
                std::lock_guard lock(g_loads_mu);
                if (!still_current()) return;
                loaded = g_loads.want(Guid::of(model));
            }
            if (loaded) {
                draw_eyebrow(records, g_l, Guid::of(model));
                hide_slots(records, g_l, own);
                hide |= own;
                dirty = true;
            }
        }
    }
    // Body tints for main-menu selection slots and item tinting (where ResolveEquipmentVisuals never runs).
    if (c.color_mask) {
        for (uint32_t s = 0; s < kBodySlots; ++s) {
            if (guid_of(records, g_l, s).zero()) continue;
            uint8_t* r = records + size_t{s} * g_l.stride;
            if (!r[g_l.colored]) continue;
            for (int i = 0; i < 3; ++i)
                if ((c.color_mask >> i) & 1u) put(r + g_l.color[i], c.colors[i]);
            dirty = true;
        }
    }
    if (dirty && !kvis::seh::copy_out(out, records, bytes)) return;

    thread_local kpl::PreviewItems items{};
    kpl::preview_items(ev.itemRegistry, c.list, blend, items);
    std::lock_guard lock(g_mu);
    if (!g_on.load() || !subject_matches_revision_locked(c.key, c.revision)) return;
    const auto filled = g_filled.find(c.key);
    if (filled == g_filled.end()) return;
    Filled& fl = filled->second;
    fl.there = true;
    fl.worn_hide = hide;
    fl.items.copy_from(items);
    for (uint32_t s = 0; s < kSlots; ++s) guid_of(records, g_l, s).put(fl.models[s]);
}

// ---- the figure's update ----
bool same_records(const uint8_t* options, const Filled& filled) {
    if (!filled.there) return false;
    for (uint32_t s = 0; s < kSlots; ++s)
        if (std::memcmp(options + size_t{s} * g_l.stride + g_l.guid, filled.models[s], 16) != 0) return false;
    return true;
}

// Only borrow a scene from the current Update. Even the last page's RenderScene may already be gone.
// Caller holds g_shown_mu.
bool take_off_locked(const uint8_t* preview, const void* scene, bool replacing = false) {
    if (!preview) {
        std::lock_guard loads(g_loads_mu);
        return kpl::preview_drop(nullptr, scene, g_loads, replacing);
    }
    const auto it = shown_for(preview);
    const bool drop_shared_loads = g_shown.size() <= 1;
    if (drop_shared_loads) {
        std::lock_guard loads(g_loads_mu);
        if (!kpl::preview_drop(preview, scene, g_loads, replacing)) {
            if (it != g_shown.end()) it->second.dropping = true;
            return false;
        }
    } else {
        Loads unused;
        if (!kpl::preview_drop(preview, scene, unused, replacing)) {
            if (it != g_shown.end()) it->second.dropping = true;
            return false;
        }
    }
    if (it != g_shown.end()) g_shown.erase(it);
    return true;
}

void on_hair_gradient_modify(gf::preview::update::tap_hairGradient::ModifyEvent& ev) {
    if (!t_draw.grad_preview || ev.context != t_draw.grad_preview || g_grad_tap_faulted.load(std::memory_order_relaxed)) return;
    if (ev.slot == g_l.hair && t_draw.grad_hair_tex) ev.texture = t_draw.grad_hair_tex;
    else if (ev.slot == g_l.beard && t_draw.grad_beard_tex) ev.texture = t_draw.grad_beard_tex;
}

void on_update(Update& ev) {
    Drawing& d = t_draw;
    d.preview = nullptr;
    d.grad_preview = nullptr;
    d.grad_hair_tex = 0;
    d.grad_beard_tex = 0;
    d.grad_hair_id = 0;
    d.grad_beard_id = 0;
    if (!ev.preview || !ev.options) return;
    const bool in_game = ev.caller() >= g_game_from && ev.caller() < g_game_to;
    const auto options = reinterpret_cast<uintptr_t>(ev.options);
    const auto* preview = static_cast<const uint8_t*>(ev.preview);
    uint8_t valid = 0;
    if (!read(options + g_at.valid, &valid)) return;
    const void* scene = nullptr;
    (void)read(reinterpret_cast<uintptr_t>(preview) + g_at.scene, &scene);

    std::lock_guard shown(g_shown_mu);
    auto it = shown_for(preview);
    bool mine = it != g_shown.end();
    if (mine && it->second.dropping) {
        if (!take_off_locked(preview, scene)) return;
        it = g_shown.end();
        mine = false;
    }
    ++g_updates;
    const bool on = g_on.load(std::memory_order_acquire);
    if (!valid || !on) {  // the game empties the preview, or nothing is worn any more
        if (mine) take_off_locked(preview, scene);
        if (in_game && !on) {
            for (size_t i = g_shown.size(); i-- > 0;)
                if (g_updates - g_shown[i].second.seen >= kQuiet) take_off_locked(g_shown[i].first, scene);
            if (g_shown.empty()) {
                std::unique_lock loads(g_loads_mu);
                const bool any = g_loads.any();
                loads.unlock();
                if (any) take_off_locked(nullptr, scene);
            }
        }
        return;
    }
    if (!copy(options, d.options, g_at.valid + 1)) return;
    d.hide = u32(d.options + g_at.hide);
    d.blend = u32(d.options + g_at.blend);
    KilnCharEditorState state{};
    kpw::Subject sub{};
    bool fault = false;
    const bool subject = kpw::shows(d.options, &sub, &state, &fault);
    if (fault) {
        fail("reading the preview subject marker faulted");
        return;
    }
    // Accept all game previews, and local Ui.CreateCharacterPreview (caller outside game image carrying a valid Own mark).
    // Ui.CreateEntityPreview calls AppearancePrefix from kiln.ui so it is unmarked and ignored here.
    if (!in_game && (!subject || sub.kind != kpw::Kind::Own)) {
        if (mine) take_off_locked(preview, scene);
        return;
    }

    const SubjectKey key{sub.kind, sub.slot};
    bool meant = false, same = false;
    uint64_t rev = 0;
    uint32_t hair_id = 0, beard_id = 0;
    uint32_t own_entity = 0;
    {
        std::lock_guard lock(g_mu);
        if (subject && sub.kind == kpw::Kind::Selection) {
            if (const auto sit = g_selection.find(sub.slot); sit != g_selection.end()) {
                meant = true;
                rev = sit->second.revision;
                if (sit->second.flags & KILN_VISUALS_SLOT_HAIR_GRADIENT) hair_id = sit->second.hair_color_id;
                if (sit->second.flags & KILN_VISUALS_SLOT_BEARD_GRADIENT) beard_id = sit->second.beard_color_id;
            }
        } else if (subject && g_figure.kind != KILN_VISUALS_FIGURE_NONE && of(g_figure, state)) {
            meant = true;
            rev = g_figure_rev;
            if (sub.kind == kpw::Kind::Own && !g_figure.rows && g_figure.entity) own_entity = g_figure.entity;
        }
        if (meant) {
            const auto fit = g_filled.find(key);
            same = fit != g_filled.end() && same_records(d.options, fit->second);
        }
    }
    if (!meant) {  // somebody else's figure, also one that looks the same
        if (mine) take_off_locked(preview, scene);
        return;
    }

    if (own_entity && g_knows.hair_gradient) {
        hair_id = g_knows.hair_gradient(own_entity, false);
        beard_id = g_knows.hair_gradient(own_entity, true);
    }
    if (hair_id || beard_id) {
        const void* gradients = nullptr;
        if (read(reinterpret_cast<uintptr_t>(preview) + g_at.gradients, &gradients) && gradients) {
            d.grad_hair_tex = hair_id ? kpl::preview_gradient(gradients, hair_id) : 0u;
            d.grad_beard_tex = beard_id ? kpl::preview_gradient(gradients, beard_id) : 0u;
            if (d.grad_hair_tex || d.grad_beard_tex) d.grad_preview = preview;
            d.grad_hair_id = hair_id;
            d.grad_beard_id = beard_id;
        }
    }

    d.key = key;
    d.revision = rev;
    if (mine && (it->second.revision != rev || it->second.key != key)) {
        if (!take_off_locked(preview, scene, same)) return;
        it = g_shown.end();
        mine = false;
    }
    if (!same) {  // the figure's records of a step before
        if (mine) {
            if (++it->second.misses >= kMaxMisses) take_off_locked(preview, scene);
            else d.preview = preview;
        }
        return;
    }
    if (!mine) {
        // A page can disappear without one last Update. At the scene limit retire the least recently seen
        // entry using only the current scene, as on disarm. Never dereference an old preview pointer.
        if (g_shown.size() >= KILN_CHAR_EDITOR_MAX_SLOTS) {
            const auto oldest = std::min_element(g_shown.begin(), g_shown.end(), [](const auto& a, const auto& b) {
                return a.second.seen < b.second.seen;
            });
            if (!take_off_locked(oldest->first, scene)) return;
        }
        g_shown.emplace_back(preview, Shown{key, rev, 0, g_updates, false, {}});
        it = std::prev(g_shown.end());
    }
    it->second.misses = 0;
    it->second.seen = g_updates;
    const kpl::PreviewMasks masks = it->second.masks;
    d.preview = preview;
    if (!(masks.hides | masks.fits)) return;
    put(d.options + g_at.hide, d.hide | masks.hides);
    put(d.options + g_at.blend, d.blend | masks.fits);
    ev.options = d.options;
}

void on_updated(gf::preview::update::AfterEvent& ev) {
    Drawing& d = t_draw;
    const uint8_t* preview = d.preview;
    const uint32_t hair_id = d.grad_hair_id, beard_id = d.grad_beard_id;
    d.preview = nullptr;
    d.grad_preview = nullptr;
    d.grad_hair_tex = 0;
    d.grad_beard_tex = 0;
    d.grad_hair_id = 0;
    d.grad_beard_id = 0;
    if (!preview || ev.cancelled() || ev.unwinding() || !g_on.load(std::memory_order_acquire)) return;
    const auto at = reinterpret_cast<uintptr_t>(preview);
    std::lock_guard shown(g_shown_mu);
    const auto sit = shown_for(preview);
    if (sit == g_shown.end() || sit->second.revision != d.revision || sit->second.key != d.key || sit->second.dropping) return;
    kpl::PreviewFigure f;
    f.preview = preview;
    {
        std::lock_guard lock(g_mu);
        if (!g_on.load() || !subject_matches_revision_locked(d.key, d.revision)) return;
        if (d.key.kind == kpw::Kind::Selection) {
            const auto sel = g_selection.find(d.key.slot);
            if (sel == g_selection.end()) return;
            f.list = sel->second.list;
            f.sequence = sel->second.sequence;
        } else {
            f.list = g_figure.list;
            f.sequence = g_figure.sequence;
        }
        const auto fit = g_filled.find(d.key);
        if (fit != g_filled.end()) {
            f.worn_hide = fit->second.worn_hide;
            if (fit->second.items.count) {
                thread_local kpl::PreviewItems items{};
                items.copy_from(fit->second.items);
                f.items = &items;
            }
        }
    }
    const void* gradients = nullptr;
    if (!read(at + g_at.scene, &f.scene) || !read(at + g_at.pose, &f.pose) || !read(at + g_at.gradients, &gradients)) return;
    for (uint32_t s = 0; s < kSlots; ++s)
        if (!read(at + g_at.handles + size_t{s} * g_at.stride, &f.handles[s]) ||
            !read(at + g_at.models + size_t{s} * g_at.stride, &f.models[s]))
            return;
    f.hide = sit->second.misses ? kpl::kAllHidden : d.hide;
    f.blend = d.blend;
    for (uint32_t s = 0; s < kBodySlots; ++s) {
        const uint8_t* r = d.options + size_t{s} * g_l.stride;
        if (!r[g_l.colored]) continue;
        for (int i = 0; i < 3; ++i) f.colors[i] = u32(r + g_l.color[i]);
        break;
    }
    f.hair_gradient = kpl::preview_gradient(gradients, hair_id ? hair_id : u32(d.options + g_at.hair_color));
    f.beard_gradient = kpl::preview_gradient(gradients, beard_id ? beard_id : u32(d.options + g_at.beard_color));
    // The game stands the figure in the middle and turns it about its own axis (building.md 3.2.5).
    alignas(16) kpl::Transform where;
    float turn = 0;
    std::memcpy(&turn, d.options + g_at.turn, sizeof turn);
    where.turn = {0, std::sin(-turn * .5f), 0, std::cos(-turn * .5f)};
    f.transform = &where;
    kpl::PreviewMasks masks;
    {
        std::lock_guard loads(g_loads_mu);
        if (!kpl::preview_step(f, g_loads, &masks)) masks = {};
    }
    if (sit->second.revision == d.revision && sit->second.key == d.key) sit->second.masks = masks;
}

// ---- in and out ----
struct Need {
    bool active = false;
    bool hair_grad = false;
};

Need compute_need() {
    Figure f;
    bool has_sel = false, sel_grad = false;
    {
        std::lock_guard lock(g_mu);
        f = g_figure;
        has_sel = !g_selection.empty();
        for (const auto& [_, s] : g_selection)
            if (s.flags & (KILN_VISUALS_SLOT_HAIR_GRADIENT | KILN_VISUALS_SLOT_BEARD_GRADIENT)) sel_grad = true;
    }
    Need n{has_sel, sel_grad};
    if (f.kind == KILN_VISUALS_FIGURE_NONE) return n;
    if (kpl::preview_worn(f.list)) n.active = true;
    Outfit worn{};
    if (!f.rows && f.entity) (void)g_knows.worn(f.entity, worn);
    const Outfit& all = f.rows ? f.outfit : worn;
    for (const Worn& w : all)
        if (w.set) n.active = true;
    if (!f.rows && f.entity && f.kind == KILN_VISUALS_FIGURE_OWN) {
        if (g_knows.body_colors && g_knows.body_colors(f.entity).mask != 0) n.active = true;
        if (g_knows.hair_gradient && (g_knows.hair_gradient(f.entity, false) || g_knows.hair_gradient(f.entity, true))) {
            n.active = true;
            n.hair_grad = true;
        }
    }
    return n;
}

bool anything_left() {
    {
        std::lock_guard shown(g_shown_mu);
        if (!g_shown.empty()) return true;
    }
    std::lock_guard loads(g_loads_mu);
    return g_loads.any();
}

void out_locked() {
    if (g_on.exchange(false)) {
        std::lock_guard lock(g_mu);
        g_figure_rev = ++g_next_rev;
    }
    g_grad_tap.reset();
    g_prefix_before.reset();
    g_prefix_after.reset();
    (void)kpw::use(kpw::kParts, false, nullptr);
}

void sync_grad_tap_locked(bool want_grad) {
    if (want_grad && !g_grad_tap_faulted.load(std::memory_order_acquire) && gf::preview::update::tap_hairGradient::is_resolved()) {
        if (!g_grad_tap) {
            g_grad_tap = gf::preview::update::tap_hairGradient::modify<&on_hair_gradient_modify>(
                g_owner, kGradTapPriority, 0, "visuals/PartsHairGradient", &grad_tap_disabled);
            if (!g_grad_tap) g_grad_tap_faulted.store(true, std::memory_order_release);
        }
    } else {
        g_grad_tap.reset();
    }
}

// g_arm_mu held. False: a link could not be made.
bool in_locked(bool want_grad) {
    if (!g_update_after) {
        g_update_after = gf::preview::update::after<&on_updated>(g_owner, 0, 0, "visuals/PartsUpdated", &update_disabled);
        g_update_before = gf::preview::update::before<&on_update>(g_owner, 0, 0, "visuals/PartsUpdate", &update_disabled);
    }
    if (!g_prefix_after) {
        // After kiln.characters' own changes of the setup, and before anybody colours the records.
        g_prefix_after = gf::preview::appearancePrefix::after<&on_prefix_done>(g_owner, -100, 0, "visuals/PartsFilled", &link_disabled);
        g_prefix_before = gf::preview::appearancePrefix::before<&on_prefix>(g_owner, -100, 0, "visuals/PartsFill", &link_disabled);
    }
    if (kpw::use(kpw::kParts, true, &faulted) == KILN_OK && g_update_after && g_update_before && g_prefix_after && g_prefix_before) {
        sync_grad_tap_locked(want_grad);
        g_on.store(true, std::memory_order_release);
        return true;
    }
    out_locked();
    return false;
}

void sync_locked() {
    const Need need = compute_need();
    if (g_can.load() && need.active) {
        if (g_on.load(std::memory_order_acquire)) {
            sync_grad_tap_locked(need.hair_grad);
            return;
        }
        if (in_locked(need.hair_grad)) {
            if (!g_said) {
                g_said = true;
                say(KILN_LOG_INFO, "visuals: the game's character preview shows mods' body parts here");
            }
            return;
        }
        fail("the preview's functions could not be linked");
    }
    out_locked();
    {
        std::lock_guard lock(g_mu);
        for (auto& entry : g_filled) entry.second = {};
    }
    // The update's links stay until the figure has nothing of Kiln's on it: only there can it be taken off.
    // A fault disables every subscription of the service on that function. Bind only the
    // cleanup path if the original Update links can no longer run. Never draw on it again.
    if (g_update_lost.exchange(false)) {
        g_update_before.reset();
        g_update_after.reset();
    }
    if (anything_left()) {
        if (!g_update_before)
            g_update_before = gf::preview::update::before<&on_update>(g_owner, 0, 0, "visuals/PartsCleanup", &update_disabled);
        return;
    }
    g_update_before.reset();
    g_update_after.reset();
    g_fault_cleanup.store(false);
}

const char* resolve() {
    if (!g_api->feature || !g_api->feature(ks(kRow)) || !g_api->symbol || !g_api->constant ||
        !gf::preview::update::is_resolved() || !gf::preview::appearancePrefix::is_resolved())
        return "sigdb feature visuals.preview_parts is off on this build";
    bool ok = true;
    const auto number = [&](const char* name) {
        int64_t v = 0;
        if (g_api->constant(ks(name), &v) != KILN_OK || v < INT32_MIN || v > INT32_MAX) ok = false;
        return static_cast<int32_t>(v);
    };
    const auto cst = [&](const char* name) {
        const int32_t v = number(name);
        if (v < 0) ok = false;
        return static_cast<uint32_t>(v);
    };
    // Offsets out of one-byte operands, which count down from 0x100.
    const auto one_byte = [&](const char* name) {
        const uint32_t v = cst(name);
        if (v > 0xff) ok = false;
        return static_cast<int32_t>(static_cast<int8_t>(static_cast<uint8_t>(v)));
    };
    const auto sum = [&](int32_t a, int32_t b) {
        if (a + b < 0) ok = false;
        return static_cast<uint32_t>(a + b);
    };
    Layout l;
    l.list = cst("preview/presets.list");
    l.registry_bytes = l.list + 8;
    for (const char* name : {"body/color_map.capacity", "body/color_map.bits", "body/color_map.keys", "body/color_map.values",
                             "body/color_map.count"})
        l.registry_bytes = std::max(l.registry_bytes, cst(name) + 8);
    l.preset_stride = cst("preview/preset.stride");
    l.preset_id = cst("preview/preset.id");
    l.preset_head = cst("preview/preset.head");
    l.preset_hair = cst("preview/preset.hair");
    l.preset_beard = cst("preview/preset.beard");
    l.setup_preset = cst("preview/setup.preset");
    l.setup_hair = cst("preview/setup.hair");
    l.setup_beard = cst("preview/setup.beard");
    l.hair = cst("body/slot.hair");
    l.beard = cst("body/slot.beard");
    l.stride = cst("preview/prefix.stride");
    l.slots = cst("preview/selection.count");
    const int32_t base = number("preview/prefix.base");
    l.guid = sum(base, one_byte("preview/prefix.guid_disp"));
    l.color[0] = sum(base, one_byte("preview/prefix.color0_disp"));
    l.color[1] = sum(base, one_byte("preview/prefix.color1_disp"));
    l.color[2] = static_cast<uint32_t>(base);
    l.colored = sum(base, one_byte("preview/prefix.flag_disp"));
    At a;
    const KilnTypesApi* t = kiln::game_enum::types(g_api);
    uint64_t offset = 0;
    uint32_t bytes = 0;
    // kiln-game-value: kiln.types keen::ItemInstanceInfo.itemId, keen::ecs::CharacterSetup, keen::VisualEquippedItems
    a.selection_stride = cst("preview/selection.stride");
    // kiln-game-value: not a game value: the reflected itemId must have the size of the uint32 Kiln reads
    if (!t || !kiln::game_enum::field(t, "keen::ItemInstanceInfo", "itemId", &offset, &bytes) || bytes != 4 ||
        bytes > a.selection_stride || offset > a.selection_stride - bytes)
        return "keen::ItemInstanceInfo is not in the game's reflection as Kiln knows it";
    a.selections = static_cast<uint32_t>(offset);
    l.setup_bytes = kiln::game_enum::type_size(t, "keen::ecs::CharacterSetup");
    const int64_t eyebrow = kiln::game_enum::value(t, "keen::VisualEquippedItems", "BodyPart_EyeBrow");
    if (eyebrow < 0 || !l.setup_bytes || l.setup_bytes > kMaxSetup || cst("body/slot.body_last") + 1 != kBodySlots)
        return "the character's setup or its body slots are not as Kiln knows them";
    l.eyebrow = static_cast<uint32_t>(eyebrow);
    const uint32_t prefix = cst("preview/play.prefix_bytes");
    a.valid = cst("preview/options.valid");
    const int32_t options = number("preview/update.options");
    a.hide = sum(number("preview/update.hide"), -options);
    a.blend = sum(number("preview/update.blend"), -options);
    a.hair_color = sum(number("preview/update.hair_color"), -options);
    a.beard_color = sum(number("preview/update.beard_color"), -options);
    a.turn = sum(number("preview/update.turn"), -options);
    const int32_t cursor = number("preview/figure.slots");
    a.handles = sum(cursor, one_byte("preview/figure.slot_handle"));
    a.models = sum(cursor, one_byte("preview/figure.slot_guid"));
    a.stride = cst("preview/figure.slot_stride");
    a.pose = cst("preview/figure.pose");
    a.scene = cst("preview/figure.scene");
    a.gradients = cst("preview/update.gradients");
    if (!ok || !l.fits() || l.slots != kSlots || l.stride > 0x100 || a.valid + 1 > kMaxOptions ||
        prefix < l.slots * l.stride || prefix > a.valid ||
        std::max({a.hide, a.blend, a.hair_color, a.beard_color, a.turn}) + 4 > a.valid)
        return "the preview's records and options do not fit together on this build";
    if (!kpw::ready(g_api, g_owner)) return "whose figure the preview shows can't be told on this build";
    g_l = l;
    g_at = a;
    return nullptr;
}

}  // namespace

KilnResult KILN_CALL figure(KilnOwner owner, const KilnVisualsFigure* in, uint32_t* left) {
    if (left) *left = 0;
    if (!owner) return KILN_ERR_INVALID_ARGUMENT;
    Figure f;
    if (in) {
        if (in->size < sizeof *in || in->kind > KILN_VISUALS_FIGURE_OWN || (in->flags & ~uint32_t{KILN_VISUALS_FIGURE_ROWS}) ||
            (in->count && !in->parts) || in->count > KILN_VISUAL_SLOT_COUNT)
            return KILN_ERR_INVALID_ARGUMENT;
        f.kind = in->kind;
        f.entity = in->entity;
        f.list = in->list;
        f.save_slot = in->save_slot;
        f.rows = (in->flags & KILN_VISUALS_FIGURE_ROWS) != 0;
        for (uint32_t i = 0; f.rows && g_can.load() && i < in->count; ++i) {
            uint32_t slot = 0;
            if (!g_knows.slot(in->parts[i].slot, &slot) || slot >= kBodySlots) return KILN_ERR_INVALID_ARGUMENT;
            f.outfit[slot] = {true, in->parts[i].item_id, true};
        }
    }
    const bool any = f.kind != KILN_VISUALS_FIGURE_NONE;
    if (any && !g_can.load()) return KILN_ERR_UNAVAILABLE;
    std::lock_guard arming(g_arm_mu);
    if (any && kiln::retire::gone(owner)) return KILN_ERR_REVOKED;
    if (f.kind == KILN_VISUALS_FIGURE_EDITOR && f.rows && f.list) f.sequence = kpl::preview_sequence(f.list);
    {
        std::lock_guard lock(g_mu);
        if (!any && g_figure_owner && g_figure_owner != owner) return KILN_OK;
        if (g_figure != f || g_figure_owner != owner) {
            g_figure_rev = ++g_next_rev;
            std::erase_if(g_filled, [](const auto& kv) { return kv.first.kind != kpw::Kind::Selection; });
            if (f.kind == KILN_VISUALS_FIGURE_OWN) g_filled.try_emplace(SubjectKey{kpw::Kind::Own, 0});
            else if (f.kind == KILN_VISUALS_FIGURE_EDITOR) {
                if (f.save_slot == KILN_VISUALS_FIGURE_BARBER) g_filled.try_emplace(SubjectKey{kpw::Kind::Barber, 0});
                else g_filled.try_emplace(SubjectKey{kpw::Kind::Creator, static_cast<uint16_t>(f.save_slot)});
            }
        }
        g_figure = f;
        g_figure_owner = any ? owner : 0;
    }
    sync_locked();
    if (left) *left = !g_on.load() && (g_update_before || g_fault_cleanup.load()) ? 1u : 0u;
    return KILN_OK;
}

KilnResult KILN_CALL selection_figure(KilnOwner owner, const KilnVisualsSelectionFigure* in, uint32_t* left) {
    if (left) *left = 0;
    if (!owner) return KILN_ERR_INVALID_ARGUMENT;
    if (!in || in->save_slot == KILN_VISUALS_SLOT_CLEAR_ALL) {
        if (in && in->size < sizeof *in) return KILN_ERR_INVALID_ARGUMENT;
        std::lock_guard arming(g_arm_mu);
        {
            std::lock_guard lock(g_mu);
            for (auto it = g_selection.begin(); it != g_selection.end();) {
                if (it->second.owner == owner) {
                    g_filled.erase({kpw::Kind::Selection, it->first});
                    it = g_selection.erase(it);
                } else {
                    ++it;
                }
            }
        }
        sync_locked();
        if (left) *left = !g_on.load() && (g_update_before || g_fault_cleanup.load()) ? 1u : 0u;
        return KILN_OK;
    }
    if (in->size < sizeof *in || in->save_slot > UINT16_MAX || (in->flags & ~kValidSlotFlags) || (in->count && !in->parts) ||
        in->count > KILN_VISUAL_SLOT_COUNT || in->reserved != 0)
        return KILN_ERR_INVALID_ARGUMENT;

    SelectionSlot s;
    s.owner = owner;
    s.flags = in->flags;
    s.list = in->list;
    s.preset_id = in->preset_id;
    s.colors[0] = in->skin_abgr;
    s.colors[1] = in->eyebrow_abgr;
    s.colors[2] = in->eye_abgr;
    s.hair_color_id = in->hair_color_id;
    s.beard_color_id = in->beard_color_id;
    for (uint32_t i = 0; g_can.load() && i < in->count; ++i) {
        uint32_t slot = 0;
        if (!g_knows.slot(in->parts[i].slot, &slot) || slot >= kBodySlots) return KILN_ERR_INVALID_ARGUMENT;
        s.outfit[slot] = {true, in->parts[i].item_id, true};
    }
    const bool any = s.active() || in->count > 0;
    if (any && !g_can.load()) return KILN_ERR_UNAVAILABLE;
    const auto slot = static_cast<uint16_t>(in->save_slot);
    std::lock_guard arming(g_arm_mu);
    if (any && kiln::retire::gone(owner)) return KILN_ERR_REVOKED;
    if (s.list) s.sequence = kpl::preview_sequence(s.list);
    {
        std::lock_guard lock(g_mu);
        if (!any) {
            if (auto it = g_selection.find(slot); it != g_selection.end() && it->second.owner == owner) {
                g_selection.erase(it);
                g_filled.erase({kpw::Kind::Selection, slot});
            }
        } else {
            const auto it = g_selection.find(slot);
            if (it == g_selection.end() || !it->second.same_content(s)) {
                s.revision = ++g_next_rev;
                g_selection[slot] = s;
                g_filled[{kpw::Kind::Selection, slot}] = {};
            }
        }
    }
    sync_locked();
    if (left) *left = !g_on.load() && (g_update_before || g_fault_cleanup.load()) ? 1u : 0u;
    return KILN_OK;
}

void parts_ready(const KilnApi* api, KilnOwner owner, const KilnCapsApi* caps, const Knows& knows, const char* why) {
    g_api = api;
    g_owner = owner;
    g_caps = caps;
    g_knows = knows;
    g_grad_tap_faulted.store(false, std::memory_order_release);
    if (api->size >= offsetof(KilnApi, side) + sizeof api->side && api->side && api->side() == KILN_SIDE_SERVER)
        return report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_WRONG_SIDE, "client drawing only");
    if (caps && kiln_caps_held(caps, ks(kRow))) return report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_POLICY, "held by the client gate");
    if (!why && !kpl::places_drawn()) why = "visuals.body_places, whose calls draw the parts, is off here";
    if (why) return report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SERVICE_MISSING, why);
    if (const char* missing = resolve()) return report(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SYMBOL_MISSING, missing);
#ifdef _WIN32
    kiln::game_image(&g_game_from, &g_game_to);
#else
    // kiln-game-value: not a game value: the host tests' stand-in for the game's code
    g_game_from = 0x1000, g_game_to = 0x2000;
#endif
    g_shown.reserve(KILN_CHAR_EDITOR_MAX_SLOTS);
    g_loads.reserve(kBodySlots * (KILN_CHAR_EDITOR_MAX_SLOTS + 2));
    g_can.store(true);
    report(KILN_CAP_AVAILABLE, KILN_CAP_REASON_NONE, "");
}

void parts_fault(const char* why) { fail(why); }

void parts_sync() {
    if (!g_can.load(std::memory_order_acquire) && !g_fault_cleanup.load()) return;
    std::lock_guard arming(g_arm_mu);
    sync_locked();
}

bool parts_items() {
    if (!g_can.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(g_mu);
    if (g_figure.kind != KILN_VISUALS_FIGURE_NONE && g_figure.rows &&
        std::any_of(std::begin(g_figure.outfit), std::end(g_figure.outfit), [](const Worn& w) { return w.set && w.item; }))
        return true;
    for (const auto& [_, s] : g_selection)
        if (std::any_of(std::begin(s.outfit), std::end(s.outfit), [](const Worn& w) { return w.set && w.item; })) return true;
    return false;
}

PartsMeta parts_meta(const kpw::Subject& sub, const KilnCharEditorState& state) {
    std::lock_guard lock(g_mu);
    if (sub.kind == kpw::Kind::Selection) {
        const auto it = g_selection.find(sub.slot);
        if (it == g_selection.end()) return {};
        return {true, it->second.revision, it->second.sequence};
    }
    if (g_figure.kind == KILN_VISUALS_FIGURE_NONE || !of(g_figure, state)) return {};
    return {true, g_figure_rev, g_figure.sequence};
}

void parts_retire(KilnOwner owner) {
    std::lock_guard arming(g_arm_mu);
    bool changed = false;
    {
        std::lock_guard lock(g_mu);
        if (g_figure_owner == owner && g_figure_owner) {
            g_figure = {};
            g_figure_owner = 0;
            g_figure_rev = ++g_next_rev;
            std::erase_if(g_filled, [](const auto& kv) { return kv.first.kind != kpw::Kind::Selection; });
            changed = true;
        }
        for (auto it = g_selection.begin(); it != g_selection.end();) {
            if (it->second.owner == owner) {
                g_filled.erase({kpw::Kind::Selection, it->first});
                it = g_selection.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
    }
    if (changed) sync_locked();
}

void parts_unload() {
    std::lock_guard arming(g_arm_mu);
    g_can.store(false);
    out_locked();
    g_update_before.reset();
    g_update_after.reset();
    // This is process exit, after game shutdown (KilnPluginInfo.on_unload). No calls to the renderer.
    g_fault_cleanup.store(false);
    std::lock_guard shown(g_shown_mu);
    std::lock_guard loads(g_loads_mu);
    std::lock_guard lock(g_mu);
    g_loads.forget();
    g_shown.clear();
    g_figure = {};
    g_figure_owner = 0;
    g_selection.clear();
    g_filled.clear();
}

}  // namespace kpp
