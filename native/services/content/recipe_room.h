// SPDX-License-Identifier: MIT
// gate: binder definitions (paired sizing and code patching of workshop recipe lists, client UI unlocked recipe lists, and workshop map; recipe_room.cpp writes via kiln::limits_util::PatchGroup)
// Pure portable logic for LIMITS.md rows 9, 10, 11, 249 and 250 (recipes.workshop.*, recipes.unlocked.*,
// recipes.workshops, recipes.ui.state, recipes.ui.seen):
//  - staged census counting exactly as RecipeFinishLoading and UnlockedRecipeUpdate count;
//  - process-lifetime even-rounded sizing N (512..65534) and hash-map bucket sizing;
//  - single transactional PatchGroup across all 19 workshop-list sites, map init, all 14 UI stride sites,
//    all 41 UI tail sites (including the 13 external readers), all 5 inline hand-list redirects,
//    UiPlayDataInit Map 1/Map 2 growth/request sites, and UiPlayDataInit recipe state/seen growth sites
//    (with admitting bounds ws_max and ui_max written LAST);
//  - checked live WorkshopMapRehash wrapper with full pre/post probe + vacant-mask verification;
//  - inline hand-list mirror helper (sync_hand_list_to_inline) for G38UiPlayData +0x22f0..+0x2b08;
//  - per-recipe admission check preventing ID-only entries, menu refs, or unlocks on failure.
// Zero Windows headers, zero hardcoded build addresses; runs directly in host tests under ASan/UBSan.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "../recipe_list.h"
#include "kiln_api.h"
#include "services/kiln_limits_util.hpp"

namespace kc::recipe_room {

// kiln-game-value: sigdb content/recipes.ws_max (verified against live build before patching)
inline constexpr uint32_t kStockListMax = 0x200u;
// kiln-game-value: sigdb content/recipes.ws_count (verified against live build before patching)
inline constexpr uint32_t kStockWsCount = 0x1000u;
// kiln-game-value: sigdb content/recipes.ws_stride (verified against live build before patching)
inline constexpr uint32_t kStockWsStride = 0x1008u;

// kiln-game-value: sigdb content/ui.unlocked_max (verified against live build before patching)
inline constexpr uint32_t kStockUiMax = 0x200u;
// kiln-game-value: sigdb content/ui.unlocked_count (verified against live build before patching)
inline constexpr uint32_t kStockUiCount = 0x800u;
// kiln-game-value: sigdb content/ui.unlocked_flag (verified against live build before patching)
inline constexpr uint32_t kStockUiFlag = 0x804u;
// kiln-game-value: sigdb content/ui.unlocked_new (verified against live build before patching)
inline constexpr uint32_t kStockUiNew = 0x808u;
// kiln-game-value: sigdb content/ui.unlocked_unread (verified against live build before patching)
inline constexpr uint32_t kStockUiUnread = 0x810u;
// kiln-game-value: sigdb content/ui.unlocked_stride (verified against live build before patching)
inline constexpr uint32_t kStockUiStride = 0x818u;

// kiln-game-value: sigdb content/recipes.ws_init_req (verified equal to content/ui.map_init_req on client)
inline constexpr uint32_t kStockMapRequest = 0x40u;
// kiln-game-value: kept: constructor allocates 2 * next_pow2(0x40) = 128 buckets at stock
inline constexpr uint64_t kStockMapBuckets = 128u;

// kiln-game-value: sigdb content/ui.recipe_state_init_req and content/ui.recipe_seen_init_req (2700 on all 7 clients)
inline constexpr uint32_t kStockUiRecipeMapMax = 2700u;
// kiln-game-value: kept: constructor allocates 2 * next_pow2(2700) = 8192 buckets at stock
inline constexpr uint64_t kStockUiRecipeMapBuckets = 8192u;
// kiln-game-value: not a game value: Kiln's admissible ceiling for UI recipe state/seen maps matching limits.def rows 249-250
inline constexpr uint64_t kMaxUiRecipeMapMax = 16777216u;

// Even u16 ceiling from limits.def rows 9 and 10 (keeps 4*N 8-byte aligned for UI u64 tail fields).
// kiln-game-value: not a game value: Kiln's even u16 ceiling matching limits.def rows 9-10
inline constexpr uint32_t kMaxListEntries = 65534u;
// kiln-game-value: not a game value: Kiln's map bucket ceiling matching limits.def row 11 and map_view
inline constexpr uint64_t kMaxMapBuckets = 16777216u;
// kiln-game-value: not a game value: default memory ceiling for recipe workshop + UI map buffers (512 MiB)
inline constexpr uint64_t kDefaultMemoryBudgetBytes = 512ull << 20;

// Derived layout for an even list capacity N (512 <= N <= 65534).
struct ListLayout {
    uint32_t max_entries = kStockListMax;
    uint32_t ws_count = kStockWsCount;
    uint32_t ws_stride = kStockWsStride;
    uint32_t ui_count = kStockUiCount;
    uint32_t ui_flag = kStockUiFlag;
    uint32_t ui_new = kStockUiNew;
    uint32_t ui_unread = kStockUiUnread;
    uint32_t ui_stride = kStockUiStride;

