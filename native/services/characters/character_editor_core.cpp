// SPDX-License-Identifier: MIT
#include "character_editor_core.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace kiln::chareditor {

namespace {

constexpr uint32_t kColorWhite = 0xffffffffu;            // ABGR white
constexpr uint32_t kColorGold = 0xff5eb4e6u;             // ABGR warm ember gold (#E6B45E)
constexpr uint32_t kColorTileBg = 0xcc24201cu;           // ABGR dark slate
constexpr uint32_t kColorTileFallback = 0xff35302au;     // ABGR neutral stone
constexpr uint32_t kColorButtonBg = 0xe03d342bu;         // ABGR warm dark button
constexpr uint32_t kColorButtonDisabled = 0x8824201cu;   // ABGR muted disabled button
constexpr uint32_t kColorTextMuted = 0xff9aa4b0u;        // ABGR muted text
constexpr uint32_t kSliderSegments = 10u;

std::string copy_str(KilnStr s) {
    if (!s.ptr || s.len == 0) return {};
    const size_t n = std::min(s.len, kMaxTextLen);
    return std::string(s.ptr, n);
}

void write_fixed_str(char* dst, size_t cap, std::string_view s, uint16_t* out_len = nullptr) {
    if (!dst || cap == 0) return;
    const size_t n = std::min(cap - 1, s.size());
    if (n > 0) std::memcpy(dst, s.data(), n);
    dst[n] = '\0';
    if (out_len) *out_len = static_cast<uint16_t>(n);
}

uint32_t read_u32_le(const uint8_t* p) {
    uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

void write_u32_le(uint8_t* p, uint32_t v) { std::memcpy(p, &v, sizeof(v)); }

bool is_zero_guid(const uint8_t* p) {
    for (int i = 0; i < 16; ++i)
        if (p[i] != 0) return false;
    return true;
}

struct FrameGuard {
    UiOps& ops;
    uintptr_t h;
    explicit FrameGuard(UiOps& o, uintptr_t handle) : ops(o), h(handle) {}
    ~FrameGuard() {
        if (h) ops.end_frame(h);
    }
    FrameGuard(const FrameGuard&) = delete;
    FrameGuard& operator=(const FrameGuard&) = delete;
};

struct ScrollGuard {
    UiOps& ops;
    uintptr_t h;
    explicit ScrollGuard(UiOps& o, uintptr_t handle) : ops(o), h(handle) {}
    ~ScrollGuard() {
        if (h) ops.end_scroll(h);
    }
    ScrollGuard(const ScrollGuard&) = delete;
    ScrollGuard& operator=(const ScrollGuard&) = delete;
};

}  // namespace

bool UiTint::valid() const {
    return (abgr >> 24) && std::isfinite(intensity) && intensity > 0 && intensity <= 16;
}

bool NineSlice::valid() const {
    if (is_zero_guid(image)) return false;
    for (float v : border) {
        if (!std::isfinite(v) || v < 0 || v > 1) return false;
    }
    return border[0] + border[2] <= 1.0001f && border[1] + border[3] <= 1.0001f;
}

bool render_preset_tile_caption(std::string_view name, bool has_custom_picture, UiOps& ops) {
    if (name.empty() || has_custom_picture) return false;
    return ops.draw_text_fitted(name, kColorWhite, true, 0x0302u);
}

float snap_slider(float raw, float min_v, float max_v, float step) noexcept {
    if (!std::isfinite(min_v)) min_v = 0.0f;
    if (!std::isfinite(max_v) || max_v < min_v) max_v = min_v;
    if (!std::isfinite(raw)) raw = min_v;
    float v = std::clamp(raw, min_v, max_v);
    if (std::isfinite(step) && step > 0.0f && max_v > min_v) {
        const double k = std::round((static_cast<double>(v) - min_v) / step);
        v = static_cast<float>(std::clamp(min_v + k * step, static_cast<double>(min_v), static_cast<double>(max_v)));
    }
    return v;
}

float step_slider(float cur, int delta, float min_v, float max_v, float step) noexcept {
    if (!std::isfinite(min_v)) min_v = 0.0f;
    if (!std::isfinite(max_v) || max_v <= min_v) return min_v;
    const double eff_step = (std::isfinite(step) && step > 0) ? step : (static_cast<double>(max_v) - min_v) / kSliderSegments;
    const double value = std::clamp(cur + delta * eff_step, static_cast<double>(min_v), static_cast<double>(max_v));
    return snap_slider(static_cast<float>(value), min_v, max_v, step);
}

std::string format_slider_value(float v, float step) {
    char buf[64];
    if (!std::isfinite(v)) v = 0.0f;
    // A quarter step, or an integer step starting at 0.5, must display the value we send to the mod.
    if (std::isfinite(step) && step > 0.0f)
        std::snprintf(buf, sizeof(buf), "%.7g", static_cast<double>(v));
    else
        std::snprintf(buf, sizeof(buf), "%.2f", static_cast<double>(v));
    return std::string(buf);
}

Core::Core(Now now) : now_(now) {}

void Core::erase_owner_locked(KilnOwner owner, std::vector<uint64_t>* released_pool_keys) {
    tabs_.erase(std::remove_if(tabs_.begin(), tabs_.end(), [owner](const TabDef& t) { return t.owner == owner; }), tabs_.end());
    previews_.erase(std::remove_if(previews_.begin(), previews_.end(), [owner](const PreviewEntry& p) { return p.owner == owner; }),
                    previews_.end());
    if (released_pool_keys) {
        for (const auto& a : images_) {
            if (a.owner == owner && a.pool_key) released_pool_keys->push_back(a.pool_key);
        }
    }
    images_.erase(std::remove_if(images_.begin(), images_.end(), [owner](const ImageAsset& a) { return a.owner == owner; }),
                  images_.end());
    presets_.clear(&owner);
    // Retirement can beat the managed cancel. Its NOT_FOUND then promises a result, even for an unasked request.
    if (open_.id && open_.owner == owner && !open_.asked) end_open_locked(KILN_CHAR_EDITOR_OPEN_MOD_UNLOADED);
}

void Core::mark_owner_revoked(KilnOwner owner, std::vector<uint64_t>* released_pool_keys) {
    if (!owner) return;
    std::lock_guard lk(mu_);
    if (std::find(revoked_.begin(), revoked_.end(), owner) == revoked_.end()) revoked_.push_back(owner);
    erase_owner_locked(owner, released_pool_keys);
}

KilnResult Core::set_tab(KilnOwner owner, const KilnCharEditorTab* tab) {
    if (!owner || !tab || tab->size < sizeof(KilnCharEditorTab)) return KILN_ERR_INVALID_ARGUMENT;
    if (tab->tab_id == 0) return KILN_ERR_INVALID_ARGUMENT;
    if (tab->row_count > 0 && !tab->rows) return KILN_ERR_INVALID_ARGUMENT;

    TabDef def;
    def.owner = owner;
    def.tab_id = tab->tab_id;
    def.modes = (tab->modes & KILN_CHAR_EDITOR_SHOW_BOTH)
                    ? (tab->modes & static_cast<uint32_t>(KILN_CHAR_EDITOR_SHOW_BOTH))
                    : static_cast<uint32_t>(KILN_CHAR_EDITOR_SHOW_BOTH);
    def.order = tab->order;
    def.icon = tab->icon < kVanillaTabCount ? tab->icon : static_cast<uint32_t>(KILN_CHAR_EDITOR_ICON_BODY);
    def.camera = tab->camera <= KILN_CHAR_EDITOR_CAM_EYES ? tab->camera : static_cast<uint32_t>(KILN_CHAR_EDITOR_CAM_DEFAULT);
    def.icon_image_key = tab->icon_image_key;
    def.title = copy_str(tab->title);
    if (def.title.empty()) def.title = "Custom";

    def.rows.reserve(tab->row_count);
    for (uint32_t i = 0; i < tab->row_count; ++i) {
        const KilnCharEditorRow& r = tab->rows[i];
        if (r.size < sizeof(KilnCharEditorRow)) return KILN_ERR_INVALID_ARGUMENT;
        if (r.kind < KILN_CHAR_EDITOR_ROW_LABEL || r.kind > KILN_CHAR_EDITOR_ROW_CHOICE) return KILN_ERR_INVALID_ARGUMENT;
        if (r.item_count > 0 && !r.items) return KILN_ERR_INVALID_ARGUMENT;
        if (r.kind == KILN_CHAR_EDITOR_ROW_CHOICE &&
            (r.item_count > INT32_MAX || r.selected_index < 0 || static_cast<uint32_t>(r.selected_index) >= r.item_count))
            return KILN_ERR_INVALID_ARGUMENT;
        RowDef rd;
        rd.kind = r.kind;
        rd.row_id = r.row_id;
        rd.label = copy_str(r.label);
        rd.color_rgba = r.color_rgba;
        rd.columns = r.columns;
        rd.tile_aspect = (std::isfinite(r.tile_aspect) && r.tile_aspect > 0.0f) ? std::clamp(r.tile_aspect, 0.4f, 6.0f) : 1.0f;
        rd.selected_index = r.selected_index;
        rd.min_value = std::isfinite(r.min_value) ? r.min_value : 0.0f;
        rd.max_value = (std::isfinite(r.max_value) && r.max_value >= rd.min_value) ? r.max_value : rd.min_value;
        rd.step = (std::isfinite(r.step) && r.step >= 0.0f) ? r.step : 0.0f;
        rd.value = snap_slider(r.value, rd.min_value, rd.max_value, rd.step);
        rd.checked = r.checked ? 1u : 0u;
        rd.flags = r.flags;
        rd.items.reserve(r.item_count);
        for (uint32_t j = 0; j < r.item_count; ++j) {
            const KilnCharEditorItem& it = r.items[j];
            if (it.size < sizeof(KilnCharEditorItem)) return KILN_ERR_INVALID_ARGUMENT;
            ItemDef id;
            id.color_rgba = it.color_rgba;
            id.image_key = it.image_key;
            id.label = copy_str(it.label);
            if ((r.kind == KILN_CHAR_EDITOR_ROW_CHOICE ||
                 (r.kind == KILN_CHAR_EDITOR_ROW_TILES && (r.flags & KILN_CHAR_EDITOR_ROW_TEXT_TABS))) &&
                id.label.empty()) return KILN_ERR_INVALID_ARGUMENT;
            rd.items.push_back(std::move(id));
        }
        def.rows.push_back(std::move(rd));
    }

    std::lock_guard lk(mu_);
    if (std::find(revoked_.begin(), revoked_.end(), owner) != revoked_.end()) return KILN_ERR_REVOKED;
    for (auto& existing : tabs_) {
        if (existing.owner == owner && existing.tab_id == def.tab_id) {
            existing = std::move(def);
            return KILN_OK;
        }
    }
    tabs_.push_back(std::move(def));
    return KILN_OK;
}

KilnResult Core::remove_tab(KilnOwner owner, uint64_t tab_id) {
    if (!owner || tab_id == 0) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lk(mu_);
    const auto it = std::find_if(tabs_.begin(), tabs_.end(),
                                 [owner, tab_id](const TabDef& t) { return t.owner == owner && t.tab_id == tab_id; });
    if (it == tabs_.end()) return KILN_ERR_NOT_FOUND;
    tabs_.erase(it);
    return KILN_OK;
}

KilnResult Core::clear_owner(KilnOwner owner, std::vector<uint64_t>* released_pool_keys) {
    if (!owner) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lk(mu_);
    erase_owner_locked(owner, released_pool_keys);
    return KILN_OK;
}

KilnResult Core::set_preview(KilnOwner owner, uint32_t layer, const KilnCharEditorPreview* preview) {
    if (!owner || layer > KILN_CHAR_EDITOR_PREVIEW_LAYER_EDITOR) return KILN_ERR_INVALID_ARGUMENT;
    if (preview && preview->size < sizeof(KilnCharEditorPreview)) return KILN_ERR_INVALID_ARGUMENT;

    std::lock_guard lk(mu_);
    if (std::find(revoked_.begin(), revoked_.end(), owner) != revoked_.end()) return KILN_ERR_REVOKED;
    previews_.erase(std::remove_if(previews_.begin(), previews_.end(),
                                   [owner, layer](const PreviewEntry& p) { return p.owner == owner && p.layer == layer; }),
                    previews_.end());
    if (preview && preview->flags != 0) {
        PreviewEntry e;
        e.owner = owner;
        e.layer = layer;
        e.seq = next_preview_seq_++;
        e.data = *preview;
        previews_.push_back(e);
    }
    return KILN_OK;
}

KilnResult Core::set_draft(const uint8_t* setup44) {
    if (!setup44) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lk(mu_);
    return set_draft_locked(setup44);
}

KilnResult Core::draft_preset(const uint8_t* setup44, uint64_t pick) {
    if (!setup44) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lk(mu_);
    return pick == presets_.pick() ? set_draft_locked(setup44) : KILN_ERR_NOT_FOUND;
}

KilnResult Core::set_draft_locked(const uint8_t* setup44) {
    if (mode_ == KILN_CHAR_EDITOR_MODE_NONE) return KILN_ERR_UNAVAILABLE;
    std::memcpy(pending_draft_.data(), setup44, KILN_CHAR_EDITOR_SETUP_BYTES);
    has_pending_draft_ = true;
    std::memcpy(draft_.data(), setup44, KILN_CHAR_EDITOR_SETUP_BYTES);
    return KILN_OK;
}

uint64_t Core::begin_pick(uint64_t key) {
    std::lock_guard lk(mu_);
    has_pending_draft_ = false;
    need_sync_vanilla_selections_ = false;
    return presets_.picked(key);
}

void Core::push_pick(uint32_t kind, uint64_t key, uint64_t pick) {
    std::lock_guard lk(mu_);
    KilnCharEditorEvent ev{};
    ev.size = sizeof(ev);
    ev.kind = kind;
    ev.mode = mode_;
    ev.tab_id = key;
    ev.row_id = pick;
    ev.slot = slot_;
    std::memcpy(ev.setup, draft_.data(), KILN_CHAR_EDITOR_SETUP_BYTES);
    push_event_locked(ev);
}

KilnResult Core::supply_image(KilnOwner owner, uint64_t key, uint32_t width, uint32_t height, const uint8_t* rgba8,
                              uint32_t stride, uint64_t* out_pool_key, uint64_t* out_replaced_pool_key) {
    if (out_replaced_pool_key) *out_replaced_pool_key = 0;
    if (!owner || key == 0 || !rgba8 || width == 0 || height == 0 || width > kMaxImageDim || height > kMaxImageDim)
        return KILN_ERR_INVALID_ARGUMENT;
    const uint32_t row_bytes = width * 4u;
    const uint32_t src_stride = stride == 0 ? row_bytes : stride;
    if (src_stride < row_bytes) return KILN_ERR_INVALID_ARGUMENT;
    const size_t total = static_cast<size_t>(row_bytes) * static_cast<size_t>(height);

    std::lock_guard lk(mu_);
    if (std::find(revoked_.begin(), revoked_.end(), owner) != revoked_.end()) return KILN_ERR_REVOKED;

    uint64_t owner_bytes = 0;
    ImageAsset* existing = nullptr;
    for (auto& a : images_) {
        if (a.owner == owner) {
            if (a.key == key) existing = &a;
            else owner_bytes += a.rgba8->size();
        }
    }
    if (owner_bytes + total > kMaxImageBytesPerOwner) return KILN_ERR_BUFFER_TOO_SMALL;

    auto pixels = std::make_shared<std::vector<uint8_t>>(total);
    for (uint32_t y = 0; y < height; ++y) {
        std::memcpy(pixels->data() + static_cast<size_t>(y) * row_bytes, rgba8 + static_cast<size_t>(y) * src_stride, row_bytes);
    }

    if (existing) {
        existing->width = width;
        existing->height = height;
        existing->rgba8 = std::move(pixels);
        existing->needs_supply = true;
        existing->refused = false;
        existing->defer_count = 0u;
        existing->retry_after_frame = 0u;
        if (out_replaced_pool_key) *out_replaced_pool_key = existing->pool_key;
        existing->pool_key = next_pool_key_++;  // fresh pool key because native_image keys are immutable
        if (out_pool_key) *out_pool_key = existing->pool_key;
        return KILN_OK;
    }

    ImageAsset asset;
    asset.owner = owner;
    asset.key = key;
    asset.pool_key = next_pool_key_++;
    asset.width = width;
    asset.height = height;
    asset.rgba8 = std::move(pixels);
    asset.needs_supply = true;
    if (out_pool_key) *out_pool_key = asset.pool_key;
    images_.push_back(std::move(asset));
    return KILN_OK;
}

KilnResult Core::release_image(KilnOwner owner, uint64_t key, uint64_t* out_pool_key) {
    if (!owner || key == 0) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lk(mu_);
    const auto it = std::find_if(images_.begin(), images_.end(),
                                 [owner, key](const ImageAsset& a) { return a.owner == owner && a.key == key; });
    if (it == images_.end()) {
        if (out_pool_key) *out_pool_key = 0;
        return KILN_OK;
    }
    if (out_pool_key) *out_pool_key = it->pool_key;
    images_.erase(it);
    return KILN_OK;
}

bool Core::has_pending_image_uploads(uint32_t current_epoch, uint64_t ui_frame) {
    std::lock_guard lk(mu_);
    if (images_.empty()) return false;
    if (current_epoch != image_epoch_) {
        return std::any_of(images_.begin(), images_.end(), [](const ImageAsset& a) { return !a.refused; });
    }
    return std::any_of(images_.begin(), images_.end(), [ui_frame](const ImageAsset& a) {
        return a.needs_supply && !a.refused && ui_frame >= a.retry_after_frame;
    });
}

std::vector<ImageAsset> Core::take_pending_image_uploads(uint32_t current_epoch, uint64_t ui_frame, uint32_t* out_epoch) {
    std::lock_guard lk(mu_);
    std::vector<ImageAsset> out;
    if (current_epoch != image_epoch_) {
        image_epoch_ = current_epoch;
        for (auto& a : images_) {
            if (a.refused) continue;
            a.needs_supply = true;
            a.defer_count = 0u;
            a.retry_after_frame = 0u;
        }
    }
    if (out_epoch) *out_epoch = image_epoch_;
    for (auto& a : images_) {
        if (a.needs_supply && !a.refused && ui_frame >= a.retry_after_frame) {
            out.push_back(a);
            a.needs_supply = false;
        }
    }
    return out;
}

void Core::defer_image_uploads(const uint64_t* pool_keys, size_t count, uint64_t ui_frame, bool made_progress,
                               uint32_t batch_epoch) {
    if (!pool_keys || count == 0) return;
    std::lock_guard lk(mu_);
    if (batch_epoch != image_epoch_) return;  // epoch moved meanwhile; already re-queued immediately
    for (size_t i = 0; i < count; ++i) {
        const uint64_t pk = pool_keys[i];
        if (!pk) continue;
        for (auto& a : images_) {
            // Repeated MISSING answers for a visible picture must not push its deadline forward every frame.
            if (a.pool_key != pk || a.refused || a.needs_supply) continue;
            a.needs_supply = true;
            if (made_progress) {
                a.defer_count = 1u;
            } else if (a.defer_count < 4u) {
                ++a.defer_count;
            }
            const uint32_t shift = a.defer_count > 0u ? (a.defer_count - 1u) : 0u;
            const uint64_t delay = std::min<uint64_t>(kImageDeferMaxFrames, kImageDeferMinFrames << shift);
            a.retry_after_frame = ui_frame > std::numeric_limits<uint64_t>::max() - delay
                                      ? std::numeric_limits<uint64_t>::max()
                                      : ui_frame + delay;
            break;
        }
    }
}

bool Core::refuse_image_upload(uint64_t pool_key) {
    if (!pool_key) return false;
    std::lock_guard lk(mu_);
    for (auto& a : images_) {
        if (a.pool_key != pool_key) continue;
        if (a.refused) return false;
        a.refused = true;
        a.needs_supply = false;
        return true;
    }
    return false;
}

uint64_t Core::lookup_image_pool_key(KilnOwner owner, uint64_t key) {
    if (!owner || key == 0) return 0;
    std::lock_guard lk(mu_);
    for (const auto& a : images_) {
        if (a.owner == owner && a.key == key) return a.pool_key;
    }
    return 0;
}

void Core::note_image_epoch_moved(uint32_t new_epoch) {
    std::lock_guard lk(mu_);
    if (new_epoch == image_epoch_) return;
    image_epoch_ = new_epoch;
    for (auto& a : images_) {
        if (a.refused) continue;
        a.needs_supply = true;
        a.defer_count = 0u;
        a.retry_after_frame = 0u;
    }
}

void Core::push_event_locked(const KilnCharEditorEvent& ev) {
    if (events_.size() >= kMaxEvents) {
        // Never strand an accepted request or lose the owner of its screen. Prefer to drop a widget event.
        auto victim = std::find_if(events_.begin(), events_.end(), [](const auto& e) {
            return e.kind == KILN_CHAR_EDITOR_EV_ROW_ACTION || e.kind == KILN_CHAR_EDITOR_EV_TAB_CHANGED;
        });
        if (victim == events_.end()) {
            if (ev.kind == KILN_CHAR_EDITOR_EV_ROW_ACTION || ev.kind == KILN_CHAR_EDITOR_EV_TAB_CHANGED) return;
            victim = std::find_if(events_.begin(), events_.end(), [](const auto& e) {
                return e.kind != KILN_CHAR_EDITOR_EV_OPEN_RESULT && !e.tab_id;
            });
        }
        if (victim == events_.end()) return;
        events_.erase(victim);
    }
    events_.push_back(ev);
}

KilnResult Core::poll_events(KilnCharEditorEvent* out, uint32_t cap, uint32_t* count) {
    if (!count || (cap > 0 && !out)) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lk(mu_);
    const uint32_t n = static_cast<uint32_t>(std::min<size_t>(cap, events_.size()));
    for (uint32_t i = 0; i < n; ++i) {
        out[i] = events_.front();
        events_.pop_front();
    }
    *count = n;
    return KILN_OK;
}

void Core::fill_status(uint32_t avail_flags, std::string_view reason, KilnCharEditorStatus* out) {
    if (!out || out->size < sizeof(KilnCharEditorStatus)) return;
    std::lock_guard lk(mu_);
    out->size = sizeof(KilnCharEditorStatus);
    out->flags = avail_flags;
    out->tab_count = static_cast<uint32_t>(tabs_.size());
    out->mode = mode_;
    out->frames = frames_;
    write_fixed_str(out->reason, sizeof(out->reason), reason);
}

void Core::fill_state(uint32_t avail_flags, KilnCharEditorState* out) {
    if (!out || out->size < sizeof(KilnCharEditorState)) return;
    std::lock_guard lk(mu_);
    out->size = sizeof(KilnCharEditorState);
    out->mode = mode_;
    out->available = avail_flags;
    out->active_tab_index = active_tab_;
    out->active_mod_tab_id = active_mod_tab_id_;
    out->active_mod_tab_owner = active_mod_tab_owner_;
    out->slot = slot_;
    out->has_guid = has_guid_ ? 1u : 0u;
    std::memcpy(out->character_guid, guid_.data(), 16);
    std::memcpy(out->draft_setup, draft_.data(), KILN_CHAR_EDITOR_SETUP_BYTES);
    write_fixed_str(out->name, sizeof(out->name), name_, &out->name_len);
}

bool Core::has_tabs_for_mode(uint32_t mode) {
    std::lock_guard lk(mu_);
    const uint32_t bit = mode == KILN_CHAR_EDITOR_MODE_CREATOR ? static_cast<uint32_t>(KILN_CHAR_EDITOR_SHOW_CREATOR)
                         : mode == KILN_CHAR_EDITOR_MODE_BARBER ? static_cast<uint32_t>(KILN_CHAR_EDITOR_SHOW_BARBER)
                                                                : 0u;
    if (!bit) return false;
    for (const auto& t : tabs_)
        if (t.modes & bit) return true;
    return false;
}

uint32_t Core::current_mode() {
    std::lock_guard lk(mu_);
    return mode_;
}

uint16_t Core::active_creator_slot() {
    std::lock_guard lk(mu_);
    return mode_ == KILN_CHAR_EDITOR_MODE_CREATOR ? slot_ : 0xffffu;
}

bool Core::has_active_preview() {
    std::lock_guard lk(mu_);
    return !previews_.empty();
}

EffectivePreview Core::effective_preview() {
    std::lock_guard lk(mu_);
    EffectivePreview eff{};
    if (previews_.empty()) return eff;

    // Sort by (layer ascending, seq ascending) so higher layer / later call overrides lower.
    std::vector<const PreviewEntry*> ordered;
    ordered.reserve(previews_.size());
    for (const auto& p : previews_) ordered.push_back(&p);
    std::sort(ordered.begin(), ordered.end(), [](const PreviewEntry* a, const PreviewEntry* b) {
        if (a->layer != b->layer) return a->layer < b->layer;
        return a->seq < b->seq;
    });

    for (const PreviewEntry* p : ordered) {
        const KilnCharEditorPreview& d = p->data;
        if (d.flags & KILN_CHAR_EDITOR_PREVIEW_LOOK) {
            eff.flags |= KILN_CHAR_EDITOR_PREVIEW_LOOK;
            std::memcpy(eff.setup.data(), d.setup, KILN_CHAR_EDITOR_SETUP_BYTES);
        }
        if (d.flags & KILN_CHAR_EDITOR_PREVIEW_SKIN_COLOR) {
            eff.flags |= KILN_CHAR_EDITOR_PREVIEW_SKIN_COLOR;
            eff.skin_abgr = rgba_to_abgr(d.skin_rgba);
        }
        if (d.flags & KILN_CHAR_EDITOR_PREVIEW_EYEBROW_COLOR) {
            eff.flags |= KILN_CHAR_EDITOR_PREVIEW_EYEBROW_COLOR;
            eff.eyebrow_abgr = rgba_to_abgr(d.eyebrow_rgba);
        }
        if (d.flags & KILN_CHAR_EDITOR_PREVIEW_EYE_COLOR) {
            eff.flags |= KILN_CHAR_EDITOR_PREVIEW_EYE_COLOR;
            eff.eye_abgr = rgba_to_abgr(d.eye_rgba);
        }
        if (d.flags & KILN_CHAR_EDITOR_PREVIEW_HAIR_HIDE) {
            eff.flags = (eff.flags & ~KILN_CHAR_EDITOR_PREVIEW_HAIR_ITEM) | KILN_CHAR_EDITOR_PREVIEW_HAIR_HIDE;
            eff.hair_item = 0;
        } else if (d.flags & KILN_CHAR_EDITOR_PREVIEW_HAIR_ITEM) {
            eff.flags = (eff.flags & ~KILN_CHAR_EDITOR_PREVIEW_HAIR_HIDE) | KILN_CHAR_EDITOR_PREVIEW_HAIR_ITEM;
            eff.hair_item = d.hair_item;
        }
        if (d.flags & KILN_CHAR_EDITOR_PREVIEW_HAIR_COLOR_ID) {
            eff.flags |= KILN_CHAR_EDITOR_PREVIEW_HAIR_COLOR_ID;
            eff.hair_color_id = d.hair_color_id;
        }
        if (d.flags & KILN_CHAR_EDITOR_PREVIEW_BEARD_HIDE) {
            eff.flags = (eff.flags & ~KILN_CHAR_EDITOR_PREVIEW_BEARD_ITEM) | KILN_CHAR_EDITOR_PREVIEW_BEARD_HIDE;
            eff.beard_item = 0;
        } else if (d.flags & KILN_CHAR_EDITOR_PREVIEW_BEARD_ITEM) {
            eff.flags = (eff.flags & ~KILN_CHAR_EDITOR_PREVIEW_BEARD_HIDE) | KILN_CHAR_EDITOR_PREVIEW_BEARD_ITEM;
            eff.beard_item = d.beard_item;
        }
        if (d.flags & KILN_CHAR_EDITOR_PREVIEW_BEARD_COLOR_ID) {
            eff.flags |= KILN_CHAR_EDITOR_PREVIEW_BEARD_COLOR_ID;
            eff.beard_color_id = d.beard_color_id;
        }
    }
    return eff;
}

void Core::clear_editor_previews_locked(bool also_creator_visuals) {
    previews_.erase(std::remove_if(previews_.begin(), previews_.end(),
                                   [also_creator_visuals](const PreviewEntry& p) {
                                       return p.layer == KILN_CHAR_EDITOR_PREVIEW_LAYER_EDITOR ||
                                              (also_creator_visuals && p.layer == KILN_CHAR_EDITOR_PREVIEW_LAYER_VISUALS);
                                   }),
                    previews_.end());
    has_pending_draft_ = false;
    need_sync_vanilla_selections_ = false;
}

void Core::on_creator_begin(uint16_t slot, const uint8_t guid[16], const uint8_t setup[44], std::string_view name) {
    std::lock_guard lk(mu_);
    clear_editor_previews_locked(true);
    mode_ = KILN_CHAR_EDITOR_MODE_CREATOR;
    slot_ = slot;
    has_guid_ = guid && !is_zero_guid(guid);
    if (guid) std::memcpy(guid_.data(), guid, 16);
    else guid_.fill(0);
    if (setup) std::memcpy(draft_.data(), setup, KILN_CHAR_EDITOR_SETUP_BYTES);
    else draft_.fill(0);
    name_ = std::string(name.substr(0, kMaxTextLen));
    active_tab_ = 0;
    active_mod_tab_id_ = 0;
    active_mod_tab_owner_ = 0;
    barber_applied_ = false;

    KilnCharEditorEvent ev{};
    ev.size = sizeof(ev);
    ev.kind = KILN_CHAR_EDITOR_EV_OPENED;
    ev.row_id = presets_.picked(0);
    ev.mode = KILN_CHAR_EDITOR_MODE_CREATOR;
    ev.slot = slot_;
    ev.has_guid = has_guid_ ? 1u : 0u;
    std::memcpy(ev.character_guid, guid_.data(), 16);
    std::memcpy(ev.setup, draft_.data(), KILN_CHAR_EDITOR_SETUP_BYTES);
    write_fixed_str(ev.name, sizeof(ev.name), name_, &ev.name_len);
    push_event_locked(ev);
}

void Core::on_creator_finish(uint16_t slot, const uint8_t guid[16], bool has_guid, const uint8_t setup[44], bool has_setup,
                             std::string_view name) {
    std::lock_guard lk(mu_);
    KilnCharEditorEvent ev{};
    ev.size = sizeof(ev);
    ev.kind = KILN_CHAR_EDITOR_EV_FINISHED;
    ev.mode = KILN_CHAR_EDITOR_MODE_CREATOR;
    ev.applied = 1u;
    ev.slot = (slot != 0xffffu) ? slot : slot_;
    if (has_guid && guid && !is_zero_guid(guid)) {
        ev.has_guid = 1u;
        std::memcpy(ev.character_guid, guid, 16);
    } else if (has_guid_) {
        ev.has_guid = 1u;
        std::memcpy(ev.character_guid, guid_.data(), 16);
    }
    if (has_setup && setup) std::memcpy(ev.setup, setup, KILN_CHAR_EDITOR_SETUP_BYTES);
    else std::memcpy(ev.setup, draft_.data(), KILN_CHAR_EDITOR_SETUP_BYTES);
    const std::string_view final_name = !name.empty() ? name : std::string_view(name_);
    write_fixed_str(ev.name, sizeof(ev.name), final_name, &ev.name_len);
    push_event_locked(ev);

    clear_editor_previews_locked(true);
    mode_ = KILN_CHAR_EDITOR_MODE_NONE;
    slot_ = 0xffffu;
    has_guid_ = false;
    guid_.fill(0);
    active_tab_ = 0;
    active_mod_tab_id_ = 0;
    active_mod_tab_owner_ = 0;
}

void Core::on_creator_cancel(uint16_t slot, const uint8_t guid[16], bool has_guid) {
    std::lock_guard lk(mu_);
    if (mode_ != KILN_CHAR_EDITOR_MODE_CREATOR) return;
    if (slot != 0xffffu && slot_ != 0xffffu && slot != slot_) return;

    KilnCharEditorEvent ev{};
    ev.size = sizeof(ev);
    ev.kind = KILN_CHAR_EDITOR_EV_CANCELLED;
    ev.mode = KILN_CHAR_EDITOR_MODE_CREATOR;
    ev.applied = 0u;
    ev.slot = slot_;
    if (has_guid && guid && !is_zero_guid(guid)) {
        ev.has_guid = 1u;
        std::memcpy(ev.character_guid, guid, 16);
    } else if (has_guid_) {
        ev.has_guid = 1u;
        std::memcpy(ev.character_guid, guid_.data(), 16);
    }
    std::memcpy(ev.setup, draft_.data(), KILN_CHAR_EDITOR_SETUP_BYTES);
    write_fixed_str(ev.name, sizeof(ev.name), name_, &ev.name_len);
    push_event_locked(ev);

    clear_editor_previews_locked(true);
    mode_ = KILN_CHAR_EDITOR_MODE_NONE;
    slot_ = 0xffffu;
    has_guid_ = false;
    guid_.fill(0);
    active_tab_ = 0;
    active_mod_tab_id_ = 0;
    active_mod_tab_owner_ = 0;
}

void Core::on_barber_page(const uint8_t draft_b[44], uint64_t ui_frame) {
    std::lock_guard lk(mu_);
    const bool opening = (mode_ != KILN_CHAR_EDITOR_MODE_BARBER);
    if (opening) {
        clear_editor_previews_locked(false);
        mode_ = KILN_CHAR_EDITOR_MODE_BARBER;
        slot_ = 0xffffu;
        has_guid_ = false;
        guid_.fill(0);
        name_.clear();
        active_tab_ = 0;
        active_mod_tab_id_ = 0;
        active_mod_tab_owner_ = 0;
        barber_applied_ = false;
    }
    if (draft_b) std::memcpy(draft_.data(), draft_b, KILN_CHAR_EDITOR_SETUP_BYTES);
    last_frame_seen_ = ui_frame;
    if (opening) push_barber_opened_locked();
}

void Core::push_barber_opened_locked() {
    const bool ours = open_.id && open_.asked;
    opener_ = ours ? open_.owner : 0;
    opener_id_ = ours ? open_.id : 0;
    KilnCharEditorEvent ev{};
    ev.size = sizeof(ev);
    ev.kind = KILN_CHAR_EDITOR_EV_OPENED;
    ev.row_id = presets_.picked(0);
    ev.mode = KILN_CHAR_EDITOR_MODE_BARBER;
    ev.owner = opener_;
    ev.tab_id = opener_id_;
    ev.slot = 0xffffu;
    std::memcpy(ev.setup, draft_.data(), KILN_CHAR_EDITOR_SETUP_BYTES);
    push_event_locked(ev);
    if (ours) end_open_locked(KILN_CHAR_EDITOR_OPEN_SHOWN);
}

// ---- Opening the barber screen ----

KilnResult Core::request_open(KilnOwner owner, uint64_t* out_id, uint32_t session) {
    if (!owner || !out_id) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lk(mu_);
    if (open_disabled_) return KILN_ERR_UNAVAILABLE;
    if (std::find(revoked_.begin(), revoked_.end(), owner) != revoked_.end()) return KILN_ERR_REVOKED;
    // At most one old close and one request's opened/result/close can still arrive. Keep space even when a
    // whole burst of Busy results arrives between polls. Unrelated UI events in these slots are evictable.
    if (events_.size() >= kMaxEvents - 4) return KILN_ERR_BUFFER_TOO_SMALL;
    const uint64_t id = next_open_id_++;
    *out_id = id;
    if (open_.id) {  // answered like every other refusal: by its result event
        KilnCharEditorEvent ev{};
        ev.size = sizeof(ev);
        ev.kind = KILN_CHAR_EDITOR_EV_OPEN_RESULT;
        ev.owner = owner;
        ev.tab_id = id;
        ev.tab_index = KILN_CHAR_EDITOR_OPEN_BUSY;
        push_event_locked(ev);
        return KILN_OK;
    }
    open_ = {};
    open_.id = id;
    open_.owner = owner;
    open_.session = session;
    open_.started = now_();
    if (session) open_waiting_.store(true, std::memory_order_relaxed);
    else end_open_locked(KILN_CHAR_EDITOR_OPEN_NOT_IN_WORLD);
    return KILN_OK;
}

KilnResult Core::cancel_open(KilnOwner owner, uint64_t id) {
    if (!owner || !id) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lk(mu_);
    if (open_.id != id || open_.owner != owner || open_.asked) return KILN_ERR_NOT_FOUND;
    open_ = {};
    open_waiting_.store(false, std::memory_order_relaxed);
    return KILN_OK;
}

void Core::end_open_locked(uint32_t why) {
    if (!open_.id) return;
    KilnCharEditorEvent ev{};
    ev.size = sizeof(ev);
    ev.kind = KILN_CHAR_EDITOR_EV_OPEN_RESULT;
    ev.owner = open_.owner;
    ev.tab_id = open_.id;
    ev.tab_index = why;
    open_ = {};
    open_waiting_.store(false, std::memory_order_relaxed);
    push_event_locked(ev);
}

void Core::disable_open() {
    std::lock_guard lk(mu_);
    open_disabled_ = true;
    end_open_locked(KILN_CHAR_EDITOR_OPEN_UNAVAILABLE);
}

void Core::check_open_world(uint32_t session) {
    std::lock_guard lk(mu_);
    if (open_.id && session != open_.session) end_open_locked(KILN_CHAR_EDITOR_OPEN_NOT_IN_WORLD);
}

void Core::open_rejected(uint64_t id) {
    std::lock_guard lk(mu_);
    if (open_.id == id) end_open_locked(KILN_CHAR_EDITOR_OPEN_NOT_SEEN);
}

uint64_t Core::open_step(const OpenView& v, uint32_t session) {
    std::lock_guard lk(mu_);
    if (!open_.id) return 0;
    if (open_.session != session || (v.readable && !v.in_play)) {
        end_open_locked(KILN_CHAR_EDITOR_OPEN_NOT_IN_WORLD);
        return 0;
    }
    if (open_.asked) return 0;
    if (!v.readable) {
        open_.obstacle = KILN_CHAR_EDITOR_OPEN_UNAVAILABLE;
        return 0;
    }
    if (v.hud == 0 || v.hud == v.no_ui) {
        open_.obstacle = KILN_CHAR_EDITOR_OPEN_HUD_HIDDEN;
        return 0;
    }
    // Wait a little: the chat a command was typed in closes in a frame or two, and the last barber screen's close is seen
    // some frames late (an open before that would not be told from it).
    if (v.hud != v.in_game || mode_ != KILN_CHAR_EDITOR_MODE_NONE) {
        open_.obstacle = KILN_CHAR_EDITOR_OPEN_OTHER_SCREEN;
        return 0;
    }
    open_.asked = true;
    open_.frames = 0;
    open_.started = now_();
    open_.obstacle = KILN_CHAR_EDITOR_OPEN_NOT_SEEN;
    return open_.id;
}

void Core::keep_barber_alive(uint64_t ui_frame) {
    std::lock_guard lk(mu_);
    if (mode_ == KILN_CHAR_EDITOR_MODE_BARBER) last_frame_seen_ = ui_frame;
}

void Core::on_barber_apply(const uint8_t draft_b[44]) {
    std::lock_guard lk(mu_);
    if (mode_ != KILN_CHAR_EDITOR_MODE_BARBER) return;
    barber_applied_ = true;
    if (draft_b) std::memcpy(draft_.data(), draft_b, KILN_CHAR_EDITOR_SETUP_BYTES);
}

void Core::on_customization_page(uint32_t mode, const uint8_t draft_b[44], std::string_view name, uint32_t current_tab,
                                 uint64_t ui_frame) {
    std::lock_guard lk(mu_);
    ++frames_;
    last_frame_seen_ = ui_frame;
    if (mode == KILN_CHAR_EDITOR_MODE_CREATOR && mode_ != KILN_CHAR_EDITOR_MODE_CREATOR) {
        // Fallback open if BeginNewCharacter fired before the plugin attached
        clear_editor_previews_locked(true);
        mode_ = KILN_CHAR_EDITOR_MODE_CREATOR;
        barber_applied_ = false;
        if (draft_b) std::memcpy(draft_.data(), draft_b, KILN_CHAR_EDITOR_SETUP_BYTES);
        if (!name.empty()) name_ = std::string(name.substr(0, kMaxTextLen));
        KilnCharEditorEvent ev{};
        ev.size = sizeof(ev);
        ev.kind = KILN_CHAR_EDITOR_EV_OPENED;
        ev.row_id = presets_.picked(0);
        ev.mode = KILN_CHAR_EDITOR_MODE_CREATOR;
        ev.slot = slot_;
        ev.has_guid = has_guid_ ? 1u : 0u;
        std::memcpy(ev.character_guid, guid_.data(), 16);
        std::memcpy(ev.setup, draft_.data(), KILN_CHAR_EDITOR_SETUP_BYTES);
        write_fixed_str(ev.name, sizeof(ev.name), name_, &ev.name_len);
        push_event_locked(ev);
    } else if (mode == KILN_CHAR_EDITOR_MODE_BARBER && mode_ != KILN_CHAR_EDITOR_MODE_BARBER) {
        clear_editor_previews_locked(false);
        mode_ = KILN_CHAR_EDITOR_MODE_BARBER;
        barber_applied_ = false;
        if (draft_b) std::memcpy(draft_.data(), draft_b, KILN_CHAR_EDITOR_SETUP_BYTES);
        push_barber_opened_locked();
    }

    if (draft_b) std::memcpy(draft_.data(), draft_b, KILN_CHAR_EDITOR_SETUP_BYTES);
    if (!name.empty()) name_ = std::string(name.substr(0, kMaxTextLen));

    KilnOwner mod_owner = 0;
    uint64_t mod_tab_id = 0;
    if (current_tab >= kVanillaTabCount) {
        const auto slots = compute_slots_locked(mode);
        for (const auto& s : slots) {
            if (s.slot_index == current_tab) {
                mod_owner = s.owner;
                mod_tab_id = s.tab_id;
                break;
            }
        }
    }
    if (current_tab != active_tab_ || mod_tab_id != active_mod_tab_id_ || mod_owner != active_mod_tab_owner_) {
        active_tab_ = current_tab;
        active_mod_tab_owner_ = mod_owner;
        active_mod_tab_id_ = mod_tab_id;
        KilnCharEditorEvent ev{};
        ev.size = sizeof(ev);
        ev.kind = KILN_CHAR_EDITOR_EV_TAB_CHANGED;
        ev.mode = mode_;
        ev.tab_index = current_tab;
        ev.owner = mod_owner;
        ev.tab_id = mod_tab_id;
        push_event_locked(ev);
    }
}

void Core::on_ui_frame_tick(uint64_t ui_frame) {
    std::lock_guard lk(mu_);
    // The first tick can be the very frame of the request or call. Allow 30 more and at least one second per wait.
    if (open_.id && ++open_.frames > KILN_CHAR_EDITOR_OPEN_FRAMES &&
        now_() - open_.started >= std::chrono::seconds(1)) end_open_locked(open_.obstacle);
    if (mode_ == KILN_CHAR_EDITOR_MODE_BARBER && ui_frame >= last_frame_seen_ + kBarberGoneFrames) {
        KilnCharEditorEvent ev{};
        ev.size = sizeof(ev);
        ev.kind = barber_applied_ ? KILN_CHAR_EDITOR_EV_FINISHED : KILN_CHAR_EDITOR_EV_CANCELLED;
        ev.mode = KILN_CHAR_EDITOR_MODE_BARBER;
        ev.applied = barber_applied_ ? 1u : 0u;
        ev.owner = opener_;
        ev.tab_id = opener_id_;
        ev.slot = 0xffffu;
        std::memcpy(ev.setup, draft_.data(), KILN_CHAR_EDITOR_SETUP_BYTES);
        push_event_locked(ev);

        clear_editor_previews_locked(false);
        mode_ = KILN_CHAR_EDITOR_MODE_NONE;
        barber_applied_ = false;
        opener_ = 0;
        opener_id_ = 0;
        active_tab_ = 0;
        active_mod_tab_id_ = 0;
        active_mod_tab_owner_ = 0;
    } else if (mode_ == KILN_CHAR_EDITOR_MODE_CREATOR && last_frame_seen_ > 0 && ui_frame >= last_frame_seen_ + kCreatorGoneFrames) {
        // Safety fallback if creator exited without Finish/Cancel save hooks firing
        KilnCharEditorEvent ev{};
        ev.size = sizeof(ev);
        ev.kind = KILN_CHAR_EDITOR_EV_CANCELLED;
        ev.mode = KILN_CHAR_EDITOR_MODE_CREATOR;
        ev.applied = 0u;
        ev.slot = slot_;
        ev.has_guid = has_guid_ ? 1u : 0u;
        std::memcpy(ev.character_guid, guid_.data(), 16);
        std::memcpy(ev.setup, draft_.data(), KILN_CHAR_EDITOR_SETUP_BYTES);
        write_fixed_str(ev.name, sizeof(ev.name), name_, &ev.name_len);
        push_event_locked(ev);

        clear_editor_previews_locked(true);
        mode_ = KILN_CHAR_EDITOR_MODE_NONE;
        slot_ = 0xffffu;
        has_guid_ = false;
        guid_.fill(0);
        active_tab_ = 0;
        active_mod_tab_id_ = 0;
        active_mod_tab_owner_ = 0;
    }
}

bool Core::consume_pending_draft(uint8_t out_setup44[44]) {
    std::lock_guard lk(mu_);
    if (!has_pending_draft_) return false;
    std::memcpy(out_setup44, pending_draft_.data(), KILN_CHAR_EDITOR_SETUP_BYTES);
    has_pending_draft_ = false;
    need_sync_vanilla_selections_ = true;
    return true;
}

bool Core::take_sync_vanilla_selections_flag() {
    std::lock_guard lk(mu_);
    const bool v = need_sync_vanilla_selections_;
    need_sync_vanilla_selections_ = false;
    return v;
}

std::vector<const TabDef*> Core::sorted_tabs_for_mode_locked(uint32_t mode) const {
    const uint32_t bit = mode == KILN_CHAR_EDITOR_MODE_CREATOR ? static_cast<uint32_t>(KILN_CHAR_EDITOR_SHOW_CREATOR)
                         : mode == KILN_CHAR_EDITOR_MODE_BARBER ? static_cast<uint32_t>(KILN_CHAR_EDITOR_SHOW_BARBER)
                                                                : 0u;
    std::vector<const TabDef*> out;
    if (!bit) return out;
    for (const auto& t : tabs_) {
        if (t.modes & bit) out.push_back(&t);
    }
    std::sort(out.begin(), out.end(), [](const TabDef* a, const TabDef* b) {
        if (a->order != b->order) return a->order < b->order;
        if (a->owner != b->owner) return a->owner < b->owner;
        return a->tab_id < b->tab_id;
    });
    return out;
}

void Core::use_pager_only() {
    std::lock_guard lk(mu_);
    pager_only_ = true;
}

size_t Core::direct_count_locked(size_t visible) const {
    if (pager_only_) return 0;
    return visible <= kMaxDirectModTabs ? visible : kMaxDirectModTabs - 1;
}

std::vector<SlotAssignment> Core::compute_slots_locked(uint32_t mode) const {
    const auto visible = sorted_tabs_for_mode_locked(mode);
    const size_t direct = direct_count_locked(visible.size());
    const size_t extra = visible.size() - direct;
    const size_t count = direct + (extra != 0);
    std::vector<SlotAssignment> slots;
    slots.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        // Match render_slot if the selected tab was removed or this mode has fewer tabs.
        const bool pager = i == direct;
        const auto& tab = *visible[i + (pager && overflow_selected_ < extra ? overflow_selected_ : 0)];
        SlotAssignment s;
        s.slot_index = kVanillaTabCount + static_cast<uint32_t>(i);
        s.is_overflow_pager = pager;
        s.icon = tab.icon;
        s.camera = tab.camera;
        s.owner = tab.owner;
        s.tab_id = tab.tab_id;
        s.icon_image_key = tab.icon_image_key;
        s.title = pager ? "More" : tab.title;
        slots.push_back(std::move(s));
    }
    return slots;
}

