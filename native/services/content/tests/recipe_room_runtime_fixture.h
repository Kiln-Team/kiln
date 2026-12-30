// SPDX-License-Identifier: MIT
// Host-only service tables for the startup coordinator. All instructions are data in SyntheticImage.
#define __except(...) catch (...)
#include "../recipe_room_runtime.cpp"
#undef __except
#include "../../../core/src/limits_internal.h"
#include "../../../core/src/services/limits.h"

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
unsigned reject = 0, extra = 0, extra_workshops = 0;
bool unknown = false;
std::string str(KilnStr name) { return {name.ptr, name.len}; }
// Keep differences between synthetic instruction addresses and the host hand buffer in rel32 range.
uintptr_t base() { return reinterpret_cast<uintptr_t>(hand) + 0x10000; }
uintptr_t address(uintptr_t at) { return at - base() + SyntheticImage::kBase; }

void setup() {
    kc::E.reflection = true;
    api.size = sizeof api;
    api.side = []() -> uint32_t { return KILN_SIDE_CLIENT; };
    api.feature = [](KilnStr) { return true; };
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
    for (unsigned i = 1; i <= startup::extra_workshops; ++i) recipes.push_back({i + 100000, i, "pack", false});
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
        const KilnResult rc = engine->prepare(r, out);
        const bool ok = rc == KILN_OK && out->admitted && out->ticket && out->proposed_capacity == r->max_capacity;
        if (!ok)
            std::printf("  %s: rc %d admitted %u proposed %llu of %llu: %s\n", str(r->key).c_str(), int(rc),
                        unsigned(out->admitted), static_cast<unsigned long long>(out->proposed_capacity),
                        static_cast<unsigned long long>(r->max_capacity), out->reason);
        check(ok, "the real limits service reserves exactly the planned size");
        ++prepared;
        return rc;
    };
    limits.commit = [](const KilnLimitCommit* cm, uint64_t* rev) -> KilnResult {
        check(engine->commit(cm, rev) == KILN_OK, "the real limits service accepts the size that was built");
        return ++committed == reject ? KILN_ERR_INVALID_ARGUMENT : KILN_OK;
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

// Each size goes all the way through the real service; the last commit is then refused,
// so the startup code puts the stock tables back and the next size can be tried.
void real_limits_accept_every_planned_size(const std::vector<uint8_t>& original) {
    struct Case { unsigned recipes, workshops, rows; };
    for (const Case c : {Case{512, 0, 2}, {513, 0, 2}, {575, 0, 2}, {1000, 0, 2}, {2047, 0, 2}, {4000, 0, 2},
                         {0, 64, 1}, {0, 95, 1}, {0, 96, 1}, {0, 127, 1}, {0, 128, 1}, {0, 200, 1}, {0, 500, 1},
                         {512, 64, 3}, {1000, 128, 3}, {2000, 300, 3}}) {
        extra = c.recipes;
        extra_workshops = c.workshops;
        use_real_limits();
        reject = c.rows;
        on_resources_ready(nullptr);
        if (prepared != c.rows || committed != c.rows)
            std::printf("  %u recipes, %u workshops: %u reserved, %u committed\n", c.recipes, c.workshops, prepared,
                        committed);
        check(prepared == c.rows && committed == c.rows, "every table that must grow is reserved and committed");
        check(!hooks_live && image.mem == original && rt_admitted_ui_max() == 512,
              "a late refusal restores the stock tables");
        // A table with more in it than the stock size has no room to offer (0), never the size that was taken back.
        const uint64_t map_room = room("recipes.workshops"), list_room = room("recipes.workshop.0");
        if (map_room != (c.workshops < 64 ? 64 : 0) || (c.recipes && list_room != 0))
            std::printf("  %u recipes, %u workshops: map %llu, list %llu\n", c.recipes, c.workshops,
                        static_cast<unsigned long long>(map_room), static_cast<unsigned long long>(list_room));
        check(map_room == (c.workshops < 64 ? 64 : 0) && (!c.recipes || list_room == 0),
              "after the way back the real service offers no room that is not there");
    }
    reject = 0;
    extra = 512;
    extra_workshops = 64;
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
    check(!prepared && observations == 3 && !hooks_live && !allocations && image.mem == original,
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
        check(prepared == 3 && committed == reject && cancelled == 4 - reject && observations == 3 &&
                  !hooks_live && image.mem == original && rt_admitted_ui_max() == 512,
              "a rejection at any commit restores instructions, hand hook and published capacity");
    }
    real_limits_accept_every_planned_size(original);
    use_real_limits();
    on_resources_ready(nullptr);
    check(room("recipes.workshops") == 128 && room("recipes.workshop.0") == 578,
          "the real service reports the new sizes to mods");
    check(committed == 3 && !observations && hooks_live == 1 && image.mem != original &&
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
