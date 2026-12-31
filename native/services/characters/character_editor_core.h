// SPDX-License-Identifier: MIT
// Pure host-testable core of kiln.character_editor v2 (no Windows or game memory):
//  - Owner-scoped mod tab & row store with deterministic ordering and automatic overflow paging past 6 inline slots
//  - Safe TabBarList builder (never overflows the game's 10-slot stack array)
//  - Native row widget renderer over injectable UiOps (Label, Swatches, Tiles, Slider, Toggle, Button, Choice)
//  - Creator & Barber lifecycle state machine with frame-liveness close detection & auto preview clear
//  - The one waiting request to open the barber screen (v2)
//  - Layered 3D draft preview compositor (CharacterEditor.SetPreview over Visuals.SetLocalPreview)
//  - Pending draft edit queue and RGBA8 image store with epoch re-supply tracking
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "preset_tiles.h"
#include "services/kiln_character_editor.h"

namespace kiln::chareditor {

inline constexpr uint32_t kVanillaTabCount = 10u;
inline constexpr uint32_t kMaxInlineTabs = 16u;
inline constexpr uint32_t kMaxDirectModTabs = KILN_CHAR_EDITOR_MAX_MOD_TABS;  // 6 (slots 10..15)
inline constexpr uint32_t kTabBarEntryStride = 0x30u;                         // 48 B: +0 u8 idx, +4 UiTexture(16), +0x18 GameText(24)
inline constexpr uint32_t kMaxTabBarEntries = 16u;                            // 10 vanilla + up to 6 mod slots
inline constexpr uint32_t kVanillaTabBody = 0u;
inline constexpr uint32_t kVanillaTabSkin = 1u;
inline constexpr uint32_t kVanillaTabHair = 2u;
inline constexpr uint32_t kVanillaTabHairColor = 3u;
inline constexpr uint32_t kVanillaTabBeard = 4u;
inline constexpr uint32_t kVanillaTabBeardColor = 5u;
inline constexpr uint32_t kVanillaTabEye = 6u;
inline constexpr uint32_t kVanillaTabEyeBrow = 7u;
inline constexpr uint32_t kVanillaTabVoice = 8u;
inline constexpr uint32_t kVanillaTabName = 9u;

// The tab the page moves to when its current tab is a Kiln tab that is gone (Name in the creator, Body in the barber).
constexpr uint32_t fallback_tab_index(uint32_t mode) noexcept {
    return mode == KILN_CHAR_EDITOR_MODE_CREATOR ? kVanillaTabName : kVanillaTabBody;
}

// The barber omits Name from the icon strip, but the page reserves record 9 in both modes.
// The game indexes the heading and Q/E/shoulder steps by button position, while page records keep
// their fixed numbers (0..9 vanilla, 10..15 mod slots). Translate only across the bar call and Next.
struct TabBarLayout {
    static constexpr uint8_t kAbsent = 0xffu;

    size_t vanilla = 0;
    size_t count = 0;
    uint32_t hidden_mask = 0;  // bitmask of hidden built-in game tabs (bits 0..8; bit 9 Name is always 0)
    // button index (0..count-1) -> page record index (0..9 vanilla, 10..15 mod slot); kAbsent means identity.
    std::array<uint8_t, kMaxTabBarEntries> button_to_page = {
        kAbsent, kAbsent, kAbsent, kAbsent, kAbsent, kAbsent, kAbsent, kAbsent,
        kAbsent, kAbsent, kAbsent, kAbsent, kAbsent, kAbsent, kAbsent, kAbsent};
    // page record index (0..15) -> button index (0..count-1); kAbsent means absent or identity.
    std::array<uint8_t, kMaxTabBarEntries> page_to_button = {
        kAbsent, kAbsent, kAbsent, kAbsent, kAbsent, kAbsent, kAbsent, kAbsent,
        kAbsent, kAbsent, kAbsent, kAbsent, kAbsent, kAbsent, kAbsent, kAbsent};

    constexpr TabBarLayout() noexcept = default;
    constexpr TabBarLayout(size_t v, size_t c) noexcept : vanilla(v), count(c) {}

    constexpr bool is_game_hidden(uint64_t page) const noexcept {
        return page < kVanillaTabName && ((hidden_mask >> page) & 1u) != 0;
    }

    constexpr size_t visible_vanilla() const noexcept {
        size_t vis = 0;
        for (size_t i = 0; i < vanilla && i < kVanillaTabCount; ++i)
            if (!is_game_hidden(i)) ++vis;
        return vis;
    }

    static constexpr TabBarLayout identity(size_t vanilla_count, size_t total_count) noexcept {
        TabBarLayout l(vanilla_count, total_count);
        for (size_t b = 0; b < total_count && b < kMaxTabBarEntries; ++b) {
            const uint8_t p = static_cast<uint8_t>(b < vanilla_count ? b : kVanillaTabCount + (b - vanilla_count));
            l.button_to_page[b] = p;
            if (static_cast<uint32_t>(p) < kMaxTabBarEntries) l.page_to_button[p] = static_cast<uint8_t>(b);
        }
        return l;
    }

    constexpr bool has_permutation() const noexcept {
        return count > 0 && button_to_page[0] != kAbsent;
    }

    constexpr uint64_t page_index(uint64_t button) const noexcept {
        if (has_permutation() && button < count && button < kMaxTabBarEntries && button_to_page[button] != kAbsent)
            return button_to_page[button];
        return button < vanilla ? button : kVanillaTabCount + (button - vanilla);
    }

