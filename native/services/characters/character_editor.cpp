// SPDX-License-Identifier: MIT
// gate: binder localUi (creator and barber lifecycle, native mod tabs and 3D draft preview on this client; schema/registry/localUi.json; nothing of it reaches another player)
// gate: raw-function resolves non-function data and return-address anchors ui/UiApp, ui/BarberAppearancePrefixRet, ui/CharSelAppearancePrefixRet via api->symbol, and hooks ui/CharacterSelectionPreviews via kiln.hooks raw_detour (no gameFunctions id) to read main-menu save slot GUIDs; all other game function hooks and calls use kiln::gate::functions
// kiln.character_editor v2 (native/core/abi/services/kiln_character_editor.h, client only, 0.2.0-dev.33.18; v2,
// 1.0: open the barber screen with toggleHudScreen, the call the barber's own dialogue makes).
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <initializer_list>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <vector>

#include "../owner_retire.h"
#include "../visuals/preview_subject.h"
#include "character_editor.h"
#include "character_editor_core.h"
#include "tile_picture.h"
#include "creator_options.h"
#include "creator_options_core.h"
#include "game_functions/characters.g.h"
#include "game_functions/preview.g.h"
#include "game_functions/save.g.h"
#include "game_functions/ui.g.h"
#include "game_functions/visuals.g.h"
#include "kiln_game_enum.hpp"
#include "services/kiln_caps.h"
#include "services/kiln_content.h"
#include "services/kiln_hooks.h"
#include "services/kiln_native_image.h"
#include "services/kiln_ui.h"
#include "services/kiln_types.h"

namespace kiln::chareditor {
namespace {

namespace gf = kiln::gate::functions;

constexpr const char* kCapRoot = "ui.character_editor";
constexpr const char* kCapNative = "ui.character_editor.native";
constexpr const char* kCapController = "ui.character_editor.controller";
constexpr const char* kCapPreview = "ui.character_editor.preview";
constexpr const char* kCapOpen = "ui.character_editor.open";
constexpr const char* kCapPresets = "ui.character_editor.presets";

constexpr uintptr_t kMinUserAddr = 0x10000;  // kiln-game-value: not a game value: Win64 null-guard page floor
constexpr size_t kFrameBufCap = 0x80;        // kiln-game-value: sigdb ui/frame.lastByte (checked at ready: the frame must fit)
constexpr size_t kTextBufCap = 0x180;        // kiln-game-value: sigdb ui/text.lastDword (checked at ready: the text object must fit)
constexpr size_t kScrollLayoutRoom = 0x800;  // kiln-game-value: sigdb ui/scroll.layout_tail (checked to fit at init)
constexpr size_t kScrollParamsRoom = 0x200;  // kiln-game-value: sigdb ui/params.tail (checked to fit at init)
constexpr size_t kScrollBarRoom = 0x100;     // kiln-game-value: sigdb ui/list.bar_copy_tail (checked to fit at init)
constexpr int64_t kScrollXmm = 16;           // kiln-game-value: not a game value: the bytes one movups stores (x86)
constexpr size_t kSelectionRecordBytes = 0x30;  // kiln-game-value: sigdb preview/selection.stride (checked equal at ready)
constexpr size_t kMaxSelectionSlots = 24;    // kiln-game-value: sigdb preview/selection.count (checked at ready: at most this many)

// Layout offsets inside CustomizationPage's TabEntry (0xe50 B, docs/re/character-editor-creator.md §3, pinned by ui/BuildCustomizationTabs & @ui/CustomizationPage.tabs)
constexpr size_t kTabTypeOff = 0x00;         // kiln-game-value: sigdb ui/BuildCustomizationTabs & @ui/CustomizationPage.tabs
constexpr size_t kTabGroupOff = 0x01;        // kiln-game-value: sigdb ui/BuildCustomizationTabs (2 = skip commit/preset/reset)
constexpr size_t kTabSkipCommitOff = 0x02;   // kiln-game-value: sigdb ui/BuildCustomizationTabs
constexpr size_t kTabLabelOff = 0x08;        // kiln-game-value: sigdb ui/BuildCustomizationTabs (GameText, 24 B)
constexpr size_t kTabOptionsOff = 0x20;      // kiln-game-value: sigdb ui/BuildCustomizationTabs (SmallDynamicArray<Option, 64>)
constexpr size_t kTabOptionsInlineOff = 0x48;  // kiln-game-value: sigdb ui/BuildCustomizationTabs (inline storage +0x28 after array head)
constexpr size_t kTabOptionStride = 0x38;    // kiln-game-value: sigdb ui/BuildCustomizationTabs (Option: +0 label, +0x18 u32 id)
constexpr size_t kTabOptionIdOff = 0x18;     // kiln-game-value: sigdb ui/BuildCustomizationTabs (u32 option id)
constexpr size_t kTabColsOff = 0xe48;        // kiln-game-value: sigdb ui/BuildCustomizationTabs (u8 columns)
constexpr size_t kTabAspectOff = 0xe4c;      // kiln-game-value: sigdb ui/BuildCustomizationTabs (f32 tile aspect)
constexpr uint64_t kTabOptionsInlineCap = 64;  // kiln-game-value: sigdb ui/BuildCustomizationTabs (inline capacity)
static_assert(kTabOptionsInlineOff + kTabOptionsInlineCap * kTabOptionStride <= kTabColsOff, "inline options end before columns");

// Layout offsets inside CustomizationTabBar's stack frame at ui/CustomizationTabBarIconTap (pinned by pattern in character-editor-ui.json)
constexpr uintptr_t kTabBarSizeFromRbp = 0x4b0;  // kiln-game-value: sigdb ui/CustomizationTabBarSizeTap (movsd xmm6, [rbp+0x4b0])
constexpr intptr_t kTabBarFrameFromRbp = -0x50;  // kiln-game-value: sigdb ui/CustomizationTabBarIconTap (lea rcx, [rbp-0x50])
constexpr intptr_t kTabBarIdxFromRsp = 0x60;     // kiln-game-value: sigdb ui/CustomizationTabBarIconTap (entry.tab_index at [rsp+0x60])
constexpr intptr_t kTileFrameFromRsp = 0x40;     // kiln-game-value: sigdb ui/CustomizationTilePictureTap (lea rcx, [rsp+0x40])

// Layout of SmallDynamicArray header (data +0, count +8, cap +0x10, grow +0x18, alloc +0x20)
struct SmallArrayHeader {
    void* data;
    uint64_t count;
    uint64_t cap;
    void* grow;
    void* alloc;
};

struct ScrollLayoutSpec {
    size_t frame_node = 0;
    size_t params_size = 0;
    size_t global_focus = 0;
    size_t hot_key_mask = 0;
    uint8_t hot_keys = 0;
    size_t scroll_bar = 0;
    size_t bar_size = 0;
    size_t bar_cfg_a = 0, bar_cfg_b = 0, bar_cfg_c = 0;
    size_t cfg_a = 0, cfg_b = 0, cfg_c = 0;
    size_t bar_flag_a = 0, bar_flag_b = 0;
    size_t bar_size24[3] = {};
    size_t bar_size20 = 0;
};

struct ControllerLayout {
    int64_t open = 0, clock = 0, time = 0;
    int64_t hint_count = 0, hint_stride = 0, hint_override = 0, next_tag = 0;
};

// The stock grid's descriptor, copied into the scroll navigator at begin. Only the game stores
// the focused index. A non-null selection would make movement alone change the mod's selection.
struct NavigationParams {
    uint32_t kind = 6;                // search by rectangle, including across different grid widths
    uint32_t restore = 0;
    uint64_t initial = 0;
    uint64_t* selection = nullptr;
    uint64_t columns = 1;             // spatial mode's final group is the single Next stop
    uint32_t clamp = 1, wrap = 0;
    uint8_t enabled = 1, consume = 1, reserved[2]{};
    uint32_t horizontal = 1, vertical = 2;
    uint8_t inputs = 0x1b, repeat = 1, padding[2]{};
    uint8_t sound[16]{};
    uint8_t focus = 1, reset = 0, tail[6]{};
    void* input_parent = nullptr;
};
static_assert(sizeof(NavigationParams) == 0x58 && offsetof(NavigationParams, columns) == 0x18 &&  // kiln-game-value: sigdb @ui/ScrollNavigation.copy, ui/CustomizationOptionGrid
              offsetof(NavigationParams, inputs) == 0x34 && offsetof(NavigationParams, focus) == 0x48);

struct Layout {
    // Native UI & text
    uintptr_t ui_app = 0;
    int64_t ui_data = 0, state_ui = 0, state_play = 0, play_hud = 0;
    int64_t ui_config = 0;
    int32_t frame_bytes = 0;
    int32_t text_bytes = 0;
    int64_t desc_style = 0;
    int32_t desc_node = 0, desc_shown = 0, desc_align = 0, desc_wrap = 0;
    int32_t color_bits = 0, color_flags = 0, color_value = 0, color_flags2 = 0;
    int64_t heading_mode = 0;
    bool has_fixed_height = false;
    bool has_text_recipe = false;
    bool has_scroll = false;
    ScrollLayoutSpec scroll{};
    ControllerLayout controller{};

    // CustomizationPage / Barber
    int64_t page_draft = 0, page_modified = 0, page_current_tab = 0, tab_stride = 0, grid_resync = 0;
    int64_t draft_shown = 0;
    int64_t camera_bundle = 0, cam_creation_head = 0, cam_barber_head = 0, cam_creation_eyes = 0, cam_barber_eyes = 0,
            cam_barber_body = 0;
    int64_t barber_draft = 0;
    PresetLayout presets{};

    // Save slots
    int64_t rec_name = 0, rec_guid = 0, rec_setup = 0;
    int64_t sys_fallback_flag = 0, sys_fallback_slot = 0;