std::vector<SlotAssignment> Core::compute_slots(uint32_t mode) {
    std::lock_guard lk(mu_);
    return compute_slots_locked(mode);
}

bool Core::build_tab_bar(const std::vector<SlotAssignment>& slots, const TabBarEntryRaw* vanilla, size_t vanilla_count,
                         std::vector<TabBarEntryRaw>* out_entries, std::vector<std::string>* out_label_storage) {
    if (!out_entries || !out_label_storage || !vanilla || vanilla_count < kVanillaTabCount - 1 ||
        vanilla_count > kVanillaTabCount || slots.empty() || slots.size() > kMaxDirectModTabs) return false;

    out_entries->clear();
    out_label_storage->clear();
    const size_t vc = vanilla_count;
    out_entries->reserve(vc + slots.size());
    out_label_storage->reserve(slots.size());

    for (size_t i = 0; i < vc; ++i) out_entries->push_back(vanilla[i]);

    // Store all label strings first so pointers never invalidate on reallocation.
    for (const auto& s : slots) out_label_storage->push_back(s.title);

    for (size_t i = 0; i < slots.size(); ++i) {
        const SlotAssignment& s = slots[i];
        TabBarEntryRaw entry{};
        entry.tab_index = static_cast<uint8_t>(vc + i);
        // Copy vanilla UiTexture matching requested icon index (fallback to entry 0).
        if (vc > 0) {
            const TabBarEntryRaw* src = &vanilla[0];
            for (size_t j = 0; j < vc; ++j) {
                if (vanilla[j].tab_index == s.icon) {
                    src = &vanilla[j];
                    break;
                }
            }
            if (src == &vanilla[0] && s.icon < vc) src = &vanilla[s.icon];
            std::memcpy(entry.icon, src->icon, sizeof(entry.icon));
        }
        const std::string& lbl = (*out_label_storage)[i];
        entry.label.ptr = lbl.c_str();
        entry.label.len = lbl.size();
        entry.label.hash = fnv1a64(lbl);
        out_entries->push_back(entry);
    }
    return true;
}

