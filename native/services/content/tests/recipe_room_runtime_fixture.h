// SPDX-License-Identifier: MIT
// Host-only service tables for the startup coordinator. All instructions are data in SyntheticImage.
#define __except(...) catch (...)
#include "../recipe_room_runtime.cpp"
#undef __except
#include "../../../core/src/limits_internal.h"
#include "../../../core/src/services/limits_engine.h"

#include <memory>

namespace startup {
SyntheticImage image(true);
alignas(8) uint8_t hand[0x10000]{};  // ends where base() starts
KilnApi api{};
KilnAssetsApi assets{};
KilnHooksApi hooks{};
KilnLimitsInternalApi limits{};
struct Archive {
    int32_t rel = 8;
    uint32_t count = 1;
    uint32_t recipe_id = 1;
    uint32_t workshop_id = 0;
} archive;
unsigned hooks_live = 0, allocations = 0, prepared = 0, committed = 0, cancelled = 0, observations = 0;
unsigned reject = 0, extra = 0, extra_workshops = 0, spread_recipes = 0;
bool unknown = false;
unsigned reject_prepare = 0;
std::vector<uint32_t> served;
std::string str(KilnStr name) { return {name.ptr, name.len}; }
// Keep differences between synthetic instruction addresses and the host hand buffer in rel32 range.
uintptr_t base() { return reinterpret_cast<uintptr_t>(hand) + 0x10000; }
uintptr_t address(uintptr_t at) { return at - base() + SyntheticImage::kBase; }

void setup() {
    kc::E.reflection = true;
    api.size = sizeof api;
    api.side = []() -> uint32_t { return KILN_SIDE_CLIENT; };
    api.feature = [](KilnStr) { return true; };
    api.singleton = [](uintptr_t world, KilnStr name) -> uintptr_t { return str(name) == "G38UiPlayData" ? world : 0; };
    api.service = [](KilnStr name, uint32_t) -> const void* {
        if (str(name) == KILN_HOOKS_SERVICE) return &hooks;
        if (str(name) == KILN_ASSETS_SERVICE) return &assets;
        if (str(name) == KILN_LIMITS_INTERNAL_SERVICE) return &limits;
        return nullptr;
    };
    api.symbol = [](KilnStr name, uintptr_t* out) -> KilnResult {
        if (!image.symbol(str(name).c_str(), out)) return KILN_ERR_NOT_FOUND;
        *out += base() - SyntheticImage::kBase;
        return KILN_OK;
    };
    api.constant = [](KilnStr name, int64_t* out) -> KilnResult {
        return image.constant(str(name).c_str(), out) ? KILN_OK : KILN_ERR_NOT_FOUND;
    };
    size_t pos = 0;
    image.emit("content/RecipeFinishLoading", {0x40,0x57,0x48,0x83,0xec,0x70,0x48,0x83,
                                              0x79,0x20,0,0x48,0x8b,0xf9,0x0f,0x85}, &pos);
    hooks.header.size = sizeof hooks;
    hooks.header.version = 2;
    hooks.read = [](uintptr_t at, void* out, size_t n) -> KilnResult {
        return image.read_bytes(address(at), out, n) ? KILN_OK : KILN_ERR_NOT_FOUND;
    };
    hooks.patch = [](KilnOwner, uintptr_t at, const void* p, size_t n, KilnHandle* out) -> KilnResult {
        return image.apply_patch(address(at), p, n, out) ? KILN_OK : KILN_ERR_INTERNAL;
    };
    hooks.unpatch = [](KilnHandle h) -> KilnResult { return image.revert_patch(h) ? KILN_OK : KILN_ERR_INTERNAL; };
    hooks.mid2 = [](KilnOwner, uintptr_t, const KilnHookOrder*, KilnMidFn, void*, KilnHandle* out) -> KilnResult {
        *out = ++hooks_live;
        return KILN_OK;
    };
    hooks.revoke = [](KilnHandle) -> KilnResult { --hooks_live; return KILN_OK; };
    assets.header.size = sizeof assets;
    assets.when_resources_ready = [](void (*fn)(void*), void* user) -> KilnResult { fn(user); return KILN_OK; };
    assets.resource_list = [](uint32_t, KilnAssetKey*, size_t cap, size_t* n) -> KilnResult {
        *n = 1;
        return cap ? KILN_OK : KILN_ERR_BUFFER_TOO_SMALL;
    };
    assets.resource_data = [](const KilnAssetKey*, const void** ptr, size_t* len) -> KilnResult {
        if (!served.empty()) {
            *ptr = served.data();
            *len = served.size() * sizeof(uint32_t);
            return KILN_OK;
        }
        *ptr = &archive;
        *len = unknown ? 4 : sizeof archive;
        return KILN_OK;
    };
    limits.header.size = sizeof limits;
    limits.prepare = [](const KilnLimitPrepareRequest* r, KilnLimitPrepareReply* out) -> KilnResult {
        check(r->max_capacity == (str(r->key) == "recipes.workshops" ? 128 : 578), "startup bounds the request");
        out->proposed_capacity = r->max_capacity;
        out->ticket = ++prepared;
        out->admitted = 1;
        return KILN_OK;
    };
    limits.commit = [](const KilnLimitCommit* cm, uint64_t*) -> KilnResult {
        check(cm->actual_capacity == (cm->ticket == 1 ? 128 : 578), "commit uses the checked capacity");
        return ++committed == reject ? KILN_ERR_INVALID_ARGUMENT : KILN_OK;
    };
    limits.cancel = [](KilnOwner, uint64_t ticket, uint32_t, KilnStr) -> KilnResult {
        check(ticket == 3 - cancelled, "uncommitted tickets cancelled in reverse order");
        ++cancelled;
        return KILN_OK;
    };
    limits.observe = [](const KilnLimitObserve* obs, uint64_t*) -> KilnResult {
        check(obs->effective_capacity == obs->stock_capacity, "startup reports stock on rollback");
        ++observations;
        return KILN_OK;
    };
}
}  // namespace startup