    bool valid() const noexcept;
    kiln::recipe_list::Sizes ws_sizes() const noexcept {
        return kiln::recipe_list::Sizes{ws_stride, ws_count, max_entries, false};
    }
    friend bool operator==(const ListLayout& a, const ListLayout& b) noexcept = default;
};

// Computes and validates all derived offsets for even N (512 <= N <= 65534). Returns false if N is invalid or
// overflows recipe_list.h::kLongestList / signed 32-bit x86-64 immediates.
bool derive_layout(uint32_t n, ListLayout* out) noexcept;

// ---- 1. Staged Census (counts exactly as RecipeFinishLoading & UnlockedRecipeUpdate count) ----

enum class UiFamily : uint8_t {
    Hand = 0,     // workshopId == 0 -> inline hand list (G38UiPlayData +0x22f0)
    Journal = 1,  // workshopId != 0, WorkshopResource.ignoreInJournalUi == 0 -> Map 1 (+0x2240)
    Station = 2,  // workshopId != 0, WorkshopResource.ignoreInJournalUi != 0 -> Map 2 (+0x2298)
};

const char* ui_family_name(UiFamily f) noexcept;

struct RecipeEntry {
    uint32_t recipe_id = 0;
    uint32_t workshop_id = 0;
    std::string mod;        // empty for game records
    bool from_game = true;
    bool hidden_in_ui = false;
    bool hidden_in_workshop = false;
};

struct WorkshopInfo {
    uint32_t workshop_id = 0;
    bool ignore_in_journal_ui = false;
    std::string mod;        // empty for game workshops
    bool from_game = true;
};

struct ListCount {
    uint64_t game = 0;
    uint64_t mod = 0;
    std::map<std::string, uint64_t> contributors;  // mod -> count (deterministic order)
    uint64_t total() const noexcept { return game + mod; }
};

struct UiListKey {
    UiFamily family = UiFamily::Hand;
    uint32_t workshop_id = 0;
    friend auto operator<=>(const UiListKey&, const UiListKey&) = default;
};

struct CensusSummary {
    // Row 9: recipes.workshop.<wid> (every RecipeFinishLoading append, incl. wid == 0 and duplicate recipe IDs)
    std::map<uint32_t, ListCount> workshops;
    // Row 10: recipes.unlocked.<kind>.<wid> (worst-case eligible list across Hand, Journal, Station)
    std::map<UiListKey, ListCount> ui_lists;
    // Row 11: recipes.workshops (distinct workshop IDs incl. 0 when any recipe uses wid == 0)
    uint64_t game_workshops = 0;
    uint64_t mod_workshops = 0;
    std::map<std::string, uint64_t> workshop_contributors;
    // Client UI Map 1 (Journal) & Map 2 (Station) distinct workshop counts
    uint64_t ui_journal_workshops = 0;
    uint64_t ui_station_workshops = 0;
    // Recipe ID map & client UI recipe state/seen maps distinct count (replacements charged once,
    // separate from per-workshop pointer appends).
    uint64_t unique_recipe_ids = 0;
    uint64_t game_recipe_ids = 0;
    uint64_t mod_recipe_ids = 0;
    std::map<std::string, uint64_t> recipe_contributors;
    uint64_t duplicate_recipe_appends = 0;
    // Peak list counts
    uint32_t max_workshop_id = 0;
    uint64_t max_workshop_recipes = 0;
    UiListKey max_ui_key{};
    uint64_t max_ui_recipes = 0;
    uint64_t worst_list_demand = 0;  // max(max_workshop_recipes, is_client ? max_ui_recipes : 0)