uint32_t Core::slot_camera(uint32_t mode, uint32_t tab_index) {
    if (tab_index < kVanillaTabCount) return KILN_CHAR_EDITOR_CAM_DEFAULT;
    std::lock_guard lk(mu_);
    const auto slots = compute_slots_locked(mode);
    for (const auto& s : slots) {
        if (s.slot_index == tab_index) return s.camera;
    }
    return KILN_CHAR_EDITOR_CAM_DEFAULT;
}

uint64_t Core::clamp_tab_index(uint32_t mode, uint64_t current_tab) {
    if (current_tab < kVanillaTabCount) return current_tab;
    std::lock_guard lk(mu_);
    const auto visible = sorted_tabs_for_mode_locked(mode);
    // A tab to its right can inherit the same index when the selected tab closes. Return focus to the game
    // before the replacement can see a press. Switching between live tabs under More keeps the same index.
    if (mode == mode_ && current_tab == active_tab_ && active_mod_tab_owner_ &&
        std::none_of(visible.begin(), visible.end(), [this](const TabDef* t) {
            return t->owner == active_mod_tab_owner_ && t->tab_id == active_mod_tab_id_;
        })) return fallback_tab_index(mode);
    const size_t direct = direct_count_locked(visible.size());
    const uint64_t max_tab = kVanillaTabCount + direct + (direct < visible.size());
    if (current_tab >= max_tab) return fallback_tab_index(mode);  // Name (9) in Creation, Body (0) in Barber
    return current_tab;
}

