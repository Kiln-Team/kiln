// SPDX-License-Identifier: MIT
// Host unit + mutation tests for strand_file_core.h (.kbones KBN1 + optional KST1 strand block with bind and 1-2 bodies +
// optional KRG1 rig block with bone flags, springs and, without a KST1, the bind pose, the rests and the routes).
// Built and run under ASan+UBSan by native/services/visuals/tests/run.sh.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <random>
#include <string>
#include <vector>

#include "strand_file_core.h"

static_assert(kst::kSettingsFloats == 32, "solver v1 Settings has 32 floats");
static_assert(kst::kSpringFloats == 22, "spring motion v1 has 18 settings and the frame's four floats");

namespace {

using Bytes = std::vector<uint8_t>;

int g_fail = 0;
int g_checks = 0;

void check(bool ok, const char* msg) {
    ++g_checks;
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_fail;
    }
}

bool near(float a, float b, float eps = 1e-5f) { return std::fabs(a - b) <= eps; }

void push_u16(Bytes& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xffu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
}

void push_u32(Bytes& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xffu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xffu));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xffu));
}

void push_f32(Bytes& out, float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof bits);
    push_u32(out, bits);
}

void patch_u16(Bytes& out, size_t at, uint16_t v) {
    out[at] = static_cast<uint8_t>(v & 0xffu);
    out[at + 1] = static_cast<uint8_t>((v >> 8) & 0xffu);
}

void patch_u32(Bytes& out, size_t at, uint32_t v) {
    out[at] = static_cast<uint8_t>(v & 0xffu);
    out[at + 1] = static_cast<uint8_t>((v >> 8) & 0xffu);
    out[at + 2] = static_cast<uint8_t>((v >> 16) & 0xffu);
    out[at + 3] = static_cast<uint8_t>((v >> 24) & 0xffu);
}

void patch_f32(Bytes& out, size_t at, float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof bits);
    patch_u32(out, at, bits);
}

kop::Uuid make_uuid(uint8_t seed) {
    kop::Uuid u{};
    for (size_t i = 0; i < u.size(); ++i) u[i] = static_cast<uint8_t>(seed + i * 7u + 1u);
    return u;
}

kst::Settings default_hair_settings() {
    kst::Settings s{};
    s.bend_stiffness = {13.3f, 9.4f, 7.4f};
    s.damping = {8.2f, 5.6f, 4.0f};
    s.lag = {1.1f, 1.28f, 1.5f};
    s.gravity_scale = {0.92f, 0.92f, 0.92f};
    s.inertia = {1.0f, 1.0f, 1.0f};
    s.wind = {0.5f, 0.5f, 0.5f};
    s.radius = {0.006f, 0.006f, 0.006f};
    s.cohesion = {0.23f, 0.23f, 0.23f};
    s.delay = 0.14f;
    s.drag = 0.86f;
    s.angular = 1.2f;
    s.max_slope = 0.8f;
    s.lift = 0.64f;
    s.axis_response = {11.4f, 1.0f, 2.8f};
    return s;
}