namespace kc {
Engine E{};
void logf(int, const char*, ...) {}
bool store_locked_here() { return false; }
bool store_publish_recipe_map(uintptr_t, size_t, size_t, const std::map<uintptr_t, uintptr_t>&,
                              const std::function<bool()>& publish) { return publish(); }
bool rd(uintptr_t at, void* p, size_t n) { std::memcpy(p, reinterpret_cast<const void*>(at), n); return true; }
uint32_t fnv1a(const void*, size_t) { return 1; }
std::string lower(std::string s) { return s; }
const KilnAssetsApi* assets_api() { return &startup::assets; }
int64_t field_offset(const char*, const char* f) {
    if (!std::strcmp(f, "recipeId") || !std::strcmp(f, "recipes")) return 0;
    return !std::strcmp(f, "workshopId") ? 4 : -1;
}
uint32_t type_size(const char*) { return 8; }
void* near_alloc_between(uintptr_t, uintptr_t, uintptr_t, size_t n) {
    ++startup::allocations;
    return n <= sizeof startup::hand ? startup::hand : nullptr;
}
std::vector<PackFile> recipe_room_packs() { return {}; }
void nc_recipe_census(const std::vector<PackFile>&, std::unordered_map<std::string, uint32_t>&,
                      std::unordered_map<uint32_t, uint32_t>&, std::vector<recipe_room::RecipeEntry>& recipes,
                      std::vector<recipe_room::WorkshopInfo>&) {
    for (unsigned i = 0; i < startup::extra; ++i) recipes.push_back({i + 2, 0, "pack", false});
    const unsigned ws_base = startup::spread_recipes ? 1000u : 0u;
    for (unsigned i = 1; i <= startup::extra_workshops; ++i) recipes.push_back({i + 100000, ws_base + i, "pack", false});
    for (unsigned i = 0; i < startup::spread_recipes; ++i) {
        recipes.push_back({i + 200000u, 1u + (i % 20u), "pack", false});
    }
}
}  // namespace kc