// CustomizationOptionGrid's selected frame, synchronized to the current UI frame.
float focus_strength(uint64_t time_ns) {
    constexpr uint64_t period = 1200000000;  // kiln-game-value: sigdb ui/CustomizationOptionGrid, period before its sine
    const float phase = static_cast<float>(time_ns % period) / static_cast<float>(period);
    return 0.8f + 1.2f * (0.5f + 0.5f * std::sin(6.28318530718f * phase));
}

PadInput UiOps::navigate(uintptr_t h, PadRole role) {
    if (!gamepad_active()) return {};
    PadInput input{register_node(h)};
    if (!input.glow) return input;
    had_focus_ = true;
    if (role == PadRole::Next) return input;
    // Leave Back, shoulder changes and movement between controls to the game. The page tests
    // accept again after the grid, so consume it even on an already selected item or at a limit.
    input.accept = take_action(h, 0);
    if (role == PadRole::Adjust && !input.accept) {
        const bool left = take_action(h, 6);
        const bool right = take_action(h, 7);
        input.direction = static_cast<int>(right) - static_cast<int>(left);
    }
    return input;
}

void UiOps::finish_navigation(uintptr_t root) {
    // Focus is assigned at scroll end. A press that first switches from mouse to pad, or lands
    // while a focused row disappears, must not fall through to the page as Next.
    if (gamepad_active() && !had_focus_) take_action(root, 0);
    had_focus_ = false;
}

