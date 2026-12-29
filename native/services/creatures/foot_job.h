// SPDX-License-Identifier: MIT
// gate: binder creatureState (client generic-foot job frame, shared by the two opt-in observers)
#pragma once
#include <array>
#include <map>
#include "foot_lead.h"
#include "internal.h"
#include "record_read.h"

namespace kcr::foot_job {
using Guid = std::array<uint8_t, 16>;
struct alignas(16) Ray {
    KilnEntity entity;
    uint32_t reserved;
    uintptr_t physics;
    uint32_t mask;
    foot_lead::Point foot, down;
    float below, above;
    uint8_t pad[12];
    float transform[16];
};
// kiln-game-value: sigdb @anim/GenericFeetRaycast.transform and @anim/FootRay.frame pin the entire private ray frame.
static_assert(sizeof(Ray) == 128 && offsetof(Ray, foot) == 20 && offsetof(Ray, above) == 48 && offsetof(Ray, transform) == 64);
// kiln-game-value: sigdb anim/FootResult pins the stride and @anim/FootRay.hit pins the fields of this temporary entry.
static_assert(sizeof(foot_lead::Hit) == 40 && offsetof(foot_lead::Hit, updated) == 37);

inline bool read_bytes(uintptr_t at, void* out, size_t size) {
    return at && size <= UINTPTR_MAX - at && seh_read(reinterpret_cast<const void*>(at), out, size);
}
template <class T>
bool read(uintptr_t at, T& value) { return read_bytes(at, &value, sizeof value); }
template <class Build>
bool template_of(const Build& build, KilnEntity entity, Guid& guid) {
    const uintptr_t world = g_api->world(KILN_WORLD_CLIENT);
    if (!world) return false;
    const uintptr_t record = record_read::record_of(read_bytes, build.records, world, entity);
    uintptr_t info = 0;
    return record && read(record + build.template_offset, info) && read(info, guid);
}

// Registration only, taken inside either observer's own bookkeeping lock.
// One template cannot have both an altered game contact and a planned pose.
enum class Mode { Lead, Planned };
inline std::mutex claims_mu;
inline std::map<Guid, Mode> claims;
inline bool claim(const Guid& guid, Mode mode) {
    std::lock_guard lock(claims_mu);
    return claims.emplace(guid, mode).first->second == mode;
}
inline bool claimed_by_other(const Guid& guid, Mode mode) {
    std::lock_guard lock(claims_mu);
    const auto it = claims.find(guid);
    return it != claims.end() && it->second != mode;
}
inline void drop(const Guid& guid) {
    std::lock_guard lock(claims_mu);
    claims.erase(guid);
}
}  // namespace kcr::foot_job
