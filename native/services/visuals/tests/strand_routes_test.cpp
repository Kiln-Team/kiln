// SPDX-License-Identifier: MIT
// Integration test and big-game measurement of strand route rebuilds (strand_slots.cpp + real kiln.assets store.cpp/registry.cpp).
// No game binary or Wine required.
//   strand_routes_test            correctness suite (ASan+UBSan): ref/blob/icon do not rebuild, resource changes do,
//                                 all source-owner cases match between direct resource_owner and JSON registry_entry
//   strand_routes_test --bench    big-game timing measurement (300 routed models, 5,000 refs, 3,000 blobs); never fails on speed
#undef NDEBUG
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../../assets/assets.h"
#include "../../assets/blob_hash.h"
#include "../../assets/container_disk.h"
#include "../../assets/kiln_assets_internal.h"
#include "../../assets/registry.h"
#include "../../assets/tests/texture_types_fixture.h"
#include "../../vfx/cook/contenthash.h"
#include "body_places.h"
#include "body_places_core.h"
#include "bone_layer.h"
#include "game_functions/rules.g.h"
#include "game_functions/visuals.g.h"
#include "kiln_api.h"
#include "model_ref.h"
#include "nlohmann/json.hpp"
#include "own_pose.h"
#include "own_pose_core.h"
#include "seh.h"
#include "services/kiln_assets.h"
#include "services/kiln_caps.h"
#include "services/kiln_client.h"
#include "services/kiln_gate_functions.h"
#include "services/kiln_hooks.h"
#include "services/kiln_own_bones.h"
#include "services/kiln_types.h"
#include "services/kiln_world.h"
#include "strand_file_core.h"
#include "strand_slots.h"
#include "strand_slots_core.h"

// ---- Real kiln.assets store.cpp game-side stubs (narrow seam, matching test_store.cpp) ----
namespace ka {
std::atomic<uintptr_t> g_S{0};
struct GameRes {
    uint32_t handle = 0;
    std::string bytes;
};
std::unordered_map<Key, GameRes, KeyHash> g_game_res;
std::map<KilnOwner, OwnerNameRec> g_owner_map;

void report_resource_omission(const ResourceOmission&) {}
void catalog_read_acquired() {}
void cleanup_worker_started() {}
bool resources_on() { return true; }
bool content_hooks_on() { return true; }
bool content_reads_visible() { return true; }
GameIndex game_index_keys(std::vector<HashK>* out, size_t, uint64_t* total, std::string* why) {
    out->clear();
    *total = 0;
    *why = "fake";
    return GameIndex::not_ready;
}
bool content_on() {
    auto* file = disk::active().load();
    return file && file->queue() == disk::Queue::Live;
}
bool ui_on() { return true; }
int ioring_decided() { return 1; }
void ioring_note_files(KilnOwner, const std::string&, bool) {}
uint32_t game_handle(uintptr_t S, const Key& k) {
    if (!S) return 0;
    const auto it = g_game_res.find(k);
    return it == g_game_res.end() ? 0 : it->second.handle;
}
bool game_data(uintptr_t S, uint32_t handle, DataSpan* out) {
    if (!S) return false;
    for (const auto& [k, r] : g_game_res) {
        if (r.handle == handle) {
            *out = {reinterpret_cast<const uint8_t*>(r.bytes.data()), r.bytes.size(), 0};
            return true;
        }
    }
    return false;
}
bool game_type_list(uintptr_t S, uint32_t type, const uint8_t** keys, uint64_t* count) {
    thread_local std::vector<uint8_t> raw;
    raw.clear();
    if (S) {
        for (const auto& [k, r] : g_game_res) {
            (void)r;
            if (k.type != type) continue;
            const size_t at = raw.size();
            raw.resize(at + 32, 0);
            std::memcpy(raw.data() + at, &k, sizeof k);
        }
    }
    *keys = raw.data();
    *count = raw.size() / 32;
    return S != 0;
}
bool game_vfx_keys(uintptr_t S, std::vector<Key>* out) {
    out->clear();
    return S != 0;
}
bool game_copy(void* out, const void* game, size_t n) {
    std::memcpy(out, game, n);
    return true;
}
bool game_blob_find(const HashK&, GameBlob*, bool) { return false; }
std::string game_container_path(uint16_t) { return {}; }
void flush_pending_textures() {}
Rgba resize(const Rgba& s, uint32_t, uint32_t) { return s; }

static OwnerNameRec owner_lookup(KilnOwner o) {
    const auto it = g_owner_map.find(o);
    return it == g_owner_map.end() ? OwnerNameRec{} : it->second;
}
}  // namespace ka

// ---- Stubs for non-linked visuals sibling TUs ----
namespace kvis::seh {
bool copy_in(uintptr_t addr, void* dst, size_t n) {
    if (!addr) return false;
    std::memcpy(dst, reinterpret_cast<const void*>(addr), n);
    return true;
}
bool copy_out(uintptr_t addr, const void* src, size_t n) {
    if (!addr) return false;
    std::memcpy(reinterpret_cast<void*>(addr), src, n);
    return true;
}
bool run_guarded(void (*fn)(void*), void* ctx, Fault* fault) {
    try {
        fn(ctx);
        return true;
    } catch (...) {
        if (fault) *fault = {0xc0000005u, 0};
        return false;
    }
}
}  // namespace kvis::seh

static const kop::StrandHooks* g_kop_hooks = nullptr;
static const kpl::StrandHooks* g_kpl_hooks = nullptr;

namespace kop {
void set_strand_hooks(const StrandHooks* hooks) { g_kop_hooks = hooks; }
void wake_stage() {}
bool stage_healthy() { return true; }
bool available() { return true; }
bool is_strand_set(uint32_t) { return false; }
void build_for_entity(uint32_t, const Set&, const Joint*, const Joint*, int64_t, std::vector<Joint>&) {}
bool copy_player_parents(uint16_t out[102]) {
    out[0] = 0xffffu;
    for (uint32_t i = 1; i < 102; ++i) out[i] = static_cast<uint16_t>(i - 1);
    return true;
}
std::vector<ShapeRow> shapes_of(uint32_t, uint32_t) { return {}; }
float spring_strength(uint32_t) { return 1; }
uint32_t spring_tunings(uint32_t, uint32_t known, std::vector<TuningRow>&) { return known; }
}  // namespace kop