namespace {

constexpr uint32_t kRowLabel = 0xffd5cdc0u;  // light grey, ABGR
constexpr float kRowInset = 28.0f;
constexpr float kArrow = 30.0f;

float panel_height(bool small) { return small ? 56.0f : 84.0f; }

void draw_panel(UiOps& ops, uintptr_t h, bool disabled, float glow, uint32_t background = 0) {
    const auto* a = ops.art();
    UiRect r{};
    if (a && a->corner > 0 && a->corner <= 256 && a->panel.valid() && a->outline.valid() &&
        a->dark.valid() && a->lit.valid() && a->gold.valid()) {
        if (ops.frame_rect(h, r)) {
            const bool hot = glow > 0 || (!disabled && ops.hovered(h));
            const auto rect = r.expanded(0.45f * a->corner);
            const float edge = std::min(a->corner, rect.h * 0.5f);
            UiTint fill = hot ? a->lit : a->dark;
            UiTint line = a->gold;
            if (background && !disabled) fill.abgr = background;
            if (glow > 0) line.intensity = glow;
            else if (!hot) line.intensity = 0.4f;
            if (disabled) {
                fill.intensity *= 0.5f;
                line.intensity *= 0.5f;
            }
            if (ops.draw_nine(h, rect, a->panel, edge, fill)) {
                // The game's full widget tiles this pattern under a mask. Keep our single layer within the panel.
                UiTint pattern = a->pattern_colour;
                pattern.abgr = (pattern.abgr & 0xffffffu) | (hot ? 0x66000000u : 0x33000000u);
                if (!disabled && (!a->pattern.valid() || !pattern.valid() ||
                                  !ops.draw_nine(h, r, a->pattern, 0, pattern))) ops.plain("panel pattern unavailable");
                const auto& edge_art = glow > 0 && a->selected.valid() ? a->selected : a->outline;
                if (ops.draw_nine(h, rect, edge_art, edge, line)) return;
            }
            ops.plain("panel draw unavailable");
        }
    } else {
        ops.plain("panel art or native drawing unavailable");
    }
    if (glow > 0) ops.fill_rect(h, kColorGold, glow);
    else ops.fill_rect(h, disabled ? kColorButtonDisabled : (background ? background : kColorButtonBg), 1.0f);
}

void draw_selector(UiOps& ops, uint64_t& id, uintptr_t h, const RowDef& row, std::string_view value,
                   bool small, bool disabled, float glow) {
    draw_panel(ops, h, disabled, glow);
    const uint32_t colour = disabled ? kColorTextMuted : kColorWhite;
    const auto* a = ops.art();
    UiRect r{};
    bool arrow = false;
    if (a && a->arrow.valid() && ops.frame_rect(h, r)) {
        const UiRect dst{r.x + r.w - kRowInset - kArrow, r.y + (r.h - kArrow) * 0.5f, kArrow, kArrow};
        arrow = ops.draw_nine(h, dst, a->arrow, 0, {colour, 1.0f});
        if (!arrow) ops.plain("arrow draw unavailable");
    } else if (!a || !a->arrow.valid()) {
        ops.plain("arrow art unavailable");
    }
    const uint64_t arrow_id = ++id;
    if (!arrow) {
        FrameGuard glyph(ops, ops.begin_child(arrow_id, 0, 0, 0, kRowInset, 0));
        if (glyph.h) ops.row_text(">", colour, small, 0x0203u, true);
    }
    FrameGuard inset(ops, ops.begin_child(++id, 0, kRowInset, 0, kRowInset + kArrow + 8, 0));
    if (!inset.h) return;
    FrameGuard parts(ops, ops.begin_columns(2, 12));
    if (!parts.h) return;
    {
        FrameGuard label(ops, ops.begin_child(++id, 0, 0, 0, 0, 0));
        if (label.h && !row.label.empty()) ops.row_text(row.label, disabled ? kColorTextMuted : kRowLabel, small, 0x0201u, false);
    }
    FrameGuard right(ops, ops.begin_child(++id, 0, 0, 0, 0, 0));
    if (right.h) ops.row_text(value, colour, small, 0x0203u, true);
}

struct SliderInput {
    float value;
    uint8_t state = 0;  // ClickTest 1 press, 2 held. Minus and plus are single presses.
};

void plain_rule(UiOps& ops, uint64_t id, float height, float thickness, float left, float right, uint32_t colour) {
    const float y = std::max(0.0f, (height - thickness) * 0.5f);
    FrameGuard rule(ops, ops.begin_child(id, 0, left, y, right, y));
    if (rule.h) ops.fill_rect(rule.h, colour, 1);
}

void draw_track(UiOps& ops, uintptr_t h, uint64_t id, float height, const RowDef& row, bool disabled, SliderInput& input) {
    const double range = static_cast<double>(row.max_value) - row.min_value;
    const float fraction = range > 0 ? static_cast<float>((static_cast<double>(row.value) - row.min_value) / range) : 0;
    const uint32_t active = disabled ? kColorTextMuted : (row.color_rgba ? rgba_to_abgr(row.color_rgba) : kColorGold);
    const auto* a = ops.art();
    UiRect r{};
    const bool measured = ops.frame_rect(h, r) && r.w > 0;
    const auto pick = [&](float t, uint8_t state) {
        if (input.state) return;
        const float raw = static_cast<float>(row.min_value + std::clamp(t, 0.0f, 1.0f) * range);
        input = {snap_slider(raw, row.min_value, row.max_value, row.step), state};
    };
    if (measured) {
        const float x = fraction * r.w;
        const float mid = r.y + r.h * 0.5f;
        const auto line = [&](float start, float end, uint32_t tint) {
            if (end <= start) return;
            const UiRect dst{r.x + start, mid - 1.5f, end - start, 3};
            if (!a || !a->rail.valid() || !ops.draw_nine(h, dst, a->rail, 0, {tint, 1})) {
                ops.plain("slider line unavailable");
                plain_rule(ops, ++id, height, 3, start, r.w - end, tint);
            }
        };
        line(0, x, active);
        line(x, r.w, 0x80ffffffu);
        if (!a || !a->knob.valid() ||
            !ops.draw_nine(h, {r.x + x - 10, mid - 10, 20, 20}, a->knob, 0, {disabled ? kColorTextMuted : kColorWhite, 1})) {
            ops.plain("slider handle unavailable");
            plain_rule(ops, ++id, height, 20, std::max(0.0f, x - 3), std::max(0.0f, r.w - x - 3),
                       disabled ? kColorTextMuted : kColorWhite);
        }
        float pointer = 0;
        if (disabled || ops.gamepad_active()) return;
        if (ops.pointer_x(h, pointer)) {
            const auto state = ops.press_state(h);
            if (state == 1 || state == 2) pick((pointer - r.x) / r.w, state);
            return;
        }
    }
    // No pointer probe (or no rectangle yet). Continuous-looking line over 21 adjacent click targets.
    // If we have a rectangle the real art above is already visible, so the targets are transparent.
    constexpr unsigned stops = 21;
    FrameGuard hits(ops, ops.begin_columns(stops, 0));
    if (!hits.h) return;
    const auto knob = static_cast<unsigned>(std::round(fraction * (stops - 1)));
    for (unsigned i = 0; i < stops; ++i) {
        FrameGuard cell(ops, ops.begin_child(++id, 0, 0, 0, 0, 0));
        if (!cell.h) continue;
        if (!measured)
            plain_rule(ops, ++id, height, i == knob ? 20.0f : 3.0f, 0, 0, i <= knob ? active : 0x80ffffffu);
        if (!disabled && !ops.gamepad_active() && ops.click_test(cell.h)) pick(static_cast<float>(i) / (stops - 1), 1);
    }
}

SliderInput draw_slider(UiOps& ops, uintptr_t h, uint64_t& id, const RowDef& row, bool small, bool disabled) {
    const auto pad = disabled ? PadInput{} : ops.navigate(h, PadRole::Adjust);
    SliderInput input{row.value};
    if (pad.direction || pad.accept)
        input = {step_slider(row.value, pad.direction < 0 ? -1 : 1, row.min_value, row.max_value, row.step), 1};
    draw_panel(ops, h, disabled, pad.glow);
    const uint32_t ink = disabled ? kColorTextMuted : kColorWhite;
    UiRect r{};
    const bool measured = ops.frame_rect(h, r) && r.w >= 300;
    // Label, minus, track, plus, value. If no measurement is available keep all five parts reachable.
    const float width = measured ? r.w : 0;
    const float left = width * 0.32f;
    const float right = width * 0.82f;
    const float button = 34;
    FrameGuard columns(ops, measured ? 0 : ops.begin_columns(5, 4));
    if (!measured && !columns.h) return input;
    const auto part = [&](float start, float end) {
        return ops.begin_child(++id, 0, measured ? start : 0, 0, measured ? width - end : 0, 0);
    };
    {
        FrameGuard label(ops, part(kRowInset, left - 4));
        if (label.h && !row.label.empty()) ops.row_text(row.label, disabled ? kColorTextMuted : kRowLabel, small, 0x0201u, false);
    }
    const auto step = [&](float start, int direction) {
        FrameGuard key(ops, part(start, start + button));
        if (!key.h) return;
        ops.row_text(direction < 0 ? "-" : "+", ink, small, 0x0202u, true);
        if (!disabled && !ops.gamepad_active() && ops.click_test(key.h) && !input.state)
            input = {step_slider(row.value, direction, row.min_value, row.max_value, row.step), 1};
    };
    step(left, -1);
    {
        FrameGuard track(ops, part(left + button, right - button));
        if (track.h) draw_track(ops, track.h, id, panel_height(small), row, disabled, input);
        id += 48;  // reserve the fallback hit cells and rules even when the native pointer is available
    }
    step(right - button, 1);
    FrameGuard value(ops, part(right + 4, width - kRowInset));
    if (value.h) ops.row_text(format_slider_value(input.value, row.step), ink, small, 0x0203u, true);
    return input;
}

bool has_tile_art(const EditorArt* art, bool colour) {
    return art && art->tile.valid() && art->corner > 0 && art->corner <= 256 &&
           art->selected.valid() && art->gold.valid() && (!colour || art->shadow.valid());
}

void draw_tile(UiOps& ops, uintptr_t cell, uint64_t inner_id, uint64_t strip_id, KilnOwner owner, const ItemDef& item,
               float height, bool colour, bool selected, bool disabled, float glow) {
    const auto* art = ops.art();
    UiRect r{};
    const bool ready = has_tile_art(art, colour);
    if (!ready) ops.plain("tile art or native drawing unavailable");

    const auto contents = [&](uintptr_t h) {
        if (!colour && item.image_key) {
            const auto id = ops.resolve_image(owner, item.image_key, h);
            if (id && ops.draw_image(h, id, kColorWhite, 1.0f)) return true;
        }
        ops.fill_rect(h, item.color_rgba ? rgba_to_abgr(item.color_rgba) : kColorTileFallback, 1.0f);
        return false;
    };
    const auto caption = [&](bool picture, float room) {
        if (colour || item.label.empty()) return;
        if (picture) {
            FrameGuard strip(ops, ops.begin_bottom_strip(strip_id, std::min(kTileLabelStripHeight, room)));
            if (strip.h) {
                ops.fill_rect(strip.h, kColorLabelStripBg, 1.0f);
                ops.draw_text_fitted(item.label, kColorWhite, true, 0x0202u);
                return;
            }
        }
        ops.draw_text_fitted(item.label, kColorWhite, true, 0x0202u);
    };

    // CustomizationOptionGrid draws on the cell itself. The transparent fringe extends outside it.
    if (ready && ops.frame_rect(cell, r)) {
        const bool picture = contents(cell);
        const float c = art->corner * (colour ? 0.75f : 1.0f);
        const UiRect expanded = r.expanded(c * 0.5f);
        const UiTint edge{kColorWhite, !disabled && ops.hovered(cell) ? 1.5f : 1.0f};
        UiTint gold = art->gold;
        if (glow > 0) gold.intensity = glow;
        if (ops.draw_nine(cell, expanded, art->tile, c, edge) &&
            (!selected || !colour || ops.draw_nine(cell, r, art->shadow, 5.0f, {0xff000000u, 1.0f})) &&
            ((!selected && !glow) || ops.draw_nine(cell, expanded, art->selected, c, gold))) {
            caption(picture, height);
            return;
        }
        ops.plain("tile frame draw unavailable");
    }
    // Keep one inset per kind even on the plain path. A selection must never resize the image or its column.
    const float inset = colour ? 1.0f : 2.0f;
    if (glow > 0) ops.fill_rect(cell, kColorGold, glow);
    else ops.fill_rect(cell, selected ? (colour ? kColorWhite : kColorGold) : kColorTileBg, 1.0f);
    FrameGuard inner(ops, ops.begin_child(inner_id, 0.0f, inset, inset, inset, inset));
    caption(contents(inner.h ? inner.h : cell), std::max(1.0f, height - 2.0f * inset));
}

}  // namespace