    // Preview
    uintptr_t barber_ap_ret = 0;
    uintptr_t charsel_ap_ret = 0;
    int64_t sel_slot = 0, sel_records = 0, sel_save_system = 0;
    int64_t save_records = 0, storage_stride = 0, record_size = 0, list_job = 0;
    int64_t update_gradients = 0;
    PreviewRecordLayout preview{};
};

struct HookSubs {
    gf::Subscription game_ui_frame_after;
    gf::Subscription custom_page_before;
    gf::Subscription custom_page_after;
    gf::Subscription build_tabs_after;
    gf::Subscription tab_bar_override;
    gf::Subscription tab_bar_icon_tap;
    gf::Subscription tab_bar_size;
    gf::Subscription tab_bar_heading;
    gf::Subscription option_grid_override;
    gf::Subscription barber_page_before;
    gf::Subscription barber_page_after;
    gf::Subscription push_update_before;
    gf::Subscription begin_char_after;
    gf::Subscription finish_char_before;
    gf::Subscription finish_char_after;
    gf::Subscription cancel_char_before;
    gf::Subscription cancel_char_after;
    gf::Subscription ap_before;
    gf::Subscription ap_after;
    gf::Subscription preview_update_before;
    gf::Subscription preview_gradient_tap;
    gf::Subscription open_insert_tap;  // taken at the first open()
    // Taken with the first tile a mod asks for, or the first draft with more than the game's fields.
    gf::Subscription tile_picture_tap, tile_end_tap, barber_changed_tap;
};

const KilnApi* g_api = nullptr;
KilnOwner g_owner = 0;
const KilnCapsApi* g_caps = nullptr;
const KilnHooksApi* g_hooks = nullptr;
Layout g_l;
Core& g_core = *new Core();
HookSubs& g_subs = *new HookSubs();
KilnHandle g_sel_previews_hook = 0;
void* g_sel_previews_orig = nullptr;

std::atomic<uint32_t> g_avail{0};
std::atomic<uint64_t> g_ui_frame{0};
std::atomic<bool> g_native_faulted{false};
std::atomic<bool> g_preview_faulted{false};
std::mutex g_reason_mu;
std::string g_reason = "not initialized";

std::atomic<bool> g_presets_ready{false};  // the three places above are taken

// Native image pool (lazily created on first image supply/resolve)
std::mutex g_img_mu;
const KilnNativeImageApi* g_nimg = nullptr;
KilnHandle g_img_pool = 0;
uint32_t g_img_epoch = 0;

// UI-thread scroll state & buffers for custom mod tabs (same pattern as menu_scroll.cpp)
alignas(16) uint8_t g_scroll_layout[kScrollLayoutRoom]{};
alignas(16) uint8_t g_scroll_params[kScrollParamsRoom]{};
alignas(16) uint8_t g_scroll_bar[kScrollBarRoom]{};
float g_scroll_offset = 0.0f;
uint32_t g_scroll_mode = KILN_CHAR_EDITOR_MODE_NONE;
KilnOwner g_scroll_owner = 0;
uint64_t g_scroll_tab = 0;
bool g_scroll_was_pad = false;
std::atomic<bool> g_controller_ready{false};

// Thread-local UI-thread context while inside CustomizationPage / BarberPage / Finish / Cancel / AppearancePrefix
struct PageTls {
    bool active = false;
    uint32_t mode = KILN_CHAR_EDITOR_MODE_NONE;
    void* state = nullptr;
    void* view_out = nullptr;
    void* draft = nullptr;
    uint32_t prev_tab = 0;
    uint64_t reset_pick = 0;  // the barber's Reset ran before this frame
    // This frame's tab list as BuildCustomizationTabs left it (after Kiln's append): the page indexes it with its
    // current tab without a bounds check, so a stale Kiln index is moved back before the page reads it.
    uintptr_t tabs_data = 0;
    uint64_t tab_count = kVanillaTabCount;
    bool in_barber = false;
    bool in_tab_bar = false;
    bool pad_control = false;
    bool is_opening_frame = false;
    bool has_custom_layout = false;
    bool has_bar_layout = false;
    bool slot_lost_in_grid = false;
    uint64_t page_after_bar = 0;
    TabBarLayout bar_layout{};
    std::vector<SlotAssignment> tab_slots;
    std::vector<TabBarEntryRaw> tab_bar_entries;
    std::vector<std::string> tab_bar_labels, prev_bar_labels;
    // Text handed to the game's UI (tab labels, row text) by pointer: kept for this page frame and the next, so a
    // string stays valid however many a tab draws and until the frame that used it has been rendered.
    std::deque<std::string> text_cur;
    std::deque<std::string> text_prev;
    RowStyleCache row_styles;
};
thread_local PageTls t_page;

// Mods' presets in this frame's first tab. Only the game's UI thread comes here.
struct PresetFrame {
    PresetPage page;
    bool on = false;        // the tiles may stand in this frame's list
    bool in_grid = false;   // the game draws the preset tab's grid right now
    uint64_t pictured = 0;  // the option (+1) that just got its own picture
    bool picked = false;    // told when the page has the new draft
    uint64_t key = 0, pick = 0;
};
PresetFrame* g_tiles = nullptr;

struct SaveOpTls {
    bool valid = false;
    uint16_t slot = 0xffffu;
    bool has_guid = false;
    uint8_t guid[16]{};
    bool has_setup = false;
    uint8_t setup[KILN_CHAR_EDITOR_SETUP_BYTES]{};
    std::string name;
};
thread_local SaveOpTls t_finish;
thread_local SaveOpTls t_cancel;

struct ApTls {
    kpw::Subject subject{};
    void* records_out = nullptr;
    alignas(16) uint8_t synth_setup[KILN_CHAR_EDITOR_SETUP_BYTES]{};
    alignas(16) uint8_t synth_selections[kMaxSelectionSlots * kSelectionRecordBytes]{};
};
thread_local ApTls t_ap;
thread_local bool t_editor_gradient = false;

KilnStr ks(const char* s) { return KilnStr{s, s ? std::strlen(s) : 0}; }

const KilnGateFunctionsApi* gf_api() noexcept {
    if (const auto* t = gf::bound()) return t;
    if (g_api && g_api->size >= offsetof(KilnApi, service) + sizeof(g_api->service) && g_api->service) {
        return gf::bind_from(g_api);
    }
    return nullptr;
}

void logf(int level, const char* fmt, ...) {
    if (!g_api || !g_api->log) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) g_api->log(g_owner, level, KilnStr{buf, static_cast<size_t>(std::min<int>(n, static_cast<int>(sizeof(buf) - 1)))});
}

void report_cap(const char* name, uint32_t state, uint32_t reason, const char* text) {
    if (g_caps && g_caps->report) g_caps->report(g_owner, ks(name), state, reason, ks(text));
}

bool sym(const char* name, uintptr_t* out) {
    return g_api && g_api->symbol && g_api->symbol(ks(name), out) == KILN_OK && *out != 0;
}

bool cst(const char* name, int64_t* out) { return g_api && g_api->constant && g_api->constant(ks(name), out) == KILN_OK; }

bool feat(const char* name) { return g_api && g_api->feature && g_api->feature(ks(name)); }

// ---- SEH-guarded memory helpers (no C++ destructors in __try frames) ----
bool seh_read(void* dst, uintptr_t src, size_t n) {
    if (src < kMinUserAddr) return false;
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(src), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool seh_write(uintptr_t dst, const void* src, size_t n) {
    if (dst < kMinUserAddr) return false;
    __try {
        std::memcpy(reinterpret_cast<void*>(dst), src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <typename T>
bool rd(uintptr_t addr, T& out) {
    return seh_read(&out, addr, sizeof(T));
}

template <typename T>
bool wr(uintptr_t addr, const T& val) {
    return seh_write(addr, &val, sizeof(T));
}

// Read a keen string span {const char* ptr, uint64_t len} (24-byte GameText or 16-byte span).
std::string read_name_span(const void* span) {
    if (!span) return {};
    const auto base = reinterpret_cast<uintptr_t>(span);
    uintptr_t ptr = 0;
    uint64_t len = 0;
    // kiln-game-value: kept: a keen string span is {ptr, len}, len the second 8-byte word (GameText adds a hash; kTabLabelOff's GameText, sigdb ui/BuildCustomizationTabs); 33.18 integration
    if (!rd(base, ptr) || !rd(base + 8, len) || !ptr || len == 0) return {};
    if (len > kMaxTextLen) len = kMaxTextLen;
    char buf[kMaxTextLen + 1]{};
    if (!seh_read(buf, ptr, static_cast<size_t>(len))) return {};
    return std::string(buf, static_cast<size_t>(len));
}

// Read CharacterRecord's inline name field (at record + rec_name: {ptr, len, ...} or inline C-string).
std::string read_record_name(uintptr_t rec) {
    if (rec < kMinUserAddr) return {};
    // CharacterRecord +0x10 is a SmallString / TextBuffer: try pointer+len first, fall back to short inline bytes.
    const uintptr_t field = rec + static_cast<uintptr_t>(g_l.rec_name);
    uintptr_t ptr = 0;
    uint64_t len = 0;
    // kiln-game-value: kept: the record's name is a keen string span {ptr, len}, len the second 8-byte word (as read_name_span); 33.18 integration
    if (rd(field, ptr) && rd(field + 8, len) && ptr >= kMinUserAddr && len > 0 && len <= kMaxTextLen) {
        char buf[kMaxTextLen + 1]{};
        if (seh_read(buf, ptr, static_cast<size_t>(len))) return std::string(buf, static_cast<size_t>(len));
    }
    return {};
}

// ---- Native image pool bridge ----
const KilnNativeImageApi* ensure_image_pool() {
    std::lock_guard lk(g_img_mu);
    if (!g_nimg && g_api && g_api->service) {
        g_nimg = static_cast<const KilnNativeImageApi*>(
            g_api->service(KilnStr{KILN_NATIVE_IMAGE_SERVICE, sizeof(KILN_NATIVE_IMAGE_SERVICE) - 1}, KILN_NATIVE_IMAGE_VERSION));
    }
    if (!g_nimg) return nullptr;
    if (!g_img_pool && g_nimg->pool_create) {
        KilnHandle h = 0;
        if (g_nimg->pool_create(g_owner, &h) == KILN_OK && h != 0) {
            g_img_pool = h;
            g_avail.fetch_or(KILN_CHAR_EDITOR_AVAIL_IMAGES, std::memory_order_relaxed);
        }
    }
    return g_img_pool ? g_nimg : nullptr;
}

// Releases pool keys the core dropped (re-supplied, cleared or retired images). No pool yet: nothing was uploaded.
void release_pool_keys(const uint64_t* keys, size_t n) {
    if (n == 0) return;
    const KilnNativeImageApi* nimg = nullptr;
    KilnHandle pool = 0;
    {
        std::lock_guard lk(g_img_mu);
        nimg = g_nimg;
        pool = g_img_pool;
    }
    if (!nimg || !nimg->release || !pool) return;
    for (size_t i = 0; i < n; ++i) {
        if (keys[i]) nimg->release(pool, keys[i]);
    }
}

void pump_image_uploads() {
    const uint64_t frame = g_ui_frame.load(std::memory_order_relaxed);
    uint32_t cur_epoch = 0;
    {
        std::lock_guard lk(g_img_mu);
        cur_epoch = g_img_epoch;
    }
    if (!g_core.has_pending_image_uploads(cur_epoch, frame)) return;  // every UI frame: no pool is made before an image is
    const KilnNativeImageApi* nimg = ensure_image_pool();
    KilnHandle pool = 0;
    {
        std::lock_guard lk(g_img_mu);
        cur_epoch = g_img_epoch;
        pool = g_img_pool;
    }
    g_core.pump_image_uploads(
        cur_epoch, frame,
        [nimg, pool](const ImageAsset& a, uint32_t* status, uint32_t* why) -> KilnResult {
            if (!nimg || !nimg->supply || !pool) {
                *status = kNativeImageSupplyDeferred;
                *why = 4u;  // not ready
                return KILN_OK;
            }
            const auto rc = nimg->supply(pool, a.pool_key, a.width, a.height, a.rgba8->data(), a.width * 4u, status, why);
            // A mod can replace or release a picture while the unlocked batch is in flight. Its old key
            // must not be resurrected by an upload which finished after the release.
            if (rc == KILN_OK && *status == kNativeImageSupplyAccepted && nimg->release &&
                g_core.lookup_image_pool_key(a.owner, a.key) != a.pool_key)
                nimg->release(pool, a.pool_key);
            return rc;
        },
        [](const ImageAsset& a, uint32_t why) {
            logf(KILN_LOG_WARN, "character_editor: picture key %llu (%ux%u) could not be uploaded: %s",
                 static_cast<unsigned long long>(a.key), a.width, a.height, native_image_refusal_reason(why));
        });
}

uint32_t resolve_native_image_for_widget(KilnOwner owner, uint64_t image_key, const void* widget) {
    if (!owner || image_key == 0 || !widget) return 0;
    const uint64_t pool_key = g_core.lookup_image_pool_key(owner, image_key);
    if (!pool_key) return 0;
    const KilnNativeImageApi* nimg = ensure_image_pool();
    if (!nimg || !nimg->resolve) return 0;
    KilnHandle pool = 0;
    {
        std::lock_guard lk(g_img_mu);
        pool = g_img_pool;
    }
    KilnNativeImageUse use{};
    use.size = sizeof(use);
    if (nimg->resolve(pool, pool_key, widget, &use) != KILN_OK) return 0;
    bool moved = false;
    {
        std::lock_guard lk(g_img_mu);
        if (use.epoch != g_img_epoch) {
            g_img_epoch = use.epoch;
            moved = true;
        }
    }
    if (moved) {
        g_core.note_image_epoch_moved(use.epoch);
        pump_image_uploads();
    } else if (use.state == KILN_NIMG_MISSING) {
        // A single eviction or failed GPU upload does not change the pool epoch. Retry just this key.
        g_core.defer_image_uploads(&pool_key, 1, g_ui_frame.load(std::memory_order_relaxed), false, use.epoch);
    }
    return use.state == KILN_NIMG_READY ? use.ui_id : 0u;
}

// ---- Fault handling ----
void disable_controller(const char* why) {
    if (!g_controller_ready.exchange(false)) return;
    report_cap(kCapController, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_FAULTED, why);
    logf(KILN_LOG_WARN, "character_editor: controller unavailable on mod tabs, mouse still active (%s)", why);
}

void disable_native_tabs(const char* why) {
    if (g_native_faulted.exchange(true)) return;
    g_controller_ready.store(false);
    report_cap(kCapController, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_FAULTED, why);
    g_avail.fetch_and(~KILN_CHAR_EDITOR_AVAIL_NATIVE_TABS, std::memory_order_relaxed);
    {
        std::lock_guard lk(g_reason_mu);
        g_reason = why;
    }
    logf(KILN_LOG_WARN, "character_editor: native tabs disabled for this session: %s", why);
    report_cap(kCapNative, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_FAULTED, why);
}

void disable_preview(const char* why) {
    if (g_preview_faulted.exchange(true)) return;
    g_avail.fetch_and(~KILN_CHAR_EDITOR_AVAIL_PREVIEW, std::memory_order_relaxed);
    logf(KILN_LOG_WARN, "character_editor: draft preview disabled for this session: %s", why);
    report_cap(kCapPreview, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_FAULTED, why);
}

void disable_presets(const char* why) {
    if (!(g_avail.fetch_and(~KILN_CHAR_EDITOR_AVAIL_PRESETS, std::memory_order_relaxed) & KILN_CHAR_EDITOR_AVAIL_PRESETS)) return;
    g_presets_ready.store(false, std::memory_order_relaxed);
    g_core.presets().clear();
    logf(KILN_LOG_WARN, "character_editor: mods' presets in the first tab are off for this session: %s", why);
    report_cap(kCapPresets, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_FAULTED, why);
}

// ---- Opening the barber screen (docs/re/character-editor-creator.md "Opening and closing the barber screen") ----
void disable_open(const char* why) {
    if (!(g_avail.fetch_and(~KILN_CHAR_EDITOR_AVAIL_OPEN, std::memory_order_relaxed) & KILN_CHAR_EDITOR_AVAIL_OPEN)) return;
    g_core.disable_open();
    logf(KILN_LOG_WARN, "character_editor: opening the barber screen is off for this session: %s", why);
    report_cap(kCapOpen, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_FAULTED, why);
}

// The screens by the running build's own names. kiln.types can load after this service: asked again until it knows them.
// UI thread only.
struct HudNames {
    int64_t in_game = -1, no_ui = -1, barber = -1;
};
const HudNames& hud_names() {
    static HudNames n;
    if (n.in_game < 0 || n.barber < 0) {
        constexpr const char* kEnum = "keen::HudScreenType";
        const KilnTypesApi* t = kiln::game_enum::types(g_api);
        n.in_game = kiln::game_enum::value(t, kEnum, "InGame");
        n.no_ui = kiln::game_enum::value(t, kEnum, "NoUi");
        n.barber = kiln::game_enum::value(t, kEnum, "CharacterCustomization");
    }
    return n;
}

uint32_t client_session() {
    KilnSessionInfo info{};
    info.size = sizeof(info);
    if (g_api->session(&info) != KILN_OK || !info.worlds[KILN_WORLD_CLIENT]) return 0;
    return info.sessions[KILN_WORLD_CLIENT];
}

// kiln.ui.screen is the previous completed frame. Use the same UiApp for the live HUD and for the command.
OpenView read_open_view(uintptr_t app, const HudNames& names) {
    OpenView v;
    uintptr_t data = 0, state = 0, play = 0;
    uint8_t page = 0, hud = 0;
    if (!app || !rd(app + g_l.ui_data, data) || !data || !rd(data, state)) return v;
    if (state && !rd(state + g_l.state_ui, page)) return v;
    if (page == KILN_UI_STATE_PLAY && !rd(state + g_l.state_play, play)) return v;
    if (play && !rd(play + g_l.play_hud, hud)) return v;
    v.readable = names.in_game >= 0 && names.barber > 0 && names.barber <= 0xff;
    v.in_play = play != 0;
    v.hud = hud;
    v.in_game = names.in_game;
    v.no_ui = names.no_ui;
    return v;
}

// Inside the game's UI frame, where *UiApp is set (the game clears it at the frame's end): the only place this may run.
void hk_open_insert(const gf::ui::gameUiFrame::tap_confirmInsert::Event&) {
    if (!g_core.open_waiting() || !(g_avail.load(std::memory_order_relaxed) & KILN_CHAR_EDITOR_AVAIL_OPEN)) return;
    const HudNames& names = hud_names();
    uintptr_t app = 0;
    if (!rd(g_l.ui_app, app)) app = 0;
    const auto view = read_open_view(app, names);
    const auto id = g_core.open_step(view, client_session());
    if (!id) return;
    const auto result = gf::ui::entityScreenToggle::call(gf_api(), g_owner, reinterpret_cast<void*>(app), static_cast<uint8_t>(names.barber));
    if (!result.ok()) disable_open("the game's toggleHudScreen faulted");
    else if (!static_cast<uint8_t>(result.value)) g_core.open_rejected(id);  // only AL holds the game's answer
}

// After a UI frame with a request waiting: takes the place inside the frame at the first one, never before.
void install_open() {
    if (!(g_avail.load(std::memory_order_relaxed) & KILN_CHAR_EDITOR_AVAIL_OPEN)) return;
    if (g_subs.open_insert_tap.ok()) return;
    g_subs.open_insert_tap =
        gf::ui::gameUiFrame::tap_confirmInsert::observe(gf_api(), g_owner, &hk_open_insert, 0, 0, "chareditor.open",
            [](KilnHandle) { disable_open("the barber screen's UI frame hook faulted"); });
    if (!g_subs.open_insert_tap.ok()) disable_open("kiln.gate.functions refused the place inside the UI frame");
}

// ---- Native UI widget implementation over kiln::gate::functions ----
uint64_t pack_f2(float a, float b) {
    uint64_t v = 0;
    std::memcpy(&v, &a, 4);
    std::memcpy(reinterpret_cast<uint8_t*>(&v) + 4, &b, 4);
    return v;
}

const char* keep_ui_text(std::string_view s, uint64_t* out_len, uint64_t* out_hash) {
    t_page.text_cur.emplace_back(s);  // deque: earlier elements never move
    const std::string& kept = t_page.text_cur.back();
    if (out_len) *out_len = kept.size();
    if (out_hash) *out_hash = fnv1a64(kept);
    return kept.c_str();
}

uintptr_t text_style_ptr() {
    uintptr_t app = 0, cfg = 0;
    if (!g_l.has_text_recipe || !rd(g_l.ui_app, app) || !app || !rd(app + static_cast<uintptr_t>(g_l.ui_config), cfg) || !cfg)
        return 0;
    return cfg + static_cast<uintptr_t>(g_l.desc_style);
}

bool style_scroll_params(uint8_t* params, uint8_t* bar, uintptr_t cfg, const ScrollLayoutSpec& L) {
    if (!seh_read(bar + L.bar_cfg_a, cfg + L.cfg_a, 2u * static_cast<size_t>(kScrollXmm)) ||
        !seh_read(bar + L.bar_cfg_b, cfg + L.cfg_b, 2u * static_cast<size_t>(kScrollXmm)) ||
        !seh_read(bar + L.bar_cfg_c, cfg + L.cfg_c, sizeof(uint64_t)))
        return false;
    bar[L.bar_flag_a] = 1u;
    bar[L.bar_flag_b] = 1u;
    const float big = 24.0f, small = 20.0f;
    for (size_t at : L.bar_size24) std::memcpy(bar + at, &big, sizeof(big));
    std::memcpy(bar + L.bar_size20, &small, sizeof(small));
    std::memcpy(params + L.scroll_bar, bar, L.bar_size);
    params[L.global_focus] = 1u;
    params[L.hot_key_mask] |= L.hot_keys;
    return true;
}

// Offsets only. Follow reflected base classes just like game_art.cpp. A size match alone
// is insufficient here because these fields go straight to native drawing functions.
size_t bundle_offset(const KilnTypesApi& types, std::string_view path, std::string_view leaf, size_t bytes) {
    const KilnType* type = types.type_by_name(ks("keen::FbUiBundle"));
    KilnTypeInfo root{};
    root.size = sizeof(root);
    if (!type || types.type_info(type, &root) != KILN_OK) return 0;
    size_t at = 0;
    while (!path.empty()) {
        const auto dot = path.find('.');
        const auto name = path.substr(0, dot);
        const KilnType* next = nullptr;
        for (unsigned depth = 0; type && !next && depth < 16; ++depth) {
            KilnTypeInfo info{};
            info.size = sizeof(info);
            if (types.type_info(type, &info) != KILN_OK || info.kind != KILN_TYPE_STRUCT) return 0;
            for (uint32_t i = 0; i < info.field_count; ++i) {
                KilnTypeField f{};
                if (types.type_field(type, i, &f) != KILN_OK || !f.name.ptr ||
                    std::string_view(f.name.ptr, f.name.len) != name) continue;
                if (f.offset >= root.type_size - at) return 0;
                at += f.offset;
                next = f.type;
                break;
            }
            type = info.inner;
        }
        if (!next) return 0;
        type = next;
        if (dot == std::string_view::npos) break;
        path.remove_prefix(dot + 1);
    }
    KilnTypeInfo info{};
    info.size = sizeof(info);
    if (types.type_info(type, &info) != KILN_OK || !info.qualified_name.ptr ||
        std::string_view(info.qualified_name.ptr, info.qualified_name.len) != leaf ||
        info.type_size != bytes || bytes > root.type_size - at) return 0;
    return at;
}

size_t bundle_string_offset(const KilnTypesApi& types, std::string_view path) {
    if (const size_t off = bundle_offset(types, path, "keen::string", StyleCopy::kBlobStringBytes)) return off;
    return bundle_offset(types, path, "keen::BlobString", StyleCopy::kBlobStringBytes);
}

struct ArtOffsets {
    size_t corner, gold, tile, selected, shadow;
    size_t panel, outline, pattern, arrow, dark, lit, pattern_colour;
    size_t rail, knob;
    size_t on, off, sound;
    size_t regular, ident, use_variant, bold, use_upper, upper, use_size, size, small;

    explicit ArtOffsets(const KilnTypesApi& t)
        : corner(bundle_offset(t, "menu.fancyBox.cornerSize", "keen::float32", sizeof(float))),
          gold(bundle_offset(t, "menu.fancyBox.frameColor", "keen::UiColor", sizeof(UiTint))),
          tile(bundle_offset(t, "menu.characterCreationOptionFrame", "keen::UiNineSliceTexture", sizeof(NineSlice))),
          selected(bundle_offset(t, "menu.fancyBox.frameFullSimpleBold", "keen::UiNineSliceTexture", sizeof(NineSlice))),
          shadow(bundle_offset(t, "primitives.boxInnerGlow", "keen::UiNineSliceTexture", sizeof(NineSlice))),
          panel(bundle_offset(t, "menu.fancyBox.backgroundShapeFrameFullSimple", "keen::UiNineSliceTexture", sizeof(NineSlice))),
          outline(bundle_offset(t, "menu.fancyBox.frameFullSimple", "keen::UiNineSliceTexture", sizeof(NineSlice))),
          pattern(bundle_offset(t, "menu.fancyBox.backgroundPattern", "keen::UiTexture", 16)),
          arrow(bundle_offset(t, "icons.genericIcons.arrowRight", "keen::UiTexture", 16)),
          dark(bundle_offset(t, "menu.fancyBox.backgroundColorDark", "keen::UiColor", sizeof(UiTint))),
          lit(bundle_offset(t, "menu.fancyBox.backgroundColor", "keen::UiColor", sizeof(UiTint))),
          pattern_colour(bundle_offset(t, "menu.fancyBox.backgroundPatternColor", "keen::UiColor", sizeof(UiTint))),
          rail(bundle_offset(t, "primitives.separatorLineHorizontalLeftHeavy", "keen::UiTexture", 16)),
          knob(bundle_offset(t, "primitives.diamond", "keen::UiTexture", 16)),
          on(bundle_offset(t, "locatags.menuStrings.settings.settingOn", "keen::UiLocaTagReference", 16)),
          off(bundle_offset(t, "locatags.menuStrings.settings.settingOff", "keen::UiLocaTagReference", 16)),
          sound(bundle_offset(t, "sounds.menu.settingWidgetToggle", "keen::SoundContainerReference", 16)),
          regular(bundle_offset(t, "namedStyles.defaultStyle", "keen::UiCharacterStyle", StyleCopy::kStyleBytes)),
          ident(bundle_string_offset(t, "namedStyles.defaultStyle.identifier")),
          use_variant(bundle_offset(t, "namedStyles.defaultStyle.activeProperties.variant", "keen::bool", 1)),
          bold(bundle_offset(t, "namedStyles.defaultStyle.bold", "keen::bool", 1)),
          use_upper(bundle_offset(t, "namedStyles.defaultStyle.activeProperties.uppercase", "keen::bool", 1)),
          upper(bundle_offset(t, "namedStyles.defaultStyle.uppercase", "keen::bool", 1)),
          use_size(bundle_offset(t, "namedStyles.defaultStyle.activeProperties.size", "keen::bool", 1)),
          size(bundle_offset(t, "namedStyles.defaultStyle.fontSize", "keen::float32", sizeof(float))),
          small(bundle_offset(t, "fontSizes.small", "keen::float32", sizeof(float))) {}
};

const ArtOffsets* art_offsets() {
    if (!g_api || !g_api->service) return nullptr;
    const auto* t = static_cast<const KilnTypesApi*>(g_api->service(ks(KILN_TYPES_SERVICE), 1));
    if (!t || t->header.size < offsetof(KilnTypesApi, type_field) + sizeof(t->type_field) ||
        !t->type_by_name || !t->type_info || !t->type_field) return nullptr;
    static const ArtOffsets fields(*t);
    return &fields;
}

template <typename T>
T read_field(uintptr_t cfg, size_t offset) {
    T v{};
    return cfg && offset && rd(cfg + offset, v) ? v : T{};
}

struct BundleRef {
    uint8_t bytes[16];
    bool valid() const {
        for (auto b : bytes) if (b) return true;
        return false;
    }
};

// UiTexture has only an image reference. Zero source and destination edges select one unstretched UV region.
NineSlice simple_texture(uintptr_t cfg, size_t offset) {
    NineSlice texture{};
    if (!cfg || !offset || !rd(cfg + offset, texture.image)) return {};
    return texture;
}

class GameUiOps final : public UiOps {
public:
    explicit GameUiOps(const KilnGateFunctionsApi* api) : api_(api) {
        // Reserve stable frame pool on stack/member vector (fixed capacity, never reallocates while frames open)
        frames_.resize(kMaxOpenFrames);
    }

    bool faulted() const noexcept { return faulted_; }

    uintptr_t begin_scroll(KilnOwner owner, uint64_t tab) override {
        if (faulted_ || scroll_open_) return 0;
        if (!g_l.has_scroll) {
            plain("scroll layout unavailable");
            return 0;
        }
        // A slot can change hands or show multiple tabs under More. Bind the offset to the actual page.
        const bool changed = owner != g_scroll_owner || tab != g_scroll_tab;
        if (changed) {
            g_scroll_offset = 0;
            g_scroll_owner = owner;
            g_scroll_tab = tab;
        }
        uintptr_t app = 0, cfg = 0;
        if (!rd(g_l.ui_app, app) || !app || !rd(app + static_cast<uintptr_t>(g_l.ui_config), cfg) || !cfg) return 0;
        std::memset(g_scroll_params, 0, sizeof(g_scroll_params));
        if (!gf::ui::scrollParamsInit::call(api_, g_owner, g_scroll_params).ok()) return 0;
        std::memset(g_scroll_bar, 0, sizeof(g_scroll_bar));
        if (!gf::ui::scrollbarParamsInit::call(api_, g_owner, g_scroll_bar).ok()) return 0;
        if (!style_scroll_params(g_scroll_params, g_scroll_bar, cfg, g_l.scroll)) return 0;
        std::memset(g_scroll_layout, 0, sizeof(g_scroll_layout));
        if (!gf::ui::scrollLayoutBegin::call(api_, g_owner, g_scroll_layout, static_cast<uint8_t>(1u),
                                             &g_scroll_offset, nullptr, g_scroll_params)
                 .ok()) {
            mark_fault();
            return 0;
        }
        scroll_open_ = true;
        void* outer = nullptr;
        std::memcpy(&outer, g_scroll_layout + g_l.scroll.frame_node, sizeof(outer));
        if (outer) gf::ui::nodeSize::call(api_, g_owner, outer, pack_f2(1.0f, 1.0f));
        if (g_controller_ready.load(std::memory_order_relaxed))
            begin_navigation(reinterpret_cast<void*>(app), changed || !g_scroll_was_pad);
        g_scroll_was_pad = gamepad_active();
        const auto sp = gf::ui::scrollLayoutSpeed::call(api_, g_owner, g_scroll_layout);
        if (sp.ok()) gf::ui::scrollLayoutSetSpeed::call(api_, g_owner, g_scroll_layout, sp.value);
        return 1u;
    }

    void end_scroll(uintptr_t handle) override {
        if (handle == 0 || !scroll_open_) return;
        scroll_open_ = false;
        pad_app_ = nullptr;
        if (!gf::ui::scrollLayoutEnd::call(api_, g_owner, g_scroll_layout).ok()) faulted_ = true;
    }

    bool gamepad_active() const override { return pad_app_ != nullptr; }

    float register_node(uintptr_t h) override {
        if (!pad_app_ || faulted_ || !h || h > top_) return 0;
        auto* frame = frames_[h - 1].bytes;
        auto* node = read_node(frame);
        if (!node) return 0;
        // Register before any visibility or art tests. Registration takes a node, focus/actions take the frame.
        if (!gf::ui::registerNavigationNode::call(api_, g_owner, pad_app_, node).ok()) {
            pad_fault("node registration failed");
            return 0;
        }
        const auto focused = gf::ui::frameFocused::call(api_, g_owner, frame, uint8_t{1});
        if (!focused.ok()) {
            pad_fault("frame focus unavailable");
            return 0;
        }
        return focused.value ? pad_glow_ : 0.0f;
    }

    bool take_action(uintptr_t h, uint8_t action) override {
        if (!pad_app_ || faulted_ || !h || h > top_) return false;
        // Settings uses repeat on the two horizontal directions, single press on accept.
        const uint8_t repeat = action ? 1 : 0;
        const auto result = gf::ui::frameAction::call(api_, g_owner, frames_[h - 1].bytes, action, uint8_t{1}, repeat);
        if (!result.ok()) {
            pad_fault("frame action unavailable");
            return false;
        }
        t_page.pad_control = true;
        return result.value != 0;
    }

    uintptr_t begin_vstack(float spacing) override {
        if (faulted_ || top_ >= kMaxOpenFrames) return 0;
        uint8_t* f = frames_[top_].bytes;
        std::memset(f, 0, sizeof(FrameSlot));
        if (!gf::ui::vstack::call(api_, g_owner, f, spacing).ok()) return mark_fault(), 0;
        void* node = read_node(f);
        if (node) {
            // UiNodeAlign sets this node's alignment. The game's grid sets its parent's child alignment.
            if (scroll_open_ && !top_) {
                const uint16_t align = 0x0102u;
                gf::ui::nodeAlign::call(api_, g_owner, node, &align);
            }
            gf::ui::nodeSize::call(api_, g_owner, node, pack_f2(1.0f, 0.0f));
        }
        return ++top_;
    }

    uintptr_t begin_grid(uint32_t cols, float spacing_x, float spacing_y) override {
        if (faulted_ || top_ >= kMaxOpenFrames) return 0;
        uint8_t* f = frames_[top_].bytes;
        std::memset(f, 0, sizeof(FrameSlot));
        if (!gf::ui::gridLayout::call(api_, g_owner, f, cols, pack_f2(spacing_x, spacing_y)).ok()) return mark_fault(), 0;
        void* node = read_node(f);
        if (node) gf::ui::nodeSize::call(api_, g_owner, node, pack_f2(1.0f, 0.0f));
        return ++top_;
    }

    uintptr_t begin_columns(uint32_t cols, float gap) override {
        const auto h = begin_grid(cols, gap, 0);
        if (h) {
            if (auto* node = read_node(frames_[h - 1].bytes))
                gf::ui::nodeSize::call(api_, g_owner, node, pack_f2(1.0f, 1.0f));
        }
        return h;
    }

    uintptr_t begin_child(uint64_t id, float fixed_height, float pad_l, float pad_t, float pad_r, float pad_b) override {
        if (faulted_ || top_ >= kMaxOpenFrames) return 0;
        uint8_t* f = frames_[top_].bytes;
        std::memset(f, 0, sizeof(FrameSlot));
        if (!gf::ui::childFrame::call(api_, g_owner, f, id).ok()) return mark_fault(), 0;
        void* node = read_node(f);
        if (node) {
            if (fixed_height > 0.0f && g_l.has_fixed_height) {
                gf::ui::nodeSize::call(api_, g_owner, node, pack_f2(1.0f, 0.0f));
                gf::ui::nodeFixedHeight::call(api_, g_owner, node, fixed_height);
            } else {
                gf::ui::nodeSize::call(api_, g_owner, node, pack_f2(1.0f, 1.0f));
            }
            if (pad_l != 0.0f || pad_t != 0.0f || pad_r != 0.0f || pad_b != 0.0f) {
                alignas(16) float margins[4] = {pad_l, pad_t, pad_r, pad_b};
                gf::ui::nodeMargins::call(api_, g_owner, node, margins);
            }
        }
        return ++top_;
    }

    uintptr_t begin_bottom_strip(uint64_t id, float height) override {
        if (faulted_ || top_ >= kMaxOpenFrames) return 0;
        uint8_t* f = frames_[top_].bytes;
        std::memset(f, 0, sizeof(FrameSlot));
        if (!gf::ui::childFrame::call(api_, g_owner, f, id).ok()) return mark_fault(), 0;
        void* node = read_node(f);
        if (node) {
            uint16_t align = 0x0302u;  // horizontal Center, vertical End (flush along bottom edge)
            gf::ui::nodeAlign::call(api_, g_owner, node, &align);
            gf::ui::nodeSize::call(api_, g_owner, node, pack_f2(1.0f, 0.0f));
            if (height > 0.0f && g_l.has_fixed_height) {
                gf::ui::nodeFixedHeight::call(api_, g_owner, node, height);
            }
        }
        return ++top_;
    }

    void end_frame(uintptr_t handle) override {
        if (handle == 0 || handle > top_) return;
        uint8_t* f = frames_[handle - 1].bytes;
        if (!gf::ui::frameEnd::call(api_, g_owner, f).ok()) faulted_ = true;
        top_ = static_cast<size_t>(handle - 1);
    }

    void plain(const char* reason) override {
        static std::atomic_flag logged = ATOMIC_FLAG_INIT;
        if (!logged.test_and_set(std::memory_order_relaxed))
            logf(KILN_LOG_WARN, "character_editor: using a plain control (%s)", reason);
    }

    const EditorArt* art() override {
        if (!art_read_) {
            art_read_ = true;
            const auto* a = offsets();
            const uintptr_t cfg = config_;
            if (a && gf::ui::drawNine::is_resolved(api_) && gf::ui::nodeRect::is_resolved(api_)) {
                art_.corner = read_field<float>(cfg, a->corner);
                art_.gold = read_field<UiTint>(cfg, a->gold);
                art_.tile = read_field<NineSlice>(cfg, a->tile);
                art_.selected = read_field<NineSlice>(cfg, a->selected);
                art_.shadow = read_field<NineSlice>(cfg, a->shadow);
                art_.panel = read_field<NineSlice>(cfg, a->panel);
                art_.outline = read_field<NineSlice>(cfg, a->outline);
                art_.pattern = simple_texture(cfg, a->pattern);
                art_.arrow = simple_texture(cfg, a->arrow);
                art_.rail = simple_texture(cfg, a->rail);
                art_.knob = simple_texture(cfg, a->knob);
                art_.dark = read_field<UiTint>(cfg, a->dark);
                art_.lit = read_field<UiTint>(cfg, a->lit);
                art_.pattern_colour = read_field<UiTint>(cfg, a->pattern_colour);
            }
        }
        return art_.corner > 0 && art_.corner <= 256 ? &art_ : nullptr;
    }

    bool frame_rect(uintptr_t h, UiRect& rect) override {
        if (faulted_ || !h || h > top_) return false;
        void* node = read_node(frames_[h - 1].bytes);
        if (!node) return false;
        auto r = gf::ui::nodeRect::call(api_, g_owner, node);
        if (!r.ok() || !r.value || !rd(reinterpret_cast<uintptr_t>(r.value), rect)) {
            plain("UI layout unavailable");
            return false;
        }
        // An empty first layout is normal. Never submit invalid geometry to the renderer.
        return std::isfinite(rect.x) && std::isfinite(rect.y) && rect.w > 0 && rect.w <= 32768 &&
               rect.h > 0 && rect.h <= 32768;
    }

    bool hovered(uintptr_t h) override {
        if (faulted_ || !h || h > top_ || !read_node(frames_[h - 1].bytes)) return false;
        const auto result = gf::ui::frameHovered::call(api_, g_owner, frames_[h - 1].bytes, uint8_t{1});
        if (!result.ok()) plain("hover unavailable");
        return result.ok() && result.value != 0;
    }

    bool draw_nine(uintptr_t h, UiRect rect, const NineSlice& texture, float edge, UiTint tint) override {
        if (faulted_ || !h || h > top_ || !read_node(frames_[h - 1].bytes) || !texture.valid() ||
            !tint.valid() || !(rect.w > 0 && rect.h > 0)) return false;
        alignas(16) const float edges[] = {edge, edge, edge, edge};
        alignas(16) const UiRect dst = rect;
        alignas(16) const NineSlice src = texture;
        uint64_t packed = 0;
        std::memcpy(&packed, &tint, sizeof(packed));
        return gf::ui::drawNine::call(api_, g_owner, frames_[h - 1].bytes, &dst, &src, edges, packed).ok();
    }

    bool fill_rect(uintptr_t handle, uint32_t abgr, float intensity) override {
        if (faulted_ || handle == 0 || handle > top_) return false;
        UiTint tint{abgr, intensity};
        if (!gf::ui::fillRect::call(api_, g_owner, frames_[handle - 1].bytes, &tint).ok()) return mark_fault(), false;
        return true;
    }

    bool draw_image(uintptr_t handle, uint32_t ui_image_id, uint32_t abgr, float intensity) override {
        if (faulted_ || handle == 0 || handle > top_ || ui_image_id == 0) return false;
        UiTint tint{abgr, intensity};
        if (!gf::ui::drawImage::call(api_, g_owner, frames_[handle - 1].bytes, &ui_image_id, &tint).ok()) return mark_fault(), false;
        return true;
    }

    bool draw_text(std::string_view text, uint32_t abgr, bool small_text, bool centered) override {
        return draw_text_at(text, abgr, small_text, centered ? 0x0202u : 0x0101u, false);
    }

    bool draw_text_fitted(std::string_view text, uint32_t abgr, bool small_text, uint16_t align) override {
        return draw_text_at(text, abgr, small_text, align, true);
    }

    bool row_text(std::string_view text, uint32_t abgr, bool small, uint16_t align, bool bold) override {
        const auto style = row_style(bold, small);
        if (!style) plain("default text style unavailable");
        return draw_text_at(text, abgr, false, align, true, style);
    }

    std::string toggle_text(bool on) override {
        const auto* a = offsets();
        const auto tag = read_field<BundleRef>(config_, a ? (on ? a->on : a->off) : 0);
        return localized(tag, UiOps::toggle_text(on));
    }

    std::string next_text() override {
        offsets();
        const auto tag = read_field<BundleRef>(config_, static_cast<size_t>(g_l.controller.next_tag));
        return localized(tag, UiOps::next_text());
    }

    std::string localized(const BundleRef& tag, std::string fallback) {
        if (tag.valid()) {
            const auto* content = static_cast<const KilnContentApi*>(g_api->service(ks(KILN_CONTENT_SERVICE), 4));
            if (content && content->header.size >= offsetof(KilnContentApi, text) + sizeof(content->text) && content->text) {
                uint32_t id = 2166136261u;
                for (uint8_t byte : tag.bytes) id = (id ^ byte) * 16777619u;
                char text[kMaxTextLen + 1]{};
                size_t len = 0;
                if (content->text(id, text, sizeof(text), &len) == KILN_OK && len && len < sizeof(text))
                    return std::string(text, len);
            }
        }
        plain("localized control text unavailable");
        return fallback;
    }

    void toggle_sound() override {
        const auto* a = offsets();
        alignas(16) const auto ref = read_field<BundleRef>(config_, a ? a->sound : 0);
        if (!ref.valid() || !gf::ui::playSound::call(api_, g_owner, reinterpret_cast<void*>(app_), ref.bytes).ok())
            plain("switch sound unavailable");
    }

    // Low byte horizontal, high byte vertical. Mode 3 clips without adding preferred width to a grid.
    bool draw_text_at(std::string_view text, uint32_t abgr, bool small_text, uint16_t align, bool clip_fit = false,
                      uintptr_t style = 0) {
        if (faulted_ || text.empty()) return false;
        if (!g_l.has_text_recipe) {
            plain("text layout unavailable");
            return false;
        }
        // The bare size-override bit picks the text object's constructor value (12), not fontSizes.small.
        // Use the reflected style for captions too, falling back to the normal description style.
        if (!style && small_text) style = row_style(false, true);
        if (!style) style = text_style_ptr();
        if (!style) return false;
        alignas(16) uint8_t obj[kTextBufCap]{};
        GameTextView tv{};
        tv.ptr = keep_ui_text(text, &tv.len, &tv.hash);
        if (!gf::ui::nativeTextLine::call(api_, g_owner, obj, &tv, reinterpret_cast<const void*>(style),
                                          native_text_line_mode(clip_fit))
                 .ok())
            return mark_fault(), false;
        void* node = nullptr;
        std::memcpy(&node, obj + g_l.desc_node, sizeof(node));
        obj[g_l.desc_shown] = 1;
        if (node) {
            gf::ui::nodeAlign::call(api_, g_owner, node, &align);
            std::memcpy(obj + g_l.desc_align, &align, 2);
            obj[g_l.desc_wrap] = native_text_wrap_flag(clip_fit);
            gf::ui::nodeSize::call(api_, g_owner, node, pack_f2(1.0f, 0.0f));
        }
        uint16_t flags = 0;
        std::memcpy(&flags, obj + g_l.color_flags, 2);
        if (abgr != 0) {
            obj[g_l.color_bits] |= 1;
            flags |= 0x40;
            UiTint tint{abgr, 1.0f};
            std::memcpy(obj + g_l.color_value, &tint, sizeof(tint));
            const uint16_t zero = 0;
            std::memcpy(obj + g_l.color_flags2, &zero, 2);
        }
        std::memcpy(obj + g_l.color_flags, &flags, 2);
        if (!gf::ui::nativeTextDraw::call(api_, g_owner, obj).ok()) return mark_fault(), false;
        return true;
    }

    bool pointer_x(uintptr_t h, float& x) override {
        if (faulted_ || !h || h > top_ || !read_node(frames_[h - 1].bytes)) return false;
        float xy[2]{};
        auto pos = gf::ui::frameMousePos::call(api_, g_owner, frames_[h - 1].bytes, xy);
        if (!pos.ok() || pos.value != xy || !std::isfinite(xy[0])) {
            plain("slider drag unavailable");
            return false;
        }
        x = xy[0];
        return true;
    }

    uint8_t press_state(uintptr_t handle) override {
        if (faulted_ || !handle || handle > top_) return 0;
        uint32_t state = 0;
        if (!gf::ui::clickTest::call(api_, g_owner, frames_[handle - 1].bytes, &state, 1u, 1u).ok()) return mark_fault(), 0;
        return static_cast<uint8_t>(state);
    }

    bool click_test(uintptr_t handle) override { return press_state(handle) == 1; }

    uint32_t resolve_image(KilnOwner owner, uint64_t image_key, uintptr_t handle) override {
        if (faulted_ || handle == 0 || handle > top_) return 0;
        return resolve_native_image_for_widget(owner, image_key, frames_[handle - 1].bytes);
    }

private:
    void pad_fault(const char* why) {
        pad_app_ = nullptr;
        disable_controller(why);
    }

    void begin_navigation(void* app, bool reset) {
        const auto active = gf::ui::scrollGamepadActive::call(api_, g_owner, app);
        if (!active.ok()) return disable_controller("input mode unavailable");
        if (!active.value) return;
        const auto& layout = g_l.controller;
        if (g_scroll_layout[layout.open]) return disable_controller("scroll navigation already open");
        alignas(16) NavigationParams params{};
        params.reset = reset ? 1 : 0;
        if (!gf::ui::scrollNavigation::call(api_, g_owner, g_scroll_layout, &params).ok() ||
            !g_scroll_layout[layout.open]) return disable_controller("scroll navigation unavailable");
        // ScrollLayoutEnd closes this scope and follows the focused rectangle, including on early returns.
        pad_app_ = app;
        uintptr_t clock = 0;
        uint64_t time = 0;
        if (rd(reinterpret_cast<uintptr_t>(app) + layout.clock, clock) && clock) rd(clock + layout.time, time);
        pad_glow_ = focus_strength(time);
    }

    const ArtOffsets* offsets() {
        if (!offsets_read_) {
            offsets_read_ = true;
            if (rd(g_l.ui_app, app_) && app_ && rd(app_ + g_l.ui_config, config_) && config_)
                offsets_ = art_offsets();
        }
        return offsets_;
    }

    uintptr_t row_style(bool bold, bool small) {
        // Never patch the shared defaultStyle or guess offsets into NativeTextLine.
        auto& cached = styles_[(bold ? 1 : 0) + (small ? 2 : 0)];
        if (cached) return cached;
        const auto* a = offsets();
        if (!a || !a->regular) return 0;
        const auto rel = [&](size_t field, size_t bytes, size_t& out) {
            if (field < a->regular || field - a->regular > StyleCopy::kStyleBytes - bytes) return false;
            out = field - a->regular;
            return true;
        };
        RowStyleLayout layout{};
        layout.has_ident = rel(a->ident, StyleCopy::kBlobStringBytes, layout.ident);
        if (!layout.has_ident || !rel(a->use_variant, 1, layout.use_variant) || !rel(a->bold, 1, layout.bold) ||
            !rel(a->use_upper, 1, layout.use_upper) || !rel(a->upper, 1, layout.upper))
            return 0;
        layout.has_size = rel(a->use_size, 1, layout.use_size) && rel(a->size, sizeof(float), layout.size);

        uint8_t src[StyleCopy::kStyleBytes]{};
        if (!rd(config_ + a->regular, src)) return 0;
        const float small_size = small ? read_field<float>(config_, a->small) : 0.0f;
        bool small_applied = false;
        const uint8_t* ptr = t_page.row_styles.get(config_, src, layout, bold, small, small_size, &small_applied);
        if (!ptr) return 0;
        if (small && !small_applied) plain("small font unavailable");
        cached = reinterpret_cast<uintptr_t>(ptr);
        return cached;
    }

    static constexpr size_t kMaxOpenFrames = 32;
    struct alignas(16) FrameSlot {
        uint8_t bytes[kFrameBufCap];
    };
    void* read_node(const uint8_t* f) const {
        void* n = nullptr;
        std::memcpy(&n, f + 8, sizeof(n));  // UiChildFrame / UiVStack / GridLayout node pointer is always +8 (sigdb ui/scope.node)
        return n;
    }
    void mark_fault() { faulted_ = true; }

    const KilnGateFunctionsApi* api_;
    std::vector<FrameSlot> frames_;
    size_t top_ = 0;
    const ArtOffsets* offsets_ = nullptr;
    uintptr_t app_ = 0, config_ = 0, styles_[4]{};
    bool offsets_read_ = false;
    EditorArt art_{};
    bool art_read_ = false;
    bool scroll_open_ = false;
    void* pad_app_ = nullptr;
    float pad_glow_ = 0;
    bool faulted_ = false;
};

// ---- Helpers for game state manipulation inside CustomizationPage ----

// Sync vanilla tabs' selected indices (state->selected[0..8]) to match draft.B after a mod called SetDraft.
void sync_vanilla_selections_from_draft(void* state_ptr, const SmallArrayHeader* tabs_hdr, const uint8_t draft_b[44]) {
    if (!state_ptr || !tabs_hdr || !tabs_hdr->data) return;
    SmallArrayHeader sel_hdr{};
    if (!rd(reinterpret_cast<uintptr_t>(state_ptr), sel_hdr) || !sel_hdr.data || sel_hdr.count > sel_hdr.cap ||
        sel_hdr.count < kVanillaTabCount) return;

    const auto read_u32 = [](const uint8_t* p) {
        uint32_t v = 0;
        std::memcpy(&v, p, 4);
        return v;
    };
    const uint32_t want_by_tab[9] = {
        read_u32(draft_b + kSetupPresetOff),     // 0 BodyType
        read_u32(draft_b + kSetupSkinColorOff),  // 1 Skin
        read_u32(draft_b + kSetupHairOff),       // 2 Hair
        read_u32(draft_b + kSetupHairColorOff),  // 3 HairColor
        read_u32(draft_b + kSetupBeardOff),      // 4 Beard
        read_u32(draft_b + kSetupBeardColorOff), // 5 BeardColor
        read_u32(draft_b + kSetupEyeColorOff),   // 6 Eye
        read_u32(draft_b + kSetupEyeBrowColorOff), // 7 EyeBrow
        read_u32(draft_b + kSetupVoiceOff),      // 8 Voice
    };

    const auto tabs_base = reinterpret_cast<uintptr_t>(tabs_hdr->data);
    const auto sel_base = reinterpret_cast<uintptr_t>(sel_hdr.data);
    const auto rd_u32 = [](uintptr_t addr, uint32_t* out) -> bool { return out && rd(addr, *out); };
    for (uint32_t ti = 0; ti < 9 && ti < tabs_hdr->count; ++ti) {
        const uintptr_t tab_addr = tabs_base + static_cast<uintptr_t>(ti) * static_cast<uintptr_t>(g_l.tab_stride);
        SmallArrayHeader opt_hdr{};
        if (!rd(tab_addr + kTabOptionsOff, opt_hdr) || !opt_hdr.data || opt_hdr.count > opt_hdr.cap) continue;
        const creatoropts::OptionSpan span{reinterpret_cast<uintptr_t>(opt_hdr.data), opt_hdr.count, opt_hdr.cap};
        const uint64_t oi =
            creatoropts::find_option_by_id(span, kTabOptionStride, kTabOptionIdOff, want_by_tab[ti], rd_u32);
        if (oi < span.count) wr(sel_base + static_cast<uintptr_t>(ti) * sizeof(uint64_t), oi);
    }
}

// Rebinds any vanilla tab selection whose index fell past the current frame's option count (for example after an
// expanded list shrank or a mod unloaded) to the draft's own id. CommitSelections reads Tab 0 options.data[selected[0]]
// without a bounds check, so that one always ends in range.
void reconcile_vanilla_selections_on_shrink(void* state_ptr) {
    if (!state_ptr || !t_page.draft || !t_page.tabs_data || !t_page.tab_count) return;
    const auto st = reinterpret_cast<uintptr_t>(state_ptr);
    SmallArrayHeader sel_hdr{};
    if (!rd(st, sel_hdr) || !sel_hdr.data || sel_hdr.count > sel_hdr.cap || sel_hdr.count < kVanillaTabCount) return;
    uint8_t draft_b[KILN_CHAR_EDITOR_SETUP_BYTES]{};
    if (!seh_read(draft_b, reinterpret_cast<uintptr_t>(t_page.draft) + static_cast<uintptr_t>(g_l.draft_shown),
                  sizeof(draft_b)))
        return;

    const auto read_u32_le = [](const uint8_t* p) {
        uint32_t v = 0;
        std::memcpy(&v, p, 4);
        return v;
    };
    const uint32_t want_by_tab[9] = {
        read_u32_le(draft_b + kSetupPresetOff),      // 0 BodyType
        read_u32_le(draft_b + kSetupSkinColorOff),   // 1 Skin
        read_u32_le(draft_b + kSetupHairOff),        // 2 Hair
        read_u32_le(draft_b + kSetupHairColorOff),   // 3 HairColor
        read_u32_le(draft_b + kSetupBeardOff),       // 4 Beard
        read_u32_le(draft_b + kSetupBeardColorOff),  // 5 BeardColor
        read_u32_le(draft_b + kSetupEyeColorOff),    // 6 Eye
        read_u32_le(draft_b + kSetupEyeBrowColorOff),// 7 EyeBrow
        read_u32_le(draft_b + kSetupVoiceOff),       // 8 Voice
    };

    uint64_t cur_tab = UINT64_MAX;
    (void)rd(st + static_cast<uintptr_t>(g_l.page_current_tab), cur_tab);
    const auto sel_base = reinterpret_cast<uintptr_t>(sel_hdr.data);
    const auto rd_u32 = [](uintptr_t addr, uint32_t* out) -> bool { return out && rd(addr, *out); };
    for (uint32_t ti = 0; ti < 9 && ti < t_page.tab_count; ++ti) {
        const uintptr_t tab_addr =
            t_page.tabs_data + static_cast<uintptr_t>(ti) * static_cast<uintptr_t>(g_l.tab_stride);
        SmallArrayHeader opt_hdr{};
        if (!rd(tab_addr + kTabOptionsOff, opt_hdr) || !opt_hdr.data || opt_hdr.count == 0) continue;
        uint64_t cur_sel = 0;
        if (!rd(sel_base + static_cast<uintptr_t>(ti) * sizeof(uint64_t), cur_sel)) continue;
        if (cur_sel < opt_hdr.count) continue;
        const creatoropts::OptionSpan span{reinterpret_cast<uintptr_t>(opt_hdr.data), opt_hdr.count, opt_hdr.cap};
        uint64_t next_sel = cur_sel;
        if (creatoropts::reconcile_selection_on_shrink(span, kTabOptionStride, kTabOptionIdOff, cur_sel,
                                                       want_by_tab[ti], ti == 0, rd_u32, &next_sel)) {
            wr(sel_base + static_cast<uintptr_t>(ti) * sizeof(uint64_t), next_sel);
            if (cur_tab == ti && g_l.grid_resync > 0) wr(st + static_cast<uintptr_t>(g_l.grid_resync), uint8_t{1});
        }
    }
}

void apply_camera_preset(void* view_out, uint32_t mode, uint32_t cam) {
    if (!view_out || cam == KILN_CHAR_EDITOR_CAM_DEFAULT) return;
    uintptr_t app = 0, cfg = 0;
    if (!rd(g_l.ui_app, app) || !app || !rd(app + static_cast<uintptr_t>(g_l.ui_config), cfg) || !cfg) return;
    const bool creation = (mode == KILN_CHAR_EDITOR_MODE_CREATOR);
    int64_t off = 0;
    switch (cam) {
        case KILN_CHAR_EDITOR_CAM_FULL_BODY:
            off = creation ? 0 : g_l.cam_barber_body;
            break;
        case KILN_CHAR_EDITOR_CAM_HEAD:
            off = creation ? g_l.cam_creation_head : g_l.cam_barber_head;
            break;
        case KILN_CHAR_EDITOR_CAM_EYES:
            off = creation ? g_l.cam_creation_eyes : g_l.cam_barber_eyes;
            break;
        default:
            return;
    }
    float src[7]{};
    const uintptr_t cam_addr = cfg + static_cast<uintptr_t>(g_l.camera_bundle) + static_cast<uintptr_t>(off);
    if (!seh_read(src, cam_addr, sizeof(src))) return;
    constexpr float kDegToRad = 0.017453292519943295f;
    float out[7] = {src[0], src[1], src[2], src[3], src[4] * kDegToRad, src[5] * kDegToRad, src[6] * kDegToRad};
    seh_write(reinterpret_cast<uintptr_t>(view_out), out, sizeof(out));
}

// ---- Mods' presets as tiles of the first tab (preset_tiles.h) ----
void hk_tile_picture(const gf::ui::customizationOptionGrid::tap_tilePicture::Event& ev) {
    if (!g_tiles->in_grid || ev.tabType != 0 || !ev.imageIdPtr || !ev.stack) return;
    const PresetTile* t = g_tiles->page.tile(ev.option);
    if (!t || !t->image_key) return;
    const void* widget = reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(ev.stack) + kTileFrameFromRsp);
    uint32_t ui_id = 0;
    if (apply_preset_tile_picture(g_core.presets().owner(), t, &ui_id, [widget](KilnOwner owner, uint64_t key) {
            return resolve_native_image_for_widget(owner, key, widget);
        }) &&
        wr(reinterpret_cast<uintptr_t>(ev.imageIdPtr), ui_id)) {
        g_tiles->pictured = ev.option + 1;
    }
}

// A tile without a picture of its own shows its base's: the name tells it apart without widening the grid column.
void hk_tile_end(const gf::ui::customizationOptionGrid::tap_tileEnd::Event& ev) {
    if (!g_tiles->in_grid || ev.tabType != 0) return;
    const PresetTile* t = g_tiles->page.tile(ev.option);
    if (!t || t->name.empty() || g_tiles->pictured == ev.option + 1) return;
    GameUiOps ops(gf_api());
    render_preset_tile_caption(t->name, false, ops);
    if (ops.faulted()) disable_presets("a native UI call faulted while writing a tile's name");
}

void hk_barber_changed(gf::ui::barberPage::tap_changed::ModifyEvent& ev) {
    if (g_core.presets().has_more()) ev.changed = 1;
}

// UI thread, between two frames of the game's UI.
void install_presets() {
    if (g_presets_ready.load(std::memory_order_relaxed)) return;
    if (!(g_avail.load(std::memory_order_relaxed) & KILN_CHAR_EDITOR_AVAIL_PRESETS)) return;
    const auto* gf = gf_api();
    const auto off = [](KilnHandle) { disable_presets("a hook of the option tiles or the barber's Apply faulted"); };
    if (!g_tiles) g_tiles = new PresetFrame{PresetPage(Mem{&seh_read, &seh_write}, g_l.presets)};
    g_subs.tile_picture_tap =
        gf::ui::customizationOptionGrid::tap_tilePicture::observe(gf, g_owner, &hk_tile_picture, 0, 0, "chareditor.tile.picture", off);
    g_subs.tile_end_tap =
        gf::ui::customizationOptionGrid::tap_tileEnd::observe(gf, g_owner, &hk_tile_end, 0, 0, "chareditor.tile.end", off);
    g_subs.barber_changed_tap =
        gf::ui::barberPage::tap_changed::modify(gf, g_owner, &hk_barber_changed, 0, 0, "chareditor.barber.changed", off);
    if (g_subs.tile_picture_tap.ok() && g_subs.tile_end_tap.ok() && g_subs.barber_changed_tap.ok()) {
        g_presets_ready.store(true, std::memory_order_relaxed);
        return;
    }
    for (gf::Subscription* s : {&g_subs.tile_picture_tap, &g_subs.tile_end_tap, &g_subs.barber_changed_tap}) s->reset();
    disable_presets("kiln.gate.functions refused a place in the option tiles or the barber");
}

// ---- Hook callbacks ----

void hk_game_ui_frame_after(gf::ui::gameUiFrame::AfterEvent& ev) {
    if (ev.unwinding()) return;
    const uint64_t f = g_ui_frame.fetch_add(1, std::memory_order_relaxed) + 1;
    if (g_core.open_waiting()) {
        g_core.check_open_world(client_session());  // even on frames without a published UiApp
        if (g_core.open_waiting()) install_open();
    }
    if (g_core.presets().any() || g_core.presets().has_more()) install_presets();
    g_core.on_ui_frame_tick(f);
    pump_image_uploads();
}

void hk_barber_page_before(gf::ui::barberPage::BeforeEvent&) {
    t_page.in_barber = true;
    t_page.draft = nullptr;  // set again by the CustomizationPage this barber frame draws (never a stale creator draft)
}

void hk_barber_page_after(gf::ui::barberPage::AfterEvent& ev) {
    t_page.in_barber = false;
    if (ev.unwinding()) return;
    // The nested CustomizationPage(mode 0) already reported this frame's draft. When the barber drew no page this frame
    // (a prompt over it), keep an open barber alive without reading any draft.
    if (!t_page.draft) g_core.keep_barber_alive(g_ui_frame.load(std::memory_order_relaxed));
}

void hk_push_update_before(gf::ui::pushCustomizationUpdate::BeforeEvent& ev) {
    if (!t_page.in_barber || !ev.draft || !ev.hasSetup) return;
    uint8_t b[KILN_CHAR_EDITOR_SETUP_BYTES]{};
    if (seh_read(b, reinterpret_cast<uintptr_t>(ev.draft) + static_cast<uintptr_t>(g_l.draft_shown), sizeof(b))) {
        g_core.on_barber_apply(b);
    }
}

void hk_custom_page_before(gf::ui::customizationPage::BeforeEvent& ev) {
    t_page.active = true;
    t_page.pad_control = false;
    t_page.mode = ev.mode ? KILN_CHAR_EDITOR_MODE_CREATOR : KILN_CHAR_EDITOR_MODE_BARBER;
    t_page.state = nullptr;
    t_page.view_out = ev.viewOut;
    t_page.draft = ev.draft;
    const bool open = g_core.current_mode() == t_page.mode;
    t_page.is_opening_frame = !open || g_core.take_opening_tab_pending(t_page.mode);
    if (t_page.is_opening_frame || ev.reset || t_page.mode != g_scroll_mode || t_page.prev_tab < kVanillaTabCount) {
        g_scroll_offset = 0.0f;
        g_scroll_mode = t_page.mode;
        g_scroll_was_pad = false;
    }
    t_page.tabs_data = 0;
    t_page.tab_count = kVanillaTabCount;
    t_page.has_custom_layout = false;
    t_page.has_bar_layout = false;
    t_page.slot_lost_in_grid = false;
    t_page.page_after_bar = 0;
    t_page.bar_layout = TabBarLayout{};
    t_page.tab_slots.clear();
    t_page.prev_bar_labels.swap(t_page.tab_bar_labels);
    t_page.tab_bar_labels.clear();
    t_page.text_prev.swap(t_page.text_cur);  // last frame's text stays alive one more frame
    t_page.text_cur.clear();

    // The barber's Reset: the draft is the setup it opened with again. The first frame of an opening asks for it too, and a
    // page just opened has no tiles yet: the character's own has to be known first.
    const bool was_reset = ev.reset && open && t_page.mode == KILN_CHAR_EDITOR_MODE_BARBER;
    t_page.reset_pick = was_reset ? g_core.begin_pick(0) : 0;
    if (g_tiles) {
        g_tiles->page.begin();
        g_tiles->on = open && g_presets_ready.load(std::memory_order_relaxed) && g_core.presets().any();
        g_tiles->in_grid = false;
        g_tiles->pictured = 0;
        g_tiles->picked = false;
    }

    // Apply any pending mod SetDraft right before the page draws so draft A & B are up to date for this frame!
    uint8_t new_setup[KILN_CHAR_EDITOR_SETUP_BYTES]{};
    if (ev.draft && g_core.consume_pending_draft(new_setup)) {
        const auto draft_addr = reinterpret_cast<uintptr_t>(ev.draft);
        uint32_t old_preset = 0, new_preset = 0;
        rd(draft_addr + kSetupPresetOff, old_preset);
        std::memcpy(&new_preset, new_setup + kSetupPresetOff, 4);
        if (new_preset != 0 && new_preset != old_preset) {
            wr(draft_addr + kSetupPresetOff, new_preset);
            wr(draft_addr + kSetupGenderOff, new_setup[kSetupGenderOff]);
        }
        seh_write(draft_addr + static_cast<uintptr_t>(g_l.draft_shown), new_setup, sizeof(new_setup));
        if (t_page.mode == KILN_CHAR_EDITOR_MODE_CREATOR) {
            uintptr_t ui_app = 0;
            if (rd(g_l.ui_app, ui_app) && ui_app) {
                gf::ui::pushCustomizationUpdate::call_unhooked(gf_api(), g_owner, reinterpret_cast<void*>(ui_app), ev.draft, 1u);
            }
        }
    }
}

// The page gives action zero an explicit Next caption after the grid. When A belongs to a mod
// control, use the binding's original localized confirm caption. Leave every other hint alone.
void restore_accept_hint(uintptr_t hints) {
    const auto& layout = g_l.controller;
    uint8_t count = 0;
    if (!hints || !rd(hints + layout.hint_count, count) || count > layout.hint_count / layout.hint_stride) return;
    for (uint8_t i = 0; i < count; ++i) {
        const auto entry = hints + i * layout.hint_stride;
        uint8_t action = 0;
        if (!rd(entry, action)) return;
        if (action == 0) {
            wr(entry + layout.hint_override, uint8_t{0});
            return;
        }
    }
}

void hk_custom_page_after(gf::ui::customizationPage::AfterEvent& ev) {
    const uint32_t mode = t_page.mode;
    void* state = t_page.state;
    void* view_out = t_page.view_out;
    t_page.active = false;
    if (ev.unwinding()) return;
    if (t_page.pad_control) restore_accept_hint(reinterpret_cast<uintptr_t>(ev.hints));

    const auto st = reinterpret_cast<uintptr_t>(state);
    const auto at = st + static_cast<uintptr_t>(g_l.page_current_tab);
    uint64_t raw = 0;
    const bool read_page = state && rd(at, raw);
    uint64_t page = raw;
    if (t_page.has_bar_layout) {
        page = t_page.bar_layout.after_page(t_page.page_after_bar, raw, mode, t_page.slot_lost_in_grid);
        if (page >= t_page.tab_count || t_page.bar_layout.button_index(page) >= t_page.bar_layout.count ||
            (mode == KILN_CHAR_EDITOR_MODE_BARBER && page == kVanillaTabName))
            page = t_page.bar_layout.fallback_page(mode);
    } else if (page >= t_page.tab_count || (mode == KILN_CHAR_EDITOR_MODE_BARBER && page == kVanillaTabName)) {
        page = fallback_tab_index(mode);
    }

    if (g_tiles) g_tiles->page.after_page(reinterpret_cast<uintptr_t>(ev.draft));
    uint8_t draft_b[KILN_CHAR_EDITOR_SETUP_BYTES]{};
    const bool have_b = ev.draft && seh_read(draft_b, reinterpret_cast<uintptr_t>(ev.draft) + static_cast<uintptr_t>(g_l.draft_shown), sizeof(draft_b));
    const std::string name = read_name_span(ev.nameSpan);
    const uint64_t frame = g_ui_frame.load(std::memory_order_relaxed);
    if (mode == KILN_CHAR_EDITOR_MODE_BARBER && g_core.open_waiting()) g_core.check_open_world(client_session());
    if (mode == KILN_CHAR_EDITOR_MODE_BARBER && have_b) g_core.on_barber_page(draft_b, frame);
    page = g_core.on_customization_page(mode, have_b ? draft_b : nullptr, name, static_cast<uint32_t>(page), frame,
                                        &t_page.tab_slots);
    if (read_page && (page != raw || t_page.slot_lost_in_grid)) {
        wr(at, page);
        if (g_l.grid_resync > 0) wr(st + static_cast<uintptr_t>(g_l.grid_resync), uint8_t{1});
    }
    // The game writes the camera for the grid just drawn on every frame, even when
    // Next has already advanced the record for the next frame.
    const auto shown = t_page.page_after_bar;
    if (t_page.has_bar_layout && !t_page.slot_lost_in_grid && shown >= kVanillaTabCount &&
        shown - kVanillaTabCount < t_page.tab_slots.size())
        apply_camera_preset(view_out, mode, t_page.tab_slots[shown - kVanillaTabCount].camera);
    t_page.prev_tab = static_cast<uint32_t>(page);
    // Now that the page's draft is the one the pick or the Reset left.
    if (t_page.reset_pick) g_core.push_pick(KILN_CHAR_EDITOR_EV_RESET, 0, t_page.reset_pick);
    if (g_tiles && g_tiles->picked) g_core.push_pick(KILN_CHAR_EDITOR_EV_PRESET, g_tiles->key, g_tiles->pick);
    uint8_t page_finished = 0;
    if (ev.resultOut && rd(reinterpret_cast<uintptr_t>(ev.resultOut), page_finished) && page_finished != 0)
        creatoropts::on_menu_ended();
}

void hk_build_tabs_after(gf::ui::buildCustomizationTabs::AfterEvent& ev) {
    if (ev.unwinding() || !t_page.active || !ev.tabs) return;
    const uint32_t mode = ev.mode ? KILN_CHAR_EDITOR_MODE_CREATOR : KILN_CHAR_EDITOR_MODE_BARBER;

    SmallArrayHeader hdr{};
    const auto tabs_addr = reinterpret_cast<uintptr_t>(ev.tabs);
    if (!rd(tabs_addr, hdr) || !hdr.data || hdr.count > hdr.cap || hdr.count > kMaxInlineTabs) return;
    // Recorded even when Kiln appends nothing (faulted, no mod tabs): the tab bar hook moves a stale Kiln index back.
    t_page.tabs_data = reinterpret_cast<uintptr_t>(hdr.data);
    t_page.tab_count = hdr.count;
    if (g_tiles && g_tiles->on) {
        const auto grow_cb = [](uintptr_t arr, uint64_t min_cap, void*) -> bool {
            return creatoropts::grow_option_list(arr, min_cap);
        };
        g_tiles->page.append(t_page.tabs_data, hdr.count, g_core.presets().list(),
                             creatoropts::active() ? +grow_cb : nullptr, nullptr);
    }
    if (creatoropts::active() && g_l.tab_stride > 0) {
        uint64_t peak_opts = 0, peak_cap = kTabOptionsInlineCap;
        for (uint64_t ti = 0; ti < hdr.count && ti < kVanillaTabCount; ++ti) {
            SmallArrayHeader opt{};
            const uintptr_t tab_addr = t_page.tabs_data + static_cast<uintptr_t>(ti) * static_cast<uintptr_t>(g_l.tab_stride);
            if (rd(tab_addr + kTabOptionsOff, opt) && opt.count <= opt.cap && opt.cap <= creatoropts::kMaxOptionsCapacity) {
                if (opt.count > peak_opts) peak_opts = opt.count;
                if (opt.cap > peak_cap) peak_cap = opt.cap;
            }
        }
        creatoropts::observe_tab_peak(peak_opts, peak_cap);
    }
    if (g_native_faulted.load(std::memory_order_relaxed) || hdr.count != kVanillaTabCount || hdr.cap < kMaxInlineTabs)
        return;

    // Bind the bar, its labels, its order and its icons to one atomic snapshot for this frame.
    std::vector<SlotAssignment> slots;
    TabBarLayout layout{};
    g_core.compute_bar_layout(mode, &slots, &layout);
    t_page.bar_layout = layout;
    if (slots.empty()) {
        t_page.has_custom_layout = !layout.is_identity();
        return;
    }
    const size_t add_n = slots.size();
    const auto base = reinterpret_cast<uintptr_t>(hdr.data);

    for (size_t i = 0; i < add_n; ++i) {
        const SlotAssignment& s = slots[i];
        const uintptr_t entry = base + static_cast<uintptr_t>(hdr.count + i) * static_cast<uintptr_t>(g_l.tab_stride);
        // Zero header portion and initialize safe inline SmallDynamicArray<Option, 64> with alloc=0 so TabEntryDtor never frees.
        uint8_t zero[kTabOptionsInlineOff]{};
        if (!seh_write(entry, zero, sizeof(zero))) {
            disable_native_tabs("faulted writing synthetic customization tab entry");
            return;
        }
        const uint8_t type_val = static_cast<uint8_t>(s.slot_index);
        const uint8_t group_val = 2u;       // group 2 = Name-like (CommitSelections, ApplyPresetSelect, ResetSelections skip it!)
        const uint8_t skip_commit = 1u;
        wr(entry + kTabTypeOff, type_val);
        wr(entry + kTabGroupOff, group_val);
        wr(entry + kTabSkipCommitOff, skip_commit);

        GameTextView lbl{};
        lbl.ptr = keep_ui_text(s.title, &lbl.len, &lbl.hash);
        wr(entry + kTabLabelOff, lbl);

        SmallArrayHeader opt{};
        opt.data = reinterpret_cast<void*>(entry + kTabOptionsInlineOff);
        opt.count = 0;
        opt.cap = kTabOptionsInlineCap;
        opt.grow = nullptr;
        opt.alloc = nullptr;
        wr(entry + kTabOptionsOff, opt);

        const uint8_t cols = 1u;
        const float aspect = 1.0f;
        wr(entry + kTabColsOff, cols);
        wr(entry + kTabAspectOff, aspect);
    }

    const uint64_t new_count = hdr.count + add_n;
    // kiln-game-value: sigdb @ui/CustomizationPage.tabs (a SmallDynamicArray: its count is the header's second word, SmallArrayHeader.count)
    if (wr(tabs_addr + 8, new_count)) {
        t_page.tab_count = new_count;
        t_page.tab_slots = std::move(slots);
        t_page.has_custom_layout = true;
    }
}

// Body's first preset and ResetSelections have already run. Choose the opening
// page here, then follow the selected tab by identity on subsequent frames.
void select_page_before_bar(void* state) {
    const auto st = reinterpret_cast<uintptr_t>(state);
    const uintptr_t at = st + static_cast<uintptr_t>(g_l.page_current_tab);
    uint64_t cur = 0;
    if (!rd(at, cur)) return;

    uint64_t next = cur;
    if (g_native_faulted.load(std::memory_order_relaxed) || !t_page.has_custom_layout) {
        if (cur >= kVanillaTabCount || (t_page.mode == KILN_CHAR_EDITOR_MODE_BARBER && cur == kVanillaTabName))
            next = fallback_tab_index(t_page.mode);
    } else if (t_page.is_opening_frame) {
        next = t_page.bar_layout.page_index(0);
    } else {
        next = g_core.reconcile_selected_tab(t_page.mode, cur, t_page.tab_slots, &t_page.bar_layout);
    }
    if (next == cur) return;
    wr(at, next);
    // Moving a mod page between slots should keep its row focus. begin_scroll
    // already resets navigation when the actual mod tab changes.
    if (next < kVanillaTabCount) {
        g_scroll_was_pad = false;
        if (g_l.grid_resync > 0) wr(st + static_cast<uintptr_t>(g_l.grid_resync), uint8_t{1});
    }
}

// After a mod's SetDraft the game's tabs still mark the old choices, and the next pick would write them back into the draft.
// Here the page has its state and its list, and nothing has read an index yet.
void sync_page_to_draft(void* state) {
    if (!state || !t_page.draft || !t_page.tabs_data || !g_core.take_sync_vanilla_selections_flag()) return;
    const auto st = reinterpret_cast<uintptr_t>(state);
    uint8_t draft_b[KILN_CHAR_EDITOR_SETUP_BYTES]{};
    if (!seh_read(draft_b, reinterpret_cast<uintptr_t>(t_page.draft) + static_cast<uintptr_t>(g_l.draft_shown), sizeof(draft_b))) return;
    uint64_t cur = 0, before = 0, after = 0;
    SmallArrayHeader selected{};
    if (!rd(st, selected) || !selected.data || selected.count > selected.cap) return;
    const auto picks = reinterpret_cast<uintptr_t>(selected.data);
    const bool shown = rd(st + static_cast<uintptr_t>(g_l.page_current_tab), cur) && cur < kVanillaTabCount &&
                       cur < selected.count && cur < t_page.tab_count && rd(picks + cur * sizeof(uint64_t), before);
    SmallArrayHeader hdr{};
    hdr.data = reinterpret_cast<void*>(t_page.tabs_data);
    hdr.count = t_page.tab_count;
    sync_vanilla_selections_from_draft(state, &hdr, draft_b);
    // The grid on screen keeps its own last index and would put it back.
    if (shown && g_l.grid_resync > 0 && rd(picks + cur * sizeof(uint64_t), after) && after != before)
        wr(st + static_cast<uintptr_t>(g_l.grid_resync), uint8_t{1});
}

void hk_tab_bar_override(gf::ui::customizationTabBar::OverrideEvent& ev) {
    if (!t_page.active || !ev.state) {
        ev.call_original();
        return;
    }
    t_page.state = ev.state;
    struct TabBarListView {
        const TabBarEntryRaw* data;
        uint64_t count;
    };
    TabBarListView in_list{};
    TabBarEntryRaw vanilla[kVanillaTabCount]{};
    // Validate the bar before moving off Body. The original list cannot index a mod page.
    t_page.has_custom_layout = t_page.has_custom_layout && !g_native_faulted.load(std::memory_order_relaxed) &&
        ev.entries && rd(reinterpret_cast<uintptr_t>(ev.entries), in_list) && in_list.data &&
        in_list.count == t_page.bar_layout.vanilla && in_list.count <= kVanillaTabCount &&
        seh_read(vanilla, reinterpret_cast<uintptr_t>(in_list.data), in_list.count * sizeof(TabBarEntryRaw)) &&
        Core::build_tab_bar(t_page.bar_layout, t_page.tab_slots, vanilla, in_list.count,
                            &t_page.tab_bar_entries, &t_page.tab_bar_labels);
    if (!t_page.has_custom_layout) t_page.tab_slots.clear();
    select_page_before_bar(ev.state);
    sync_page_to_draft(ev.state);
    reconcile_vanilla_selections_on_shrink(ev.state);
    if (g_tiles && g_tiles->on)
        g_tiles->page.before_grid(reinterpret_cast<uintptr_t>(ev.state), reinterpret_cast<uintptr_t>(t_page.draft),
                                  g_core.presets().marked());
    if (!t_page.has_custom_layout) {
        ev.call_original();
        return;
    }
    const TabBarLayout& layout = t_page.bar_layout;
    const auto current = reinterpret_cast<uintptr_t>(ev.state) + g_l.page_current_tab;
    uint64_t page = 0;
    if (rd(current, page)) {
        const uint64_t btn = layout.button_index(page);
        if (btn < layout.count) {
            if (btn != page) wr(current, btn);
        } else {
            wr(current, uint64_t{0});
        }
    }

    TabBarListView kiln_list{t_page.tab_bar_entries.data(), layout.count};
    t_page.in_tab_bar = true;
    auto* original = ev.entries;
    ev.entries = &kiln_list;
    ev.call_original();
    ev.entries = original;
    t_page.in_tab_bar = false;

    // The original bar owns mouse, Q/E and shoulder changes in visual order. Restore the page's record index
    // before CustomizationPage draws the grid or Name input.
    uint64_t button = 0;
    if (rd(current, button) && button < layout.count) {
        const uint64_t mapped = layout.page_index(button);
        if (mapped != button) wr(current, mapped);
        t_page.page_after_bar = mapped;
        t_page.has_bar_layout = true;
    } else {
        const uint64_t fb = layout.fallback_page(t_page.mode);
        wr(current, fb);
        t_page.page_after_bar = fb;
        t_page.has_bar_layout = true;
    }
}

void hk_tab_bar_size(const gf::ui::customizationTabBar::tap_iconSize::Event& ev) {
    if (!t_page.in_tab_bar || !ev.frame) return;
    const float side = t_page.bar_layout.icon_side();
    // The original size setter runs for every icon, before the game reads its rectangle or tests input.
    wr(reinterpret_cast<uintptr_t>(ev.frame) + kTabBarSizeFromRbp, pack_f2(side, side));
}

void hk_tab_bar_heading(const gf::ui::customizationTabBar::tap_heading::Event& ev) {
    if (!t_page.in_tab_bar || !ev.text || !t_page.state) return;
    uint64_t button = 0;
    if (!rd(reinterpret_cast<uintptr_t>(t_page.state) + g_l.page_current_tab, button) ||
        !t_page.bar_layout.is_mod_button(button)) return;
    // NativeTextSetup gives mode 0 and mode 3 the same line flags. Only mode 3 on a relative-width node
    // suppresses preferred width and clips the title. Leave the game's title style, font size and alignment alone.
    const auto text = reinterpret_cast<uintptr_t>(ev.text);
    void* node = nullptr;
    if (rd(text + g_l.desc_node, node) && node && gf::ui::nodeSize::call(gf_api(), g_owner, node, pack_f2(1, 0)).ok())
        wr(text + g_l.heading_mode, static_cast<uint8_t>(kNativeTextModeClipFit));
}

void hk_tab_bar_icon_tap(const gf::ui::customizationTabBar::tap_iconDraw::Event& ev) {
    if (!t_page.in_tab_bar || g_native_faulted.load(std::memory_order_relaxed) || !ev.imageIdPtr || !ev.frame || !ev.stack) return;
    uint8_t tab_index = 0;
    if (!rd(reinterpret_cast<uintptr_t>(ev.stack) + kTabBarIdxFromRsp, tab_index) ||
        !t_page.bar_layout.is_mod_button(tab_index)) return;
    const uint64_t page = t_page.bar_layout.page_index(tab_index);
    if (page < kVanillaTabCount) return;
    const size_t index = static_cast<size_t>(page - kVanillaTabCount);
    if (index >= t_page.tab_slots.size()) return;
    const auto& slot = t_page.tab_slots[index];
    if (!slot.icon_image_key) return;
    const void* widget = reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(ev.frame) + kTabBarFrameFromRbp);
    const uint32_t ui_id = resolve_native_image_for_widget(slot.owner, slot.icon_image_key, widget);
    if (ui_id != 0) wr(reinterpret_cast<uintptr_t>(ev.imageIdPtr), ui_id);
}

void hk_option_grid_override(gf::ui::customizationOptionGrid::OverrideEvent& ev) {
    if (t_page.active) t_page.state = ev.state;
    if (!t_page.active || !ev.tab) {
        ev.call_original();
        return;
    }
    // Never let the game draw an entry past this frame's list (stale memory): the tab bar hook keeps the index in range,
    // this is the second line of defence.
    const auto tab_addr = reinterpret_cast<uintptr_t>(ev.tab);
    if (t_page.tabs_data && g_l.tab_stride > 0 && tab_addr >= t_page.tabs_data &&
        (tab_addr - t_page.tabs_data) / static_cast<uintptr_t>(g_l.tab_stride) >= t_page.tab_count) {
        ev.set_result(false);
        return;
    }
    uint8_t tab_type = 0;
    if (!rd(tab_addr + kTabTypeOff, tab_type)) {
        ev.set_result(false);
        return;
    }
    if (tab_type < kVanillaTabCount) {
        g_scroll_owner = 0;
        uint64_t before = 0;
        if (tab_type != 0 || !g_tiles || !g_tiles->on || !g_tiles->page.index(before)) {
            ev.call_original();
            return;
        }
        g_tiles->in_grid = true;
        ev.call_original();
        g_tiles->in_grid = false;
        const PresetPick pick = g_tiles->page.after_grid(reinterpret_cast<uintptr_t>(t_page.draft), before);
        if (pick.refused) ev.set_result(false);  // nothing to commit
        if (pick.any) {
            g_tiles->picked = true;
            g_tiles->key = pick.key;
            g_tiles->pick = g_core.begin_pick(pick.key);
        }
        return;
    }
    // A Kiln entry (type >= 10) never reaches the game's grid, even after a fault turned native tabs off.
    if (g_native_faulted.load(std::memory_order_relaxed)) {
        ev.set_result(false);
        return;
    }

    // Custom Kiln tab (type >= 10): draw rows with the game's own native UI primitives.
    GameUiOps ops(gf_api());
    const size_t index = tab_type - kVanillaTabCount;
    if (index >= t_page.tab_slots.size() || !g_core.render_slot(t_page.mode, tab_type, ops, &t_page.tab_slots[index])) {
        // A mod went away between the bar and the grid. Do not give another mod that frame's input.
        // Defer the move until after the game has processed Next on this frame.
        t_page.slot_lost_in_grid = true;
        g_scroll_was_pad = false;
    }
    if (ops.faulted()) disable_native_tabs("a native UI widget call faulted while rendering a custom tab");
    // Return false so CustomizationPage does not overwrite draft.B with vanilla tabs' CommitSelections.
    ev.set_result(false);
}

// ---- Save lifecycle hooks (Creator open / finish / cancel) ----

void* resolve_active_slot_record(void* save_sys, uint16_t explicit_slot, uint16_t* out_slot) {
    if (!save_sys) return nullptr;
    uint16_t slot = explicit_slot;
    if (slot == 0xffffu) {
        uint8_t flag = 0;
        if (!rd(reinterpret_cast<uintptr_t>(save_sys) + static_cast<uintptr_t>(g_l.sys_fallback_flag), flag) || !flag) return nullptr;
        if (!rd(reinterpret_cast<uintptr_t>(save_sys) + static_cast<uintptr_t>(g_l.sys_fallback_slot), slot)) return nullptr;
    }
    if (out_slot) *out_slot = slot;
    const auto r = gf::save::resolveCharacterSlot::call(gf_api(), g_owner, save_sys, slot);
    return r.ok() ? r.value : nullptr;
}

void hk_begin_char_after(gf::save::beginNewCharacter::AfterEvent& ev) {
    if (ev.unwinding() || !ev.resultOut || !ev.saveSystem) return;
    uint8_t status = 0xffu;
    uint16_t slot = 0xffffu;
    const auto res_addr = reinterpret_cast<uintptr_t>(ev.resultOut);
    if (!rd(res_addr, status) || status != 0) return;
    // kiln-game-value: kept: save/BeginNewCharacter's result is {status byte, .., slot at +8} (the Character Editor lanes' read of it); an unreadable slot falls back to the event's; 33.18 integration
    if (!rd(res_addr + 8, slot)) slot = ev.slot;

    void* rec = resolve_active_slot_record(ev.saveSystem, slot, &slot);
    uint8_t guid[16]{};
    uint8_t setup[KILN_CHAR_EDITOR_SETUP_BYTES]{};
    if (rec) {
        const auto rec_addr = reinterpret_cast<uintptr_t>(rec);
        seh_read(guid, rec_addr + static_cast<uintptr_t>(g_l.rec_guid), sizeof(guid));
        seh_read(setup, rec_addr + static_cast<uintptr_t>(g_l.rec_setup), sizeof(setup));
    }
    const std::string name = read_name_span(ev.nameSpan);
    g_core.on_creator_begin(slot, guid, setup, name);
}

void hk_finish_char_before(gf::save::finishNewCharacter::BeforeEvent& ev) {
    t_finish = SaveOpTls{};
    if (!ev.saveSystem) return;
    uint16_t slot = 0xffffu;
    void* rec = resolve_active_slot_record(ev.saveSystem, 0xffffu, &slot);
    if (!rec) return;
    uint8_t state = 0;
    const auto rec_addr = reinterpret_cast<uintptr_t>(rec);
    if (!rd(rec_addr, state) || state != 3u) return;  // only active creator slot (state 3)
    t_finish.valid = true;
    t_finish.slot = slot;
    t_finish.has_guid = seh_read(t_finish.guid, rec_addr + static_cast<uintptr_t>(g_l.rec_guid), sizeof(t_finish.guid));
    t_finish.has_setup = seh_read(t_finish.setup, rec_addr + static_cast<uintptr_t>(g_l.rec_setup), sizeof(t_finish.setup));
    t_finish.name = read_name_span(ev.nameSpan);
    if (t_finish.name.empty()) t_finish.name = read_record_name(rec_addr);
}

void hk_finish_char_after(gf::save::finishNewCharacter::AfterEvent& ev) {
    const SaveOpTls cap = t_finish;
    t_finish = SaveOpTls{};
    if (ev.unwinding() || !cap.valid) return;
    // FinishNewCharacter names a state-3 record and moves it to 4: a record still in state 3 was not finished, so no
    // FINISHED (and no look handoff) for it.
    if (void* rec = resolve_active_slot_record(ev.saveSystem, cap.slot, nullptr)) {
        uint8_t state = 0;
        if (rd(reinterpret_cast<uintptr_t>(rec), state) && state == 3u) return;
    }
    g_core.on_creator_finish(cap.slot, cap.guid, cap.has_guid, cap.setup, cap.has_setup, cap.name);
}

void hk_cancel_char_before(gf::save::cancelNewCharacter::BeforeEvent& ev) {
    t_cancel = SaveOpTls{};
    if (!ev.saveSystem) return;
    uint16_t slot = ev.slot;
    void* rec = resolve_active_slot_record(ev.saveSystem, slot, &slot);
    if (!rec) return;
    uint8_t state = 0;
    const auto rec_addr = reinterpret_cast<uintptr_t>(rec);
    if (!rd(rec_addr, state) || state != 3u) return;  // only cancel of an in-progress creation (state 3), never normal delete!
    t_cancel.valid = true;
    t_cancel.slot = slot;
    t_cancel.has_guid = seh_read(t_cancel.guid, rec_addr + static_cast<uintptr_t>(g_l.rec_guid), sizeof(t_cancel.guid));
}

void hk_cancel_char_after(gf::save::cancelNewCharacter::AfterEvent& ev) {
    const SaveOpTls cap = t_cancel;
    t_cancel = SaveOpTls{};
    if (ev.unwinding() || !cap.valid) return;
    g_core.on_creator_cancel(cap.slot, cap.guid, cap.has_guid);
}

// ---- 3D draft preview hooks (AppearancePrefix + PreviewUpdate hair/beard gradient) ----

void hk_ap_before(gf::preview::appearancePrefix::BeforeEvent& ev) {
    t_ap.records_out = nullptr;
    if (!ev.out || g_preview_faulted.load(std::memory_order_relaxed) || !g_core.has_active_preview()) return;
    t_ap.records_out = ev.out;
    t_ap.subject = {};
    if (ev.caller() == g_l.barber_ap_ret && g_core.current_mode() == KILN_CHAR_EDITOR_MODE_BARBER) {
        t_ap.subject = {kpw::Kind::Barber};
    } else if (ev.caller() == g_l.charsel_ap_ret) {
        const uint16_t creating = g_core.active_creator_slot();
        const uintptr_t entry = reinterpret_cast<uintptr_t>(ev.out) - static_cast<uintptr_t>(g_l.sel_records);
        uint16_t slot = UINT16_MAX;
        if (creating == UINT16_MAX || !rd(entry + static_cast<uintptr_t>(g_l.sel_slot), slot) || slot != creating) return;
        t_ap.subject = {kpw::Kind::Creator, slot};
    } else return;

    if (!ev.characterSetup) return;
    uint8_t setup_in[KILN_CHAR_EDITOR_SETUP_BYTES]{};
    if (!seh_read(setup_in, reinterpret_cast<uintptr_t>(ev.characterSetup), sizeof(setup_in))) return;

    bool preset_changed = false;
    uint32_t new_preset_id = 0;
    bool hair_ov = false, hair_hide = false, beard_ov = false, beard_hide = false;
    uint32_t hair_item = 0, beard_item = 0;
    if (!g_core.compose_preview_before(setup_in, t_ap.synth_setup, &preset_changed, &new_preset_id, &hair_ov, &hair_item, &hair_hide,
                                       &beard_ov, &beard_item, &beard_hide)) {
        return;
    }
    ev.characterSetup = t_ap.synth_setup;

    // Refresh selections array if preset changed or hair/beard slot item/hide was overridden.
    if ((preset_changed || hair_ov || beard_ov) && ev.selections) {
        const size_t sel_bytes = static_cast<size_t>(g_l.preview.slot_count) * kSelectionRecordBytes;
        if (sel_bytes <= sizeof(t_ap.synth_selections) &&
            seh_read(t_ap.synth_selections, reinterpret_cast<uintptr_t>(ev.selections), sel_bytes)) {
            if (preset_changed && ev.presetRegistry && new_preset_id != 0) {
                gf::characters::presetVisuals::call(gf_api(), g_owner, t_ap.synth_selections, new_preset_id, ev.presetRegistry);
            }
            if (hair_ov && g_l.preview.hair_slot < g_l.preview.slot_count) {
                uint8_t* slot_rec = t_ap.synth_selections + static_cast<size_t>(g_l.preview.hair_slot) * kSelectionRecordBytes;
                const uint32_t item = hair_hide ? 0u : hair_item;
                std::memcpy(slot_rec, &item, sizeof(item));
            }
            if (beard_ov && g_l.preview.beard_slot < g_l.preview.slot_count) {
                uint8_t* slot_rec = t_ap.synth_selections + static_cast<size_t>(g_l.preview.beard_slot) * kSelectionRecordBytes;
                const uint32_t item = beard_hide ? 0u : beard_item;
                std::memcpy(slot_rec, &item, sizeof(item));
            }
            ev.selections = t_ap.synth_selections;
        }
    }
}

void hk_ap_after(gf::preview::appearancePrefix::AfterEvent& ev) {
    auto* out = static_cast<uint8_t*>(t_ap.records_out);
    t_ap.records_out = nullptr;
    if (ev.cancelled() || ev.unwinding() || !out || g_preview_faulted.load(std::memory_order_relaxed)) return;
    __try {
        const auto stride = g_l.preview.stride;
        if (t_ap.subject.kind == kpw::Kind::None) {
            // Other producers can reuse the padding. Leave any current selection or local mark intact.
            if (kpw::marked(out, stride)) {
                const auto kind = static_cast<kpw::Kind>((kpw::marker(out, stride) >> 16) & 0xffu);
                if (kind == kpw::Kind::Creator || kind == kpw::Kind::Barber) kpw::mark(out, stride, {}, 0);
            }
            return;
        }
        g_core.apply_preview_after(out, g_l.preview);
        // Keep the visuals link's round when it has already marked this draft.
        const auto mode = t_ap.subject.kind == kpw::Kind::Creator ? KILN_CHAR_EDITOR_MODE_CREATOR : KILN_CHAR_EDITOR_MODE_BARBER;
        if (!kpw::editor_mark(out, stride, mode, t_ap.subject.slot)) kpw::mark(out, stride, t_ap.subject, UINT32_MAX);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        disable_preview("faulted applying body colour overrides to preview records");
    }
}

void hk_preview_update_before(gf::preview::update::BeforeEvent& ev) {
    t_editor_gradient = false;
    if (g_preview_faulted.load(std::memory_order_relaxed) || !ev.options || !g_core.has_active_preview()) return;
    const auto mode = g_core.current_mode();
    const auto slot = g_core.active_creator_slot();
    __try {
        t_editor_gradient = kpw::editor_mark(static_cast<const uint8_t*>(ev.options), g_l.preview.stride, mode, slot);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        disable_preview("faulted reading the draft preview mark");
    }
}

void hk_preview_gradient_tap(gf::preview::update::tap_hairGradient::ModifyEvent& ev) {
    if (!t_editor_gradient || g_preview_faulted.load(std::memory_order_relaxed) || !ev.context) return;
    const uint32_t color_id = g_core.resolve_preview_gradient_color(
        ev.slot, static_cast<uint8_t>(g_l.preview.hair_slot), static_cast<uint8_t>(g_l.preview.beard_slot));
    if (color_id == 0) return;

    uintptr_t reg = 0;
    if (!rd(reinterpret_cast<uintptr_t>(ev.context) + static_cast<uintptr_t>(g_l.update_gradients), reg) || !reg) return;
    const auto r = gf::visuals::gradientLookup::call(gf_api(), g_owner, reinterpret_cast<const void*>(reg), color_id);
    if (r.ok() && r.value != 0) ev.texture = r.value;
}

// ---- Main-menu save slot snapshot hook (ui/CharacterSelectionPreviews) ----
// As in menu_start.cpp, walk the two fixed arrays at their measured strides. No per-slot calls into the game.
bool capture_slots(void* pregame, KilnCharEditorSlot* slots, uint32_t& count, uint16_t& selected) {
    uintptr_t save = 0;
    if (!pregame || !rd(reinterpret_cast<uintptr_t>(pregame) + g_l.sel_save_system, save) || !save) return false;
    uint8_t busy = 0, valid = 0;
    if (!rd(save + g_l.list_job, busy) || busy == 1) return false;
    if (rd(save + g_l.sys_fallback_flag, valid) && valid && !rd(save + g_l.sys_fallback_slot, selected))
        selected = UINT16_MAX;
    constexpr uint32_t per_tab = KILN_CHAR_EDITOR_MAX_SLOTS / 2;
    for (uint32_t i = 0; i < KILN_CHAR_EDITOR_MAX_SLOTS; ++i) {
        const auto storage = i / per_tab, index = i % per_tab;
        const uintptr_t rec = save + g_l.save_records + storage * g_l.storage_stride + index * g_l.record_size;
        uint8_t state = 0;
        if (!rd(rec, state) || state < 2u || state > 4u) continue;
        KilnCharEditorSlot entry{};
        entry.size = sizeof(entry);
        entry.slot = static_cast<uint16_t>((storage << 8) | (index + 1));
        entry.state = state;
        if (!seh_read(entry.character_guid, rec + g_l.rec_guid, sizeof entry.character_guid) ||
            !seh_read(entry.setup, rec + g_l.rec_setup, sizeof entry.setup)) continue;
        for (const auto b : entry.character_guid)
            if (b) entry.has_guid = 1;
        if (entry.has_guid) slots[count++] = entry;
    }
    return true;
}

void* hk_char_sel_previews(void* pregame, void* result, void* out_list, void* item_reg, void* preset_reg, uint8_t tab_flag) {
    using Fn = void* (*)(void*, void*, void*, void*, void*, uint8_t);
    Fn orig = nullptr;
    std::memcpy(&orig, &g_sel_previews_orig, sizeof orig);
    KilnCharEditorSlot slots[KILN_CHAR_EDITOR_MAX_SLOTS]{};
    uint32_t count = 0;
    uint16_t selected = UINT16_MAX;
    if (capture_slots(pregame, slots, count, selected)) g_core.update_selection_slots(slots, count, selected);
    else g_core.update_selection_slots(nullptr, 0, UINT16_MAX);
    return orig(pregame, result, out_list, item_reg, preset_reg, tab_flag);
}

// ---- Owner retirement ----
void KILN_CALL on_owner_retiring(KilnOwner owner, void*) {
    kiln::retire::mark(owner);
    std::vector<uint64_t> released;
    g_core.mark_owner_revoked(owner, &released);
    release_pool_keys(released.data(), released.size());
}

// ---- Service C ABI table ----
KilnResult KILN_CALL api_status(KilnCharEditorStatus* out) {
    if (!out || out->size < sizeof(KilnCharEditorStatus)) return KILN_ERR_INVALID_ARGUMENT;
    std::string why;
    {
        std::lock_guard lk(g_reason_mu);
        why = g_reason;
    }
    g_core.fill_status(g_avail.load(std::memory_order_relaxed), why, out);
    return KILN_OK;
}

KilnResult KILN_CALL api_state(KilnCharEditorState* out) {
    if (!out || out->size < sizeof(KilnCharEditorState)) return KILN_ERR_INVALID_ARGUMENT;
    g_core.fill_state(g_avail.load(std::memory_order_relaxed), out);
    return KILN_OK;
}

KilnResult KILN_CALL api_set_tab(KilnOwner owner, const KilnCharEditorTab* tab) { return g_core.set_tab(owner, tab); }
KilnResult KILN_CALL api_remove_tab(KilnOwner owner, uint64_t tab_id) { return g_core.remove_tab(owner, tab_id); }
KilnResult KILN_CALL api_clear_owner(KilnOwner owner) {
    std::vector<uint64_t> released;
    const KilnResult rc = g_core.clear_owner(owner, &released);
    release_pool_keys(released.data(), released.size());
    return rc;
}
KilnResult KILN_CALL api_set_preview(KilnOwner owner, uint32_t layer, const KilnCharEditorPreview* preview) {
    return g_core.set_preview(owner, layer, preview);
}
KilnResult KILN_CALL api_set_draft(const uint8_t* setup44) { return g_core.set_draft(setup44); }

KilnResult KILN_CALL api_supply_image(KilnOwner owner, uint64_t key, uint32_t width, uint32_t height, const uint8_t* rgba8,
                                      uint32_t stride) {
    uint64_t pool_key = 0, replaced = 0;
    const KilnResult rc = g_core.supply_image(owner, key, width, height, rgba8, stride, &pool_key, &replaced);
    if (rc == KILN_OK) {
        release_pool_keys(&replaced, 1);
        pump_image_uploads();
    }
    return rc;
}

KilnResult KILN_CALL api_supply_png(KilnOwner owner, uint64_t key, const void* png, uint64_t len, uint32_t width, uint32_t height) {
    std::vector<uint8_t> pixels;
    try {
        if (!tile_picture(png, static_cast<size_t>(len), width, height, pixels)) return KILN_ERR_INVALID_ARGUMENT;
    } catch (const std::bad_alloc&) {
        return KILN_ERR_BUFFER_TOO_SMALL;
    }
    return api_supply_image(owner, key, width, height, pixels.data(), 0);
}

KilnResult KILN_CALL api_release_image(KilnOwner owner, uint64_t key) {
    uint64_t pool_key = 0;
    const KilnResult rc = g_core.release_image(owner, key, &pool_key);
    if (rc == KILN_OK) release_pool_keys(&pool_key, 1);
    return rc;
}

KilnResult KILN_CALL api_poll_events(KilnCharEditorEvent* out, uint32_t cap, uint32_t* count) {
    return g_core.poll_events(out, cap, count);
}

KilnResult KILN_CALL api_open(KilnOwner owner, uint64_t* out_id) {
    if (!(g_avail.load(std::memory_order_relaxed) & KILN_CHAR_EDITOR_AVAIL_OPEN)) return KILN_ERR_UNAVAILABLE;
    return g_core.request_open(owner, out_id, client_session());
}
KilnResult KILN_CALL api_cancel_open(KilnOwner owner, uint64_t id) { return g_core.cancel_open(owner, id); }

KilnResult KILN_CALL api_set_presets(KilnOwner owner, const KilnCharEditorPresetTile* tiles, uint32_t count) {
    if (!(g_avail.load(std::memory_order_relaxed) & KILN_CHAR_EDITOR_AVAIL_PRESETS)) return KILN_ERR_UNAVAILABLE;
    return g_core.presets().set(owner, tiles, count);
}
KilnResult KILN_CALL api_mark_preset(uint64_t key, uint64_t pick, uint32_t flags) {
    if (!(g_avail.load(std::memory_order_relaxed) & KILN_CHAR_EDITOR_AVAIL_PRESETS)) return KILN_ERR_UNAVAILABLE;
    return g_core.presets().mark(key, pick, flags);
}
KilnResult KILN_CALL api_draft_preset(const uint8_t* setup44, uint64_t pick) { return g_core.draft_preset(setup44, pick); }
KilnResult KILN_CALL api_set_tab_order(KilnOwner owner, const KilnCharEditorTabOrder* order) {
    if (!(g_avail.load(std::memory_order_relaxed) & KILN_CHAR_EDITOR_AVAIL_NATIVE_TABS)) return KILN_ERR_UNAVAILABLE;
    return g_core.set_tab_order(owner, order);
}
KilnResult KILN_CALL api_remove_tab_order(KilnOwner owner, uint64_t order_id) {
    return g_core.remove_tab_order(owner, order_id);
}
KilnResult KILN_CALL api_get_tab_order(uint32_t mode, KilnCharEditorTabOrderEntry* out, uint32_t cap, uint32_t* out_count) {
    if (!(g_avail.load(std::memory_order_relaxed) & KILN_CHAR_EDITOR_AVAIL_NATIVE_TABS)) return KILN_ERR_UNAVAILABLE;
    return g_core.get_tab_order(mode, out, cap, out_count);
}
KilnResult KILN_CALL api_get_slots(uint64_t* out_generation, uint16_t* out_selected_slot,
                                   KilnCharEditorSlot* out, uint32_t cap, uint32_t* out_count) {
    return g_core.get_slots(out_generation, out_selected_slot, out, cap, out_count);
}
KilnResult KILN_CALL api_set_hidden_tabs(KilnOwner owner, const KilnCharEditorHiddenTabs* hide) {
    if (!(g_avail.load(std::memory_order_relaxed) & KILN_CHAR_EDITOR_AVAIL_NATIVE_TABS)) return KILN_ERR_UNAVAILABLE;
    return g_core.set_hidden_tabs(owner, hide);
}
KilnResult KILN_CALL api_remove_hidden_tabs(KilnOwner owner, uint64_t hide_id) {
    return g_core.remove_hidden_tabs(owner, hide_id);
}
KilnResult KILN_CALL api_get_hidden_tabs(uint32_t mode, uint32_t* out_mask) {
    if (!(g_avail.load(std::memory_order_relaxed) & KILN_CHAR_EDITOR_AVAIL_NATIVE_TABS)) return KILN_ERR_UNAVAILABLE;
    return g_core.get_hidden_tabs(mode, out_mask);
}

const KilnCharacterEditorApi kTable = {
    {sizeof(KilnCharacterEditorApi), KILN_CHARACTER_EDITOR_VERSION},
    &api_status,
    &api_state,
    &api_set_tab,
    &api_remove_tab,
    &api_clear_owner,
    &api_set_preview,
    &api_set_draft,
    &api_supply_image,
    &api_release_image,
    &api_poll_events,
    &api_open,
    &api_cancel_open,
    &api_set_presets,
    &api_mark_preset,
    &api_draft_preset,
    &api_supply_png,
    &api_set_tab_order,
    &api_remove_tab_order,
    &api_get_tab_order,
    &api_get_slots,
    &api_set_hidden_tabs,
    &api_remove_hidden_tabs,
    &api_get_hidden_tabs,
};

// ---- Sigdb resolution & hook installation ----
bool load_native_layout(std::string* why) {
    int64_t text_last = 0, frame_last = 0;
    int64_t desc_text = 0, desc_node = 0, desc_shown = 0, desc_align = 0, desc_wrap = 0;
    int64_t color_text = 0, color_bits = 0, color_flags = 0, color_val = 0, color_flags2 = 0;
    if (!sym("ui/UiApp", &g_l.ui_app) || !cst("ui/ui.config", &g_l.ui_config) ||
        !cst("ui/text.lastDword", &text_last) || !cst("ui/frame.lastByte", &frame_last) ||
        !cst("ui/customization_page.draft", &g_l.page_draft) || !cst("ui/customization_page.modified", &g_l.page_modified) ||
        !cst("ui/customization_page.current_tab", &g_l.page_current_tab) || !cst("ui/customization_page.tab_stride", &g_l.tab_stride) ||
        !cst("ui/customization_draft.shown", &g_l.draft_shown) || !cst("ui/customization_page.camera_bundle", &g_l.camera_bundle) ||
        !cst("ui/customization_page.cam_creation_head", &g_l.cam_creation_head) ||
        !cst("ui/customization_page.cam_barber_head", &g_l.cam_barber_head) ||
        !cst("ui/customization_page.cam_creation_eyes", &g_l.cam_creation_eyes) ||
        !cst("ui/customization_page.cam_barber_eyes", &g_l.cam_barber_eyes) ||
        !cst("ui/customization_page.cam_barber_body", &g_l.cam_barber_body) || !cst("ui/barber.draft", &g_l.barber_draft) ||
        !cst("save/char_record.name", &g_l.rec_name) || !cst("save/char_record.guid", &g_l.rec_guid) ||
        !cst("save/char_record.setup", &g_l.rec_setup) || !cst("save/system.fallback_flag", &g_l.sys_fallback_flag) ||
        !cst("save/system.fallback_slot", &g_l.sys_fallback_slot)) {
        *why = "required character-editor sigdb constants did not resolve on this client build";
        return false;
    }
    if (frame_last < 0 || static_cast<size_t>(frame_last + 1) > kFrameBufCap || text_last < 0 ||
        static_cast<size_t>(text_last + 4) > kTextBufCap) {
        *why = "game UI frame or text constructor extent exceeds Kiln's buffer";
        return false;
    }
    // The synthetic tab entries are written at fixed offsets inside one tab entry: refuse a build whose entry is smaller.
    if (g_l.tab_stride < static_cast<int64_t>(kTabAspectOff + sizeof(float)) || g_l.page_current_tab < 0) {
        *why = "game customization tab entry is smaller than Kiln's tab layout";
        return false;
    }
    g_l.frame_bytes = static_cast<int32_t>(frame_last + 1);
    g_l.text_bytes = static_cast<int32_t>(text_last + 4);
    int64_t resync = 0;
    if (cst("ui/customization_page.grid_resync", &resync) && resync > 0) g_l.grid_resync = resync;

    if (cst("ui/tt.descStyle", &g_l.desc_style) && cst("ui/tt.descText", &desc_text) && cst("ui/tt.descNode", &desc_node) &&
        cst("ui/tt.descShown", &desc_shown) && cst("ui/tt.descAlign", &desc_align) && cst("ui/tt.descWrap", &desc_wrap) &&
        cst("ui/tt.colorText", &color_text) && cst("ui/tt.colorBits", &color_bits) && cst("ui/tt.colorFlags", &color_flags) &&
        cst("ui/tt.colorValue", &color_val) && cst("ui/tt.colorFlags2", &color_flags2)) {
        g_l.desc_node = static_cast<int32_t>(desc_node - desc_text);
        g_l.desc_shown = static_cast<int32_t>(desc_shown - desc_text);
        g_l.desc_align = static_cast<int32_t>(desc_align - desc_text);
        g_l.desc_wrap = static_cast<int32_t>(desc_wrap - desc_text);
        g_l.color_bits = static_cast<int32_t>(color_bits - color_text);
        g_l.color_flags = static_cast<int32_t>(color_flags - color_text);
        g_l.color_value = static_cast<int32_t>(color_val - color_text);
        g_l.color_flags2 = static_cast<int32_t>(color_flags2 - color_text);
        g_l.has_text_recipe = g_l.desc_node >= 0 && g_l.desc_node + 8 <= g_l.text_bytes && g_l.desc_shown >= 0 &&
                              g_l.desc_shown < g_l.text_bytes && g_l.desc_align >= 0 && g_l.desc_align + 2 <= g_l.text_bytes &&
                              g_l.desc_wrap >= 0 && g_l.desc_wrap < g_l.text_bytes && g_l.color_bits >= 0 &&
                              g_l.color_bits < g_l.text_bytes && g_l.color_flags >= 0 && g_l.color_flags + 2 <= g_l.text_bytes &&
                              g_l.color_value >= 0 && g_l.color_value + 8 <= g_l.text_bytes && g_l.color_flags2 >= 0 &&
                              g_l.color_flags2 + 2 <= g_l.text_bytes;
    }
    return true;
}

bool scroll_block_field(int64_t at, int64_t block, int64_t width, int64_t size, size_t* out) {
    const int64_t off = at - block;
    if (off < 0 || size < width || off > size - width) return false;
    *out = static_cast<size_t>(off);
    return true;
}

// Optional scroll-layout setup using the existing ui.menu_scroll sigdb constants; missing symbols only disable scrolling.
bool load_scroll_layout(const KilnGateFunctionsApi* gf) {
    if (!gf || !gf::ui::scrollLayoutBegin::is_resolved(gf) || !gf::ui::scrollLayoutEnd::is_resolved(gf) ||
        !gf::ui::scrollLayoutSpeed::is_resolved(gf) || !gf::ui::scrollLayoutSetSpeed::is_resolved(gf) ||
        !gf::ui::scrollParamsInit::is_resolved(gf) || !gf::ui::scrollbarParamsInit::is_resolved(gf) ||
        !gf::ui::nodeAlign::is_resolved(gf) || !gf::ui::nodeSize::is_resolved(gf))
        return false;

    int64_t node = 0, tail = 0, layout_tail = 0;
    if (!cst("ui/frame.node", &node) || !cst("ui/frame.tail", &tail) || !cst("ui/scroll.layout_tail", &layout_tail))
        return false;
    const int64_t builder = tail + 1, layout = layout_tail + 1, ptr = static_cast<int64_t>(sizeof(void*));
    if (node < 0 || tail < 0 || layout_tail < 0 || node > builder - ptr || node > layout - ptr ||
        builder > static_cast<int64_t>(kFrameBufCap) || layout > static_cast<int64_t>(kScrollLayoutRoom))
        return false;

    const char* const names[] = {
        "ui/list.params", "ui/list.bar", "ui/list.bar_flag_a", "ui/list.bar_cfg_a", "ui/list.bar_cfg_a_hi",
        "ui/list.bar_cfg_b", "ui/list.bar_cfg_b_hi", "ui/list.bar_size24_a", "ui/list.bar_size24_b",
        "ui/list.bar_size24_c", "ui/list.bar_size20", "ui/list.bar_cfg_c", "ui/list.params_bar", "ui/list.bar_flag_b",
        "ui/list.bar_copy_tail", "ui/list.hot_key_mask", "ui/list.hot_keys", "ui/list.global_focus", "ui/params.tail",
        "ui/cfg.scrollbar_a", "ui/cfg.scrollbar_a_hi", "ui/cfg.scrollbar_b", "ui/cfg.scrollbar_b_hi", "ui/cfg.scrollbar_c"};
    enum {
        kParams, kBar, kFlagA, kCfgA, kCfgAHi, kCfgB, kCfgBHi, kSize24A, kSize24B, kSize24C, kSize20, kCfgC, kParamsBar,
        kFlagB, kCopyTail, kHotKeyMask, kHotKeys, kGlobalFocus, kParamsTail, kSrcA, kSrcAHi, kSrcB, kSrcBHi, kSrcC, kCount
    };
    static_assert(sizeof(names) / sizeof(*names) == kCount);
    int64_t v[kCount]{};
    for (int i = 0; i < kCount; ++i)
        if (!cst(names[i], &v[i])) return false;

    const int64_t params_size = v[kParamsTail] + kScrollXmm;
    const int64_t bar_size = v[kCopyTail] + kScrollXmm;
    if (v[kParamsTail] < 0 || v[kCopyTail] < 0 || params_size > static_cast<int64_t>(kScrollParamsRoom) ||
        bar_size > static_cast<int64_t>(kScrollBarRoom) || v[kHotKeys] <= 0 || v[kHotKeys] > 0xff ||
        v[kSrcA] < 0 || v[kSrcB] < 0 || v[kSrcC] < 0)
        return false;
    if (v[kCfgAHi] != v[kCfgA] + kScrollXmm || v[kCfgBHi] != v[kCfgB] + kScrollXmm ||
        v[kSrcAHi] != v[kSrcA] + kScrollXmm || v[kSrcBHi] != v[kSrcB] + kScrollXmm)
        return false;

    ScrollLayoutSpec L{};
    L.frame_node = static_cast<size_t>(node);
    L.params_size = static_cast<size_t>(params_size);
    L.bar_size = static_cast<size_t>(bar_size);
    L.hot_keys = static_cast<uint8_t>(v[kHotKeys]);
    L.cfg_a = static_cast<size_t>(v[kSrcA]);
    L.cfg_b = static_cast<size_t>(v[kSrcB]);
    L.cfg_c = static_cast<size_t>(v[kSrcC]);
    if (!scroll_block_field(v[kGlobalFocus], v[kParams], 1, params_size, &L.global_focus) ||
        !scroll_block_field(v[kHotKeyMask], v[kParams], 1, params_size, &L.hot_key_mask) ||
        !scroll_block_field(v[kParamsBar], v[kParams], bar_size, params_size, &L.scroll_bar) ||
        !scroll_block_field(v[kCfgA], v[kBar], 2 * kScrollXmm, bar_size, &L.bar_cfg_a) ||
        !scroll_block_field(v[kCfgB], v[kBar], 2 * kScrollXmm, bar_size, &L.bar_cfg_b) ||
        !scroll_block_field(v[kCfgC], v[kBar], static_cast<int64_t>(sizeof(uint64_t)), bar_size, &L.bar_cfg_c) ||
        !scroll_block_field(v[kFlagA], v[kBar], 1, bar_size, &L.bar_flag_a) ||
        !scroll_block_field(v[kFlagB], v[kBar], 1, bar_size, &L.bar_flag_b) ||
        !scroll_block_field(v[kSize24A], v[kBar], static_cast<int64_t>(sizeof(float)), bar_size, &L.bar_size24[0]) ||
        !scroll_block_field(v[kSize24B], v[kBar], static_cast<int64_t>(sizeof(float)), bar_size, &L.bar_size24[1]) ||
        !scroll_block_field(v[kSize24C], v[kBar], static_cast<int64_t>(sizeof(float)), bar_size, &L.bar_size24[2]) ||
        !scroll_block_field(v[kSize20], v[kBar], static_cast<int64_t>(sizeof(float)), bar_size, &L.bar_size20))
        return false;
    g_l.scroll = L;
    return true;
}

bool load_controller_layout(const KilnGateFunctionsApi* gf) {
    if (!g_l.has_scroll || !feat(kCapController) || !gf::ui::scrollGamepadActive::is_resolved(gf) ||
        !gf::ui::scrollNavigation::is_resolved(gf) || !gf::ui::registerNavigationNode::is_resolved(gf) ||
        !gf::ui::frameFocused::is_resolved(gf) || !gf::ui::frameAction::is_resolved(gf)) return false;
    auto& l = g_l.controller;
    return cst("ui/customization_page.navigation_open", &l.open) && l.open > 0 && l.open < static_cast<int64_t>(kScrollLayoutRoom) &&
           cst("ui/customization_page.clock", &l.clock) && l.clock > 0 &&
           cst("ui/customization_page.time", &l.time) && l.time > 0 &&
           cst("ui/customization_page.next_tag", &l.next_tag) && l.next_tag > 0 &&
           cst("ui/customization_page.hint_stride", &l.hint_stride) && l.hint_stride > 0 &&
           cst("ui/customization_page.hint_count", &l.hint_count) && l.hint_count == 16 * l.hint_stride &&
           cst("ui/customization_page.hint_override", &l.hint_override) && l.hint_override > 0 && l.hint_override < l.hint_stride;
}

bool load_preview_layout(std::string* why) {
    int64_t stride = 0, base = 0, c0 = 0, c1 = 0, flag = 0, guid = 0, count = 0, sel_stride = 0;
    int64_t body_last = 0, hair = 0, beard = 0;
    if (!sym("ui/BarberAppearancePrefixRet", &g_l.barber_ap_ret) || !sym("ui/CharSelAppearancePrefixRet", &g_l.charsel_ap_ret) ||
        !cst("ui/selection_preview.slot", &g_l.sel_slot) || !cst("ui/selection_preview.records", &g_l.sel_records) ||
        !cst("preview/update.gradients", &g_l.update_gradients) || !cst("preview/prefix.stride", &stride) ||
        !cst("preview/prefix.base", &base) || !cst("preview/prefix.color0_disp", &c0) || !cst("preview/prefix.color1_disp", &c1) ||
        !cst("preview/prefix.flag_disp", &flag) || !cst("preview/prefix.guid_disp", &guid) ||
        !cst("preview/selection.count", &count) || !cst("preview/selection.stride", &sel_stride) ||
        !cst("body/slot.body_last", &body_last) || !cst("body/slot.hair", &hair) || !cst("body/slot.beard", &beard)) {
        *why = "required preview sigdb constants did not resolve on this client build";
        return false;
    }
    if (sel_stride != static_cast<int64_t>(kSelectionRecordBytes) || count < 6 || count > static_cast<int64_t>(kMaxSelectionSlots) ||
        stride <= 0 || base + static_cast<int8_t>(flag) + 4 != stride) {
        *why = "preview selection array geometry does not match Kiln's expected record size";
        return false;
    }
    g_l.preview.stride = static_cast<uint32_t>(stride);
    g_l.preview.base = static_cast<uint32_t>(base);
    g_l.preview.color0_disp = static_cast<int32_t>(static_cast<int8_t>(c0));
    g_l.preview.color1_disp = static_cast<int32_t>(static_cast<int8_t>(c1));
    g_l.preview.flag_disp = static_cast<int32_t>(static_cast<int8_t>(flag));
    g_l.preview.guid_disp = static_cast<int32_t>(static_cast<int8_t>(guid));
    g_l.preview.slot_count = static_cast<uint32_t>(count);
    g_l.preview.body_last = static_cast<uint32_t>(body_last);
    g_l.preview.hair_slot = static_cast<uint32_t>(hair);
    g_l.preview.beard_slot = static_cast<uint32_t>(beard);
    return true;
}

}  // namespace

void shutdown() {
    g_avail.fetch_and(~KILN_CHAR_EDITOR_AVAIL_OPEN, std::memory_order_relaxed);
    g_core.disable_open();
    g_avail.fetch_and(~KILN_CHAR_EDITOR_AVAIL_PRESETS, std::memory_order_relaxed);
    g_presets_ready.store(false, std::memory_order_relaxed);
    if (g_sel_previews_hook && g_hooks && g_hooks->revoke) (void)g_hooks->revoke(g_sel_previews_hook);
    g_sel_previews_hook = 0;
    g_core.presets().clear();
}

void initialize(const KilnApi* api, KilnOwner owner) {
    g_api = api;
    g_owner = owner;
    if (!api || !api->service) return;
    g_caps = static_cast<const KilnCapsApi*>(api->service(KilnStr{KILN_CAPS_SERVICE, sizeof(KILN_CAPS_SERVICE) - 1}, 1));

    // Client-only service: dedicated servers report unavailable and never install UI/preview hooks.
    const bool is_client =
        (api->size >= offsetof(KilnApi, side) + sizeof(api->side)) && api->side && api->side() == KILN_SIDE_CLIENT;
    if (!is_client) {
        {
            std::lock_guard lk(g_reason_mu);
            g_reason = "character editor hooks run on the game client only";
        }
        report_cap(kCapRoot, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_WRONG_SIDE, "client only");
        report_cap(kCapNative, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_WRONG_SIDE, "client only");
        report_cap(kCapController, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_WRONG_SIDE, "client only");
        report_cap(kCapPreview, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_WRONG_SIDE, "client only");
        report_cap(kCapOpen, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_WRONG_SIDE, "client only");
        report_cap(kCapPresets, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_WRONG_SIDE, "client only");
        return;
    }

    kiln::retire::attach(api, owner, &on_owner_retiring);
    g_core.set_logger([](std::string_view msg) { logf(KILN_LOG_WARN, "%.*s", static_cast<int>(msg.size()), msg.data()); });
    api->register_service(owner, KilnStr{KILN_CHARACTER_EDITOR_SERVICE, sizeof(KILN_CHARACTER_EDITOR_SERVICE) - 1}, &kTable);

    const KilnGateFunctionsApi* gf = gf_api();
    if (!gf) {
        {
            std::lock_guard lk(g_reason_mu);
            g_reason = "kiln.gate.functions is unavailable";
        }
        report_cap(kCapRoot, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SERVICE_MISSING, "kiln.gate.functions unavailable");
        report_cap(kCapNative, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SERVICE_MISSING, "kiln.gate.functions unavailable");
        report_cap(kCapController, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SERVICE_MISSING, "kiln.gate.functions unavailable");
        report_cap(kCapPreview, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SERVICE_MISSING, "kiln.gate.functions unavailable");
        report_cap(kCapOpen, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SERVICE_MISSING, "kiln.gate.functions unavailable");
        report_cap(kCapPresets, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SERVICE_MISSING, "kiln.gate.functions unavailable");
        return;
    }

    // ---- 1. Install native editor lifecycle + custom tab hooks ----
    std::string native_why;
    const bool native_held = g_caps && (kiln_caps_held(g_caps, ks(kCapRoot)) || kiln_caps_held(g_caps, ks(kCapNative)));
    if (native_held) {
        native_why = "held by client policy";
    } else if (!feat(kCapNative)) {
        native_why = "sigdb feature ui.character_editor.native did not resolve on this client build";
    } else if (load_native_layout(&native_why)) {
        g_l.has_fixed_height = gf::ui::nodeFixedHeight::is_resolved(gf);
        g_l.has_scroll = load_scroll_layout(gf);
        g_subs.game_ui_frame_after = gf::ui::gameUiFrame::after(gf, owner, &hk_game_ui_frame_after, 0, 0, "chareditor.frame",
            [](KilnHandle) { disable_open("the game's UI frame observer faulted"); });
        g_subs.custom_page_before = gf::ui::customizationPage::before(gf, owner, &hk_custom_page_before, 0, 0, "chareditor.page.before");
        g_subs.custom_page_after = gf::ui::customizationPage::after(gf, owner, &hk_custom_page_after, 0, 0, "chareditor.page.after");
        g_subs.build_tabs_after = gf::ui::buildCustomizationTabs::after(gf, owner, &hk_build_tabs_after, 0, 0, "chareditor.tabs.after");
        g_subs.tab_bar_override = gf::ui::customizationTabBar::override_fn(gf, owner, &hk_tab_bar_override, 0, 0, "chareditor.tabbar");
        g_subs.tab_bar_icon_tap = gf::ui::customizationTabBar::tap_iconDraw::observe(gf, owner, &hk_tab_bar_icon_tap, 0, 0, "chareditor.tabbar.icon");
        g_subs.option_grid_override = gf::ui::customizationOptionGrid::override_fn(gf, owner, &hk_option_grid_override, 0, 0, "chareditor.grid");
        g_subs.barber_page_before = gf::ui::barberPage::before(gf, owner, &hk_barber_page_before, 0, 0, "chareditor.barber.before");
        g_subs.barber_page_after = gf::ui::barberPage::after(gf, owner, &hk_barber_page_after, 0, 0, "chareditor.barber.after");
        g_subs.push_update_before = gf::ui::pushCustomizationUpdate::before(gf, owner, &hk_push_update_before, 0, 0, "chareditor.push");
        g_subs.begin_char_after = gf::save::beginNewCharacter::after(gf, owner, &hk_begin_char_after, 0, 0, "chareditor.begin");
        g_subs.finish_char_before = gf::save::finishNewCharacter::before(gf, owner, &hk_finish_char_before, 0, 0, "chareditor.finish.before");
        g_subs.finish_char_after = gf::save::finishNewCharacter::after(gf, owner, &hk_finish_char_after, 0, 0, "chareditor.finish.after");
        g_subs.cancel_char_before = gf::save::cancelNewCharacter::before(gf, owner, &hk_cancel_char_before, 0, 0, "chareditor.cancel.before");
        g_subs.cancel_char_after = gf::save::cancelNewCharacter::after(gf, owner, &hk_cancel_char_after, 0, 0, "chareditor.cancel.after");

        const bool hooks_ok = g_subs.game_ui_frame_after.ok() && g_subs.custom_page_before.ok() && g_subs.custom_page_after.ok() &&
                              g_subs.barber_page_before.ok() && g_subs.barber_page_after.ok() && g_subs.push_update_before.ok() &&
                              g_subs.begin_char_after.ok() && g_subs.finish_char_before.ok() && g_subs.finish_char_after.ok() &&
                              g_subs.cancel_char_before.ok() && g_subs.cancel_char_after.ok();
        const bool tabs_ok = hooks_ok && g_subs.build_tabs_after.ok() && g_subs.tab_bar_override.ok() &&
                             g_subs.option_grid_override.ok() && gf::ui::vstack::is_resolved(gf) &&
                             gf::ui::gridLayout::is_resolved(gf) && gf::ui::childFrame::is_resolved(gf) &&
                             gf::ui::frameEnd::is_resolved(gf) && gf::ui::fillRect::is_resolved(gf) &&
                             gf::ui::drawImage::is_resolved(gf) && gf::ui::clickTest::is_resolved(gf);
        // Never leave part of a set installed: a half-installed set would run hooks whose partners are missing.
        if (!hooks_ok) {
            for (gf::Subscription* s :
                 {&g_subs.game_ui_frame_after, &g_subs.custom_page_before, &g_subs.custom_page_after, &g_subs.build_tabs_after,
                  &g_subs.tab_bar_override, &g_subs.tab_bar_icon_tap, &g_subs.option_grid_override, &g_subs.barber_page_before,
                  &g_subs.barber_page_after, &g_subs.push_update_before, &g_subs.begin_char_after, &g_subs.finish_char_before,
                  &g_subs.finish_char_after, &g_subs.cancel_char_before, &g_subs.cancel_char_after})
                s->reset();
        } else if (!tabs_ok) {
            for (gf::Subscription* s :
                 {&g_subs.build_tabs_after, &g_subs.tab_bar_override, &g_subs.tab_bar_icon_tap, &g_subs.option_grid_override})
                s->reset();
        }
        if (hooks_ok) {
            g_avail.fetch_or(KILN_CHAR_EDITOR_AVAIL_HOOKS, std::memory_order_relaxed);
            report_cap(kCapRoot, KILN_CAP_AVAILABLE, KILN_CAP_REASON_NONE, "");
        } else {
            native_why = "kiln.gate.functions refused one or more character editor lifecycle hooks";
            report_cap(kCapRoot, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_FAULTED, native_why.c_str());
        }
        if (tabs_ok) {
            namespace Bar = gf::ui::customizationTabBar;
            g_subs.tab_bar_size = Bar::tap_iconSize::observe(gf, owner, &hk_tab_bar_size, 0, 0, "chareditor.tabbar.size");
            if (g_l.has_text_recipe && cst("ui/customization_page.heading_mode", &g_l.heading_mode) &&
                g_l.heading_mode > 0 && g_l.heading_mode < g_l.text_bytes)
                g_subs.tab_bar_heading = Bar::tap_heading::observe(gf, owner, &hk_tab_bar_heading, 0, 0, "chareditor.tabbar.heading");
            const bool pager_only = !g_subs.tab_bar_size.ok() || !g_subs.tab_bar_heading.ok();
            if (pager_only) g_core.use_pager_only();
            if (pager_only || !g_subs.tab_bar_icon_tap.ok() || g_l.grid_resync <= 0) {
                g_core.use_default_tab_order_only();
                logf(KILN_LOG_WARN, pager_only
                    ? "character_editor: Tab sizing or headings unavailable. Mod tabs share More at the end."
                    : "character_editor: Tab icons or grid selection unavailable. Keeping mod tabs at the end.");
            }
            g_avail.fetch_or(KILN_CHAR_EDITOR_AVAIL_NATIVE_TABS, std::memory_order_relaxed);
            report_cap(kCapNative, KILN_CAP_AVAILABLE, KILN_CAP_REASON_NONE, "");
            {
                std::lock_guard lk(g_reason_mu);
                g_reason.clear();
            }
            logf(KILN_LOG_INFO, "character_editor: creator/barber hooks and native custom tabs ready");
        } else if (native_why.empty()) {
            native_why = "native tab hooks or UI widget primitives did not resolve";
            report_cap(kCapNative, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SYMBOL_MISSING, native_why.c_str());
        }
    }
    if (!(g_avail.load(std::memory_order_relaxed) & KILN_CHAR_EDITOR_AVAIL_NATIVE_TABS)) {
        {
            std::lock_guard lk(g_reason_mu);
            g_reason = native_why;
        }
        const uint32_t rcode = native_held ? KILN_CAP_REASON_POLICY : KILN_CAP_REASON_SYMBOL_MISSING;
        if (!(g_avail.load(std::memory_order_relaxed) & KILN_CHAR_EDITOR_AVAIL_HOOKS))
            report_cap(kCapRoot, KILN_CAP_UNAVAILABLE, rcode, native_why.c_str());
        report_cap(kCapNative, KILN_CAP_UNAVAILABLE, rcode, native_why.c_str());
        logf(KILN_LOG_INFO, "character_editor: native tabs unavailable (%s)", native_why.c_str());
        report_cap(kCapController, KILN_CAP_UNAVAILABLE, rcode, native_why.c_str());
    } else {
        const bool held = g_caps && kiln_caps_held(g_caps, ks(kCapController));
        if (!held && load_controller_layout(gf)) {
            g_controller_ready.store(true);
            report_cap(kCapController, KILN_CAP_AVAILABLE, KILN_CAP_REASON_NONE, "");
        } else {
            const char* why = held ? "held by client policy" : "scroll navigation, focus, actions or hints unavailable";
            report_cap(kCapController, KILN_CAP_UNAVAILABLE, held ? KILN_CAP_REASON_POLICY : KILN_CAP_REASON_SYMBOL_MISSING, why);
            logf(KILN_LOG_INFO, "character_editor: controller unavailable on mod tabs, mouse still active (%s)", why);
        }
    }

    // Opening the barber screen: needs the lifecycle hooks (they see it open and close). Nothing more is hooked here.
    {
        const char* open_why = nullptr;
        uint32_t open_code = KILN_CAP_REASON_SYMBOL_MISSING;
        if (g_caps && kiln_caps_held(g_caps, ks(kCapOpen))) {
            open_why = "held by client policy";
            open_code = KILN_CAP_REASON_POLICY;
        } else if (!(g_avail.load(std::memory_order_relaxed) & KILN_CHAR_EDITOR_AVAIL_HOOKS)) {
            open_why = "the hooks that see the barber screen open and close are off (ui.character_editor)";
        } else if (!feat(kCapOpen) || !api->session || !cst("ui/ui.data", &g_l.ui_data) ||
                   !cst("ui/state.ui_state", &g_l.state_ui) || !cst("ui/state.play", &g_l.state_play) ||
                   !cst("ui/play.hud_screen", &g_l.play_hud) || !gf::ui::entityScreenToggle::is_resolved(gf) ||
                   !gf::ui::gameUiFrame::tap_confirmInsert::is_resolved(gf)) {
            open_why = "sigdb feature ui.character_editor.open did not resolve on this client build";
        }
        if (open_why) {
            report_cap(kCapOpen, KILN_CAP_UNAVAILABLE, open_code, open_why);
            logf(KILN_LOG_INFO, "character_editor: opening the barber screen unavailable (%s)", open_why);
        } else {
            g_avail.fetch_or(KILN_CHAR_EDITOR_AVAIL_OPEN, std::memory_order_relaxed);
            report_cap(kCapOpen, KILN_CAP_AVAILABLE, KILN_CAP_REASON_NONE, "");
        }
    }

    // Mods' presets in the first tab: every route of a pick has to be closed, or no tile is offered. Nothing is hooked here.
    {
        const char* why = nullptr;
        uint32_t code = KILN_CAP_REASON_SYMBOL_MISSING;
        int64_t resync = 0;
        if (g_caps && kiln_caps_held(g_caps, ks(kCapPresets))) {
            why = "held by client policy";
            code = KILN_CAP_REASON_POLICY;
        } else if (!g_subs.build_tabs_after.ok() || !g_subs.tab_bar_override.ok() || !g_subs.option_grid_override.ok()) {
            why = "the hooks of the page's tabs are off (ui.character_editor.native)";
        } else if (!feat(kCapPresets) || !cst("ui/customization_page.grid_resync", &resync) || resync <= 0 ||
                   !gf::ui::customizationOptionGrid::tap_tilePicture::is_resolved(gf) ||
                   !gf::ui::customizationOptionGrid::tap_tileEnd::is_resolved(gf) ||
                   !gf::ui::barberPage::tap_changed::is_resolved(gf)) {
            why = "sigdb feature ui.character_editor.presets did not resolve on this client build";
        }
        if (why) {
            report_cap(kCapPresets, KILN_CAP_UNAVAILABLE, code, why);
            logf(KILN_LOG_INFO, "character_editor: mods' presets in the first tab unavailable (%s)", why);
        } else {
            g_l.presets.tab_stride = static_cast<size_t>(g_l.tab_stride);
            g_l.presets.page_tab = static_cast<size_t>(g_l.page_current_tab);
            g_l.presets.page_resync = static_cast<size_t>(resync);
            g_avail.fetch_or(KILN_CHAR_EDITOR_AVAIL_PRESETS | (creatoropts::active() ? uint32_t{KILN_CHAR_EDITOR_AVAIL_PRESETS_GROW} : 0u),
                             std::memory_order_relaxed);
            report_cap(kCapPresets, KILN_CAP_AVAILABLE, KILN_CAP_REASON_NONE, "");
        }
    }

    // ---- 2. Install 3D draft preview hooks ----
    std::string preview_why;
    const bool preview_held = g_caps && kiln_caps_held(g_caps, ks(kCapPreview));
    if (preview_held) {
        preview_why = "held by client policy";
    } else if (!feat(kCapPreview)) {
        preview_why = "sigdb feature ui.character_editor.preview did not resolve on this client build";
    } else if (load_preview_layout(&preview_why)) {
        g_subs.ap_before = gf::preview::appearancePrefix::before(gf, owner, &hk_ap_before, 50, 0, "chareditor.preview.before");
        g_subs.ap_after = gf::preview::appearancePrefix::after(gf, owner, &hk_ap_after, -50, 0, "chareditor.preview.after");
        g_subs.preview_update_before = gf::preview::update::before(gf, owner, &hk_preview_update_before, 0, 0, "chareditor.preview.update");
        g_subs.preview_gradient_tap =
            gf::preview::update::tap_hairGradient::modify(gf, owner, &hk_preview_gradient_tap, 0, 0, "chareditor.preview.grad");
        if (g_subs.ap_before.ok() && g_subs.ap_after.ok() && g_subs.preview_update_before.ok() && g_subs.preview_gradient_tap.ok()) {
            g_avail.fetch_or(KILN_CHAR_EDITOR_AVAIL_PREVIEW, std::memory_order_relaxed);
            report_cap(kCapPreview, KILN_CAP_AVAILABLE, KILN_CAP_REASON_NONE, "");
            logf(KILN_LOG_INFO, "character_editor: creator/barber 3D draft preview ready");
        } else {
            g_subs.ap_before.reset();
            g_subs.ap_after.reset();
            g_subs.preview_update_before.reset();
            g_subs.preview_gradient_tap.reset();
            preview_why = "kiln.gate.functions refused one or more preview hooks";
            report_cap(kCapPreview, KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_FAULTED, preview_why.c_str());
        }
    }
    if (!(g_avail.load(std::memory_order_relaxed) & KILN_CHAR_EDITOR_AVAIL_PREVIEW) && !preview_why.empty()) {
        report_cap(kCapPreview, KILN_CAP_UNAVAILABLE,
                   preview_held ? KILN_CAP_REASON_POLICY : KILN_CAP_REASON_SYMBOL_MISSING, preview_why.c_str());
        logf(KILN_LOG_INFO, "character_editor: draft preview unavailable (%s)", preview_why.c_str());
    }

    // ---- 3. Optional main-menu character-selection slot observer (ui/CharacterSelectionPreviews) ----
    // Independent of creator/barber tabs: if missing on an older build, main menu keeps the game's figure.
    g_hooks = static_cast<const KilnHooksApi*>(
        api->service(KilnStr{KILN_HOOKS_SERVICE, sizeof(KILN_HOOKS_SERVICE) - 1}, KILN_HOOKS_VERSION));
    uintptr_t sel_previews_fn = 0;
    int64_t sel_save_sys = 0, rec_guid = 0, rec_setup = 0, fb_flag = 0, fb_slot = 0;
    if (!preview_held && g_hooks &&
        g_hooks->header.size >= offsetof(KilnHooksApi, raw_detour) + sizeof(g_hooks->raw_detour) && g_hooks->raw_detour &&
        sym("ui/CharacterSelectionPreviews", &sel_previews_fn) && cst("ui/selection_previews.save_system", &sel_save_sys) &&
        sel_save_sys > 0 && cst("save/char_record.guid", &rec_guid) && cst("save/char_record.setup", &rec_setup) &&
        cst("save/system.fallback_flag", &fb_flag) && cst("save/system.fallback_slot", &fb_slot) &&
        cst("menu/character.list_job", &g_l.list_job) && cst("menu/character.records", &g_l.save_records) &&
        cst("menu/character.storage_stride", &g_l.storage_stride) && cst("menu/character.record_size", &g_l.record_size) &&
        g_l.list_job > 0 && g_l.save_records > g_l.list_job && fb_flag > 0 && fb_slot > 0 &&
        rec_guid > 0 && rec_setup >= rec_guid + static_cast<int64_t>(sizeof(KilnCharEditorSlot::character_guid)) && rec_setup + KILN_CHAR_EDITOR_SETUP_BYTES <= g_l.record_size &&
        g_l.record_size * (KILN_CHAR_EDITOR_MAX_SLOTS / 2) == g_l.storage_stride) {
        g_l.sel_save_system = sel_save_sys;
        g_l.rec_guid = rec_guid;
        g_l.rec_setup = rec_setup;
        g_l.sys_fallback_flag = fb_flag;
        g_l.sys_fallback_slot = fb_slot;
        KilnHookOrder order{};
        order.size = sizeof(order);
        order.label = ks("chareditor.sel_slots");
        if (g_hooks->raw_detour(owner, sel_previews_fn, &order, reinterpret_cast<void*>(&hk_char_sel_previews),
                                &g_sel_previews_orig, &g_sel_previews_hook) == KILN_OK) {
            logf(KILN_LOG_INFO, "character_editor: main-menu character-slot observer ready");
        } else {
            g_sel_previews_hook = 0;
        }
    }
}

}  // namespace kiln::chareditor
