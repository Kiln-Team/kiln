// SPDX-License-Identifier: MIT
// gate: binder definitions (runtime coordinator for workshop recipe lists, client UI unlocked recipe lists, and workshop map; writes via recipe_room.cpp PatchGroup and checked live WorkshopMapRehash)
// gate: raw-function mid-hook on content/UnlockedRecipeUpdateDone (installed only when client UI lists expand past stock) and SEH-guarded call to content/WorkshopMapRehash (only after live operand verification)
#include "recipe_room_runtime.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../../core/src/hooks_protect_internal.h"
#include "../../core/src/limits_internal.h"
#include "content.h"
#include "kiln_hook.hpp"
#include "nlohmann/json.hpp"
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

constexpr char kKeyWorkshops[] = "recipes.workshops";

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

// Runtime state (g_mu protects non-atomic fields; never held across cross-DLL calls).
std::mutex g_mu;
const KilnApi* g_rt_api = nullptr;
KilnOwner g_rt_owner = 0;
bool g_booted = false;
bool g_is_client = false;
bool g_ready_subscribed = false;

bool g_map_qualified = false;
bool g_ws_qualified = false;
bool g_ui_qualified = false;

uintptr_t g_rehash_rva = 0;
uintptr_t g_uru_done_rva = 0;
uintptr_t g_hand_rst_rva = 0;
uintptr_t g_hand_lea_rva = 0;

bool g_installed = false;
TransactionState g_tx_state{};
ListLayout g_installed_layout{};
uint32_t g_installed_map_req = kStockMapRequest;
kiln::MidHook2 g_uru_done_hook;

std::atomic<bool> g_constructed{false};
std::atomic<uint32_t> g_admitted_ui_max{kStockUiMax};
std::atomic<uint8_t*> g_hand_list_buf{nullptr};
// Snapshot of layout for lock-free mid-hook callback on UI thread (written once BEFORE hook is armed).
ListLayout g_hook_layout{};

