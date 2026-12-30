// SPDX-License-Identifier: MIT
// gate: binder creatureState (client generic-foot worker and pass-one pose stack, docs/re/leg-solver.md)
#pragma once
#include <atomic>
#include "anim_time.h"
#include "leg_ground.h"
#include "leg_plan.h"

namespace kcr::legs {
using foot_job::Guid;
using foot_job::Ray;
using foot_job::read;
using foot_job::read_bytes;
using foot_lead::Hit;

struct Build {
    ground::Profile ground{};
    record_read::Layout records{};
    anim_time::Layout nodes{};
    uint8_t solver_kind{};
    uint64_t template_offset{}, kind{}, client_kind{}, entity{}, enabled{}, ids{}, time{}, state{}, two_pass{};
    uint64_t body{}, chains{}, hash{}, stride{}, weight{}, numbers{}, graph{}, rig{}, mixed{}, stack{};
    uint64_t depth{}, joints{}, frame{}, buffer{}, count{}, parents{};
};
inline bool resolve_fields(Build& b) {
    auto& r = b.records;
    struct Field { const char* key; uint64_t* dest; };
    const Field fields[] = {
        {"world.storage", &r.storage}, {"creatures/storage.entity_map", &r.entities},
        {"creatures/map.cap", &r.cap}, {"creatures/map.values", &r.values}, {"spawn/record.template", &b.template_offset},
        {"anim/instance.kind", &b.kind}, {"anim/instance.client_kind", &b.client_kind}, {"anim/instance.entity", &b.entity},
        {"anim/foot.enabled", &b.enabled}, {"anim/foot.time", &b.time}, {"anim/foot.ids", &b.ids}, {"anim/foot.state", &b.state},
        {"anim/instance.two_pass", &b.two_pass}, {"anim/instance.pose", &b.stack}, {"anim/stack.buffer", &b.buffer},
        {"anim/stack.depth", &b.depth}, {"anim/stack.joints", &b.joints}, {"anim/stack.frame", &b.frame},
        {"anim/hierarchy.count", &b.count}, {"anim/hierarchy.parents", &b.parents},
        {"anim/legs.body", &b.body}, {"anim/legs.chains", &b.chains}, {"anim/legs.hash", &b.hash},
        {"anim/legs.stride", &b.stride}, {"anim/legs.weight", &b.weight}, {"anim/legs.numbers", &b.numbers},
        {"anim/legs.graph", &b.graph}, {"anim/legs.rig", &b.rig}, {"anim/legs.mixed", &b.mixed}};
    for (const auto& field : fields) {
        int64_t n;
        if (g_api->constant(kstr(field.key), &n) != KILN_OK || n < 0 ||
            n > (field.dest == &b.state ? int64_t{UINT32_MAX} : field.dest == &r.storage ? 0x4000000 : 0x100000))
            return false;
        *field.dest = static_cast<uint64_t>(n);
    }
    auto& a = b.nodes;
    uint32_t count;
    struct NodeField { const char* key; uint32_t* dest; };
    const NodeField node_fields[] = {
        {"anim/instance.nodes", &a.nodes}, {"anim/instance.states", &a.states}, {"anim/instance.updates", &a.updates},
        {"anim/map.bits", &a.map_bits}, {"anim/map.keys", &a.map_keys}, {"anim/map.cap", &a.map_cap},
        {"anim/map.values", &a.map_values}, {"anim/map.count", &a.map_count}, {"anim/nodeval.def", &a.value_def},
        {"anim/nodeval.state", &a.value_state}, {"anim/node.stamp", &a.stamp}, {"anim/node.type", &a.type},
        {"anim/graph.nodes", &a.node_defs}, {"anim/graph.node_count", &count}};
    for (const auto& field : node_fields) {
        int64_t n;
        if (g_api->constant(kstr(field.key), &n) != KILN_OK || n < 0 || n > 0x100000) return false;
        *field.dest = static_cast<uint32_t>(n);
    }
    uintptr_t types = 0;
    int64_t solver_kind;
    if (!g_api->feature(kstr("creatures.reflection")) ||
        !seh_type_by_hash(fnv1a("keen::anim_graph::runtime_graph::AnimationNodeType"), &types) || !types ||
        !enum_value(types, "GenericFeetIKSolver", &solver_kind) || solver_kind < 0 || solver_kind > UINT8_MAX)
        return false;
    b.solver_kind = static_cast<uint8_t>(solver_kind);
    b.ground = ground::resolve();
    r.bits = a.map_bits;
    r.keys = a.map_keys;
    return a.map_cap == r.cap && a.map_values == r.values && a.node_defs + 4 == count && b.stride >= b.hash + 4 &&
           b.weight + sizeof(float) == b.enabled && b.stack < b.mixed;
}

struct Setup {
    Guid guid{};
    KilnOwner owner{};
    uint64_t generation{};
    uint32_t solver{}, strength{};
    Rig rig{};
    mutable std::atomic<uint32_t> tries{};  // sampled frames before the first plan
    mutable std::atomic<uint8_t> told{};    // 1 the log said why there is no plan, 2 it said that the legs run
};
struct Span { uintptr_t data; uint64_t count; };
struct Row { Quat rot; Vec3 pos; float pw; Vec3 scale; float sw; };
struct Body { int64_t x, y, z; Quat rot; Vec3 scale; };
// kiln-game-value: sigdb 48-byte mixed locals (@anim/Legs.mixed), and the 32.32 transform at anim/legs.body.
static_assert(sizeof(Row) == 48 && offsetof(Body, scale) == 40 && sizeof(Span) == 16);
struct Work {
    Joint mixed[max_joints], scratch[max_joints];
    Row raw[max_joints];
    uint16_t parents[max_joints];
    Quat originals[max_turns];
};
inline uint64_t identity(uintptr_t instance) {
    // Opaque equality token. Never recover or dereference an address from a previous callback.
    return static_cast<uint64_t>(instance) * 0x9e3779b97f4a7c15ull;
}
inline bool matches(const Build& b, uintptr_t inst, uint32_t& entity) {
    uint8_t kind, two;
    return inst && read(inst + b.kind, kind) && kind == b.client_kind && read(inst + b.two_pass, two) && two == 1 &&
           read(inst + b.entity, entity) && entity;
}
inline bool stamp(const Build& b, uintptr_t inst, Stamp& key, FrameInput& f) {
    Body body;
    if (!read(inst + b.graph, key.graph) || !key.graph || !read(inst + b.rig, key.rig) || !key.rig ||
        !read(inst + b.nodes.updates, key.counter) || !read(inst + b.time, key.ns) || key.ns < 0 || key.ns == INT64_MAX ||
        !read(inst + b.body, body) || !unit(body.rot) || !uniform(body.scale)) return false;
    key.instance = identity(inst);
    f.body_pos = {fixed_to_m(body.x), fixed_to_m(body.y), fixed_to_m(body.z)};
    f.body_rot = normalized(body.rot);
    f.body_scale = body.scale;
    return true;
}
inline bool offset_ptr(uintptr_t base, int32_t rel, uintptr_t& out) {
    if (!base || !rel) return false;
    if (rel > 0) {
        const auto d = static_cast<uintptr_t>(rel);
        if (d > UINTPTR_MAX - base) return false;
        out = base + d;
    } else {
        const auto d = static_cast<uintptr_t>(-static_cast<int64_t>(rel));
        if (d > base) return false;
        out = base - d;
    }
    return out != 0;
}
inline bool enabled(const Build& b, const Setup& s, uintptr_t inst, uintptr_t node, FrameInput& f, bool committing,
                    uint32_t counter) {
    struct Id { uint32_t name, value; } ids[4];
    if (!node || !read(inst + b.ids, ids)) return false;
    if (committing) {
        // Pass 1 updates GenericFeetIKSolver's enable flag and internal weight ramp after the ray worker.
        uint8_t on, ready;
        float weight;
        uint32_t update;
        if (!read(node + b.enabled, on) || on != 1 || !read(node + b.enabled + 1, ready) || ready != 1 ||
            !read(node + b.weight, weight) || !(weight > 0 && weight <= 1) ||
            !read(node + b.nodes.stamp, update) || update != counter) return false;
    }
    bool found = false;
    for (auto id : ids) if (id.name == b.state) {
        found = true;
        f.state_id = id.value;
        break;
    }
    const auto& c = s.rig.config;
    if (!found && c.off_state_count) return false;
    for (int i = 0; i < c.off_state_count; ++i) if (c.off_states[i] == f.state_id) return false;
    f.weight = 1.f;
    if (!s.strength) return true;
    // kiln-game-value: sigdb @anim/Legs.inputs pins sixteen 8-byte name/float pairs, terminated early by name 0.
    struct Number { uint32_t name; float value; } inputs[16];
    if (!read(inst + b.numbers, inputs)) return false;
    for (auto n : inputs) {
        if (!n.name) break;
        if (n.name != s.strength) continue;
        if (!std::isfinite(n.value) || n.value <= 0) return false;
        f.weight = std::min(n.value, 1.f);
        return f.weight > 0;
    }
    return false;
}

// Both callbacks resolve each definition chain hash across the instance's IK chains
// (matching GenericFeetIKSolver) and check every u16 index against the registered sidecar.
inline bool layout(const Build& b, const Setup& s, uintptr_t inst, uintptr_t def) {
    const auto& cfg = s.rig.config;
    Span chains;
    uint32_t id, count;
    uint8_t kind;
    int32_t rel;
    uintptr_t list = 0;
    if (!def || def > UINTPTR_MAX - 16 || !read(def, id) || id != s.solver || !read(def + b.nodes.type, kind) ||
        kind != b.solver_kind) return false;
    // kiln-game-value: sigdb definition+8 relative list / +12 count pinned by the generic worker and anim/LegChains.
    if (!read(def + 8, rel) || !offset_ptr(def + 8, rel, list) || !read(def + 12, count) ||
        count != static_cast<uint32_t>(cfg.leg_count) || !read(inst + b.chains, chains) || !chains.data ||
        chains.count < count || chains.count > UINT8_MAX || chains.data > UINTPTR_MAX - chains.count*b.stride) return false;
    uint32_t hashes[kMaxLegs];
    if (!read_bytes(list, hashes, count * sizeof(uint32_t))) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const auto& l = cfg.legs[i];
        uintptr_t chain = 0;
        for (uint64_t c = 0; c < chains.count; ++c) {
            const uintptr_t entry = chains.data + c*b.stride;
            uint32_t hash;
            if (!read(entry + b.hash, hash)) return false;
            if (hash == hashes[i]) {
                chain = entry;
                break;
            }
        }
        Span indices;
        uint16_t joints[kMaxChainJoints];
        if (!chain || !read(chain, indices) || indices.count != l.joint_count ||
            !read_bytes(indices.data, joints, indices.count * sizeof(uint16_t))) return false;
        for (int k = 0; k < l.joint_count; ++k) if (joints[k] != l.joints[k]) return false;
    }
    return true;
}
inline bool hierarchy_of(const Build& b, const Rig& r, uintptr_t inst, uint16_t* parents) {
    uintptr_t hierarchy, table = 0;
    uint32_t count;
    int32_t rel;
    if (!read(inst + b.stack, hierarchy) || !hierarchy || !read(hierarchy + b.count, count) ||
        count != static_cast<uint32_t>(r.count) || !read(hierarchy + b.parents, rel) ||
        !offset_ptr(hierarchy + b.parents, rel, table)) return false;
    return read_bytes(table, parents, count * sizeof(uint16_t));
}
inline bool mixed_pose(const Build& b, const Rig& r, uintptr_t inst, Work& w, Span& mixed) {
    const auto count = static_cast<uint32_t>(r.count);
    if (!read(inst + b.mixed, mixed) || !mixed.data || mixed.count != count ||
        !read_bytes(mixed.data, w.raw, count * sizeof(Row))) return false;
    for (int j = 0; j < r.count; ++j) {
        const auto& v = w.raw[j];
        w.mixed[j] = {w.parents[j] == UINT16_MAX ? -1 : static_cast<int>(w.parents[j]), v.rot, v.pos, v.scale};
    }
    return true;
}
inline bool top_frame(const Build& b, const Rig& r, uintptr_t stack, const Span& mixed, Work& w, uintptr_t& top) {
    uint64_t depth, stride, bytes;
    Span buffer;
    if (!read(stack + b.depth, depth) || !depth || !read(stack + b.joints, stride) || stride != ((mixed.count + 3) & ~3ull) ||
        !read(stack + b.frame, bytes) || bytes != stride * sizeof(Row) + sizeof(Quat) ||
        !read(stack + b.buffer, buffer) || !buffer.data || depth > buffer.count / bytes ||
        buffer.data > UINTPTR_MAX - buffer.count) return false;
    top = buffer.data + (depth-1)*bytes;
    if (top < mixed.data + mixed.count*sizeof(Row) && mixed.data < top + bytes) return false;
    // Copy only. Validate the final pose before the first write. The fourth lanes stay on the stack.
    const size_t lane = stride * sizeof(Quat);
    if (!read_bytes(top, w.raw, lane*3)) return false;
    const auto* raw = reinterpret_cast<const uint8_t*>(w.raw);
    for (int j = 0; j < r.count; ++j) {
        auto& out = w.scratch[j];
        out.parent = w.mixed[j].parent;
        const auto* p = raw + j*sizeof(Quat);
        std::memcpy(&out.rot, p, sizeof(Quat));
        std::memcpy(&out.pos, p + lane, sizeof(Vec3));
        std::memcpy(&out.scale, p + 2*lane, sizeof(Vec3));
        if (r.slot[j]) w.originals[r.slot[j]-1] = out.rot;
    }
    return true;
}
inline bool write_turns(const Rig& r, uintptr_t top, const Work& w, const Plan& p) {
    int written[max_turns], n = 0;
    for (int i = 0; i < r.config.leg_count; ++i) {
        if (!p.output.active && p.complete[i]) continue;
        const auto& l = r.config.legs[i];
        for (int k = 0; k < l.joint_count; ++k) {
            const int j = l.joints[k], at = r.slot[j]-1;
            if (!std::memcmp(&w.originals[at], &p.turns[at], sizeof(Quat))) continue;
            written[n++] = j;
            if (seh_write(reinterpret_cast<void*>(top + j*sizeof(Quat)), &p.turns[at], sizeof(Quat))) continue;
            while (n) {
                const int old = written[--n];
                seh_write(reinterpret_cast<void*>(top + old*sizeof(Quat)), &w.originals[r.slot[old]-1], sizeof(Quat));
            }
            return false;
        }
    }
    return true;
}
}  // namespace kcr::legs