void Core::render_tab_body(const TabDef& tab, uint32_t mode, UiOps& ops, std::vector<KilnCharEditorEvent>& out_events) {
    uint64_t widget_id = 0x4b494c4e00000000ull ^ (tab.tab_id << 16);
    for (size_t ri = 0; ri < tab.rows.size(); ++ri) {
        const RowDef& row = tab.rows[ri];
        const bool disabled = (row.flags & KILN_CHAR_EDITOR_ROW_DISABLED) != 0;
        const bool small_text = (row.flags & KILN_CHAR_EDITOR_ROW_SMALL) != 0;
        const uint32_t row_abgr = row.color_rgba ? rgba_to_abgr(row.color_rgba) : (disabled ? kColorTextMuted : kColorWhite);

        switch (row.kind) {
            case KILN_CHAR_EDITOR_ROW_LABEL: {
                if (!row.label.empty()) ops.draw_text_fitted(row.label, row_abgr, small_text, 0x0101u);
                break;
            }
            case KILN_CHAR_EDITOR_ROW_SWATCHES:
            case KILN_CHAR_EDITOR_ROW_TILES: {
                if (!row.label.empty())
                    ops.row_text(row.label, disabled ? kColorTextMuted : kRowLabel, false, 0x0201u, false);
                const bool colour = row.kind == KILN_CHAR_EDITOR_ROW_SWATCHES;
                if (row.items.empty()) break;
                const bool tabs = !colour && (row.flags & KILN_CHAR_EDITOR_ROW_TEXT_TABS);
                const uint32_t cols = tabs ? static_cast<uint32_t>(row.items.size())
                                           : (row.columns ? std::clamp(row.columns, 1u, colour ? 16u : 10u) : (colour ? 8u : 4u));
                const float height = tabs ? 40.0f : (colour ? 36.0f : 72.0f * row.tile_aspect);
                const float gap = tabs ? std::min(40.0f, 120.0f / cols) : 8.0f;
                FrameGuard grid(ops, ops.begin_grid(cols, gap, tabs ? 0.0f : gap));
                if (!grid.h) break;
                // Give every column weight, including unused columns of a short single row.
                const size_t count = std::max<size_t>(cols, row.items.size());
                for (size_t i = 0; i < count; ++i) {
                    FrameGuard cell(ops, ops.begin_child(++widget_id, height, 0, 0, 0, 0));
                    // Reserve both IDs even while uploading or on the plain path. Later cells keep their input state.
                    const uint64_t inner_id = ++widget_id;
                    const uint64_t strip_id = ++widget_id;
                    if (!cell.h) continue;
                    if (i >= row.items.size()) {
                        if (!has_tile_art(ops.art(), colour)) {
                            const float pad = colour ? 1.0f : 2.0f;
                            FrameGuard placeholder(ops, ops.begin_child(inner_id, 0, pad, pad, pad, pad));
                        }
                        continue;
                    }
                    const bool selected = static_cast<int32_t>(i) == row.selected_index;
                    const auto pad = disabled ? PadInput{} : ops.navigate(cell.h, PadRole::Pick);
                    if (tabs) {
                        if (pad.glow > 0) draw_panel(ops, cell.h, false, pad.glow);
                        const uint32_t ink = disabled ? kColorTextMuted : (selected ? kColorWhite : 0xabd5cdc0u);
                        ops.row_text(row.items[i].label, ink, false, 0x0202u, selected);
                    } else {
                        draw_tile(ops, cell.h, inner_id, strip_id, tab.owner, row.items[i], height, colour, selected, disabled, pad.glow);
                    }
                    if (pad.accept || (!disabled && !ops.gamepad_active() && ops.click_test(cell.h))) {
                        KilnCharEditorEvent ev{};
                        ev.size = sizeof(ev);
                        ev.kind = KILN_CHAR_EDITOR_EV_ROW_ACTION;
                        ev.mode = mode;
                        ev.owner = tab.owner;
                        ev.tab_id = tab.tab_id;
                        ev.row_id = row.row_id;
                        ev.item_index = static_cast<int32_t>(i);
                        out_events.push_back(ev);
                    }
                }
                break;
            }
            case KILN_CHAR_EDITOR_ROW_SLIDER: {
                FrameGuard panel(ops, ops.begin_child(++widget_id, panel_height(small_text), 0, 0, 0, 0));
                if (!panel.h) break;
                const auto input = draw_slider(ops, panel.h, widget_id, row, small_text, disabled || row.max_value <= row.min_value);
                // render_slot applies each emitted value before the next frame, including during a held drag.
                if (!input.state || input.value == row.value) break;
                KilnCharEditorEvent ev{};
                ev.size = sizeof(ev);
                ev.kind = KILN_CHAR_EDITOR_EV_ROW_ACTION;
                ev.mode = mode;
                ev.owner = tab.owner;
                ev.tab_id = tab.tab_id;
                ev.row_id = row.row_id;
                ev.item_index = -1;
                ev.slider_value = input.value;
                out_events.push_back(ev);
                break;
            }
            case KILN_CHAR_EDITOR_ROW_CHOICE:
            case KILN_CHAR_EDITOR_ROW_TOGGLE: {
                FrameGuard panel(ops, ops.begin_child(++widget_id, panel_height(small_text), 0, 0, 0, 0));
                if (!panel.h) break;
                const bool choice = row.kind == KILN_CHAR_EDITOR_ROW_CHOICE;
                const bool inactive = disabled || (choice && row.items.size() < 2);
                const std::string value = choice ? row.items[static_cast<size_t>(row.selected_index)].label
                                                 : ops.toggle_text(row.checked != 0);
                const auto pad = inactive ? PadInput{} : ops.navigate(panel.h, choice ? PadRole::Adjust : PadRole::Pick);
                draw_selector(ops, widget_id, panel.h, row, value, small_text, inactive, pad.glow);
                if (pad.accept || pad.direction || (!inactive && !ops.gamepad_active() && ops.click_test(panel.h))) {
                    ops.toggle_sound();
                    KilnCharEditorEvent ev{};
                    ev.size = sizeof(ev);
                    ev.kind = KILN_CHAR_EDITOR_EV_ROW_ACTION;
                    ev.mode = mode;
                    ev.owner = tab.owner;
                    ev.tab_id = tab.tab_id;
                    ev.row_id = row.row_id;
                    ev.item_index = -1;
                    if (choice) {
                        const int32_t count = static_cast<int32_t>(row.items.size());
                        ev.item_index = pad.direction < 0 ? (row.selected_index ? row.selected_index - 1 : count - 1)
                                                          : (row.selected_index + 1) % count;
                    } else {
                        ev.toggle_value = row.checked ? 0u : 1u;
                    }
                    out_events.push_back(ev);
                }
                break;
            }
            case KILN_CHAR_EDITOR_ROW_BUTTON: {
                FrameGuard btn(ops, ops.begin_child(++widget_id, panel_height(small_text), 0, 0, 0, 0));
                if (!btn.h) break;
                const auto pad = disabled ? PadInput{} : ops.navigate(btn.h, PadRole::Pick);
                draw_panel(ops, btn.h, disabled, pad.glow, row.color_rgba ? rgba_to_abgr(row.color_rgba) : 0);
                if (!row.label.empty()) {
                    FrameGuard text(ops, ops.begin_child(++widget_id, 0, kRowInset, 0, kRowInset, 0));
                    ops.row_text(row.label, disabled ? kColorTextMuted : kColorWhite, small_text, 0x0202u, true);
                }
                if (pad.accept || (!disabled && !ops.gamepad_active() && ops.click_test(btn.h))) {
                    KilnCharEditorEvent ev{};
                    ev.size = sizeof(ev);
                    ev.kind = KILN_CHAR_EDITOR_EV_ROW_ACTION;
                    ev.mode = mode;
                    ev.owner = tab.owner;
                    ev.tab_id = tab.tab_id;
                    ev.row_id = row.row_id;
                    ev.item_index = -1;
                    out_events.push_back(ev);
                }
                break;
            }
            default:
                break;
        }
    }
}