    constexpr uint64_t button_index(uint64_t page) const noexcept {
        if (has_permutation()) {
            if (page < kMaxTabBarEntries && page_to_button[page] != kAbsent) return page_to_button[page];
            return count;
        }
        if (is_game_hidden(page)) return count;
        return page < kVanillaTabCount ? page : vanilla + (page - kVanillaTabCount);
    }

    constexpr bool is_identity() const noexcept {
        if (hidden_mask != 0 || count < vanilla) return false;
        for (size_t b = 0; b < count && b < kMaxTabBarEntries; ++b) {
            const uint64_t expected = b < vanilla ? b : kVanillaTabCount + (b - vanilla);
            if (page_index(b) != expected) return false;
        }
        return true;
    }

    constexpr bool is_mod_button(uint64_t button) const noexcept {
        return button < count && page_index(button) >= kVanillaTabCount;
    }

    constexpr uint64_t fallback_page(uint32_t mode) const noexcept {
        const uint64_t preferred = fallback_tab_index(mode);
        if (count == 0) return preferred;
        if (button_index(preferred) < count) return preferred;
        return page_index(0);
    }

    constexpr uint64_t next_page(uint64_t current_page, uint32_t mode) const noexcept {
        if (count == 0) return fallback_tab_index(mode);
        const uint64_t b = button_index(current_page);
        if (b >= count || page_index(b) != current_page) return fallback_page(mode);
        if (b + 1 < count) return page_index(b + 1);
        if (mode == KILN_CHAR_EDITOR_MODE_CREATOR) return kVanillaTabName;
        return page_index(0);
    }

    // Clicks and shoulder steps have already run. Only the grid path can now
    // increment the page record for Next. Name has a separate finish action.
    constexpr uint64_t after_page(uint64_t after_bar, uint64_t current, uint32_t mode, bool lost) const noexcept {
        if (lost) return fallback_page(mode);
        if (count && after_bar != kVanillaTabName && current == after_bar + 1) return next_page(after_bar, mode);
        return current;
    }

    constexpr float icon_side() const noexcept {
        constexpr size_t side = 50;  // kiln-game-value: sigdb ui/CustomizationTabBarSizeTap
        constexpr size_t gap = 10;   // kiln-game-value: sigdb ui/CustomizationTabBar (xmm9, test_bar_layout)
        if (vanilla < kVanillaTabCount - 1 || vanilla > kVanillaTabCount || count <= vanilla || count > kMaxTabBarEntries)
            return side;
        // Keep exactly the stock strip budget, independent of the two binding hints, padding and UI scale.
        // Round down so even rounding each square separately cannot widen the strip.
        return static_cast<float>(vanilla * (side + gap) / count - gap);
    }
};

inline constexpr uint64_t kBarberGoneFrames = 3u;
inline constexpr uint64_t kCreatorGoneFrames = 60u;
inline constexpr size_t kMaxEvents = 256u;
inline constexpr size_t kMaxTextLen = 256u;
inline constexpr uint32_t kMaxImageDim = 1024u;
inline constexpr uint64_t kMaxImageBytesPerOwner = 16ull << 20;

// Tile label strip (shown along the bottom edge of a tile only when a picture was drawn and the tile has a label).
inline constexpr float kTileLabelStripHeight = 30.0f;
inline constexpr uint32_t kColorLabelStripBg = 0xb8000000u;  // ABGR dark semi-transparent strip behind white caption

// NativeTextLine mode & wrap flag (sigdb ui/NativeTextLine, ui/NativeTextDraw):
//  - clip_fit == false: mode 1 + wrap = 1 (standalone wrapped labels/headers)
//  - clip_fit == true:  mode 3 + wrap = 0 (single-line clipped text with pref_w = 0; never widens a grid column)
inline constexpr uint32_t kNativeTextModeWrap = 1u;
inline constexpr uint32_t kNativeTextModeClipFit = 3u;
constexpr uint32_t native_text_line_mode(bool clip_fit) noexcept {
    return clip_fit ? kNativeTextModeClipFit : kNativeTextModeWrap;
}
constexpr uint8_t native_text_wrap_flag(bool clip_fit) noexcept { return clip_fit ? 0u : 1u; }

// Offsets inside keen::UiCharacterStyle (relative to the style's base, measured from reflection).
struct RowStyleLayout {
    size_t ident = 0;
    size_t use_variant = 0;
    size_t bold = 0;
    size_t use_upper = 0;
    size_t upper = 0;
    size_t use_size = 0;
    size_t size = 0;
    bool has_ident = false;
    bool has_size = false;
};

// Self-contained copy of keen::UiCharacterStyle (88 bytes) with inline BlobString storage for its identifier.
// RegisterCharacterStyle and PushCharacterStyleByName resolve identifier as (const char*)field + rel_offset;
// copying the bundle's raw bytes without rewriting identifier leaves the bundle's offset pointing tens of KB
// past this object (hashing unrelated heap bytes into the fixed 128-slot style pool until text vanishes, or
// faulting on an unmapped page). Each (bold, small) variant gets its own inline name so it uses at most 4
// pool slots and never overwrites the game's own defaultStyle entry.
struct alignas(16) StyleCopy {
    static constexpr size_t kStyleBytes = 88;      // kiln-game-value: kiln.types keen::UiCharacterStyle, checked against reflection before each copy
    static constexpr size_t kBlobStringBytes = 8;  // kiln-game-value: kiln.types keen::BlobString ({s32 rel_offset, u32 length})
    static constexpr size_t kIdentCap = 24;        // kiln-game-value: not a game value: Kiln's own inline identifier buffer capacity
    uint8_t bytes[kStyleBytes]{};
    char ident_storage[kIdentCap]{};
};
static_assert(offsetof(StyleCopy, bytes) == 0);  // kiln-game-value: not a game value: StyleCopy's own inline buffer layout
static_assert(offsetof(StyleCopy, ident_storage) == StyleCopy::kStyleBytes);  // kiln-game-value: not a game value: StyleCopy's own inline buffer layout

inline constexpr std::string_view kRowStyleIdents[4] = {
    "kiln/ce/regular",
    "kiln/ce/bold",
    "kiln/ce/small",
    "kiln/ce/small-bold",
};

inline bool build_row_style(const uint8_t src[StyleCopy::kStyleBytes], const RowStyleLayout& layout, bool bold,
                            bool small, float small_size, StyleCopy& out, bool* small_applied = nullptr) noexcept {
    if (small_applied) *small_applied = false;
    const auto fits = [](size_t off, size_t n) { return off <= StyleCopy::kStyleBytes - n; };
    if (!src || !layout.has_ident || !fits(layout.ident, StyleCopy::kBlobStringBytes) || !fits(layout.use_variant, 1) ||
        !fits(layout.bold, 1) || !fits(layout.use_upper, 1) || !fits(layout.upper, 1))
        return false;

    const size_t variant = (bold ? 1u : 0u) + (small ? 2u : 0u);
    const std::string_view name = kRowStyleIdents[variant];
    if (name.size() >= StyleCopy::kIdentCap) return false;

    StyleCopy copy{};
    std::memcpy(copy.bytes, src, StyleCopy::kStyleBytes);

    std::memcpy(copy.ident_storage, name.data(), name.size());
    copy.ident_storage[name.size()] = '\0';
    const int32_t rel = static_cast<int32_t>(offsetof(StyleCopy, ident_storage) - layout.ident);
    const uint32_t len = static_cast<uint32_t>(name.size());
    std::memcpy(copy.bytes + layout.ident, &rel, sizeof(rel));
    std::memcpy(copy.bytes + layout.ident + 4, &len, sizeof(len));

    copy.bytes[layout.use_variant] = 1;
    copy.bytes[layout.bold] = bold ? 1 : 0;
    copy.bytes[layout.use_upper] = 1;
    copy.bytes[layout.upper] = 0;

    if (small && small_size > 0 && small_size <= 128 && layout.has_size && fits(layout.use_size, 1) &&
        fits(layout.size, sizeof(small_size))) {
        copy.bytes[layout.use_size] = 1;
        std::memcpy(copy.bytes + layout.size, &small_size, sizeof(small_size));
        if (small_applied) *small_applied = true;
    }
    out = copy;
    return true;
}

// The game keys shaped text by style address, but registers styles by identifier hash.
// Keep each distinct version at a stable address for the UI thread's lifetime. Updating a
// published copy in place would let unchanged labels hit an old shape after a font change.
// The four identifiers stay the same across versions, so registration reuses their slots.
struct RowStyleCache {
    struct Version {
        uintptr_t config;
        StyleCopy style;
    };
    std::deque<Version> versions[4];