namespace kpl {
void set_strand_hooks(const StrandHooks* hooks) { g_kpl_hooks = hooks; }
void wake_stage() {}
bool stage_healthy() { return true; }
bool layout_resolved() { return true; }
bool has_last_models() { return true; }
bool may_restore_slot(uint64_t, uint32_t, uint32_t, uint32_t) { return true; }
}  // namespace kpl

namespace kbl {
bool entity_thickness(uint32_t, float[102]) { return false; }
bool entity_sizes(uint32_t, Sizes*) { return false; }
void publish_pose_thickness(uint32_t, uintptr_t, uint32_t, const uint16_t*, const uint8_t*, std::shared_ptr<const void>, uint64_t) {}
void withdraw_pose_thickness(uint32_t, const void*) {}
}  // namespace kbl

static kop::Uuid g_skel_guid{};
namespace kmr {
KilnResult skeleton(const uint8_t[16], Skeleton* out) {
    std::memcpy(out->guid, g_skel_guid.data(), 16);
    out->joints = 104;
    return KILN_OK;
}
}  // namespace kmr

namespace {

int g_checks = 0;
int g_fails = 0;
#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            ++g_fails;                                                                   \
        }                                                                                \
    } while (0)

constexpr uint32_t kRenderModelType = 0x177394c7u;
constexpr KilnOwner kAssetsOwner = 1;
constexpr KilnOwner kVisualsOwner = 7;
constexpr KilnOwner kStrandModOwner = 101;
constexpr KilnOwner kOtherModOwner = 102;
constexpr KilnOwner kAbilitiesOwner = 103;
constexpr KilnOwner kVfxOwner = 104;
constexpr KilnOwner kGen0ModOwner = 105;
constexpr KilnOwner kAnonOwner = 106;
constexpr KilnOwner kSpoofVisualsOwner = 107;
constexpr KilnOwner kLongModOwner = 108;

void dummy_fn() {}

KilnApi g_fake_api{};
KilnCapsApi g_caps{};
KilnWorldApi g_world{};
KilnClientApi g_fake_client{};
KilnAssetsApi g_assets{};
KilnAssetsInternalApi g_assets_in{};
KilnHooksApi g_hooks{};

struct PreSub {
    KilnHandle handle = 0;
    KilnTickFn fn = nullptr;
    void* user = nullptr;
};
std::vector<PreSub> g_pre_subs;
std::vector<std::pair<KilnTaskFn, void*>> g_posted;
KilnHandle g_next_h = 1;

uint64_t g_registry_entry_calls = 0;
uint64_t g_resource_owner_calls = 0;

void flush_posted() {
    for (int i = 0; i < 4 && !g_posted.empty(); ++i) {
        auto batch = std::exchange(g_posted, {});
        for (auto& [fn, u] : batch) fn(u);
    }
}

void fire_pre(uint64_t step) {
    KilnTickInfo ti{};
    ti.size = sizeof ti;
    ti.world_kind = KILN_WORLD_CLIENT;
    ti.step = step;
    for (const PreSub p : std::vector<PreSub>(g_pre_subs)) p.fn(&ti, p.user);
    flush_posted();
}

kop::Uuid make_guid(uint32_t group, uint32_t index) {
    kop::Uuid u{};
    std::memcpy(u.data(), &group, 4);
    std::memcpy(u.data() + 4, &index, 4);
    u[8] = 0x80;
    u[15] = 0x42;
    return u;
}

ka::Key model_key(const kop::Uuid& u) {
    ka::Key k{};
    std::memcpy(k.g, u.data(), 16);
    k.type = kRenderModelType;
    k.part = 0;
    return k;
}

KilnAssetKey asset_key(const kop::Uuid& u) {
    KilnAssetKey k{};
    std::memcpy(k.guid, u.data(), 16);
    k.type = kRenderModelType;
    k.part = 0;
    return k;
}

std::string str_of(KilnStr s) { return s.ptr && s.len ? std::string(s.ptr, s.len) : std::string(); }

KilnResult KILN_CALL t_registry_entry(const KilnAssetKey* key, char* out, size_t cap, size_t* out_len) {
    ++g_registry_entry_calls;
    if (!key || (!out && cap)) return KILN_ERR_INVALID_ARGUMENT;
    const std::string j = ka::store_registry_entry(*key);
    if (out_len) *out_len = j.size();
    if (j.empty()) return KILN_ERR_NOT_FOUND;
    if (cap < j.size() + 1) return KILN_ERR_BUFFER_TOO_SMALL;
    std::memcpy(out, j.c_str(), j.size() + 1);
    return KILN_OK;
}

KilnResult KILN_CALL t_resource_owner(KilnOwner bypass_owner, const KilnAssetKey* key, uint32_t* out_kind,
                                      char* mod_out, size_t mod_cap, size_t* out_len) {
    ++g_resource_owner_calls;
    if (!key || !out_kind || (!mod_out && mod_cap)) return KILN_ERR_INVALID_ARGUMENT;
    uint32_t kind = KILN_ASSETS_OWNER_UNKNOWN;
    std::string mod;
    const KilnResult rc = ka::store_resource_owner(bypass_owner, *key, &kind, &mod);
    if (rc != KILN_OK) return rc;
    *out_kind = kind;
    if (kind != KILN_ASSETS_OWNER_MOD) {
        if (out_len) *out_len = 0;
        if (mod_out && mod_cap) mod_out[0] = '\0';
        return KILN_OK;
    }
    if (out_len) *out_len = mod.size();
    if (mod_cap < mod.size() + 1) return KILN_ERR_BUFFER_TOO_SMALL;
    std::memcpy(mod_out, mod.c_str(), mod.size() + 1);
    return KILN_OK;
}

std::string g_long_mod_name;