struct PoseDef {
    float turn[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float place[3] = {0.0f, -0.05f, 0.0f};
};

struct BoneDef {
    std::string name;
    uint16_t parent = 17;  // j17_Head
    uint16_t flags = 0;
    float pos[3] = {0.0f, -0.05f, 0.0f};
    float rot[4] = {0.0f, 0.0f, 0.0f, 1.0f};
};

std::vector<PoseDef> bind_from_bones(const std::vector<BoneDef>& bones) {
    std::vector<PoseDef> out;
    out.reserve(bones.size());
    for (const BoneDef& b : bones) {
        PoseDef p{};
        std::memcpy(p.turn, b.rot, sizeof p.turn);
        std::memcpy(p.place, b.pos, sizeof p.place);
        out.push_back(p);
    }
    return out;
}

Bytes build_kbn1(const std::vector<BoneDef>& bones, uint16_t set_flags = 0, uint32_t number = 0x42424242u) {
    Bytes out;
    out.insert(out.end(), {'K', 'B', 'N', '1'});
    push_u16(out, 1);
    push_u16(out, static_cast<uint16_t>(kst::kGameJoints));
    push_u16(out, static_cast<uint16_t>(bones.size()));
    push_u16(out, set_flags);
    const kop::Uuid skel = make_uuid(0x10);
    out.insert(out.end(), skel.begin(), skel.end());
    out.insert(out.end(), 16, 0);
    push_u32(out, number);

    const size_t names_start = kop::kSetHeaderBytes + bones.size() * kop::kSetBoneBytes;
    Bytes names_blob;
    for (const BoneDef& b : bones) {
        push_u16(out, b.parent);
        push_u16(out, b.flags);
        push_f32(out, b.rot[0]);
        push_f32(out, b.rot[1]);
        push_f32(out, b.rot[2]);
        push_f32(out, b.rot[3]);
        push_f32(out, b.pos[0]);
        push_f32(out, b.pos[1]);
        push_f32(out, b.pos[2]);
        push_f32(out, 1.0f);
        push_f32(out, 1.0f);
        push_f32(out, 1.0f);
        push_u32(out, static_cast<uint32_t>(names_start + names_blob.size()));
        names_blob.insert(names_blob.end(), b.name.begin(), b.name.end());
        names_blob.push_back(0);
    }
    out.insert(out.end(), names_blob.begin(), names_blob.end());
    return out;
}

struct StrandDef {
    uint16_t root = 102;
    uint16_t tip = 103;
    uint32_t collider_mask = 0;
    uint16_t body_shapes = kst::kAllBodyShapes;
    kst::Settings settings = default_hair_settings();
    std::vector<float> extra_settings = {};
    uint8_t support_kind = kst::kSupportNone;
    uint8_t support_index = 0;
    uint16_t strand_reserved = 0;
    kst::Vec3 outward = {};
};

struct BodyDef {
    std::vector<PoseDef> rest = {};  // written only for body index 1 (female)
    std::vector<StrandDef> strands = {};
    std::vector<kst::Collider> colliders = {};
    uint32_t reserved = 0;
};

void push_pose(Bytes& out, const std::vector<PoseDef>& pose) {
    for (const PoseDef& p : pose) {
        for (float f : p.turn) push_f32(out, f);
        for (float f : p.place) push_f32(out, f);
    }
}

Bytes build_kst1_bodies(const std::vector<PoseDef>& bind, const std::vector<BodyDef>& bodies,
                        const std::vector<kst::Route>& routes, uint16_t ext_ver = kst::kExtVersion,
                        uint16_t solver_ver = kst::kSolverVersion, uint32_t set_flags = 0, uint32_t set_reserved = 0) {
    Bytes payload;
    push_u16(payload, static_cast<uint16_t>(bodies.size()));
    push_u16(payload, static_cast<uint16_t>(routes.size()));
    push_u32(payload, set_flags);
    push_u32(payload, set_reserved);
    push_pose(payload, bind);

    for (size_t bi = 0; bi < bodies.size(); ++bi) {
        const BodyDef& body = bodies[bi];
        push_u16(payload, static_cast<uint16_t>(body.strands.size()));
        push_u16(payload, static_cast<uint16_t>(body.colliders.size()));
        push_u32(payload, body.reserved);
        if (bi > 0) push_pose(payload, body.rest);
        for (const StrandDef& s : body.strands) {
            std::array<float, kst::kSettingsFloats> flat{};
            kst::pack_settings(s.settings, flat);
            const uint16_t count = static_cast<uint16_t>(flat.size() + s.extra_settings.size());
            push_u16(payload, s.root);
            push_u16(payload, s.tip);
            push_u32(payload, s.collider_mask);
            push_u16(payload, s.body_shapes);
            push_u16(payload, count);
            payload.push_back(s.support_kind);
            payload.push_back(s.support_index);
            push_u16(payload, s.strand_reserved);
            push_f32(payload, s.outward.x);
            push_f32(payload, s.outward.y);
            push_f32(payload, s.outward.z);
            for (float f : flat) push_f32(payload, f);
            for (float f : s.extra_settings) push_f32(payload, f);
        }
        for (const kst::Collider& c : body.colliders) {
            push_u16(payload, c.joint_a);
            push_u16(payload, c.joint_b);
            push_f32(payload, c.a.x);
            push_f32(payload, c.a.y);
            push_f32(payload, c.a.z);
            push_f32(payload, c.b.x);
            push_f32(payload, c.b.y);
            push_f32(payload, c.b.z);
            push_f32(payload, c.radius);
        }
    }
    for (const kst::Route& r : routes) {
        payload.insert(payload.end(), r.source.begin(), r.source.end());
        payload.insert(payload.end(), r.companion.begin(), r.companion.end());
    }

    Bytes block;
    block.insert(block.end(), {'K', 'S', 'T', '1'});
    push_u16(block, ext_ver);
    push_u16(block, solver_ver);
    push_u32(block, static_cast<uint32_t>(payload.size()));
    block.insert(block.end(), payload.begin(), payload.end());
    return block;
}

// Single-body helper where bind equals the KBN1 bone rows.
Bytes build_kst1_block(const std::vector<BoneDef>& bones, const std::vector<StrandDef>& strands,
                       const std::vector<kst::Collider>& colliders, const std::vector<kst::Route>& routes,
                       uint16_t ext_ver = kst::kExtVersion, uint16_t solver_ver = kst::kSolverVersion,
                       uint32_t set_flags = 0, uint32_t set_reserved = 0) {
    BodyDef b0{};
    b0.strands = strands;
    b0.colliders = colliders;
    return build_kst1_bodies(bind_from_bones(bones), {b0}, routes, ext_ver, solver_ver, set_flags, set_reserved);
}

Bytes append_bytes(Bytes a, const Bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

struct SpringDef {
    uint16_t joint = 102;
    kst::SpringSettings settings = {};
    uint32_t flags = 0;
    std::vector<float> extra_settings = {};
    int count = -1;  // the number written; -1: as many as there are
};

// DESIGN's defaults, and a frame that is a turn of 90 degrees about x.
kst::SpringSettings ear_spring() {
    kst::SpringSettings s{};
    s.omega = 16.0f;
    s.damping = 0.85f;
    s.inertia = {1.0f, 1.0f, 1.0f};
    s.max_tilt = 10.0f;
    s.max_squash = 0.05f;
    s.min_offset = {-0.02f, -0.02f, -0.02f};
    s.max_offset = {0.02f, 0.02f, 0.02f};
    s.frame = {std::sqrt(0.5f), 0.0f, 0.0f, std::sqrt(0.5f)};
    return s;
}

struct RigDef {
    std::vector<uint8_t> bone_flags;
    std::vector<std::vector<SpringDef>> bodies = {{}};
    bool has_rests = true;
    std::vector<PoseDef> bind = {}, female = {};  // written when has_rests
    std::vector<kst::Route> routes = {};
    uint16_t version = kst::kRigVersion, solver = kst::kSpringSolverVersion, reserved16 = 0, body_reserved = 0;
    uint32_t extra_flags = 0, reserved32 = 0;
    uint8_t padding = 0;
    std::string follows = {};  // flag 2 and the name at the end, when there is one
    int follows_length = -1;   // the length it says, when not its own
    uint8_t follows_padding = 0;
};

// The block as DESIGN describes it, written here without the reader's own constants where a number is part of the format.
Bytes build_krg1(const RigDef& d) {
    Bytes payload;
    push_u16(payload, static_cast<uint16_t>(d.bodies.size()));
    push_u16(payload, d.reserved16);
    push_u32(payload, (d.has_rests ? 1u : 0u) | (d.follows.empty() ? 0u : 2u) | d.extra_flags);
    push_u32(payload, static_cast<uint32_t>(d.routes.size()));
    push_u32(payload, d.reserved32);
    payload.insert(payload.end(), d.bone_flags.begin(), d.bone_flags.end());
    while (payload.size() % 4) payload.push_back(d.padding);
    if (d.has_rests) {
        push_pose(payload, d.bind);
        if (d.bodies.size() > 1) push_pose(payload, d.female);
    }
    for (const auto& springs : d.bodies) {
        push_u16(payload, static_cast<uint16_t>(springs.size()));
        push_u16(payload, d.body_reserved);
        for (const SpringDef& sp : springs) {
            std::array<float, kst::kSpringFloats> flat{};
            kst::pack_spring(sp.settings, flat);
            push_u16(payload, sp.joint);
            push_u16(payload, static_cast<uint16_t>(sp.count >= 0 ? static_cast<size_t>(sp.count) : 22 + sp.extra_settings.size()));
            push_u32(payload, sp.flags);
            for (float f : flat) push_f32(payload, f);
            for (float f : sp.extra_settings) push_f32(payload, f);
        }
    }
    for (const kst::Route& r : d.routes) {
        payload.insert(payload.end(), r.source.begin(), r.source.end());
        payload.insert(payload.end(), r.companion.begin(), r.companion.end());
    }
    if (!d.follows.empty()) {
        push_u16(payload, static_cast<uint16_t>(d.follows_length >= 0 ? static_cast<size_t>(d.follows_length) : d.follows.size()));
        payload.insert(payload.end(), d.follows.begin(), d.follows.end());
        while (payload.size() % 4) payload.push_back(d.follows_padding);
    }
    Bytes block;
    block.insert(block.end(), {'K', 'R', 'G', '1'});
    push_u16(block, d.version);
    push_u16(block, d.solver);
    push_u32(block, static_cast<uint32_t>(payload.size()));
    return append_bytes(std::move(block), payload);
}

void expect_refuse(const Bytes& data, const char* label, const char* expect_substr = nullptr) {
    kst::File sentinel;
    sentinel.set.number = 0xdeadbeefu;
    sentinel.has_strands = true;
    sentinel.names.push_back("untouched");
    const char* why = nullptr;
    const bool ok = kst::parse(data.data(), data.size(), sentinel, &why);
    check(!ok, label);
    check(why != nullptr && why[0] != '\0', label);
    if (expect_substr && why) {
        if (std::strstr(why, expect_substr) == nullptr) {
            std::fprintf(stderr, "FAIL (%s): expected reason containing '%s', got '%s'\n", label, expect_substr, why);
            ++g_fail;
        }
    }
    check(sentinel.set.number == 0xdeadbeefu && sentinel.names.size() == 1 && sentinel.names[0] == "untouched",
          "refusal leaves output File untouched");
}

void test_plain_kbn1() {
    const std::vector<BoneDef> bones = {{"ear_l", 17, 0}, {"ear_tip", 102, 1}};
    const Bytes raw = build_kbn1(bones, 0);
    kst::File f;
    const char* why = nullptr;
    check(kst::parse(raw.data(), raw.size(), f, &why), why ? why : "plain KBN1 parses");
    check(!f.has_strands, "plain KBN1 has_strands == false");
    check(f.own() == 2 && f.names.size() == 2 && f.names[0] == "ear_l" && f.names[1] == "ear_tip",
          "plain KBN1 bone names parsed");
    check(f.bind.empty() && f.bodies.empty() && f.routes.empty(), "plain KBN1 bind/bodies/routes empty");
    check(f.body(false).strands.empty() && f.body(true).strands.empty(), "plain KBN1 body() safe");

    const Bytes sw = build_kbn1({{"tail_1", 17, 1}, {"tail_2", 102, 1}}, 1);
    kst::File fsw;
    check(kst::parse(sw.data(), sw.size(), fsw, &why), why ? why : "swings_only plain KBN1 parses");
    check(!fsw.has_strands && fsw.set.swings_only, "swings_only preserved");
}

void test_minimal_2_bone_and_max_153_bone() {
    const std::vector<BoneDef> b2 = {{"s_0", 17, 0}, {"s_1", 102, 0}};
    const Bytes raw2 = append_bytes(build_kbn1(b2), build_kst1_block(b2, {{102, 103}}, {}, {}));
    kop::Set base;
    kst::File f2;
    const char* why = nullptr;
    check(kop::Set::parse(raw2.data(), raw2.size(), base, &why), "kop::Set::parse accepts KBN1+KST1");
    check(kst::parse(raw2.data(), raw2.size(), f2, &why), why ? why : "2-bone strand parses");
    check(f2.has_strands && f2.bind.size() == 2 && f2.bodies.size() == 1, "2-bone bind and 1 body");
    check(&f2.body(false) == &f2.bodies[0] && &f2.body(true) == &f2.bodies[0], "1-body file: body(true) falls back to body 0");
    check(f2.bodies[0].rest.size() == 2 && near(f2.bodies[0].rest[0].place[1], -0.05f), "body 0 rest filled from KBN1");
    check(f2.bodies[0].strands.size() == 1 && f2.bodies[0].strands[0].uses_body() &&
              f2.bodies[0].strands[0].body_shapes == kst::kAllBodyShapes,
          "2-bone strand fields");
    check(f2.bodies[0].strands[0].uses_body_shape(0) && f2.bodies[0].strands[0].uses_body_shape(15) &&
              !f2.bodies[0].strands[0].uses_body_shape(16),
          "2-bone uses_body_shape accessor");
    const auto chain2 = f2.strand_bones(0);
    check(chain2.size() == 2 && chain2[0] == 102 && chain2[1] == 103, "2-bone strand_bones");

    // 153 bones in one strand
    std::vector<BoneDef> b153;
    b153.reserve(kst::kMaxOwn);
    for (uint32_t i = 0; i < kst::kMaxOwn; ++i)
        b153.push_back({"b_" + std::to_string(i), static_cast<uint16_t>(i == 0 ? 17 : kst::kGameJoints + i - 1), 0});
    const Bytes raw153 = append_bytes(
        build_kbn1(b153), build_kst1_block(b153, {{102, static_cast<uint16_t>(kst::kGameJoints + kst::kMaxOwn - 1)}}, {}, {}));
    kst::File f153;
    check(kst::parse(raw153.data(), raw153.size(), f153, &why), why ? why : "153-bone strand parses");
    check(f153.bind.size() == 153 && f153.body(false).rest.size() == 153, "153-bone bind and rest");
    const auto chain153 = f153.strand_bones(0);
    check(chain153.size() == 153 && chain153.front() == 102 && chain153.back() == 254, "153-bone strand_bones");
}

void test_separate_bind_and_two_bodies() {
    // 4 own bones: two independent 2-bone chains under j17_Head.
    // KBN1 carries body 0's resting pose (bent 30 deg about X); KST1 bind is straight;
    // body 1 (female) has a 44 deg resting pose, only 1 strand (leaving bones 104, 105 unowned in body 1!),
    // different support, and its own collider.
    const float s15 = std::sin(0.26179939f), c15 = std::cos(0.26179939f);  // 30 deg
    const float s22 = std::sin(0.38397244f), c22 = std::cos(0.38397244f);  // 44 deg
    const std::vector<BoneDef> rest0_bones = {
        {"l0", 17, 0, {0.04f, -0.04f, -0.05f}, {s15, 0.0f, 0.0f, c15}},
        {"l1", 102, 0, {0.0f, -0.28f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}},
        {"f0", 17, 0, {0.07f, -0.04f, 0.03f}, {0.0f, 0.0f, 0.0f, 1.0f}},
        {"f1", 104, 0, {0.0f, -0.20f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}},
    };
    const std::vector<PoseDef> bind = {
        {{0.0f, 0.0f, 0.0f, 1.0f}, {0.04f, -0.04f, -0.05f}},
        {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, -0.28f, 0.0f}},
        {{0.0f, 0.0f, 0.0f, 1.0f}, {0.07f, -0.04f, 0.03f}},
        {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, -0.20f, 0.0f}},
    };
    const std::vector<PoseDef> rest1_female = {
        {{s22, 0.0f, 0.0f, c22}, {0.04f, -0.04f, -0.05f}},
        {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, -0.28f, 0.0f}},
        {{0.0f, 0.0f, 0.0f, 1.0f}, {0.07f, -0.04f, 0.03f}},
        {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, -0.20f, 0.0f}},
    };

    BodyDef b0{};
    StrandDef b0_s0{102, 103, 0u, kst::kAllBodyShapes};
    b0_s0.support_kind = kst::kSupportBodyShape;
    b0_s0.support_index = 9;
    b0_s0.outward = {0.0f, 0.0f, -1.0f};
    StrandDef b0_s1{104, 105, 0u, 0xFE1Fu};
    b0_s1.outward = {0.0f, 0.0f, -1.0f};
    b0.strands = {b0_s0, b0_s1};

    BodyDef b1{};
    b1.rest = rest1_female;
    StrandDef b1_s0{102, 103, 1u, 0xFE1Fu};
    b1_s0.support_kind = kst::kSupportBodyShape;
    b1_s0.support_index = 12;
    b1_s0.settings.bend_stiffness = {11.0f, 8.0f, 5.0f};
    b1.strands = {b1_s0};
    b1.colliders = {{17, 17, {0.0f, 0.1f, 0.0f}, {0.0f, 0.1f, 0.0f}, 0.08f}};

    const Bytes kbn = build_kbn1(rest0_bones);
    const Bytes raw = append_bytes(kbn, build_kst1_bodies(bind, {b0, b1}, {{make_uuid(1), make_uuid(2)}}));
    kst::File f;
    const char* why = nullptr;
    check(kst::parse(raw.data(), raw.size(), f, &why), why ? why : "2-body KST1 with separate bind and female rest parses");
    check(f.has_strands && f.bind.size() == 4 && f.bodies.size() == 2, "2 bodies + 4 bind joints");
    check(&f.body(false) == &f.bodies[0] && &f.body(true) == &f.bodies[1], "body(false) -> 0, body(true) -> 1");
    check(near(f.bind[0].turn[0], 0.0f) && near(f.bind[0].turn[3], 1.0f) && near(f.bind[0].size[0], 1.0f),
          "bind pose preserved separately from rest");
    check(near(f.body(false).rest[0].turn[0], s15) && near(f.body(false).rest[0].turn[3], c15),
          "body 0 rest matches KBN1");
    check(near(f.body(true).rest[0].turn[0], s22) && near(f.body(true).rest[0].turn[3], c22),
          "body 1 female rest parsed");
    check(f.body(false).strands.size() == 2 && f.body(false).colliders.empty(), "body 0 strands/colliders");
    check(f.body(true).strands.size() == 1 && f.body(true).colliders.size() == 1, "body 1 strands/colliders");
    check(f.body(false).strands[0].support_index == 9 && f.body(true).strands[0].support_index == 12,
          "per-body support preserved");
    check(near(f.body(true).strands[0].settings.bend_stiffness.root, 11.0f), "per-body settings preserved");

    // Truncating at every byte of the 2-body KST1 fails cleanly
    for (size_t cut = kbn.size() + 1; cut < raw.size(); ++cut) {
        Bytes trunc(raw.begin(), raw.begin() + static_cast<ptrdiff_t>(cut));
        expect_refuse(trunc, "truncated 2-body KST1 refused");
    }
}