    const uint8_t* get(uintptr_t cfg, const uint8_t src[StyleCopy::kStyleBytes], const RowStyleLayout& layout,
                       bool bold, bool small, float small_size, bool* small_applied = nullptr) {
        if (small_applied) *small_applied = false;
        StyleCopy built{};
        if (!cfg || !build_row_style(src, layout, bold, small, small_size, built, small_applied)) return nullptr;
        auto& copies = versions[(bold ? 1u : 0u) + (small ? 2u : 0u)];
        for (auto it = copies.rbegin(); it != copies.rend(); ++it) {
            if (it->config == cfg && std::memcmp(it->style.bytes, built.bytes, StyleCopy::kStyleBytes) == 0)
                return it->style.bytes;
        }
        copies.push_back({cfg, built});  // deque insertion preserves pointers to all previously drawn versions
        return copies.back().style.bytes;
    }
};

// kiln.ui.native_image supply() status/why numbers (kiln_native_image.h / kiln_map.h v4).
inline constexpr uint32_t kNativeImageSupplyAccepted = 1u;
inline constexpr uint32_t kNativeImageSupplyDeferred = 2u;
inline constexpr uint32_t kNativeImageSupplyRefused = 3u;
inline constexpr uint64_t kImageDeferMinFrames = 15u;
inline constexpr uint64_t kImageDeferMaxFrames = 120u;

constexpr const char* native_image_refusal_reason(uint32_t why) noexcept {
    switch (why) {
    case 1u: return "invalid image size";
    case 2u: return "invalid row stride";
    case 3u: return "image is too large for the game's upload memory";
    case 4u: return "native images are not ready";
    case 5u: return "out of memory";
    case 6u: return "image pool was removed";
    case 7u: return "invalid image key";
    case 10u: return "upload queue is busy";
    default: return "rejected by native images";
    }
}

// Game's keen::CharacterSetup byte offsets (44 bytes; validated by sigdb + reflection tests)
inline constexpr uint32_t kSetupGenderOff = 0x00u;
inline constexpr uint32_t kSetupVoiceOff = 0x04u;
inline constexpr uint32_t kSetupPresetOff = 0x08u;
inline constexpr uint32_t kSetupHairOff = 0x0cu;
inline constexpr uint32_t kSetupBeardOff = 0x10u;
inline constexpr uint32_t kSetupHairColorOff = 0x14u;
inline constexpr uint32_t kSetupBeardColorOff = 0x18u;
inline constexpr uint32_t kSetupSkinColorOff = 0x1cu;
inline constexpr uint32_t kSetupEyeBrowColorOff = 0x20u;
inline constexpr uint32_t kSetupEyeColorOff = 0x24u;
inline constexpr uint32_t kSetupNewProportionsOff = 0x28u;

// Convert Kiln Color (0xRRGGBBAA) to game keen::Color (0xAABBGGRR).
constexpr uint32_t rgba_to_abgr(uint32_t rgba) noexcept {
    const uint32_t r = (rgba >> 24) & 0xffu;
    const uint32_t g = (rgba >> 16) & 0xffu;
    const uint32_t b = (rgba >> 8) & 0xffu;
    const uint32_t a = rgba & 0xffu;
    return (a << 24) | (b << 16) | (g << 8) | r;
}

// FNV-1a 64-bit hash matching the game's GameText string hash.
inline uint64_t fnv1a64(std::string_view s) noexcept {
    uint64_t h = 0xcbf29ce484222325ull;
    for (unsigned char c : s) {
        h ^= static_cast<uint64_t>(c);
        h *= 0x100000001b3ull;
    }
    return h;
}

struct GameTextView {
    const char* ptr = nullptr;
    uint64_t len = 0;
    uint64_t hash = 0;
};
static_assert(sizeof(GameTextView) == 24);  // kiln-game-value: kept: keen GameText {ptr, len, hash} is 24 bytes (kTabLabelOff's GameText, sigdb ui/BuildCustomizationTabs); 33.18 integration

struct TabBarEntryRaw {
    uint8_t tab_index = 0;
    uint8_t pad[3] = {};
    uint8_t icon[16] = {};
    GameTextView label{};
};
static_assert(sizeof(TabBarEntryRaw) == kTabBarEntryStride);

struct ItemDef {
    uint32_t color_rgba = 0;
    uint64_t image_key = 0;
    std::string label;
};

struct RowDef {
    uint32_t kind = 0;
    uint64_t row_id = 0;
    std::string label;
    uint32_t color_rgba = 0;
    uint32_t columns = 0;
    float tile_aspect = 1.0f;
    int32_t selected_index = -1;
    float min_value = 0.0f;
    float max_value = 1.0f;
    float step = 0.0f;
    float value = 0.0f;
    uint32_t checked = 0;
    uint32_t flags = 0;
    std::vector<ItemDef> items;
};

struct TabRefDef {
    uint32_t kind = KILN_CHAR_EDITOR_TAB_REF_NONE;
    uint32_t game_tab = 0;
    KilnOwner owner = 0;
    uint64_t tab_id = 0;
    std::string mod_id;
    std::string mod_id_lower;
    std::string tab_name;
    bool operator==(const TabRefDef&) const = default;
};

struct TabOrderWish {
    KilnOwner owner = 0;
    uint64_t order_id = 0;
    uint32_t modes = KILN_CHAR_EDITOR_SHOW_BOTH;
    std::string mod_id;
    std::vector<TabRefDef> tabs;
};

struct HiddenTabsRule {
    KilnOwner owner = 0;
    uint64_t hide_id = 0;
    uint32_t modes = KILN_CHAR_EDITOR_SHOW_BOTH;
    uint32_t tab_mask = 0;
};

struct TabDef {
    KilnOwner owner = 0;
    uint64_t tab_id = 0;
    uint32_t modes = KILN_CHAR_EDITOR_SHOW_BOTH;
    int32_t order = 0;
    uint32_t icon = KILN_CHAR_EDITOR_ICON_BODY;
    uint32_t camera = KILN_CHAR_EDITOR_CAM_DEFAULT;
    uint64_t icon_image_key = 0;
    std::string title;
    std::string mod_id;
    std::string mod_id_lower;
    std::string tab_name;
    uint32_t place_kind = KILN_CHAR_EDITOR_PLACE_NONE;
    TabRefDef place_target{};
    std::vector<RowDef> rows;
};

using TabKey = std::pair<KilnOwner, uint64_t>;

struct SlotAssignment {
    bool is_overflow_pager = false;
    uint32_t slot_index = 0;  // 10..15
    uint32_t icon = 0;
    uint32_t camera = KILN_CHAR_EDITOR_CAM_DEFAULT;
    KilnOwner owner = 0;
    uint64_t tab_id = 0;
    uint64_t icon_image_key = 0;
    std::string title;
    std::vector<TabKey> pills;  // immutable order of More for this frame

