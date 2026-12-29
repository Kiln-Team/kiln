// SPDX-License-Identifier: MIT
// Host unit + mutation tests for strand_file_core.h (.kbones KBN1 + optional KST1 strand block).
// Built and run under ASan+UBSan by native/services/visuals/tests/run.sh.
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

static_assert(kst::kSettingsFloats == 32, "draft 2 solver v1 Settings has 32 floats");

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
    s.bend_stiffness = {14.0f, 10.0f, 7.0f};
    s.damping = {9.0f, 6.0f, 4.0f};
    s.lag = {0.85f, 1.0f, 1.2f};
    s.gravity_scale = {1.0f, 1.0f, 1.0f};
    s.inertia = {1.0f, 1.0f, 1.0f};
    s.wind = {0.5f, 0.5f, 0.5f};
    s.radius = {0.006f, 0.006f, 0.006f};
    s.cohesion = {0.0f, 0.0f, 0.0f};
    s.delay = 0.14f;
    s.drag = 1.0f;
    s.angular = 1.0f;
    s.max_slope = 0.8f;
    s.lift = 0.0f;
    s.axis_response = {1.0f, 1.0f, 1.0f};
    return s;
}

struct BoneDef {
    std::string name;
    uint16_t parent = 17;  // j17_Head
    uint16_t flags = 0;
    float pos[3] = {0.0f, -0.05f, 0.0f};
};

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
        push_f32(out, 0.0f);
        push_f32(out, 0.0f);
        push_f32(out, 0.0f);
        push_f32(out, 1.0f);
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