void setup_all() {
    g_skel_guid = make_guid(0x55555555u, 1u);
    g_long_mod_name = "longmod-" + std::string(160, 'x');

    g_hooks.header = {sizeof g_hooks, KILN_HOOKS_VERSION};
    g_hooks.subscribe_owner_retiring = [](KilnOwner, KilnOwnerRetiringFn, void*, KilnHandle* h) -> KilnResult {
        if (h) *h = 1;
        return KILN_OK;
    };

    g_caps.header = {sizeof g_caps, KILN_CAPS_VERSION};
    g_caps.report = [](KilnOwner, KilnStr, uint32_t, uint32_t, KilnStr) -> KilnResult { return KILN_OK; };

    g_world.header = {sizeof g_world, KILN_WORLD_VERSION};
    g_world.game_world_session = [](uint32_t) -> uint64_t { return 1; };
    g_world.game_program_wrap = [](KilnOwner, uint32_t, int32_t, int32_t, int32_t, KilnWrapStageFn, void*, KilnHandle* out) -> KilnResult {
        if (out) *out = g_next_h++;
        return KILN_OK;
    };
    g_world.game_program_unwrap = [](KilnHandle) -> KilnResult { return KILN_OK; };
    g_world.game_wrap_info = [](KilnHandle, KilnGameWrapInfo*) -> KilnResult { return KILN_ERR_NOT_FOUND; };

    g_fake_client.header = {sizeof g_fake_client, KILN_CLIENT_VERSION};
    g_fake_client.state = [](KilnClientState* st) -> KilnResult {
        st->side = KILN_SIDE_CLIENT;
        st->flags = KILN_CLIENT_LOCAL_PLAYER;
        st->local_player = 42;
        return KILN_OK;
    };

    g_assets.header = {sizeof g_assets, KILN_ASSETS_VERSION};
    g_assets.when_resources_ready = [](void(KILN_CALL* fn)(void*), void* u) -> KilnResult {
        if (fn) fn(u);
        return KILN_OK;
    };

    g_assets_in.header = {sizeof g_assets_in, KILN_ASSETS_INTERNAL_VERSION};
    g_assets_in.registry_generation = []() -> uint64_t { return ka::store_registry_generation(); };
    g_assets_in.serves = [](KilnOwner owner, const KilnAssetKey* key) -> uint32_t { return ka::store_serves(owner, key); };
    g_assets_in.registry_entry = &t_registry_entry;
    g_assets_in.resource_generation = []() -> uint64_t { return ka::store_resource_generation(); };
    g_assets_in.resource_owner = &t_resource_owner;

    g_fake_api.abi_version = KILN_ABI_VERSION;
    g_fake_api.size = sizeof g_fake_api;
    g_fake_api.side = []() -> uint32_t { return KILN_SIDE_CLIENT; };
    g_fake_api.on_world_thread = [](uint32_t k) { return k == KILN_WORLD_CLIENT; };
    g_fake_api.log = [](KilnOwner, int32_t, KilnStr) {};
    g_fake_api.service = [](KilnStr key, uint32_t) -> const void* {
        const std::string n = str_of(key);
        if (n == KILN_CAPS_SERVICE) return &g_caps;
        if (n == KILN_WORLD_SERVICE) return &g_world;
        if (n == KILN_ASSETS_SERVICE) return &g_assets;
        if (n == KILN_ASSETS_INTERNAL_SERVICE) return &g_assets_in;
        if (n == KILN_CLIENT_SERVICE) return &g_fake_client;
        if (n == KILN_HOOKS_SERVICE) return &g_hooks;
        if (n == KILN_TYPES_SERVICE) return texture_fixture::api();
        return nullptr;
    };
    g_fake_api.feature = [](KilnStr name) {
        const std::string n = str_of(name);
        return n == "qualified/visuals.strands" || n == "world.lifecycle" ||
               n == "qualified/visuals.body_places_blend" || n == "qualified/visuals.creature_model_loading";
    };
    g_fake_api.symbol = [](KilnStr, uintptr_t* out) -> KilnResult {
        *out = reinterpret_cast<uintptr_t>(&dummy_fn);
        return KILN_OK;
    };
    g_fake_api.constant = [](KilnStr name, int64_t* out) -> KilnResult {
        const std::string n = str_of(name);
        if (n == "body/slot.hair") *out = 1;
        else if (n == "body/slot.beard") *out = 3;
        else *out = 8;
        return KILN_OK;
    };
    g_fake_api.subscribe_world_tick = [](KilnOwner, uint32_t, int32_t, KilnTickFn fn, void* u, KilnHandle* out) -> KilnResult {
        const KilnHandle h = g_next_h++;
        g_pre_subs.push_back({h, fn, u});
        if (out) *out = h;
        return KILN_OK;
    };
    g_fake_api.unsubscribe = [](KilnHandle h) -> KilnResult {
        return std::erase_if(g_pre_subs, [&](const PreSub& p) { return p.handle == h; }) ? KILN_OK : KILN_ERR_NOT_FOUND;
    };
    g_fake_api.post_world = [](KilnOwner, uint32_t, KilnTaskFn fn, void* u) -> KilnResult {
        g_posted.emplace_back(fn, u);
        return KILN_OK;
    };

    ka::g_api = &g_fake_api;
    ka::g_self = kAssetsOwner;
    ka::g_client = true;
    ka::g_owner_map[kVisualsOwner] = {"", "kiln.visuals", 0, true, true, {}};
    ka::g_owner_map[kStrandModOwner] = {"strandmod", "strandmod", 1, true, false, {}};
    ka::g_owner_map[kOtherModOwner] = {"othermod", "othermod", 1, true, false, {}};
    ka::g_owner_map[kAbilitiesOwner] = {"", "kiln.abilities", 0, true, true, {}};
    ka::g_owner_map[kVfxOwner] = {"", "kiln.vfx", 0, true, true, {}};
    ka::g_owner_map[kGen0ModOwner] = {"oldmod", "oldmod", 0, true, false, {}};
    ka::g_owner_map[kAnonOwner] = {"", "gate", 0, true, false, {}};
    ka::g_owner_map[kSpoofVisualsOwner] = {"", "kiln.visuals", 1, true, false, {}};
    ka::g_owner_map[kLongModOwner] = {g_long_mod_name, g_long_mod_name, 1, true, false, {}};
    ka::set_owner_names(&ka::owner_lookup);

    kss::strands_init(&g_fake_api, kVisualsOwner);
    kss::strands_ready(&g_caps, &g_world, true, true);
}

std::shared_ptr<kst::File> make_strand_file(uint32_t set_num, const std::string& name, const std::vector<kst::Route>& routes) {
    auto f = std::make_shared<kst::File>();
    f->has_strands = true;
    f->set.number = set_num;
    f->set.name = name;
    f->set.skeleton = g_skel_guid;
    f->set.parents = {17, 102};
    f->routes = routes;
    return f;
}