    void select(const TabDef& tab) {
        owner = tab.owner;
        tab_id = tab.tab_id;
        camera = tab.camera;
        icon = tab.icon;
        icon_image_key = tab.icon_image_key;
    }
};

struct ImageAsset {
    KilnOwner owner = 0;
    uint64_t key = 0;
    uint64_t pool_key = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    // A UI-frame retry takes a snapshot without copying every pixel under the store lock.
    std::shared_ptr<const std::vector<uint8_t>> rgba8;
    bool needs_supply = true;
    bool refused = false;
    uint32_t defer_count = 0;
    uint64_t retry_after_frame = 0;
};

// Plain, by-value copies of the current UI bundle fields. No resource or frame pointer survives a draw.
struct UiRect {
    float x, y, w, h;
    UiRect expanded(float d) const { return {x - d, y - d, w + 2 * d, h + 2 * d}; }
};
struct UiTint {
    uint32_t abgr;
    float intensity;
    bool valid() const;
};
struct NineSlice {
    uint8_t image[16];
    float border[4];
    bool valid() const;
};
static_assert(sizeof(UiRect) == 16 && sizeof(UiTint) == 8 && sizeof(NineSlice) == 32);  // kiln-game-value: kiln.types keen::UiNineSliceTexture (image, border) and the UI call's own float4 and color
struct EditorArt {
    float corner{};
    UiTint gold{};
    NineSlice tile{}, selected{}, shadow{};
    NineSlice panel{}, outline{}, pattern{}, arrow{};
    NineSlice rail{}, knob{};
    UiTint dark{}, lit{}, pattern_colour{};
};

// The game owns focus, directional navigation and scrolling. Adjust rows also read horizontal
// actions themselves. Next is a navigation stop only, leaving the press to CustomizationPage.
enum class PadRole { Pick, Adjust, Next };
struct PadInput {
    float glow = 0;  // zero when unfocused
    bool accept = false;
    int direction = 0;
};
float focus_strength(uint64_t time_ns);

// Pure rendering interface for custom tabs (production: game UI primitives; tests: recording fake).
struct UiOps {
    virtual ~UiOps() = default;
    // Optional scrolling wrapper around the tab body (returns 0 if unavailable; paired with end_scroll).
    virtual uintptr_t begin_scroll(KilnOwner, uint64_t) { return 0; }
    virtual void end_scroll(uintptr_t handle) { (void)handle; }
    virtual bool gamepad_active() const { return false; }
    virtual float register_node(uintptr_t) { return 0; }  // returns current player's focus glow, or zero
    virtual bool take_action(uintptr_t, uint8_t) { return false; }
    PadInput navigate(uintptr_t h, PadRole role);
    void finish_navigation(uintptr_t root);
    virtual std::string next_text() { return "Next"; }
    // Every begin_* returns an opaque handle >= 1 on success (0 on failure), paired with end_frame(handle).
    virtual uintptr_t begin_vstack(float spacing) = 0;
    virtual uintptr_t begin_grid(uint32_t cols, float spacing_x, float spacing_y) = 0;
    // One line of columns, stretched vertically inside a fixed-height row.
    virtual uintptr_t begin_columns(uint32_t cols, float gap) { return begin_grid(cols, gap, 0); }
    virtual uintptr_t begin_child(uint64_t id, float fixed_height, float pad_l, float pad_t, float pad_r, float pad_b) = 0;
    // Bottom-aligned full-width strip inside the parent frame (label bar over a tile picture).
    virtual uintptr_t begin_bottom_strip(uint64_t id, float height) {
        return begin_child(id, height, 0.0f, 0.0f, 0.0f, 0.0f);
    }
    virtual void end_frame(uintptr_t handle) = 0;
    // The original flat renderer remains usable without any of these optional primitives.
    virtual const EditorArt* art() { return nullptr; }
    virtual bool frame_rect(uintptr_t, UiRect&) { return false; }
    virtual bool hovered(uintptr_t) { return false; }
    virtual bool draw_nine(uintptr_t, UiRect, const NineSlice&, float, UiTint) { return false; }
    virtual void plain(const char*) {}
    virtual bool fill_rect(uintptr_t handle, uint32_t abgr, float intensity) = 0;
    virtual bool draw_image(uintptr_t handle, uint32_t ui_image_id, uint32_t abgr, float intensity) = 0;
    virtual bool draw_text(std::string_view text, uint32_t abgr, bool small_text, bool centered) = 0;
    // Single-line text clipped to its container with pref_w = 0 (never widens a tile or grid column).
    // align: horizontal in low byte, vertical in high byte (1 start, 2 middle, 3 end).
    virtual bool draw_text_fitted(std::string_view text, uint32_t abgr, bool small_text, uint16_t align) {
        return draw_text(text, abgr, small_text, (align & 0xffu) == 2u);
    }
    virtual bool row_text(std::string_view text, uint32_t abgr, bool small, uint16_t align, bool /*bold*/) {
        return draw_text_fitted(text, abgr, small, align);
    }
    virtual std::string toggle_text(bool on) { return on ? "On" : "Off"; }
    virtual void toggle_sound() {}
    // Pointer and node rectangles must come from the same frame coordinate system.
    virtual bool pointer_x(uintptr_t, float&) { return false; }
    virtual uint8_t press_state(uintptr_t handle) { return click_test(handle) ? 1 : 0; }
    virtual bool click_test(uintptr_t handle) = 0;
    // Resolves (owner, image_key) for the current frame widget; returns ui_image_id or 0 if pending/missing.
    virtual uint32_t resolve_image(KilnOwner owner, uint64_t image_key, uintptr_t handle) = 0;

private:
    bool had_focus_ = false;
};

// Resolves a mod preset tile's picture into *image_id; leaves *image_id unchanged (so the game's base preset picture
// stays) while missing or still uploading. Returns true only when replaced with a ready custom picture.
template <class ResolveFn>
bool apply_preset_tile_picture(KilnOwner presets_owner, const PresetTile* tile, uint32_t* image_id,
                               ResolveFn&& resolve_fn) {
    if (!tile || !tile->image_key || !image_id) return false;
    const uint32_t ui_id = resolve_fn(presets_owner, tile->image_key);
    if (ui_id == 0) return false;
    *image_id = ui_id;
    return true;
}

// Draws a preset tile's fallback caption when no custom picture replaced the base preset's picture.
// Uses draw_text_fitted (mode 3, pref_w = 0, clipped) so the caption never widens its column in the game's grid.
bool render_preset_tile_caption(std::string_view name, bool has_custom_picture, UiOps& ops);

// Preview layout constants (from sigdb visuals-preview-colors.json / character-body-render.json)
struct PreviewRecordLayout {
    uint32_t stride = 0x58u;
    uint32_t base = 0x50u;
    int32_t color0_disp = -8;
    int32_t color1_disp = -4;
    int32_t flag_disp = 4;
    int32_t guid_disp = -0x50;
    uint32_t slot_count = 24u;
    uint32_t body_last = 14u;
    uint32_t hair_slot = 1u;
    uint32_t beard_slot = 3u;
};

struct EffectivePreview {
    uint32_t flags = 0;
    std::array<uint8_t, KILN_CHAR_EDITOR_SETUP_BYTES> setup{};
    uint32_t skin_abgr = 0;
    uint32_t eyebrow_abgr = 0;
    uint32_t eye_abgr = 0;
    uint32_t hair_item = 0;
    uint32_t hair_color_id = 0;
    uint32_t beard_item = 0;
    uint32_t beard_color_id = 0;
};

// True when the page's current tab names a Kiln tab at or past the tabs this frame has. The game indexes its tab list
// with the current tab without a bounds check, so such an index must be moved back before the page reads it. Never
// true for the game's own tabs (0..9).
constexpr bool tab_index_stale(uint64_t current_tab, uint64_t tab_count) noexcept {
    return current_tab >= kVanillaTabCount && current_tab >= tab_count;
}

// Slider math helper (exported for direct unit testing)
float snap_slider(float raw, float min_v, float max_v, float step) noexcept;
float step_slider(float cur, int delta, float min_v, float max_v, float step) noexcept;
std::string format_slider_value(float v, float step);

// What the game shows in the running UI frame, for a waiting open() request (HudScreenType values by name; -1: not known).
struct OpenView {
    bool readable = false;  // the current UiApp's screens and the names are known
    bool in_play = false;   // a world is played
    int64_t hud = 0;        // the HUD screen shown
    int64_t in_game = -1;   // InGame: the plain HUD
    int64_t no_ui = -1;     // NoUi: the player hid the HUD
};

// Core state machine (thread-safe via internal mutex).
class Core {
public:
    using LogFn = std::function<void(std::string_view)>;