void test_max_strands_colliders_and_routes() {
    std::vector<BoneDef> bones;
    std::vector<StrandDef> strands;
    for (uint32_t i = 0; i < kst::kMaxStrands; ++i) {
        const uint16_t root = static_cast<uint16_t>(kst::kGameJoints + i * 2);
        const uint16_t tip = static_cast<uint16_t>(root + 1);
        bones.push_back({"r_" + std::to_string(i), 17, 0});
        bones.push_back({"t_" + std::to_string(i), root, 0});
        StrandDef sd;
        sd.root = root;
        sd.tip = tip;
        sd.collider_mask = (i == 0) ? 0xffffffffu : (i == kst::kMaxStrands - 1 ? 0x80000000u : (1u << (i % 32)));
        sd.body_shapes = 0;
        strands.push_back(sd);
    }
    std::vector<kst::Collider> colliders;
    for (uint32_t ci = 0; ci < kst::kMaxColliders; ++ci) {
        kst::Collider c{};
        if (ci % 2 == 0) {
            c.joint_a = c.joint_b = static_cast<uint16_t>(ci < 16 ? 17 : 15);
            c.a = c.b = {0.0f, 0.1f * static_cast<float>(ci), 0.0f};
        } else {
            c.joint_a = 15;
            c.joint_b = 17;
            c.a = {0.0f, 0.0f, 0.0f};
            c.b = {0.0f, 0.25f, 0.02f};
        }
        c.radius = 0.05f + 0.01f * static_cast<float>(ci);
        colliders.push_back(c);
    }
    const std::vector<kst::Route> routes = {
        {make_uuid(1), make_uuid(101)},
        {make_uuid(2), make_uuid(102)},
        {make_uuid(3), make_uuid(103)},
    };

    const Bytes raw = append_bytes(build_kbn1(bones), build_kst1_block(bones, strands, colliders, routes));
    kst::File f;
    const char* why = nullptr;
    check(kst::parse(raw.data(), raw.size(), f, &why), why ? why : "76 strands + 32 colliders + routes parse");
    const auto& b0 = f.body(false);
    check(b0.strands.size() == 76 && b0.colliders.size() == 32 && f.routes.size() == 3, "max table counts");
    check(b0.strands[0].collider_mask == 0xffffffffu && b0.strands[75].collider_mask == 0x80000000u, "32-bit collider masks");
    check(b0.colliders[0].is_sphere() && !b0.colliders[1].is_sphere(), "sphere vs capsule detection");
    const kst::Route* found = f.find_route(make_uuid(2));
    check(found != nullptr && found->companion == make_uuid(102), "find_route hit");
    check(f.find_route(make_uuid(99)) == nullptr, "find_route miss");

    // 16 own colliders with body + supports + 17-with-body refusal
    {
        const std::vector<BoneDef> b6 = {{"a0", 17}, {"a1", 102}, {"b0", 17}, {"b1", 104}, {"c0", 17}, {"c1", 106}};
        std::vector<kst::Collider> c16(colliders.begin(), colliders.begin() + 16);
        StrandDef s0{102, 103, 0u, kst::kAllBodyShapes};
        StrandDef s1{104, 105, 0xffffu, 0u};
        s1.support_kind = kst::kSupportOwnCollider;
        s1.support_index = 15;
        s1.outward = {-0.5f, 0.25f, 0.8f};
        StrandDef s2{106, 107, 0u, 0x0002u};
        s2.support_kind = kst::kSupportBodyShape;
        s2.support_index = 15;
        s2.outward = {0.0f, 0.0f, -1.0f};

        const Bytes ok16 = append_bytes(build_kbn1(b6), build_kst1_block(b6, {s0, s1, s2}, c16, {}));
        kst::File f16;
        check(kst::parse(ok16.data(), ok16.size(), f16, &why), why ? why : "16 own colliders with body + supports parse");
        const auto& fb = f16.body(false);
        check(fb.strands.size() == 3 && fb.colliders.size() == 16, "16-with-body counts");
        check(fb.strands[2].body_shapes == 0x0002u && fb.strands[2].uses_body() &&
                  fb.strands[2].uses_body_shape(1) && !fb.strands[2].uses_body_shape(15),
              "partial body_shapes mask accessor");

        std::vector<kst::Collider> c17(colliders.begin(), colliders.begin() + 17);
        StrandDef s_high{102, 103, 0u, 0x8000u};
        const Bytes bad17 = append_bytes(build_kbn1(b6), build_kst1_block(b6, {s_high, s1}, c17, {}));
        expect_refuse(bad17, "17 own colliders with partial body_shapes refused", "16");
        expect_refuse(bad17, "17 own colliders with partial body_shapes names 32 too", "32");
    }
}

void test_dependent_strands() {
    const std::vector<BoneDef> bones = {
        {"c0", 17}, {"c1", 102}, {"c2", 103}, {"d0", 103}, {"d1", 105}, {"br", 104}, {"i0", 107}, {"i1", 108},
    };
    const StrandDef s_carrier{102, 104};
    const StrandDef s_direct{105, 106};
    const StrandDef s_indirect{108, 109};

    {
        const Bytes raw = append_bytes(build_kbn1(bones), build_kst1_block(bones, {s_carrier, s_direct, s_indirect}, {}, {}));
        kst::File f;
        const char* why = nullptr;
        check(kst::parse(raw.data(), raw.size(), f, &why), why ? why : "dependent strands carrier-first parses");
        check(f.body(false).strands.size() == 3, "3 dependent strands parsed");
    }
    expect_refuse(append_bytes(build_kbn1(bones), build_kst1_block(bones, {s_direct, s_carrier}, {}, {})),
                  "direct dependent before carrier refused", "carrying strand");
    expect_refuse(append_bytes(build_kbn1(bones), build_kst1_block(bones, {s_indirect, s_carrier}, {}, {})),
                  "indirect dependent before carrier refused", "carrying strand");
}

void test_extra_settings_forward_compat() {
    const std::vector<BoneDef> bones = {{"s0", 17}, {"s1", 102}};
    StrandDef sd{102, 103};
    sd.extra_settings = {1.25f, -3.5f, 0.0f, 42.0f};
    const Bytes ok_raw = append_bytes(build_kbn1(bones), build_kst1_block(bones, {sd}, {}, {}));
    kst::File f;
    const char* why = nullptr;
    check(kst::parse(ok_raw.data(), ok_raw.size(), f, &why), why ? why : "extra trailing finite settings parse");
    check(f.body(false).strands.size() == 1 && f.body(false).strands[0].settings_count == 36, "settings_count preserved");
    check(near(f.body(false).strands[0].settings.bend_stiffness.root, 13.3f), "v1 settings intact with extra floats");

    sd.extra_settings[2] = std::numeric_limits<float>::quiet_NaN();
    expect_refuse(append_bytes(build_kbn1(bones), build_kst1_block(bones, {sd}, {}, {})), "NaN extra setting refused", "finite");
    sd.extra_settings[2] = std::numeric_limits<float>::infinity();
    expect_refuse(append_bytes(build_kbn1(bones), build_kst1_block(bones, {sd}, {}, {})), "Inf extra setting refused", "finite");
}

