// SPDX-License-Identifier: MIT
// gate: binder frame (client physics surfaces, only during the owning program slice)
// The client feet ray, without its spinning lock, growing hit list, water or fallback backend.
// docs/re/queries.md and tests/client_ray_sigdb_test.py pin the call sites and layouts.
#ifdef _WIN32
#include <windows.h>
#endif
#include <atomic>
#include <cmath>
#include <cstring>

#include "game_functions/queries.g.h"
#include "game_functions/world.g.h"
#include "internal.h"
#include "ray.h"
#include "seh.h"
#include "services/kiln_client.h"
#include "../world/kiln_world_wrap_revision_internal.h"

namespace kq {
namespace {
namespace gf = kiln::gate::functions;
using Result = KilnQueryClientRayResult;
constexpr uint32_t layers = KILN_CLIENT_RAY_WORLD | KILN_CLIENT_RAY_SOLID;
constexpr uint32_t capacity = 64;
template<size_t N> constexpr KilnStr str(const char (&s)[N]) { return {s, N - 1}; }
constexpr auto key = str("queries.client_ray");
constexpr auto fault = str("ColliderQueryFault");
constexpr auto busy = str("NotNow");
constexpr auto waiting = str("WorldNotReady");

bool faulted(KilnStr reason) {
    return reason.len == fault.len && !std::memcmp(reason.ptr, fault.ptr, fault.len);
}

struct Profile {
    const KilnClientApi* client{};
    const KilnWorldWrapRevisionApi* wraps{};
    int64_t physics{}, lock{}, scene{};
    uint32_t fixed{}, actor{}, moving{}, linked{};
} profile;
std::atomic<bool> enabled{false};

// kiln-game-value: sigdb queries/ClientRayCast, queries/ClientRayFilter (AddHit, see client_ray_sigdb_test.py)
struct alignas(16) Segment { float from[4], to[4]; };
struct Filter { uint64_t skip[2], mask, high, other[4]; uint16_t broad; uint8_t pad[6]; };
struct Contact {
    uint64_t id;
    uint64_t flags, unused[8];
    float position[3], normal[3], fraction;
    KilnEntity entity;
    uint64_t tail;
};
struct Buffer { Contact* data; uint64_t count, capacity; void* grow; };
// kiln-game-value: sigdb queries/ClientRayFilter and queries/ClientRayCast (two aligned float vectors, filter tail at +64)
static_assert(sizeof(Segment) == 32 && sizeof(Filter) == 72 && offsetof(Filter, broad) == 64);
// kiln-game-value: sigdb queries/ClientRayCast (collector slots and AddHit offsets checked on each pin)
static_assert(sizeof(Buffer) == 32 && sizeof(Contact) == 120 && offsetof(Contact, position) == 80 &&
              offsetof(Contact, normal) == 92 && offsetof(Contact, fraction) == 104 && offsetof(Contact, entity) == 108);
// kiln-game-value: not a game value: Kiln ABI services/kiln_queries.h
static_assert(sizeof(Result) == 88);

void publish(uint32_t state, uint32_t reason, KilnStr message) {
    if (g_caps && g_caps->report) g_caps->report(g_owner, key, state, reason, message);
    if (state != KILN_CAP_AVAILABLE)
        logf(KILN_LOG_WARN, "queries: client ray unavailable: %.*s", static_cast<int>(message.len), message.ptr);
}

bool resolve() {
    KilnBuildInfo build{};
    build.size = sizeof build;
    if (!g_api->feature(str("client.local_player")) || !g_api->build_info || g_api->build_info(&build) != KILN_OK || !build.verified ||
        !g_api->feature(str("qualified/queries.client_ray")) || !g_api->feature(key) ||
        !gf::queries::clientRayFilter::is_resolved() || !gf::queries::clientRayCast::is_resolved() ||
        !gf::world::getComponent::is_resolved() || !client_cells_enabled() || !g_world || !g_world->component_hash)
        return false;
    profile.client = static_cast<const KilnClientApi*>(g_api->service(str(KILN_CLIENT_SERVICE), KILN_CLIENT_VERSION));
    profile.wraps = static_cast<const KilnWorldWrapRevisionApi*>(g_api->service(str(kWorldWrapRevision), 1));
    profile.fixed = g_world->component_hash(str("StaticClientCollider"));
    profile.actor = g_world->component_hash(str("ClientActor"));
    profile.moving = g_world->component_hash(str("MovementCollider"));
    profile.linked = g_world->component_hash(str("DespawnLink"));
    return profile.fixed && profile.actor && profile.moving && profile.linked &&
           profile.client && profile.client->header.size >= offsetof(KilnClientApi, state) + sizeof profile.client->state &&
           profile.client->state && profile.wraps && profile.wraps->header.size >= sizeof *profile.wraps &&
           profile.wraps->client_step &&
           g_api->constant(str("queries/ray.physics"), &profile.physics) == KILN_OK &&
           g_api->constant(str("queries/ray.lock"), &profile.lock) == KILN_OK &&
           g_api->constant(str("queries/ray.scene"), &profile.scene) == KILN_OK &&
           profile.physics > 0 && profile.physics < 65536 && !(profile.physics % alignof(uintptr_t)) &&
           profile.lock > 0 && profile.lock < 4096 && !(profile.lock % alignof(uint32_t)) &&
           profile.scene > 0 && profile.scene < 4096 && !(profile.scene % alignof(uintptr_t));
}

// One attempt at the same low-word reader count as the game. A pending writer owns the high word.
// Release even when the typed game call faults. No mod callbacks under the reader.
KilnStr acquire(uint32_t* word) {
#ifdef _WIN32
    __try {
#endif
        std::atomic_ref<uint32_t> lock(*word);
        uint32_t v = lock.load();
        return v < UINT16_MAX && lock.compare_exchange_strong(v, v + 1) ? str("") : busy;
#ifdef _WIN32
    } __except (EXCEPTION_EXECUTE_HANDLER) { return fault; }
#endif
}
struct Reader {
    uint32_t* word;
    ~Reader() { std::atomic_ref<uint32_t>(*word).fetch_sub(1); }
};

KilnStr fixed_body(uintptr_t world, KilnEntity id, bool* keep) {
    // Like static_collider_client: require positive evidence of a static prop. Ignore player IDs as the
    // feet helper does, and skip linked parts. Probe presence only, never touch the returned component.
    *keep = false;
    // kiln-game-value: sigdb queries/ClientRayCast (nearest helper's player exclusion, see docs/re/queries.md)
    if (id <= 1023) return str("");
    const uint32_t hashes[] = {profile.fixed, profile.actor, profile.moving, profile.linked};
    for (uint32_t hash : hashes) {
        struct { const void* data; uint64_t size; } slice{};
        const auto call = gf::world::getComponent::call_unhooked(g_owner, &slice, reinterpret_cast<void*>(world), hash, id);
        if (!call.ok()) return call.status == KILN_GF_ERR_FAULTED ? fault : busy;
        if ((hash == profile.fixed) != (slice.data != nullptr)) return str("");
    }
    *keep = true;
    return str("");
}

double square(double v) { return v * v; }
double length(const KilnVec3& p) { return std::sqrt(square(p.x) + square(p.y) + square(p.z)); }

KilnStr cast_one(uintptr_t world, uintptr_t scene, const Segment& segment, const Filter& filter,
                 KilnEntity exclude, KilnEntity local, const KilnQueryRayRequest& ray, double distance, Result& out) {
    alignas(16) Contact hits[capacity];
    Buffer buf{hits, 0, capacity, nullptr};
    const auto call = gf::queries::clientRayCast::call(g_owner, &buf, reinterpret_cast<void*>(scene), &segment, &filter,
                                                       exclude, local);
    if (!call.ok()) return call.status == KILN_GF_ERR_FAULTED ? fault : busy;
    if (buf.data != hits || buf.grow || buf.capacity != capacity || buf.count > capacity) return fault;
    if (call.value > capacity) return str("TooManyContacts");
    if (call.value != buf.count) return fault;

    const Contact* nearest = nullptr;
    uint32_t layer = 0;
    for (uint64_t i = 0; i < buf.count; ++i) {
        const Contact& h = hits[i];
        if (h.entity && (h.entity == exclude || h.entity == local)) continue;
        if (!(h.fraction >= 0 && h.fraction <= 1)) return str("InvalidContact");
        if (nearest && nearest->fraction <= h.fraction) continue;
        const auto matched = static_cast<uint32_t>(h.flags & filter.mask);
        if (!matched) return str("InvalidContact");
        if (local && h.entity) {
            bool keep;
            const KilnStr why = fixed_body(world, h.entity, &keep);
            if (why.len) return why;
            if (!keep) continue;
        }
        nearest = &h;
        layer = matched == layers ? (h.entity ? KILN_CLIENT_RAY_SOLID : KILN_CLIENT_RAY_WORLD) : matched;
    }
    if (nearest) {
        const auto& h = *nearest;
        const KilnVec3 p{h.position[0], h.position[1], h.position[2]}, n{h.normal[0], h.normal[1], h.normal[2]};
        const double magnitude = length(n);
        if (!std::isfinite(length(p)) || !(magnitude > 0 && std::isfinite(magnitude))) return str("InvalidContact");
        out.layer = layer;
        out.entity = h.entity;
        out.position = p;
        out.normal = {n.x / magnitude, n.y / magnitude, n.z / magnitude};
        out.distance = distance * h.fraction;
    } else {
        out.position = ray.to;
        out.distance = distance;
    }
    out.ok = 1;
    return str("");
}

struct Batch {
    const KilnQueryRayRequest* rays;
    uint32_t count, mask;
    KilnEntity exclude;
    bool fixed;
    Result* results;
    Segment segments[KILN_CLIENT_RAY_BATCH]{};
    double lengths[KILN_CLIENT_RAY_BATCH]{};

