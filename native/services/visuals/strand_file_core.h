// SPDX-License-Identifier: MIT
// gate: binder visuals (game-free reader for .kbones KBN1 files with an optional KST1 strand block; docs/re/bone-layer.md,
// tests/strand_file_test.cpp)
//
// Plain KBN1 bone sets end right after their NUL-terminated bone names (`has_strands == false`). Sets authored with
// `strands` append one tagged `KST1` block immediately after the last bone name's NUL byte. Existing `kop::Set::parse`
// stops after the bone table and ignores the extension; `kst::parse` validates the full KBN1 file, the names blob, and
// the KST1 block when present (including the own bones' bind pose and 1 or 2 body configurations).
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "own_pose_core.h"

namespace kst {

// kiln-game-value: kept: bone_clip_core.h's count of the player's joints
constexpr uint32_t kGameJoints = kop::kGameJoints;
constexpr uint32_t kMaxOwn = kop::kMaxOwn;

// kiln-game-value: not a game value: KST1 binary format versions, limits and record sizes
constexpr uint16_t kExtVersion = 1;
// kiln-game-value: not a game value: KST1 binary format versions, limits and record sizes
constexpr uint16_t kSolverVersion = 1;
// kiln-game-value: not a game value: KST1 binary format versions, limits and record sizes
constexpr uint16_t kMinBodies = 1, kMaxBodies = 2;
// kiln-game-value: not a game value: KST1 binary format versions, limits and record sizes
constexpr uint32_t kMinStrandBones = 2, kMaxStrandBones = kMaxOwn;
// kiln-game-value: not a game value: KST1 binary format versions, limits and record sizes
constexpr uint32_t kMaxStrands = kMaxOwn / 2;
// kiln-game-value: not a game value: KST1 binary format versions, limits and record sizes
constexpr uint32_t kMaxColliders = 32;
// kiln-game-value: not a game value: KST1 binary format versions, limits and record sizes
constexpr uint32_t kBodyColliderSlots = 16;
// kiln-game-value: not a game value: KST1 v1 shapes, slots 14 and 15 are reserved
constexpr uint32_t kKnownBodyShapes = 14;
// kiln-game-value: not a game value: KST1 binary format versions, limits and record sizes
constexpr uint32_t kMaxOwnCollidersWithBody = kMaxColliders - kBodyColliderSlots;
// kiln-game-value: not a game value: KST1 binary format versions, limits and record sizes
constexpr uint32_t kMaxRoutes = 4096;
// kiln-game-value: not a game value: KST1 binary format versions, limits and record sizes
constexpr uint32_t kMaxSettingsFloats = 256;
// kiln-game-value: not a game value: KST1 binary format versions, limits and record sizes
constexpr uint16_t kAllBodyShapes = 0xffffu;
// kiln-game-value: not a game value: KST1 strand support kind tags
constexpr uint8_t kSupportNone = 0u, kSupportOwnCollider = 1u, kSupportBodyShape = 2u;
// kiln-game-value: not a game value: KST1 block header, set header, pose joint (turn[4]+place[3]), body header, strand header, collider and route sizes
constexpr size_t kExtHeaderBytes = 12, kSetBodyHeaderBytes = 12, kPoseJointBytes = 28, kBodyHeaderBytes = 8,
                 kStrandHeaderBytes = 28, kColliderBytes = 32, kRouteBytes = 32;
// kiln-game-value: not a game value: KST1 collider coordinate, radius, pose and outward bounds in metres (matching core/strand_pose.h)
constexpr float kMaxColliderCoord = 100.0f, kMinColliderRadius = 0.01f, kMaxColliderRadius = 0.50f,
                kMaxOutwardCoord = 1000.0f, kMaxPoseCoord = 1000.0f;

// Single source of truth for flat Settings layout (kiln::strands::v1::Settings order, core/strand_types.h + PRESETS.md).
// Adding, removing or reordering a setting is a change in this table alone.
//   CURVE(field, low, high)  -> 3 floats (root, middle, tip)
//   SCALAR(field, low, high) -> 1 float
//   VEC3(field, low, high)   -> 3 floats (x, y, z)
#define KST_SETTINGS_FIELDS(CURVE, SCALAR, VEC3) \
    CURVE(bend_stiffness, 0.0f, 32.0f)           \
    CURVE(damping, 0.0f, 30.0f)                  \
    CURVE(lag, 0.0f, 3.0f)                       \
    CURVE(gravity_scale, -10.0f, 10.0f)          \
    CURVE(inertia, 0.0f, 10.0f)                  \
    CURVE(wind, 0.0f, 10.0f)                     \
    CURVE(radius, 0.0f, 0.5f)                    \
    CURVE(cohesion, 0.0f, 1.0f)                  \
    SCALAR(delay, 0.0f, 0.5f)                    \
    SCALAR(drag, 0.0f, 10.0f)                    \
    SCALAR(angular, 0.0f, 10.0f)                 \
    SCALAR(max_slope, 0.01f, 4.0f)               \
    SCALAR(lift, -4.0f, 4.0f)                    \
    VEC3(axis_response, 0.0f, 32.0f)

struct Curve {
    float root = 0.0f;
    float middle = 0.0f;
    float tip = 0.0f;
};

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

#define KST_COUNT_CURVE(name, lo, hi) +3u
#define KST_COUNT_SCALAR(name, lo, hi) +1u
#define KST_COUNT_VEC3(name, lo, hi) +3u
constexpr uint32_t kSettingsFloats = 0u KST_SETTINGS_FIELDS(KST_COUNT_CURVE, KST_COUNT_SCALAR, KST_COUNT_VEC3);
#undef KST_COUNT_CURVE
#undef KST_COUNT_SCALAR
#undef KST_COUNT_VEC3

struct Settings {
#define KST_FIELD_CURVE(name, lo, hi) Curve name{};
#define KST_FIELD_SCALAR(name, lo, hi) float name = 0.0f;
#define KST_FIELD_VEC3(name, lo, hi) Vec3 name{};
    KST_SETTINGS_FIELDS(KST_FIELD_CURVE, KST_FIELD_SCALAR, KST_FIELD_VEC3)
#undef KST_FIELD_CURVE
#undef KST_FIELD_SCALAR
#undef KST_FIELD_VEC3
};

struct Strand {
    uint16_t root_joint = 0;
    uint16_t tip_joint = 0;
    uint32_t collider_mask = 0;
    uint16_t body_shapes = 0;
    uint16_t settings_count = static_cast<uint16_t>(kSettingsFloats);
    uint8_t support_kind = kSupportNone;
    uint8_t support_index = 0;
    Vec3 outward{};
    Settings settings{};