void test_refusals() {
    const std::vector<BoneDef> bones = {{"a0", 17}, {"a1", 102}, {"b0", 17}, {"b1", 104}};
    const std::vector<PoseDef> bind = bind_from_bones(bones);
    const std::vector<kst::Collider> one_col = {{17, 17, {0, 0.1f, 0}, {0, 0.1f, 0}, 0.08f}};
    const std::vector<kst::Route> one_route = {{make_uuid(10), make_uuid(20)}};
    const Bytes base_kbn = build_kbn1(bones);
    const size_t names_end = base_kbn.size();
    const Bytes valid = append_bytes(base_kbn, build_kst1_block(bones, {{102, 103, 1u}}, one_col, one_route));

    for (size_t cut = names_end + 1; cut < valid.size(); ++cut) {
        Bytes trunc(valid.begin(), valid.begin() + static_cast<ptrdiff_t>(cut));
        expect_refuse(trunc, "truncated KST1 refused");
    }

    // Bad KBN1 name cases
    {
        Bytes overlap = valid;
        patch_u32(overlap, 48 + 48 + 44, 48 + 4 * 48);
        expect_refuse(overlap, "overlapping bone names refused");
        Bytes duplicate = valid;
        duplicate[48 + 4 * 48 + 4] = '0';
        expect_refuse(duplicate, "duplicate bone names refused");
        Bytes bad_name = valid;
        bad_name[48 + 4 * 48] = 0xff;
        expect_refuse(bad_name, "invalid bone name encoding refused");
        Bytes bad_scale = valid;
        patch_f32(bad_scale, 48 + 32, 2.f);
        expect_refuse(bad_scale, "scale missing from KST1 bind and female records refused");
        Bytes bad_rest = valid;
        patch_f32(bad_rest, 48 + 48 + 24, -0.06f);
        expect_refuse(bad_rest, "stretched resting link refused");
        StrandDef supported{102, 103, 0u, 0u};
        supported.support_kind = kst::kSupportOwnCollider;
        auto self = one_col;
        self[0].joint_a = 103;
        expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {supported}, self, {})),
                      "own support activates self collider", "same or a later strand");
        supported.support_kind = kst::kSupportBodyShape;
        supported.body_shapes = 2;
        auto separate = append_bytes(base_kbn, build_kst1_block(bones, {supported}, {}, {}));
        kst::File parsed;
        check(kst::parse(separate.data(), separate.size(), parsed, nullptr),
              "the support bit need not appear in the file's collision mask");
    }
    {
        Bytes no_nul = base_kbn;
        no_nul.back() = 'x';
        expect_refuse(no_nul, "non-NUL-terminated bone name refused", "NUL");
    }
    expect_refuse(build_kbn1({{"", 17}, {"a1", 102}}), "empty bone name refused", "empty");
    {
        Bytes bad_off = base_kbn;
        patch_u32(bad_off, kop::kSetHeaderBytes + 44, 0);
        expect_refuse(bad_off, "bone name offset before blob refused", "outside");
    }

    // Swing + strands conflict
    {
        const std::vector<BoneDef> sw1 = {{"a0", 17, 1}, {"a1", 102, 1}};
        expect_refuse(append_bytes(build_kbn1(sw1, 1), build_kst1_block(sw1, {{102, 103}}, {}, {})), "swings_only + KST1 refused", "swing");
        const std::vector<BoneDef> sw2 = {{"a0", 17, 0}, {"a1", 102, 1}};
        expect_refuse(append_bytes(build_kbn1(sw2, 0), build_kst1_block(sw2, {{102, 103}}, {}, {})), "per-bone swing + KST1 refused", "swing");
    }

    // Trailing non-KST1 garbage
    expect_refuse(append_bytes(base_kbn, {'B', 'A', 'D', '!', 0, 0, 0, 0, 0, 0, 0, 0}), "unknown trailing tag refused", "KST1");
    expect_refuse(append_bytes(base_kbn, {1, 2, 3}), "short trailing garbage refused", "truncated");

    // Header versions, body_count, flags, reserved, payload length
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103}}, {}, {}, 2, 1)), "ext version 2 refused", "version");
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103}}, {}, {}, 1, 2)), "solver version 2 refused", "solver");
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103}}, {}, {}, 1, 1, 1, 0)), "set flags != 0 refused", "flags");
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103}}, {}, {}, 1, 1, 0, 1)), "set reserved != 0 refused", "reserved");
    expect_refuse(append_bytes(base_kbn, build_kst1_bodies(bind, {}, {})), "body_count 0 refused", "body count");
    {
        BodyDef bd{};
        bd.rest = bind;
        bd.strands = {{102, 103}};
        expect_refuse(append_bytes(base_kbn, build_kst1_bodies(bind, {bd, bd, bd}, {})), "body_count 3 refused", "body count");
        BodyDef bad_rsv = bd;
        bad_rsv.reserved = 1;
        expect_refuse(append_bytes(base_kbn, build_kst1_bodies(bind, {bad_rsv}, {})), "body reserved != 0 refused", "body reserved");
    }
    // Bad bind pose & female rest pose
    {
        auto bad_bind_q = bind;
        bad_bind_q[0].turn[0] = bad_bind_q[0].turn[1] = bad_bind_q[0].turn[2] = bad_bind_q[0].turn[3] = 0.0f;
        BodyDef b0{{}, {{102, 103}}, {}};
        expect_refuse(append_bytes(base_kbn, build_kst1_bodies(bad_bind_q, {b0}, {})), "zero bind quaternion refused", "direction");

        auto bad_bind_p = bind;
        bad_bind_p[1].place[0] = 1001.0f;
        expect_refuse(append_bytes(base_kbn, build_kst1_bodies(bad_bind_p, {b0}, {})), "bind place > 1000 refused", "usable number");

        BodyDef b1_bad_q{bad_bind_q, {{102, 103}}, {}};
        expect_refuse(append_bytes(base_kbn, build_kst1_bodies(bind, {b0, b1_bad_q}, {})), "zero female rest quaternion refused", "direction");
    }
    {
        Bytes trailing = valid;
        trailing.push_back(0);
        expect_refuse(trailing, "trailing byte past payload_length refused", "payload length");
    }
    {
        Bytes unread = valid;
        const uint32_t old_len = static_cast<uint32_t>(valid.size() - names_end - kst::kExtHeaderBytes);
        patch_u32(unread, names_end + 8, old_len + 4);
        unread.insert(unread.end(), 4, 0);
        expect_refuse(unread, "unread bytes inside payload refused", "unread");
    }

    // Counts inside body 0 (body 0 header sits at names_end + 12 + 12 + own * 28)
    const size_t body0_at = names_end + kst::kExtHeaderBytes + kst::kSetBodyHeaderBytes + bones.size() * kst::kPoseJointBytes;
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {}, {}, {})), "0 strands refused", "strand count");
    {
        Bytes bad = valid;
        patch_u16(bad, body0_at, 77);
        expect_refuse(bad, "77 strands refused", "strand count");
    }
    {
        Bytes bad = valid;
        patch_u16(bad, body0_at + 2, 33);
        expect_refuse(bad, "33 colliders refused", "collider count");
    }
    {
        Bytes bad = valid;
        patch_u16(bad, names_end + 14, 4097);  // route_count in set header
        expect_refuse(bad, "4097 routes refused", "route count");
    }

    // Bad strand joints / branch / sharing
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{17, 103}}, {}, {})), "player root joint refused", "root");
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 200}}, {}, {})), "tip past own refused", "tip");
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 102}}, {}, {})), "root == tip refused", "same bone");
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 105}}, {}, {})), "tip on sibling branch refused", "descendant");
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103}, {102, 103}}, {}, {})), "shared bones refused", "share");

    // Mask & settings_count (every 16-bit body_shapes mask accepted)
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103, 1u}}, {}, {})), "mask bit past 0 colliders refused", "mask");
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103, 2u}}, one_col, {})), "mask bit past 1 collider refused", "mask");
    {
        kst::File f_mask;
        const char* mwhy = nullptr;
        const Bytes ok_mask = append_bytes(base_kbn, build_kst1_block(bones, {{102, 103, 0u, 0xaaaa}}, {}, {}));
        check(kst::parse(ok_mask.data(), ok_mask.size(), f_mask, &mwhy), mwhy ? mwhy : "arbitrary body_shapes mask accepted");
        check(f_mask.body(false).strands.size() == 1 && f_mask.body(false).strands[0].body_shapes == 0xaaaa, "arbitrary body_shapes preserved");
    }
    {
        Bytes bad = append_bytes(base_kbn, build_kst1_block(bones, {{102, 103}}, {}, {}));
        // settings_count is at body0_at + 8 (body hdr) + 10 = body0_at + 18
        patch_u16(bad, body0_at + 18, 31);
        expect_refuse(bad, "settings_count 31 refused", "settings count");
        patch_u16(bad, body0_at + 18, 257);
        expect_refuse(bad, "settings_count 257 refused", "settings count");
    }

    // Support kind, support index, strand reserved, and outward vector validation
    {
        StrandDef bad_kind{102, 103};
        bad_kind.support_kind = 3;
        expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {bad_kind}, {}, {})), "support_kind 3 refused", "support kind");

        StrandDef bad_none_idx{102, 103};
        bad_none_idx.support_kind = kst::kSupportNone;
        bad_none_idx.support_index = 1;
        expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {bad_none_idx}, one_col, {})), "support_kind 0 with index 1 refused", "support index");

        StrandDef bad_own_idx{102, 103, 0u, 0u};
        bad_own_idx.support_kind = kst::kSupportOwnCollider;
        bad_own_idx.support_index = 1;
        expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {bad_own_idx}, one_col, {})), "support_kind 1 past collider_count refused", "support index");

        StrandDef bad_body_flag{102, 103, 0u, 0u};
        bad_body_flag.support_kind = kst::kSupportBodyShape;
        bad_body_flag.support_index = 0;
        expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {bad_body_flag}, {}, {})), "support_kind 2 without body flag refused", "body");

        StrandDef bad_body_idx{102, 103, 0u, kst::kAllBodyShapes};
        bad_body_idx.support_kind = kst::kSupportBodyShape;
        bad_body_idx.support_index = 16;
        expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {bad_body_idx}, {}, {})), "support_kind 2 index 16 refused", "16");

        StrandDef bad_rsv{102, 103};
        bad_rsv.strand_reserved = 1;
        expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {bad_rsv}, {}, {})), "strand reserved != 0 refused", "reserved");

        StrandDef bad_out_nan{102, 103};
        bad_out_nan.outward = {0.0f, std::numeric_limits<float>::quiet_NaN(), 0.0f};
        expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {bad_out_nan}, {}, {})), "outward NaN refused", "outward");

        StrandDef bad_out_hi{102, 103};
        bad_out_hi.outward = {0.0f, 0.0f, 1001.0f};
        expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {bad_out_hi}, {}, {})), "outward > 1000 refused", "outward");

        StrandDef bad_out_lo{102, 103};
        bad_out_lo.outward = {-1001.0f, 0.0f, 0.0f};
        expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {bad_out_lo}, {}, {})), "outward < -1000 refused", "outward");
    }

    // Out-of-range and NaN for every single setting slot (all 32 floats)
    {
        const Bytes base_one = append_bytes(base_kbn, build_kst1_block(bones, {{102, 103}}, {}, {}));
        const size_t floats_at = body0_at + kst::kBodyHeaderBytes + kst::kStrandHeaderBytes;
        struct Bounds {
            float lo, hi;
        };
        std::vector<Bounds> bounds;
#define KST_TEST_CURVE(name, lo, hi) \
    bounds.push_back({lo, hi});      \
    bounds.push_back({lo, hi});      \
    bounds.push_back({lo, hi});
#define KST_TEST_SCALAR(name, lo, hi) bounds.push_back({lo, hi});
#define KST_TEST_VEC3(name, lo, hi) \
    bounds.push_back({lo, hi});     \
    bounds.push_back({lo, hi});     \
    bounds.push_back({lo, hi});
        KST_SETTINGS_FIELDS(KST_TEST_CURVE, KST_TEST_SCALAR, KST_TEST_VEC3)
#undef KST_TEST_CURVE
#undef KST_TEST_SCALAR
#undef KST_TEST_VEC3
        check(bounds.size() == kst::kSettingsFloats, "bounds table covers all 32 floats");
        for (size_t i = 0; i < bounds.size(); ++i) {
            Bytes lo_bad = base_one;
            patch_f32(lo_bad, floats_at + i * 4, bounds[i].lo - 0.005f);
            expect_refuse(lo_bad, "setting below min refused", "out of range");
            Bytes hi_bad = base_one;
            patch_f32(hi_bad, floats_at + i * 4, bounds[i].hi + 0.005f);
            expect_refuse(hi_bad, "setting above max refused", "out of range");
            Bytes nan_bad = base_one;
            patch_f32(nan_bad, floats_at + i * 4, std::numeric_limits<float>::quiet_NaN());
            expect_refuse(nan_bad, "NaN setting refused", "out of range");
        }
    }

    // Bad colliders (bounds from core/strand_pose.h: coords [-100, 100], radius [0.01, 0.50], colliderOrder)
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103}}, {{106, 17, {}, {}, 0.1f}}, {})),
                  "collider joint_a past own refused", "joint");
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103}}, {{17, 106, {}, {}, 0.1f}}, {})),
                  "collider joint_b past own refused", "joint");
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103}}, {{17, 17, {100.1f, 0, 0}, {}, 0.1f}}, {})),
                  "collider coord > 100 refused", "endpoint");
    expect_refuse(
        append_bytes(base_kbn, build_kst1_block(bones, {{102, 103}}, {{17, 17, {}, {0, std::numeric_limits<float>::quiet_NaN(), 0}, 0.1f}}, {})),
        "collider NaN endpoint refused", "endpoint");
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103}}, {{17, 17, {}, {}, 0.0f}}, {})),
                  "collider zero radius refused", "radius");
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103}}, {{17, 17, {}, {}, 0.009f}}, {})),
                  "collider radius < 0.01 refused", "radius");
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103}}, {{17, 17, {}, {}, -0.1f}}, {})),
                  "collider negative radius refused", "radius");
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103}}, {{17, 17, {}, {}, 0.51f}}, {})),
                  "collider radius > 0.50 refused", "radius");
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103, 1u, 0u}}, {{102, 102, {}, {}, 0.1f}}, {})),
                  "collider on own strand bone refused", "same or a later strand");
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103, 1u, 0u}, {104, 105, 0u, 0u}}, {{104, 104, {}, {}, 0.1f}}, {})),
                  "collider on later strand bone refused", "same or a later strand");
    {
        const Bytes ok_earlier =
            append_bytes(base_kbn, build_kst1_block(bones, {{102, 103, 0u, 0u}, {104, 105, 1u, 0u}}, {{102, 102, {}, {}, 0.1f}}, {}));
        kst::File fe;
        const char* why_e = nullptr;
        check(kst::parse(ok_earlier.data(), ok_earlier.size(), fe, &why_e), why_e ? why_e : "collider on earlier strand bone accepted");
    }

    // Bad routes
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103}}, {}, {{kop::Uuid{}, make_uuid(2)}})),
                  "zero route source refused", "source GUID is zero");
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103}}, {}, {{make_uuid(1), kop::Uuid{}}})),
                  "zero route companion refused", "companion GUID is zero");
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103}}, {}, {{make_uuid(1), make_uuid(1)}})),
                  "self route refused", "equal");
    expect_refuse(append_bytes(base_kbn, build_kst1_block(bones, {{102, 103}}, {}, {{make_uuid(1), make_uuid(2)}, {make_uuid(1), make_uuid(3)}})),
                  "duplicate route source refused", "duplicated");
}