bool Core::render_slot(uint32_t mode, uint32_t tab_index, UiOps& ops, const SlotAssignment* expected) {
    if (tab_index < kVanillaTabCount) return false;
    const size_t rel = static_cast<size_t>(tab_index - kVanillaTabCount);
    // Copy only the tab(s) this slot draws (the widgets run unlocked): one tab for a direct slot, the extra tabs for
    // the overflow pager (it can switch tabs on this frame's click).
    std::vector<TabDef> drawn;
    bool pager = false;
    uint32_t overflow_sel = 0;
    {
        std::lock_guard lk(mu_);
        const auto visible = sorted_tabs_for_mode_locked(mode);
        if (visible.empty()) return false;
        overflow_sel = overflow_selected_;
        const size_t direct = direct_count_locked(visible.size());
        if (rel < direct) {
            drawn.push_back(*visible[rel]);
        } else if (rel == direct && direct < visible.size()) {
            pager = true;
            drawn.reserve(visible.size() - direct);
            for (size_t i = direct; i < visible.size(); ++i) drawn.push_back(*visible[i]);
        }
    }

    std::vector<KilnCharEditorEvent> generated;
    uint32_t new_overflow_sel = overflow_sel;

    if (drawn.empty()) return false;
    if (pager && new_overflow_sel >= drawn.size()) new_overflow_sel = 0;
    const auto& page = drawn[pager ? new_overflow_sel : 0];
    if (expected && (page.owner != expected->owner || page.tab_id != expected->tab_id ||
                     pager != expected->is_overflow_pager)) return false;
    ScrollGuard scroll(ops, ops.begin_scroll(page.owner, page.tab_id));
    FrameGuard root(ops, ops.begin_vstack(10.0f));
    if (!root.h) return true;

    if (!pager) {
        render_tab_body(drawn[0], mode, ops, generated);
    } else {
        // Draw the tabs under More, then the selected tab's body.
        const size_t extra_count = drawn.size();
        {
            const uint32_t cols = static_cast<uint32_t>(std::min<size_t>(extra_count, 4u));
            FrameGuard bar(ops, ops.begin_grid(cols, 6.0f, 6.0f));
            if (bar.h) {
                for (size_t i = 0; i < extra_count; ++i) {
                    FrameGuard pill(ops, ops.begin_child(0x4b494c4effff0000ull + i, 30.0f, 0.0f, 0.0f, 0.0f, 0.0f));
                    if (!pill.h) continue;
                    const auto pad = ops.navigate(pill.h, PadRole::Pick);
                    if (pad.glow > 0) draw_panel(ops, pill.h, false, pad.glow);
                    else ops.fill_rect(pill.h, (i == new_overflow_sel) ? kColorGold : kColorButtonBg, 1.0f);
                    ops.draw_text_fitted(drawn[i].title, kColorWhite, true, 0x0202u);
                    if (pad.accept || (!ops.gamepad_active() && ops.click_test(pill.h)))
                        new_overflow_sel = static_cast<uint32_t>(i);
                }
            }
        }
        render_tab_body(drawn[new_overflow_sel], mode, ops, generated);
    }

    // On the game grid A always means Next. Here it picks a control until focus reaches this stop.
    // Back belongs to the surrounding creator/barber at every stop, including this one.
    if (ops.gamepad_active()) {
        FrameGuard next(ops, ops.begin_child(0x4b494c4e4e455854ull, panel_height(true), 0, 0, 0, 0));
        if (next.h) {
            const auto pad = ops.navigate(next.h, PadRole::Next);
            draw_panel(ops, next.h, false, pad.glow);
            ops.row_text(ops.next_text(), kColorWhite, false, 0x0202u, true);
        }
    }

    ops.finish_navigation(root.h);

    if (!generated.empty() || new_overflow_sel != overflow_sel) {
        std::lock_guard lk(mu_);
        overflow_selected_ = new_overflow_sel;
        for (const auto& ev : generated) {
            // Update local row state immediately so toggles/sliders/selections feel responsive next frame
            for (auto& t : tabs_) {
                if (t.owner != ev.owner || t.tab_id != ev.tab_id) continue;
                for (auto& r : t.rows) {
                    if (r.row_id != ev.row_id) continue;
                    if (r.kind == KILN_CHAR_EDITOR_ROW_SWATCHES || r.kind == KILN_CHAR_EDITOR_ROW_TILES ||
                        r.kind == KILN_CHAR_EDITOR_ROW_CHOICE) {
                        // A concurrent SetTab may have shortened or replaced the list while drawing unlocked.
                        if (ev.item_index >= 0 && static_cast<size_t>(ev.item_index) < r.items.size())
                            r.selected_index = ev.item_index;
                    } else if (r.kind == KILN_CHAR_EDITOR_ROW_TOGGLE) {
                        r.checked = ev.toggle_value ? 1u : 0u;
                    } else if (r.kind == KILN_CHAR_EDITOR_ROW_SLIDER) {
                        r.value = ev.slider_value;
                    }
                    // Drawing runs unlocked. A row removed during input has no recipient.
                    push_event_locked(ev);
                    break;
                }
                break;
            }
        }
    }
    return true;
}