// Reference JSON-based owner evaluation matching strand_slots.cpp's legacy query_source_owner.
kss::SourceOwner json_owner_of(const kop::Uuid& src) {
    const KilnAssetKey ak = asset_key(src);
    const std::string j = ka::store_registry_entry(ak);
    if (j.empty()) return {kss::SourceOwnerKind::Game, ""};
    const auto doc = nlohmann::json::parse(j);
    const auto& layers = doc["layers"];
    if (layers.empty()) return {kss::SourceOwnerKind::Game, ""};
    bool have_active = false, our_comp = false;
    uint64_t best_gen = 0;
    std::string best_mod;
    for (const auto& l : layers) {
        const std::string state = l.value("state", std::string());
        if (state.starts_with("refused: ") || state.starts_with("skipped: ")) continue;
        if (!state.empty() && state != "beneath" && state != "pending") return {};
        const std::string who = l.value("who", std::string());
        const std::string mod = l.value("mod", std::string());
        if (mod.empty() && who == "kiln.visuals" && l.value("served", false) &&
            l.value("via", std::string()) == "resource" && ka::store_serves(kVisualsOwner, &ak)) {
            our_comp = true;
            continue;
        }
        const uint64_t gen = l.value("generation", uint64_t{0});
        if (!have_active || gen >= best_gen) {
            have_active = true;
            best_gen = gen;
            best_mod = mod;
        }
    }
    if (have_active) return best_mod.empty() ? kss::SourceOwner{} : kss::SourceOwner{kss::SourceOwnerKind::Mod, best_mod};
    if (our_comp && doc.value("game", false)) return {kss::SourceOwnerKind::Game, ""};
    return {};
}

kss::SourceOwner direct_owner_of(const kop::Uuid& src) {
    const KilnAssetKey ak = asset_key(src);
    uint32_t kind = KILN_ASSETS_OWNER_UNKNOWN;
    std::string mod;
    const KilnResult rc = ka::store_resource_owner(kVisualsOwner, ak, &kind, &mod);
    CHECK(rc == KILN_OK);
    if (kind == KILN_ASSETS_OWNER_GAME) return {kss::SourceOwnerKind::Game, ""};
    if (kind == KILN_ASSETS_OWNER_MOD) return {kss::SourceOwnerKind::Mod, mod};
    return {kss::SourceOwnerKind::Unknown, ""};
}

void check_owner_parity(const kop::Uuid& src, kss::SourceOwnerKind want_kind, const std::string& want_mod = "") {
    const kss::SourceOwner d = direct_owner_of(src);
    const kss::SourceOwner j = json_owner_of(src);
    CHECK(d.kind == want_kind && d.mod == want_mod);
    CHECK(j.kind == d.kind && j.mod == d.mod);
}

void compose_visuals(const kop::Uuid& src, const char* bytes) {
    const KilnAssetKey ak = asset_key(src);
    char buf[64];
    size_t len = 0;
    (void)ka::op_resource_read(&ak, buf, sizeof buf, &len);
    ka::store_composed_by(&ak, KilnStr{"regions-mod", 11}, KILN_ASSETS_AGAIN_NEXT_START);
    CHECK(ka::op_resource_put(kVisualsOwner, &ak, bytes, std::strlen(bytes),
                              KILN_ASSET_PUT_OVERRIDE | KILN_ASSET_PUT_GAME_LAYOUT) == KILN_OK);
}

bool route_present(const kop::Uuid& src) {
    const auto snap = kss::route_snapshot();
    return snap && snap->find(kpl::Guid::of(src.data())) != nullptr;
}

double ms_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