// Two ears and a tail: ear_l 102, ear_l_tip 103, ear_r 104, tail_1 105, tail_2 106.
const std::vector<BoneDef> kRigBones = {
    {"ear_l", 17, 0, {0.0f, 0.1f, 0.02f}}, {"ear_l_tip", 102}, {"ear_r", 17}, {"tail_1", 1}, {"tail_2", 105}};

RigDef rig_def() {
    RigDef d;
    d.bone_flags = {3, 1, 0, 2, 1};
    d.bind = d.female = bind_from_bones(kRigBones);
    d.female[0].place[1] = 0.12f;
    SpringDef ear{102, ear_spring(), 1u}, tip{103, ear_spring()};
    tip.settings.omega = 24.0f;
    d.bodies = {{ear, tip}, {SpringDef{105, ear_spring()}}};
    d.routes = {{make_uuid(1), make_uuid(2)}, {make_uuid(3), make_uuid(2)}};
    return d;
}

void test_rig_without_strands() {
    const RigDef d = rig_def();
    const Bytes raw = append_bytes(build_kbn1(kRigBones), build_krg1(d));
    kst::File f;
    const char* why = nullptr;
    check(kst::parse(raw.data(), raw.size(), f, &why), why ? why : "a rig without strands parses");
    check(f.has_rig && !f.has_strands && f.is_ours() && f.rig_version == 1 && f.spring_solver_version == 1, "a rig, and no strands");
    check(f.set.bone_flags == d.bone_flags, "the bones' flags");
    check(f.set.has(0, kop::kFollows) && f.set.has(0, kop::kAdjustable) && !f.set.has(1, kop::kAdjustable) &&
              !f.set.has(2, kop::kFollows) && !f.set.has(3, kop::kFollows) && !f.set.has(5, kop::kFollows),
          "a bone's flags are asked by its number");
    check(f.bind.size() == 5 && f.bodies.size() == 2 && f.bodies[0].rest.size() == 5 && f.bodies[1].rest.size() == 5, "bind and two rests");
    check(near(f.bodies[0].rest[0].place[1], 0.1f) && near(f.bodies[1].rest[0].place[1], 0.12f), "the male rest is KBN1's, the female KRG1's");
    check(f.body(false).strands.empty() && f.body(false).colliders.empty(), "no strands in the bodies");
    check(f.body(false).springs.size() == 2 && f.body(true).springs.size() == 1 && f.body(true).springs[0].joint == 105, "each body's springs");
    const kst::Spring& ear = f.body(false).springs[0];
    check(ear.joint == 102 && ear.scale_with_bone_size && !f.body(false).springs[1].scale_with_bone_size, "a spring's joint and flag");
    check(near(ear.settings.omega, 16.f) && near(ear.settings.damping, 0.85f) && near(ear.settings.max_tilt, 10.f) &&
              near(ear.settings.max_squash, 0.05f) && near(ear.settings.min_offset.y, -0.02f) && near(ear.settings.max_offset.z, 0.02f) &&
              near(ear.settings.frame.x, std::sqrt(0.5f)) && near(ear.settings.frame.w, std::sqrt(0.5f)),
          "a spring's settings");
    check(f.routes.size() == 2 && f.find_route(make_uuid(3)) && f.find_route(make_uuid(3))->companion == make_uuid(2), "the routes");
    check(f.follow_springs.empty(), "it follows no other set");

    // the name of a set whose springs it follows stands behind the routes, whatever its length
    for (const char* name : {"m:abc", "m:abcd", "m:abcde", "refined-bodies:body-bones"}) {
        RigDef follower = d;
        follower.follows = name;
        const Bytes with = append_bytes(build_kbn1(kRigBones), build_krg1(follower));
        check(kst::parse(with.data(), with.size(), f, &why), why ? why : "a set that follows another one's springs");
        check(f.follow_springs == name && f.routes.size() == 2 && f.body(false).springs.size() == 2, "the name, and all before it");
    }

    // every setting is read from its own place in the table of section 2
    SpringDef numbered{102};
    Bytes one = build_krg1([&] { RigDef n = d; n.bodies = {{numbered}}; return n; }());
    const size_t settings_at = 12 + 16 + 8 + 5 * 28 + 4 + 8;
    const float values[22] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 0.1f, 0.2f, -0.3f, -0.4f, -0.5f, 0.6f, 0.7f, 0.8f, 0.5f, 0.5f, 0.5f, 0.5f};
    for (size_t i = 0; i < 22; ++i) patch_f32(one, settings_at + i * 4, values[i]);
    const Bytes table = append_bytes(build_kbn1(kRigBones), one);
    kst::File ft;
    check(kst::parse(table.data(), table.size(), ft, &why), why ? why : "a spring of 22 different settings");
    if (ft.body(false).springs.size() == 1) {
        const auto& t = ft.body(false).springs[0].settings;
        check(t.omega == 1 && t.damping == 2 && t.inertia.x == 3 && t.inertia.y == 4 && t.inertia.z == 5 && t.gravity == 6 && t.wind == 7 &&
                  t.drag == 8 && t.tilt == 9 && t.max_tilt == 10 && t.squash == 0.1f && t.max_squash == 0.2f && t.min_offset.x == -0.3f &&
                  t.min_offset.y == -0.4f && t.min_offset.z == -0.5f && t.max_offset.x == 0.6f && t.max_offset.y == 0.7f &&
                  t.max_offset.z == 0.8f && near(t.frame.y, 0.5f),
              "each setting from its own place");
    }

    // settings of a later version are read over, and must be numbers
    RigDef later = d;
    later.bodies[0][0].extra_settings = {1.0f, -1.0e9f};
    const Bytes more = append_bytes(build_kbn1(kRigBones), build_krg1(later));
    check(kst::parse(more.data(), more.size(), f, &why), why ? why : "extra settings are ignored");
    check(f.body(false).springs.size() == 2 && f.body(false).springs[1].joint == 103, "what follows extra settings is found");
    later.bodies[0][0].extra_settings = std::vector<float>(42, 0.0f);
    const Bytes most = append_bytes(build_kbn1(kRigBones), build_krg1(later));
    check(kst::parse(most.data(), most.size(), f, &why), why ? why : "64 settings");

    // one body, no spring, no route, no flag; and the largest set with a spring on every bone and 16384 routes
    RigDef least;
    least.bone_flags = {0, 0, 0, 0, 0};
    least.bind = bind_from_bones(kRigBones);
    const Bytes small = append_bytes(build_kbn1(kRigBones), build_krg1(least));
    check(kst::parse(small.data(), small.size(), f, &why) && f.is_ours() && f.bodies.size() == 1 && f.body(true).springs.empty(), "the least rig");

    std::vector<BoneDef> many;
    RigDef full;
    full.bodies = {{}, {}};
    for (uint32_t i = 0; i < kst::kMaxOwn; ++i) {
        many.push_back({"b" + std::to_string(i), static_cast<uint16_t>(i ? 101 + i : 17)});
        full.bone_flags.push_back(3);
        for (auto& body : full.bodies) body.push_back({static_cast<uint16_t>(102 + i), ear_spring()});
    }
    full.bind = full.female = bind_from_bones(many);
    for (uint32_t i = 0; i < 16384; ++i) {
        kst::Route r{make_uuid(5), make_uuid(9)};
        r.source[0] = static_cast<uint8_t>(i >> 8), r.source[1] = static_cast<uint8_t>(i & 0xff);
        full.routes.push_back(r);
    }
    const Bytes big = append_bytes(build_kbn1(many), build_krg1(full));
    check(kst::parse(big.data(), big.size(), f, &why), why ? why : "153 bones, 306 springs, 16384 routes");
    check(f.routes.size() == 16384 && f.body(true).springs.size() == 153, "all of them are there");
    full.routes.push_back(full.routes.back());
    full.routes.back().source[0] = 0xff;
    expect_refuse(append_bytes(build_kbn1(many), build_krg1(full)), "16385 routes refused", "route count");
}