bool Core::compose_preview_before(const uint8_t* setup_in, uint8_t setup_out[44], bool* preset_changed, uint32_t* out_preset_id,
                                  bool* out_hair_override, uint32_t* out_hair_item, bool* out_hair_hide, bool* out_beard_override,
                                  uint32_t* out_beard_item, bool* out_beard_hide) {
    if (preset_changed) *preset_changed = false;
    if (out_preset_id) *out_preset_id = 0;
    if (out_hair_override) *out_hair_override = false;
    if (out_hair_item) *out_hair_item = 0;
    if (out_hair_hide) *out_hair_hide = false;
    if (out_beard_override) *out_beard_override = false;
    if (out_beard_item) *out_beard_item = 0;
    if (out_beard_hide) *out_beard_hide = false;

    const EffectivePreview eff = effective_preview();
    if (eff.flags == 0 || !setup_in || !setup_out) return false;

    std::memcpy(setup_out, setup_in, KILN_CHAR_EDITOR_SETUP_BYTES);
    bool modified = false;
    const uint32_t orig_preset = read_u32_le(setup_in + kSetupPresetOff);

    if (eff.flags & KILN_CHAR_EDITOR_PREVIEW_LOOK) {
        std::memcpy(setup_out, eff.setup.data(), KILN_CHAR_EDITOR_SETUP_BYTES);
        const uint32_t new_preset = read_u32_le(setup_out + kSetupPresetOff);
        if (new_preset != 0 && new_preset != orig_preset) {
            if (preset_changed) *preset_changed = true;
            if (out_preset_id) *out_preset_id = new_preset;
        }
        modified = true;
    }
    if (eff.flags & KILN_CHAR_EDITOR_PREVIEW_HAIR_HIDE) {
        write_u32_le(setup_out + kSetupHairOff, 0u);
        if (out_hair_override) *out_hair_override = true;
        if (out_hair_hide) *out_hair_hide = true;
        modified = true;
    } else if (eff.flags & KILN_CHAR_EDITOR_PREVIEW_HAIR_ITEM) {
        write_u32_le(setup_out + kSetupHairOff, eff.hair_item);
        if (out_hair_override) *out_hair_override = true;
        if (out_hair_item) *out_hair_item = eff.hair_item;
        modified = true;
    }
    if (eff.flags & KILN_CHAR_EDITOR_PREVIEW_HAIR_COLOR_ID) {
        write_u32_le(setup_out + kSetupHairColorOff, eff.hair_color_id);
        modified = true;
    }
    if (eff.flags & KILN_CHAR_EDITOR_PREVIEW_BEARD_HIDE) {
        write_u32_le(setup_out + kSetupBeardOff, 0u);
        if (out_beard_override) *out_beard_override = true;
        if (out_beard_hide) *out_beard_hide = true;
        modified = true;
    } else if (eff.flags & KILN_CHAR_EDITOR_PREVIEW_BEARD_ITEM) {
        write_u32_le(setup_out + kSetupBeardOff, eff.beard_item);
        if (out_beard_override) *out_beard_override = true;
        if (out_beard_item) *out_beard_item = eff.beard_item;
        modified = true;
    }
    if (eff.flags & KILN_CHAR_EDITOR_PREVIEW_BEARD_COLOR_ID) {
        write_u32_le(setup_out + kSetupBeardColorOff, eff.beard_color_id);
        modified = true;
    }
    return modified;
}

void Core::apply_preview_after(uint8_t* records_base, const PreviewRecordLayout& layout) {
    if (!records_base) return;
    const EffectivePreview eff = effective_preview();
    const bool has_skin = (eff.flags & KILN_CHAR_EDITOR_PREVIEW_SKIN_COLOR) != 0;
    const bool has_eyebrow = (eff.flags & KILN_CHAR_EDITOR_PREVIEW_EYEBROW_COLOR) != 0;
    const bool has_eye = (eff.flags & KILN_CHAR_EDITOR_PREVIEW_EYE_COLOR) != 0;
    if (!has_skin && !has_eyebrow && !has_eye) return;

    const uint32_t last = std::min(layout.body_last, layout.slot_count > 0 ? layout.slot_count - 1 : 0u);
    for (uint32_t i = 0; i <= last; ++i) {
        uint8_t* rec = records_base + static_cast<size_t>(i) * layout.stride;
        uint8_t* cursor = rec + layout.base;
        const uint8_t* guid = cursor + layout.guid_disp;
        if (is_zero_guid(guid)) continue;
        if (has_skin) write_u32_le(cursor + layout.color0_disp, eff.skin_abgr);
        if (has_eyebrow) write_u32_le(cursor + layout.color1_disp, eff.eyebrow_abgr);
        if (has_eye) write_u32_le(cursor, eff.eye_abgr);
        cursor[layout.flag_disp] = 1u;
    }
}

uint32_t Core::resolve_preview_gradient_color(uint8_t slot, uint8_t hair_slot, uint8_t beard_slot) {
    const EffectivePreview eff = effective_preview();
    if (slot == hair_slot && (eff.flags & KILN_CHAR_EDITOR_PREVIEW_HAIR_COLOR_ID)) return eff.hair_color_id;
    if (slot == beard_slot && (eff.flags & KILN_CHAR_EDITOR_PREVIEW_BEARD_COLOR_ID)) return eff.beard_color_id;
    return 0u;
}

}  // namespace kiln::chareditor
