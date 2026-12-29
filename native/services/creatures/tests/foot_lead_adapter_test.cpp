// SPDX-License-Identifier: MIT
// Real client adapter with an in-memory creature, job frame and solver. No game code or detours.
#include <cassert>
#include <cstring>

#include "../foot_lead.cpp"

namespace kcr {
const KilnApi* g_api = nullptr;
KilnOwner g_owner = 1;
void logf(int, const char*, ...) {}
bool seh_read(const void* p, void* out, size_t n) { std::memcpy(out, p, n); return true; }
bool seh_write(void* p, const void* in, size_t n) { std::memcpy(p, in, n); return true; }
}  // namespace kcr

namespace {
using namespace kcr::foot_lead;
uintptr_t world_address;
struct Map {
    uint64_t* bits;
    uint64_t cap;
    KilnEntity* keys;
    uintptr_t* values;
};
struct Record {
    uint8_t pad[16];
    KilnEntity entity;
    Guid* guid;
};
struct Instance {
    int64_t ns;
    uint32_t ids[8];
    uint8_t kind;
};
struct Node {
    float cosine;
    uint8_t enabled;
};

void adapter() {
    KilnApi api{};
    kcr::g_api = &api;
    api.size = sizeof api;
    api.world = [](uint32_t kind) { assert(kind == KILN_WORLD_CLIENT); return world_address; };
    api.feature = [](KilnStr key) { return kcr::sv(key) == "creatures.foot_lead"; };
    api.subscribe_world_tick = [](KilnOwner, uint32_t, int32_t, KilnTickFn, void*, KilnHandle*) -> KilnResult {
        return KILN_ERR_UNAVAILABLE;
    };
    api.subscribe_world = [](KilnOwner, KilnWorldEventFn, void*, KilnHandle*) -> KilnResult { return KILN_ERR_UNAVAILABLE; };
    api.unsubscribe = [](KilnHandle) -> KilnResult { return KILN_OK; };
    api.constant = [](KilnStr key, int64_t* value) -> KilnResult {
        static const std::map<std::string_view, int64_t> offsets{
            {"world.storage", 0xe195c0}, {"creatures/storage.entity_map", 0}, {"anim/map.bits", offsetof(Map, bits)},
            {"anim/map.keys", offsetof(Map, keys)}, {"creatures/map.values", offsetof(Map, values)},
            {"creatures/map.cap", offsetof(Map, cap)}, {"spawn/record.template", offsetof(Record, guid)},
            {"anim/instance.kind", offsetof(Instance, kind)}, {"anim/instance.client_kind", 1},
            {"anim/foot.state", 0x5d2bfb0a}, {"anim/foot.ids", offsetof(Instance, ids)}, {"anim/foot.time", offsetof(Instance, ns)},
            {"anim/foot.enabled", offsetof(Node, enabled)}, {"anim/foot.cosine", offsetof(Node, cosine)},
        };
        *value = offsets.at(kcr::sv(key));
        return KILN_OK;
    };
    KilnGateFunctionsApi gate{};
    gate.header.size = sizeof gate;
    gate.state = [](uint32_t) { return KILN_GF_STATE_RESOLVED; };
    gate.tap_state = [](uint32_t, uint32_t) { return KILN_GF_STATE_RESOLVED; };
    gf::bind(&gate);
    Guid guid{3, 5}, other{4, 5};
    uint32_t solver = 23, off = 0x99;
    Leg legs[2]{{0.1f, 0.05f}, {}}, leg{};
    uint32_t mode = 0;
    assert(set(5, guid.data(), solver, legs + 1, 1, 1, nullptr, 0) == KILN_ERR_INVALID_ARGUMENT && !hook);
    hook = gf::Subscription{nullptr, 1};  // pretend the tap is already installed
    assert(set(5, guid.data(), solver, legs, 2, 1, &off, 1) == KILN_OK);
    assert(get(5, guid.data(), 0, &leg, &mode) == KILN_OK && leg.seconds == 0.1f && mode == 1);
    assert(get(5, guid.data(), 1, &leg, &mode) == KILN_OK && !leg.seconds);
    assert(set(6, guid.data(), solver, legs, 2, 1, &off, 1) == KILN_ERR_INVALID_ARGUMENT);
    uint64_t bits = 1;
    Record rec{{}, 42, &guid};
    uintptr_t addr = reinterpret_cast<uintptr_t>(&rec);
    Map map{&bits, 1, &rec.entity, &addr};
    world_address = reinterpret_cast<uintptr_t>(&map) - build.records.storage;
    Instance inst{1000000000, {0x5d2bfb0a, 1}, 1};
    Node node{0.7f, 1};
    Ray ray{};
    ray.entity = 42;
    ray.physics = 123;
    ray.mask = 9;
    ray.foot.y = 7.12f;
    ray.down.y = -1;
    ray.below = 1;
    ray.above = 0.7f;
    ray.transform[5] = 1;
    ray.transform[13] = 7;
    Hit hits[2]{};
    auto* base = hits;
    auto* state = &node;
    uint8_t buffer[512]{};
    uint8_t* frame = buffer + 256;
    std::memcpy(frame - 0xb0, &base, sizeof base);
    std::memcpy(frame - 0x58, &state, sizeof state);
    int calls = 0;
    auto run = [&](unsigned index = 0, bool retiring = false) {
        inst.ns += 16666667;
        ray.foot.z += 0.07f;
        ray.transform[14] += 0.04f;
        std::memcpy(frame - 0x20, &ray, sizeof ray);
        const Hit raw{ray.foot, {0, 7, ray.foot.z}, {0, 1, 0}, 1, 1, 0xabcd};
        hits[index] = raw;
        apply_sample(Tap::Event{frame, &inst, &solver, index, 2, 0}, [&](const Ray& ahead) {
            ++calls;
            assert(ahead.mask == 9 && ahead.physics == 123 && ahead.entity == 42 && ahead.down.y == -1);
            assert(std::abs(ahead.foot.z - ray.foot.z - 0.24f) < 0.00001f);
            if (retiring) kcr::foot_lead_release_owner(5);  // outside the lock, must prevent the pending write
            return Hit{ahead.foot, {0, 7.35f, ahead.foot.z}, {0, 1, 0}, 1, 1, 0};
        });
        assert(hits[index].padding == 0xabcd);
        return std::memcmp(&raw, &hits[index], sizeof raw) != 0;
    };
    float y = 0;
    inst.kind = 3;
    assert(!run());
    inst.kind = 1;
    rec.guid = &other;
    assert(!run());
    rec.guid = &guid;
    solver += 64;  // same rejection bit, different solver
    assert(!run());
    solver -= 64;
    assert(!run(1) && live.empty());
    assert(!run() && !calls);
    assert(run() && calls == 1 && hits[0].point.y > 7 && hits[0].point.y < 7.35f);
    assert(target(42, 0, &y) == KILN_ERR_NOT_FOUND);
    post(nullptr, nullptr);
    assert(target(42, 0, &y) == KILN_OK && y == hits[0].point.y && target(42, 1, &y) == KILN_ERR_NOT_FOUND);
    post(nullptr, nullptr);
    assert(target(42, 0, &y) == KILN_ERR_NOT_FOUND);
    inst.ids[1] = off;
    assert(!run());
    inst.ids[1] = 1;
    node.enabled = 0;
    assert(!run());
    node.enabled = 1;
    assert(!run() && calls == 1);
    assert(run());
    KilnWorldEvent stop{};
    stop.kind = KILN_WORLD_CLIENT;
    stop.event = KILN_WORLD_STOPPING;
    world_event(&stop, nullptr);
    assert(live.empty() && !run());
    assert(!run(0, true) && calls == 3 && live.empty() && !solvers.load());
    assert(get(5, guid.data(), 0, &leg, &mode) == KILN_ERR_NOT_FOUND);
    kiln::retire::mark(5);
    assert(set(5, guid.data(), solver, legs, 2, 1, &off, 1) == KILN_ERR_REVOKED);
    post(nullptr, nullptr);
    assert(!hook);
    gf::bind(nullptr);
}
}  // namespace
int main() { adapter(); }