void test_rig_with_strands() {
    // the tail is a strand, the ears have springs; the rests and routes are KST1's
    const Bytes base = build_kbn1(kRigBones);
    BodyDef b0{{}, {{105, 106}}, {}}, b1{bind_from_bones(kRigBones), {{105, 106}}, {}};
    b1.rest[0].turn[0] = std::sqrt(0.5f), b1.rest[0].turn[3] = std::sqrt(0.5f);
    const std::vector<kst::Route> routes = {{make_uuid(7), make_uuid(8)}};
    const Bytes strands = append_bytes(base, build_kst1_bodies(bind_from_bones(kRigBones), {b0, b1}, routes));
    RigDef d = rig_def();
    d.has_rests = false;
    d.routes.clear();
    d.bodies = {{{102, ear_spring()}, {104, ear_spring()}}, {{104, ear_spring()}}};
    const Bytes both = append_bytes(strands, build_krg1(d));
    kst::File only, f;
    const char* why = nullptr;
    check(kst::parse(strands.data(), strands.size(), only, &why), why ? why : "the strands alone");
    check(!only.has_rig && only.is_ours() && only.set.bone_flags.empty() && only.body(false).springs.empty(), "a file of today has no rig");
    check(kst::parse(both.data(), both.size(), f, &why), why ? why : "strands and a rig parse");
    check(f.has_rig && f.has_strands && f.is_ours() && f.bodies.size() == 2 && f.routes.size() == 1 && f.bind.size() == 5, "both blocks");
    check(f.body(false).strands.size() == 1 && f.body(false).springs.size() == 2 && f.body(true).springs.size() == 1 &&
              near(f.body(true).rest[0].turn[0], std::sqrt(0.5f)),
          "strands, springs and rests side by side");
    // the KST1 gives the same with and without a KRG1 behind it
    check(f.body(false).strands[0].tip_joint == only.body(false).strands[0].tip_joint &&
              std::memcmp(f.bind.data(), only.bind.data(), f.bind.size() * sizeof f.bind[0]) == 0,
          "the strand block reads the same with a rig after it");

    auto refuse = [&](const RigDef& bad, const char* label, const char* reason) {
        expect_refuse(append_bytes(strands, build_krg1(bad)), label, reason);
    };
    RigDef bad = d;
    bad.has_rests = true;
    bad.bind = bad.female = bind_from_bones(kRigBones);
    refuse(bad, "rests beside KST1's refused", "beside KST1");
    bad = d, bad.routes = routes;
    refuse(bad, "routes beside KST1's refused", "beside KST1");
    bad = d, bad.bodies.pop_back();
    refuse(bad, "one body beside two refused", "different body counts");
    bad = d, bad.bodies[0] = {{106, ear_spring()}};
    refuse(bad, "a spring on a strand's bone refused", "strand's bone");
    expect_refuse(append_bytes(both, build_krg1(d)), "two KRG1 refused", "payload length");
    expect_refuse(append_bytes(append_bytes(base, build_krg1(rig_def())), build_kst1_block(kRigBones, {{105, 106}}, {}, {})),
                  "KST1 after KRG1 refused", "payload length");
    expect_refuse(append_bytes(strands, build_kst1_block(kRigBones, {{105, 106}}, {}, {})), "two KST1 refused", "payload length");
    for (size_t cut = strands.size() + 1; cut < both.size(); ++cut)
        expect_refuse(Bytes(both.begin(), both.begin() + static_cast<ptrdiff_t>(cut)), "a cut KRG1 after KST1 refused");
}