    bool uses_body() const noexcept { return body_shapes != 0; }
    bool uses_body_shape(uint8_t index) const noexcept {
        return index < kBodyColliderSlots && (body_shapes & static_cast<uint16_t>(1u << index)) != 0;
    }
};

struct Collider {
    uint16_t joint_a = 0;
    uint16_t joint_b = 0;
    Vec3 a{};
    Vec3 b{};
    float radius = 0.0f;

    bool is_sphere() const noexcept {
        return joint_a == joint_b && a.x == b.x && a.y == b.y && a.z == b.z;
    }
};

struct Route {
    kop::Uuid source{};
    kop::Uuid companion{};
};

struct Body {
    std::vector<kop::Joint> rest;  // own bones, relative to parent, game space
    std::vector<Strand> strands;
    std::vector<Collider> colliders;
};

struct File {
    kop::Set set{};
    std::vector<std::string> names;
    bool has_strands = false;
    uint16_t ext_version = 0;
    uint16_t solver_version = 0;
    std::vector<kop::Joint> bind;  // own bones, relative to parent, game space (empty when !has_strands)
    std::vector<Body> bodies;      // 1 or 2 entries when has_strands: [0] default/male, [1] optional female
    std::vector<Route> routes;

    uint32_t own() const noexcept { return set.own(); }