int run_tests() {
    setup_all();

    // 1) Pre-resources-ready pending layers: mod layer -> Mod, kiln.visuals pending layer -> Unknown (not served yet).
    const kop::Uuid m_pending_mod = make_guid(0x11110001u, 1);
    const kop::Uuid m_pending_vis = make_guid(0x11110001u, 2);
    ka::g_game_res[model_key(m_pending_mod)] = {101, "G-P1"};
    ka::g_game_res[model_key(m_pending_vis)] = {102, "G-P2"};
    {
        const KilnAssetKey ak = asset_key(m_pending_mod);
        ka::RegScope sc({"resource", "manifest", "file:p1.rm", "strandmod", "", ""});
        CHECK(ka::op_resource_put(kStrandModOwner, &ak, "P1", 2, KILN_ASSET_PUT_OVERRIDE) == KILN_OK);
    }
    {
        const KilnAssetKey ak = asset_key(m_pending_vis);
        CHECK(ka::op_resource_put(kVisualsOwner, &ak, "PV", 2, KILN_ASSET_PUT_OVERRIDE | KILN_ASSET_PUT_GAME_LAYOUT) == KILN_OK);
    }
    check_owner_parity(m_pending_mod, kss::SourceOwnerKind::Mod, "strandmod");
    check_owner_parity(m_pending_vis, kss::SourceOwnerKind::Unknown);

    // Bring up the resource system: pending layers bind and become served.
    const uint64_t res_gen_before_ready = ka::store_resource_generation();
    ka::g_S.store(1);
    ka::on_resource_system_ready(1);
    CHECK(ka::store_resource_generation() > res_gen_before_ready);
    check_owner_parity(m_pending_mod, kss::SourceOwnerKind::Mod, "strandmod");
    check_owner_parity(m_pending_vis, kss::SourceOwnerKind::Game);

    // 2) Exercise all source-owner cases and verify direct resource_owner == legacy JSON registry_entry.
    const kop::Uuid m_game = make_guid(0x11110002u, 1);
    const kop::Uuid m_mod_strand = make_guid(0x11110002u, 2);
    const kop::Uuid m_mod_other = make_guid(0x11110002u, 3);
    const kop::Uuid m_new_mod = make_guid(0x11110002u, 4);
    const kop::Uuid m_two_mods_gen = make_guid(0x11110002u, 5);
    const kop::Uuid m_comp_game = make_guid(0x11110002u, 6);
    const kop::Uuid m_comp_other = make_guid(0x11110002u, 7);
    const kop::Uuid m_comp_strand = make_guid(0x11110002u, 8);
    const kop::Uuid m_comp_nongame = make_guid(0x11110002u, 9);
    const kop::Uuid m_spoof_vis = make_guid(0x11110002u, 10);
    const kop::Uuid m_anon = make_guid(0x11110002u, 11);
    const kop::Uuid m_pinned_vis = make_guid(0x11110002u, 12);
    const kop::Uuid m_skipped_only = make_guid(0x11110002u, 13);
    const kop::Uuid m_skipped_plus_mod = make_guid(0x11110002u, 14);
    const kop::Uuid m_skipped_plus_comp = make_guid(0x11110002u, 15);
    const kop::Uuid m_rejected = make_guid(0x11110002u, 16);
    const kop::Uuid m_long_mod = make_guid(0x11110002u, 17);
    const kop::Uuid m_ref_only = make_guid(0x11110002u, 18);
    const kop::Uuid m_over_new = make_guid(0x11110002u, 19);

    uint32_t next_h = 200;
    for (const kop::Uuid* g : {&m_game, &m_mod_strand, &m_mod_other, &m_two_mods_gen, &m_comp_game, &m_comp_other,
                               &m_comp_strand, &m_spoof_vis, &m_anon, &m_pinned_vis, &m_skipped_only, &m_skipped_plus_mod,
                               &m_skipped_plus_comp, &m_rejected, &m_long_mod, &m_ref_only}) {
        ka::g_game_res[model_key(*g)] = {next_h++, "GAME"};
    }

    auto put_over = [](KilnOwner o, const kop::Uuid& g, const char* mod, const char* bytes) {
        const KilnAssetKey ak = asset_key(g);
        ka::RegScope sc({"resource", "manifest", "file:m.rm", mod, "", ""});
        CHECK(ka::op_resource_put(o, &ak, bytes, std::strlen(bytes), KILN_ASSET_PUT_OVERRIDE) == KILN_OK);
    };

    put_over(kStrandModOwner, m_mod_strand, "strandmod", "SM");
    put_over(kOtherModOwner, m_mod_other, "othermod", "OM");
    {
        const KilnAssetKey ak = asset_key(m_new_mod);
        ka::RegScope sc({"resource", "manifest", "file:new.rm", "strandmod", "", ""});
        CHECK(ka::op_resource_put(kStrandModOwner, &ak, "NEW", 3, KILN_ASSET_PUT_NEW) == KILN_OK);
    }
    // gen-1 strandmod registered BEFORE gen-0 oldmod -> gen-1 wins!
    put_over(kStrandModOwner, m_two_mods_gen, "strandmod", "G1");
    put_over(kGen0ModOwner, m_two_mods_gen, "oldmod", "G0");
    compose_visuals(m_comp_game, "CG");
    put_over(kOtherModOwner, m_comp_other, "othermod", "CO");
    compose_visuals(m_comp_other, "CO+V");
    put_over(kStrandModOwner, m_comp_strand, "strandmod", "CS");
    compose_visuals(m_comp_strand, "CS+V");
    {
        const KilnAssetKey ak = asset_key(m_comp_nongame);
        CHECK(ka::op_resource_put(kVisualsOwner, &ak, "NG", 2, KILN_ASSET_PUT_NEW) == KILN_OK);
    }
    put_over(kSpoofVisualsOwner, m_spoof_vis, "", "SP");
    put_over(kAnonOwner, m_anon, "", "AN");
    {
        const KilnAssetKey ak = asset_key(m_pinned_vis);
        char buf[32];
        size_t len = 0;
        (void)ka::op_resource_read(&ak, buf, sizeof buf, &len);
        CHECK(ka::op_resource_put(kVisualsOwner, &ak, "PV", 2, KILN_ASSET_PUT_OVERRIDE | KILN_ASSET_PUT_PIN) == KILN_OK);
    }
    {
        const KilnAssetKey ak = asset_key(m_skipped_only);
        CHECK(ka::op_resource_put(kOtherModOwner, &ak, "SK", 2, KILN_ASSET_PUT_NEW) == KILN_OK);
    }
    {
        const KilnAssetKey ak = asset_key(m_skipped_plus_mod);
        CHECK(ka::op_resource_put(kOtherModOwner, &ak, "SK", 2, KILN_ASSET_PUT_NEW) == KILN_OK);
        put_over(kStrandModOwner, m_skipped_plus_mod, "strandmod", "SM2");
    }
    {
        // an override of a resource another mod makes stands above it, also when it came first
        put_over(kStrandModOwner, m_over_new, "strandmod", "OV");
        const KilnAssetKey ak = asset_key(m_over_new);
        ka::RegScope sc({"resource", "manifest", "file:made.rm", "othermod", "", ""});
        CHECK(ka::op_resource_put(kOtherModOwner, &ak, "MADE", 4, KILN_ASSET_PUT_NEW) == KILN_OK);
    }
    {
        const KilnAssetKey ak = asset_key(m_skipped_plus_comp);
        CHECK(ka::op_resource_put(kOtherModOwner, &ak, "SK", 2, KILN_ASSET_PUT_NEW) == KILN_OK);
        compose_visuals(m_skipped_plus_comp, "SC+V");
    }
    {
        const KilnAssetKey ak = asset_key(m_rejected);
        put_over(kOtherModOwner, m_rejected, "othermod", "RJ");
        CHECK(ka::store_reject_resource_layer(kVisualsOwner, &ak, "bad pose") == KILN_OK);
    }
    put_over(kLongModOwner, m_long_mod, g_long_mod_name.c_str(), "LM");
    {
        const std::string target_id = ka::reg::resource_id("game", kRenderModelType, m_ref_only.data(), 0, false);
        const std::string doc = R"({"id":"bigpack:vfx/uses_model","kind":"vfx","asset":")" + target_id +
                                R"(","mod":"bigpack","state":"registered"})";
        CHECK(ka::op_ref_declare(kVfxOwner, KilnStr{doc.data(), doc.size()}) == KILN_OK);
    }

    check_owner_parity(m_game, kss::SourceOwnerKind::Game);
    check_owner_parity(m_mod_strand, kss::SourceOwnerKind::Mod, "strandmod");
    check_owner_parity(m_mod_other, kss::SourceOwnerKind::Mod, "othermod");
    check_owner_parity(m_new_mod, kss::SourceOwnerKind::Mod, "strandmod");
    check_owner_parity(m_two_mods_gen, kss::SourceOwnerKind::Mod, "strandmod");
    check_owner_parity(m_comp_game, kss::SourceOwnerKind::Game);
    check_owner_parity(m_comp_other, kss::SourceOwnerKind::Mod, "othermod");
    check_owner_parity(m_comp_strand, kss::SourceOwnerKind::Mod, "strandmod");
    check_owner_parity(m_comp_nongame, kss::SourceOwnerKind::Unknown);
    check_owner_parity(m_spoof_vis, kss::SourceOwnerKind::Unknown);
    check_owner_parity(m_anon, kss::SourceOwnerKind::Unknown);
    check_owner_parity(m_pinned_vis, kss::SourceOwnerKind::Unknown);
    check_owner_parity(m_skipped_only, kss::SourceOwnerKind::Unknown);
    check_owner_parity(m_skipped_plus_mod, kss::SourceOwnerKind::Mod, "strandmod");
    check_owner_parity(m_skipped_plus_comp, kss::SourceOwnerKind::Game);
    check_owner_parity(m_rejected, kss::SourceOwnerKind::Unknown);
    check_owner_parity(m_long_mod, kss::SourceOwnerKind::Mod, g_long_mod_name);
    check_owner_parity(m_ref_only, kss::SourceOwnerKind::Game);
    check_owner_parity(m_over_new, kss::SourceOwnerKind::Mod, "strandmod");

    // 3) Wire strand sets for all cases and verify route_snapshot + rebuild triggering.
    std::vector<kst::Route> strand_routes;
    uint32_t ci = 1;
    for (const kop::Uuid* g : {&m_game, &m_mod_strand, &m_mod_other, &m_new_mod, &m_two_mods_gen, &m_comp_game, &m_comp_other,
                               &m_comp_strand, &m_comp_nongame, &m_spoof_vis, &m_anon, &m_pinned_vis, &m_skipped_only,
                               &m_skipped_plus_mod, &m_skipped_plus_comp, &m_rejected, &m_ref_only}) {
        strand_routes.push_back({*g, make_guid(0x22220001u, ci++)});
    }
    const std::vector<kst::Route> long_routes = {{m_long_mod, make_guid(0x22220002u, 1)}};

    g_resource_owner_calls = 0;
    g_registry_entry_calls = 0;
    g_kop_hooks->on_sets(kStrandModOwner, {make_strand_file(1, "strandmod:hair", strand_routes)});
    g_kop_hooks->on_sets(kLongModOwner, {make_strand_file(2, g_long_mod_name + ":hair", long_routes)});
    flush_posted();
    uint64_t step = 1;
    fire_pre(step++);
    CHECK(g_resource_owner_calls > 0);
    CHECK(g_registry_entry_calls == 0);  // direct path used, zero JSON calls!

    CHECK(route_present(m_game));
    CHECK(route_present(m_mod_strand));
    CHECK(!route_present(m_mod_other));
    CHECK(route_present(m_new_mod));
    CHECK(route_present(m_two_mods_gen));
    CHECK(route_present(m_comp_game));
    CHECK(!route_present(m_comp_other));
    CHECK(route_present(m_comp_strand));
    CHECK(!route_present(m_comp_nongame));
    CHECK(!route_present(m_spoof_vis));
    CHECK(!route_present(m_anon));
    CHECK(!route_present(m_pinned_vis));
    CHECK(!route_present(m_skipped_only));
    CHECK(route_present(m_skipped_plus_mod));
    CHECK(route_present(m_skipped_plus_comp));
    CHECK(!route_present(m_rejected));
    CHECK(route_present(m_ref_only));
    CHECK(route_present(m_long_mod));  // >128-byte mod id retry succeeded!

    // 4) Unrelated reference declare/remove, blob add/override/remove, icon register/remove MUST NOT start a rebuild!
    g_resource_owner_calls = 0;
    g_registry_entry_calls = 0;
    const uint64_t reg0 = ka::store_registry_generation();
    const uint64_t res0 = ka::store_resource_generation();

    const std::string prog_ref =
        R"({"id":"kiln:impactProgram/code/11111111-2222-4333-8444-555555555555","kind":"impactProgram","mod":"kiln","source":"code","state":"registered"})";
    CHECK(ka::op_ref_declare(kAbilitiesOwner, KilnStr{prog_ref.data(), prog_ref.size()}) == KILN_OK);
    CHECK(ka::store_registry_generation() > reg0);
    CHECK(ka::store_resource_generation() == res0);
    fire_pre(step++);
    kss::refresh_routes_if_dirty();
    CHECK(g_resource_owner_calls == 0 && g_registry_entry_calls == 0);

    const std::string prog_id = "kiln:impactProgram/code/11111111-2222-4333-8444-555555555555";
    CHECK(ka::op_ref_remove(kAbilitiesOwner, KilnStr{prog_id.data(), prog_id.size()}) == KILN_OK);
    CHECK(ka::store_resource_generation() == res0);
    fire_pre(step++);
    kss::refresh_routes_if_dirty();
    CHECK(g_resource_owner_calls == 0 && g_registry_entry_calls == 0);

    KilnContentHash bh{};
    const uint8_t bdata[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(ka::op_blob_add(kOtherModOwner, bdata, sizeof bdata, &bh) == KILN_OK);
    CHECK(ka::op_blob_override(kOtherModOwner, &bh, "OVERRIDE", 8) == KILN_OK);
    CHECK(ka::op_blob_remove(kOtherModOwner, &bh) == KILN_OK);
    CHECK(ka::store_resource_generation() == res0);
    fire_pre(step++);
    kss::refresh_routes_if_dirty();
    CHECK(g_resource_owner_calls == 0 && g_registry_entry_calls == 0);

    const kop::Uuid icon_guid = make_guid(0x99990001u, 1);
    const ka::Rgba img{1, 1, {255, 255, 255, 255}};
    CHECK(ka::op_icon_register(kOtherModOwner, icon_guid.data(), img) == KILN_OK);
    CHECK(ka::store_resource_generation() == res0);
    fire_pre(step++);
    kss::refresh_routes_if_dirty();
    CHECK(g_resource_owner_calls == 0 && g_registry_entry_calls == 0);

    CHECK(ka::op_icon_remove(kOtherModOwner, icon_guid.data()) == KILN_OK);
    CHECK(ka::store_resource_generation() == res0);
    fire_pre(step++);
    kss::refresh_routes_if_dirty();
    CHECK(g_resource_owner_calls == 0 && g_registry_entry_calls == 0);

    // 5) Replacing or removing a source model DOES start a rebuild and yields the right route!
    g_resource_owner_calls = 0;
    put_over(kOtherModOwner, m_game, "othermod", "REPLACED");
    CHECK(ka::store_resource_generation() > res0);
    fire_pre(step++);
    CHECK(g_resource_owner_calls > 0 && g_registry_entry_calls == 0);
    CHECK(!route_present(m_game));  // othermod replaced game model -> rest model shown!

    // Removing othermod's replacement rebuilds via refresh_routes_if_dirty (figure preview path) and restores the route!
    g_resource_owner_calls = 0;
    const KilnAssetKey ak_game = asset_key(m_game);
    CHECK(ka::op_resource_remove(kOtherModOwner, &ak_game) == KILN_OK);
    kss::refresh_routes_if_dirty();
    CHECK(g_resource_owner_calls > 0);
    CHECK(route_present(m_game));

    // Next Pre tick after refresh_routes_if_dirty sees the updated generation and does NOT rebuild again.
    g_resource_owner_calls = 0;
    fire_pre(step++);
    CHECK(g_resource_owner_calls == 0);

    // Replacing m_mod_other by reverting othermod restores m_mod_other's route (vanilla game model again)!
    g_resource_owner_calls = 0;
    ka::op_revert_owner(kOtherModOwner);
    fire_pre(step++);
    CHECK(g_resource_owner_calls > 0);
    CHECK(route_present(m_mod_other));

    // 6) Verify JSON fallback path matches direct route snapshot identically!
    const auto direct_snap = kss::route_snapshot();
    g_assets_in.resource_owner = nullptr;
    g_registry_entry_calls = 0;
    put_over(kOtherModOwner, m_game, "othermod", "FALLBACK");
    fire_pre(step++);
    CHECK(g_registry_entry_calls > 0);
    CHECK(!route_present(m_game));
    CHECK(ka::op_resource_remove(kOtherModOwner, &ak_game) == KILN_OK);
    fire_pre(step++);
    const auto fallback_snap = kss::route_snapshot();
    CHECK(direct_snap && fallback_snap && direct_snap->routes.size() == fallback_snap->routes.size());
    if (direct_snap && fallback_snap && direct_snap->routes.size() == fallback_snap->routes.size()) {
        for (size_t i = 0; i < direct_snap->routes.size(); ++i) {
            CHECK(direct_snap->routes[i].source == fallback_snap->routes[i].source);
            CHECK(direct_snap->routes[i].companion == fallback_snap->routes[i].companion);
            CHECK(direct_snap->routes[i].mod == fallback_snap->routes[i].mod);
        }
    }

    kss::strands_unload();
    if (g_fails) {
        std::fprintf(stderr, "strand_routes_test: %d failure(s) out of %d checks\n", g_fails, g_checks);
        return 1;
    }
    std::printf("strand_routes_test: PASS (%d checks)\n", g_checks);
    return 0;
}

