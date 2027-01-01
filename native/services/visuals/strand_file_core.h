// SPDX-License-Identifier: MIT
// gate: binder visuals (game-free reader for .kbones KBN1 files with an optional KST1 strand block and an optional KRG1 rig
// block; docs/re/bone-layer.md, tests/strand_file_test.cpp)
//
// Plain KBN1 bone sets end right after their NUL-terminated bone names (`has_strands` and `has_rig` false). Tagged blocks may
// follow the last bone name's NUL byte, each at most once and in this order: `KST1` for sets with `strands`, and since
// 0.2.0-dev.33.46 (mod API 0.2.86) `KRG1` for sets with `followProportions`, `adjustable` or `springs`. Existing
// `kop::Set::parse` stops after the bone table and ignores both; `kst::parse` validates the full KBN1 file, the names blob, and
// the blocks. Whichever block holds the bind pose, the female rest and the routes, `File` gives them in the same members.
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
// kiln-game-value: not a game value: KST1 binary format versions, limits and record sizes
constexpr uint32_t kMaxOwnCollidersWithBody = kMaxColliders - kBodyColliderSlots;
// kiln-game-value: not a game value: KST1 binary format versions, limits and record sizes
constexpr uint32_t kMaxRoutes = 4096;
// kiln-game-value: not a game value: KST1 binary format versions, limits and record sizes
constexpr uint32_t kMaxSettingsFloats = 256;
// kiln-game-value: not a game value: KRG1 binary format versions, limits and record sizes
constexpr uint16_t kRigVersion = 1, kSpringSolverVersion = 1;
// kiln-game-value: not a game value: KRG1 binary format versions, limits and record sizes
constexpr uint32_t kMaxRigRoutes = 16384, kMaxSpringFloats = 64;
// kiln-game-value: not a game value: KRG1 binary format versions, limits and record sizes
constexpr size_t kRigHeaderBytes = 16, kSpringHeaderBytes = 8;
// kiln-game-value: not a game value: KRG1 flag bits (the block's, a spring's)
constexpr uint32_t kRigHasRests = 1u, kRigFollowsSprings = 2u, kSpringScalesWithBone = 1u;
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

// The same for a spring's settings in KRG1 (docs/re/bone-layer.md has them with their units); the quaternion that follows them
// turns the anchor's axes at the bind pose into the character's upright ones.
#define KST_SPRING_FIELDS(SCALAR, VEC3)  \
    SCALAR(omega, 0.5f, 200.0f)          \
    SCALAR(damping, 0.05f, 4.0f)         \
    VEC3(inertia, 0.0f, 10.0f)           \
    SCALAR(gravity, -10.0f, 10.0f)       \
    SCALAR(wind, 0.0f, 10.0f)            \
    SCALAR(drag, 0.0f, 50.0f)            \
    SCALAR(tilt, 0.0f, 90.0f)            \
    SCALAR(max_tilt, 0.0f, 90.0f)        \
    SCALAR(squash, 0.0f, 1.0f)           \
    SCALAR(max_squash, 0.0f, 0.5f)       \
    VEC3(min_offset, -1.0f, 0.0f)        \
    VEC3(max_offset, 0.0f, 1.0f)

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
// kiln-game-value: not a game value: the frame quaternion's four floats end a spring's settings
constexpr uint32_t kSpringFloats = 0u KST_SPRING_FIELDS(KST_COUNT_SCALAR, KST_COUNT_VEC3) + 4u;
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

struct SpringSettings {
#define KST_FIELD_SCALAR(name, lo, hi) float name = 0.0f;
#define KST_FIELD_VEC3(name, lo, hi) Vec3 name{};  // inertia: linear (level), vertical, angular
    KST_SPRING_FIELDS(KST_FIELD_SCALAR, KST_FIELD_VEC3)
#undef KST_FIELD_SCALAR
#undef KST_FIELD_VEC3
    kbc::Quat frame{};  // of length 1
};

// One own bone that a spring moves. Its anchor is the bone's parent.
struct Spring {
    uint16_t joint = 0;
    bool scale_with_bone_size = false;
    SpringSettings settings{};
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
    std::vector<Spring> springs;  // ascending by joint, so a parent comes first; none of them is a strand's bone
    // One per own bone, 1: a strand's bone after its first, whose link keeps its length on a body of other proportions. Empty: no
    // strands, or no KRG1 (then nothing follows the body).
    std::vector<uint8_t> inner;
};

