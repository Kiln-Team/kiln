// SPDX-License-Identifier: MIT
// Real admission, locking, game call frames and selection over a small in-memory client.
#include <cassert>
#include <memory>
#include <mutex>
#include <thread>
#include <string_view>
#include "../client_ray.cpp"
#include "services/game_functions_core.h"

namespace {
struct Physics { uint64_t pad; uintptr_t scene; uint32_t lock; } physics{0, 0x20000, 0};
struct System { uintptr_t pad, physics; } system_data{0, reinterpret_cast<uintptr_t>(&physics)};
uint64_t step = 41;
bool verified = true, fail_read = false, incomplete = false, overload = false, close_during_cast = false;
uint32_t tile_reads = 0, calls = 0, filters = 0, reported = 0, faults = 0;
uint32_t session = KILN_SESSION_REMOTE;
KilnEntity local = 17;
KilnWorldApi world_api{};
KilnClientApi client_api{};
KilnCapsApi caps_api{};
KilnWorldWrapRevisionApi wraps{{sizeof wraps, 1}, nullptr, []() { return step; }};
std::string_view text(KilnStr s) { return {s.ptr, s.len}; }
}  // namespace

namespace kq {
const KilnApi* g_api = nullptr;
KilnOwner g_owner = 7;
const KilnWorldApi* g_world = &world_api;
const KilnCapsApi* g_caps = &caps_api;
void logf(int32_t, const char*, ...) {}
bool client_cells_enabled() { return true; }
std::shared_mutex& client_ray_lifetime() {
    static std::shared_mutex lifetime;
    return lifetime;
}
KilnStr client_ray_tiles(uintptr_t world, uint32_t generation, const KilnQueryRayRequest& r, uintptr_t* system) {
    assert(world == 0x100000 && generation == 3 && physics.lock != 1);
    ++tile_reads;
    if (r.from.x > 20) return str("NotLoaded");
    *system = reinterpret_cast<uintptr_t>(&system_data);
    return str("");
}
bool seh_copy(uintptr_t from, void* out, size_t size) {
    if (fail_read && from == reinterpret_cast<uintptr_t>(&physics.scene)) return false;
    std::memcpy(out, reinterpret_cast<const void*>(from), size);
    return true;
}
}  // namespace kq