    bool prepare() {
        if (!rays || !results || !count || count > KILN_CLIENT_RAY_BATCH || !mask || (mask & ~layers)) return false;
        for (uint32_t i = 0; i < count; ++i) {
            const auto& r = rays[i];
            if (r.size != sizeof r || results[i].size != sizeof(Result) || r.realm) return false;
            const auto& a = r.from;
            const auto& b = r.to;
            lengths[i] = length({b.x - a.x, b.y - a.y, b.z - a.z});
            if (!(lengths[i] > 0 && lengths[i] <= 64.000001) || !(length(a) < 2147483647.0)) return false;
            segments[i] = {{float(a.x), float(a.y), float(a.z), 0}, {float(b.x), float(b.y), float(b.z), 0}};
            results[i] = {};
            results[i].size = sizeof(Result);
        }
        return true;
    }

    KilnStr run() {
        const uint64_t step = profile.wraps->client_step();
        if (!step) return busy;
        std::shared_lock lease(client_ray_lifetime(), std::try_to_lock);
        if (!lease) return busy;
        KilnClientState state{};
        state.size = sizeof state;
        constexpr uint32_t ready = KILN_CLIENT_LIFECYCLE | KILN_CLIENT_LOCAL_PLAYER;
        if (profile.client->state(&state) != KILN_OK || state.side != KILN_SIDE_CLIENT ||
            (state.session != KILN_SESSION_HOST && state.session != KILN_SESSION_REMOTE) ||
            (state.flags & ready) != ready || !state.local_player || !state.client_session || state.client_steps != step)
            return waiting;
        const uintptr_t world = g_api->world(KILN_WORLD_CLIENT);
        if (!world) return waiting;
        uintptr_t system = 0;
        for (uint32_t i = 0; i < count; ++i) {
            const Segment& s = segments[i];
            const float dx = s.to[0] - s.from[0], dy = s.to[1] - s.from[1], dz = s.to[2] - s.from[2];
            if (!(std::sqrt(dx * dx + dy * dy + dz * dz) > min_ray_length())) {
                results[i].reason = str("TooShort");
                continue;
            }
            results[i].reason = client_ray_tiles(world, state.client_session, rays[i], &system);
            if (faulted(results[i].reason)) return fault;
        }
        if (!system) return str("");
        alignas(16) Filter filter{};
        filter.broad = UINT8_MAX;
        const auto made = gf::queries::clientRayFilter::call(g_owner, &filter, 0, mask);
        if (!made.ok()) return made.status == KILN_GF_ERR_FAULTED ? fault : busy;
        if (filter.mask != mask || filter.high || !filter.broad) return fault;
        if (profile.wraps->client_step() != step) return busy;
        uintptr_t physics = 0, scene = 0;
        if (!seh_copy(system + profile.physics, &physics, sizeof physics)) return fault;
        if (!physics) return waiting;
        if (physics < 65536 || physics % alignof(uintptr_t)) return fault;
        auto* word = reinterpret_cast<uint32_t*>(physics + profile.lock);
        const auto why = acquire(word);
        if (why.len) return why;
        Reader guard{word};
        if (!seh_copy(physics + profile.scene, &scene, sizeof scene)) return fault;
        if (!scene) return waiting;
        for (uint32_t i = 0; i < count; ++i) {
            if (results[i].reason.len) continue;
            if (profile.wraps->client_step() != step || !enabled.load()) return busy;
            results[i].reason = cast_one(world, scene, segments[i], filter, exclude, fixed ? state.local_player : 0,
                                         rays[i], lengths[i], results[i]);
            if (faulted(results[i].reason)) return fault;
        }
        return profile.wraps->client_step() == step && enabled.load() ? str("") : busy;
    }
};
}  // namespace

void client_ray_ready() {
    enabled.store(false);
    if (!g_api->side || g_api->side() != KILN_SIDE_CLIENT) return;
    if (kiln_caps_held(g_caps, key) || kiln_caps_held(g_caps, str("queries.cells")) ||
        kiln_caps_held(g_caps, str("systems.wraps.client"))) {
        publish(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_POLICY, str("held by build policy"));
    } else if (!resolve()) {
        publish(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_SYMBOL_MISSING,
                str("missing qualified feet ray, client world, streaming grid or wrap window"));
    } else {
        enabled.store(true);
        publish(KILN_CAP_AVAILABLE, KILN_CAP_REASON_NONE, str("client World and Solid collider surfaces in Before and After"));
    }
}

KilnResult KILN_CALL t_client_rays(KilnOwner, const KilnQueryRayRequest* rays, uint32_t count, uint32_t mask,
                                   KilnEntity exclude, uint32_t static_only, Result* results) {
    Batch batch{rays, count, mask, exclude, static_only != 0, results};
    if (static_only > 1 || !batch.prepare()) return KILN_ERR_INVALID_ARGUMENT;
    if (!enabled.load()) return KILN_ERR_UNAVAILABLE;
    if (!client_cells_enabled()) {
        if (enabled.exchange(false))
            publish(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_FAULTED, str("the client streaming reader is unavailable"));
        return KILN_ERR_UNAVAILABLE;
    }
    const KilnStr why = batch.run();  // drops both the reader and the lifetime lease before publishing a fault
    if (why.len) {
        for (uint32_t i = 0; i < count; ++i) {
            results[i] = {};
            results[i].size = sizeof(Result);
            results[i].reason = why;
        }
        if (faulted(why) && enabled.exchange(false))
            publish(KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_FAULTED, why);
    }
    return KILN_OK;
}
}  // namespace kq