// SEH-guarded copy of the 0x818-byte inline hand-list mirror into G38UiPlayData +0x22f0 (r.rdi + 0x110).
#if defined(_MSC_VER) || (defined(__clang__) && defined(_WIN32))
__declspec(noinline)
#endif
bool write_inline_hand_seh(uintptr_t dst, const uint8_t* src, size_t n) {
    __try {
        std::memcpy(reinterpret_cast<void*>(dst), src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void on_uru_done(KilnRegisters& r) {
    const uint8_t* hand = g_hand_list_buf.load(std::memory_order_acquire);
    if (!hand || !r.rdi) return;
    // kiln-game-value: kept: UnlockedRecipeUpdate rdi == G38UiPlayData + 0x21e0, inline hand list at +0x110 (ui+0x22f0)
    const uintptr_t inline_at = r.rdi + 0x110u;
    uint8_t mirror[kStockUiStride]{};
    if (!kc::rd(inline_at, mirror, sizeof mirror)) return;
    if (!sync_hand_list_to_inline(hand, g_hook_layout, mirror)) return;
    (void)write_inline_hand_seh(inline_at, mirror, sizeof mirror);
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

class LiveMapIo final : public WorkshopMapIo {
public:
    explicit LiveMapIo(uintptr_t rehash_fn) : rehash_fn_(rehash_fn) {}
    bool read(uintptr_t addr, void* out, size_t n) override { return kc::rd(addr, out, n); }
    bool call_rehash(uintptr_t map_addr, uint64_t new_buckets) override {
        return rehash_fn_ != 0 && call_rehash_seh(rehash_fn_, map_addr, new_buckets);
    }

private:
    uintptr_t rehash_fn_;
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
    if ((rc_cnt != KILN_OK && rc_cnt != KILN_ERR_BUFFER_TOO_SMALL) || rr_count == 0 || rr_count > 1024) {
        return false;
    }
    std::vector<KilnAssetKey> rr_keys(rr_count);
    size_t got = 0;
    if (A->resource_list(rr_type, rr_keys.data(), rr_keys.size(), &got) != KILN_OK || got == 0) {
        return false;
    }
    rr_keys.resize(got);

    uint64_t total_archive_recipes = 0;
    for (const KilnAssetKey& key : rr_keys) {
        const void* ptr = nullptr;
        size_t len = 0;
        if (A->resource_data(&key, &ptr, &len) != KILN_OK || !ptr || len < static_cast<size_t>(rr_recipes) + 8) {
            return false;
        }
        const auto* buf = static_cast<const uint8_t*>(ptr);
        int32_t rel = 0;
        uint32_t count = 0;
        std::memcpy(&rel, buf + rr_recipes, 4);
        std::memcpy(&count, buf + rr_recipes + 4, 4);
        if (count == 0) continue;
        if (rel == 0 || count > 500000u) return false;
        const int64_t arr_off = rr_recipes + static_cast<int64_t>(rel);
        const uint64_t need_bytes = static_cast<uint64_t>(count) * static_cast<uint64_t>(ri_size);
        if (arr_off < 0 || static_cast<uint64_t>(arr_off) + need_bytes > len) return false;

        recipes->reserve(recipes->size() + count);
        for (uint32_t i = 0; i < count; ++i) {
            const size_t elem = static_cast<size_t>(arr_off) + static_cast<size_t>(i) * ri_size;
            RecipeEntry re{};
            std::memcpy(&re.recipe_id, buf + elem + ri_id, 4);
            std::memcpy(&re.workshop_id, buf + elem + ri_wid, 4);
            re.from_game = true;
            recipes->push_back(re);
            id_to_ws->try_emplace(re.recipe_id, re.workshop_id);
            if (ri_dbg >= 0 && ri_dbg + 8 <= ri_size) {
                std::string nm;
                if (read_blob_str_from_buf(buf, len, elem + static_cast<size_t>(ri_dbg), &nm) && !nm.empty()) {
                    name_to_ws->try_emplace(lower(nm), re.workshop_id);
                }
            }
            ++total_archive_recipes;
        }
    }
    if (total_archive_recipes == 0) return false;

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

bool resolve_staged_workshop(const std::string& station, const std::string& base,
                             const std::unordered_map<std::string, uint32_t>& name_to_ws,
                             const std::unordered_map<uint32_t, uint32_t>& id_to_ws, uint32_t* out_wid,
                             bool* out_own_workshop) {
    *out_wid = 0;
    *out_own_workshop = false;
    auto resolve_sel = [&](const std::string& sel, uint32_t* wid) -> bool {
        if (sel.empty()) return false;
        const std::string lo = lower(sel);
        if (lo == "hand" || lo == "player") {
            *wid = 0;
            return true;
        }
        if (lo.rfind("workshop:", 0) == 0) {
            uint8_t g[16]{};
            if (!guid_parse(lo.substr(9), g)) return false;
            *wid = fnv1a(g, 16);
            *out_own_workshop = true;
            return true;
        }
        if (lo.size() > 2 && lo[0] == '0' && lo[1] == 'x') {
            *wid = static_cast<uint32_t>(std::strtoul(lo.c_str() + 2, nullptr, 16));
            return true;
        }
        uint8_t g[16]{};
        if (lo.size() == 36 && guid_parse(lo, g)) {
            const uint32_t rid = fnv1a(g, 16);
            if (const auto it = id_to_ws.find(rid); it != id_to_ws.end()) {
                *wid = it->second;
                return true;
            }
        }
        if (const auto it = name_to_ws.find(lo); it != name_to_ws.end()) {
            *wid = it->second;
            return true;
        }
        return false;
    };
    if (!station.empty() && resolve_sel(station, out_wid)) return true;
    if (!base.empty() && resolve_sel(base, out_wid)) return true;
    return false;
}

void append_staged_mod_recipes(const std::unordered_map<std::string, uint32_t>& name_to_ws,
                               const std::unordered_map<uint32_t, uint32_t>& id_to_ws,
                               std::vector<RecipeEntry>* recipes, std::vector<WorkshopInfo>* workshops) {
    std::unordered_map<std::string, uint32_t> local_name_to_ws = name_to_ws;
    std::unordered_map<uint32_t, uint32_t> local_id_to_ws = id_to_ws;
    std::set<std::string> seen_guids;

    auto add_one = [&](uint32_t rid, const std::string& name, const std::string& guid_s, const std::string& station,
                       const std::string& base, const std::string& mod) {
        if (!guid_s.empty() && !seen_guids.insert(lower(guid_s)).second) return;
        uint32_t wid = 0;
        bool own_ws = false;
        if (!resolve_staged_workshop(station, base, local_name_to_ws, local_id_to_ws, &wid, &own_ws)) return;
        if (own_ws && wid != 0) {
            WorkshopInfo wi{};
            wi.workshop_id = wid;
            wi.ignore_in_journal_ui = true;  // newcontent.cpp::wr_add sets ignoreInJournalUi = 1
            wi.mod = mod;
            wi.from_game = false;
            workshops->push_back(wi);
        }
        RecipeEntry re{};
        re.recipe_id = rid;
        re.workshop_id = wid;
        re.mod = mod;
        re.from_game = false;
        recipes->push_back(re);
        if (!name.empty()) local_name_to_ws[lower(name)] = wid;
        if (!guid_s.empty()) local_name_to_ws[lower(guid_s)] = wid;
        if (rid != 0) local_id_to_ws[rid] = wid;
    };

    // 1. Staged definitions already in newcontent.cpp (boot profile, early native/code defines).
    if (nc_staged_recipe_defs) {
        std::vector<RecipeRoomStagedDef> staged;
        nc_staged_recipe_defs(&staged);
        for (const RecipeRoomStagedDef& d : staged) {
            if (d.orphan) continue;
            add_one(d.recipe_id, d.name, d.guid_s, d.station, d.base, d.mod);
        }
    }

    // 2. Data packs on disk (mods/*/content/*.json "add.recipes"), which apply at world ready AFTER RecipeFinishLoading.
    const std::vector<PackFile> packs = discover_packs(nullptr, false);
    for (const PackFile& pf : packs) {
        std::ifstream f(std::filesystem::path(std::u8string(pf.path.begin(), pf.path.end())), std::ios::binary);
        if (!f) continue;
        std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        const nlohmann::json doc = nlohmann::json::parse(text, nullptr, false, true);
        if (!doc.is_object() || !doc.contains("add") || !doc["add"].is_object()) continue;
        const auto& add = doc["add"];
        if (!add.contains("recipes") || !add["recipes"].is_array()) continue;
        for (const auto& item : add["recipes"]) {
            if (!item.is_object()) continue;
            const std::string nm = item.value("name", std::string());
            const std::string gs = item.value("guid", std::string());
            uint8_t g[16]{};
            uint32_t rid = 0;
            if (gs.size() == 36 && guid_parse(lower(gs), g)) rid = fnv1a(g, 16);
            const std::string station = item.value("station", std::string());
            const std::string base = item.value("base", std::string());
            add_one(rid, nm, gs, station, base, pf.mod);
        }
    }
}

void observe_limits_summary(const KilnLimitsInternalApi* lim, KilnOwner owner, bool is_client,
                            const CensusSummary& census, const PlanResult& plan, bool archive_known, uint32_t refusal,
                            const char* phase) {
    if (!lim || !lim->observe) return;
    const uint32_t readiness = archive_known ? KILN_CAPACITY_VALID : KILN_CAPACITY_UNKNOWN_EXTERNAL;
    const uint32_t base_flags = (archive_known ? KILN_LIMIT_OBSERVE_NONE : KILN_LIMIT_OBSERVE_EXTERNAL_UNKNOWN) |
                                (refusal != KILN_LIMIT_REFUSAL_NONE ? KILN_LIMIT_OBSERVE_REFUSAL : 0u);

    auto make_contribs = [](const std::map<std::string, uint64_t>& src, std::vector<KilnLimitContribution>* out) {
        out->clear();
        out->reserve(src.size());
        for (const auto& [mod, qty] : src) {
            KilnLimitContribution c{};
            c.contributor = ks(mod);
            c.quantity = qty;
            c.flags = KILN_LIMIT_CONTRIB_MOD;
            out->push_back(c);
        }
    };

    // Row 11: recipes.workshops
    {
        std::vector<KilnLimitContribution> cs;
        make_contribs(census.workshop_contributors, &cs);
        KilnLimitObserve obs{};
        obs.size = sizeof obs;
        obs.flags = base_flags | (plan.patch_map_init ? KILN_LIMIT_OBSERVE_EXPANDED : 0u);
        obs.owner = owner;
        obs.key = ks(kKeyWorkshops);
        obs.scope = process_scope();
        obs.readiness = readiness;
        obs.refusal_code = refusal;
        obs.stock_capacity = kStockMapRequest;
        obs.effective_capacity = plan.patch_map_init ? plan.map_admissible : kStockMapRequest;
        obs.game_used = census.game_workshops;
        obs.kiln_used = census.mod_workshops;
        obs.contributions = cs.empty() ? nullptr : cs.data();
        obs.contribution_count = cs.size();
        obs.phase = ks(phase);
        obs.reason = ks(plan.reason);
        lim->observe(&obs, nullptr);
    }

    // Row 9: peak recipes.workshop.<wid>
    if (!census.workshops.empty()) {
        const auto it = census.workshops.find(census.max_workshop_id);
        const ListCount& lc = it != census.workshops.end() ? it->second : census.workshops.begin()->second;
        const std::string key = workshop_limit_key(census.max_workshop_id);
        std::vector<KilnLimitContribution> cs;
        make_contribs(lc.contributors, &cs);
        KilnLimitObserve obs{};
        obs.size = sizeof obs;
        obs.flags = base_flags | (plan.patch_lists ? KILN_LIMIT_OBSERVE_EXPANDED : 0u);
        obs.owner = owner;
        obs.key = ks(key);
        obs.scope = process_scope();
        obs.readiness = readiness;
        obs.refusal_code = refusal;
        obs.stock_capacity = kStockListMax;
        obs.effective_capacity = plan.admitted_list_max;
        obs.game_used = lc.game;
        obs.kiln_used = lc.mod;
        obs.contributions = cs.empty() ? nullptr : cs.data();
        obs.contribution_count = cs.size();
        obs.phase = ks(phase);
        obs.reason = ks(plan.reason);
        lim->observe(&obs, nullptr);
    }

    // Row 10 (client): peak recipes.unlocked.<family>.<wid>
    if (is_client && !census.ui_lists.empty()) {
        const auto it = census.ui_lists.find(census.max_ui_key);
        const ListCount& uc = it != census.ui_lists.end() ? it->second : census.ui_lists.begin()->second;
        const std::string key = ui_limit_key(census.max_ui_key.family, census.max_ui_key.workshop_id);
        std::vector<KilnLimitContribution> cs;
        make_contribs(uc.contributors, &cs);
        KilnLimitObserve obs{};
        obs.size = sizeof obs;
        obs.flags = base_flags | (plan.patch_lists ? KILN_LIMIT_OBSERVE_EXPANDED : 0u);
        obs.owner = owner;
        obs.key = ks(key);
        obs.scope = process_scope();
        obs.readiness = readiness;
        obs.refusal_code = refusal;
        obs.stock_capacity = kStockUiMax;
        obs.effective_capacity = plan.admitted_list_max;
        obs.game_used = uc.game;
        obs.kiln_used = uc.mod;
        obs.contributions = cs.empty() ? nullptr : cs.data();
        obs.contribution_count = cs.size();
        obs.phase = ks(phase);
        obs.reason = ks(plan.reason);
        lim->observe(&obs, nullptr);
    }
}

void plan_and_apply_before_load() {
    if (g_constructed.load(std::memory_order_acquire)) return;

    const KilnApi* api = nullptr;
    KilnOwner owner = 0;
    bool is_client = false;
    bool map_q = false, ws_q = false, ui_q = false;
    uintptr_t uru_done_rva = 0, hand_rst_rva = 0, hand_lea_rva = 0;
    {
        std::lock_guard lock(g_mu);
        if (!g_booted || g_installed) return;
        api = g_rt_api;
        owner = g_rt_owner;
        is_client = g_is_client;
        map_q = g_map_qualified;
        ws_q = g_ws_qualified;
        ui_q = g_ui_qualified;
        uru_done_rva = g_uru_done_rva;
        hand_rst_rva = g_hand_rst_rva;
        hand_lea_rva = g_hand_lea_rva;
    }

    // 1. Census served archive + staged mod definitions + data packs.
    std::vector<RecipeEntry> recipes;
    std::vector<WorkshopInfo> workshops;
    std::unordered_map<std::string, uint32_t> name_to_ws;
    std::unordered_map<uint32_t, uint32_t> id_to_ws;
    const bool archive_known = read_archive_census(&recipes, &workshops, &name_to_ws, &id_to_ws);
    if (archive_known) {
        append_staged_mod_recipes(name_to_ws, id_to_ws, &recipes, &workshops);
    }
    const CensusSummary census = compute_census(recipes, workshops, is_client);

    // 2. Re-probe live code right before planning (detects any foreign loader that patched after boot).
    LiveCode code(api, owner);
    const ForeignProbe fp = probe_live_code(code, is_client);
    rl::Sizes live_ws{};
    if (fp.ws_foreign) {
        const rl::Sizes stock{kStockWsStride, kStockWsCount, kStockListMax, false};
        live_ws = rl::live(rl::loader(api), stock, &kc::rd);
    }

    PlanInput pi{};
    pi.is_client = is_client;
    pi.archive_known = archive_known;
    pi.ws_qualified = ws_q;
    pi.ui_qualified = ui_q;
    pi.map_qualified = map_q;
    pi.foreign_ws = fp.ws_foreign;
    pi.foreign_ui = fp.ui_foreign;
    pi.foreign_ws_sizes = live_ws;
    pi.foreign_ui_verified = false;
    pi.census = census;

    PlanResult plan = compute_plan(pi);
    const KilnLimitsInternalApi* lim = limits_api(api);

    // Stock: zero patches, zero hooks, zero memory!
    if (plan.status == PlanStatus::Stock) {
        observe_limits_summary(lim, owner, is_client, census, plan, true, KILN_LIMIT_REFUSAL_NONE, "resources_ready");
        return;
    }

    // Unknown archive: warn and keep stock (never refuse what ran before).
    if (plan.status == PlanStatus::UnknownArchive) {
        LOGW("recipe room: %s", plan.reason.c_str());
        observe_limits_summary(lim, owner, is_client, census, plan, false, KILN_LIMIT_REFUSAL_NONE, "resources_ready");
        return;
    }

    // Foreign loader / unqualified / exceeds max / overflow: never overwrite, report, keep stock (or verified foreign).
    if (plan.status != PlanStatus::Expand) {
        g_admitted_ui_max.store(plan.admitted_list_max, std::memory_order_release);
        uint32_t refusal = KILN_LIMIT_REFUSAL_UNQUALIFIED;
        if (plan.status == PlanStatus::ExceedsMax) refusal = KILN_LIMIT_REFUSAL_EXCEEDS_MAX;
        else if (plan.status == PlanStatus::Overflow) refusal = KILN_LIMIT_REFUSAL_OVERFLOW;
        LOGW("recipe room: %s; keeping %s", plan.reason.c_str(),
             plan.status == PlanStatus::Foreign ? "existing loader layout" : "stock recipe limits");
        observe_limits_summary(lim, owner, is_client, census, plan, archive_known, refusal, "resources_ready");
        return;
    }

    // 3. Coordinate with kiln.internal.limits v1 (prepare tickets BEFORE patching anything!).
    if (!lim || !lim->prepare || !lim->commit || !lim->cancel || !lim->observe) {
        LOGW("recipe room: kiln.internal.limits service unavailable; recipe limits stay at stock");
        return;
    }

    std::vector<uint64_t> tickets;
    auto cancel_all = [&](uint32_t code_refusal, const std::string& why) {
        for (auto it = tickets.rbegin(); it != tickets.rend(); ++it) {
            lim->cancel(owner, *it, code_refusal, ks(why));
        }
        tickets.clear();
    };

    auto prepare_key = [&](const std::string& key, uint64_t stock_cap, uint64_t max_cap, uint64_t game_used,
                           uint64_t mod_add, const std::map<std::string, uint64_t>& contribs,
                           KilnLimitPrepareReply* reply) -> bool {
        std::vector<KilnLimitContribution> list;
        list.reserve(contribs.size());
        for (const auto& [m, q] : contribs) {
            KilnLimitContribution c{};
            c.contributor = ks(m);
            c.quantity = q;
            c.flags = KILN_LIMIT_CONTRIB_CANDIDATE;
            list.push_back(c);
        }
        KilnLimitPrepareRequest req{};
        req.size = sizeof req;
        req.owner = owner;
        req.key = ks(key);
        req.scope = process_scope();
        req.stock_capacity = stock_cap;
        req.current_capacity = stock_cap;
        req.floor_capacity = stock_cap;
        req.max_capacity = max_cap;
        req.game_used = game_used;
        req.kiln_used = 0;
        req.requested_add = mod_add;
        req.contributions = list.empty() ? nullptr : list.data();
        req.contribution_count = list.size();
        req.phase = ks("resources_ready");
        *reply = KilnLimitPrepareReply{};
        reply->size = sizeof *reply;
        const KilnResult rc = lim->prepare(&req, reply);
        if (rc != KILN_OK || !reply->admitted || !reply->ticket) return false;
        tickets.push_back(reply->ticket);
        return true;
    };

    uint64_t map_ticket = 0, ws_ticket = 0, ui_ticket = 0;
    if (plan.patch_map_init) {
        KilnLimitPrepareReply rep{};
        if (!prepare_key(kKeyWorkshops, kStockMapRequest, kMaxMapBuckets / 2, census.game_workshops,
                         census.mod_workshops, census.workshop_contributors, &rep)) {
            const std::string why = rep.reason[0] ? std::string(rep.reason) : "kiln.internal.limits refused recipes.workshops";
            cancel_all(KILN_LIMIT_REFUSAL_BACKING_FAILED, why);
            LOGW("recipe room: %s; keeping stock recipe limits", why.c_str());
            return;
        }
        map_ticket = rep.ticket;
        if (rep.proposed_buckets > plan.map_buckets && rep.proposed_buckets <= kMaxMapBuckets) {
            plan.map_buckets = rep.proposed_buckets;
            plan.map_request = static_cast<uint32_t>(rep.proposed_buckets / 2);
            plan.map_admissible = rep.proposed_capacity;
        }
    }

    if (plan.patch_lists) {
        const auto ws_it = census.workshops.find(census.max_workshop_id);
        const ListCount& lc = ws_it != census.workshops.end() ? ws_it->second : ListCount{};
        KilnLimitPrepareReply ws_rep{};
        if (!prepare_key(workshop_limit_key(census.max_workshop_id), kStockListMax, kMaxListEntries, lc.game, lc.mod,
                         lc.contributors, &ws_rep)) {
            const std::string why = ws_rep.reason[0] ? std::string(ws_rep.reason) : "kiln.internal.limits refused recipes.workshop.*";
            cancel_all(KILN_LIMIT_REFUSAL_BACKING_FAILED, why);
            LOGW("recipe room: %s; keeping stock recipe limits", why.c_str());
            return;
        }
        ws_ticket = ws_rep.ticket;

        uint64_t agreed_n = std::max<uint64_t>(plan.layout.max_entries, ws_rep.proposed_capacity);
        if (is_client) {
            const auto ui_it = census.ui_lists.find(census.max_ui_key);
            const ListCount& uc = ui_it != census.ui_lists.end() ? ui_it->second : ListCount{};
            KilnLimitPrepareReply ui_rep{};
            if (!prepare_key(ui_limit_key(census.max_ui_key.family, census.max_ui_key.workshop_id), kStockUiMax,
                             kMaxListEntries, uc.game, uc.mod, uc.contributors, &ui_rep)) {
                const std::string why = ui_rep.reason[0] ? std::string(ui_rep.reason) : "kiln.internal.limits refused recipes.unlocked.*";
                cancel_all(KILN_LIMIT_REFUSAL_BACKING_FAILED, why);
                LOGW("recipe room: %s; keeping stock recipe limits", why.c_str());
                return;
            }
            ui_ticket = ui_rep.ticket;
            agreed_n = std::max<uint64_t>(agreed_n, ui_rep.proposed_capacity);
        }

        if ((agreed_n & 1u) != 0) ++agreed_n;
        ListLayout reconciled{};
        if (agreed_n > kMaxListEntries || !derive_layout(static_cast<uint32_t>(agreed_n), &reconciled)) {
            cancel_all(KILN_LIMIT_REFUSAL_EXCEEDS_MAX, "reconciled recipe list layout exceeds ceiling");
            LOGW("recipe room: reconciled recipe list size %llu invalid; keeping stock",
                 static_cast<unsigned long long>(agreed_n));
            return;
        }
        plan.layout = reconciled;
        plan.admitted_list_max = reconciled.max_entries;
    }

    // 4. Allocate enlarged hand-list buffer within +-2 GB of UnlockedRecipeUpdate & install post-recompute hook
    //    (client + patch_lists ONLY; zero hooks and zero memory when not expanding lists!).
    uint8_t* hand_buf = nullptr;
    bool hook_armed = false;
    if (is_client && plan.patch_lists) {
        if (!uru_done_rva || !hand_rst_rva || !hand_lea_rva) {
            cancel_all(KILN_LIMIT_REFUSAL_UNQUALIFIED, "client hand-list anchor symbols missing");
            LOGW("recipe room: client hand-list symbols unavailable; keeping stock");
            return;
        }
        const uintptr_t lo = std::min(hand_rst_rva, hand_lea_rva);
        const uintptr_t hi = std::max(hand_rst_rva, hand_lea_rva) + 32u;
        void* raw = near_alloc_between(hand_rst_rva, lo, hi, plan.layout.ui_stride);
        if (!raw || (reinterpret_cast<uintptr_t>(raw) & 7u) != 0) {
            cancel_all(KILN_LIMIT_REFUSAL_BACKING_FAILED, "near memory allocation for enlarged hand recipe list failed");
            LOGW("recipe room: could not allocate %u B near UnlockedRecipeUpdate for hand list; keeping stock",
                 plan.layout.ui_stride);
            return;
        }
        std::memset(raw, 0, plan.layout.ui_stride);
        hand_buf = static_cast<uint8_t*>(raw);
        g_hook_layout = plan.layout;
        g_hand_list_buf.store(hand_buf, std::memory_order_release);

        if (!g_uru_done_hook.install<KilnRegisters>(api, owner, uru_done_rva, &on_uru_done,
                                                    "content/UnlockedRecipeUpdateDone")) {
            g_hand_list_buf.store(nullptr, std::memory_order_release);
            const std::string why = std::string("could not hook UnlockedRecipeUpdateDone: ") + g_uru_done_hook.error();
            cancel_all(KILN_LIMIT_REFUSAL_BACKING_FAILED, why);
            LOGW("recipe room: %s; keeping stock", why.c_str());
            return;
        }
        hook_armed = true;
    }

    // 5. Apply ALL workshop-list, map-init, and client UI code patches as ONE atomic PatchGroup!
    TransactionState tx{};
    const PatchOutcome po = apply_transaction(code, plan, is_client, reinterpret_cast<uintptr_t>(hand_buf),
                                              g_constructed.load(std::memory_order_acquire), &tx);
    if (po.status != PatchStatus::Installed) {
        if (hook_armed) {
            g_uru_done_hook.revoke();
            g_hand_list_buf.store(nullptr, std::memory_order_release);
        }
        const std::string why = std::string("recipe transaction failed at ") + (po.what ? po.what : "site");
        cancel_all(KILN_LIMIT_REFUSAL_BACKING_FAILED, why);
        if (po.status == PatchStatus::RollbackFailed) {
            LOGE("recipe room: %s and rollback failed (site %zu of %zu)", why.c_str(), po.failed_index, po.site_count);
        } else {
            LOGW("recipe room: %s; stock recipe limits kept intact", why.c_str());
        }
        return;
    }

    // 6. Publish installed state and commit all kiln.internal.limits tickets outside g_mu.
    {
        std::lock_guard lock(g_mu);
        g_installed = true;
        g_tx_state = std::move(tx);
        g_installed_layout = plan.layout;
        g_installed_map_req = plan.map_request;
    }
    g_admitted_ui_max.store(plan.admitted_list_max, std::memory_order_release);

    auto commit_one = [&](uint64_t ticket, uint64_t actual_cap, uint64_t game_used, uint64_t kiln_used) {
        if (!ticket) return;
        KilnLimitCommit cm{};
        cm.size = sizeof cm;
        cm.flags = KILN_LIMIT_COMMIT_EXPANDED;
        cm.owner = owner;
        cm.ticket = ticket;
        cm.actual_capacity = actual_cap;
        cm.actual_game_used = game_used;
        cm.actual_kiln_used = kiln_used;
        cm.actual_reserved = KILN_LIMIT_KEEP_PREPARED;
        cm.phase = ks("resources_ready");
        (void)lim->commit(&cm, nullptr);
    };
    if (map_ticket) commit_one(map_ticket, plan.map_admissible, census.game_workshops, census.mod_workshops);
    if (ws_ticket) {
        const auto it = census.workshops.find(census.max_workshop_id);
        const ListCount lc = it != census.workshops.end() ? it->second : ListCount{};
        commit_one(ws_ticket, plan.layout.max_entries, lc.game, lc.mod);
    }
    if (ui_ticket) {
        const auto it = census.ui_lists.find(census.max_ui_key);
        const ListCount uc = it != census.ui_lists.end() ? it->second : ListCount{};
        commit_one(ui_ticket, plan.layout.max_entries, uc.game, uc.mod);
    }
    // Also publish stock/current observations for any sibling row not already covered by a commit ticket.
    if (!map_ticket || !ws_ticket) {
        observe_limits_summary(lim, owner, is_client, census, plan, true, KILN_LIMIT_REFUSAL_NONE, "resources_ready");
    }

    LOGI("recipe room: expanded recipe tables in one transaction (%zu code site(s)): list N=%u (stock %u, ws stride %u B%s), "
         "workshop map %llu buckets (stock %llu), est +%llu B",
         po.site_count, plan.layout.max_entries, kStockListMax, plan.layout.ws_stride,
         is_client ? (", ui stride " + std::to_string(plan.layout.ui_stride) + " B").c_str() : "",
         static_cast<unsigned long long>(plan.map_buckets), static_cast<unsigned long long>(kStockMapBuckets),
         static_cast<unsigned long long>(plan.estimated_extra_bytes));
}

void KILN_CALL on_resources_ready(void*) {
    plan_and_apply_before_load();
}

// ---- Runtime bridge callbacks exposed to newcontent.cpp via kc::g_recipe_room_ops ----

bool rt_kiln_sizes(int64_t* stride, int64_t* count, int64_t* max) {
    std::lock_guard lock(g_mu);
    if (!g_installed || !g_tx_state.patch_lists) return false;
    if (stride) *stride = g_installed_layout.ws_stride;
    if (count) *count = g_installed_layout.ws_count;
    if (max) *max = g_installed_layout.max_entries;
    return true;
}

uint32_t rt_admitted_ui_max() {
    return g_admitted_ui_max.load(std::memory_order_acquire);
}

bool rt_can_grow_workshop_map() {
    std::lock_guard lock(g_mu);
    return g_booted && g_map_qualified && g_rehash_rva != 0 && (!g_is_client || g_tx_state.enable_ui_map_growth);
}

bool rt_grow_workshop_map(uintptr_t map_addr, int64_t stride, int64_t count, int64_t max, uint64_t batch_add,
                          std::string* why) {
    const KilnApi* api = nullptr;
    KilnOwner owner = 0;
    uintptr_t rehash_rva = 0;
    bool map_q = false;
    {
        std::lock_guard lock(g_mu);
        api = g_rt_api;
        owner = g_rt_owner;
        rehash_rva = g_rehash_rva;
        map_q = g_map_qualified;
    }
    if (!api || !map_q || !rehash_rva) {
        if (why) *why = "workshop map live growth is not qualified on this build";
        return false;
    }
    const rl::Sizes sizes{stride, count, max, false};
    LiveCode code(api, owner);
    if (!verify_rehash_matches_sizes(code, sizes, why)) return false;

    LiveMapIo io(rehash_rva);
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
    &rt_note_construction_started,
    &rt_note_runtime_overflow,
};

}  // namespace

void boot(const KilnApi* api, KilnOwner owner) {
    if (!api) return;
    std::lock_guard lock(g_mu);
    if (g_booted) return;
    g_rt_api = api;
    g_rt_owner = owner;
    g_is_client = api->side() == KILN_SIDE_CLIENT;
    g_booted = true;

    const auto has_feat = [&](const char* name) { return api->feature && api->feature(ks(name)); };
    g_map_qualified = has_feat(kFeatMap) && has_feat(kQualMap);
    g_ws_qualified = has_feat(kFeatWs) && has_feat(kQualWs);
    g_ui_qualified = g_is_client && has_feat(kFeatUi) && has_feat(kQualUi);

    LiveCode code(api, owner);
    (void)code.symbol("content/WorkshopMapRehash", &g_rehash_rva);
    if (g_is_client) {
        (void)code.symbol("content/UnlockedRecipeUpdateDone", &g_uru_done_rva);
        (void)code.symbol("content/UruHandResetSite", &g_hand_rst_rva);
        (void)code.symbol("content/UruHandLeaSite", &g_hand_lea_rva);
    }

    kc::g_recipe_room_ops = &kRuntimeOps;
}

void on_ready() {
    const KilnApi* api = nullptr;
    {
        std::lock_guard lock(g_mu);
        if (!g_booted || g_ready_subscribed) return;
        api = g_rt_api;
    }
    const auto* assets = get_service<KilnAssetsApi>(
        api, KILN_ASSETS_SERVICE, 1, offsetof(KilnAssetsApi, when_resources_ready) + sizeof(void*));
    if (!assets || !assets->when_resources_ready) {
        LOGW("recipe room: kiln.assets not available at on_ready; keeping stock recipe limits");
        return;
    }
    if (assets->when_resources_ready(&on_resources_ready, nullptr) == KILN_OK) {
        std::lock_guard lock(g_mu);
        g_ready_subscribed = true;
    }
}

}  // namespace kc::recipe_room
