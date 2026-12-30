// SPDX-License-Identifier: MIT
// gate: binder definitions (runtime coordinator for workshop recipe lists, client UI unlocked recipe lists, and workshop map; writes via recipe_room.cpp PatchGroup and checked live WorkshopMapRehash)
// gate: raw-function mid-hook on content/UnlockedRecipeUpdateDone (installed only when client UI lists expand past stock) and SEH-guarded calls to content/WorkshopMapRehash and content/WorkshopMapRelease for verified private map growth
#include "recipe_room_runtime.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../../core/src/hooks_protect_internal.h"
#include "../../core/src/limits_internal.h"
#include "content.h"
#include "kiln_hook.hpp"
#include "recipe_room.h"
#include "services/kiln_assets.h"

namespace kc::recipe_room {
namespace {

namespace rl = kiln::recipe_list;

constexpr char kFeatMap[] = "content.workshop_map";
constexpr char kQualMap[] = "qualified/content.workshop_map";
constexpr char kFeatWs[] = "content.recipe_lists";
constexpr char kQualWs[] = "qualified/content.recipe_lists";
constexpr char kFeatUi[] = "content.recipe_ui_lists";
constexpr char kQualUi[] = "qualified/content.recipe_ui_lists";
constexpr char kFeatUiRecipeMaps[] = "content.recipe_ui_state_maps";
constexpr char kQualUiRecipeMaps[] = "qualified/content.recipe_ui_state_maps";

constexpr char kKeyWorkshops[] = "recipes.workshops";
constexpr char kKeyUiRecipeState[] = "recipes.ui.state";
constexpr char kKeyUiRecipeSeen[] = "recipes.ui.seen";

KilnStr ks(const char* s) { return KilnStr{s, std::strlen(s)}; }
KilnStr ks(const std::string& s) { return KilnStr{s.data(), s.size()}; }

template <class T>
const T* get_service(const KilnApi* api, const char* name, uint32_t version, size_t min_size) {
    if (!api || !api->service) return nullptr;
    const auto* t = static_cast<const T*>(api->service(ks(name), version));
    return t && t->header.size >= min_size ? t : nullptr;
}

const KilnLimitsInternalApi* limits_api(const KilnApi* api) {
    return get_service<KilnLimitsInternalApi>(api, KILN_LIMITS_INTERNAL_SERVICE, KILN_LIMITS_INTERNAL_VERSION,
                                              sizeof(KilnLimitsInternalApi));
}

KilnLimitScope process_scope() {
    return KilnLimitScope{KILN_LIMIT_SCOPE_PROCESS, KILN_CAPACITY_NO_WORLD_KIND, 0u, 0u};
}

std::string workshop_limit_key(uint32_t wid) {
    return "recipes.workshop." + std::to_string(wid);
}

std::string ui_limit_key(UiFamily fam, uint32_t wid) {
    return std::string("recipes.unlocked.") + ui_family_name(fam) + "." + std::to_string(wid);
}

class LiveCode final : public Code {
public:
    LiveCode(const KilnApi* api, KilnOwner owner)
        : api_(api),
          owner_(owner),
          hooks_(kiln::hooks_v2(api)),
          own_(get_service<KilnHooksInternalApi>(api, KILN_HOOKS_INTERNAL_SERVICE, 2,
                                                 offsetof(KilnHooksInternalApi, unpatch_code) + sizeof(void*))) {
        if (own_ && (!own_->patch_code || !own_->unpatch_code)) own_ = nullptr;
    }
    bool symbol(const char* name, uintptr_t* out) override {
        return api_ && api_->symbol && api_->symbol(ks(name), out) == KILN_OK && *out;
    }
    bool constant(const char* name, int64_t* out) override {
        return api_ && api_->constant && api_->constant(ks(name), out) == KILN_OK;
    }
    bool read_bytes(uintptr_t at, void* out, size_t n) override {
        if (hooks_ && hooks_->read) return hooks_->read(at, out, n) == KILN_OK;
        return kc::rd(at, out, n);
    }
    bool apply_patch(uintptr_t at, const void* bytes, size_t n, KilnHandle* out) override {
        if (own_) return own_->patch_code(owner_, at, bytes, n, out) == KILN_OK;
        return hooks_ && hooks_->patch && hooks_->patch(owner_, at, bytes, n, out) == KILN_OK;
    }
    bool revert_patch(KilnHandle h) override {
        if (own_) return own_->unpatch_code(h) == KILN_OK;
        return hooks_ && hooks_->unpatch && hooks_->unpatch(h) == KILN_OK;
    }
    bool fallback_restore(uintptr_t at, const void* bytes, size_t n) override {
        return hooks_ && hooks_->write && hooks_->write(at, bytes, n) == KILN_OK;
    }

private:
    const KilnApi* api_;
    KilnOwner owner_;
    const KilnHooksApi* hooks_;
    const KilnHooksInternalApi* own_;
};

// Service boot runs once. All configuration is immutable before the bridge is published.
std::atomic_flag g_boot_started{};
std::atomic_flag g_subscribed{};
thread_local bool subscribing = false;
const KilnApi* g_rt_api = nullptr;
KilnOwner g_rt_owner = 0;
bool g_is_client = false;

bool g_map_qualified = false;
bool g_ws_qualified = false;
bool g_ui_qualified = false;
bool g_ui_recipe_maps_qualified = false;
bool g_recipe_maps_refused = false;  // never retry one piece of a refused startup transaction

uintptr_t g_rehash_rva = 0, g_release_rva = 0;
uintptr_t g_uru_done_rva = 0;
uintptr_t g_hand_rst_rva = 0;
uintptr_t g_hand_lea_rva = 0;

// Readers only see the final process-wide layout after every limit commit succeeds.
std::atomic<bool> g_installed{false};
TransactionState g_tx_state{};
kiln::MidHook2 g_uru_done_hook;

std::atomic<bool> g_constructed{false};
std::atomic<uint8_t*> g_hand_list_buf{nullptr};
// Snapshot of layout for lock-free mid-hook callback on UI thread (written once BEFORE hook is armed).
ListLayout g_hook_layout{};

// SEH-guarded copy of the 0x818-byte inline hand-list mirror into G38UiPlayData +0x22f0 (r.rdi + 0x110).
#if defined(_MSC_VER) || (defined(__clang__) && defined(_WIN32))
__declspec(noinline)
#endif
bool write_bytes_seh(uintptr_t dst, const void* src, size_t n) {
    __try {
        std::memcpy(reinterpret_cast<void*>(dst), src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void on_uru_done(KilnRegisters& r) {
    uint8_t* hand = g_hand_list_buf.load(std::memory_order_acquire);
    if (!hand || !r.rdi) return;
    // kiln-game-value: kept: UnlockedRecipeUpdate rdi == G38UiPlayData + 0x21e0, inline hand list at +0x110 (ui+0x22f0)
    const uintptr_t inline_at = r.rdi + 0x110u;
    uint8_t mirror[kStockUiStride]{};
    if (!kc::rd(inline_at, mirror, sizeof mirror)) return;
    // The game zeros the three counters on recompute, but only ORs the flag. Its
    // previous value belongs to this UI instance, never to the prior world's scratch list.
    const auto prior = mirror[kStockUiFlag];
    if (!sync_hand_list_to_inline(hand, g_hook_layout, mirror)) return;
    mirror[kStockUiFlag] |= prior;
    hand[g_hook_layout.ui_flag] = 0;
    (void)write_bytes_seh(inline_at, mirror, sizeof mirror);
}

// SEH-guarded call to engine WorkshopMapRehash(map_addr, target_buckets).
#if defined(_MSC_VER) || (defined(__clang__) && defined(_WIN32))
__declspec(noinline)
#endif
bool call_rehash_seh(uintptr_t fn_addr, uintptr_t map_addr, uint64_t new_buckets) {
    using RehashFn = bool(__fastcall*)(uintptr_t, uint64_t);
    __try {
        return reinterpret_cast<RehashFn>(fn_addr)(map_addr, new_buckets);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

#if defined(_MSC_VER) || (defined(__clang__) && defined(_WIN32))
__declspec(noinline)
#endif
bool release_map_seh(MapHeader* map) {
    using Release = void(__fastcall*)(MapHeader*);
    __try {
        reinterpret_cast<Release>(g_release_rva)(map);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

class LiveMapIo final : public WorkshopMapIo {
    MapHeader private_map{};

public:
    ~LiveMapIo() {
        if ((private_map.bits || private_map.keys || private_map.values) && !release_map_seh(&private_map))
            LOGE("recipe room: engine failed to release retired workshop map");
    }
    bool read(uintptr_t addr, void* out, size_t n) override { return kc::rd(addr, out, n); }

    uintptr_t stage_rehash(const MapHeader& src, uint64_t new_buckets) override {
        // With count zero the engine allocates empty storage. With nonzero count it migrates
        // and frees the input, so give it a complete engine-owned copy, never a borrowed header.
        const auto at = reinterpret_cast<uintptr_t>(&private_map);
        private_map.allocator = src.allocator;
        if (!call_rehash_seh(g_rehash_rva, at, src.capacity) ||
            private_map.capacity != src.capacity || private_map.key_bytes != src.key_bytes ||
            private_map.value_bytes != src.value_bytes || !private_map.bits || !private_map.keys || !private_map.values ||
            !read(src.bits, reinterpret_cast<void*>(private_map.bits), ((src.capacity + 63) / 64) * 8) ||
            !read(src.keys, reinterpret_cast<void*>(private_map.keys), src.key_bytes) ||
            !read(src.values, reinterpret_cast<void*>(private_map.values), src.value_bytes)) return 0;
        private_map.count = src.count;
        return call_rehash_seh(g_rehash_rva, at, new_buckets) ? at : 0;
    }

    bool publish(uintptr_t addr, const MapHeader& original, const std::map<uintptr_t, uintptr_t>& moved) override {
        return store_publish_recipe_map(original.values, original.value_bytes, original.value_bytes / original.capacity,
                                        moved, [&] { return swap_header(addr, original); });
    }

private:
    bool swap_header(uintptr_t addr, const MapHeader& original) {
        MapHeader live{};
        if (!read(addr, &live, sizeof live) || std::memcmp(&live, &original, sizeof live)) return false;
        if (!write_bytes_seh(addr, &private_map, sizeof private_map)) {
            if (!write_bytes_seh(addr, &original, sizeof original)) {
                // Never free potentially live buckets after an unrecoverable header write fault.
                private_map = {};
            }
            return false;
        }
        private_map = original;
        return true;
    }
};

// ---- Pre-construction census: served archive + staged definitions + data packs ----

bool read_blob_str_from_buf(const uint8_t* base, size_t len, size_t field_off, std::string* out) {
    if (!base || !out || field_off + 8 > len) return false;
    int32_t rel = 0;
    uint32_t slen = 0;
    std::memcpy(&rel, base + field_off, 4);
    std::memcpy(&slen, base + field_off + 4, 4);
    if (!rel || !slen || slen > 512) {
        out->clear();
        return true;
    }
    const int64_t pos = static_cast<int64_t>(field_off) + static_cast<int64_t>(rel);
    if (pos < 0 || static_cast<uint64_t>(pos) + slen > len) return false;
    out->assign(reinterpret_cast<const char*>(base + pos), slen);
    return true;
}

bool read_archive_census(std::vector<RecipeEntry>* recipes, std::vector<WorkshopInfo>* workshops,
                         std::unordered_map<std::string, uint32_t>* name_to_ws,
                         std::unordered_map<uint32_t, uint32_t>* id_to_ws) {
    if (!E.reflection) return false;
    const KilnAssetsApi* A = assets_api();
    if (!A || A->header.size < offsetof(KilnAssetsApi, resource_data) + sizeof(void*) || !A->resource_list ||
        !A->resource_data) {
        return false;
    }

    // Reflected layouts (never hardcoded RVAs or struct offsets).
    const int64_t rr_recipes = field_offset("keen::RecipeRegistryResource", "recipes");
    const uint32_t ri_size = type_size("keen::RecipeInfo");
    const int64_t ri_id = field_offset("keen::RecipeInfo", "recipeId");
    const int64_t ri_wid = field_offset("keen::RecipeInfo", "workshopId");
    const int64_t ri_dbg = field_offset("keen::RecipeInfo", "debugName");
    if (rr_recipes < 0 || ri_size == 0 || ri_id < 0 || ri_wid < 0 || ri_id + 4 > ri_size || ri_wid + 4 > ri_size) {
        return false;
    }

    const uint32_t rr_type = fnv1a(std::string("keen::RecipeRegistryResource"));
    size_t rr_count = 0;
    const KilnResult rc_cnt = A->resource_list(rr_type, nullptr, 0, &rr_count);
    if ((rc_cnt != KILN_OK && rc_cnt != KILN_ERR_BUFFER_TOO_SMALL) || rr_count != 1) {
        return false;
    }
    // RecipeFinishLoading receives one resource. Never sum unrelated registries.
    KilnAssetKey key{};
    size_t got = 0;
    if (A->resource_list(rr_type, &key, 1, &got) != KILN_OK || got != 1) return false;
    const void* ptr = nullptr;
    size_t len = 0;
    if (A->resource_data(&key, &ptr, &len) != KILN_OK || !ptr || len < static_cast<size_t>(rr_recipes) + 8)
        return false;
    const auto* buf = static_cast<const uint8_t*>(ptr);
    int32_t rel = 0;
    uint32_t count = 0;
    std::memcpy(&rel, buf + rr_recipes, 4);
    std::memcpy(&count, buf + rr_recipes + 4, 4);
    if (!rel || !count || count > 500000u) return false;
    const int64_t arr_off = rr_recipes + static_cast<int64_t>(rel);
    if (arr_off < 0 || static_cast<uint64_t>(arr_off) + static_cast<uint64_t>(count) * ri_size > len) return false;
    recipes->reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        const size_t elem = static_cast<size_t>(arr_off) + static_cast<size_t>(i) * ri_size;
        RecipeEntry re{};
        std::memcpy(&re.recipe_id, buf + elem + ri_id, 4);
        std::memcpy(&re.workshop_id, buf + elem + ri_wid, 4);
        re.from_game = true;
        recipes->push_back(re);
        (*id_to_ws)[re.recipe_id] = re.workshop_id;  // the last pointer wins in recipes_map
        if (ri_dbg >= 0 && ri_dbg + 8 <= ri_size) {
            std::string nm;
            if (read_blob_str_from_buf(buf, len, elem + static_cast<size_t>(ri_dbg), &nm) && !nm.empty())
                name_to_ws->try_emplace(lower(nm), re.workshop_id);
        }
    }
    if (!g_is_client) return true;

    // Also read keen::WorkshopRegistryResource (for client ignoreInJournalUi Map 1 vs Map 2 routing).
    const int64_t wr_ws = field_offset("keen::WorkshopRegistryResource", "workshops");
    const int64_t wr_npcs = field_offset("keen::WorkshopRegistryResource", "npcs");
    const uint32_t ws_size = type_size("keen::WorkshopResource");
    const int64_t ws_id = field_offset("keen::WorkshopResource", "workshopId");
    const int64_t ws_ign = field_offset("keen::WorkshopResource", "ignoreInJournalUi");
    if (wr_ws >= 0 && ws_size > 0 && ws_id >= 0 && ws_ign >= 0 && ws_id + 4 <= ws_size && ws_ign + 1 <= ws_size) {
        const uint32_t wr_type = fnv1a(std::string("keen::WorkshopRegistryResource"));
        size_t wr_count = 0;
        const KilnResult wrc = A->resource_list(wr_type, nullptr, 0, &wr_count);
        if ((wrc == KILN_OK || wrc == KILN_ERR_BUFFER_TOO_SMALL) && wr_count > 0 && wr_count <= 256) {
            std::vector<KilnAssetKey> wr_keys(wr_count);
            size_t wgot = 0;
            if (A->resource_list(wr_type, wr_keys.data(), wr_keys.size(), &wgot) == KILN_OK) {
                wr_keys.resize(wgot);
                auto read_ws_array = [&](const uint8_t* buf, size_t len, int64_t arr_field) {
                    if (arr_field < 0 || static_cast<size_t>(arr_field) + 8 > len) return;
                    int32_t rel = 0;
                    uint32_t count = 0;
                    std::memcpy(&rel, buf + arr_field, 4);
                    std::memcpy(&count, buf + arr_field + 4, 4);
                    if (!rel || !count || count > 100000u) return;
                    const int64_t off = arr_field + static_cast<int64_t>(rel);
                    if (off < 0 || static_cast<uint64_t>(off) + static_cast<uint64_t>(count) * ws_size > len) return;
                    for (uint32_t i = 0; i < count; ++i) {
                        const size_t elem = static_cast<size_t>(off) + static_cast<size_t>(i) * ws_size;
                        WorkshopInfo wi{};
                        std::memcpy(&wi.workshop_id, buf + elem + ws_id, 4);
                        wi.ignore_in_journal_ui = buf[elem + ws_ign] != 0;
                        wi.from_game = true;
                        workshops->push_back(wi);
                    }
                };
                for (const KilnAssetKey& key : wr_keys) {
                    const void* ptr = nullptr;
                    size_t len = 0;
                    if (A->resource_data(&key, &ptr, &len) == KILN_OK && ptr) {
                        const auto* buf = static_cast<const uint8_t*>(ptr);
                        read_ws_array(buf, len, wr_ws);
                        if (wr_npcs >= 0) read_ws_array(buf, len, wr_npcs);
                    }
                }
            }
        }
    }
    return true;
}

// Keep preparation, commitment and reporting on the same keys and the same bounded plan.
struct LimitRow {
    std::string key;
    uint64_t stock, capacity, game, mods;
    const std::map<std::string, uint64_t>& contributions;
    uint64_t ticket = 0;
    bool committed = false;

    std::vector<KilnLimitContribution> sources(uint32_t flags) const {
        std::vector<KilnLimitContribution> result;
        result.reserve(contributions.size());
        for (const auto& [name, qty] : contributions) result.push_back({ks(name), qty, flags, 0});
        return result;
    }
};

// Only the client world's exclusive Pre can change existing headers. These are data writes,
// never persistent code patches. PatchGroup checks both maps before writing either allocator.
struct UiMapData final : kiln::limits_util::PatchTarget {
    bool read_bytes(uintptr_t at, void* out, size_t n) override { return kc::rd(at, out, n); }
    bool apply_patch(uintptr_t at, const void* bytes, size_t n, KilnHandle*) override {
        return write_bytes_seh(at, bytes, n);
    }
    bool revert_patch(KilnHandle) override { return false; }
    bool fallback_restore(uintptr_t at, const void* bytes, size_t n) override {
        return write_bytes_seh(at, bytes, n);
    }
};

PatchOutcome enable_live_pair(Code& code, UiMapData& data, uintptr_t ui, TransactionState& tx) {
    using kiln::limits_util::PatchSite;
    int64_t state = 0, seen = 0;
    const auto probe = probe_live_code(code, true);
    if (!probe.ui_recipe_maps_resolved || probe.ui_recipe_maps_foreign ||
        !code.constant("content/ui.recipe_state_map", &state) || !code.constant("content/ui.recipe_seen_map", &seen) ||
        seen <= 0 || seen > 65536 || state != seen + static_cast<int64_t>(sizeof(MapHeader)))
        return {PatchStatus::Differs, 0, 0, "client recipe map layout"};

    // The constructors always save their allocator in the three buffer descriptors, even
    // with growth off. Reproduce their grow branch, without touching any occupied bucket.
    const uintptr_t a = ui + state, b = ui + seen;
    MapHeader first{}, second{};
    const auto stock = [](const MapHeader& m, uint64_t width) {
        return !m.allocator && m.threshold == kStockUiRecipeMapMax && m.count <= m.threshold &&
               m.capacity == kStockUiRecipeMapBuckets && m.bits && m.keys && m.values &&
               m.key_bytes == m.capacity * sizeof(uint32_t) && m.value_bytes == m.capacity * width &&
               m.value_allocator && m.bit_allocator == m.value_allocator && m.key_allocator == m.value_allocator;
    };
    if (!data.read_bytes(a, &first, sizeof first) || !data.read_bytes(b, &second, sizeof second) ||
        !stock(first, 1) || !stock(second, 2) || first.value_allocator != second.value_allocator)
        return {PatchStatus::Foreign, 0, 0, "live client recipe map headers"};

    constexpr auto limit = offsetof(MapHeader, threshold);
    constexpr uint32_t half = kStockUiRecipeMapBuckets / 2;
    tx.sites = {PatchSite::u64("state allocator", a, 0, first.value_allocator),
                PatchSite::u64("seen allocator", b, 0, second.value_allocator),
                PatchSite::u32("state threshold", a + limit, kStockUiRecipeMapMax, half),
                PatchSite::u32("seen threshold", b + limit, kStockUiRecipeMapMax, half)};
    tx.handles.resize(tx.sites.size());
    const auto result = kiln::limits_util::PatchGroup::apply(data, tx.sites.data(), tx.sites.size(), tx.handles.data(), false);
    using Status = kiln::limits_util::PatchStatus;
    const auto status = result.status == Status::Installed ? PatchStatus::Installed :
                        result.status == Status::RollbackFailed ? PatchStatus::RollbackFailed : PatchStatus::WriteFailed;
    return {status, tx.sites.size(), result.site_index, result.site_name};
}

bool install_plan(const PlanInput& input, const PlanResult& plan, LiveCode& code, uintptr_t live_ui = 0) {
    const auto* api = g_rt_api;
    const auto owner = g_rt_owner;
    const bool is_client = input.is_client;
    const auto& census = input.census;
    const auto phase = ks(live_ui ? "client_pre" : "resources_ready");
    const auto* lim = limits_api(api);
    std::vector<LimitRow> rows;
    if (!live_ui) rows.push_back({kKeyWorkshops, kStockMapRequest, plan.map_admissible, census.game_workshops,
                    census.mod_workshops, census.workshop_contributors});
    const ListCount empty{};
    auto add_peak = [&](const std::string& key, const auto& lists, const auto& peak) {
        const auto it = lists.find(peak);
        const ListCount& n = it == lists.end() ? empty : it->second;
        rows.push_back({key, kStockListMax, plan.admitted_list_max, n.game, n.mod, n.contributors});
    };
    if (!census.workshops.empty())
        add_peak(workshop_limit_key(census.max_workshop_id), census.workshops, census.max_workshop_id);
    if (is_client && (!census.ui_lists.empty() || plan.patch_lists))
        add_peak(ui_limit_key(census.max_ui_key.family, census.max_ui_key.workshop_id), census.ui_lists, census.max_ui_key);
    if (is_client) {
        rows.push_back({kKeyUiRecipeState, kStockUiRecipeMapMax, plan.ui_recipe_map_admissible,
                        census.game_recipe_ids, census.mod_recipe_ids, census.recipe_contributors});
        rows.push_back({kKeyUiRecipeSeen, kStockUiRecipeMapMax, plan.ui_recipe_map_admissible,
                        census.game_recipe_ids, census.mod_recipe_ids, census.recipe_contributors});
    }

    auto observe_stock = [&](uint32_t refusal, const std::string& reason, bool known) {
        if (!lim || !lim->observe) return;
        for (const auto& row : rows) {
            if (!refusal && row.committed) continue;
            const auto list = row.sources(KILN_LIMIT_CONTRIB_MOD);
            KilnLimitObserve obs{};
            obs.size = sizeof obs;
            if (!known) obs.flags |= KILN_LIMIT_OBSERVE_EXTERNAL_UNKNOWN;
            if (refusal) obs.flags |= KILN_LIMIT_OBSERVE_REFUSAL;
            obs.owner = owner;
            obs.key = ks(row.key);
            obs.scope = process_scope();
            obs.readiness = known ? KILN_CAPACITY_VALID : KILN_CAPACITY_UNKNOWN_EXTERNAL;
            obs.refusal_code = refusal;
            obs.stock_capacity = obs.effective_capacity = row.stock;
            obs.game_used = row.game;
            obs.kiln_used = row.mods;
            obs.contributions = list.data();
            obs.contribution_count = list.size();
            obs.phase = phase;
            obs.reason = ks(reason);
            lim->observe(&obs, nullptr);
        }
    };
    if (plan.status != PlanStatus::Expand) {
        uint32_t refusal = KILN_LIMIT_REFUSAL_NONE;
        if (plan.status == PlanStatus::ExceedsMax) refusal = KILN_LIMIT_REFUSAL_EXCEEDS_MAX;
        if (plan.status == PlanStatus::Overflow) refusal = KILN_LIMIT_REFUSAL_OVERFLOW;
        if (plan.status == PlanStatus::Unqualified || plan.status == PlanStatus::Foreign)
            refusal = KILN_LIMIT_REFUSAL_UNQUALIFIED;
        if (plan.status != PlanStatus::Stock) LOGW("recipe room: %s", plan.reason.c_str());
        observe_stock(refusal, plan.reason, input.archive_known && plan.status != PlanStatus::Foreign);
        return false;
    }

    if (!lim || !lim->prepare || !lim->commit || !lim->cancel || !lim->observe) {
        LOGW("recipe room: kiln.internal.limits service unavailable; recipe limits stay at stock");
        return false;
    }
    auto cancel_all = [&](uint32_t refusal, const std::string& why) {
        for (auto it = rows.rbegin(); it != rows.rend(); ++it)
            if (it->ticket && !it->committed) lim->cancel(owner, it->ticket, refusal, ks(why));
    };
    for (auto& row : rows) {
        if (row.capacity == row.stock) continue;
        const auto list = row.sources(KILN_LIMIT_CONTRIB_CANDIDATE);
        KilnLimitPrepareRequest req{};
        req.size = sizeof req;
        req.owner = owner;
        req.key = ks(row.key);
        req.scope = process_scope();
        req.stock_capacity = req.current_capacity = req.floor_capacity = row.stock;
        req.max_capacity = row.capacity;  // never re-add headroom removed by the memory budget
        req.game_used = row.game;
        req.requested_add = row.mods;
        req.contributions = list.data();
        req.contribution_count = list.size();
        req.phase = phase;
        KilnLimitPrepareReply reply{};
        reply.size = sizeof reply;
        const auto rc = lim->prepare(&req, &reply);
        row.ticket = reply.ticket;
        if (rc != KILN_OK || !reply.admitted || !reply.ticket || reply.proposed_capacity > row.capacity ||
            reply.proposed_capacity < row.game + row.mods) {
            const std::string why = reply.reason[0] ? reply.reason : "could not reserve " + row.key;
            cancel_all(KILN_LIMIT_REFUSAL_BACKING_FAILED, why);
            observe_stock(KILN_LIMIT_REFUSAL_BACKING_FAILED, why, true);
            LOGW("recipe room: %s; keeping stock recipe limits", why.c_str());
            return false;
        }
    }

    // 4. Allocate enlarged hand-list buffer within +-2 GB of UnlockedRecipeUpdate & install post-recompute hook
    //    (client + patch_lists ONLY; zero hooks and zero memory when not expanding lists!).
    uint8_t* hand_buf = nullptr;
    bool hook_armed = false;
    if (is_client && plan.patch_lists) {
        if (!g_uru_done_rva || !g_hand_rst_rva || !g_hand_lea_rva) {
            cancel_all(KILN_LIMIT_REFUSAL_UNQUALIFIED, "client hand-list anchor symbols missing");
            LOGW("recipe room: client hand-list symbols unavailable; keeping stock");
            return false;
        }
        const uintptr_t lo = std::min(g_hand_rst_rva, g_hand_lea_rva);
        const uintptr_t hi = std::max(g_hand_rst_rva, g_hand_lea_rva) + 32u;
        void* raw = near_alloc_between(g_hand_rst_rva, lo, hi, plan.layout.ui_stride);
        if (!raw || (reinterpret_cast<uintptr_t>(raw) & 7u) != 0) {
            cancel_all(KILN_LIMIT_REFUSAL_BACKING_FAILED, "near memory allocation for enlarged hand recipe list failed");
            LOGW("recipe room: could not allocate %u B near UnlockedRecipeUpdate for hand list; keeping stock",
                 plan.layout.ui_stride);
            return false;
        }
        std::memset(raw, 0, plan.layout.ui_stride);
        hand_buf = static_cast<uint8_t*>(raw);
        g_hook_layout = plan.layout;
        g_hand_list_buf.store(hand_buf, std::memory_order_release);

        if (!g_uru_done_hook.install<KilnRegisters>(api, owner, g_uru_done_rva, &on_uru_done,
                                                    "content/UnlockedRecipeUpdateDone")) {
            g_hand_list_buf.store(nullptr, std::memory_order_release);
            const std::string why = std::string("could not hook UnlockedRecipeUpdateDone: ") + g_uru_done_hook.error();
            cancel_all(KILN_LIMIT_REFUSAL_BACKING_FAILED, why);
            LOGW("recipe room: %s; keeping stock", why.c_str());
            return false;
        }
        hook_armed = true;
    }

    // 5. Apply ALL workshop-list, map-init, and client UI code patches as ONE atomic PatchGroup!
    TransactionState tx{};
    UiMapData data;
    const PatchOutcome po = live_ui ? enable_live_pair(code, data, live_ui, tx)
                                    : apply_transaction(code, plan, is_client, reinterpret_cast<uintptr_t>(hand_buf),
                                                        g_constructed.load(std::memory_order_acquire), &tx);
    if (po.status != PatchStatus::Installed) {
        if (hook_armed && po.status != PatchStatus::RollbackFailed) {
            g_uru_done_hook.revoke();
            g_hand_list_buf.store(nullptr, std::memory_order_release);
        }
        const std::string why = std::string("recipe transaction failed at ") + (po.what ? po.what : "site");
        cancel_all(KILN_LIMIT_REFUSAL_BACKING_FAILED, why);
        observe_stock(KILN_LIMIT_REFUSAL_BACKING_FAILED, why, po.status == PatchStatus::WriteFailed);
        if (po.status == PatchStatus::RollbackFailed) {
            LOGE("recipe room: %s and rollback failed (site %zu of %zu)", why.c_str(), po.failed_index, po.site_count);
        } else {
            LOGW("recipe room: %s; stock recipe limits kept intact", why.c_str());
        }
        return false;
    }

    for (auto& row : rows) {
        if (!row.ticket) continue;
        KilnLimitCommit cm{};
        cm.size = sizeof cm;
        cm.flags = KILN_LIMIT_COMMIT_EXPANDED;
        cm.owner = owner;
        cm.ticket = row.ticket;
        cm.actual_capacity = row.capacity;
        cm.actual_game_used = row.game;
        cm.actual_kiln_used = row.mods;
        cm.actual_reserved = KILN_LIMIT_KEEP_PREPARED;
        cm.phase = phase;
        if (lim->commit(&cm, nullptr) != KILN_OK) {
            const bool restored = live_ui
                ? kiln::limits_util::PatchGroup::restore(data, tx.sites.data(), tx.sites.size(), tx.handles.data())
                : restore_transaction(code, tx);
            if (hook_armed && restored) {
                g_uru_done_hook.revoke();
                g_hand_list_buf.store(nullptr, std::memory_order_release);
            }
            const std::string why = "could not commit " + row.key;
            cancel_all(KILN_LIMIT_REFUSAL_BACKING_FAILED, why);
            observe_stock(KILN_LIMIT_REFUSAL_BACKING_FAILED, why, restored);
            LOGE("recipe room: %s, layout restoration %s", why.c_str(), restored ? "succeeded" : "failed");
            return false;
        }
        row.committed = true;
    }
    if (live_ui) {
        // The game owns both headers and their lifetime. Never keep addresses or undo handles across worlds.
        LOGI("recipe room: enabled growth on both live client recipe maps at %llu distinct IDs",
             static_cast<unsigned long long>(census.unique_recipe_ids));
        return true;
    }
    g_recipe_maps_refused = false;
    g_tx_state = std::move(tx);
    g_installed.store(true, std::memory_order_release);
    observe_stock(KILN_LIMIT_REFUSAL_NONE, plan.reason, true);

    LOGI("recipe room: expanded recipe tables in one transaction (%zu code site(s)): list N=%u (stock %u, ws stride %u B%s), "
         "workshop map %llu buckets (stock %llu)%s, est +%llu B",
         po.site_count, plan.layout.max_entries, kStockListMax, plan.layout.ws_stride,
         is_client ? (", ui stride " + std::to_string(plan.layout.ui_stride) + " B").c_str() : "",
         static_cast<unsigned long long>(plan.map_buckets), static_cast<unsigned long long>(kStockMapBuckets),
         plan.enable_ui_recipe_maps_growth ? ", UI recipe state/seen maps growable" : "",
         static_cast<unsigned long long>(plan.estimated_extra_bytes));
    return true;
}

void plan_and_apply_before_load() {
    const KilnApi* api = g_rt_api;
    const KilnOwner owner = g_rt_owner;
    const bool is_client = g_is_client;
    if (g_constructed.load() || g_installed.load()) return;

    PlanInput input{};
    input.is_client = is_client;
    input.ws_qualified = g_ws_qualified;
    input.ui_qualified = g_ui_qualified;
    input.map_qualified = g_map_qualified;
    input.ui_recipe_maps_qualified = g_ui_recipe_maps_qualified;
    try {
        std::vector<RecipeEntry> recipes;
        std::vector<WorkshopInfo> workshops;
        std::unordered_map<std::string, uint32_t> names;
        std::unordered_map<uint32_t, uint32_t> ids;
        input.archive_known = read_archive_census(&recipes, &workshops, &names, &ids);
        if (input.archive_known) {
            nc_recipe_census(recipe_room_packs(), names, ids, recipes, workshops);
            input.census = compute_census(recipes, workshops, is_client);
        }
    } catch (...) {
        input.archive_known = false;
    }
    PlanResult plan = compute_plan(input);
    g_recipe_maps_refused = is_client && input.census.unique_recipe_ids > kStockUiRecipeMapMax;
    LiveCode code(api, owner);
    if (plan.status == PlanStatus::Expand) {
        // A change to any adjacent dimension invalidates the whole layout; also require every needed dimension
        // to resolve cleanly at its stock bytes before writing anything.
        const auto fp = probe_live_code(code, is_client);
        const bool need_core = plan.patch_lists || plan.patch_map_init || plan.enable_ui_map_growth;
        const bool any_foreign = fp.ws_foreign || fp.map_foreign ||
                                 (is_client && (fp.ui_foreign || fp.ui_recipe_maps_foreign));
        bool ok = !any_foreign;
        if (ok && need_core) {
            uint8_t start[16]{};
            const auto loader = rl::loader(api);
            ok = fp.ws_resolved && fp.map_resolved && (!is_client || fp.ui_resolved) &&
                 loader && code.read_bytes(loader, start, sizeof start) && rl::own_start(start, sizeof start);
        }
        if (ok && plan.enable_ui_recipe_maps_growth) {
            ok = fp.ui_recipe_maps_resolved;
        }
        if (!ok) {
            plan = {};
            plan.status = PlanStatus::Foreign;
            plan.reason = "could not verify the complete original recipe layout";
        }
    }

    (void)install_plan(input, plan, code);
}

RecipeMapStatus rt_enable_recipe_maps(uintptr_t world, uint32_t demand, uint32_t mods, bool pre) {
    if (!g_is_client || !world || g_recipe_maps_refused || demand <= kStockUiRecipeMapMax)
        return RecipeMapStatus::Stock;
    if (!g_ui_recipe_maps_qualified || !g_rt_api->singleton || mods > demand) {
        LOGW("recipe room: cannot verify live client recipe tables at %u distinct IDs, keeping stock", demand);
        return RecipeMapStatus::Stock;
    }
    if (g_installed.load(std::memory_order_acquire) && g_tx_state.enable_ui_recipe_maps_growth)
        return RecipeMapStatus::Ready;
    if (!pre) return RecipeMapStatus::Pending;
    const auto ui = g_rt_api->singleton(world, ks("G38UiPlayData"));
    if (!ui) return RecipeMapStatus::Pending;
    PlanInput input{};
    input.is_client = true;
    input.census.unique_recipe_ids = demand;
    input.census.game_recipe_ids = demand - mods;
    input.census.mod_recipe_ids = mods;
    const auto plan = compute_plan(input);
    LiveCode code(g_rt_api, g_rt_owner);
    return install_plan(input, plan, code, ui) ? RecipeMapStatus::Ready : RecipeMapStatus::Stock;
}

// Report the final registry size once per changed batch, not just the crossing recipe.
void rt_note_recipe_count(uint32_t count, uint32_t mods, bool ready) {
    if (!count || count < mods || !g_is_client || !g_ui_recipe_maps_qualified || g_recipe_maps_refused) return;
    const auto* lim = limits_api(g_rt_api);
    if (!lim || !lim->observe) return;
    const bool grow = ready || (g_installed.load(std::memory_order_acquire) && g_tx_state.enable_ui_recipe_maps_growth);
    if (!grow && count > kStockUiRecipeMapMax) return;
    PlanInput input{};
    input.is_client = true;
    input.census.unique_recipe_ids = count;
    const auto plan = compute_plan(input);
    if (plan.status != PlanStatus::Stock && plan.status != PlanStatus::Expand) return;
    KilnLimitObserve obs{};
    obs.size = sizeof obs;
    obs.owner = g_rt_owner;
    obs.scope = process_scope();
    obs.readiness = KILN_CAPACITY_VALID;
    obs.stock_capacity = kStockUiRecipeMapMax;
    obs.effective_capacity = grow ? std::max<uint64_t>(kStockUiRecipeMapBuckets / 2, plan.ui_recipe_map_admissible)
                                  : kStockUiRecipeMapMax;
    obs.game_used = count - mods;
    obs.kiln_used = mods;
    obs.phase = ks("client_pre");
    for (const char* key : {kKeyUiRecipeState, kKeyUiRecipeSeen}) {
        obs.key = ks(key);
        lim->observe(&obs, nullptr);
    }
}

void KILN_CALL on_resources_ready(void*) {
    // Assets calls back inline when its ready phase has already passed. At that point
    // even a world with no mod recipes may already have constructed the original maps.
    if (subscribing) {
        LOGW("recipe room: resources were already ready, keeping existing recipe tables");
        return;
    }
    plan_and_apply_before_load();
}

// ---- Runtime bridge callbacks exposed to newcontent.cpp via kc::g_recipe_room_ops ----

bool rt_kiln_sizes(int64_t* stride, int64_t* count, int64_t* max) {
    if (!g_installed.load(std::memory_order_acquire) || !g_tx_state.patch_lists) return false;
    if (stride) *stride = g_tx_state.layout.ws_stride;
    if (count) *count = g_tx_state.layout.ws_count;
    if (max) *max = g_tx_state.layout.max_entries;
    return true;
}

uint32_t rt_admitted_ui_max() {
    if (!g_is_client) return 0;
    return g_installed.load(std::memory_order_acquire) ? g_tx_state.layout.max_entries : kStockUiMax;
}

bool rt_can_grow_workshop_map() {
    return g_map_qualified && g_ws_qualified && g_rehash_rva && g_release_rva &&
           (!g_is_client || (g_installed.load(std::memory_order_acquire) && g_tx_state.enable_ui_map_growth));
}

bool rt_grow_workshop_map(uintptr_t map_addr, int64_t stride, int64_t count, int64_t max, uint64_t batch_add,
                          std::string* why) {
    const auto* api = g_rt_api;
    const auto owner = g_rt_owner;
    if (store_locked_here()) {
        if (why) *why = "workshop map growth requires an exclusive world Pre outside the content store";
        return false;
    }
    if (!rt_can_grow_workshop_map()) {
        if (why) *why = "workshop map live growth is not qualified on this build";
        return false;
    }
    const rl::Sizes sizes{stride, count, max, false};
    LiveCode code(api, owner);
    if (!verify_rehash_matches_sizes(code, sizes, why)) return false;

    LiveMapIo io;
    const GrowResult gr = grow_workshop_map(io, map_addr, sizes, batch_add, kMaxMapBuckets, kDefaultMemoryBudgetBytes);
    if (gr.status == GrowStatus::AlreadyFits) return true;
    if (gr.status != GrowStatus::Rehashed) {
        if (why) *why = gr.why;
        LOGW("recipe room: live workshop map growth failed: %s", gr.why.c_str());
        return false;
    }

    if (const auto* lim = limits_api(api); lim && lim->observe) {
        KilnLimitObserve obs{};
        obs.size = sizeof obs;
        obs.flags = KILN_LIMIT_OBSERVE_EXPANDED;
        obs.owner = owner;
        obs.key = ks(kKeyWorkshops);
        obs.scope = process_scope();
        obs.readiness = KILN_CAPACITY_VALID;
        obs.stock_capacity = kStockMapRequest;
        obs.effective_capacity = gr.new_capacity / 2;
        obs.game_used = gr.entries_verified;
        obs.phase = ks("live_rehash");
        lim->observe(&obs, nullptr);
    }
    LOGI("recipe room: rehashed workshop map %llu -> %llu buckets (%u existing workshop(s) verified)",
         static_cast<unsigned long long>(gr.old_capacity), static_cast<unsigned long long>(gr.new_capacity),
         gr.entries_verified);
    return true;
}

void rt_note_construction_started() {
    g_constructed.store(true, std::memory_order_release);
}

void rt_note_runtime_overflow(uint32_t wid, uint64_t list_need, uint64_t ws_need) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true, std::memory_order_relaxed)) {
        LOGW("recipe room: runtime recipe registration exceeded live capacity (workshop 0x%08x list need %llu, "
             "workshops need %llu); excess recipes were cleanly refused without partial publication",
             wid, static_cast<unsigned long long>(list_need), static_cast<unsigned long long>(ws_need));
    }
}

const RecipeRoomOps kRuntimeOps = {
    &rt_kiln_sizes,
    &rt_admitted_ui_max,
    &rt_can_grow_workshop_map,
    &rt_grow_workshop_map,
    &rt_enable_recipe_maps,
    &rt_note_recipe_count,
    &rt_note_construction_started,
    &rt_note_runtime_overflow,
};

}  // namespace

void boot(const KilnApi* api, KilnOwner owner) {
    if (!api || g_boot_started.test_and_set()) return;
    g_rt_api = api;
    g_rt_owner = owner;
    g_is_client = api->side() == KILN_SIDE_CLIENT;

    const auto has_feat = [&](const char* name) { return api->feature && api->feature(ks(name)); };
    g_map_qualified = has_feat(kFeatMap) && has_feat(kQualMap);
    g_ws_qualified = has_feat(kFeatWs) && has_feat(kQualWs);
    g_ui_qualified = g_is_client && has_feat(kFeatUi) && has_feat(kQualUi);
    g_ui_recipe_maps_qualified = g_is_client && has_feat(kFeatUiRecipeMaps) && has_feat(kQualUiRecipeMaps);

    LiveCode code(api, owner);
    (void)code.symbol("content/WorkshopMapRehash", &g_rehash_rva);
    (void)code.symbol("content/WorkshopMapRelease", &g_release_rva);
    if (g_is_client) {
        (void)code.symbol("content/UnlockedRecipeUpdateDone", &g_uru_done_rva);
        (void)code.symbol("content/UruHandResetSite", &g_hand_rst_rva);
        (void)code.symbol("content/UruHandLeaSite", &g_hand_lea_rva);
    }

    kc::g_recipe_room_ops = &kRuntimeOps;
}

void on_ready() {
    if (!g_rt_api || g_subscribed.test_and_set()) return;
    const auto* assets = get_service<KilnAssetsApi>(
        g_rt_api, KILN_ASSETS_SERVICE, 1, offsetof(KilnAssetsApi, when_resources_ready) + sizeof(void*));
    subscribing = true;
    const bool ok = assets && assets->when_resources_ready &&
                    assets->when_resources_ready(&on_resources_ready, nullptr) == KILN_OK;
    subscribing = false;
    if (!ok) LOGW("recipe room: assets readiness unavailable, keeping existing recipe limits");
}

}  // namespace kc::recipe_room