    using Clock = std::chrono::steady_clock;
    using Now = Clock::time_point (*)();
    explicit Core(Now now = Clock::now);

    void set_logger(LogFn fn);

    // ---- API methods (any thread) ----
    KilnResult set_tab(KilnOwner owner, const KilnCharEditorTab* tab);
    KilnResult remove_tab(KilnOwner owner, uint64_t tab_id);
    KilnResult set_tab_order(KilnOwner owner, const KilnCharEditorTabOrder* order);
    KilnResult remove_tab_order(KilnOwner owner, uint64_t order_id);
    KilnResult get_tab_order(uint32_t mode, KilnCharEditorTabOrderEntry* out, uint32_t cap, uint32_t* out_count);
    KilnResult set_hidden_tabs(KilnOwner owner, const KilnCharEditorHiddenTabs* hide);
    KilnResult remove_hidden_tabs(KilnOwner owner, uint64_t hide_id);
    KilnResult get_hidden_tabs(uint32_t mode, uint32_t* out_mask);
    // Both drop the owner's images; their native image pool keys are appended to released_pool_keys (the bridge
    // releases them from the pool).
    KilnResult clear_owner(KilnOwner owner, std::vector<uint64_t>* released_pool_keys = nullptr);
    void mark_owner_revoked(KilnOwner owner, std::vector<uint64_t>* released_pool_keys = nullptr);