int run_bench() {
    setup_all();

    // Big game setup: 300 models with strand routes, 5,000 references, 3,000 blobs.
    constexpr uint32_t kModels = 300;
    constexpr uint32_t kRefs = 5000;
    constexpr uint32_t kBlobs = 3000;

    std::vector<kop::Uuid> sources;
    sources.reserve(kModels);
    std::vector<kst::Route> routes;
    routes.reserve(kModels);

    uint32_t next_handle = 1000;
    for (uint32_t i = 0; i < kModels; ++i) {
        const kop::Uuid src = make_guid(0x10000001u, i + 1);
        const kop::Uuid comp = make_guid(0x20000001u, i + 1);
        sources.push_back(src);
        routes.push_back({src, comp});
        ka::g_game_res[model_key(src)] = {next_handle++, "GAME-MODEL"};
    }

    ka::g_S.store(1);
    ka::on_resource_system_ready(1);

    const char payload[] = "MODEL-BYTES";
    for (uint32_t i = 180; i < 240; ++i) {
        const KilnAssetKey ak = asset_key(sources[i]);
        ka::RegScope sc({"resource", "manifest", "file:hair.rm", "strandmod", "", ""});
        (void)ka::op_resource_put(kStrandModOwner, &ak, payload, sizeof payload, KILN_ASSET_PUT_OVERRIDE);
    }
    for (uint32_t i = 240; i < 270; ++i) {
        const KilnAssetKey ak = asset_key(sources[i]);
        char buf[64];
        size_t len = 0;
        (void)ka::op_resource_read(&ak, buf, sizeof buf, &len);
        ka::store_composed_by(&ak, KilnStr{"regions-mod", 11}, KILN_ASSETS_AGAIN_NEXT_START);
        (void)ka::op_resource_put(kVisualsOwner, &ak, payload, sizeof payload,
                                  KILN_ASSET_PUT_OVERRIDE | KILN_ASSET_PUT_GAME_LAYOUT);
    }
    for (uint32_t i = 270; i < 290; ++i) {
        const KilnAssetKey ak = asset_key(sources[i]);
        ka::RegScope sc({"resource", "manifest", "file:other.rm", "othermod", "", ""});
        (void)ka::op_resource_put(kOtherModOwner, &ak, payload, sizeof payload, KILN_ASSET_PUT_OVERRIDE);
    }
    for (uint32_t i = 290; i < 300; ++i) {
        const KilnAssetKey ak = asset_key(sources[i]);
        ka::RegScope sc({"resource", "manifest", "file:bad.rm", "othermod", "", ""});
        (void)ka::op_resource_put(kOtherModOwner, &ak, payload, sizeof payload, KILN_ASSET_PUT_NEW);
    }

    for (uint32_t i = 0; i < kBlobs; ++i) {
        uint8_t blob_bytes[16]{};
        std::memcpy(blob_bytes, &i, 4);
        blob_bytes[4] = 0xAB;
        KilnContentHash h{};
        if (i < 500) {
            const kop::Uuid tex = make_guid(0x30000001u, i + 1);
            ka::RegScope sc({"texture", "manifest", "file:retex.png", "othermod", "",
                             ka::reg::resource_id("game", 0x93055259u, tex.data(), 0, false)});
            (void)ka::op_blob_add(kOtherModOwner, blob_bytes, sizeof blob_bytes, &h);
        } else {
            ka::RegScope sc({"blob", "manifest", "file:blob.bin", "strandmod", "", ""});
            (void)ka::op_blob_add(kStrandModOwner, blob_bytes, sizeof blob_bytes, &h);
        }
    }

    for (uint32_t i = 0; i < kRefs; ++i) {
        char doc[256];
        const int n = std::snprintf(
            doc, sizeof doc,
            R"({"id":"bigpack:vfx/fx_%05u","kind":"vfx","mod":"bigpack","label":"bigpack:fx_%05u","source":"kiln","state":"registered"})",
            i, i);
        (void)ka::op_ref_declare(kVfxOwner, KilnStr{doc, static_cast<size_t>(n)});
    }

    g_resource_owner_calls = 0;
    g_registry_entry_calls = 0;
    const auto t_init = std::chrono::steady_clock::now();
    g_kop_hooks->on_sets(kStrandModOwner, {make_strand_file(1, "strandmod:hair", routes)});
    flush_posted();
    uint64_t step = 1;
    fire_pre(step++);
    const double init_ms = ms_since(t_init);
    const uint64_t init_owners = g_resource_owner_calls;
    const auto snap0 = kss::route_snapshot();
    const size_t initial_routes = snap0 ? snap0->routes.size() : 0;

    g_resource_owner_calls = 0;
    g_registry_entry_calls = 0;
    const auto t_steady = std::chrono::steady_clock::now();
    for (int i = 0; i < 100; ++i) fire_pre(step++);
    const double steady_ms = ms_since(t_steady) / 100.0;
    const uint64_t steady_calls = g_resource_owner_calls + g_registry_entry_calls;

    double ref_ms[3]{};
    uint64_t ref_calls = 0;
    for (int trial = 0; trial < 3; ++trial) {
        char doc[256];
        const int n = std::snprintf(
            doc, sizeof doc,
            R"({"id":"kiln:impactProgram/code/aaaaaaaa-0000-4000-8000-%012d","kind":"impactProgram","mod":"kiln","source":"code","state":"registered"})",
            trial + 1);
        (void)ka::op_ref_declare(kAbilitiesOwner, KilnStr{doc, static_cast<size_t>(n)});
        g_resource_owner_calls = 0;
        g_registry_entry_calls = 0;
        const auto t0 = std::chrono::steady_clock::now();
        fire_pre(step++);
        ref_ms[trial] = ms_since(t0);
        ref_calls += g_resource_owner_calls + g_registry_entry_calls;
    }

    {
        uint8_t bb[16]{0xFE, 0xED, 0xFA, 0xCE};
        KilnContentHash h{};
        (void)ka::op_blob_add(kOtherModOwner, bb, sizeof bb, &h);
    }
    g_resource_owner_calls = 0;
    g_registry_entry_calls = 0;
    const auto t_blob = std::chrono::steady_clock::now();
    fire_pre(step++);
    const double blob_ms = ms_since(t_blob);
    const uint64_t blob_calls = g_resource_owner_calls + g_registry_entry_calls;

    {
        const kop::Uuid ig = make_guid(0x88880001u, 1);
        const ka::Rgba img{1, 1, {255, 255, 255, 255}};
        (void)ka::op_icon_register(kOtherModOwner, ig.data(), img);
    }
    g_resource_owner_calls = 0;
    g_registry_entry_calls = 0;
    const auto t_icon = std::chrono::steady_clock::now();
    fire_pre(step++);
    const double icon_ms = ms_since(t_icon);
    const uint64_t icon_calls = g_resource_owner_calls + g_registry_entry_calls;

    // Real rebuild via direct resource_owner.
    {
        const KilnAssetKey ak = asset_key(sources[0]);
        ka::RegScope sc({"resource", "manifest", "file:replace0.rm", "othermod", "", ""});
        (void)ka::op_resource_put(kOtherModOwner, &ak, payload, sizeof payload, KILN_ASSET_PUT_OVERRIDE);
    }
    g_resource_owner_calls = 0;
    g_registry_entry_calls = 0;
    const auto t_res = std::chrono::steady_clock::now();
    fire_pre(step++);
    const double res_ms = ms_since(t_res);
    const uint64_t res_owners = g_resource_owner_calls;
    const uint64_t res_entries = g_registry_entry_calls;
    const auto snap1 = kss::route_snapshot();
    const size_t after_replace_routes = snap1 ? snap1->routes.size() : 0;

    // Also measure a real rebuild via the registry_entry JSON path (indexed registrations_of_locked).
    g_assets_in.resource_owner = nullptr;
    {
        const KilnAssetKey ak = asset_key(sources[0]);
        (void)ka::op_resource_remove(kOtherModOwner, &ak);
    }
    g_resource_owner_calls = 0;
    g_registry_entry_calls = 0;
    const auto t_json = std::chrono::steady_clock::now();
    fire_pre(step++);
    const double json_ms = ms_since(t_json);
    const uint64_t json_entries = g_registry_entry_calls;

    std::printf("BENCH setup: models=%u refs=%u blobs=%u initial_routes=%zu after_replace_routes=%zu\n",
                kModels, kRefs, kBlobs, initial_routes, after_replace_routes);
    std::printf("BENCH initial_build: %.3f ms (resource_owner calls=%llu)\n", init_ms,
                static_cast<unsigned long long>(init_owners));
    std::printf("BENCH steady_pre: %.4f ms/step (100 steps, owner/entry calls=%llu)\n", steady_ms,
                static_cast<unsigned long long>(steady_calls));
    std::printf("BENCH after_ref_declare_pre: %.4f ms, %.4f ms, %.4f ms (total owner/entry calls=%llu)\n",
                ref_ms[0], ref_ms[1], ref_ms[2], static_cast<unsigned long long>(ref_calls));
    std::printf("BENCH after_blob_add_pre: %.4f ms (owner/entry calls=%llu)\n", blob_ms,
                static_cast<unsigned long long>(blob_calls));
    std::printf("BENCH after_icon_register_pre: %.4f ms (owner/entry calls=%llu)\n", icon_ms,
                static_cast<unsigned long long>(icon_calls));
    std::printf("BENCH after_resource_put_pre: %.3f ms (resource_owner calls=%llu, registry_entry calls=%llu)\n",
                res_ms, static_cast<unsigned long long>(res_owners), static_cast<unsigned long long>(res_entries));
    std::printf("BENCH after_resource_remove_pre_json_fallback: %.3f ms (registry_entry calls=%llu)\n",
                json_ms, static_cast<unsigned long long>(json_entries));

    kss::strands_unload();
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--bench") == 0) return run_bench();
    return run_tests();
}