namespace startup {
// Exercise the real adapter, including ownership of the retired map, with host storage.
using namespace kc::recipe_room;
std::map<uintptr_t, std::unique_ptr<FakeWorkshopMap>> heap;
bool corrupt = false;

void release(MapHeader* header) {
    check(heap.erase(header->values) == 1, "release owns exactly one table");
    *header = {};
}
bool rehash(uintptr_t at, uint64_t buckets) {
    auto& header = *reinterpret_cast<MapHeader*>(at);
    std::unique_ptr<FakeWorkshopMap> result;
    if (!header.count) {
        result = std::make_unique<FakeWorkshopMap>(ListLayout{}, buckets);
    } else {
        auto& src = heap.at(header.values);
        src->hdr = header;
        src->corrupt_middle = corrupt;
        if (!src->stage_rehash(header, buckets)) return false;
        result = std::move(src->staged);
        release(&header);
    }
    header = result->hdr;
    heap.emplace(header.values, std::move(result));
    return true;
}
void migration() {
    g_rehash_rva = reinterpret_cast<uintptr_t>(&rehash);
    g_release_rva = reinterpret_cast<uintptr_t>(&release);
    auto live = std::make_unique<FakeWorkshopMap>(ListLayout{}, 128);
    for (uint32_t i = 0; i < 96; ++i) live->insert_workshop(i, {i + 1, i + 2, i + 3});
    MapHeader header = live->hdr;
    const auto before = header;
    heap.emplace(header.values, std::move(live));
    for (bool damaged : {true, false}) {
        corrupt = damaged;
        {
            LiveMapIo io;
            const auto result = grow_workshop_map(io, reinterpret_cast<uintptr_t>(&header), ListLayout{}.ws_sizes(), 1);
            check(result.status == (damaged ? GrowStatus::VerifyFailed : GrowStatus::Rehashed),
                  "private migration validates the candidate");
        }
        check(heap.size() == 1 && heap.contains(header.values), "only the live table survives");
        check(damaged ? !std::memcmp(&header, &before, sizeof before) : header.capacity == 256,
              "only a verified private map replaces the original");
    }
    release(&header);
}

// The table above agrees to everything. Here Kiln's real limits service decides.
std::unique_ptr<kiln::limits::LimitsEngine> engine;

void use_real_limits() {
    engine = std::make_unique<kiln::limits::LimitsEngine>([](KilnOwner o) { return o != 0; }, nullptr);
    kiln::limits::EngineMeta meta{};
    meta.side = KILN_SIDE_CLIENT;
    meta.boot_id = "test-boot";
    meta.kiln_version = "test-build";
    engine->set_meta(meta);
    prepared = committed = cancelled = observations = 0;
    limits.prepare = [](const KilnLimitPrepareRequest* r, KilnLimitPrepareReply* out) -> KilnResult {
        if (++prepared == reject_prepare) return KILN_ERR_INVALID_ARGUMENT;
        const KilnResult rc = engine->prepare(r, out);
        const bool ok = rc == KILN_OK && out->admitted && out->ticket && out->proposed_capacity <= r->max_capacity && out->proposed_capacity >= r->game_used + r->requested_add;
        if (!ok)
            std::printf("  %s: rc %d admitted %u proposed %llu of %llu: %s\n", str(r->key).c_str(), int(rc),
                        unsigned(out->admitted), static_cast<unsigned long long>(out->proposed_capacity),
                        static_cast<unsigned long long>(r->max_capacity), out->reason);
        check(ok, "real limits proposal fits the native growth step");
        return rc;
    };
    limits.commit = [](const KilnLimitCommit* cm, uint64_t* rev) -> KilnResult {
        if (++committed == reject) return KILN_ERR_INVALID_ARGUMENT;
        const auto rc = engine->commit(cm, rev);
        check(rc == KILN_OK, "the real limits service accepts the size that was built");
        return rc;
    };
    limits.cancel = [](KilnOwner o, uint64_t ticket, uint32_t code, KilnStr why) -> KilnResult {
        ++cancelled;
        return engine->cancel(o, ticket, code, why);
    };
    limits.observe = [](const KilnLimitObserve* obs, uint64_t* rev) -> KilnResult {
        const KilnResult rc = engine->observe(obs, rev);
        check(rc == KILN_OK, "the real limits service accepts the report");
        ++observations;
        return rc;
    };
}

uint64_t room(const char* key) {
    KilnCapacityInfo info{};
    info.size = sizeof info;
    const KilnResult rc = engine->get_room(KilnStr{key, std::strlen(key)}, KILN_CAPACITY_NO_WORLD_KIND, &info);
    return rc == KILN_OK && info.readiness == KILN_CAPACITY_VALID ? info.capacity : 0;
}

// Each size goes all the way through the real service; refusal at every commit step puts the stock
// tables back so the next size can be tried cleanly.
void real_limits_accept_every_planned_size(const std::vector<uint8_t>& original) {
    struct Case { unsigned recipes, workshops, spread, rows; };
    for (const Case c : {
             // Existing workshop/list matrix (note extra=4000 also crosses 2,700 distinct recipes -> 4 rows)
             Case{512, 0, 0, 2}, {513, 0, 0, 2}, {575, 0, 0, 2}, {1000, 0, 0, 2}, {2047, 0, 0, 2}, {4000, 0, 0, 4},
             {0, 64, 0, 1}, {0, 95, 0, 1}, {0, 96, 0, 1}, {0, 127, 0, 1}, {0, 128, 0, 1}, {0, 200, 0, 1}, {0, 500, 0, 1},
             {512, 64, 0, 3}, {1000, 128, 0, 3}, {2000, 300, 0, 3},
             // Distinct recipe boundaries ALONE (workshops <= 21 <= 64, max list <= 300 <= 512):
             // archive has 1 recipe, so total unique = 1 + spread.
             {0, 0, 2698, 0},  // 2,699 total -> Stock (zero patches, zero prepares)
             {0, 0, 2699, 0},  // 2,700 total -> Stock (zero patches, zero prepares)
             {0, 0, 2700, 2},  // 2,701 total -> UI recipe state & seen maps only (4,096)
             {0, 0, 2758, 2},  // 2,759 total (observed player start) -> UI recipe state & seen maps only (4,096)
             {0, 0, 4095, 2},  // 4,096 total -> UI recipe state & seen maps only (4,096)
             {0, 0, 4096, 2},  // 4,097 total -> UI recipe state & seen maps only (16,384)
             {0, 0, 5999, 2},  // 6,000 total -> UI recipe state & seen maps only (16,384)
             // Combined with more workshops (> 64) and longer lists (> 512):
             // archive (wid 0) + spread (20 wids) + extra_workshops (disjoint wids 1001..): total wids = 21 + workshops.
             {0, 44, 2656, 3},    // 2,701 total, 65 workshops, lists <= 512 -> workshops + 2 UI recipe maps
             {512, 0, 2188, 4},   // 2,701 total, 21 workshops, list 513 -> ws list + ui list + 2 UI recipe maps
             {512, 44, 2142, 3},  // 2,699, only workshops and lists
             {512, 44, 2143, 3},  // 2,700, only workshops and lists
             {512, 44, 2144, 5},  // 2,701 total, 65 workshops, list 513 -> all 5 rows
             {512, 44, 3539, 5},  // 4,096 total, 65 workshops, list 513 -> all 5 rows
             {512, 44, 3540, 5},  // 4,097 total, 65 workshops, list 513 -> all 5 rows
             {512, 44, 5443, 5},  // 6,000 total, 65 workshops, list 513 -> all 5 rows
         }) {
        extra = c.recipes;
        extra_workshops = c.workshops;
        spread_recipes = c.spread;
        const unsigned total_recipes = 1u + c.recipes + c.workshops + c.spread;
        const unsigned total_workshops = 1u + c.workshops + (c.spread ? std::min(c.spread, 20u) : 0u);
        if (c.rows == 0) {
            use_real_limits();
            reject = 0;
            on_resources_ready(nullptr);
            check(!prepared && !committed && !hooks_live && image.mem == original && rt_admitted_ui_max() == 512,
                  "<= 2,700 distinct recipes keeps stock tables without patches or hooks");
            check(room("recipes.ui.state") == 2700 && room("recipes.ui.seen") == 2700,
                  "real limits service keeps stock 2,700 capacity at 2,699 / 2,700 recipes");
            continue;
        }
        // Test refusal at EVERY step 1..c.rows for the new UI recipe map cases, and last step for legacy cases.
        const unsigned first_reject = c.spread ? 1u : c.rows;
        for (unsigned step = first_reject; step <= c.rows; ++step) {
            use_real_limits();
            reject_prepare = step;
            reject = 0;
            on_resources_ready(nullptr);
            check(prepared == step && cancelled == step - 1 && !committed && !hooks_live && image.mem == original,
                  "failed reservation cancels every earlier ticket before any code changes");
            reject_prepare = 0;
            use_real_limits();
            reject = step;
            on_resources_ready(nullptr);
            if (prepared != c.rows || committed != step || cancelled != c.rows + 1u - step)
                std::printf("  %u recipes, %u workshops, %u spread (step %u/%u): %u reserved, %u committed, %u cancelled\n",
                            c.recipes, c.workshops, c.spread, step, c.rows, prepared, committed, cancelled);
            check(prepared == c.rows && committed == step && cancelled == c.rows + 1u - step,
                  "every table that must grow is reserved and uncommitted tickets cancelled on refusal");
            check(!hooks_live && image.mem == original && rt_admitted_ui_max() == 512,
                  "a refusal at any step restores the stock tables");
            const uint64_t map_room = room("recipes.workshops"), list_room = room("recipes.workshop.0");
            const uint64_t state_room = room("recipes.ui.state"), seen_room = room("recipes.ui.seen");
            const bool map_fits = total_workshops <= 64u;
            const bool list_fits = (1u + c.recipes) <= 512u;
            const bool recipe_maps_fit = total_recipes <= 2700u;
            if (map_room != (map_fits ? 64u : 0u) || (!list_fits && list_room != 0u) ||
                state_room != (recipe_maps_fit ? 2700u : 0u) || seen_room != (recipe_maps_fit ? 2700u : 0u)) {
                std::printf("  %u total recipes, %u total workshops: map %llu, list %llu, state %llu, seen %llu\n",
                            total_recipes, total_workshops, static_cast<unsigned long long>(map_room),
                            static_cast<unsigned long long>(list_room), static_cast<unsigned long long>(state_room),
                            static_cast<unsigned long long>(seen_room));
            }
            check(map_room == (map_fits ? 64u : 0u) && (list_fits || list_room == 0u) &&
                      state_room == (recipe_maps_fit ? 2700u : 0u) && seen_room == (recipe_maps_fit ? 2700u : 0u),
                  "after rollback the real service offers no room that is not there");
        }
        if (c.spread) {
            // Also commit the last row at each boundary. A rejection before it cannot test that capacity.
            use_real_limits();
            reject = 0;
            on_resources_ready(nullptr);
            const uint64_t expected = total_recipes <= 2700 ? 2700 : (total_recipes <= 4096 ? 4096 : 16384);
            check(g_installed.load() && prepared == c.rows && committed == c.rows && !cancelled &&
                      g_tx_state.enable_ui_recipe_maps_growth == (total_recipes > 2700) &&
                      room("recipes.ui.state") == expected && room("recipes.ui.seen") == expected,
                  "both rows report the native threshold after the final commit at every boundary");
            if (hooks_live) {
                g_uru_done_hook.revoke();
                g_hand_list_buf.store(nullptr);
            }
            LiveCode code(&api, 1);
            check(restore_transaction(code, g_tx_state) && image.mem == original && !hooks_live,
                  "restore the successful transaction before the next size");
            g_installed.store(false);
        }
    }

    // Full successful standalone commit (2,701 recipes, workshops & lists fit): ONLY 2 patches, 0 hooks, 0 hand allocs!
    {
        extra = 0;
        extra_workshops = 0;
        spread_recipes = 2700;
        allocations = 0;
        use_real_limits();
        reject = 0;
        on_resources_ready(nullptr);
        check(prepared == 2 && committed == 2 && !hooks_live && !allocations && image.mem != original &&
                  g_installed.load() && g_tx_state.sites.size() == 2 && g_tx_state.enable_ui_recipe_maps_growth &&
                  !g_tx_state.patch_lists && !g_tx_state.patch_map_init && rt_admitted_ui_max() == 512 &&
                  room("recipes.ui.state") == 4096 && room("recipes.ui.seen") == 4096 &&
                  room("recipes.workshops") == 64,
              "2,701 recipes alone commits only the two UI recipe maps with zero hooks or hand allocation");
        LiveCode code(&api, 1);
        check(restore_transaction(code, g_tx_state) && image.mem == original, "restore standalone 2,701 transaction");
        g_installed.store(false);
    }

    // Full successful combined commit (6,000 recipes + >64 workshops + >512 list): all 5 rows, 87 sites!
    {
        extra = 512;
        extra_workshops = 44;
        spread_recipes = 5443;
        use_real_limits();
        reject = 0;
        on_resources_ready(nullptr);
        check(prepared == 5 && committed == 5 && hooks_live == 1 && image.mem != original &&
                  g_installed.load() && g_tx_state.sites.size() == 87 &&
                  room("recipes.ui.state") == 16384 && room("recipes.ui.seen") == 16384 &&
                  room("recipes.workshops") == 128 && room("recipes.workshop.0") == 578,
              "6,000 recipes with workshops and lists commits all 5 rows and 87 sites together");
        g_uru_done_hook.revoke();
        g_hand_list_buf.store(nullptr);
        LiveCode code(&api, 1);
        check(restore_transaction(code, g_tx_state) && image.mem == original && !hooks_live,
              "restore combined 6,000 transaction");
        g_installed.store(false);
    }

    reject = 0;
    extra = 512;
    extra_workshops = 64;
    spread_recipes = 0;
    allocations = 0;
}

void served_and_late(const std::vector<uint8_t>& original) {
    using kc::RecipeMapStatus;
    extra = extra_workshops = spread_recipes = reject = 0;
    // EML's served array alone, including one repeated ID. The workshop lists still fit.
    for (unsigned distinct : {2700u, 2701u, 2650u}) {
        served = {8, distinct + 1};
        for (unsigned i = 0; i <= distinct; ++i) {
            served.push_back(i % distinct + 1);
            served.push_back(i % 20);
        }
        use_real_limits();
        on_resources_ready(nullptr);
        if (distinct > 2700) {
            check(committed == 2 && g_installed.load() && room("recipes.ui.seen") == 4096, "served IDs alone grow both");
            LiveCode code(&api, 1);
            check(restore_transaction(code, g_tx_state), "restore served pair");
            g_installed.store(false);
        } else check(!prepared && image.mem == original, "duplicate archive rows do not grow UI maps");
    }
    served.clear();
    struct Ui {
        uint8_t prefix[0x2188]{};
        MapHeader seen{}, state{};
    } ui;
    static_assert(offsetof(Ui, state) == 0x21e0);
    for (auto* map : {&ui.seen, &ui.state}) {
        map->capacity = 8192;
        map->threshold = 2700;
        map->count = 2650;
        map->keys = 1;
        map->bits = 2;
        map->values = 3;
        map->bit_allocator = map->key_allocator = map->value_allocator = 4;
        map->key_bytes = 8192 * 4;
        map->value_bytes = map == &ui.seen ? 16384 : 8192;
    }
    const auto stock = ui;
    const auto w = reinterpret_cast<uintptr_t>(&ui);
    check(rt_enable_recipe_maps(w, 2701, 51, false) == RecipeMapStatus::Pending && !prepared, "non-Pre defers without writes");
    const auto singleton = api.singleton;
    api.singleton = [](uintptr_t, KilnStr) -> uintptr_t { return 0; };
    check(rt_enable_recipe_maps(w, 2701, 51, true) == RecipeMapStatus::Pending && !prepared,
          "a client Pre before UI construction defers without touching either header");
    api.singleton = singleton;
    g_ui_recipe_maps_qualified = false;
    check(rt_enable_recipe_maps(w, 2701, 51, true) == RecipeMapStatus::Stock && !prepared, "unqualified client cannot modify live data");
    g_ui_recipe_maps_qualified = true;
    ui.seen.threshold = 2800;
    check(rt_enable_recipe_maps(w, 2701, 51, true) == RecipeMapStatus::Stock && !ui.state.allocator && ui.seen.threshold == 2800,
          "foreign seen header leaves state alone");
    ui = stock;
    for (reject = 1; reject <= 2; ++reject) {
        use_real_limits();
        check(rt_enable_recipe_maps(w, 2701, 51, true) == RecipeMapStatus::Stock && cancelled == 3 - reject &&
                  !std::memcmp(&ui, &stock, sizeof ui), "either live commit refusal restores both headers");
    }
    reject = 0;
    use_real_limits();
    for (unsigned world = 0; world < 2; ++world) {
        ui = stock;
        const unsigned before = prepared;
        bool ready = false;
        for (unsigned added = 1; added <= 100; ++added) {
            if (!ready) ready = rt_enable_recipe_maps(w, 2650 + added, added, true) == RecipeMapStatus::Ready;
            if (added <= 50)
                check(!ready && prepared == before && !std::memcmp(&ui, &stock, sizeof ui),
                      "through 2700 the live pair stays stock");
            else
                check(ready && prepared == before + 2, "the first new ID above 2700 grows both once");
        }
        rt_note_recipe_count(2750, 100, ready);
        check(ui.state.allocator == 4 && ui.seen.allocator == 4 && ui.state.threshold == 4096 &&
                  ui.seen.threshold == 4096 && ui.state.count == 2650 && ui.seen.count == 2650 &&
                  room("recipes.ui.state") == 4096 && room("recipes.ui.seen") == 4096 &&
                  image.mem == original && !hooks_live, "each world's pair grows without code edits or moving buckets");
    }
}

void run() {
    using namespace kc::recipe_room;
    setup();
    const auto original = image.mem;
    boot(&api, 1);
    extra = 512;
    on_ready();
    check(!prepared && !observations, "late inline readiness never writes a constructed table");
    extra = 511;
    on_resources_ready(nullptr);
    check(!prepared && observations == 5 && !hooks_live && !allocations && image.mem == original,
          "512 on startup has no patches, hooks or hand allocation");
    extra = 512;
    extra_workshops = 64;
    unknown = true;
    on_resources_ready(nullptr);
    unknown = false;
    check(image.mem == original && !prepared && !allocations, "unreadable archive leaves startup stock");
    const auto map_site = image.syms.at("content/WorkshopMapInitSite") - SyntheticImage::kBase + 10;
    image.mem.at(map_site) ^= 1;
    on_resources_ready(nullptr);
    image.mem.at(map_site) ^= 1;
    check(!prepared && !allocations && !hooks_live && image.mem == original, "foreign map blocks hand hook and writes");
    for (reject = 1; reject <= 3; ++reject) {
        prepared = committed = cancelled = observations = 0;
        on_resources_ready(nullptr);
        check(prepared == 3 && committed == reject && cancelled == 4 - reject && observations == 5 &&
                  !hooks_live && image.mem == original && rt_admitted_ui_max() == 512,
              "a rejection at any commit restores instructions, hand hook and published capacity");
    }
    served_and_late(original);
    real_limits_accept_every_planned_size(original);
    use_real_limits();
    on_resources_ready(nullptr);
    check(room("recipes.workshops") == 128 && room("recipes.workshop.0") == 578 &&
              room("recipes.ui.state") == 2700 && room("recipes.ui.seen") == 2700,
          "the real service reports the new sizes to mods while leaving UI recipe maps at stock 2,700");
    check(committed == 3 && observations == 2 && hooks_live == 1 && image.mem != original &&
              rt_admitted_ui_max() == 578 && rt_can_grow_workshop_map(), "all three commitments publish together");
    uint8_t ui[0x110 + kStockUiStride + 16]{};
    KilnRegisters r{};
    r.rdi = reinterpret_cast<uintptr_t>(ui);
    hand[g_hook_layout.ui_flag] = 1;
    ui[0x110 + kStockUiStride] = 0xa1;
    on_uru_done(r);
    on_uru_done(r);
    check(ui[0x110 + kStockUiFlag] == 1 && !hand[g_hook_layout.ui_flag] &&
              ui[0x110 + kStockUiStride] == 0xa1, "hand flag belongs to the current UI, totals stay intact");
    ui[0x110 + kStockUiFlag] = 0;
    on_uru_done(r);
    check(ui[0x110 + kStockUiFlag] == 0, "a fresh UI never inherits an old hand flag");
    rt_note_construction_started();
    const auto active = image.mem;
    on_resources_ready(nullptr);
    check(prepared == 3 && image.mem == active && hooks_live == 1, "a second world retains the process layout");
    migration();
}
}  // namespace startup