    KilnResult set_preview(KilnOwner owner, uint32_t layer, const KilnCharEditorPreview* preview);
    KilnResult set_draft(const uint8_t* setup44);
    // set_draft for one pick of a preset tile: KILN_ERR_NOT_FOUND once the player picked again.
    KilnResult draft_preset(const uint8_t* setup44, uint64_t pick);
    PresetTiles& presets() noexcept { return presets_; }

    // Re-supplying a key gives it a fresh pool key; the old one comes back in out_replaced_pool_key (0 if none).
    KilnResult supply_image(KilnOwner owner, uint64_t key, uint32_t width, uint32_t height, const uint8_t* rgba8,
                            uint32_t stride, uint64_t* out_pool_key = nullptr, uint64_t* out_replaced_pool_key = nullptr);
    KilnResult release_image(KilnOwner owner, uint64_t key, uint64_t* out_pool_key = nullptr);
    // True when take_pending_image_uploads(current_epoch, ui_frame) would return something (cheap per-frame check).
    bool has_pending_image_uploads(uint32_t current_epoch, uint64_t ui_frame = std::numeric_limits<uint64_t>::max());
    std::vector<ImageAsset> take_pending_image_uploads(uint32_t current_epoch,
                                                       uint64_t ui_frame = std::numeric_limits<uint64_t>::max(),
                                                       uint32_t* out_epoch = nullptr);
    void defer_image_uploads(const uint64_t* pool_keys, size_t count, uint64_t ui_frame, bool made_progress,
                             uint32_t batch_epoch);
    // Marks pool_key refused so it is not retried until replaced; returns true once on the first refusal.
    bool refuse_image_upload(uint64_t pool_key);
    template <class SupplyFn, class RefusedFn>
    void pump_image_uploads(uint32_t current_epoch, uint64_t ui_frame, SupplyFn&& supply_fn, RefusedFn&& refused_fn) {
        uint32_t batch_epoch = current_epoch;
        const auto pending = take_pending_image_uploads(current_epoch, ui_frame, &batch_epoch);
        if (pending.empty()) return;
        bool made_progress = false;
        for (size_t i = 0; i < pending.size(); ++i) {
            const ImageAsset& a = pending[i];
            uint32_t status = 0, why = 0;
            const KilnResult rc = supply_fn(a, &status, &why);
            if (rc == KILN_OK && status == kNativeImageSupplyAccepted) {
                made_progress = true;
                continue;
            }
            if (rc == KILN_OK && status == kNativeImageSupplyRefused) {
                if (refuse_image_upload(a.pool_key)) refused_fn(a, why);
                continue;
            }
            std::vector<uint64_t> deferred_keys;
            deferred_keys.reserve(pending.size() - i);
            for (size_t j = i; j < pending.size(); ++j) deferred_keys.push_back(pending[j].pool_key);
            defer_image_uploads(deferred_keys.data(), deferred_keys.size(), ui_frame, made_progress, batch_epoch);
            break;
        }
    }
    uint64_t lookup_image_pool_key(KilnOwner owner, uint64_t key);
    void note_image_epoch_moved(uint32_t new_epoch);