void test_rig_refusals() {
    const Bytes base = build_kbn1(kRigBones);
    auto refuse = [&](const char* label, const char* reason, auto&& change) {
        RigDef d = rig_def();
        change(d);
        expect_refuse(append_bytes(base, build_krg1(d)), label, reason);
    };
    const Bytes valid = append_bytes(base, build_krg1(rig_def()));
    for (size_t cut = base.size() + 1; cut < valid.size(); ++cut)
        expect_refuse(Bytes(valid.begin(), valid.begin() + static_cast<ptrdiff_t>(cut)), "a cut KRG1 refused");
    Bytes longer = valid;
    longer.push_back(0);
    expect_refuse(longer, "a byte behind KRG1 refused", "payload length");
    patch_u32(longer, base.size() + 8, static_cast<uint32_t>(longer.size() - base.size() - 12));
    expect_refuse(longer, "a byte left over in KRG1 refused", "unread");

    refuse("KRG1 version 2 refused", "version is not 1", [](RigDef& d) { d.version = 2; });
    refuse("spring solver version 2 refused", "motion version", [](RigDef& d) { d.solver = 2; });
    refuse("no body refused", "body count", [](RigDef& d) { d.bodies.clear(); });
    refuse("three bodies refused", "body count", [](RigDef& d) { d.bodies.resize(3); });
    refuse("reserved after the bodies refused", "reserved", [](RigDef& d) { d.reserved16 = 1; });
    refuse("reserved after the routes refused", "reserved", [](RigDef& d) { d.reserved32 = 1; });
    refuse("reserved in a body refused", "reserved", [](RigDef& d) { d.body_reserved = 1; });
    refuse("an unknown flag refused", "flags this Kiln", [](RigDef& d) { d.extra_flags = 4; });
    refuse("a followed set without a name refused", "follows is truncated", [](RigDef& d) { d.extra_flags = 2; });
    refuse("an empty name of a followed set refused", "follows is empty", [](RigDef& d) { d.follows = "m:a", d.follows_length = 0; });
    refuse("a followed set's name past the end refused", "follows is truncated", [](RigDef& d) { d.follows = "m:a", d.follows_length = 9; });
    refuse("bytes behind a followed set's name refused", "follows must be 0", [](RigDef& d) { d.follows = "m:a", d.follows_padding = 1; });
    refuse("no rests without KST1 refused", "must have the bind pose", [](RigDef& d) { d.has_rests = false; });
    refuse("an unknown bone flag refused", "bone has flags", [](RigDef& d) { d.bone_flags[1] = 4; });
    refuse("padding refused", "padding", [](RigDef& d) { d.padding = 1; });
    refuse("a bind turn without direction refused", "direction", [](RigDef& d) { std::fill_n(d.bind[2].turn, 4, 0.f); });
    refuse("a female place that is no number refused", "usable number", [](RigDef& d) { d.female[2].place[0] = std::nanf(""); });
    refuse("a female place 101 m away refused", "100 m", [](RigDef& d) { d.female[2].place[0] = 101.f; });
    refuse("a bind place 101 m away refused", "100 m", [](RigDef& d) { d.bind[2].place[2] = -101.f; });

    refuse("a spring on a player bone refused", "own bone", [](RigDef& d) { d.bodies[0][0].joint = 17; });
    refuse("a spring past the last bone refused", "own bone", [](RigDef& d) { d.bodies[0][1].joint = 107; });
    refuse("two springs on a bone refused", "same bone", [](RigDef& d) { d.bodies[0][1].joint = 102; });
    refuse("springs out of order refused", "order", [](RigDef& d) { std::swap(d.bodies[0][0].joint, d.bodies[0][1].joint); });
    refuse("more springs than bones refused", "more springs", [](RigDef& d) { d.bodies[0].resize(6, d.bodies[0][0]); });
    refuse("21 settings refused", "settings count", [](RigDef& d) { d.bodies[0][0].count = 21; });
    refuse("65 settings refused", "settings count", [](RigDef& d) { d.bodies[0][0].extra_settings.assign(43, 0.f); });
    refuse("an unknown spring flag refused", "spring has flags", [](RigDef& d) { d.bodies[0][0].flags = 2; });
    refuse("an extra setting that is no number refused", "extra spring", [](RigDef& d) { d.bodies[0][0].extra_settings = {std::nanf("")}; });
    refuse("a frame that is no turn refused", "frame", [](RigDef& d) { d.bodies[0][0].settings.frame = {0.f, 0.f, 0.f, 0.5f}; });
    refuse("a frame that is no number refused", "frame", [](RigDef& d) { d.bodies[0][0].settings.frame.x = std::nanf(""); });

    // each setting's range, both ends in and a little past them out
    constexpr float ranges[18][2] = {{0.5f, 200.f}, {0.05f, 4.f}, {0.f, 10.f}, {0.f, 10.f}, {0.f, 10.f}, {-10.f, 10.f}, {0.f, 10.f}, {0.f, 50.f}, {0.f, 90.f},
                                     {0.f, 90.f},   {0.f, 1.f},   {0.f, 0.5f}, {-1.f, 0.f}, {-1.f, 0.f}, {-1.f, 0.f},   {0.f, 1.f},  {0.f, 1.f},  {0.f, 1.f}};
    const size_t settings_at = base.size() + 12 + 16 + 8 + 10 * 28 + 4 + 8;
    for (size_t i = 0; i < 18; ++i)
        for (int end = 0; end < 2; ++end) {
            Bytes at_end = valid;
            patch_f32(at_end, settings_at + i * 4, ranges[i][end]);
            kst::File f;
            const char* why = nullptr;
            check(kst::parse(at_end.data(), at_end.size(), f, &why), why ? why : "a setting at its limit");
            for (float v : {ranges[i][end] + (end ? 0.01f : -0.01f), std::nanf(""), std::numeric_limits<float>::infinity()}) {
                patch_f32(at_end, settings_at + i * 4, v);
                expect_refuse(at_end, "a setting past its limit refused", "out of range");
            }
        }

    refuse("a zero source refused", "source GUID is zero", [](RigDef& d) { d.routes[0].source = {}; });
    refuse("a zero companion refused", "companion GUID is zero", [](RigDef& d) { d.routes[0].companion = {}; });
    refuse("a route to itself refused", "equal", [](RigDef& d) { d.routes[0].companion = d.routes[0].source; });
    refuse("a source twice refused", "duplicated", [](RigDef& d) { d.routes[1].source = d.routes[0].source; });
    refuse("routes out of order refused", "order", [](RigDef& d) { std::swap(d.routes[0], d.routes[1]); });

    // swinging bones and a scaled rest go with neither block
    const std::vector<BoneDef> swinging = {{"a0", 17, 0}, {"a1", 102, 1}};
    RigDef two;
    two.bone_flags = {1, 1};
    two.bind = bind_from_bones(swinging);
    expect_refuse(append_bytes(build_kbn1(swinging), build_krg1(two)), "swing and a rig refused", "swinging");
    const std::vector<BoneDef> all_swing = {{"a0", 17, 1}, {"a1", 102, 1}};
    expect_refuse(append_bytes(build_kbn1(all_swing, 1), build_krg1(two)), "a set that only swings and a rig refused", "swing");
    Bytes scaled = valid;
    patch_f32(scaled, 48 + 32, 2.f);
    expect_refuse(scaled, "a rest scale no KRG1 record can hold refused", "scale");

    // one bone named like the block is text
    const std::vector<BoneDef> named = {{"KRG1", 17}};
    const Bytes plain = build_kbn1(named);
    kst::File f;
    check(kst::parse(plain.data(), plain.size(), f, nullptr) && !f.is_ours(), "a bone named KRG1 is no block");
}

void verify_invariants(const kst::File& f) {
    check(f.own() >= 1 && f.own() <= kst::kMaxOwn, "fuzz: own count in range");
    check(f.names.size() == f.own(), "fuzz: names count == own");
    check(f.set.bone_flags.size() == (f.has_rig ? f.own() : 0u), "fuzz: a flag byte per bone of a rig");
    if (f.has_rig) {
        check(!f.set.swings_only && f.bind.size() == f.own() && !f.bodies.empty() && f.bodies.size() <= 2, "fuzz: a rig's bodies");
        check(f.routes.size() <= (f.has_strands ? kst::kMaxRoutes : kst::kMaxRigRoutes), "fuzz: a rig's routes");
        for (const auto& body : f.bodies) {
            check(body.rest.size() == f.own() && body.springs.size() <= f.own(), "fuzz: a rig's rest and springs");
            uint32_t last = 101;
            for (const auto& sp : body.springs) {
                check(sp.joint > last && sp.joint < 102 + f.own(), "fuzz: springs ascend");
                last = sp.joint;
                std::array<float, kst::kSpringFloats> flat{};
                kst::pack_spring(sp.settings, flat);
                check(std::all_of(flat.begin(), flat.end(), [](float v) { return std::isfinite(v); }), "fuzz: a spring's numbers");
                for (size_t i = 0; i < body.strands.size(); ++i)
                    for (uint16_t j : f.strand_bones(body, i)) check(j != sp.joint, "fuzz: no spring on a strand's bone");
            }
        }
    }
    if (!f.has_strands) return;
    check(!f.set.swings_only, "fuzz: no swings_only with strands");
    check(f.bind.size() == f.own(), "fuzz: bind count == own");
    check(f.bodies.size() >= kst::kMinBodies && f.bodies.size() <= kst::kMaxBodies, "fuzz: body count 1 or 2");
    check(f.routes.size() <= kst::kMaxRoutes, "fuzz: route count");
    for (const auto& body : f.bodies) {
        check(body.rest.size() == f.own(), "fuzz: body rest count == own");
        check(body.strands.size() >= 1 && body.strands.size() <= kst::kMaxStrands, "fuzz: strand count");
        check(body.colliders.size() <= kst::kMaxColliders, "fuzz: collider count");
        bool any_body = false;
        for (size_t i = 0; i < body.strands.size(); ++i) {
            const auto& st = body.strands[i];
            if (st.uses_body()) any_body = true;
            check(st.support_kind <= kst::kSupportBodyShape, "fuzz: support_kind <= 2");
            if (st.support_kind == kst::kSupportNone) check(st.support_index == 0, "fuzz: kind 0 index 0");
            if (st.support_kind == kst::kSupportOwnCollider) check(st.support_index < body.colliders.size(), "fuzz: kind 1 index");
            if (st.support_kind == kst::kSupportBodyShape)
                check(st.uses_body() && st.support_index < kst::kBodyColliderSlots, "fuzz: kind 2");
            const auto chain = f.strand_bones(body, i);
            check(chain.size() >= 2 && chain.size() <= kst::kMaxOwn, "fuzz: strand chain length");
            check(chain.front() == st.root_joint && chain.back() == st.tip_joint, "fuzz: strand endpoints");
        }
        if (any_body) check(body.colliders.size() <= kst::kMaxOwnCollidersWithBody, "fuzz: <= 16 own colliders when body used");
    }
}

Bytes mutate(const Bytes& from, std::mt19937_64& rng) {
    Bytes b = from;
    static const uint32_t odd[] = {0, 1, 2, 31, 32, 33, 76, 77, 101, 102, 153, 255, 256, 257, 4096, 4097,
                                   0xffff, 0x7f800000, 0x7fc00000, 0xffffffff};
    for (uint64_t n = 1 + rng() % 4; n && !b.empty(); --n) {
        const size_t at = rng() % b.size();
        const uint32_t v = odd[rng() % std::size(odd)];
        switch (rng() % 6) {
            case 0: b[at] ^= static_cast<uint8_t>(1u << (rng() % 8)); break;
            case 1: b[at] = static_cast<uint8_t>(rng()); break;
            case 2: std::memcpy(b.data() + at, &v, std::min<size_t>(2, b.size() - at)); break;
            case 3: std::memcpy(b.data() + at, &v, std::min<size_t>(4, b.size() - at)); break;
            case 4: b.resize(rng() % (b.size() + 1)); break;
            default: b.insert(b.begin() + static_cast<ptrdiff_t>(at), rng() % 32, static_cast<uint8_t>(rng())); break;
        }
    }
    b.shrink_to_fit();
    return b;
}