    const Body& body(bool female) const noexcept {
        static const Body empty{};
        if (bodies.empty()) return empty;
        return (female && bodies.size() > 1) ? bodies[1] : bodies[0];
    }

    const Route* find_route(const kop::Uuid& source) const noexcept {
        for (const Route& r : routes)
            if (r.source == source) return &r;
        return nullptr;
    }

    // Joint indices [root, ..., tip] in root-to-tip order for strand `index` of body `b`.
    std::vector<uint16_t> strand_bones(const Body& b, size_t index) const {
        if (index >= b.strands.size()) return {};
        const Strand& s = b.strands[index];
        std::vector<uint16_t> chain;
        uint16_t cur = s.tip_joint;
        while (true) {
            chain.push_back(cur);
            if (cur == s.root_joint) break;
            if (cur < kGameJoints || cur - kGameJoints >= set.parents.size()) return {};
            cur = set.parents[cur - kGameJoints];
        }
        std::reverse(chain.begin(), chain.end());
        return chain;
    }

    std::vector<uint16_t> strand_bones(size_t index, bool female = false) const {
        if (bodies.empty()) return {};
        return strand_bones(body(female), index);
    }
};

namespace detail {

class Cursor {
public:
    Cursor(const uint8_t* data, size_t size, size_t pos = 0) noexcept : data_(data), size_(size), pos_(pos) {}

    size_t pos() const noexcept { return pos_; }
    size_t remaining() const noexcept { return size_ - pos_; }
    bool has(size_t n) const noexcept { return n <= size_ - pos_; }

    bool take_bytes(void* dst, size_t n) noexcept {
        if (!has(n)) return false;
        std::memcpy(dst, data_ + pos_, n);
        pos_ += n;
        return true;
    }

    bool take_u8(uint8_t& out) noexcept { return take_bytes(&out, 1); }

    bool take_u16(uint16_t& out) noexcept {
        uint8_t b[2];
        if (!take_bytes(b, sizeof b)) return false;
        out = static_cast<uint16_t>(static_cast<uint16_t>(b[0]) | (static_cast<uint16_t>(b[1]) << 8));
        return true;
    }

    bool take_u32(uint32_t& out) noexcept {
        uint8_t b[4];
        if (!take_bytes(b, sizeof b)) return false;
        out = static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) | (static_cast<uint32_t>(b[2]) << 16) |
              (static_cast<uint32_t>(b[3]) << 24);
        return true;
    }

    bool take_f32(float& out) noexcept {
        uint32_t bits = 0;
        if (!take_u32(bits)) return false;
        std::memcpy(&out, &bits, sizeof out);
        return true;
    }