    uint64_t total_workshops() const noexcept { return game_workshops + mod_workshops; }
    uint64_t max_ui_map_workshops() const noexcept {
        return ui_journal_workshops > ui_station_workshops ? ui_journal_workshops : ui_station_workshops;
    }
};

// Counts recipes and workshops in loader order matching RecipeFinishLoading + UnlockedRecipeUpdate.
CensusSummary compute_census(const std::vector<RecipeEntry>& recipes,
                             const std::vector<WorkshopInfo>& known_workshops,
                             bool is_client);

// ---- 2. Process-Lifetime Sizing Planner ----

enum class PlanStatus : uint8_t {
    Stock = 0,          // fits stock cleanly: zero patches, zero hooks, zero extra memory
    Expand = 1,         // checked target > stock, ready to prepare & patch as one transaction
    UnknownArchive = 2, // archive census unreadable: warn and keep stock (never refuse what ran before)
    Foreign = 3,        // live code bytes already modified by another loader: never overwrite
    Unqualified = 4,    // build not qualified for required feature(s)
    ExceedsMax = 5,     // demand exceeds architectural ceiling or memory budget
    Overflow = 6,       // 64-bit arithmetic overflow
};

struct PlanInput {
    bool is_client = false;
    bool archive_known = true;
    bool ws_qualified = true;
    bool ui_qualified = true;
    bool map_qualified = true;
    bool ui_recipe_maps_qualified = true;
    bool foreign_ws = false;
    bool foreign_ui = false;
    bool foreign_ui_recipe_maps = false;
    kiln::recipe_list::Sizes foreign_ws_sizes{};
    bool foreign_ui_verified = false;  // client requires independent UI proof to admit past 512 on foreign ws loader
    uint32_t max_list_override = 0;    // 0 = kMaxListEntries
    uint64_t max_buckets_override = 0; // 0 = kMaxMapBuckets
    uint64_t memory_budget_bytes = kDefaultMemoryBudgetBytes;
    // Peer common width (0 = no extra cap beyond local qualification; e.g. 512 if peer unverified).
    uint32_t peer_max_list = 0;
    CensusSummary census{};
};

struct PlanResult {
    PlanStatus status = PlanStatus::Stock;
    ListLayout layout{};                  // chosen process layout (stock when !patch_lists)
    uint32_t map_request = kStockMapRequest;  // chosen initial request (64 when stock)
    uint64_t map_buckets = kStockMapBuckets;  // 2 * next_pow2(map_request)
    uint64_t map_admissible = kStockMapRequest;
    uint32_t admitted_list_max = kStockListMax;  // effective admission ceiling (incl. verified foreign)
    uint64_t ui_recipe_map_buckets = kStockUiRecipeMapBuckets;
    uint64_t ui_recipe_map_admissible = kStockUiRecipeMapMax;
    bool patch_lists = false;             // true iff layout.max_entries > kStockListMax
    bool patch_map_init = false;          // true iff map_request > 64 or client UI map growth enabled
    bool enable_ui_map_growth = false;    // client: flip UiPlayDataInit Map 1 & Map 2 r9b 0 -> 1
    bool enable_ui_recipe_maps_growth = false;  // client: flip +0x21e0 & +0x2188 r9b 0 -> 1 (both or neither)
    bool trimmed_headroom = false;
    uint64_t estimated_extra_bytes = 0;   // total added bucket storage (all buckets incl. empty)
    std::string reason;
};

PlanResult compute_plan(const PlanInput& in);

// ---- 3. Game Code / Sigdb Abstraction & Single Transactional PatchGroup ----

class Code : public kiln::limits_util::PatchTarget {
public:
    virtual bool symbol(const char* name, uintptr_t* address) = 0;
    virtual bool constant(const char* name, int64_t* value) = 0;

protected:
    ~Code() = default;
};

enum class PatchStatus : uint8_t {
    Installed = 0,       // every site written and read back
    NothingToDo = 1,     // plan requires zero patches (stock)
    Late = 2,            // construction already started: nothing written
    InvalidPlan = 3,     // invalid layout, odd N, bad hand buffer, or rel32 out of range
    Differs = 4,         // missing symbol/constant or opcode prefix mismatch: nothing written
    Foreign = 5,         // live operand bytes differ from stock: nothing written
    WriteFailed = 6,     // write failed and every prior site cleanly rolled back in reverse
    RollbackFailed = 7,  // write failed and rollback could not restore every site
};

struct PatchOutcome {
    PatchStatus status = PatchStatus::Installed;
    size_t site_count = 0;
    size_t failed_index = 0;
    const char* what = nullptr;
};

struct TransactionState {
    bool is_client = false;
    ListLayout layout{};
    uint32_t map_request = kStockMapRequest;
    bool patch_lists = false;
    bool patch_map_init = false;
    bool enable_ui_map_growth = false;
    bool enable_ui_recipe_maps_growth = false;
    uintptr_t hand_list_buf = 0;
    std::vector<kiln::limits_util::PatchSite> sites;
    std::vector<KilnHandle> handles;
};

// Inspects live code bytes for any non-stock operand in workshop-list sites or (on client) UI sites.
struct ForeignProbe {
    bool ws_resolved = false;
    bool ui_resolved = false;
    bool map_resolved = false;
    bool ui_recipe_maps_resolved = false;
    bool ws_foreign = false;
    bool ui_foreign = false;
    bool map_foreign = false;
    bool ui_recipe_maps_foreign = false;
    bool stock(bool client) const {
        return ws_resolved && map_resolved && !ws_foreign && !map_foreign &&
               (!client || (ui_resolved && !ui_foreign && ui_recipe_maps_resolved && !ui_recipe_maps_foreign));
    }
};

ForeignProbe probe_live_code(Code& code, bool is_client);

// Preflights all symbols, constants, opcode prefixes, stock immediates and (if client && patch_lists) RIP-relative
// hand-list reach, then writes the entire group in ONE PatchGroup::apply call (backing & readers before ws_max/ui_max).
PatchOutcome apply_transaction(Code& code, const PlanResult& plan, bool is_client, uintptr_t hand_list_buf,
                               bool already_started, TransactionState* out_state);

// Undoes a previously applied transaction in reverse order (admitting bounds first, backing last).
bool restore_transaction(Code& code, TransactionState& state);

// Verifies WorkshopMapRehash, WorkshopMapRehashAlloc, and WorkshopMapMigrate all carry the exact live `sizes`
// before calling WorkshopMapRehash (guards against a foreign loader that patched RecipeFinishLoading alone).
bool verify_rehash_matches_sizes(Code& code, const kiln::recipe_list::Sizes& sizes, std::string* why = nullptr);

// ---- 4. Inline Hand-List Mirror Helper (G38UiPlayData +0x22f0..+0x2b08) ----

// Copies tail metadata (count, flag, newCount, unreadCount) and the first min(count, 512) recipe IDs from
// Kiln's enlarged g_hand_list buffer (4*N + 24 bytes) back into the fixed 0x818-byte inline hand-list slot
// inside G38UiPlayData (+0x22f0..+0x2b08) without touching any byte at or past +0x818 (totalNewCount / unlockedWorkshops).
bool sync_hand_list_to_inline(const uint8_t* enlarged_hand, const ListLayout& layout, uint8_t* inline_hand_0x818) noexcept;

// ---- 5. Checked Live Workshop Map Growth (WorkshopMapRehash) ----

struct MapHeader {
    uintptr_t allocator = 0;   // +0x00
    uintptr_t bits = 0;        // +0x08
    uint64_t capacity = 0;     // +0x10
    uintptr_t bit_allocator = 0, key_allocator = 0;
    uintptr_t keys = 0;        // +0x28
    uint64_t key_bytes = 0;
    uintptr_t value_allocator = 0;
    uintptr_t values = 0;      // +0x40
    uint64_t value_bytes = 0;
    uint32_t threshold = 0;    // +0x50
    uint32_t count = 0;        // +0x54
};

// kiln-game-value: sigdb content/hmap.* and WorkshopMapRehashAlloc on all 13 archives.
static_assert(sizeof(MapHeader) == 0x58 && offsetof(MapHeader, keys) == 0x28 &&
              offsetof(MapHeader, values) == 0x40 && offsetof(MapHeader, count) == 0x54);

// The engine consumes its input. Stage against private storage, then swap ownership
// only after verification. The implementation releases whichever storage it retains.
class WorkshopMapIo {
public:
    virtual bool read(uintptr_t addr, void* out, size_t n) = 0;
    virtual uintptr_t stage_rehash(const MapHeader& original, uint64_t new_buckets) = 0;
    virtual bool publish(uintptr_t map_addr, const MapHeader& original,
                         const std::map<uintptr_t, uintptr_t>& moved) = 0;

protected:
    ~WorkshopMapIo() = default;
};

enum class GrowStatus : uint8_t {
    AlreadyFits = 0,     // count + batch_add <= cap * 3 / 4: no rehash needed
    Rehashed = 1,        // rehashed and every old entry + vacant mask verified
    Unreadable = 2,      // map header or entries unreadable
    NoAllocator = 3,     // allocator pointer is null (growth disabled)
    ExceedsMax = 4,      // target buckets exceeds max_buckets or byte-size overflow
    RehashFailed = 5,    // engine rehash returned false (old header still intact)
    VerifyFailed = 6,    // post-rehash probe or vacant-bit verification failed
};

struct GrowResult {
    GrowStatus status = GrowStatus::AlreadyFits;
    uint64_t old_capacity = 0;
    uint64_t new_capacity = 0;
    uint32_t entries_verified = 0;
    std::string why;
};

// Direct ¾ ceiling for Kiln workshop map inserts: count + add <= cap * 3 / 4.
inline constexpr bool fits_direct_three_quarters(uint64_t count, uint64_t add, uint64_t cap) noexcept {
    uint64_t need = 0;
    return cap > 0 && kiln::limits_util::checked_add(count, add, &need) && need <= (cap / 4) * 3 + ((cap % 4) * 3) / 4;
}

// Reserves room for `batch_add` new workshops in `map_addr` using the engine's WorkshopMapRehash in an exclusive
// phase, verifying every old entry probes back with exact list counts, end pointers, and zeroed vacant bits.
GrowResult grow_workshop_map(WorkshopMapIo& io, uintptr_t map_addr, const kiln::recipe_list::Sizes& sizes,
                             uint64_t batch_add, uint64_t max_buckets = kMaxMapBuckets,
                             uint64_t memory_budget_bytes = kDefaultMemoryBudgetBytes);

// ---- 6. Pre-Write Recipe Admission Check (No Partial Publication) ----

struct RecipeAdmitInput {
    uint32_t recipe_id = 0;
    uint32_t workshop_id = 0;
    bool recipe_id_exists_ours = false;
    bool recipe_id_exists_foreign = false;
    uint32_t recipes_map_count = 0;
    uint64_t recipes_map_cap = 0;
    bool want_workshop_list = true;
    bool already_listed = false;
    bool workshop_exists = false;
    bool can_create_workshop = false;
    uint32_t workshop_map_count = 0;
    uint64_t workshop_map_cap = 0;
    bool workshop_map_can_grow = false;
    uint16_t workshop_list_count = 0;
    uint32_t workshop_list_max = kStockListMax;
    bool workshop_list_checked = true;
    bool is_client = false;
    uint32_t ui_list_count = 0;       // current UI list count if known, or workshop_list_count upper bound
    uint32_t ui_list_max = kStockUiMax;  // admitted client UI list bound (512 unless proven larger)
};

struct RecipeAdmitResult {
    bool admit = false;
    bool need_workshop_create = false;
    bool need_workshop_grow = false;
    std::string why;
};

// Decides whether a recipe may be published into recipes_map + workshop list + client UI BEFORE mutating any table.
// Refusing here guarantees zero ID-only entries, zero menu references, and zero unlocks left behind.
inline RecipeAdmitResult check_recipe_admission(const RecipeAdmitInput& in) {
    RecipeAdmitResult r{};
    if (in.recipe_id_exists_foreign) {
        r.why = "recipe id is already taken by another recipe";
        return r;
    }
    if (!in.recipe_id_exists_ours) {
        if (!in.recipes_map_cap || static_cast<uint64_t>(in.recipes_map_count) + 1u > in.recipes_map_cap / 2u) {
            r.why = "the recipe ID map has no room left (count " + std::to_string(in.recipes_map_count) + " of " +
                    std::to_string(in.recipes_map_cap) + ")";
            return r;
        }
    }
    if (!in.want_workshop_list || in.already_listed) {
        r.admit = true;
        return r;
    }
    if (!in.workshop_exists) {
        if (!in.can_create_workshop) {
            r.why = "workshop has no recipe list";
            return r;
        }
        r.need_workshop_create = true;
        if (!fits_direct_three_quarters(in.workshop_map_count, 1, in.workshop_map_cap)) {
            if (!in.workshop_map_can_grow) {
                r.why = "the workshop map has room for " +
                        std::to_string((in.workshop_map_cap / 4) * 3) + " workshops, and all " +
                        std::to_string(in.workshop_map_count) + " are taken";
                return r;
            }
            r.need_workshop_grow = true;
        }
        if (in.workshop_list_max < 1 || (in.is_client && in.ui_list_max < 1)) {
            r.why = "workshop or client UI recipe list capacity is zero";
            return r;
        }
        r.admit = true;
        return r;
    }
    if (!in.workshop_list_checked) {
        r.why = kiln::recipe_list::kUnreadable;
        return r;
    }
    if (in.workshop_list_count >= in.workshop_list_max) {
        r.why = "the workshop list is full (" + std::to_string(in.workshop_list_count) + " of " +
                std::to_string(in.workshop_list_max) + ")";
        return r;
    }
    if (in.is_client && in.ui_list_count >= in.ui_list_max) {
        r.why = "the client crafting menu unlocked-recipe list is full (" + std::to_string(in.ui_list_count) +
                " of " + std::to_string(in.ui_list_max) + ")";
        return r;
    }
    r.admit = true;
    return r;
}

}  // namespace kc::recipe_room