    KilnResult poll_events(KilnCharEditorEvent* out, uint32_t cap, uint32_t* count);
    void fill_status(uint32_t avail_flags, std::string_view reason, KilnCharEditorStatus* out);
    void fill_state(uint32_t avail_flags, KilnCharEditorState* out);

    // ---- Opening the barber screen (one request at a time) ----
    KilnResult request_open(KilnOwner owner, uint64_t* out_id, uint32_t session);
    KilnResult cancel_open(KilnOwner owner, uint64_t id);
    // A request waits (one relaxed read: the only cost per frame when nobody asks).
    bool open_waiting() const noexcept { return open_waiting_.load(std::memory_order_relaxed); }
    // UI thread, after reading *UiApp. A nonzero id commits exactly one call before releasing the lock.
    uint64_t open_step(const OpenView& view, uint32_t session);
    void check_open_world(uint32_t session);
    void open_rejected(uint64_t id);  // the game's command list was full
    void disable_open();  // close admission even to requests racing a hook fault or shutdown

    // ---- Fast-path queries (UI / render threads) ----
    bool has_tabs_for_mode(uint32_t mode);
    uint32_t current_mode();
    uint16_t active_creator_slot();
    bool has_active_preview();
    EffectivePreview effective_preview();

    // ---- Lifecycle callbacks (game threads) ----
    void on_creator_begin(uint16_t slot, const uint8_t guid[16], const uint8_t setup[44], std::string_view name);
    void on_creator_finish(uint16_t slot, const uint8_t guid[16], bool has_guid, const uint8_t setup[44], bool has_setup,
                           std::string_view name);
    void on_creator_cancel(uint16_t slot, const uint8_t guid[16], bool has_guid);
    void on_barber_page(const uint8_t draft_b[44], uint64_t ui_frame);
    // The barber page ran without drawing its customization page: an open barber stays open (no-op otherwise).
    void keep_barber_alive(uint64_t ui_frame);
    void on_barber_apply(const uint8_t draft_b[44]);
    uint32_t on_customization_page(uint32_t mode, const uint8_t draft_b[44], std::string_view name, uint32_t current_tab,
                                   uint64_t ui_frame, const std::vector<SlotAssignment>* frame_slots = nullptr);
    void on_ui_frame_tick(uint64_t ui_frame);

    // ---- Draft editing (UI thread inside CustomizationPage) ----
    bool consume_pending_draft(uint8_t out_setup44[44]);
    bool take_sync_vanilla_selections_flag();
    // The player picked a preset tile (0: one of the game's), or the barber's Reset ran: a draft still waiting is for
    // what was there before. The event follows from push_pick when the page has the new draft.
    uint64_t begin_pick(uint64_t key);
    void push_pick(uint32_t kind, uint64_t key, uint64_t pick);

    // ---- Native UI tab & rendering helpers (UI thread) ----
    // A client without the optional bar layout hooks still offers every mod through one More entry.
    void use_pager_only();
    // Fallback when an optional ordering hook is unavailable: keep mods' tabs at the end in default order.
    void use_default_tab_order_only();
    // True once on the first frame after on_creator_begin so the page can open on the first tab of the order.
    bool take_opening_tab_pending(uint32_t mode);
    // Computes active mod tab slots (10..15) and the permuted TabBarLayout for `mode` in one atomic snapshot.
    void compute_bar_layout(uint32_t mode, std::vector<SlotAssignment>* out_slots, TabBarLayout* out_layout);
    // Computes active mod tab slots for `mode` (0..6 slots -> indices 10..15).
    std::vector<SlotAssignment> compute_slots(uint32_t mode);
    // Builds combined TabBarEntryRaw vector in `layout` button order; returns false when vanilla stays untouched.
    static bool build_tab_bar(const TabBarLayout& layout, const std::vector<SlotAssignment>& slots,
                              const TabBarEntryRaw* vanilla, size_t vanilla_count,
                              std::vector<TabBarEntryRaw>* out_entries, std::vector<std::string>* out_label_storage);
    // Legacy identity overload (appends slots after vanilla in default order).
    static bool build_tab_bar(const std::vector<SlotAssignment>& slots, const TabBarEntryRaw* vanilla, size_t vanilla_count,
                              std::vector<TabBarEntryRaw>* out_entries, std::vector<std::string>* out_label_storage);
    // Keeps the selected tab selected across live reorders and hides, or moves to the first visible tab (when a
    // currently open game tab is hidden) or fallback (when a mod tab loses its owner or goes out of bounds).
    uint64_t reconcile_selected_tab(uint32_t mode, uint64_t current_tab, const std::vector<SlotAssignment>& slots,
                                    const TabBarLayout* frame_layout = nullptr);
    // Draw exactly the slot the bar showed. A pill click updates its selected identity and camera.
    bool render_slot(uint32_t mode, uint32_t tab_index, UiOps& ops, SlotAssignment* frame = nullptr);

