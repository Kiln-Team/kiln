// SPDX-License-Identifier: MIT
// gate: binder creatureState (generic foot solver's client-only temporary ray results, docs/re/foot-lead.md)
#include "foot_lead.h"

#include <array>
#include <map>

#include "../owner_retire.h"
#include "game_functions/creatures.g.h"
#include "internal.h"
#include "record_read.h"
#include "services/kiln_caps.h"

namespace kcr::foot_lead {
namespace {
namespace gf = kiln::gate::functions;
using Tap = gf::creatures::genericFeetRaycast::tap_footResult;
using Guid = std::array<uint8_t, 16>;
constexpr char kRow[] = "creatures.foot_lead";

struct Leg {
    float seconds, rest;
};
// Private bridge to Kiln.Blocks, copied at registration. Never call managed code from the animation worker.
struct Table {
    KilnServiceHeader header;
    KilnResult(KILN_CALL* set)(KilnOwner, const uint8_t*, uint32_t, const Leg*, uint32_t, uint32_t, const uint32_t*, uint32_t);
    KilnResult(KILN_CALL* get)(KilnOwner, const uint8_t*, uint32_t, Leg*, uint32_t*);
    KilnResult(KILN_CALL* target)(KilnEntity, uint32_t, float*);
    void(KILN_CALL* forget)(KilnOwner);
};

struct Build {
    record_read::Layout records;
    uint64_t kind, client_kind, enabled, cosine, ids, time, state, template_offset;
};
struct Setup {
    KilnOwner owner;
    uint32_t solver;
    bool from_body;
    std::vector<Leg> legs;
    std::vector<uint32_t> off;
};
struct Foot {
    Track track;
    std::optional<float> pending, published;
};
struct Creature {
    std::shared_ptr<const Setup> setup;
    uintptr_t instance;
    std::vector<Foot> feet;
    unsigned idle;
};
struct alignas(16) Ray {
    KilnEntity entity;
    uint32_t reserved;
    uintptr_t physics;
    uint32_t mask;
    Point foot, down;
    float below, above;
    uint8_t pad[12];
    float transform[16];
};
// kiln-game-value: sigdb @anim/GenericFeetRaycast.transform and @anim/FootRay.frame pin the entire private ray frame.
static_assert(sizeof(Ray) == 128 && offsetof(Ray, foot) == 20 && offsetof(Ray, above) == 48 && offsetof(Ray, transform) == 64);
// kiln-game-value: sigdb anim/FootResult pins the stride and @anim/FootRay.hit pins the fields of this temporary entry.
static_assert(sizeof(Hit) == 40 && offsetof(Hit, updated) == 37);

std::mutex admin, mu;
Build build{};
bool mapped = false;
std::atomic<bool> failed{false};
gf::Subscription hook;
KilnHandle tick = 0, worlds = 0;
std::map<Guid, std::shared_ptr<const Setup>> requests;
std::unordered_map<KilnEntity, Creature> live;
std::atomic<uint64_t> solvers{0};
uint64_t bit(uint32_t solver) { return uint64_t{1} << (solver & 63); }
void refresh() {  // mu held
    uint64_t mask = 0;
    for (const auto& [_, setup] : requests) mask |= bit(setup->solver);
    solvers.store(mask);
}

void fault(const char* why) {
    if (failed.exchange(true)) return;
    KC_W("foot lead off: %s", why);
    const auto* caps = static_cast<const KilnCapsApi*>(g_api->service(kstr(KILN_CAPS_SERVICE), KILN_CAPS_VERSION));
    if (g_api->feature(kstr(kRow)) && caps && caps->header.size >= offsetof(KilnCapsApi, report) + sizeof(caps->report) &&
        caps->report)
        caps->report(g_owner, kstr(kRow), KILN_CAP_UNAVAILABLE, KILN_CAP_REASON_FAULTED, kstr(why));
}

bool resolve() {  // admin held, immutable once published
    if (mapped) return true;
    if (!g_api->feature(kstr(kRow)) || !Tap::is_resolved() || !gf::creatures::footRay::is_resolved() ||
        g_api->size < offsetof(KilnApi, subscribe_world) + sizeof(g_api->subscribe_world) || !g_api->subscribe_world_tick ||
        !g_api->subscribe_world || !g_api->world || !g_api->unsubscribe)
        return false;
    auto& r = build.records;
    const struct {
        const char* key;
        uint64_t* dest;
    } fields[] = {
        {"anim/instance.kind", &build.kind}, {"anim/instance.client_kind", &build.client_kind},
        {"anim/foot.enabled", &build.enabled}, {"anim/foot.cosine", &build.cosine}, {"anim/foot.time", &build.time},
        {"anim/foot.ids", &build.ids}, {"anim/foot.state", &build.state}, {"spawn/record.template", &build.template_offset},
        {"world.storage", &r.storage}, {"creatures/storage.entity_map", &r.entities}, {"anim/map.bits", &r.bits},
        {"anim/map.keys", &r.keys}, {"creatures/map.cap", &r.cap}, {"creatures/map.values", &r.values},
    };
    for (const auto& field : fields) {
        int64_t value = 0;
        if (g_api->constant(kstr(field.key), &value) != KILN_OK || value < 0 ||
            value > (field.dest == &build.state ? int64_t{UINT32_MAX} : field.dest == &r.storage ? 0x4000000 : 0x100000))
            return false;
        *field.dest = static_cast<uint64_t>(value);
    }
    mapped = true;
    return true;
}

bool read_bytes(uintptr_t at, void* out, size_t size) {
    return at && seh_read(reinterpret_cast<const void*>(at), out, size);
}
template <class T>
bool read(uintptr_t at, T& value) {
    return read_bytes(at, &value, sizeof value);
}
bool template_of(KilnEntity entity, Guid& guid) {
    const uintptr_t world = g_api->world(KILN_WORLD_CLIENT);
    if (!world) return false;
    const uintptr_t record = record_read::record_of(read_bytes, build.records, world, entity);
    uintptr_t info = 0;
    return record && read(record + build.template_offset, info) && read(info, guid);
}

template <class Cast>
void apply_sample(const Tap::Event& ev, Cast&& cast) {
    // A cheap rejection even when another mod is using this worker. The full solver AND template must match below.
    const uint64_t mask = solvers.load();
    if (!mask || failed.load() || !ev.frame || !ev.instance || !ev.definition || ev.index >= ev.count || ev.count > 255) return;
    uint32_t solver = 0;
    if (!seh_read(ev.definition, &solver, sizeof solver)) return fault("cannot read the solver definition");
    if (!(mask & bit(solver))) return;
    const auto instance = reinterpret_cast<uintptr_t>(ev.instance);
    const auto frame = reinterpret_cast<uintptr_t>(ev.frame);
    uint8_t kind = 0;
    if (!read(instance + build.kind, kind)) return fault("cannot identify the animation world");
    if (kind != build.client_kind) return;
    Ray ray;
    // kiln-game-value: sigdb anim/FootResult pins lea rdx,[rbp-0x20] for this exact call.
    if (!read(frame - 0x20, ray)) return fault("cannot read the foot ray");
    Guid guid;
    if (!ray.entity || !ray.physics || !template_of(ray.entity, guid)) return;

    std::shared_ptr<const Setup> setup;
    Track track;
    {
        std::lock_guard lock(mu);
        auto it = requests.find(guid);
        if (it == requests.end() || it->second->solver != solver || it->second->legs.size() != ev.count ||
            !it->second->legs[ev.index].seconds)
            return;
        setup = it->second;
        auto& c = live[ray.entity];
        if (c.setup != setup || c.instance != instance) c = {setup, instance, std::vector<Foot>(ev.count), 0};
        track = c.feet[ev.index].track;
    }
    uintptr_t results = 0, node = 0;
    uint8_t enabled = 0;
    Hit here;
    Frame f{};
    // kiln-game-value: sigdb anim/GenericFeetRaycast pins rbp=rsp+0x100 and @anim/GenericFeetRaycast.joint the array at rsp+0x50.
    if (!read(frame - 0xb0, results) || !results || !read(results + sizeof(Hit) * ev.index, here) ||
        // kiln-game-value: sigdb @anim/GenericFeetRaycast.node pins the node state local at rbp-0x58.
        !read(frame - 0x58, node) || !node || !read(node + build.enabled, enabled) || !read(node + build.cosine, f.cosine) ||
        !read(instance + build.time, f.ns))
        return fault("cannot read the foot solver frame");
    // The solver updates 'enabled' later. Honor a transition into an off state on this very cast as well.
    if (enabled && !setup->off.empty()) {
        struct Id { uint32_t key, value; } ids[4];
        if (!read(instance + build.ids, ids)) return fault("cannot read the foot solver state");
        enabled = 0;
        for (const auto& id : ids) {
            if (id.key != build.state) continue;
            enabled = std::find(setup->off.begin(), setup->off.end(), id.value) == setup->off.end();
            break;
        }
    }
    f.enabled = enabled != 0;
    f.foot = ray.foot;
    f.body = {ray.transform[12], ray.transform[13], ray.transform[14]};
    f.up = {ray.transform[4], ray.transform[5], ray.transform[6]};
    f.rest = setup->legs[ev.index].rest;
    f.above = ray.above;
    f.below = ray.below;
    f.seconds = setup->legs[ev.index].seconds;
    f.from_body = setup->from_body;
    const auto answer = sample(track, f, here, [&](Point ahead) {
        ray.foot = ahead;
        return cast(ray);
    });

    // Retirement, world stop or a new instance may have overtaken the ray. No game call under the book-keeping lock.
    {
        std::lock_guard lock(mu);
        auto it = live.find(ray.entity);
        if (failed.load() || it == live.end() || it->second.setup != setup || it->second.instance != instance) return;
        auto& c = it->second;
        c.idle = 0;
        auto& foot = c.feet[ev.index];
        if (!answer.replace || seh_write(reinterpret_cast<void*>(results + sizeof(Hit) * ev.index), &*answer.replace,
                                         offsetof(Hit, padding))) {
            foot.track = track;
            foot.pending = answer.target;
            return;
        }
    }
    fault("cannot update the temporary foot contact");
}

void on_result(const Tap::Event& ev) {
    apply_sample(ev, [](const Ray& ray) -> std::optional<Hit> {
        Hit hit{};
        if (gf::creatures::footRay::call(g_owner, &hit, &ray, -1.f).ok()) return hit;
        fault("the forward foot ray is unavailable");
        return {};
    });
}

void disarm() {  // admin held
    hook.reset();
    if (tick) g_api->unsubscribe(tick);
    if (worlds) g_api->unsubscribe(worlds);
    tick = worlds = 0;
}
void KILN_CALL post(const KilnTickInfo*, void*) {
    {
        std::lock_guard lock(mu);
        for (auto& [_, c] : live) {
            ++c.idle;
            for (auto& foot : c.feet) {
                foot.published = foot.pending;
                foot.pending.reset();
            }
        }
        std::erase_if(live, [](const auto& entry) { return entry.second.idle > 120; });
    }
    if (solvers.load() && !failed.load()) return;
    // Retiring an owner must never wait for hook removal. The first idle client Post can release subscriptions.
    std::unique_lock lock(admin, std::try_to_lock);
    if (lock && (!solvers.load() || failed.load())) disarm();
}
void KILN_CALL world_event(const KilnWorldEvent* ev, void*) {
    if (!ev || ev->kind != KILN_WORLD_CLIENT) return;
    std::lock_guard lock(mu);
    live.clear();
}

KilnResult KILN_CALL set(KilnOwner owner, const uint8_t* bytes, uint32_t solver, const Leg* legs, uint32_t count,
                         uint32_t body, const uint32_t* off, uint32_t n) {
    if (!owner || !bytes || !solver || !legs || !count || count > 255 || body > 1 || (n && !off)) return KILN_ERR_INVALID_ARGUMENT;
    bool any = false;
    for (uint32_t i = 0; i < count; ++i) {
        if (!(legs[i].seconds >= 0 && legs[i].seconds <= max_seconds) || !std::isfinite(legs[i].rest))
            return KILN_ERR_INVALID_ARGUMENT;
        any |= legs[i].seconds > 0;
    }
    if (!any) return KILN_ERR_INVALID_ARGUMENT;  // zero settings never register
    std::lock_guard control(admin);
    if (failed.load()) return KILN_ERR_UNAVAILABLE;
    if (!resolve()) {
        fault("this client build has no mapped foot ray and solver");
        return KILN_ERR_UNAVAILABLE;
    }
    if (!hook) {
        if (g_api->subscribe_world_tick(g_owner, KILN_WORLD_CLIENT, KILN_TICK_POST, &post, nullptr, &tick) == KILN_OK &&
            g_api->subscribe_world(g_owner, &world_event, nullptr, &worlds) == KILN_OK)
            hook = Tap::observe(g_owner, &on_result, 0, 0, "anim/FootResult", [](KilnHandle) { fault("foot tap disabled"); });
        if (!hook) {
            disarm();
            fault("could not observe the client foot solver");
            return KILN_ERR_UNAVAILABLE;
        }
    }
    Guid guid;
    std::memcpy(guid.data(), bytes, guid.size());
    auto setup = std::make_shared<Setup>(Setup{owner, solver, body != 0, {legs, legs + count}, {}});
    if (n) setup->off.assign(off, off + n);
    std::lock_guard lock(mu);
    if (kiln::retire::gone(owner) || kiln::retire::down()) return KILN_ERR_REVOKED;
    if (auto prior = requests.find(guid); prior != requests.end()) {
        if (prior->second->owner != owner) return KILN_ERR_INVALID_ARGUMENT;
        std::erase_if(live, [&](const auto& entry) { return entry.second.setup == prior->second; });
    }
    requests[guid] = std::move(setup);
    refresh();
    return KILN_OK;
}
KilnResult KILN_CALL get(KilnOwner owner, const uint8_t* bytes, uint32_t index, Leg* leg, uint32_t* body) {
    if (!bytes || !leg || !body) return KILN_ERR_INVALID_ARGUMENT;
    Guid guid;
    std::memcpy(guid.data(), bytes, guid.size());
    std::lock_guard lock(mu);
    auto it = requests.find(guid);
    if (it == requests.end() || it->second->owner != owner || index >= it->second->legs.size()) return KILN_ERR_NOT_FOUND;
    *leg = it->second->legs[index];
    *body = it->second->from_body;
    return KILN_OK;
}
KilnResult KILN_CALL target(KilnEntity entity, uint32_t index, float* y) {
    if (!y) return KILN_ERR_INVALID_ARGUMENT;
    if (failed.load()) return KILN_ERR_UNAVAILABLE;
    std::lock_guard lock(mu);
    auto it = live.find(entity);
    if (it == live.end() || index >= it->second.feet.size()) return KILN_ERR_NOT_FOUND;
    auto value = it->second.feet[index].published;
    if (!value) return KILN_ERR_NOT_FOUND;
    *y = *value;
    return KILN_OK;
}
void KILN_CALL forget(KilnOwner owner) {
    std::lock_guard lock(mu);
    std::erase_if(requests, [owner](const auto& entry) { return entry.second->owner == owner; });
    std::erase_if(live, [owner](const auto& entry) { return entry.second.setup->owner == owner; });
    refresh();
}
}  // namespace
}  // namespace kcr::foot_lead

namespace kcr {
void foot_lead_publish() {
    using namespace foot_lead;
    if (g_api->size < offsetof(KilnApi, side) + sizeof(g_api->side) || !g_api->side || g_api->side() != KILN_SIDE_CLIENT) return;
    static const Table table{{sizeof(Table), 1}, &set, &get, &target, &forget};
    if (g_api->register_service(g_owner, kstr("kiln.internal.foot_lead"), &table) != KILN_OK)
        fault("could not publish the foot lead table");
}
void foot_lead_release_owner(KilnOwner owner) { foot_lead::forget(owner); }
void foot_lead_unload() {
    using namespace foot_lead;
    std::lock_guard control(admin);
    {
        std::lock_guard lock(mu);
        requests.clear();
        live.clear();
        refresh();
    }
    disarm();
}
}  // namespace kcr
