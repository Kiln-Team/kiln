// SPDX-License-Identifier: MIT
// gate: binder creatureState (borrowed ColliderSystem, only at the client foot worker's FootResult)
// The game's FootRay discards the entity after picking the nearest hit. Its two
// inner typed calls let us choose from the same contacts before losing that ID.
// Layouts, reader and program 603: docs/re/queries.md, queries/tests/client_ray_sigdb_test.py.
#pragma once
#include "foot_job.h"
#include "game_functions/queries.g.h"
#include "game_functions/world.g.h"

namespace kcr::legs::ground {
namespace gf = kiln::gate::functions;
using foot_job::Ray;
using foot_lead::Hit;

// All offsets must come from a build with the collector and reader both checked.
// Older/unqualified builds keep the ordinary FootRay path.
struct Profile { uintptr_t physics{}, lock{}, scene{}; };
inline Profile resolve() {
    KilnBuildInfo b{};
    b.size = sizeof b;
    if (!g_api->build_info || g_api->build_info(&b) != KILN_OK || !b.verified ||
        !g_api->feature(kstr("qualified/queries.client_ray")) || !g_api->feature(kstr("queries.client_ray")) ||
        !gf::queries::clientRayFilter::is_resolved() || !gf::queries::clientRayCast::is_resolved() ||
        !gf::world::getComponent::is_resolved()) return {};
    int64_t physics, lock, scene;
    if (g_api->constant(kstr("queries/ray.physics"), &physics) != KILN_OK ||
        g_api->constant(kstr("queries/ray.lock"), &lock) != KILN_OK ||
        g_api->constant(kstr("queries/ray.scene"), &scene) != KILN_OK ||
        physics <= 0 || physics >= 65536 || physics % alignof(uintptr_t) ||
        lock <= 0 || lock >= 4096 || lock % alignof(uint32_t) ||
        scene <= 0 || scene >= 4096 || scene % alignof(uintptr_t)) return {};
    return {uintptr_t(physics), uintptr_t(lock), uintptr_t(scene)};
}

// kiln-game-value: sigdb queries/ClientRayFilter and queries/ClientRayCast (same ABI as queries/client_ray.cpp).
struct alignas(16) Segment { float from[4], to[4]; };
struct Filter { uint64_t skip[2], mask, high, other[4]; uint16_t broad; uint8_t pad[6]; };
struct Contact {
    uint64_t id, flags, unused[8];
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

enum class Body { Prop, Actor, Unknown };
inline Body classify(KilnEntity entity) {
    // The client step keeps the entity map stable. Only test presence, outside
    // the physics lock. A solid prop can be a platform even when it moves.
    const auto world = g_api->world(KILN_WORLD_CLIENT);
    if (!world) return Body::Unknown;
    for (const auto hash : {ecs_hash("ClientActor"), ecs_hash("MovementCollider")}) {
        Slice slice{};
        if (!gf::world::getComponent::call_unhooked(g_owner, &slice, reinterpret_cast<void*>(world), hash, entity).ok())
            return Body::Unknown;
        if (slice.ptr) return Body::Actor;
    }
    return Body::Prop;
}

template<class Classify>
bool select(const Ray& ray, const Contact* hits, uint64_t count, Hit& out, Classify body) {
    const Contact* nearest = nullptr;
    for (uint64_t i = 0; i < count; ++i) {
        const auto& h = hits[i];
        // kiln-game-value: sigdb queries/ClientRayCast (nearest helper's player exclusion, checked by client_ray_sigdb_test.py)
        if (h.entity && (h.entity == ray.entity || h.entity <= 1023)) continue;
        if (!(h.fraction >= 0 && h.fraction <= 1) || !(h.flags & ray.mask)) return false;
        if (nearest && nearest->fraction <= h.fraction) continue;
        if (h.entity) {
            const Body what = body(h.entity);
            if (what == Body::Unknown) return false;
            if (what == Body::Actor) continue;
        }
        nearest = &h;
    }
    out = {};
    out.updated = 1;
    if (nearest) {
        const auto& h = *nearest;
        out = {ray.foot, {h.position[0], h.position[1], h.position[2]}, {h.normal[0], h.normal[1], h.normal[2]}, 1, 1, 0};
    }
    return true;
}

// FootRay has released its reader. Other feet can change the count between
// load and exchange. A failed exchange refreshes v, including any pending writer.
inline bool try_reader(auto& lock) {
    uint32_t v = lock.load();
    for (int i = 0; i < 8 && v < UINT16_MAX; ++i)
        if (lock.compare_exchange_strong(v, v + 1)) return true;
    return false;
}
inline bool acquire(uint32_t* word) {
#ifdef _WIN32
    __try {
#endif
        std::atomic_ref<uint32_t> lock(*word);
        return try_reader(lock);
#ifdef _WIN32
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
#endif
}
struct Reader {
    uint32_t* word;
    ~Reader() { std::atomic_ref<uint32_t>(*word).fetch_sub(1); }
};

inline bool cast(const Profile& p, const Ray& ray, Hit& out) {
    uintptr_t physics;
    if (!foot_job::read(ray.physics + p.physics, physics) || physics < 65536 || physics % alignof(uintptr_t)) return false;
    alignas(16) Filter filter{};
    filter.broad = UINT8_MAX;
    if (!gf::queries::clientRayFilter::call(g_owner, &filter, 0, ray.mask).ok() ||
        filter.mask != ray.mask || filter.high || !filter.broad) return false;
    const auto& f = ray.foot;
    const Segment line{{f.x,f.y,f.z,0}, {f.x,f.y - ray.below,f.z,0}};
    if (!(line.from[1] > line.to[1])) return false;
    constexpr uint64_t capacity = 64;
    alignas(16) Contact hits[capacity];
    Buffer buffer{hits, 0, capacity, nullptr};
    {
        auto* word = reinterpret_cast<uint32_t*>(physics + p.lock);
        if (!acquire(word)) return false;
        Reader guard{word};
        uintptr_t scene;
        if (!foot_job::read(physics + p.scene, scene) || !scene) return false;
        const auto call = gf::queries::clientRayCast::call(g_owner, &buffer, reinterpret_cast<void*>(scene), &line,
                                                          &filter, ray.entity, 0);
        if (!call.ok() || buffer.data != hits || buffer.grow || buffer.capacity != capacity ||
            call.value > capacity || buffer.count != call.value) return false;
    }
    return select(ray, hits, buffer.count, out, classify);
}
}  // namespace kcr::legs::ground