Bytes build_kst1_block(const std::vector<StrandDef>& strands, const std::vector<kst::Collider>& colliders,
                       const std::vector<kst::Route>& routes, uint16_t ext_ver = kst::kExtVersion,
                       uint16_t solver_ver = kst::kSolverVersion, uint16_t reserved = 0, uint32_t set_flags = 0) {
    Bytes payload;
    push_u16(payload, static_cast<uint16_t>(strands.size()));
    push_u16(payload, static_cast<uint16_t>(colliders.size()));
    push_u16(payload, static_cast<uint16_t>(routes.size()));
    push_u16(payload, reserved);
    push_u32(payload, set_flags);

    for (const StrandDef& s : strands) {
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
    for (const kst::Collider& c : colliders) {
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

Bytes append_bytes(Bytes a, const Bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

// Verify refusal sets *why and leaves `out` untouched.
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
    check(f.strands.empty() && f.colliders.empty() && f.routes.empty(), "plain KBN1 strand tables empty");

    // swings_only plain KBN1 also parses cleanly
    const Bytes sw = build_kbn1({{"tail_1", 17, 1}, {"tail_2", 102, 1}}, 1);
    kst::File fsw;
    check(kst::parse(sw.data(), sw.size(), fsw, &why), why ? why : "swings_only plain KBN1 parses");
    check(!fsw.has_strands && fsw.set.swings_only, "swings_only preserved");
}

void test_minimal_2_bone_and_max_153_bone() {
    // 2 bones
    const Bytes raw2 = append_bytes(build_kbn1({{"s_0", 17, 0}, {"s_1", 102, 0}}), build_kst1_block({{102, 103}}, {}, {}));
    kop::Set base;
    kst::File f2;
    const char* why = nullptr;
    check(kop::Set::parse(raw2.data(), raw2.size(), base, &why), "kop::Set::parse accepts KBN1+KST1");
    check(kst::parse(raw2.data(), raw2.size(), f2, &why), why ? why : "2-bone strand parses");
    check(f2.has_strands && f2.strands.size() == 1 && f2.strands[0].uses_body() && f2.strands[0].body_shapes == kst::kAllBodyShapes,
          "2-bone strand fields");
    check(f2.strands[0].uses_body_shape(0) && f2.strands[0].uses_body_shape(15) && !f2.strands[0].uses_body_shape(16),
          "2-bone uses_body_shape accessor");
    const auto chain2 = f2.strand_bones(0);
    check(chain2.size() == 2 && chain2[0] == 102 && chain2[1] == 103, "2-bone strand_bones");

    // 153 bones in one strand
    std::vector<BoneDef> b153;
    b153.reserve(kst::kMaxOwn);
    for (uint32_t i = 0; i < kst::kMaxOwn; ++i)
        b153.push_back({"b_" + std::to_string(i), static_cast<uint16_t>(i == 0 ? 17 : kst::kGameJoints + i - 1), 0});
    const Bytes raw153 = append_bytes(
        build_kbn1(b153), build_kst1_block({{102, static_cast<uint16_t>(kst::kGameJoints + kst::kMaxOwn - 1)}}, {}, {}));
    kst::File f153;
    check(kst::parse(raw153.data(), raw153.size(), f153, &why), why ? why : "153-bone strand parses");
    const auto chain153 = f153.strand_bones(0);
    check(chain153.size() == 153 && chain153.front() == 102 && chain153.back() == 254, "153-bone strand_bones");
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
        sd.body_shapes = 0;  // 32 own colliders requires no strand using body shapes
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

    const Bytes raw = append_bytes(build_kbn1(bones), build_kst1_block(strands, colliders, routes));
    kst::File f;
    const char* why = nullptr;
    check(kst::parse(raw.data(), raw.size(), f, &why), why ? why : "76 strands + 32 colliders + routes parse");
    check(f.strands.size() == 76 && f.colliders.size() == 32 && f.routes.size() == 3, "max table counts");
    check(f.strands[0].collider_mask == 0xffffffffu && f.strands[75].collider_mask == 0x80000000u, "32-bit collider masks");
    check(f.colliders[0].is_sphere() && !f.colliders[1].is_sphere(), "sphere vs capsule detection");
    const kst::Route* found = f.find_route(make_uuid(2));
    check(found != nullptr && found->companion == make_uuid(102), "find_route hit");
    check(f.find_route(make_uuid(99)) == nullptr, "find_route miss");

    // Support fields (none, own collider, body shape including unknown shape number < 16 and bit off in body_shapes) + 16 own colliders with body
    {
        const std::vector<BoneDef> b6 = {{"a0", 17}, {"a1", 102}, {"b0", 17}, {"b1", 104}, {"c0", 17}, {"c1", 106}};
        std::vector<kst::Collider> c16(colliders.begin(), colliders.begin() + 16);
        StrandDef s0{102, 103, 0u, kst::kAllBodyShapes};
        s0.support_kind = kst::kSupportNone;
        s0.support_index = 0;
        s0.outward = {0.0f, 0.0f, 0.0f};
        StrandDef s1{104, 105, 0xffffu, 0u};
        s1.support_kind = kst::kSupportOwnCollider;
        s1.support_index = 15;
        s1.outward = {-0.5f, 0.25f, 0.8f};
        // Partial mask: only bit 1 set (0x0002), while support_index is 15 (bit 15 OFF in body_shapes, still valid!)
        StrandDef s2{106, 107, 0u, 0x0002u};
        s2.support_kind = kst::kSupportBodyShape;
        s2.support_index = 15;
        s2.outward = {0.0f, 0.0f, -1.0f};

        const Bytes ok16 = append_bytes(build_kbn1(b6), build_kst1_block({s0, s1, s2}, c16, {}));
        kst::File f16;
        check(kst::parse(ok16.data(), ok16.size(), f16, &why), why ? why : "16 own colliders with body + supports parse");
        check(f16.strands.size() == 3 && f16.colliders.size() == 16, "16-with-body counts");
        check(f16.strands[0].body_shapes == 0xffffu && f16.strands[0].uses_body(), "all body shapes");
        check(f16.strands[0].support_kind == kst::kSupportNone && f16.strands[0].support_index == 0, "support kind 0");
        check(f16.strands[1].body_shapes == 0u && !f16.strands[1].uses_body(), "no body shapes");
        check(f16.strands[1].support_kind == kst::kSupportOwnCollider && f16.strands[1].support_index == 15, "support kind 1");
        check(near(f16.strands[1].outward.x, -0.5f) && near(f16.strands[1].outward.y, 0.25f) && near(f16.strands[1].outward.z, 0.8f),
              "support outward vector");
        check(f16.strands[2].body_shapes == 0x0002u && f16.strands[2].uses_body() &&
                  f16.strands[2].uses_body_shape(1) && !f16.strands[2].uses_body_shape(15),
              "partial body_shapes mask accessor");
        check(f16.strands[2].support_kind == kst::kSupportBodyShape && f16.strands[2].support_index == 15,
              "support kind 2 allowed even when support bit is off in body_shapes");

        // 17 own colliders when any strand has body_shapes != 0 (even a single high bit 0x8000) -> refused with 16 and 32
        std::vector<kst::Collider> c17(colliders.begin(), colliders.begin() + 17);
        StrandDef s_high{102, 103, 0u, 0x8000u};
        const Bytes bad17 = append_bytes(build_kbn1(b6), build_kst1_block({s_high, s1}, c17, {}));
        expect_refuse(bad17, "17 own colliders with partial body_shapes refused", "16");
        expect_refuse(bad17, "17 own colliders with partial body_shapes names 32 too", "32");
    }
}

void test_dependent_strands() {
    // Carrier strand 0: 102 -> 103 -> 104 (on head 17)
    // Direct dependent strand 1: 105 -> 106 (root 105 hangs on 103)
    // Static bridge own bone 107 hangs on 104; indirect dependent strand 2: 108 -> 109 (root 108 hangs on 107)
    const std::vector<BoneDef> bones = {
        {"c0", 17},   // 102
        {"c1", 102},  // 103
        {"c2", 103},  // 104
        {"d0", 103},  // 105 (direct dependent on strand 0)
        {"d1", 105},  // 106
        {"br", 104},  // 107 (static own bone on strand 0)
        {"i0", 107},  // 108 (indirect dependent on strand 0 via 107)
        {"i1", 108},  // 109
    };
    const StrandDef s_carrier{102, 104};
    const StrandDef s_direct{105, 106};
    const StrandDef s_indirect{108, 109};

    // Valid order: carrier first
    {
        const Bytes raw = append_bytes(build_kbn1(bones), build_kst1_block({s_carrier, s_direct, s_indirect}, {}, {}));
        kst::File f;
        const char* why = nullptr;
        check(kst::parse(raw.data(), raw.size(), f, &why), why ? why : "dependent strands carrier-first parses");
        check(f.strands.size() == 3, "3 dependent strands parsed");
    }
    // Invalid order: direct dependent before carrier
    {
        const Bytes raw = append_bytes(build_kbn1(bones), build_kst1_block({s_direct, s_carrier}, {}, {}));
        expect_refuse(raw, "direct dependent before carrier refused", "carrying strand");
    }
    // Invalid order: indirect dependent (through static bone 107) before carrier
    {
        const Bytes raw = append_bytes(build_kbn1(bones), build_kst1_block({s_indirect, s_carrier}, {}, {}));
        expect_refuse(raw, "indirect dependent before carrier refused", "carrying strand");
    }
}

void test_extra_settings_forward_compat() {
    const std::vector<BoneDef> bones = {{"s0", 17}, {"s1", 102}};
    StrandDef sd{102, 103};
    sd.extra_settings = {1.25f, -3.5f, 0.0f, 42.0f};
    const Bytes ok_raw = append_bytes(build_kbn1(bones), build_kst1_block({sd}, {}, {}));
    kst::File f;
    const char* why = nullptr;
    check(kst::parse(ok_raw.data(), ok_raw.size(), f, &why), why ? why : "extra trailing finite settings parse");
    check(f.strands.size() == 1 && f.strands[0].settings_count == 36, "settings_count preserved");
    check(near(f.strands[0].settings.bend_stiffness.root, 14.0f) && near(f.strands[0].settings.axis_response.z, 1.0f),
          "v1 settings intact with extra floats");

    // Non-finite extra setting refused
    sd.extra_settings[2] = std::numeric_limits<float>::quiet_NaN();
    expect_refuse(append_bytes(build_kbn1(bones), build_kst1_block({sd}, {}, {})), "NaN extra setting refused", "finite");
    sd.extra_settings[2] = std::numeric_limits<float>::infinity();
    expect_refuse(append_bytes(build_kbn1(bones), build_kst1_block({sd}, {}, {})), "Inf extra setting refused", "finite");
}

void test_refusals() {
    const std::vector<BoneDef> bones = {{"a0", 17}, {"a1", 102}, {"b0", 17}, {"b1", 104}};
    const std::vector<kst::Collider> one_col = {{17, 17, {0, 0.1f, 0}, {0, 0.1f, 0}, 0.08f}};
    const std::vector<kst::Route> one_route = {{make_uuid(10), make_uuid(20)}};
    const Bytes base_kbn = build_kbn1(bones);
    const size_t names_end = base_kbn.size();
    const Bytes valid = append_bytes(base_kbn, build_kst1_block({{102, 103, 1u}}, one_col, one_route));

    // Every truncation inside KST1 fails cleanly
    for (size_t cut = names_end + 1; cut < valid.size(); ++cut) {
        Bytes trunc(valid.begin(), valid.begin() + static_cast<ptrdiff_t>(cut));
        expect_refuse(trunc, "truncated KST1 refused");
    }

    // Bad KBN1 name cases
    {
        Bytes no_nul = base_kbn;
        no_nul.back() = 'x';
        expect_refuse(no_nul, "non-NUL-terminated bone name refused", "NUL");
    }
    {
        Bytes empty_name = build_kbn1({{"", 17}, {"a1", 102}});
        expect_refuse(empty_name, "empty bone name refused", "empty");
    }
    {
        Bytes bad_off = base_kbn;
        patch_u32(bad_off, kop::kSetHeaderBytes + 44, 0);
        expect_refuse(bad_off, "bone name offset before blob refused", "outside");
    }

    // Swing + strands conflict
    expect_refuse(append_bytes(build_kbn1({{"a0", 17, 1}, {"a1", 102, 1}}, 1), build_kst1_block({{102, 103}}, {}, {})),
                  "swings_only + KST1 refused", "swing");
    expect_refuse(append_bytes(build_kbn1({{"a0", 17, 0}, {"a1", 102, 1}}, 0), build_kst1_block({{102, 103}}, {}, {})),
                  "per-bone swing + KST1 refused", "swing");

    // Trailing non-KST1 garbage
    expect_refuse(append_bytes(base_kbn, {'B', 'A', 'D', '!', 0, 0, 0, 0, 0, 0, 0, 0}), "unknown trailing tag refused", "KST1");
    expect_refuse(append_bytes(base_kbn, {1, 2, 3}), "short trailing garbage refused", "truncated");

    // Header versions & payload length mismatch
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103}}, {}, {}, 2, 1)), "ext version 2 refused", "version");
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103}}, {}, {}, 1, 2)), "solver version 2 refused", "solver");
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103}}, {}, {}, 1, 1, 1, 0)), "reserved != 0 refused", "reserved");
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103}}, {}, {}, 1, 1, 0, 1)), "set flags != 0 refused", "flags");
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

    // Counts
    expect_refuse(append_bytes(base_kbn, build_kst1_block({}, {}, {})), "0 strands refused", "strand count");
    {
        Bytes bad = valid;
        patch_u16(bad, names_end + 12, 77);
        expect_refuse(bad, "77 strands refused", "strand count");
    }
    {
        Bytes bad = valid;
        patch_u16(bad, names_end + 14, 33);
        expect_refuse(bad, "33 colliders refused", "collider count");
    }
    {
        Bytes bad = valid;
        patch_u16(bad, names_end + 16, 4097);
        expect_refuse(bad, "4097 routes refused", "route count");
    }

    // Bad strand joints / branch / sharing
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{17, 103}}, {}, {})), "player root joint refused", "root");
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 200}}, {}, {})), "tip past own refused", "tip");
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 102}}, {}, {})), "root == tip refused", "same bone");
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 105}}, {}, {})), "tip on sibling branch refused", "descendant");
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103}, {102, 103}}, {}, {})), "shared bones refused", "share");

    // Mask & settings_count (every 16-bit body_shapes mask is accepted)
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103, 1u}}, {}, {})), "mask bit past 0 colliders refused", "mask");
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103, 2u}}, one_col, {})), "mask bit past 1 collider refused", "mask");
    {
        kst::File f_mask;
        const char* mwhy = nullptr;
        const Bytes ok_mask = append_bytes(base_kbn, build_kst1_block({{102, 103, 0u, 0xaaaa}}, {}, {}));
        check(kst::parse(ok_mask.data(), ok_mask.size(), f_mask, &mwhy), mwhy ? mwhy : "arbitrary body_shapes mask accepted");
        check(f_mask.strands.size() == 1 && f_mask.strands[0].body_shapes == 0xaaaa, "arbitrary body_shapes preserved");
    }
    {
        Bytes bad = append_bytes(base_kbn, build_kst1_block({{102, 103}}, {}, {}));
        // settings_count is at names_end + 12 (ext hdr) + 12 (set hdr) + 10 = names_end + 34
        patch_u16(bad, names_end + 34, 31);
        expect_refuse(bad, "settings_count 31 refused", "settings count");
        patch_u16(bad, names_end + 34, 257);
        expect_refuse(bad, "settings_count 257 refused", "settings count");
    }

    // Support kind, support index, strand reserved, and outward vector validation
    {
        StrandDef bad_kind{102, 103};
        bad_kind.support_kind = 3;
        expect_refuse(append_bytes(base_kbn, build_kst1_block({bad_kind}, {}, {})), "support_kind 3 refused", "support kind");

        StrandDef bad_none_idx{102, 103};
        bad_none_idx.support_kind = kst::kSupportNone;
        bad_none_idx.support_index = 1;
        expect_refuse(append_bytes(base_kbn, build_kst1_block({bad_none_idx}, one_col, {})), "support_kind 0 with index 1 refused", "support index");

        StrandDef bad_own_idx{102, 103, 0u, 0u};
        bad_own_idx.support_kind = kst::kSupportOwnCollider;
        bad_own_idx.support_index = 1;
        expect_refuse(append_bytes(base_kbn, build_kst1_block({bad_own_idx}, one_col, {})), "support_kind 1 past collider_count refused", "support index");

        StrandDef bad_body_flag{102, 103, 0u, 0u};
        bad_body_flag.support_kind = kst::kSupportBodyShape;
        bad_body_flag.support_index = 0;
        expect_refuse(append_bytes(base_kbn, build_kst1_block({bad_body_flag}, {}, {})), "support_kind 2 without body flag refused", "body");

        StrandDef bad_body_idx{102, 103, 0u, kst::kAllBodyShapes};
        bad_body_idx.support_kind = kst::kSupportBodyShape;
        bad_body_idx.support_index = 16;
        expect_refuse(append_bytes(base_kbn, build_kst1_block({bad_body_idx}, {}, {})), "support_kind 2 index 16 refused", "16");

        StrandDef bad_rsv{102, 103};
        bad_rsv.strand_reserved = 1;
        expect_refuse(append_bytes(base_kbn, build_kst1_block({bad_rsv}, {}, {})), "strand reserved != 0 refused", "reserved");

        StrandDef bad_out_nan{102, 103};
        bad_out_nan.outward = {0.0f, std::numeric_limits<float>::quiet_NaN(), 0.0f};
        expect_refuse(append_bytes(base_kbn, build_kst1_block({bad_out_nan}, {}, {})), "outward NaN refused", "outward");

        StrandDef bad_out_hi{102, 103};
        bad_out_hi.outward = {0.0f, 0.0f, 1001.0f};
        expect_refuse(append_bytes(base_kbn, build_kst1_block({bad_out_hi}, {}, {})), "outward > 1000 refused", "outward");

        StrandDef bad_out_lo{102, 103};
        bad_out_lo.outward = {-1001.0f, 0.0f, 0.0f};
        expect_refuse(append_bytes(base_kbn, build_kst1_block({bad_out_lo}, {}, {})), "outward < -1000 refused", "outward");
    }

    // Out-of-range and NaN for every single setting slot (all 32 floats)
    {
        const Bytes base_one = append_bytes(base_kbn, build_kst1_block({{102, 103}}, {}, {}));
        const size_t floats_at = names_end + kst::kExtHeaderBytes + kst::kSetBodyHeaderBytes + kst::kStrandHeaderBytes;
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
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103}}, {{106, 17, {}, {}, 0.1f}}, {})), "collider joint_a past own refused",
                  "joint");
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103}}, {{17, 106, {}, {}, 0.1f}}, {})), "collider joint_b past own refused",
                  "joint");
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103}}, {{17, 17, {100.1f, 0, 0}, {}, 0.1f}}, {})),
                  "collider coord > 100 refused", "endpoint");
    expect_refuse(
        append_bytes(base_kbn, build_kst1_block({{102, 103}}, {{17, 17, {}, {0, std::numeric_limits<float>::quiet_NaN(), 0}, 0.1f}}, {})),
        "collider NaN endpoint refused", "endpoint");
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103}}, {{17, 17, {}, {}, 0.0f}}, {})), "collider zero radius refused",
                  "radius");
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103}}, {{17, 17, {}, {}, 0.009f}}, {})), "collider radius < 0.01 refused",
                  "radius");
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103}}, {{17, 17, {}, {}, -0.1f}}, {})), "collider negative radius refused",
                  "radius");
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103}}, {{17, 17, {}, {}, 0.51f}}, {})), "collider radius > 0.50 refused",
                  "radius");
    // colliderOrder: strand 0 cannot use a collider on its own bone (102) or on strand 1's bone (104)
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103, 1u, 0u}}, {{102, 102, {}, {}, 0.1f}}, {})),
                  "collider on own strand bone refused", "same or a later strand");
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103, 1u, 0u}, {104, 105, 0u, 0u}}, {{104, 104, {}, {}, 0.1f}}, {})),
                  "collider on later strand bone refused", "same or a later strand");
    // collider on an earlier strand's bone IS allowed
    {
        const Bytes ok_earlier = append_bytes(base_kbn, build_kst1_block({{102, 103, 0u, 0u}, {104, 105, 1u, 0u}}, {{102, 102, {}, {}, 0.1f}}, {}));
        kst::File fe;
        const char* why_e = nullptr;
        check(kst::parse(ok_earlier.data(), ok_earlier.size(), fe, &why_e), why_e ? why_e : "collider on earlier strand bone accepted");
    }

    // Bad routes
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103}}, {}, {{kop::Uuid{}, make_uuid(2)}})), "zero route source refused",
                  "source GUID is zero");
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103}}, {}, {{make_uuid(1), kop::Uuid{}}})), "zero route companion refused",
                  "companion GUID is zero");
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103}}, {}, {{make_uuid(1), make_uuid(1)}})), "self route refused",
                  "equal");
    expect_refuse(append_bytes(base_kbn, build_kst1_block({{102, 103}}, {}, {{make_uuid(1), make_uuid(2)}, {make_uuid(1), make_uuid(3)}})),
                  "duplicate route source refused", "duplicated");
}