    bool skip(size_t n) noexcept {
        if (!has(n)) return false;
        pos_ += n;
        return true;
    }

private:
    const uint8_t* data_;
    size_t size_;
    size_t pos_;
};

inline bool in_range(float v, float lo, float hi) noexcept { return std::isfinite(v) && v >= lo && v <= hi; }

inline double local_length(const kop::Joint& joint) noexcept {
    const double x = joint.place[0], y = joint.place[1], z = joint.place[2];
    return std::sqrt(x * x + y * y + z * z);
}

inline bool read_pose_joints(Cursor& cur, uint32_t own, std::vector<kop::Joint>& out, const char* what,
                             const char** why) {
    auto refuse = [&](const char* reason) {
        if (why) *why = reason;
        return false;
    };
    const size_t bytes = static_cast<size_t>(own) * kPoseJointBytes;
    if (!cur.has(bytes)) return refuse(what);
    out.clear();
    out.reserve(own);
    for (uint32_t i = 0; i < own; ++i) {
        float v[7];
        for (float& f : v) {
            cur.take_f32(f);
            if (!(std::fabs(f) <= kMaxPoseCoord)) return refuse("KST1 pose joint value is not a usable number");
        }
        if (v[0] * v[0] + v[1] * v[1] + v[2] * v[2] + v[3] * v[3] < 0.25f)
            return refuse("KST1 pose joint turn has no direction");
        const kbc::Quat q = kbc::normalized({v[0], v[1], v[2], v[3]});
        out.push_back({{q.x, q.y, q.z, q.w}, {v[4], v[5], v[6], 0.0f}, {1.0f, 1.0f, 1.0f, 0.0f}});
    }
    return true;
}

inline bool decode_settings(const float* src, Settings& out, const char** why) noexcept {
    size_t idx = 0;
    auto check_val = [&](float v, float lo, float hi, const char* msg) -> bool {
        if (in_range(v, lo, hi)) return true;
        if (why) *why = msg;
        return false;
    };
#define KST_DECODE_CURVE(name, lo, hi)                                                          \
    do {                                                                                        \
        const float r = src[idx++], m = src[idx++], t = src[idx++];                             \
        if (!check_val(r, lo, hi, "KST1 strand setting " #name " is out of range") ||           \
            !check_val(m, lo, hi, "KST1 strand setting " #name " is out of range") ||           \
            !check_val(t, lo, hi, "KST1 strand setting " #name " is out of range"))             \
            return false;                                                                       \
        out.name = {r, m, t};                                                                   \
    } while (0);
#define KST_DECODE_SCALAR(name, lo, hi)                                                         \
    do {                                                                                        \
        const float v = src[idx++];                                                             \
        if (!check_val(v, lo, hi, "KST1 strand setting " #name " is out of range")) return false; \
        out.name = v;                                                                           \
    } while (0);
#define KST_DECODE_VEC3(name, lo, hi)                                                           \
    do {                                                                                        \
        const float x = src[idx++], y = src[idx++], z = src[idx++];                             \
        if (!check_val(x, lo, hi, "KST1 strand setting " #name " is out of range") ||           \
            !check_val(y, lo, hi, "KST1 strand setting " #name " is out of range") ||           \
            !check_val(z, lo, hi, "KST1 strand setting " #name " is out of range"))             \
            return false;                                                                       \
        out.name = {x, y, z};                                                                   \
    } while (0);
    KST_SETTINGS_FIELDS(KST_DECODE_CURVE, KST_DECODE_SCALAR, KST_DECODE_VEC3)
#undef KST_DECODE_CURVE
#undef KST_DECODE_SCALAR
#undef KST_DECODE_VEC3
    return idx == kSettingsFloats;
}

}  // namespace detail

inline void pack_settings(const Settings& in, std::array<float, kSettingsFloats>& out) noexcept {
    size_t idx = 0;
#define KST_PACK_CURVE(name, lo, hi) \
    out[idx++] = in.name.root;       \
    out[idx++] = in.name.middle;     \
    out[idx++] = in.name.tip;
#define KST_PACK_SCALAR(name, lo, hi) out[idx++] = in.name;
#define KST_PACK_VEC3(name, lo, hi) \
    out[idx++] = in.name.x;         \
    out[idx++] = in.name.y;         \
    out[idx++] = in.name.z;
    KST_SETTINGS_FIELDS(KST_PACK_CURVE, KST_PACK_SCALAR, KST_PACK_VEC3)
#undef KST_PACK_CURVE
#undef KST_PACK_SCALAR
#undef KST_PACK_VEC3
}

// Parse a .kbones file (KBN1 plus optional KST1 strand extension).
// On failure returns false, sets *why to a human-readable reason, and leaves `out` untouched.
inline bool parse(const uint8_t* data, size_t size, File& out, const char** why) {
    auto refuse = [&](const char* reason) {
        if (why) *why = reason;
        return false;
    };

    if (size > kbc::kMaxBytes) return refuse("the bone set is larger than 32 MiB");
    File parsed;
    if (!kop::Set::parse(data, size, parsed.set, why)) return false;

    const uint32_t own = parsed.set.own();
    const uint32_t total_joints = kGameJoints + own;
    const size_t table_end = kop::kSetHeaderBytes + static_cast<size_t>(own) * kop::kSetBoneBytes;

    // Validate bone names blob and locate `names_end` (the exact start of any optional KST1 block).
    size_t names_end = table_end;
    parsed.names.reserve(own);
    std::set<std::string_view> seen_names;
    // kiln-game-value: not a game value: KBN1 bone record layout (name_offset is the final 4 bytes of each 48-byte row)
    constexpr size_t kNameOffsetLead = kop::kSetBoneBytes - 4;
    for (uint32_t i = 0; i < own; ++i) {
        detail::Cursor row(data, size, kop::kSetHeaderBytes + static_cast<size_t>(i) * kop::kSetBoneBytes);
        uint32_t name_off = 0;
        if (!row.skip(kNameOffsetLead) || !row.take_u32(name_off)) return refuse("a bone's name offset is truncated");
        if (name_off < table_end || name_off >= size) return refuse("a bone's name offset lies outside the names blob");
        if (name_off != names_end) return refuse("bone names are not packed in joint order");
        size_t nul = name_off;
        while (nul < size && data[nul] != 0) ++nul;
        if (nul >= size) return refuse("a bone's name is not NUL-terminated");
        if (nul == name_off) return refuse("a bone's name is empty");
        const std::string_view name(reinterpret_cast<const char*>(data + name_off), nul - name_off);
        for (char c : name)
            if (!(('A' <= c && c <= 'Z') || ('a' <= c && c <= 'z') || ('0' <= c && c <= '9') || c == '_'))
                return refuse("a bone name contains an invalid character");
        if (name.size() > 1 && name[0] == 'j' && name[1] >= '0' && name[1] <= '9')
            return refuse("an own bone uses a player joint name");
        if (!seen_names.insert(name).second) return refuse("two bones have the same name");
        parsed.names.emplace_back(name);
        names_end = nul + 1;
    }

    // Plain KBN1 without KST1 extension.
    if (names_end == size) {
        parsed.has_strands = false;
        out = std::move(parsed);
        return true;
    }

    // Any bytes past `names_end` must be a valid KST1 block, and swing must not be active.
    if (parsed.set.swings_only) return refuse("a bone set cannot use both swing and strands");
    for (uint8_t sw : parsed.set.swings)
        if (sw != 0) return refuse("a bone set with strands cannot also mark bones as swinging");
    for (const auto& joint : parsed.set.rest)
        for (int axis = 0; axis < 3; ++axis)
            if (joint.size[axis] != 1.f) return refuse("KST1 requires unit bone rest scale");

    detail::Cursor cur(data, size, names_end);
    if (!cur.has(kExtHeaderBytes)) return refuse("the KST1 strand block header is truncated");

    char tag[4];
    uint16_t ext_ver = 0, solver_ver = 0;
    uint32_t payload_len = 0;
    cur.take_bytes(tag, sizeof tag);
    cur.take_u16(ext_ver);
    cur.take_u16(solver_ver);
    cur.take_u32(payload_len);

    if (std::memcmp(tag, "KST1", 4) != 0) return refuse("unknown trailing data after bone names (expected KST1)");
    if (ext_ver != kExtVersion) return refuse("KST1 strand block version is not 1");
    if (solver_ver != kSolverVersion) return refuse("KST1 solver motion version is not 1");
    if (static_cast<uint64_t>(payload_len) != cur.remaining())
        return refuse("KST1 payload length does not match the end of the file");

    // Set header (12 bytes): u16 body_count (1 or 2), u16 route_count, u32 flags (0), u32 reserved (0).
    if (!cur.has(kSetBodyHeaderBytes)) return refuse("KST1 set header is truncated");
    uint16_t body_count = 0, route_count = 0;
    uint32_t set_flags = 0, set_reserved = 0;
    cur.take_u16(body_count);
    cur.take_u16(route_count);
    cur.take_u32(set_flags);
    cur.take_u32(set_reserved);

    if (body_count < kMinBodies || body_count > kMaxBodies) return refuse("KST1 body count must be 1 or 2");
    if (route_count > kMaxRoutes) return refuse("KST1 route count exceeds 4096");
    if (set_flags != 0) return refuse("KST1 set has flags this Kiln doesn't know");
    if (set_reserved != 0) return refuse("KST1 reserved field must be 0");

    // Own bones' bind pose (always present in KST1): own x { f32 turn[4], f32 place[3] }.
    if (!detail::read_pose_joints(cur, own, parsed.bind, "KST1 bind pose is truncated", why)) return false;

    parsed.has_strands = true;
    parsed.ext_version = ext_ver;
    parsed.solver_version = solver_ver;
    parsed.bodies.reserve(body_count);

    std::vector<float> raw_settings;
    for (uint16_t bi = 0; bi < body_count; ++bi) {
        if (!cur.has(kBodyHeaderBytes)) return refuse("KST1 body header is truncated");
        uint16_t strand_count = 0, collider_count = 0;
        uint32_t body_reserved = 0;
        cur.take_u16(strand_count);
        cur.take_u16(collider_count);
        cur.take_u32(body_reserved);

        if (strand_count < 1 || strand_count > kMaxStrands) return refuse("KST1 strand count must be between 1 and 76");
        if (collider_count > kMaxColliders) return refuse("KST1 collider count exceeds 32");
        if (body_reserved != 0) return refuse("KST1 body reserved field must be 0");

        Body body{};
        if (bi == 0) {
            body.rest = parsed.set.rest;
        } else {
            if (!detail::read_pose_joints(cur, own, body.rest, "KST1 female rest pose is truncated", why)) return false;
        }
        for (uint32_t i = 0; i < own; ++i) {
            for (int axis = 0; axis < 3; ++axis)
                if (std::fabs(parsed.bind[i].place[axis]) > 100.f || std::fabs(body.rest[i].place[axis]) > 100.f)
                    return refuse("KST1 local joint position exceeds 100 m");
            const double bind = detail::local_length(parsed.bind[i]), rest = detail::local_length(body.rest[i]);
            // The cook checks 1 mm before rounding both positions to float32.
            if (std::fabs(rest - bind) > 0.001 + std::max(bind, rest) * 0x1p-23)
                return refuse("KST1 rest link differs from bind by more than 1 mm");
        }

        const uint32_t valid_mask =
            collider_count == 32 ? 0xffffffffu : (collider_count == 0 ? 0u : ((1u << collider_count) - 1u));

        body.strands.reserve(strand_count);
        std::vector<int> bone_owner(own, -1);
        bool any_body = false;

        for (uint16_t si = 0; si < strand_count; ++si) {
            if (!cur.has(kStrandHeaderBytes)) return refuse("KST1 strand record header is truncated");
            Strand st{};
            uint16_t strand_reserved = 0;
            cur.take_u16(st.root_joint);
            cur.take_u16(st.tip_joint);
            cur.take_u32(st.collider_mask);
            cur.take_u16(st.body_shapes);
            cur.take_u16(st.settings_count);
            cur.take_u8(st.support_kind);
            cur.take_u8(st.support_index);
            cur.take_u16(strand_reserved);
            cur.take_f32(st.outward.x);
            cur.take_f32(st.outward.y);
            cur.take_f32(st.outward.z);

            if (st.root_joint < kGameJoints || st.root_joint >= total_joints)
                return refuse("KST1 strand root joint is not an own bone of this set");
            if (st.tip_joint < kGameJoints || st.tip_joint >= total_joints)
                return refuse("KST1 strand tip joint is not an own bone of this set");
            if (st.root_joint == st.tip_joint) return refuse("KST1 strand root and tip joint cannot be the same bone");
            if (st.collider_mask & ~valid_mask)
                return refuse("KST1 strand collider mask references a collider past collider_count");
            if (st.uses_body()) any_body = true;
            if (st.settings_count < kSettingsFloats || st.settings_count > kMaxSettingsFloats)
                return refuse("KST1 strand settings count is out of range");
            if (strand_reserved != 0) return refuse("KST1 strand reserved field must be 0");
            if (st.support_kind > kSupportBodyShape) return refuse("KST1 strand support kind must be 0, 1 or 2");
            if (st.support_kind == kSupportNone && st.support_index != 0)
                return refuse("KST1 strand support index must be 0 when support kind is none");
            if (st.support_kind == kSupportOwnCollider && st.support_index >= collider_count)
                return refuse("KST1 strand support index references a collider past collider_count");
            if (st.support_kind == kSupportBodyShape) {
                if (!st.uses_body()) return refuse("KST1 strand body support requires body_shapes != 0");
                if (st.support_index >= kBodyColliderSlots)
                    return refuse("KST1 strand body support index must be below 16");
                if (st.support_index < kKnownBodyShapes && !st.uses_body_shape(st.support_index))
                    return refuse("KST1 strand support is excluded by body_shapes");
            }
            for (float v : {st.outward.x, st.outward.y, st.outward.z})
                if (!detail::in_range(v, -kMaxOutwardCoord, kMaxOutwardCoord))
                    return refuse("KST1 strand outward vector is out of range");

            // Walk from tip back to root along parent links (parents are strictly decreasing, so this always terminates).
            std::vector<uint16_t> chain;
            uint16_t j = st.tip_joint;
            bool reached_root = false;
            while (j >= kGameJoints) {
                chain.push_back(j);
                if (j == st.root_joint) {
                    reached_root = true;
                    break;
                }
                j = parsed.set.parents[j - kGameJoints];
            }
            if (!reached_root) return refuse("KST1 strand tip is not a descendant of its root along one branch");
            if (chain.size() < kMinStrandBones || chain.size() > kMaxStrandBones)
                return refuse("KST1 strand length must be between 2 and 153 bones");
            for (uint16_t b : chain) {
                if (b == st.root_joint) continue;
                const auto i = b - kGameJoints;
                for (double length : {detail::local_length(parsed.bind[i]), detail::local_length(body.rest[i])})
                    if (static_cast<float>(length) < 1.e-6f || static_cast<float>(length) > 10.f)
                        return refuse("KST1 strand link must measure between 0.000001 and 10 m");
            }

            for (uint16_t b : chain) {
                const uint32_t own_idx = b - kGameJoints;
                if (bone_owner[own_idx] != -1) return refuse("KST1 two strands share a bone");
                bone_owner[own_idx] = static_cast<int>(si);
            }

            const size_t settings_bytes = static_cast<size_t>(st.settings_count) * sizeof(float);
            if (!cur.has(settings_bytes)) return refuse("KST1 strand settings are truncated");
            raw_settings.resize(st.settings_count);
            for (uint16_t fi = 0; fi < st.settings_count; ++fi) cur.take_f32(raw_settings[fi]);
            if (!detail::decode_settings(raw_settings.data(), st.settings, why)) return false;
            for (uint16_t fi = static_cast<uint16_t>(kSettingsFloats); fi < st.settings_count; ++fi)
                if (!std::isfinite(raw_settings[fi])) return refuse("KST1 extra strand setting is not a finite number");

            body.strands.push_back(st);
        }

        if (any_body && collider_count > kMaxOwnCollidersWithBody)
            return refuse("KST1 set uses body shapes and has more than 16 own colliders (the solver's 32 slots leave 16 for body shapes)");

        // Carrying strands must precede any strand that hangs (directly or via own bones) on one of their bones.
        for (size_t si = 0; si < body.strands.size(); ++si) {
            uint16_t anc = parsed.set.parents[body.strands[si].root_joint - kGameJoints];
            while (anc >= kGameJoints) {
                const int carrier = bone_owner[anc - kGameJoints];
                if (carrier >= static_cast<int>(si))
                    return refuse("KST1 strand hangs on a bone of a carrying strand that comes later in the file");
                anc = parsed.set.parents[anc - kGameJoints];
            }
        }

        // Colliders for this body.
        if (!cur.has(static_cast<size_t>(collider_count) * kColliderBytes)) return refuse("KST1 colliders are truncated");
        body.colliders.reserve(collider_count);
        for (uint16_t ci = 0; ci < collider_count; ++ci) {
            Collider col{};
            cur.take_u16(col.joint_a);
            cur.take_u16(col.joint_b);
            cur.take_f32(col.a.x);
            cur.take_f32(col.a.y);
            cur.take_f32(col.a.z);
            cur.take_f32(col.b.x);
            cur.take_f32(col.b.y);
            cur.take_f32(col.b.z);
            cur.take_f32(col.radius);

            if (col.joint_a >= total_joints || col.joint_b >= total_joints)
                return refuse("KST1 collider joint is out of range");
            for (float v : {col.a.x, col.a.y, col.a.z, col.b.x, col.b.y, col.b.z})
                if (!detail::in_range(v, -kMaxColliderCoord, kMaxColliderCoord))
                    return refuse("KST1 collider endpoint is out of range");
            if (!detail::in_range(col.radius, kMinColliderRadius, kMaxColliderRadius))
                return refuse("KST1 collider radius is out of range");
            body.colliders.push_back(col);
        }

        // Active custom colliders used by strand `si` must not attach to a bone owned by (or below) strand `si` or any later strand.
        for (size_t si = 0; si < body.strands.size(); ++si) {
            const auto& strand = body.strands[si];
            uint32_t mask = strand.collider_mask;
            if (strand.support_kind == kSupportOwnCollider) mask |= 1u << strand.support_index;
            for (size_t ci = 0; ci < body.colliders.size(); ++ci) {
                if ((mask & (1u << ci)) == 0) continue;
                for (uint16_t j : {body.colliders[ci].joint_a, body.colliders[ci].joint_b}) {
                    uint16_t anc = j;
                    while (anc >= kGameJoints) {
                        const int carrier = bone_owner[anc - kGameJoints];
                        if (carrier >= static_cast<int>(si))
                            return refuse("KST1 strand collider attaches to a bone of the same or a later strand");
                        anc = parsed.set.parents[anc - kGameJoints];
                    }
                }
            }
        }

        parsed.bodies.push_back(std::move(body));
    }

    // Routes.
    if (!cur.has(static_cast<size_t>(route_count) * kRouteBytes)) return refuse("KST1 routes are truncated");
    parsed.routes.reserve(route_count);
    std::set<kop::Uuid> seen_sources;
    const kop::Uuid zero_uuid{};
    for (uint16_t ri = 0; ri < route_count; ++ri) {
        Route r{};
        cur.take_bytes(r.source.data(), r.source.size());
        cur.take_bytes(r.companion.data(), r.companion.size());
        if (r.source == zero_uuid) return refuse("KST1 route source GUID is zero");
        if (r.companion == zero_uuid) return refuse("KST1 route companion GUID is zero");
        if (r.source == r.companion) return refuse("KST1 route source and companion GUIDs are equal");
        if (!seen_sources.insert(r.source).second) return refuse("KST1 route source GUID is duplicated");
        parsed.routes.push_back(r);
    }

    if (cur.remaining() != 0) return refuse("KST1 payload has unread trailing bytes");

    out = std::move(parsed);
    return true;
}

}  // namespace kst