struct File {
    kop::Set set{};
    std::vector<std::string> names;
    bool has_strands = false;
    uint16_t ext_version = 0;
    uint16_t solver_version = 0;
    bool has_rig = false;  // a KRG1: set.bone_flags is filled, and a body may have springs
    uint16_t rig_version = 0;
    uint16_t spring_solver_version = 0;
    std::string follow_springs;  // "<mod id>:<set>", whose tuning the springs take over (the managed side does it), or empty
    std::vector<kop::Joint> bind;  // own bones, relative to parent, game space (empty when !is_ours())
    std::vector<Body> bodies;      // 1 or 2 entries when is_ours(): [0] default/male, [1] optional female
    std::vector<Route> routes;

    uint32_t own() const noexcept { return set.own(); }

    // Kiln makes the pose of such a set and swaps its companion in: it has strands or a rig block.
    bool is_ours() const noexcept { return has_strands || has_rig; }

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
                             const char** why, bool rig = false) {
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
            if (!(std::fabs(f) <= kMaxPoseCoord))
                return refuse(rig ? "KRG1 pose joint value is not a usable number" : "KST1 pose joint value is not a usable number");
        }
        if (v[0] * v[0] + v[1] * v[1] + v[2] * v[2] + v[3] * v[3] < 0.25f)
            return refuse(rig ? "KRG1 pose joint turn has no direction" : "KST1 pose joint turn has no direction");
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

// Why a spring is refused, by the names a mod's file has for two of its settings.
constexpr const char* spring_refusal(std::string_view field, const char* otherwise) noexcept {
    if (field == "omega") return "KRG1 spring setting stiffness is out of range";
    if (field == "gravity") return "KRG1 spring setting gravityScale is out of range";
    return otherwise;
}