int main() {
    namespace gf = kiln::gate::functions;
    kiln::gate::GameFunctionsEnv env{};
    env.side = KILN_SIDE_CLIENT;
    env.resolve_symbol = [](void*, std::string_view, uintptr_t* out) { return *out = 0x1000, true; };
    env.feature_on = [](void*, std::string_view) { return true; };
    auto core = std::make_unique<kiln::gate::GameFunctionsCore>(env);
    gf::bind(core->table());
    auto filter = gf::queries::clientRayFilter::set_fake([](void* p, uint8_t flags, uint32_t mask) {
        auto& f = *static_cast<kq::Filter*>(p);
        assert(!flags && !f.mask && f.broad == 255);
        f.mask = mask;
        ++filters;
    });
    auto component = gf::world::getComponent::set_fake([](void* p, void*, uint32_t hash, uint32_t id) {
        bool has = hash == 1 ? id != 5000 : hash == 2 ? id == 4000 : hash == 3 ? id == 4100 : id == 4200;
        if (has) std::memcpy(p, &p, sizeof p);
        return p;
    });
    auto cast = gf::queries::clientRayCast::set_fake([](void* p, void* scene, const void* line, const void* f,
                                                       uint32_t exclude, uint32_t second) -> uint64_t {
        auto& b = *static_cast<kq::Buffer*>(p);
        const auto& segment = *static_cast<const kq::Segment*>(line);
        assert(physics.lock == 1 && reinterpret_cast<uintptr_t>(scene) == physics.scene);
        assert(b.capacity == 64 && !b.grow && !b.count && segment.from[1] == 10 && segment.to[1] == 0);
        assert(exclude == 2000 && (second == 0 || second == local));
        ++calls;
        if (close_during_cast) step = 0;
        if (overload) return 65;
        if (segment.from[0] == 11) return 0;
        auto hit = [&](uint32_t mask, float fraction, uint32_t entity) {
            if (!(static_cast<const kq::Filter*>(f)->mask & mask)) return;
            auto& h = b.data[b.count++];
            h = {};
            h.entity = entity;
            h.flags = mask;
            h.position[1] = 10 - 10 * fraction;
            h.normal[1] = 2;
            h.fraction = fraction;
        };
        hit(1, 0.8f, 0);
        hit(8, 0.1f, 2000);  // excluded even if returned
        hit(8, 0.15f, 17);   // rider
        hit(8, 0.19f, 30);   // another player
        hit(8, 0.2f, 4000);  // creature
        hit(8, 0.25f, 4100); // movement
        hit(8, 0.3f, 4200);  // attached part
        hit(8, 0.4f, 5000);  // no static collider
        hit(8, 0.5f, 6000);  // log
        hit(8, 0.7f, 6100);
        return b.count;
    });

    KilnApi api{};
    kq::g_api = &api;
    api.side = []() -> uint32_t { return KILN_SIDE_CLIENT; };
    api.build_info = [](KilnBuildInfo* b) -> KilnResult { b->verified = verified; return KILN_OK; };
    api.feature = [](KilnStr) { return true; };
    api.world = [](uint32_t kind) -> uintptr_t { assert(kind == KILN_WORLD_CLIENT); return 0x100000; };
    api.constant = [](KilnStr name, int64_t* out) -> KilnResult {
        *out = text(name) == "queries/ray.physics" ? offsetof(System, physics) :
               text(name) == "queries/ray.lock" ? offsetof(Physics, lock) : offsetof(Physics, scene);
        return KILN_OK;
    };
    api.service = [](KilnStr name, uint32_t) -> const void* {
        if (text(name) == KILN_CLIENT_SERVICE) return &client_api;
        return text(name) == kWorldWrapRevision && !incomplete ? &wraps : nullptr;
    };
    world_api.component_hash = [](KilnStr name) -> uint32_t {
        return text(name) == "StaticClientCollider" ? 1 : text(name) == "ClientActor" ? 2 :
               text(name) == "MovementCollider" ? 3 : 4;
    };
    client_api.header = {sizeof client_api, KILN_CLIENT_VERSION};
    client_api.state = [](KilnClientState* s) -> KilnResult {
        s->client_steps = 41; s->side = KILN_SIDE_CLIENT; s->client_session = 3; s->session = session;
        s->local_player = local; s->flags = KILN_CLIENT_LIFECYCLE | KILN_CLIENT_LOCAL_PLAYER;
        return KILN_OK;
    };
    caps_api.report = [](KilnOwner, KilnStr name, uint32_t state, uint32_t reason, KilnStr) -> KilnResult {
        assert(text(name) == "queries.client_ray" && physics.lock == 0);
        reported = state;
        if (reason == KILN_CAP_REASON_FAULTED) ++faults;
        return KILN_OK;
    };
    KilnQueryRayRequest rays[3]{};
    KilnQueryClientRayResult out[3]{};
    for (int i = 0; i < 3; ++i) {
        double x = i == 2 ? 32 : 10 + i;
        rays[i] = {sizeof rays[i], 0, {x, 10, 10}, {x, 0, 10}};
        out[i].size = sizeof out[i];
    }
    auto ask = [&](uint32_t mask = 9, uint32_t fixed = 1, uint32_t count = 3) {
        return kq::t_client_rays(8, rays, count, mask, 2000, fixed, out);
    };
    verified = false;
    kq::client_ray_ready();
    assert(ask() == KILN_ERR_UNAVAILABLE && reported == KILN_CAP_UNAVAILABLE);
    verified = true; incomplete = true;
    kq::client_ray_ready();
    assert(ask() == KILN_ERR_UNAVAILABLE);
    incomplete = false;
    kq::client_ray_ready();
    assert(reported == KILN_CAP_AVAILABLE);
    assert(ask(0) == KILN_ERR_INVALID_ARGUMENT && ask(2) == KILN_ERR_INVALID_ARGUMENT);
    assert(ask(9, 2) == KILN_ERR_INVALID_ARGUMENT && ask(9, 0, 17) == KILN_ERR_INVALID_ARGUMENT);
    rays[0].to.y = 10;
    assert(ask() == KILN_ERR_INVALID_ARGUMENT);
    rays[0].to.y = 10 - 1e-10;
    assert(ask(9, 1, 1) == KILN_OK && !out[0].ok && text(out[0].reason) == "TooShort" && !tile_reads);
    rays[0].to.y = 0;
    step = 0;
    assert(ask() == KILN_OK && !out[0].ok && text(out[0].reason) == "NotNow");
    step = 40;
    assert(ask() == KILN_OK && !out[0].ok && text(out[0].reason) == "WorldNotReady");
    step = 41; session = KILN_SESSION_NONE;
    assert(ask() == KILN_OK && !out[0].ok);
    session = KILN_SESSION_HOST; local = 0;
    assert(ask() == KILN_OK && !out[0].ok && !tile_reads);
    local = 17;
    {
        std::unique_lock stopping(kq::client_ray_lifetime());
        std::thread worker([&] {
            assert(ask() == KILN_OK && !out[0].ok && text(out[0].reason) == "NotNow" && !tile_reads);
        });
        worker.join();
    }
    assert(ask() == KILN_OK && calls == 2 && filters == 1 && !physics.lock);
    assert(out[0].ok && out[0].layer == 8 && out[0].entity == 6000 && out[0].position.y == 5 &&
           out[0].distance == 5 && out[0].normal.y == 1);
    assert(out[1].ok && !out[1].layer && out[1].distance == 10 && out[1].position.y == 0);
    assert(!out[2].ok && text(out[2].reason) == "NotLoaded");
    assert(ask(8, 0) == KILN_OK && out[0].entity == 17);
    assert(ask(1) == KILN_OK && out[0].layer == 1 && !out[0].entity && out[0].position.y == 2);
    for (uint32_t lock : {65536u, 65535u}) {
        physics.lock = lock;
        assert(ask() == KILN_OK && !out[0].ok && text(out[0].reason) == "NotNow" && physics.lock == lock);
    }
    physics.lock = 0;
    overload = true;
    assert(ask() == KILN_OK && !out[0].ok && text(out[0].reason) == "TooManyContacts" && !physics.lock);
    overload = false; close_during_cast = true;
    const auto before_close = calls;
    assert(ask() == KILN_OK && !out[0].ok && !out[1].ok && !physics.lock);
    assert(calls == before_close + 1);
    close_during_cast = false; step = 41; fail_read = true;
    assert(ask() == KILN_OK && !out[0].ok && !physics.lock && faults == 1);
    assert(ask() == KILN_ERR_UNAVAILABLE && faults == 1);
}