void verify_invariants(const kst::File& f) {
    check(f.own() >= 1 && f.own() <= kst::kMaxOwn, "fuzz: own count in range");
    check(f.names.size() == f.own(), "fuzz: names count == own");
    if (!f.has_strands) return;
    check(!f.set.swings_only, "fuzz: no swings_only with strands");
    check(f.strands.size() >= 1 && f.strands.size() <= kst::kMaxStrands, "fuzz: strand count");
    check(f.colliders.size() <= kst::kMaxColliders, "fuzz: collider count");
    check(f.routes.size() <= kst::kMaxRoutes, "fuzz: route count");
    bool any_body = false;
    for (size_t i = 0; i < f.strands.size(); ++i) {
        const auto& st = f.strands[i];
        if (st.uses_body()) any_body = true;
        check(st.support_kind <= kst::kSupportBodyShape, "fuzz: support_kind <= 2");
        if (st.support_kind == kst::kSupportNone) check(st.support_index == 0, "fuzz: kind 0 index 0");
        if (st.support_kind == kst::kSupportOwnCollider) check(st.support_index < f.colliders.size(), "fuzz: kind 1 index");
        if (st.support_kind == kst::kSupportBodyShape)
            check(st.uses_body() && st.support_index < kst::kBodyColliderSlots, "fuzz: kind 2");
        const auto chain = f.strand_bones(i);
        check(chain.size() >= 2 && chain.size() <= kst::kMaxOwn, "fuzz: strand chain length");
        check(chain.front() == st.root_joint && chain.back() == st.tip_joint, "fuzz: strand endpoints");
    }
    if (any_body) check(f.colliders.size() <= kst::kMaxOwnCollidersWithBody, "fuzz: <= 16 own colliders when body used");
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
    StrandDef f0{102, 104, 1u, 0xfffbu};
    f0.support_kind = kst::kSupportBodyShape;
    f0.support_index = 2;
    f0.outward = {0.0f, 0.2f, -1.0f};
    StrandDef f1{105, 106, 2u, 0u};
    f1.support_kind = kst::kSupportOwnCollider;
    f1.support_index = 1;
    f1.outward = {1.0f, 0.0f, 0.0f};
    const Bytes seed_file = append_bytes(
        build_kbn1(bones),
        build_kst1_block({f0, f1},
                         {{17, 17, {0, 0.1f, 0}, {0, 0.1f, 0}, 0.08f}, {15, 17, {0, 0, 0}, {0, 0.2f, 0}, 0.12f}},
                         {{make_uuid(1), make_uuid(2)}, {make_uuid(3), make_uuid(4)}}));

    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    std::mt19937_64 rng(0x57a4d5123456789ull);
    uint64_t rounds = 0, accepted = 0;
    while (!g_fail && std::chrono::steady_clock::now() < until) {
        const Bytes broken = mutate(seed_file, rng);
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
    check(f.own() == 5, "cooked strand set has 5 own bones");
    check(f.strands.size() == 2, "cooked strand set has 2 strands");
    check(f.colliders.size() == 2, "cooked strand set has 2 colliders");
    check(f.routes.size() == 2, "cooked strand set has 2 routes");
    if (f.strands.size() == 2) {
        check(f.strands[0].root_joint == 102 && f.strands[0].tip_joint == 104, "cooked strand 0 joints");
        check(f.strands[0].uses_body() && f.strands[0].body_shapes == kst::kAllBodyShapes && f.strands[0].collider_mask == 0u,
              "cooked strand 0 body_shapes 0xFFFF");
        check(f.strands[0].support_kind == kst::kSupportNone && f.strands[0].support_index == 0 &&
                  near(f.strands[0].outward.x, 0.0f) && near(f.strands[0].outward.y, 0.0f) && near(f.strands[0].outward.z, -1.0f),
              "cooked strand 0 hair preset outward (0, 0, -1) and default support");
        check(near(f.strands[0].settings.bend_stiffness.root, 25.0f) && near(f.strands[0].settings.bend_stiffness.middle, 15.0f) &&
                  near(f.strands[0].settings.bend_stiffness.tip, 8.0f),
              "cooked strand 0 explicit bendStiffness unvaried");
        check(near(f.strands[0].settings.delay, static_cast<float>(0.095 * 1.055)),
              "cooked strand 0 length-clamped delay at i=0");
        check(near(f.strands[0].settings.drag, 0.86f) && near(f.strands[0].settings.lift, 0.64f) &&
                  near(f.strands[0].settings.axis_response.x, 11.4f),
              "cooked strand 0 final hair preset internals");
        check(near(f.strands[0].settings.cohesion.root, 0.3f) && near(f.strands[0].settings.cohesion.tip, 0.3f),
              "cooked strand 0 cohesion scalar expanded");
        check(f.strands[1].root_joint == 105 && f.strands[1].tip_joint == 106, "cooked dependent strand 1 joints");
        check(!f.strands[1].uses_body() && f.strands[1].body_shapes == 0u && f.strands[1].collider_mask == 3u,
              "cooked strand 1 custom collider mask and body_shapes 0");
        check(f.strands[1].support_kind == kst::kSupportNone && f.strands[1].support_index == 0 &&
                  near(f.strands[1].outward.x, 0.0f) && near(f.strands[1].outward.y, 0.0f) && near(f.strands[1].outward.z, 0.0f),
              "cooked strand 1 default support and outward");
        const double bend_f1 = 1.0 + 0.08 * std::sin(2.4 * 1.0);
        const float delay_f1 = static_cast<float>(0.095 * 1.055 * (1.0 + 0.09 * std::sin(1.7 * 1.0)));
        check(near(f.strands[1].settings.bend_stiffness.root, static_cast<float>(10.0 * bend_f1)) &&
                  near(f.strands[1].settings.bend_stiffness.middle, static_cast<float>(8.0 * bend_f1)) &&
                  near(f.strands[1].settings.bend_stiffness.tip, static_cast<float>(5.0 * bend_f1)),
              "cooked strand 1 ribbon omitted bendStiffness varied at i=1");
        check(near(f.strands[1].settings.delay, delay_f1) && near(f.strands[1].settings.drag, 1.25f) &&
                  near(f.strands[1].settings.lift, 0.0f),
              "cooked strand 1 ribbon preset internal settings");
    }
    if (f.colliders.size() == 2) {
        check(f.colliders[0].is_sphere() && f.colliders[0].joint_a == 17 && near(f.colliders[0].radius, 0.08f),
              "cooked collider 0 sphere");
        check(!f.colliders[1].is_sphere() && f.colliders[1].joint_a == 15 && f.colliders[1].joint_b == 17 &&
                  near(f.colliders[1].radius, 0.11f),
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
    check(f.has_strands && f.strands.size() == 16 && f.own() == 32, "all 16 presets parsed");
    // frontCurl (6), beard (10), frontLock (15) omit arms 5,6,7,8 -> 0xFE1F; all others 0xFFFF
    if (f.strands.size() == 16) {
        for (size_t i = 0; i < 16; ++i) {
            const uint16_t expected_mask = (i == 6 || i == 10 || i == 15) ? 0xFE1Fu : 0xFFFFu;
            check(f.strands[i].body_shapes == expected_mask, "preset body_shapes mask matches leaveOut");
            const float expected_delay = static_cast<float>(0.61 * 0.30 * 1.055 * (1.0 + 0.09 * std::sin(1.7 * static_cast<double>(i))));
            check(near(f.strands[i].settings.delay, expected_delay), "preset baked delay at L=0.30");
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    test_plain_kbn1();
    test_minimal_2_bone_and_max_153_bone();
    test_max_strands_colliders_and_routes();
    test_dependent_strands();
    test_extra_settings_forward_compat();
    test_refusals();
    test_fuzz();
    if (argc > 1) test_cooked_file(argv[1]);
    if (argc > 2) test_all_presets_file(argv[2]);
    if (g_fail) {
        std::fprintf(stderr, "strand_file_test: FAIL (%d failures)\n", g_fail);
        return 1;
    }
    std::printf("strand_file_test: PASS (%d checks)\n", g_checks);
    return 0;
}