void test_fuzz() {
    const std::vector<BoneDef> bones = {{"s0", 17}, {"s1", 102}, {"s2", 103}, {"d0", 103}, {"d1", 105}};
    const std::vector<PoseDef> bind = bind_from_bones(bones);
    StrandDef f0{102, 104, 1u, 0xfffbu};
    f0.support_kind = kst::kSupportBodyShape;
    f0.support_index = 2;
    f0.outward = {0.0f, 0.2f, -1.0f};
    StrandDef f1{105, 106, 2u, 0u};
    f1.support_kind = kst::kSupportOwnCollider;
    f1.support_index = 1;
    f1.outward = {1.0f, 0.0f, 0.0f};
    BodyDef b0{{}, {f0, f1}, {{17, 17, {0, 0.1f, 0}, {0, 0.1f, 0}, 0.08f}, {15, 17, {0, 0, 0}, {0, 0.2f, 0}, 0.12f}}};
    BodyDef b1{bind, {f0}, {{17, 17, {0, 0.1f, 0}, {0, 0.1f, 0}, 0.08f}}};
    const Bytes seed_file = append_bytes(
        build_kbn1(bones),
        build_kst1_bodies(bind, {b0, b1}, {{make_uuid(1), make_uuid(2)}, {make_uuid(3), make_uuid(4)}}));

    RigDef rig = rig_def();
    const Bytes rig_alone = append_bytes(build_kbn1(kRigBones), build_krg1(rig));
    rig.has_rests = false;
    rig.routes.clear();
    rig.bone_flags = {3, 3, 3, 3, 3};
    rig.bodies = {{}, {SpringDef{105, ear_spring()}, SpringDef{106, ear_spring()}}};
    RigDef follower = rig_def();
    follower.follows = "refined-bodies:body-bones";
    const Bytes seeds[] = {seed_file, rig_alone, append_bytes(seed_file, build_krg1(rig)), append_bytes(build_kbn1(kRigBones), build_krg1(follower))};
    for (const Bytes& seed : seeds) {
        kst::File f;
        const char* why = nullptr;
        check(kst::parse(seed.data(), seed.size(), f, &why), why ? why : "fuzz: a seed parses");
        verify_invariants(f);
    }

    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(900);
    std::mt19937_64 rng(0x57a4d5123456789ull);
    uint64_t rounds = 0, accepted = 0;
    while (!g_fail && std::chrono::steady_clock::now() < until) {
        const Bytes broken = mutate(seeds[rounds % std::size(seeds)], rng);
        kst::File f;
        const char* why = nullptr;
        if (kst::parse(broken.data(), broken.size(), f, &why)) {
            ++accepted;
            verify_invariants(f);
        } else {
            check(why != nullptr && why[0] != '\0', "fuzz: refusal carries a reason");
        }
        ++rounds;
    }
    std::printf("strand_file_test fuzz: %llu mutations (%llu accepted)\n", static_cast<unsigned long long>(rounds),
                static_cast<unsigned long long>(accepted));
}

void test_cooked_file(const char* path) {
    std::ifstream in(path, std::ios::binary);
    const Bytes raw{std::istreambuf_iterator<char>(in), {}};
    check(!raw.empty(), "cooked strand .kbones file read");
    kst::File f;
    const char* why = nullptr;
    check(kst::parse(raw.data(), raw.size(), f, &why), why ? why : "cooked strand .kbones parses");
    if (!f.has_strands) return;
    const auto& b0 = f.body(false);
    check(f.own() == 5 && f.bind.size() == 5 && f.bodies.size() == 1, "cooked strand set has 5 own bones, 5 bind, 1 body");
    check(b0.rest.size() == 5 && b0.strands.size() == 2 && b0.colliders.size() == 2 && f.routes.size() == 2,
          "cooked strand set counts");
    if (b0.strands.size() == 2) {
        check(b0.strands[0].root_joint == 102 && b0.strands[0].tip_joint == 104, "cooked strand 0 joints");
        check(b0.strands[0].uses_body() && b0.strands[0].body_shapes == kst::kAllBodyShapes && b0.strands[0].collider_mask == 0u,
              "cooked strand 0 body_shapes 0xFFFF");
        check(b0.strands[0].support_kind == kst::kSupportNone && b0.strands[0].support_index == 0 &&
                  near(b0.strands[0].outward.x, 0.0f) && near(b0.strands[0].outward.y, 0.0f) && near(b0.strands[0].outward.z, -1.0f),
              "cooked strand 0 hair preset outward (0, 0, -1) and default support");
        check(near(b0.strands[0].settings.bend_stiffness.root, 25.0f) && near(b0.strands[0].settings.bend_stiffness.middle, 15.0f) &&
                  near(b0.strands[0].settings.bend_stiffness.tip, 8.0f),
              "cooked strand 0 explicit bendStiffness unvaried");
        check(near(b0.strands[0].settings.delay, static_cast<float>(0.095 * 1.055)),
              "cooked strand 0 length-clamped delay at i=0");
        check(near(b0.strands[0].settings.drag, 0.86f) && near(b0.strands[0].settings.lift, 0.64f) &&
                  near(b0.strands[0].settings.axis_response.x, 11.4f),
              "cooked strand 0 final hair preset internals");
        check(near(b0.strands[0].settings.cohesion.root, 0.3f) && near(b0.strands[0].settings.cohesion.tip, 0.3f),
              "cooked strand 0 cohesion scalar expanded");
        check(b0.strands[1].root_joint == 105 && b0.strands[1].tip_joint == 106, "cooked dependent strand 1 joints");
        check(!b0.strands[1].uses_body() && b0.strands[1].body_shapes == 0u && b0.strands[1].collider_mask == 3u,
              "cooked strand 1 custom collider mask and body_shapes 0");
        check(b0.strands[1].support_kind == kst::kSupportNone && b0.strands[1].support_index == 0 &&
                  near(b0.strands[1].outward.x, 0.0f) && near(b0.strands[1].outward.y, 0.0f) && near(b0.strands[1].outward.z, 0.0f),
              "cooked strand 1 default support and outward");
        const double bend_f1 = 1.0 + 0.08 * std::sin(2.4 * 1.0);
        const float delay_f1 = static_cast<float>(0.095 * 1.055 * (1.0 + 0.09 * std::sin(1.7 * 1.0)));
        check(near(b0.strands[1].settings.bend_stiffness.root, static_cast<float>(10.6 * bend_f1)) &&
                  near(b0.strands[1].settings.bend_stiffness.middle, static_cast<float>(6.9 * bend_f1)) &&
                  near(b0.strands[1].settings.bend_stiffness.tip, static_cast<float>(4.1 * bend_f1)),
              "cooked strand 1 ribbon omitted bendStiffness varied at i=1");
        check(near(b0.strands[1].settings.delay, delay_f1) && near(b0.strands[1].settings.drag, 5.5f) &&
                  near(b0.strands[1].settings.lift, 0.33f),
              "cooked strand 1 ribbon preset internal settings");
    }
    if (b0.colliders.size() == 2) {
        check(b0.colliders[0].is_sphere() && b0.colliders[0].joint_a == 17 && near(b0.colliders[0].radius, 0.08f),
              "cooked collider 0 sphere");
        check(!b0.colliders[1].is_sphere() && b0.colliders[1].joint_a == 15 && b0.colliders[1].joint_b == 17 &&
                  near(b0.colliders[1].radius, 0.11f),
              "cooked collider 1 capsule");
    }
}

void test_all_presets_file(const char* path) {
    std::ifstream in(path, std::ios::binary);
    const Bytes raw{std::istreambuf_iterator<char>(in), {}};
    check(!raw.empty(), "cooked all_presets .kbones read");
    kst::File f;
    const char* why = nullptr;
    check(kst::parse(raw.data(), raw.size(), f, &why), why ? why : "cooked all_presets .kbones parses");
    const auto& b0 = f.body(false);
    check(f.has_strands && f.bodies.size() == 1 && b0.strands.size() == 16 && f.own() == 32, "all 16 presets parsed");
    if (b0.strands.size() == 16) {
        for (size_t i = 0; i < 16; ++i) {
            const uint16_t expected_mask = (i == 6 || i == 10 || i == 15) ? 0xFE1Fu : 0xFFFFu;
            check(b0.strands[i].body_shapes == expected_mask, "preset body_shapes mask matches leaveOut");
            const float expected_delay = static_cast<float>(0.61 * 0.30 * 1.055 * (1.0 + 0.09 * std::sin(1.7 * static_cast<double>(i))));
            check(near(b0.strands[i].settings.delay, expected_delay), "preset baked delay at L=0.30");
        }
    }
}

void test_cooked_female_file(const char* path) {
    std::ifstream in(path, std::ios::binary);
    const Bytes raw{std::istreambuf_iterator<char>(in), {}};
    check(!raw.empty(), "cooked strand_female .kbones read");
    kst::File f;
    const char* why = nullptr;
    check(kst::parse(raw.data(), raw.size(), f, &why), why ? why : "cooked strand_female .kbones parses");
    check(f.has_strands && f.bodies.size() == 2 && f.bind.size() == 5 && f.own() == 5, "cooked 2-body file parsed");
    if (f.bodies.size() == 2 && f.bind.size() == 5) {
        const auto& bm = f.body(false);
        const auto& bf = f.body(true);
        check(&bm == &f.bodies[0] && &bf == &f.bodies[1], "cooked body(false)/body(true) dispatch");
        check(near(f.bind[0].turn[3], 1.0f) && near(f.bind[0].place[1], -0.08f), "cooked bind pose differs from rest");
        check(bm.rest[0].turn[0] > 0.17f && near(bm.rest[0].turn[2], 0.0f), "cooked male rest pose from KBN1");
        check(near(bf.rest[0].turn[0], 0.0f) && bf.rest[0].turn[2] > 0.29f, "cooked female rest pose from KST1");
        check(bm.strands.size() == 2 && bm.colliders.size() == 2, "cooked body 0 strands and colliders");
        check(bm.strands[0].support_kind == kst::kSupportBodyShape && bm.strands[0].support_index == 9,
              "cooked body 0 rear support 9");
        check(bf.strands.size() == 1 && bf.colliders.empty(), "cooked body 1 strands and colliders");
        check(bf.strands[0].body_shapes == 0xFE1Fu && bf.strands[0].support_kind == kst::kSupportNone,
              "cooked body 1 frontLock body_shapes 0xFE1F and no support");
    }
}

}  // namespace

int main(int argc, char** argv) {
    test_plain_kbn1();
    test_minimal_2_bone_and_max_153_bone();
    test_separate_bind_and_two_bodies();
    test_max_strands_colliders_and_routes();
    test_dependent_strands();
    test_extra_settings_forward_compat();
    test_refusals();
    test_rig_without_strands();
    test_rig_with_strands();
    test_rig_refusals();
    test_fuzz();
    if (argc > 1) test_cooked_file(argv[1]);
    if (argc > 2) test_all_presets_file(argv[2]);
    if (argc > 3) test_cooked_female_file(argv[3]);
    if (g_fail) {
        std::fprintf(stderr, "strand_file_test: FAIL (%d failures)\n", g_fail);
        return 1;
    }
    std::printf("strand_file_test: PASS (%d checks)\n", g_checks);
    return 0;
}