inline bool decode_spring(const float* src, SpringSettings& out, const char** why) noexcept {
    size_t idx = 0;
    auto refuse = [&](const char* reason) {
        if (why) *why = reason;
        return false;
    };
#define KST_DECODE_SCALAR(name, lo, hi)                                                                  \
    out.name = src[idx++];                                                                               \
    if (!in_range(out.name, lo, hi)) return refuse(spring_refusal(#name, "KRG1 spring setting " #name " is out of range"));
#define KST_DECODE_VEC3(name, lo, hi)                                                                    \
    out.name = {src[idx], src[idx + 1], src[idx + 2]};                                                   \
    idx += 3;                                                                                            \
    if (!in_range(out.name.x, lo, hi) || !in_range(out.name.y, lo, hi) || !in_range(out.name.z, lo, hi)) \
        return refuse("KRG1 spring setting " #name " is out of range");
    KST_SPRING_FIELDS(KST_DECODE_SCALAR, KST_DECODE_VEC3)
#undef KST_DECODE_SCALAR
#undef KST_DECODE_VEC3
    const kbc::Quat q{src[idx], src[idx + 1], src[idx + 2], src[idx + 3]};
    // Of length 1, but for the rounding of four floats.
    if (!in_range(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w, 0.999f, 1.001f))
        return refuse("KRG1 spring frame is not a turn of length 1");
    out.frame = kbc::normalized(q);
    return true;
}

// Every setting back within the range decode_spring takes. The offsets and the frame are not touched by what changes the others.
inline void clamp_spring(SpringSettings& s) noexcept {
#define KST_CLAMP_SCALAR(name, lo, hi) s.name = std::clamp(s.name, lo, hi);
#define KST_CLAMP_VEC3(name, lo, hi) \
    for (float* v : {&s.name.x, &s.name.y, &s.name.z}) *v = std::clamp(*v, lo, hi);
    KST_SPRING_FIELDS(KST_CLAMP_SCALAR, KST_CLAMP_VEC3)
#undef KST_CLAMP_SCALAR
#undef KST_CLAMP_VEC3
}

inline bool is_rig_tag(const uint8_t* data, size_t size, size_t at) noexcept {
    return size >= at && size - at >= 4 && std::memcmp(data + at, "KRG1", 4) == 0;
}

// Routes of either block. A KRG1's come in order, so a source twice is seen by its neighbour.
inline bool read_routes(Cursor& cur, uint32_t count, std::vector<Route>& out, bool rig, const char** why) {
    auto refuse = [&](const char* kst1, const char* krg1) {
        if (why) *why = rig ? krg1 : kst1;
        return false;
    };
    if (!cur.has(static_cast<size_t>(count) * kRouteBytes)) return refuse("KST1 routes are truncated", "KRG1 routes are truncated");
    out.reserve(count);
    std::set<kop::Uuid> seen_sources;
    const kop::Uuid zero_uuid{};
    for (uint32_t ri = 0; ri < count; ++ri) {
        Route r{};
        cur.take_bytes(r.source.data(), r.source.size());
        cur.take_bytes(r.companion.data(), r.companion.size());
        if (r.source == zero_uuid) return refuse("KST1 route source GUID is zero", "KRG1 route source GUID is zero");
        if (r.companion == zero_uuid) return refuse("KST1 route companion GUID is zero", "KRG1 route companion GUID is zero");
        if (r.source == r.companion)
            return refuse("KST1 route source and companion GUIDs are equal", "KRG1 route source and companion GUIDs are equal");
        if (rig) {
            if (!out.empty() && r.source == out.back().source) return refuse("", "KRG1 route source GUID is duplicated");
            if (!out.empty() && r.source < out.back().source) return refuse("", "KRG1 routes are not in the order of their source GUIDs");
        } else if (!seen_sources.insert(r.source).second) {
            return refuse("KST1 route source GUID is duplicated", "");
        }
        out.push_back(r);
    }
    return true;
}

// The KRG1 block, from its tag to the end of the file, into `parsed`, which has the KBN1 and, when there was one, the KST1.
inline bool read_rig(Cursor& cur, File& parsed, const char** why) {
    auto refuse = [&](const char* reason) {
        if (why) *why = reason;
        return false;
    };
    const uint32_t own = parsed.set.own();
    char tag[4];
    uint32_t payload_len = 0;
    if (!cur.has(kExtHeaderBytes)) return refuse("the KRG1 rig block header is truncated");
    cur.take_bytes(tag, sizeof tag);
    cur.take_u16(parsed.rig_version);
    cur.take_u16(parsed.spring_solver_version);
    cur.take_u32(payload_len);
    if (parsed.rig_version != kRigVersion) return refuse("KRG1 rig block version is not 1");
    if (parsed.spring_solver_version != kSpringSolverVersion) return refuse("KRG1 spring motion version is not 1");
    if (static_cast<uint64_t>(payload_len) != cur.remaining())
        return refuse("KRG1 payload length does not match the end of the file");

    if (!cur.has(kRigHeaderBytes)) return refuse("KRG1 set header is truncated");
    uint16_t body_count = 0, reserved16 = 0;
    uint32_t flags = 0, route_count = 0, reserved32 = 0;
    cur.take_u16(body_count);
    cur.take_u16(reserved16);
    cur.take_u32(flags);
    cur.take_u32(route_count);
    cur.take_u32(reserved32);
    if (body_count < kMinBodies || body_count > kMaxBodies) return refuse("KRG1 body count must be 1 or 2");
    if (reserved16 != 0 || reserved32 != 0) return refuse("KRG1 reserved field must be 0");
    if (flags & ~(kRigHasRests | kRigFollowsSprings)) return refuse("KRG1 set has flags this Kiln doesn't know");
    if (route_count > kMaxRigRoutes) return refuse("KRG1 route count exceeds 16384");
    if (parsed.has_strands) {
        if (flags & kRigHasRests) return refuse("KRG1 has rests of its own beside KST1's");
        if (route_count != 0) return refuse("KRG1 has routes of its own beside KST1's");
        if (body_count != parsed.bodies.size()) return refuse("KRG1 and KST1 have different body counts");
    } else if (!(flags & kRigHasRests)) {
        return refuse("KRG1 without KST1 must have the bind pose and the rests");
    }

    const size_t flag_bytes = (static_cast<size_t>(own) + 3u) & ~size_t{3};
    if (!cur.has(flag_bytes)) return refuse("KRG1 bone flags are truncated");
    parsed.set.bone_flags.resize(own);
    for (size_t i = 0; i < flag_bytes; ++i) {
        uint8_t f = 0;
        cur.take_u8(f);
        if (i >= own) {
            if (f != 0) return refuse("KRG1 padding after the bone flags must be 0");
            continue;
        }
        if (f & ~(kop::kFollows | kop::kAdjustable)) return refuse("KRG1 bone has flags this Kiln doesn't know");
        parsed.set.bone_flags[i] = f;
    }

    if (flags & kRigHasRests) {
        if (!read_pose_joints(cur, own, parsed.bind, "KRG1 bind pose is truncated", why, true)) return false;
        parsed.bodies.resize(body_count);
        parsed.bodies[0].rest = parsed.set.rest;
        if (body_count == 2 &&
            !read_pose_joints(cur, own, parsed.bodies[1].rest, "KRG1 female rest pose is truncated", why, true))
            return false;
        auto too_far = [](const std::vector<kop::Joint>& joints) {
            return std::any_of(joints.begin(), joints.end(), [](const kop::Joint& j) {
                return std::fabs(j.place[0]) > 100.f || std::fabs(j.place[1]) > 100.f || std::fabs(j.place[2]) > 100.f;
            });
        };
        if (too_far(parsed.bind) || std::any_of(parsed.bodies.begin(), parsed.bodies.end(), [&](const Body& b) { return too_far(b.rest); }))
            return refuse("KRG1 local joint position exceeds 100 m");
    }

    float raw[kMaxSpringFloats];
    for (Body& body : parsed.bodies) {
        uint16_t spring_count = 0, body_reserved = 0;
        if (!cur.take_u16(spring_count) || !cur.take_u16(body_reserved)) return refuse("KRG1 body header is truncated");
        if (spring_count > own) return refuse("KRG1 body has more springs than the set has bones");
        if (body_reserved != 0) return refuse("KRG1 body reserved field must be 0");
        std::vector<uint8_t> in_strand(own, 0);
        if (!body.strands.empty()) body.inner.assign(own, 0);
        for (size_t si = 0; si < body.strands.size(); ++si)
            for (uint16_t j : parsed.strand_bones(body, si)) {
                in_strand[j - kGameJoints] = 1;
                if (j != body.strands[si].root_joint) body.inner[j - kGameJoints] = 1;
            }
        body.springs.reserve(spring_count);
        for (uint16_t i = 0; i < spring_count; ++i) {
            if (!cur.has(kSpringHeaderBytes)) return refuse("KRG1 spring record header is truncated");
            Spring sp{};
            uint16_t count = 0;
            uint32_t spring_flags = 0;
            cur.take_u16(sp.joint);
            cur.take_u16(count);
            cur.take_u32(spring_flags);
            if (sp.joint < kGameJoints || sp.joint >= kGameJoints + own)
                return refuse("KRG1 spring joint is not an own bone of this set");
            if (!body.springs.empty() && sp.joint == body.springs.back().joint) return refuse("KRG1 two springs move the same bone");
            if (!body.springs.empty() && sp.joint < body.springs.back().joint)
                return refuse("KRG1 springs are not in the order of their joints");
            if (in_strand[sp.joint - kGameJoints]) return refuse("KRG1 spring moves a strand's bone");
            if (count < kSpringFloats || count > kMaxSpringFloats) return refuse("KRG1 spring settings count is out of range");
            if (spring_flags & ~kSpringScalesWithBone) return refuse("KRG1 spring has flags this Kiln doesn't know");
            if (!cur.has(static_cast<size_t>(count) * sizeof(float))) return refuse("KRG1 spring settings are truncated");
            for (uint16_t f = 0; f < count; ++f) cur.take_f32(raw[f]);
            if (!decode_spring(raw, sp.settings, why)) return false;
            for (uint16_t f = kSpringFloats; f < count; ++f)
                if (!std::isfinite(raw[f])) return refuse("KRG1 extra spring setting is not a finite number");
            sp.scale_with_bone_size = (spring_flags & kSpringScalesWithBone) != 0;
            body.springs.push_back(sp);
        }
    }

    if (!parsed.has_strands && !read_routes(cur, route_count, parsed.routes, true, why)) return false;
    if (flags & kRigFollowsSprings) {
        uint16_t length = 0;
        if (!cur.take_u16(length)) return refuse("KRG1 name of the set it follows is truncated");
        if (length == 0) return refuse("KRG1 name of the set it follows is empty");
        std::string name(((static_cast<size_t>(length) + 2u + 3u) & ~size_t{3}) - 2u, '\0');  // with its padding
        if (!cur.take_bytes(name.data(), name.size())) return refuse("KRG1 name of the set it follows is truncated");
        if (std::any_of(name.begin() + length, name.end(), [](char c) { return c != 0; }))
            return refuse("KRG1 padding after the name of the set it follows must be 0");
        name.resize(length);
        parsed.follow_springs = std::move(name);
    }
    if (cur.remaining() != 0) return refuse("KRG1 payload has unread trailing bytes");
    parsed.has_rig = true;
    return true;
}

}  // namespace detail

inline void pack_spring(const SpringSettings& in, std::array<float, kSpringFloats>& out) noexcept {
    size_t idx = 0;
#define KST_PACK_SCALAR(name, lo, hi) out[idx++] = in.name;
#define KST_PACK_VEC3(name, lo, hi) \
    out[idx++] = in.name.x;         \
    out[idx++] = in.name.y;         \
    out[idx++] = in.name.z;
    KST_SPRING_FIELDS(KST_PACK_SCALAR, KST_PACK_VEC3)
#undef KST_PACK_SCALAR
#undef KST_PACK_VEC3
    for (float f : {in.frame.x, in.frame.y, in.frame.z, in.frame.w}) out[idx++] = f;
}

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

// Parse a .kbones file (KBN1 plus an optional KST1 strand block and an optional KRG1 rig block).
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

    // Validate bone names blob and locate `names_end` (the exact start of any block).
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

    // Plain KBN1 without a block.
    if (names_end == size) {
        parsed.has_strands = false;
        out = std::move(parsed);
        return true;
    }

    // Any bytes past `names_end` must be a KST1 block, a KRG1 block or both, and swing must not be active.
    const bool rig_alone = detail::is_rig_tag(data, size, names_end);
    if (parsed.set.swings_only)
        return refuse(rig_alone ? "a bone set cannot use swing with followProportions, adjustable or springs"
                                : "a bone set cannot use both swing and strands");
    for (uint8_t sw : parsed.set.swings)
        if (sw != 0)
            return refuse(rig_alone ? "a bone set with followProportions, adjustable or springs cannot also mark bones as swinging"
                                    : "a bone set with strands cannot also mark bones as swinging");
    for (const auto& joint : parsed.set.rest)
        for (int axis = 0; axis < 3; ++axis)
            if (joint.size[axis] != 1.f)
                return refuse(rig_alone ? "KRG1 requires unit bone rest scale" : "KST1 requires unit bone rest scale");

    detail::Cursor whole(data, size, names_end);
    if (rig_alone) {
        if (!detail::read_rig(whole, parsed, why)) return false;
        out = std::move(parsed);
        return true;
    }
    if (!whole.has(kExtHeaderBytes)) return refuse("the KST1 strand block header is truncated");

    char tag[4];
    uint16_t ext_ver = 0, solver_ver = 0;
    uint32_t payload_len = 0;
    whole.take_bytes(tag, sizeof tag);
    whole.take_u16(ext_ver);
    whole.take_u16(solver_ver);
    whole.take_u32(payload_len);

    if (std::memcmp(tag, "KST1", 4) != 0) return refuse("unknown trailing data after bone names (expected KST1 or KRG1)");
    if (ext_ver != kExtVersion) return refuse("KST1 strand block version is not 1");
    if (solver_ver != kSolverVersion) return refuse("KST1 solver motion version is not 1");
    if (!whole.has(payload_len)) return refuse("KST1 payload length does not match the end of the file");
    const size_t kst1_end = whole.pos() + payload_len;
    if (kst1_end != size && !detail::is_rig_tag(data, size, kst1_end))
        return refuse("KST1 payload length does not match the end of the file or the start of a KRG1 block");
    detail::Cursor cur(data, kst1_end, whole.pos());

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

    if (!detail::read_routes(cur, route_count, parsed.routes, false, why)) return false;
    if (cur.remaining() != 0) return refuse("KST1 payload has unread trailing bytes");

    if (kst1_end != size) {
        detail::Cursor rig(data, size, kst1_end);
        if (!detail::read_rig(rig, parsed, why)) return false;
    }

    out = std::move(parsed);
    return true;
}

}  // namespace kst