    // ---- 3D preview helpers (AppearancePrefix / PreviewUpdate) ----
    // Composes setup before AppearancePrefix. Returns true if setup_out was modified; sets preset_changed if presetId differs.
    bool compose_preview_before(const uint8_t* setup_in, uint8_t setup_out[44], bool* preset_changed,
                                uint32_t* out_preset_id, bool* out_hair_override, uint32_t* out_hair_item,
                                bool* out_hair_hide, bool* out_beard_override, uint32_t* out_beard_item,
                                bool* out_beard_hide);
    // Applies body colour overrides to AppearancePrefix's 24 appearance records after the original call.
    void apply_preview_after(uint8_t* records_base, const PreviewRecordLayout& layout);
    // Returns ColorPresetId override for hair/beard gradient in preview/Update (0 = keep original).
    uint32_t resolve_preview_gradient_color(uint8_t slot, uint8_t hair_slot, uint8_t beard_slot);

    // ---- Main-menu save slot snapshot (0.2.0-dev.33.45) ----
    // Publish both storage tabs together, before the game fills any of their preview records.
    void update_selection_slots(const KilnCharEditorSlot* slots, uint32_t count, uint16_t selected_slot);
    KilnResult get_slots(uint64_t* out_generation, uint16_t* out_selected_slot,
                         KilnCharEditorSlot* out, uint32_t cap, uint32_t* out_count) const;

private:
    struct PreviewEntry {
        KilnOwner owner = 0;
        uint32_t layer = 0;
        uint64_t seq = 0;
        KilnCharEditorPreview data{};
    };

    struct ResolvedMode {
        TabBarLayout layout{};
        std::vector<TabKey> mods;
        size_t direct = 0;
    };

    void push_event_locked(const KilnCharEditorEvent& ev);
    KilnResult set_draft_locked(const uint8_t* setup44);
    void end_open_locked(uint32_t why);
    void push_barber_opened_locked();  // OPENED, with who asked for it, and that request's result
    struct OpenRequest {
        uint64_t id = 0;  // 0 = none
        KilnOwner owner = 0;
        uint32_t session = 0;
        bool asked = false;
        Clock::time_point started{};
        uint32_t frames = 0;  // UI frames since it was made, then since the game was asked
        uint32_t obstacle = KILN_CHAR_EDITOR_OPEN_NOT_IN_WORLD;  // what it waits for: its refusal when the wait ends
    };
    void clear_editor_previews_locked(bool also_creator_visuals);
    const ResolvedMode& resolve_mode_locked(uint32_t mode, std::vector<std::string>& logs);
    std::vector<SlotAssignment> slots_locked(uint32_t mode, const ResolvedMode& order) const;
    const TabDef* find_tab_locked(uint32_t mode, TabKey key) const;
    void flush_logs(const LogFn& fn, const std::vector<std::string>& logs) const;
    void render_tab_body(const TabDef& tab, uint32_t mode, UiOps& ops, std::vector<KilnCharEditorEvent>& out_events);

    void erase_owner_locked(KilnOwner owner, std::vector<uint64_t>* released_pool_keys);

    std::mutex mu_;
    LogFn log_fn_;
    std::set<std::string> logged_warnings_;

    std::vector<KilnOwner> revoked_;
    std::map<TabKey, TabDef> tabs_;
    std::array<ResolvedMode, 2> orders_{};  // holds keys only, invalidated on registration changes
    std::vector<TabOrderWish> tab_orders_;
    std::vector<HiddenTabsRule> hidden_tabs_;
    std::vector<PreviewEntry> previews_;
    std::vector<ImageAsset> images_;
    uint64_t next_preview_seq_ = 1;
    uint64_t next_pool_key_ = 1;
    uint32_t image_epoch_ = 0;

    bool pager_only_ = false;
    bool default_order_only_ = false;
    std::array<TabKey, 2> last_pill_{};

    // Lifecycle state
    uint32_t mode_ = KILN_CHAR_EDITOR_MODE_NONE;
    bool opening_tab_pending_ = false;
    uint16_t slot_ = 0xffffu;
    bool has_guid_ = false;
    std::array<uint8_t, 16> guid_{};
    std::array<uint8_t, KILN_CHAR_EDITOR_SETUP_BYTES> draft_{};
    std::string name_;
    uint32_t active_tab_ = 0;
    uint64_t active_mod_tab_id_ = 0;
    KilnOwner active_mod_tab_owner_ = 0;
    uint64_t frames_ = 0;
    uint64_t last_frame_seen_ = 0;
    bool barber_applied_ = false;

    const Now now_;
    OpenRequest open_{};
    bool open_disabled_ = false;
    std::atomic<bool> open_waiting_{false};
    uint64_t next_open_id_ = 1;
    KilnOwner opener_ = 0;  // who opened the barber screen that shows (0: the game's own way)
    uint64_t opener_id_ = 0;

    // Pending draft edit
    PresetTiles presets_;  // its own lock, taken inside mu_
    bool has_pending_draft_ = false;
    std::array<uint8_t, KILN_CHAR_EDITOR_SETUP_BYTES> pending_draft_{};
    bool need_sync_vanilla_selections_ = false;

    std::deque<KilnCharEditorEvent> events_;

    // Main-menu save slot snapshot (fixed storage: zero allocations on PreGame frame updates)
    uint64_t slots_generation_ = 0;
    uint16_t selected_slot_ = 0xffffu;
    uint16_t next_display_id_ = 0;
    uint32_t slot_count_ = 0;
    KilnCharEditorSlot slots_[KILN_CHAR_EDITOR_MAX_SLOTS]{};
};

}  // namespace kiln::chareditor
