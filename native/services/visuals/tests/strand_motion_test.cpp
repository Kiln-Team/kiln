// SPDX-License-Identifier: MIT
// Host unit, TSan, checksum, and benchmark tests for strand_motion_core.h (namespace ksm):
// - Vendored third_party/strands SHA256SUMS verification
// - Cooked .kbones file roundtrip: rest stability (< 0.01 mm), walking/turning tip motion and link lengths
// - Separate File::bind vs File::body(female).rest bent by 44 deg (and distinct male/female bodies)
// - Gaps (0.5 s vs 2.0 s), teleports (jumped flag & distance rule), fast mount (30 m/s), figure open/close
// - 30 / 60 / 144 Hz convergence over the same 1 s motion
// - Body shapes: back collision on male, female, 0.8 and 1.2 scale, thickness, joint scale; front locks ignore arms;
//   unknown body shapes and unknown support
// - Size limits (153 bones in 1 strand, 76 strands of 2) and refused sets with clear reasons
// - Budget scheduler (10 and 60 characters with fake clock, own player priority, distant half-rate, accumulated dt)
// - Wind conversion (ksm::world_wind) and player_rest store
// - Concurrent shared Style + per-thread Scratch + player_rest reads/writes (--threads-only, under TSan)
// - 19 x 8 head step-time benchmark (--bench)
#include "strand_motion_core.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_checks = 0;
int g_fail = 0;

void check_impl(bool cond, const char* expr, int line) {
    ++g_checks;
    if (!cond) {
        ++g_fail;
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}
#define CHECK(x) check_impl(static_cast<bool>(x), #x, __LINE__)

constexpr float kPi = 3.14159265358979323846f;

struct Vec3 {
    float x = 0, y = 0, z = 0;
    Vec3 operator+(Vec3 b) const { return {x + b.x, y + b.y, z + b.z}; }
    Vec3 operator-(Vec3 b) const { return {x - b.x, y - b.y, z - b.z}; }
    Vec3 operator*(float k) const { return {x * k, y * k, z * k}; }
};

float vlen(Vec3 v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

struct Quat {
    float x = 0, y = 0, z = 0, w = 1;
};

Quat qnorm(Quat q) {
    const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return n > 0.0f ? Quat{q.x / n, q.y / n, q.z / n, q.w / n} : Quat{};
}

Quat qmul(Quat a, Quat b) {
    return qnorm({
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    });
}

Vec3 qrot(Quat q, Vec3 v) {
    const float tx = 2.0f * (q.y * v.z - q.z * v.y);
    const float ty = 2.0f * (q.z * v.x - q.x * v.z);
    const float tz = 2.0f * (q.x * v.y - q.y * v.x);
    return {
        v.x + q.w * tx + (q.y * tz - q.z * ty),
        v.y + q.w * ty + (q.z * tx - q.x * tz),
        v.z + q.w * tz + (q.x * ty - q.y * tx),
    };
}

Quat qaxis(float ax, float ay, float az, float deg) {
    const float n = std::sqrt(ax * ax + ay * ay + az * az);
    const float h = deg * kPi / 360.0f;
    const float s = std::sin(h) / n;
    return {ax * s, ay * s, az * s, std::cos(h)};
}

kop::Joint make_joint(Vec3 p, Quat q = {}, Vec3 s = {1, 1, 1}) {
    q = qnorm(q);
    return {{q.x, q.y, q.z, q.w}, {p.x, p.y, p.z, 0.0f}, {s.x, s.y, s.z, 0.0f}};
}

std::vector<kop::Joint> make_pose(const ksm::PlayerRest& player, const kop::Joint* own_joints, size_t own) {
    std::vector<kop::Joint> pose(ksm::kGameJoints + own);
    std::copy_n(player.bind, ksm::kGameJoints, pose.begin());
    std::copy_n(own_joints, own, pose.begin() + static_cast<std::ptrdiff_t>(ksm::kGameJoints));
    return pose;
}

void copy_own(std::vector<kop::Joint>& pose, const kop::Joint* own_joints, size_t own) {
    std::copy_n(own_joints, own, pose.begin() + static_cast<std::ptrdiff_t>(ksm::kGameJoints));
}

// Forward kinematics in model space for any joint index in [0, 102 + own).
struct ModelPose {
    Quat q{};
    Vec3 p{};
    Vec3 s{1, 1, 1};
};

std::vector<ModelPose> fk_model(const uint16_t* player_parents, const std::vector<uint16_t>& own_parents,
                                const kop::Joint* pose, uint32_t count) {
    std::vector<ModelPose> out(count);
    for (uint32_t j = 0; j < count; ++j) {
        const kop::Joint& l = pose[j];
        const Quat lq{l.turn[0], l.turn[1], l.turn[2], l.turn[3]};
        const Vec3 lp{l.place[0], l.place[1], l.place[2]};
        const Vec3 ls{l.size[0], l.size[1], l.size[2]};
        const uint16_t p = j < ksm::kGameJoints ? player_parents[j] : own_parents[j - ksm::kGameJoints];
        if (p == 0xffffu || p >= j) {
            out[j] = {qnorm(lq), lp, ls};
        } else {
            const ModelPose& par = out[p];
            const Vec3 scaled{par.s.x * lp.x, par.s.y * lp.y, par.s.z * lp.z};
            out[j] = {qmul(par.q, lq), par.p + qrot(par.q, scaled), {par.s.x * ls.x, par.s.y * ls.y, par.s.z * ls.z}};
        }
    }
    return out;
}

// Realistic 102-joint player skeleton in game space (+X right, +Y up, +Z forward), aligned with FOR-KILN.md shapes.
ksm::PlayerRest make_player_rest() {
    ksm::PlayerRest r{};
    for (uint32_t i = 0; i < ksm::kGameJoints; ++i) {
        r.parents[i] = 0;
        r.bind[i] = make_joint({0.01f, 0.01f, 0.01f});
    }
    r.parents[0] = 0xffffu;
    r.bind[0] = make_joint({0.0f, 0.0f, 0.0f});
    r.parents[1] = 0;
    r.bind[1] = make_joint({0.0f, 0.95f, 0.0f});  // Pelvis
    r.parents[10] = 1;
    r.bind[10] = make_joint({0.0f, 0.09f, -0.01f});
    for (uint32_t j = 11; j <= 14; ++j) {
        r.parents[j] = static_cast<uint16_t>(j - 1);
        r.bind[j] = make_joint({0.0f, 0.07f, -0.0025f});
    }
    r.parents[15] = 14;
    r.bind[15] = make_joint({0.0f, 0.07f, -0.01f});  // Chest ~ (0, 1.39, -0.03)
    r.parents[16] = 15;
    r.bind[16] = make_joint({0.0f, 0.14f, -0.01f});  // Neck  ~ (0, 1.53, -0.04)
    r.parents[17] = 16;
    r.bind[17] = make_joint({0.0f, 0.13f, 0.02f});   // Head  ~ (0, 1.66, -0.02)

    // Left arm (-X in game space): 39 shoulder, 40 upper arm, 41 twist, 42 forearm
    r.parents[39] = 15;
    r.bind[39] = make_joint({-0.06f, 0.08f, -0.02f});
    r.parents[40] = 39;
    r.bind[40] = make_joint({-0.12f, -0.03f, -0.02f});  // (-0.18, 1.44, -0.07)
    r.parents[41] = 40;
    r.bind[41] = make_joint({-0.07f, -0.08f, -0.02f});
    r.parents[42] = 41;
    r.bind[42] = make_joint({-0.07f, -0.09f, -0.02f});  // (-0.32, 1.27, -0.11)

    // Right arm (+X in game space): 69 shoulder, 70 upper arm, 71 twist, 72 forearm
    r.parents[69] = 15;
    r.bind[69] = make_joint({0.06f, 0.08f, -0.02f});
    r.parents[70] = 69;
    r.bind[70] = make_joint({0.12f, -0.03f, -0.02f});   // (+0.18, 1.44, -0.07)
    r.parents[71] = 70;
    r.bind[71] = make_joint({0.07f, -0.08f, -0.02f});
    r.parents[72] = 71;
    r.bind[72] = make_joint({0.07f, -0.09f, -0.02f});   // (+0.32, 1.27, -0.11)
    return r;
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

// Helper to construct an in-memory A2 kst::File for targeted physics tests.
struct SyntheticFile {
    kst::File file{};

    SyntheticFile() {
        file.has_strands = true;
        file.ext_version = kst::kExtVersion;
        file.solver_version = kst::kSolverVersion;
        file.set.number = 0x11223344u;
        file.set.name = "test:strands";
        file.set.skeleton = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
        file.bodies.resize(1);
    }

    kst::Strand& add_strand(uint16_t anchor, int bones, Vec3 root_local, Vec3 step_local,
                            uint16_t body_shapes = kst::kAllBodyShapes, uint8_t support_kind = kst::kSupportNone,
                            uint8_t support_index = 0, kst::Vec3 outward = {}) {
        const uint16_t first = static_cast<uint16_t>(ksm::kGameJoints + file.set.own());
        for (int j = 0; j < bones; ++j) {
            const uint16_t parent = j == 0 ? anchor : static_cast<uint16_t>(first + j - 1);
            const kop::Joint jnt = make_joint(j == 0 ? root_local : step_local);
            file.set.parents.push_back(parent);
            file.set.swings.push_back(0);
            file.set.rest.push_back(jnt);
            file.bind.push_back(jnt);
            file.bodies[0].rest.push_back(jnt);
        }
        kst::Strand st{};
        st.root_joint = first;
        st.tip_joint = static_cast<uint16_t>(first + bones - 1);
        st.body_shapes = body_shapes;
        st.support_kind = support_kind;
        st.support_index = support_index;
        st.outward = outward;
        st.settings = default_hair_settings();
        file.bodies[0].strands.push_back(st);
        return file.bodies[0].strands.back();
    }
};

// Standard FIPS 180-4 SHA-256 (self-contained, for checking third_party/strands/SHA256SUMS).
std::string sha256_bytes(const uint8_t* data, size_t len) {
    static constexpr uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };
    auto rotr = [](uint32_t x, unsigned n) -> uint32_t { return (x >> n) | (x << (32u - n)); };
    uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                     0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    const uint64_t bit_len = static_cast<uint64_t>(len) * 8u;
    std::vector<uint8_t> msg(data, data + len);
    msg.push_back(0x80u);
    while ((msg.size() % 64u) != 56u) msg.push_back(0u);
    for (int i = 7; i >= 0; --i) msg.push_back(static_cast<uint8_t>((bit_len >> (i * 8)) & 0xffu));

    for (size_t off = 0; off < msg.size(); off += 64u) {
        uint32_t w[64]{};
        for (int i = 0; i < 16; ++i) {
            const size_t p = off + static_cast<size_t>(i) * 4u;
            w[i] = (uint32_t{msg[p]} << 24) | (uint32_t{msg[p + 1]} << 16) | (uint32_t{msg[p + 2]} << 8) |
                   uint32_t{msg[p + 3]};
        }
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t t1 = hh + S1 + ch + k[i] + w[i];
            const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = S0 + maj;
            hh = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
    }
    char hex[65]{};
    for (int i = 0; i < 8; ++i) std::snprintf(hex + i * 8, 9, "%08x", h[i]);
    return std::string(hex, 64);
}

bool read_file_bytes(const std::string& path, std::vector<uint8_t>& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

// 1. Verify vendored native/third_party/strands/SHA256SUMS byte for byte (headers + companion test + presets).
void test_third_party_checksums(const std::string& dir) {
    std::ifstream sums(dir + "/SHA256SUMS");
    CHECK(static_cast<bool>(sums));
    if (!sums) return;
    std::map<std::string, std::string> checked;
    std::string line;
    while (std::getline(sums, line)) {
        if (line.empty()) continue;
        std::istringstream iss(line);
        std::string expected, name;
        iss >> expected >> name;
        CHECK(expected.size() == 64 && !name.empty());
        std::string path;
        bool required = false;
        if (name == "strand_types.h" || name == "strand_pose.h" || name == "line_solver.h") {
            path = dir + "/" + name;
            required = true;
        } else if (name == "line_solver_test.cpp") {
            path = dir + "/../../services/visuals/tests/line_solver_test.cpp";
            required = true;
        } else if (name == "strand_presets.json") {
            path = dir + "/../../../tools/modelcook/cook/strand_presets.json";
        } else {
            path = dir + "/" + name;
        }
        std::vector<uint8_t> bytes;
        if (!read_file_bytes(path, bytes)) {
            CHECK(!required);
            continue;
        }
        const std::string actual = sha256_bytes(bytes.data(), bytes.size());
        CHECK(actual == expected);
        checked[name] = actual;
    }
    CHECK(checked.count("strand_types.h") == 1);
    CHECK(checked.count("strand_pose.h") == 1);
    CHECK(checked.count("line_solver.h") == 1);
    CHECK(checked.count("line_solver_test.cpp") == 1);
}

// 2. Test a file written by tools/modelcook (or any parsed kst::File):
//    standing still keeps rest within 0.01 mm; walking + turning moves the tip and preserves all link lengths.
void test_cooked_kbones(const std::string& kbones_path) {
    std::vector<uint8_t> bytes;
    CHECK(read_file_bytes(kbones_path, bytes));
    kst::File file{};
    const char* why = nullptr;
    const bool parsed = kst::parse(bytes.data(), bytes.size(), file, &why);
    if (!parsed) std::fprintf(stderr, "cooked parse failed (%s): %s\n", kbones_path.c_str(), why ? why : "null");
    CHECK(parsed && file.has_strands);
    if (!parsed) return;

    const ksm::PlayerRest player = make_player_rest();
    for (bool female : {false, true}) {
        why = nullptr;
        auto style = ksm::Style::make(file.set, file, player, female, &why);
        if (!style) std::fprintf(stderr, "Style::make failed on cooked file: %s\n", why ? why : "null");
        CHECK(style != nullptr);
        if (!style) continue;

        ksm::Motion motion(style);
        ksm::Scratch scratch;
        CHECK(motion.valid() && scratch.reserve(*style));

        const uint32_t own = style->own_joints();
        std::vector<kop::Joint> pose = make_pose(player, style->rest_own(), own);
        std::vector<kop::Joint> own_out(own);

        const auto rest_fk = fk_model(player.parents, file.set.parents, pose.data(), static_cast<uint32_t>(pose.size()));

        ksm::Frame frame{};
        frame.seconds = 1.0 / 60.0;
        frame.pose = pose.data();
        frame.count = static_cast<uint32_t>(pose.size());
        frame.female = female;

        // Standing still: every joint of every cooked body stays at rest within 0.01 mm across 180 frames.
        const auto& body = file.body(female);
        float max_rest_err = 0.0f;
        uint32_t worst_joint = 0;
        for (int f = 0; f < 180; ++f) {
            CHECK(motion.step(frame, own_out.data(), scratch));
            std::vector<kop::Joint> solved = pose;
            copy_own(solved, own_out.data(), own);
            const auto fk = fk_model(player.parents, file.set.parents, solved.data(), static_cast<uint32_t>(solved.size()));
            for (uint32_t i = 0; i < own; ++i) {
                const float err = vlen(fk[ksm::kGameJoints + i].p - rest_fk[ksm::kGameJoints + i].p);
                if (err > max_rest_err) {
                    max_rest_err = err;
                    worst_joint = ksm::kGameJoints + i;
                }
            }
        }
        if (max_rest_err >= 1.0e-5f) {
            std::fprintf(stderr, "cooked rest drift (%s, female=%d): max_rest_err=%.6f mm at joint %u\n",
                         kbones_path.c_str(), female ? 1 : 0, max_rest_err * 1000.0f, worst_joint);
        }
        CHECK(max_rest_err < 1.0e-5f);  // < 0.01 mm

        // Walking and turning anchor: moves the tip and preserves every link length.
        float max_tip_move = 0.0f;
        float max_len_err = 0.0f;
        for (int f = 1; f <= 90; ++f) {
            const double t = f / 60.0;
            frame.world.at[0] = 0.15 * std::sin(5.0 * t);
            frame.world.at[2] = 3.5 * t;
            const Quat yaw = qaxis(0, 1, 0, static_cast<float>(28.0 * std::sin(6.0 * t)));
            pose[17] = make_joint({player.bind[17].place[0], player.bind[17].place[1], player.bind[17].place[2]}, yaw);
            CHECK(motion.step(frame, own_out.data(), scratch));

            // Compare in anchor-fixed model space (resetting game joints to bind to measure pure own deflection).
            std::vector<kop::Joint> solved = make_pose(player, own_out.data(), own);
            const auto fk = fk_model(player.parents, file.set.parents, solved.data(), static_cast<uint32_t>(solved.size()));
            for (const kst::Strand& st : body.strands) {
                max_tip_move = std::max(max_tip_move, vlen(fk[st.tip_joint].p - rest_fk[st.tip_joint].p));
                for (uint16_t j = st.tip_joint; j != st.root_joint;) {
                    const uint16_t p = file.set.parents[j - ksm::kGameJoints];
                    const float expected_len = vlen(rest_fk[j].p - rest_fk[p].p);
                    const float actual_len = vlen(fk[j].p - fk[p].p);
                    max_len_err = std::max(max_len_err, std::fabs(actual_len - expected_len));
                    j = p;
                }
            }
        }
        std::printf("  cooked %s female=%d: rest_err=%.6f mm (j%u), tip_move=%.2f mm, len_err=%.6f mm\n",
                    kbones_path.c_str(), female ? 1 : 0, max_rest_err * 1000.0f, worst_joint,
                    max_tip_move * 1000.0f, max_len_err * 1000.0f);
        std::fflush(stdout);
        CHECK(max_tip_move > 0.005f);   // moved > 5 mm
        CHECK(max_len_err < 1.0e-5f);   // every link length preserved within 0.01 mm
    }
}

// 3. Separate File::bind vs File::body(female).rest bent by 44 degrees, plus two distinct bodies.
void test_bent_rest_and_two_bodies() {
    const ksm::PlayerRest player = make_player_rest();
    SyntheticFile sf;
    sf.add_strand(17, 8, {0.0f, 0.08f, -0.10f}, {0.0f, -0.05f, 0.0f}, kst::kAllBodyShapes, kst::kSupportBodyShape, 9,
                  {0.0f, 0.0f, -1.0f});

    // Body 0 (male/default): root bent 44 degrees away from straight bind.
    sf.file.bodies[0].rest[0] = make_joint({0.0f, 0.08f, -0.10f}, qaxis(1, 0, 0, 44.0f));
    sf.file.set.rest = sf.file.bodies[0].rest;

    // Body 1 (female): root bent 28 degrees (~47 mm different tip) and own collider.
    kst::Body female_body = sf.file.bodies[0];
    female_body.rest[0] = make_joint({0.0f, 0.08f, -0.10f}, qaxis(1, 0, 0, 28.0f));
    sf.file.bodies.push_back(female_body);

    const char* why = nullptr;
    auto male_style = ksm::Style::make(sf.file.set, sf.file, player, false, &why);
    auto female_style = ksm::Style::make(sf.file.set, sf.file, player, true, &why);
    CHECK(male_style != nullptr && female_style != nullptr);
    if (!male_style || !female_style) return;

    const uint32_t own = sf.file.own();
    // Compute straight bind tip vs male 44-deg rest tip vs female 28-deg rest tip.
    auto fk_for = [&](const kop::Joint* own_joints) {
        std::vector<kop::Joint> p = make_pose(player, own_joints, own);
        return fk_model(player.parents, sf.file.set.parents, p.data(), static_cast<uint32_t>(p.size()));
    };
    const auto bind_fk = fk_for(sf.file.bind.data());
    const auto male_rest_fk = fk_for(male_style->rest_own());
    const auto female_rest_fk = fk_for(female_style->rest_own());
    const uint16_t tip = static_cast<uint16_t>(ksm::kGameJoints + own - 1);
    CHECK(vlen(male_rest_fk[tip].p - bind_fk[tip].p) > 0.08f);        // bent > 80 mm away from bind
    CHECK(vlen(male_rest_fk[tip].p - female_rest_fk[tip].p) > 0.03f); // male vs female rest > 30 mm apart

    // At rest and standing still, both bodies stay at their own REST within 0.01 mm.
    for (bool female : {false, true}) {
        const auto& style = female ? female_style : male_style;
        const auto& expected_fk = female ? female_rest_fk : male_rest_fk;
        ksm::Motion motion(style);
        ksm::Scratch scratch;
        CHECK(motion.valid() && scratch.reserve(*style));

        std::vector<kop::Joint> pose = make_pose(player, style->rest_own(), own);
        std::vector<kop::Joint> own_out(own);

        ksm::Frame frame{};
        frame.seconds = 1.0 / 60.0;
        frame.pose = pose.data();
        frame.count = static_cast<uint32_t>(pose.size());
        frame.female = female;

        float max_err = 0.0f;
        for (int f = 0; f < 300; ++f) {
            CHECK(motion.step(frame, own_out.data(), scratch));
            const auto fk = fk_for(own_out.data());
            for (uint32_t i = 0; i < own; ++i)
                max_err = std::max(max_err, vlen(fk[ksm::kGameJoints + i].p - expected_fk[ksm::kGameJoints + i].p));
        }
        CHECK(max_err < 1.0e-5f);  // < 0.01 mm from REST (not bind)

        // Stepping with wrong `female` flag is refused and returns pose's own joints.
        frame.female = !female;
        CHECK(!motion.step(frame, own_out.data(), scratch));
        CHECK(std::memcmp(own_out.data(), pose.data() + ksm::kGameJoints, own * sizeof(kop::Joint)) == 0);
        frame.female = female;

        // Motion displaces around the 44-deg rest and settles back to it.
        for (int f = 1; f <= 40; ++f) {
            frame.world.at[0] += 0.06;
            CHECK(motion.step(frame, own_out.data(), scratch));
        }
        CHECK(vlen(fk_for(own_out.data())[tip].p - expected_fk[tip].p) > 0.015f);
        for (int f = 0; f < 300; ++f) CHECK(motion.step(frame, own_out.data(), scratch));
        CHECK(vlen(fk_for(own_out.data())[tip].p - expected_fk[tip].p) < 5.0e-5f);
    }
}

// 4. Gaps (0.5 s vs 2.0 s), teleport, fast mount (30 m/s), figure closed & opened again.
void test_gaps_teleports_mount_and_figure() {
    const ksm::PlayerRest player = make_player_rest();
    SyntheticFile sf;
    sf.add_strand(17, 12, {0.0f, 0.06f, -0.10f}, {0.0f, -0.035f, -0.002f}, 0);
    const uint32_t own = sf.file.own();
    const uint16_t tip = static_cast<uint16_t>(ksm::kGameJoints + own - 1);

    auto style = ksm::Style::make(sf.file.set, sf.file, player, false);
    CHECK(style != nullptr);
    if (!style) return;

    std::vector<kop::Joint> pose = make_pose(player, style->rest_own(), own);
    auto tip_pos = [&](const kop::Joint* own_j) {
        std::vector<kop::Joint> p = pose;
        copy_own(p, own_j, own);
        return fk_model(player.parents, sf.file.set.parents, p.data(), static_cast<uint32_t>(p.size()))[tip].p;
    };
    const Vec3 rest_tip = tip_pos(style->rest_own());

    ksm::Scratch scratch;
    CHECK(scratch.reserve(*style));
    std::vector<kop::Joint> out(own);

    // Gap of 0.5 s carries motion (<= 1 s), gap of 2.0 s resets to rest (> 1 s).
    for (double gap : {0.5, 2.0}) {
        ksm::Motion motion(style);
        ksm::Frame frame{};
        frame.seconds = 1.0 / 60.0;
        frame.pose = pose.data();
        frame.count = static_cast<uint32_t>(pose.size());
        CHECK(motion.step(frame, out.data(), scratch));
        for (int k = 0; k < 30; ++k) {
            frame.world.at[0] += 0.09;
            CHECK(motion.step(frame, out.data(), scratch));
        }
        CHECK(vlen(tip_pos(out.data()) - rest_tip) > 0.015f);

        frame.seconds = gap;
        frame.world.at[0] += 5.4 * gap;
        CHECK(motion.step(frame, out.data(), scratch));
        const float dist = vlen(tip_pos(out.data()) - rest_tip);
        if (gap <= 1.0)
            CHECK(dist > 0.01f && dist < 0.5f);  // carried over gap, bounded
        else
            CHECK(dist < 1.0e-5f);               // reset to exact rest
    }

    // Teleport: both with jumped=true and with distance rule (500 m jump, jumped=false).
    for (bool flag_jumped : {true, false}) {
        ksm::Motion motion(style);
        ksm::Frame frame{};
        frame.seconds = 1.0 / 60.0;
        frame.pose = pose.data();
        frame.count = static_cast<uint32_t>(pose.size());
        CHECK(motion.step(frame, out.data(), scratch));
        for (int k = 0; k < 30; ++k) {
            frame.world.at[0] += 0.09;
            CHECK(motion.step(frame, out.data(), scratch));
        }
        CHECK(vlen(tip_pos(out.data()) - rest_tip) > 0.015f);

        frame.world.at[0] += 500.0;
        frame.jumped = flag_jumped;
        CHECK(motion.step(frame, out.data(), scratch));
        CHECK(vlen(tip_pos(out.data()) - rest_tip) < 1.0e-5f);  // starts cleanly from rest with no throw
    }

    // Fast mount (30 m/s) at 60 Hz and 30 Hz: stays active (does not reset), finite, bounded, preserves link lengths.
    for (int hz : {60, 30}) {
        ksm::Motion motion(style);
        ksm::Frame frame{};
        frame.seconds = 1.0 / hz;
        frame.pose = pose.data();
        frame.count = static_cast<uint32_t>(pose.size());
        CHECK(motion.step(frame, out.data(), scratch));
        float max_disp = 0.0f;
        for (int i = 1; i <= 2 * hz; ++i) {
            frame.world.at[2] += 30.0 / hz;
            frame.world.at[0] = 0.25 * std::sin(3.0 * i / hz);
            CHECK(motion.step(frame, out.data(), scratch));
            max_disp = std::max(max_disp, vlen(tip_pos(out.data()) - rest_tip));
        }
        CHECK(max_disp > 0.02f && max_disp < 0.6f);  // active trailing motion, never reset or exploded
    }

    // Figure (place 0,0,0 with its own turn) closed and opened again.
    {
        ksm::Motion motion(style);
        ksm::Frame frame{};
        frame.seconds = 1.0 / 60.0;
        frame.pose = pose.data();
        frame.count = static_cast<uint32_t>(pose.size());
        CHECK(motion.step(frame, out.data(), scratch));
        // Spin figure quickly -> hair swings.
        for (int i = 1; i <= 40; ++i) {
            const Quat q = qaxis(0, 1, 0, static_cast<float>(i * 9.0f));
            frame.world.turn[0] = q.x;
            frame.world.turn[1] = q.y;
            frame.world.turn[2] = q.z;
            frame.world.turn[3] = q.w;
            CHECK(motion.step(frame, out.data(), scratch));
        }
        CHECK(vlen(tip_pos(out.data()) - rest_tip) > 0.01f);

        // Closed for 0.2 s and reopened with jumped=true -> starts cleanly from rest.
        frame.seconds = 0.2;
        frame.jumped = true;
        frame.world.turn[0] = frame.world.turn[1] = frame.world.turn[2] = 0.0f;
        frame.world.turn[3] = 1.0f;
        CHECK(motion.step(frame, out.data(), scratch));
        CHECK(vlen(tip_pos(out.data()) - rest_tip) < 1.0e-5f);

        // Swing again, then close for 2.0 s (without jumped) -> core resets to rest.
        frame.jumped = false;
        frame.seconds = 1.0 / 60.0;
        for (int i = 1; i <= 40; ++i) {
            const Quat q = qaxis(0, 1, 0, static_cast<float>(i * 9.0f));
            frame.world.turn[0] = q.x;
            frame.world.turn[1] = q.y;
            frame.world.turn[2] = q.z;
            frame.world.turn[3] = q.w;
            CHECK(motion.step(frame, out.data(), scratch));
        }
        CHECK(vlen(tip_pos(out.data()) - rest_tip) > 0.01f);
        frame.seconds = 2.0;
        CHECK(motion.step(frame, out.data(), scratch));
        CHECK(vlen(tip_pos(out.data()) - rest_tip) < 1.0e-5f);
        frame.seconds = std::numeric_limits<double>::max();
        CHECK(motion.step(frame, out.data(), scratch));
        CHECK(vlen(tip_pos(out.data()) - rest_tip) < 1.0e-5f);

        // Zero seconds returns last() without stepping; negative/NaN/Inf seconds fails cleanly with rest.
        frame.seconds = 1.0 / 60.0;
        frame.world.at[0] = 0.0;
        for (int i = 0; i < 20; ++i) {
            frame.world.at[0] += 0.08;
            CHECK(motion.step(frame, out.data(), scratch));
        }
        const Vec3 before_zero = tip_pos(out.data());
        frame.seconds = 0.0;
        CHECK(motion.step(frame, out.data(), scratch));
        CHECK(vlen(tip_pos(out.data()) - before_zero) < 1.0e-6f);
        frame.seconds = -0.01;
        CHECK(!motion.step(frame, out.data(), scratch));
        CHECK(vlen(tip_pos(out.data()) - rest_tip) < 1.0e-5f);
        frame.seconds = std::numeric_limits<double>::quiet_NaN();
        CHECK(!motion.step(frame, out.data(), scratch));
        CHECK(vlen(tip_pos(out.data()) - rest_tip) < 1.0e-5f);
    }
}

// 5. 30, 60 and 144 Hz end within a few mm of each other after the same 1 s motion.
void test_frame_rate_convergence() {
    const ksm::PlayerRest player = make_player_rest();
    SyntheticFile sf;
    sf.add_strand(17, 10, {0.0f, 0.06f, -0.10f}, {0.0f, -0.038f, -0.003f}, kst::kAllBodyShapes, kst::kSupportBodyShape,
                  9, {0.0f, 0.0f, -1.0f});
    auto style = ksm::Style::make(sf.file.set, sf.file, player, false);
    CHECK(style != nullptr);
    if (!style) return;

    const uint32_t own = sf.file.own();
    const uint16_t tip = static_cast<uint16_t>(ksm::kGameJoints + own - 1);
    ksm::Scratch scratch;
    CHECK(scratch.reserve(*style));

    auto run_rate = [&](int hz) -> Vec3 {
        ksm::Motion motion(style);
        std::vector<kop::Joint> pose = make_pose(player, style->rest_own(), own);
        std::vector<kop::Joint> out(own);
        ksm::Frame frame{};
        frame.seconds = 1.0 / hz;
        frame.pose = pose.data();
        frame.count = static_cast<uint32_t>(pose.size());
        frame.wind[0] = 3.0f;
        frame.wind[2] = -1.0f;
        CHECK(motion.step(frame, out.data(), scratch));
        for (int k = 1; k <= hz; ++k) {
            const double t = static_cast<double>(k) / hz;
            frame.world.at[0] = 0.05 * std::sin(8.0 * t);
            frame.world.at[1] = 0.025 * std::sin(12.0 * t);
            frame.world.at[2] = 3.0 * t;
            const Quat head_turn = qaxis(0, 1, 0, static_cast<float>(18.0 * std::sin(5.0 * t)));
            pose[17] = make_joint({player.bind[17].place[0], player.bind[17].place[1], player.bind[17].place[2]},
                                  head_turn);
            CHECK(motion.step(frame, out.data(), scratch));
        }
        std::vector<kop::Joint> ref = make_pose(player, out.data(), own);
        return fk_model(player.parents, sf.file.set.parents, ref.data(), static_cast<uint32_t>(ref.size()))[tip].p;
    };

    const Vec3 p30 = run_rate(30);
    const Vec3 p60 = run_rate(60);
    const Vec3 p144 = run_rate(144);
    const float d30_60 = vlen(p30 - p60);
    const float d144_60 = vlen(p144 - p60);
    std::printf("  rates 30/60/144 Hz after 1 s: |30-60|=%.3f mm, |144-60|=%.3f mm\n", d30_60 * 1000.0f, d144_60 * 1000.0f);
    CHECK(d30_60 < 0.003f && d144_60 < 0.003f);  // within 3 mm
}

// 6. Body shapes: back holds strand out on male, female, 0.8 and 1.2 scale, thickness & scaled chest;
//    front locks ignore the arms; unknown shape numbers and unknown support are ignored cleanly.
void test_body_shapes_and_scaling() {
    const ksm::PlayerRest player = make_player_rest();

    auto run_back_push = [&](bool with_body, bool female, float world_scale, float chest_thickness,
                             float chest_joint_scale) -> float {
        SyntheticFile sf;
        // Root behind head (0, 1.74, -0.13) hanging down behind chest/back capsule (shape 3: y=1.39, z=-0.048, r=0.103/0.095).
        sf.add_strand(17, 8, {0.0f, 0.08f, -0.11f}, {0.0f, -0.055f, -0.005f},
                      with_body ? kst::kAllBodyShapes : uint16_t{0},
                      with_body ? kst::kSupportBodyShape : kst::kSupportNone, with_body ? uint8_t{9} : uint8_t{0},
                      {0.0f, 0.0f, -1.0f});
        auto style = ksm::Style::make(sf.file.set, sf.file, player, female);
        CHECK(style != nullptr);
        ksm::Motion motion(style);
        ksm::Scratch scratch;
        CHECK(motion.valid() && scratch.reserve(*style));

        const uint32_t own = sf.file.own();
        const uint16_t tip = static_cast<uint16_t>(ksm::kGameJoints + own - 1);
        std::vector<kop::Joint> pose = make_pose(player, style->rest_own(), own);
        std::vector<kop::Joint> out(own);

        float thick[ksm::kGameJoints];
        std::fill_n(thick, ksm::kGameJoints, 1.0f);
        thick[15] = chest_thickness;

        ksm::Frame frame{};
        frame.seconds = 1.0 / 60.0;
        frame.pose = pose.data();
        frame.count = static_cast<uint32_t>(pose.size());
        frame.female = female;
        frame.thickness = thick;
        frame.world.size[0] = frame.world.size[1] = frame.world.size[2] = world_scale;
        CHECK(motion.step(frame, out.data(), scratch));
        // Tilt the head backward (-X rotation lifts the face and swings the back of the head toward the upper back)
        // while keeping the chest upright so gravity and head tilt drive the hair straight into the back capsule.
        for (int i = 1; i <= 90; ++i) {
            const float u = std::min(1.0f, i / 45.0f);
            const float cs = 1.0f + (chest_joint_scale - 1.0f) * u;
            pose[15] = make_joint({player.bind[15].place[0], player.bind[15].place[1], player.bind[15].place[2]}, {},
                                  {cs, 1.0f, cs});
            pose[16] = make_joint({player.bind[16].place[0], player.bind[16].place[1], player.bind[16].place[2]}, {},
                                  {1.0f / cs, 1.0f, 1.0f / cs});
            pose[17] = make_joint({player.bind[17].place[0], player.bind[17].place[1], player.bind[17].place[2]},
                                  qaxis(1, 0, 0, -28.0f * u));
            CHECK(motion.step(frame, out.data(), scratch));
        }
        std::vector<kop::Joint> ref = make_pose(player, out.data(), own);
        return fk_model(player.parents, sf.file.set.parents, ref.data(), static_cast<uint32_t>(ref.size()))[tip].p.z;
    };

    const float z_no_body = run_back_push(false, false, 1.0f, 1.0f, 1.0f);
    const float z_male = run_back_push(true, false, 1.0f, 1.0f, 1.0f);
    const float z_female = run_back_push(true, true, 1.0f, 1.0f, 1.0f);
    const float z_small = run_back_push(true, false, 0.8f, 1.0f, 1.0f);
    const float z_big = run_back_push(true, false, 1.2f, 1.0f, 1.0f);
    const float z_thick = run_back_push(true, false, 1.0f, 1.3f, 1.0f);
    const float z_scaled_chest = run_back_push(true, false, 1.0f, 1.0f, 1.25f);

    std::printf("  back push tip.z: none=%.4f male=%.4f female=%.4f s0.8=%.4f s1.2=%.4f thick1.3=%.4f chest1.25=%.4f\n",
                z_no_body, z_male, z_female, z_small, z_big, z_thick, z_scaled_chest);
    // All body-enabled cases hold the strand further out (-Z) than without body shapes.
    CHECK(z_male < z_no_body - 0.015f);
    CHECK(z_female < z_no_body - 0.010f);
    CHECK(z_small < z_no_body - 0.015f);
    CHECK(z_big < z_no_body - 0.015f);
    // Male back/rear radii (0.103 / 0.234) are wider than female (0.095 / 0.214), holding hair slightly further back.
    CHECK(z_male < z_female - 0.002f);
    // Thicker torso and scaled chest joint push the back capsule further out.
    CHECK(z_thick < z_male - 0.005f);
    CHECK(z_scaled_chest < z_male - 0.005f);

    // Front locks ignore the arms (body_shapes = 0xFE1F omits shapes 5, 6, 7, 8).
    auto run_front_lock = [&](uint16_t mask, bool swing_arm) -> Vec3 {
        SyntheticFile sf;
        // Left-side lock passing right beside left shoulder/upper arm (j40 at (-0.18, 1.44, -0.07)).
        sf.add_strand(17, 8, {-0.12f, -0.01f, -0.01f}, {-0.008f, -0.045f, -0.005f}, mask, kst::kSupportNone, 0);
        auto style = ksm::Style::make(sf.file.set, sf.file, player, false);
        CHECK(style != nullptr);
        ksm::Motion motion(style);
        ksm::Scratch scratch;
        CHECK(motion.valid() && scratch.reserve(*style));

        const uint32_t own = sf.file.own();
        const uint16_t tip = static_cast<uint16_t>(ksm::kGameJoints + own - 1);
        std::vector<kop::Joint> pose = make_pose(player, style->rest_own(), own);
        std::vector<kop::Joint> out(own);

        ksm::Frame frame{};
        frame.seconds = 1.0 / 60.0;
        frame.pose = pose.data();
        frame.count = static_cast<uint32_t>(pose.size());
        CHECK(motion.step(frame, out.data(), scratch));
        for (int i = 1; i <= 60; ++i) {
            if (swing_arm) {
                const float u = std::min(1.0f, i / 30.0f);
                pose[40] = make_joint({player.bind[40].place[0] + 0.09f * u, player.bind[40].place[1],
                                       player.bind[40].place[2] + 0.04f * u});
            }
            CHECK(motion.step(frame, out.data(), scratch));
        }
        std::vector<kop::Joint> ref = make_pose(player, out.data(), own);
        return fk_model(player.parents, sf.file.set.parents, ref.data(), static_cast<uint32_t>(ref.size()))[tip].p;
    };

    const Vec3 fl_still = run_front_lock(0xfe1fu, false);
    const Vec3 fl_arm = run_front_lock(0xfe1fu, true);
    const Vec3 all_still = run_front_lock(0xffffu, false);
    const Vec3 all_arm = run_front_lock(0xffffu, true);
    CHECK(vlen(fl_arm - fl_still) < 1.0e-6f);  // frontLock completely ignores left arm
    CHECK(vlen(all_arm - all_still) > 0.005f); // with arms enabled, left arm pushes the lock

    // Unknown body shape bits (14, 15) and unknown body support index (14) are ignored safely.
    {
        SyntheticFile sf;
        sf.add_strand(17, 4, {0.0f, 0.06f, -0.10f}, {0.0f, -0.04f, 0.0f}, 0xffffu, kst::kSupportBodyShape, 14);
        const char* why = nullptr;
        auto style = ksm::Style::make(sf.file.set, sf.file, player, false, &why);
        CHECK(style != nullptr);
        if (style) {
            CHECK(style->collider_count() == ksm::kBodyShapeCount);
            ksm::Motion motion(style);
            ksm::Scratch scratch;
            CHECK(motion.valid() && scratch.reserve(*style));
            std::vector<kop::Joint> pose = make_pose(player, style->rest_own(), sf.file.own());
            std::vector<kop::Joint> out(sf.file.own());
            ksm::Frame frame{};
            frame.seconds = 1.0 / 60.0;
            frame.pose = pose.data();
            frame.count = static_cast<uint32_t>(pose.size());
            CHECK(motion.step(frame, out.data(), scratch));
        }
    }
}

// 7. Limits (153 bones in one strand, 76 strands of 2) and refused sets leaving a clear reason.
void test_limits_and_refusals() {
    const ksm::PlayerRest player = make_player_rest();
    ksm::Scratch scratch;

    // 153 bones in one strand.
    {
        SyntheticFile sf;
        sf.add_strand(17, 153, {0.0f, 0.06f, -0.10f}, {0.0f, -0.012f, 0.0f}, kst::kAllBodyShapes);
        const char* why = nullptr;
        auto style = ksm::Style::make(sf.file.set, sf.file, player, false, &why);
        CHECK(style != nullptr && style->own_joints() == 153 && style->strand_count() == 1);
        if (style) {
            ksm::Motion motion(style);
            CHECK(motion.valid() && scratch.reserve(*style));
            std::vector<kop::Joint> pose = make_pose(player, style->rest_own(), 153);
            std::vector<kop::Joint> out(153);
            ksm::Frame frame{};
            frame.seconds = 1.0 / 60.0;
            frame.pose = pose.data();
            frame.count = static_cast<uint32_t>(pose.size());
            for (int i = 0; i < 30; ++i) {
                frame.world.at[0] += 0.05;
                CHECK(motion.step(frame, out.data(), scratch));
            }
            for (const kop::Joint& j : out) CHECK(ksm::detail::valid_joint(j));
        }
    }

    // 76 strands of 2 bones (152 own bones).
    {
        SyntheticFile sf;
        for (int k = 0; k < 76; ++k)
            sf.add_strand(17, 2, {0.002f * (k - 38), 0.06f, -0.10f}, {0.0f, -0.05f, 0.0f}, 0);
        const char* why = nullptr;
        auto style = ksm::Style::make(sf.file.set, sf.file, player, true, &why);
        CHECK(style != nullptr && style->own_joints() == 152 && style->strand_count() == 76);
        if (style) {
            ksm::Motion motion(style);
            CHECK(motion.valid() && scratch.reserve(*style));
            std::vector<kop::Joint> pose = make_pose(player, style->rest_own(), 152);
            std::vector<kop::Joint> out(152);
            ksm::Frame frame{};
            frame.seconds = 1.0 / 60.0;
            frame.pose = pose.data();
            frame.count = static_cast<uint32_t>(pose.size());
            frame.female = true;
            for (int i = 0; i < 20; ++i) {
                frame.world.at[2] += 0.05;
                CHECK(motion.step(frame, out.data(), scratch));
            }
            for (const kop::Joint& j : out) CHECK(ksm::detail::valid_joint(j));
        }
    }

    // Refused sets must return nullptr and populate *why.
    auto check_refused = [&](const kst::File& bad_file, const kop::Set& bad_set, const ksm::PlayerRest& bad_rest) {
        const char* why = nullptr;
        auto style = ksm::Style::make(bad_set, bad_file, bad_rest, false, &why);
        CHECK(style == nullptr && why != nullptr && why[0] != '\0');
    };

    {
        SyntheticFile sf;
        sf.add_strand(17, 4, {0.0f, 0.06f, -0.10f}, {0.0f, -0.04f, 0.0f});
        kst::File f = sf.file;
        f.has_strands = false;
        check_refused(f, f.set, player);
    }
    {
        SyntheticFile sf;
        sf.add_strand(17, 4, {0.0f, 0.06f, -0.10f}, {0.0f, -0.04f, 0.0f});
        kst::File f = sf.file;
        f.solver_version = 2;
        check_refused(f, f.set, player);
    }
    {
        // Identical joint counts and parents do not imply the same set after a reload.
        SyntheticFile sf;
        sf.add_strand(17, 4, {0.0f, 0.06f, -0.10f}, {0.0f, -0.04f, 0.0f});
        kop::Set s = sf.file.set;
        s.number++;
        check_refused(sf.file, s, player);
        s = sf.file.set;
        s.skeleton[0] ^= 1;
        check_refused(sf.file, s, player);
    }
    {
        SyntheticFile sf;
        sf.add_strand(17, 4, {0.0f, 0.06f, -0.10f}, {0.0f, -0.04f, 0.0f});
        kop::Set s = sf.file.set;
        s.swings_only = true;
        check_refused(sf.file, s, player);
    }
    {
        SyntheticFile sf;
        sf.add_strand(17, 4, {0.0f, 0.06f, -0.10f}, {0.0f, -0.04f, 0.0f});
        ksm::PlayerRest bad_rest = player;
        bad_rest.bind[17].size[0] = 0.0f;
        check_refused(sf.file, sf.file.set, bad_rest);
    }
    {
        // A truncated set must be refused before reading the missing parent.
        SyntheticFile sf;
        sf.add_strand(17, 4, {0.0f, 0.06f, -0.10f}, {0.0f, -0.04f, 0.0f});
        sf.file.set.parents.pop_back();
        check_refused(sf.file, sf.file.set, player);
    }
    {
        // Zero-length link in bind: refused by solver check.
        SyntheticFile sf;
        sf.add_strand(17, 4, {0.0f, 0.06f, -0.10f}, {0.0f, 0.0f, 0.0f});
        check_refused(sf.file, sf.file.set, player);
    }
    {
        // More than 16 own colliders when body is enabled.
        SyntheticFile sf;
        sf.add_strand(17, 4, {0.0f, 0.06f, -0.10f}, {0.0f, -0.04f, 0.0f}, kst::kAllBodyShapes);
        sf.file.bodies[0].colliders.assign(17, kst::Collider{17, 17, {0, 1.7f, 0}, {0, 1.7f, 0}, 0.05f});
        check_refused(sf.file, sf.file.set, player);
    }
    {
        // Refused step: wrong count, missing scratch, NaN in pose -> returns false and writes finite rest.
        SyntheticFile sf;
        sf.add_strand(17, 4, {0.0f, 0.06f, -0.10f}, {0.0f, -0.04f, 0.0f}, 0);
        auto style = ksm::Style::make(sf.file.set, sf.file, player, false);
        CHECK(style != nullptr);
        ksm::Motion motion(style);
        std::vector<kop::Joint> pose = make_pose(player, style->rest_own(), 4);
        std::vector<kop::Joint> out(4);

        ksm::Scratch empty_scratch;
        ksm::Frame frame{};
        frame.seconds = 1.0 / 60.0;
        frame.pose = pose.data();
        frame.count = static_cast<uint32_t>(pose.size());
        CHECK(!motion.step(frame, out.data(), empty_scratch));
        CHECK(std::memcmp(out.data(), pose.data() + ksm::kGameJoints, 4 * sizeof(kop::Joint)) == 0);

        ksm::Scratch ok_scratch;
        CHECK(ok_scratch.reserve(*style));
        CHECK(!ok_scratch.reserve(std::numeric_limits<size_t>::max()));
        CHECK(ok_scratch.capacity() >= style->workspace_bytes());
        CHECK(ok_scratch.reserve(*style));
        CHECK(motion.step(frame, out.data(), ok_scratch));
        CHECK(motion.has_last());
        frame.jumped = true;
        CHECK(!motion.step(frame, out.data(), empty_scratch));
        CHECK(!motion.has_last());
        frame.jumped = false;
        frame.count = ksm::kGameJoints + 3;  // wrong count
        CHECK(!motion.step(frame, out.data(), ok_scratch));
        CHECK(std::memcmp(out.data(), style->rest_own(), 4 * sizeof(kop::Joint)) == 0);

        frame.count = static_cast<uint32_t>(pose.size());
        pose[17].place[0] = std::numeric_limits<float>::quiet_NaN();
        CHECK(!motion.step(frame, out.data(), ok_scratch));
        CHECK(std::memcmp(out.data(), pose.data() + ksm::kGameJoints, 4 * sizeof(kop::Joint)) == 0);
    }
}

// 8. Budget scheduler: 10 and 60 characters with fake clock; own player never waits, nobody starves,
//    distant characters step every second frame, skipped characters show last() and get real accumulated seconds.
void test_budget() {
    CHECK(ksm::kBudgetLimitUs == 400);

    // One expensive local head can fill the slice. A steady stream of arrivals must not
    // keep an already waiting character at rest forever, even with no spare time.
    for (int64_t own_cost : {400'000, 200'000}) {
        ksm::Budget budget;
        int64_t ns = 0;
        int regular = 0;
        for (uint64_t frame = 0; frame < 12; ++frame) {
            const ksm::BudgetCandidate rows[] = {{1, false, false, 0.02}, {2, true, false, 0.02},
                                                 {10 + frame, false, false, 0.02}};
            int calls = 0;
            budget.run(rows, 3, [&] { return ns; }, [&](uint64_t id, double) {
                if (!calls++) CHECK(id == 2);
                if (id == 1) ++regular;
                ns += id == 2 ? own_cost : 200'000;
            }, [](uint64_t) {});
            CHECK(calls >= 1 && calls <= 2);
            budget.prune_unseen();
        }
        CHECK(regular >= 3);
        budget.run(nullptr, 0, [&] { return ns; }, [](uint64_t, double) {}, [](uint64_t) {});
        budget.prune_unseen(0);
        CHECK(budget.tracked_count() == 0);
    }

    {
        ksm::Budget generous(std::numeric_limits<int64_t>::max());
        const ksm::BudgetCandidate rows[] = {{1, true, false, 0.02}, {2, false, false, 0.02}};
        auto summary = generous.run(rows, 2, [] { return int64_t{0}; }, [](uint64_t, double) {}, [](uint64_t) {});
        CHECK(summary.stepped == 2);
    }
    // Case A: 10 characters, 50 us per step (limit 400 us -> 8 step per frame, 2 wait).
    {
        ksm::Budget budget;
        int64_t fake_ns = 0;
        constexpr int kN = 10;
        constexpr int kFrames = 60;
        constexpr double kDt = 1.0 / 60.0;
        std::array<int, kN> steps_taken{};
        std::array<int, kN> last_frame{};
        std::array<int, kN> max_wait{};
        std::array<double, kN> total_dt{};
        last_frame.fill(-1);

        for (int f = 0; f < kFrames; ++f) {
            std::vector<ksm::Budget::Candidate> cands(kN);
            for (int i = 0; i < kN; ++i)
                cands[i] = {static_cast<uint64_t>(100 + i), i == 0, false, kDt};

            auto summary = budget.run(
                cands, [&]() noexcept { return fake_ns; },
                [&](uint64_t id, double dt) {
                    const int i = static_cast<int>(id - 100);
                    fake_ns += 50'000;  // 50 us
                    ++steps_taken[i];
                    total_dt[i] += dt;
                    if (last_frame[i] >= 0) max_wait[i] = std::max(max_wait[i], f - last_frame[i] - 1);
                    last_frame[i] = f;
                },
                [&](uint64_t) {});

            CHECK(summary.stepped == 8 && summary.skipped_budget == 2 && summary.skipped_distant == 0);
        }
        CHECK(steps_taken[0] == kFrames && max_wait[0] == 0);  // own player never waits
        for (int i = 1; i < kN; ++i) {
            CHECK(steps_taken[i] >= 40);
            CHECK(max_wait[i] <= 2);
            CHECK(std::fabs(total_dt[i] - (last_frame[i] + 1) * kDt) < 1e-9);
        }
    }

    // Case B: 60 characters (1 own player, 49 close, 10 distant), 25 us per step -> ~16 step per frame.
    {
        ksm::Budget budget;
        int64_t fake_ns = 0;
        constexpr int kN = 60;
        constexpr int kFrames = 120;
        constexpr double kDt = 1.0 / 60.0;
        std::array<int, kN> steps_taken{};
        std::array<int, kN> skips_taken{};
        std::array<int, kN> last_frame{};
        std::array<int, kN> max_gap{};
        std::array<double, kN> total_dt{};
        last_frame.fill(-1);
        uint32_t distant_skips = 0;

        for (int f = 0; f < kFrames; ++f) {
            std::vector<ksm::Budget::Candidate> cands(kN);
            for (int i = 0; i < kN; ++i)
                cands[i] = {static_cast<uint64_t>(1000 + i), i == 0, i >= 50, kDt};

            auto summary = budget.run(
                cands, [&]() noexcept { return fake_ns; },
                [&](uint64_t id, double dt) {
                    const int i = static_cast<int>(id - 1000);
                    fake_ns += 25'000;  // 25 us
                    ++steps_taken[i];
                    total_dt[i] += dt;
                    if (last_frame[i] >= 0) max_gap[i] = std::max(max_gap[i], f - last_frame[i]);
                    last_frame[i] = f;
                },
                [&](uint64_t id) { ++skips_taken[static_cast<int>(id - 1000)]; });
            distant_skips += summary.skipped_distant;
        }
        CHECK(steps_taken[0] == kFrames && skips_taken[0] == 0 && max_gap[0] == 1);  // own player every single frame
        CHECK(distant_skips > 0);
        for (int i = 1; i < kN; ++i) {
            CHECK(steps_taken[i] >= 20);  // nobody starves
            CHECK(max_gap[i] <= 6);       // bounded wait
            CHECK(std::fabs(total_dt[i] - (last_frame[i] + 1) * kDt) < 1e-9);
        }

        // Verify distant half-rate cleanly with generous budget (2 characters: 1 close + 1 distant).
        ksm::Budget generous;
        int close_steps = 0, dist_steps = 0, dist_skips = 0;
        double dist_dt_sum = 0.0;
        for (int f = 0; f < 10; ++f) {
            const ksm::Budget::Candidate cands[2] = {{1, false, false, kDt}, {2, false, true, kDt}};
            generous.run(
                cands, 2, [&]() noexcept { return int64_t{0}; },
                [&](uint64_t id, double dt) {
                    if (id == 1) ++close_steps;
                    if (id == 2) {
                        ++dist_steps;
                        dist_dt_sum += dt;
                    }
                },
                [&](uint64_t id) {
                    if (id == 2) ++dist_skips;
                });
        }
        CHECK(close_steps == 10 && dist_steps == 5 && dist_skips == 5);
        CHECK(std::fabs(dist_dt_sum - 9.0 * kDt) < 1e-9);  // frames 0,2,4,6,8 stepped -> 1+2+2+2+2 = 9 dts

        // Verify last() on a skipped frame keeps solved shape while game pose moves.
        const ksm::PlayerRest player = make_player_rest();
        SyntheticFile sf;
        sf.add_strand(17, 6, {0.0f, 0.06f, -0.10f}, {0.0f, -0.04f, 0.0f}, 0);
        auto style = ksm::Style::make(sf.file.set, sf.file, player, false);
        CHECK(style != nullptr);
        ksm::Motion motion(style);
        ksm::Scratch scratch;
        CHECK(scratch.reserve(*style));
        std::vector<kop::Joint> pose = make_pose(player, style->rest_own(), 6);
        std::vector<kop::Joint> stepped_out(6), last_out(6);
        ksm::Frame fr{};
        fr.seconds = kDt;
        fr.pose = pose.data();
        fr.count = static_cast<uint32_t>(pose.size());
        for (int i = 0; i < 20; ++i) {
            fr.world.at[0] += 0.08;
            CHECK(motion.step(fr, stepped_out.data(), scratch));
        }
        motion.last(last_out.data());
        CHECK(std::memcmp(stepped_out.data(), last_out.data(), 6 * sizeof(kop::Joint)) == 0);
        CHECK(std::memcmp(last_out.data(), style->rest_own(), 6 * sizeof(kop::Joint)) != 0);

        generous.forget(1);
        CHECK(generous.tracked_count() == 1);
        generous.clear();
        CHECK(generous.tracked_count() == 0);
    }
}

// 9. Wind velocity helper and player_rest store.
void test_wind_and_player_rest() {
    float out[3] = {1, 2, 3};
    const float good[3] = {0.6f, 0.0f, 0.8f};
    CHECK(ksm::world_wind(good, out));
    CHECK(std::fabs(out[0] - 2.4f) < 1e-5f && std::fabs(out[1]) < 1e-5f && std::fabs(out[2] - 3.2f) < 1e-5f);

    const float unnorm[3] = {1.5f, 0.0f, 0.0f};
    CHECK(ksm::world_wind(unnorm, out));
    CHECK(std::fabs(out[0] - 4.0f) < 1e-5f);

    const float too_short[3] = {0.1f, 0.0f, 0.0f};
    CHECK(!ksm::world_wind(too_short, out) && out[0] == 0.0f && out[1] == 0.0f && out[2] == 0.0f);
    const float too_long[3] = {3.0f, 0.0f, 0.0f};
    CHECK(!ksm::world_wind(too_long, out) && out[0] == 0.0f);
    const float nan_dir[3] = {std::numeric_limits<float>::quiet_NaN(), 1.0f, 0.0f};
    CHECK(!ksm::world_wind(nan_dir, out) && out[0] == 0.0f);
    CHECK(!ksm::world_wind(nullptr, out));

    // Confirm world_wind blows a hanging strand downwind (+X).
    const ksm::PlayerRest player = make_player_rest();
    SyntheticFile sf;
    sf.add_strand(17, 10, {0.0f, 0.06f, -0.10f}, {0.0f, -0.04f, 0.0f}, 0);
    auto style = ksm::Style::make(sf.file.set, sf.file, player, false);
    CHECK(style != nullptr);
    ksm::Motion motion(style);
    ksm::Scratch scratch;
    CHECK(scratch.reserve(*style));
    std::vector<kop::Joint> pose = make_pose(player, style->rest_own(), 10);
    std::vector<kop::Joint> out_j(10);
    ksm::Frame frame{};
    frame.seconds = 1.0 / 60.0;
    frame.pose = pose.data();
    frame.count = static_cast<uint32_t>(pose.size());
    const float dir_x[3] = {1.0f, 0.0f, 0.0f};
    CHECK(ksm::world_wind(dir_x, frame.wind));
    for (int i = 0; i < 120; ++i) CHECK(motion.step(frame, out_j.data(), scratch));
    std::vector<kop::Joint> solved = make_pose(player, out_j.data(), 10);
    const auto fk = fk_model(player.parents, sf.file.set.parents, solved.data(), static_cast<uint32_t>(solved.size()));
    CHECK(fk[ksm::kGameJoints + 9].p.x > 0.0005f);

    // Player rest store.
    ksm::clear_player_rest();
    ksm::PlayerRest read{};
    CHECK(!ksm::player_rest(&read));
    CHECK(ksm::set_player_rest(player));
    CHECK(ksm::player_rest(&read) && read.parents[0] == 0xffffu && read.parents[17] == 16u);
    ksm::clear_player_rest();
    CHECK(!ksm::player_rest(&read));
}

// 10. Multi-threaded TSan test: shared immutable Style, per-thread Scratch and Motion, concurrent player_rest.
void test_threads() {
    const ksm::PlayerRest player = make_player_rest();
    SyntheticFile sf;
    for (int i = 0; i < 6; ++i)
        sf.add_strand(17, 8, {0.015f * (i - 3), 0.07f, -0.10f}, {0.0f, -0.045f, -0.005f}, kst::kAllBodyShapes,
                      kst::kSupportBodyShape, 9, {0.0f, 0.0f, -1.0f});
    auto style = ksm::Style::make(sf.file.set, sf.file, player, false);
    CHECK(style != nullptr);
    if (!style) return;

    const uint32_t own = style->own_joints();
    std::atomic<int> failures{0};
    std::atomic<bool> stop_rest{false};

    std::thread rest_writer([&] {
        for (int i = 0; i < 400 && !stop_rest.load(std::memory_order_relaxed); ++i) {
            if (!ksm::set_player_rest(player)) failures.fetch_add(1);
        }
    });

    std::vector<std::thread> workers;
    for (int tid = 0; tid < 4; ++tid) {
        workers.emplace_back([&, tid] {
            ksm::Scratch scratch;
            if (!scratch.reserve(*style)) {
                failures.fetch_add(1);
                return;
            }
            ksm::Motion m1(style), m2(style);
            std::vector<kop::Joint> pose = make_pose(player, style->rest_own(), own);
            std::vector<kop::Joint> out(own);
            ksm::Frame frame{};
            frame.seconds = 1.0 / 60.0;
            frame.pose = pose.data();
            frame.count = static_cast<uint32_t>(pose.size());
            frame.wind[0] = 3.0f;

            for (int f = 0; f < 120; ++f) {
                frame.world.at[0] = 0.08 * std::sin(0.1 * (f + tid));
                frame.world.at[2] = 0.05 * f;
                if (!m1.step(frame, out.data(), scratch)) failures.fetch_add(1);
                if (!m2.step(frame, out.data(), scratch)) failures.fetch_add(1);
                ksm::PlayerRest r{};
                (void)ksm::player_rest(&r);
            }
        });
    }
    for (auto& w : workers) w.join();
    stop_rest.store(true, std::memory_order_relaxed);
    rest_writer.join();
    ksm::clear_player_rest();
    CHECK(failures.load() == 0);
}

// 11. Benchmark: one 19 x 8 head with all 14 body shapes, wind, walking + turning head.
void run_benchmark() {
    const ksm::PlayerRest player = make_player_rest();
    SyntheticFile sf;
    for (int i = 0; i < 19; ++i) {
        auto& st = sf.add_strand(17, 8, {0.013f * (i - 9), 0.10f, -0.07f}, {0.0f, -0.048f, -0.009f},
                                 kst::kAllBodyShapes, kst::kSupportBodyShape, 9, {0.0f, 0.0f, -1.0f});
        st.settings.cohesion = {0.23f, 0.23f, 0.23f};
        st.settings.axis_response = {11.4f, 1.0f, 2.8f};
        st.settings.lift = 0.64f;
    }
    const char* why = nullptr;
    auto style = ksm::Style::make(sf.file.set, sf.file, player, false, &why);
    if (!style) {
        std::fprintf(stderr, "benchmark Style::make failed: %s\n", why ? why : "null");
        std::exit(1);
    }
    ksm::Motion motion(style);
    ksm::Scratch scratch;
    if (!motion.valid() || !scratch.reserve(*style)) {
        std::fprintf(stderr, "benchmark Motion/Scratch init failed\n");
        std::exit(1);
    }

    const uint32_t own = style->own_joints();
    std::vector<kop::Joint> pose = make_pose(player, style->rest_own(), own);
    std::vector<kop::Joint> out(own);

    ksm::Frame frame{};
    frame.seconds = 1.0 / 60.0;
    frame.pose = pose.data();
    frame.count = static_cast<uint32_t>(pose.size());
    const float breeze[3] = {0.95f, 0.0f, 0.31f};
    ksm::world_wind(breeze, frame.wind);

    constexpr int kWarmup = 1000;
    constexpr int kSamples = 8000;
    std::vector<double> us(kSamples);
    double sum = 0.0;
    using Clock = std::chrono::steady_clock;

    for (int i = -kWarmup; i < kSamples; ++i) {
        const float t = static_cast<float>(i) / 60.0f;
        frame.world.at[0] = 0.04 * std::sin(9.0 * t);
        frame.world.at[1] = 0.02 * std::sin(18.0 * t);
        frame.world.at[2] = 5.35 * t;
        const Quat head = qaxis(0, 1, 0, static_cast<float>(12.6 * std::sin(8.0 * t)));
        pose[17] = make_joint({player.bind[17].place[0], player.bind[17].place[1], player.bind[17].place[2]}, head);
        const auto t0 = Clock::now();
        const bool ok = motion.step(frame, out.data(), scratch);
        const auto t1 = Clock::now();
        if (!ok) {
            std::fprintf(stderr, "benchmark step failed at %d\n", i);
            std::exit(1);
        }
        if (i >= 0) {
            const double dt_us = std::chrono::duration<double, std::micro>(t1 - t0).count();
            us[i] = dt_us;
            sum += dt_us;
        }
    }
    std::sort(us.begin(), us.end());
    std::printf("BENCH 19x8 (14 body shapes): state=%zu B, scratch=%zu B, median=%.2f us, mean=%.2f us, p99=%.2f us\n",
                style->state_bytes(), style->workspace_bytes(), us[kSamples / 2], sum / kSamples,
                us[static_cast<size_t>(kSamples * 99 / 100)]);
}

// Dependent strand anchored on an own bone of a carrier whose rest is bent away from bind
// (verifies strand_pose.h's settled-anchor fix, both with and without cohesion).
void test_dependent_strand_on_bent_carrier() {
    const ksm::PlayerRest player = make_player_rest();
    for (bool with_cohesion : {false, true}) {
        SyntheticFile sf;
        sf.add_strand(17, 3, {0.0f, -0.08f, 0.0f}, {0.0f, -0.08f, 0.0f}, 0);   // 102..104
        sf.add_strand(103, 2, {0.0f, -0.08f, 0.0f}, {0.0f, -0.08f, 0.0f}, 0);  // 105..106 on 103
        if (with_cohesion) {
            sf.file.bodies[0].strands[0].settings.cohesion = {0.25f, 0.25f, 0.25f};
            sf.file.bodies[0].strands[1].settings.cohesion = {0.25f, 0.25f, 0.25f};
        }
        sf.file.bodies[0].rest[0] = make_joint({0.0f, -0.08f, 0.0f}, qaxis(1, 0, 0, 44.0f));
        sf.file.set.rest = sf.file.bodies[0].rest;
        const char* why = nullptr;
        auto style = ksm::Style::make(sf.file.set, sf.file, player, false, &why);
        CHECK(style != nullptr);
        if (!style) continue;

        ksm::Motion motion(style);
        ksm::Scratch scratch;
        CHECK(motion.valid() && scratch.reserve(*style));
        const uint32_t own = style->own_joints();
        std::vector<kop::Joint> pose = make_pose(player, style->rest_own(), own);
        std::vector<kop::Joint> out(own);
        const auto rest_fk = fk_model(player.parents, sf.file.set.parents, pose.data(), static_cast<uint32_t>(pose.size()));
        ksm::Frame frame{};
        frame.seconds = 1.0 / 60.0;
        frame.pose = pose.data();
        frame.count = static_cast<uint32_t>(pose.size());
        float max_err = 0.0f;
        uint32_t worst_joint = 0;
        for (int f = 0; f < 180; ++f) {
            CHECK(motion.step(frame, out.data(), scratch));
            std::vector<kop::Joint> solved = make_pose(player, out.data(), own);
            const auto fk = fk_model(player.parents, sf.file.set.parents, solved.data(), static_cast<uint32_t>(solved.size()));
            for (uint32_t i = 0; i < own; ++i) {
                const float err = vlen(fk[ksm::kGameJoints + i].p - rest_fk[ksm::kGameJoints + i].p);
                if (err > max_err) {
                    max_err = err;
                    worst_joint = ksm::kGameJoints + i;
                }
            }
        }
        std::printf("  dependent-on-bent-carrier (44 deg, cohesion=%d): max_rest_err=%.6f mm (j%u)\n",
                    with_cohesion ? 1 : 0, max_err * 1000.0f, worst_joint);
        std::fflush(stdout);
        CHECK(max_err < 1.0e-5f);

        // Walking moves the dependent tip and preserves every link length.
        float max_tip_move = 0.0f;
        float max_len_err = 0.0f;
        for (int f = 1; f <= 60; ++f) {
            const double t = f / 60.0;
            frame.world.at[0] = 0.15 * std::sin(5.0 * t);
            frame.world.at[2] = 3.5 * t;
            CHECK(motion.step(frame, out.data(), scratch));
            std::vector<kop::Joint> solved = make_pose(player, out.data(), own);
            const auto fk = fk_model(player.parents, sf.file.set.parents, solved.data(), static_cast<uint32_t>(solved.size()));
            max_tip_move = std::max(max_tip_move, vlen(fk[106].p - rest_fk[106].p));
            for (uint32_t i = 0; i < own; ++i) {
                const uint32_t j = ksm::kGameJoints + i;
                const uint16_t p = sf.file.set.parents[i];
                if (p < ksm::kGameJoints) continue;
                max_len_err = std::max(max_len_err, std::fabs(vlen(fk[j].p - fk[p].p) - vlen(rest_fk[j].p - rest_fk[p].p)));
            }
        }
        CHECK(max_tip_move > 0.005f && max_len_err < 1.0e-5f);
    }
}

// Plain hair hanging from the head beside a bent braid, with a capsule collider attached to one of the braid's own
// bones (rest bent and scaled differently from bind). Verifies the second core repair: < 0.01 mm at rest (was up to
// 56.8 mm when the capsule stayed in bind space).
void test_capsule_on_bent_braid_bone() {
    const ksm::PlayerRest player = make_player_rest();
    for (bool with_support : {false, true}) {
        SyntheticFile sf;
        // Strand 0: braid on j17_Head (bones 102..105), straight in bind, bent 44 deg back + widened in rest.
        sf.add_strand(17, 4, {0.0f, 0.04f, -0.09f}, {0.0f, -0.08f, 0.0f}, 0);
        // Strand 1: plain hair on j17_Head (bones 106..109) beside/behind the braid, colliding with capsule 0.
        auto& hair = sf.add_strand(17, 4, {0.0f, 0.04f, -0.14f}, {0.0f, -0.08f, 0.0f}, 0,
                                   with_support ? kst::kSupportOwnCollider : kst::kSupportNone, 0,
                                   with_support ? kst::Vec3{0.0f, 0.0f, -1.0f} : kst::Vec3{});
        hair.collider_mask = 1u;

        // Custom capsule on braid bone 103 in bind space (player j17 = (0, 1.66, -0.02); 102 = (0, 1.70, -0.11);
        // 103 = (0, 1.62, -0.11)).
        const auto bind_fk = [&]() {
            std::vector<kop::Joint> p = make_pose(player, sf.file.bind.data(), sf.file.own());
            return fk_model(player.parents, sf.file.set.parents, p.data(), static_cast<uint32_t>(p.size()));
        }();
        const Vec3 b103 = bind_fk[103].p;
        sf.file.bodies[0].colliders.push_back(
            kst::Collider{103, 103, {b103.x - 0.05f, b103.y, b103.z}, {b103.x + 0.05f, b103.y, b103.z}, 0.052f});

        // Bend braid 44 degrees away from bind and scale bone 103 width by 1.3 in rest.
        sf.file.bodies[0].rest[0] = make_joint({0.0f, 0.04f, -0.09f}, qaxis(1, 0, 0, 44.0f));
        sf.file.bodies[0].rest[1] = make_joint({0.0f, -0.08f, 0.0f}, {}, {1.3f, 1.0f, 1.3f});
        sf.file.set.rest = sf.file.bodies[0].rest;

        const char* why = nullptr;
        auto style = ksm::Style::make(sf.file.set, sf.file, player, false, &why);
        if (!style) std::fprintf(stderr, "braid-capsule Style::make failed: %s\n", why ? why : "null");
        CHECK(style != nullptr);
        if (!style) continue;

        ksm::Motion motion(style);
        ksm::Scratch scratch;
        CHECK(motion.valid() && scratch.reserve(*style));
        const uint32_t own = style->own_joints();
        std::vector<kop::Joint> pose = make_pose(player, style->rest_own(), own);
        std::vector<kop::Joint> out(own);
        const auto rest_fk = fk_model(player.parents, sf.file.set.parents, pose.data(), static_cast<uint32_t>(pose.size()));

        ksm::Frame frame{};
        frame.seconds = 1.0 / 60.0;
        frame.pose = pose.data();
        frame.count = static_cast<uint32_t>(pose.size());

        float max_err = 0.0f;
        uint32_t worst_joint = 0;
        for (int f = 0; f < 180; ++f) {
            CHECK(motion.step(frame, out.data(), scratch));
            std::vector<kop::Joint> solved = make_pose(player, out.data(), own);
            const auto fk = fk_model(player.parents, sf.file.set.parents, solved.data(), static_cast<uint32_t>(solved.size()));
            for (uint32_t i = 0; i < own; ++i) {
                const float err = vlen(fk[ksm::kGameJoints + i].p - rest_fk[ksm::kGameJoints + i].p);
                if (err > max_err) {
                    max_err = err;
                    worst_joint = ksm::kGameJoints + i;
                }
            }
        }
        std::printf("  capsule-on-bent-braid (44 deg, support=%d): max_rest_err=%.6f mm (j%u)\n",
                    with_support ? 1 : 0, max_err * 1000.0f, worst_joint);
        std::fflush(stdout);
        CHECK(max_err < 1.0e-5f);  // < 0.01 mm

        // Walking and turning moves the hair beside the braid and preserves every link length.
        float max_tip_move = 0.0f;
        float max_len_err = 0.0f;
        for (int f = 1; f <= 60; ++f) {
            const double t = f / 60.0;
            frame.world.at[0] = 0.12 * std::sin(5.0 * t);
            frame.world.at[2] = 3.0 * t;
            const Quat yaw = qaxis(0, 1, 0, static_cast<float>(24.0 * std::sin(6.0 * t)));
            pose[17] = make_joint({player.bind[17].place[0], player.bind[17].place[1], player.bind[17].place[2]}, yaw);
            CHECK(motion.step(frame, out.data(), scratch));
            std::vector<kop::Joint> solved = make_pose(player, out.data(), own);
            const auto fk = fk_model(player.parents, sf.file.set.parents, solved.data(), static_cast<uint32_t>(solved.size()));
            max_tip_move = std::max(max_tip_move, vlen(fk[109].p - rest_fk[109].p));
            for (uint32_t i = 0; i < own; ++i) {
                const uint32_t j = ksm::kGameJoints + i;
                const uint16_t p = sf.file.set.parents[i];
                if (p < ksm::kGameJoints) continue;
                max_len_err = std::max(max_len_err, std::fabs(vlen(fk[j].p - fk[p].p) - vlen(rest_fk[j].p - rest_fk[p].p)));
            }
        }
        CHECK(max_tip_move > 0.005f && max_len_err < 1.0e-5f);
    }
}

// New configure() behaviour: a collider capsule whose rest-scaled radius is >= 10 m passes check() but is refused
// by configure() with verdict "rest". Style::make must return nullptr and pass the reason through *why so the caller
// logs it once and keeps the REST model.
void test_oversized_rest_scaled_capsule_refusal() {
    const ksm::PlayerRest player = make_player_rest();
    auto build_case = [&](float rest_scale, float bind_radius) {
        SyntheticFile sf;
        // Strand 0 (braid): bones 102..103. Scaling tip bone 103 in rest keeps link 102->103 length unchanged.
        sf.add_strand(17, 2, {0.0f, 0.04f, -0.09f}, {0.0f, -0.08f, 0.0f}, 0);
        // Strand 1 (hair): bones 104..106, uses collider 0 on braid bone 103.
        auto& hair = sf.add_strand(17, 3, {0.0f, 0.04f, -0.15f}, {0.0f, -0.08f, 0.0f}, 0);
        hair.collider_mask = 1u;

        std::vector<kop::Joint> bind_pose = make_pose(player, sf.file.bind.data(), sf.file.own());
        const auto bind_fk = fk_model(player.parents, sf.file.set.parents, bind_pose.data(),
                                      static_cast<uint32_t>(bind_pose.size()));
        const Vec3 b103 = bind_fk[103].p;
        sf.file.bodies[0].colliders.push_back(
            kst::Collider{103, 103, {b103.x - 0.05f, b103.y, b103.z}, {b103.x + 0.05f, b103.y, b103.z}, bind_radius});

        sf.file.bodies[0].rest[1] = make_joint({0.0f, -0.08f, 0.0f}, {}, {rest_scale, rest_scale, rest_scale});
        sf.file.set.rest = sf.file.bodies[0].rest;
        return sf;
    };

    // Exact threshold (0.50 m * 20 = 10.0 m) and above (0.50 m * 25 = 12.5 m): refused by configure() ("rest").
    for (float scale : {20.0f, 25.0f}) {
        SyntheticFile sf = build_case(scale, 0.50f);
        const char* why = nullptr;
        auto style = ksm::Style::make(sf.file.set, sf.file, player, false, &why);
        CHECK(style == nullptr);
        CHECK(why != nullptr && why[0] != '\0');
        if (why) {
            CHECK(std::strstr(why, "rest") != nullptr);
            CHECK(std::strstr(why, "10 m") != nullptr);
            std::printf("  rest-scaled capsule refusal (scale=%.1f, r=%.1f m): why=\"%s\"\n", scale, 0.50f * scale, why);
            std::fflush(stdout);
        }
        // Caller keeps REST model when Style::make returns nullptr; Motion(nullptr) is invalid and refuses stepping.
        ksm::Motion motion(style);
        CHECK(!motion.valid());
        ksm::Scratch scratch;
        std::vector<kop::Joint> pose = make_pose(player, sf.file.bodies[0].rest.data(), sf.file.own());
        std::vector<kop::Joint> out = sf.file.bodies[0].rest;
        ksm::Frame frame{};
        frame.seconds = 1.0 / 60.0;
        frame.pose = pose.data();
        frame.count = static_cast<uint32_t>(pose.size());
        CHECK(!motion.step(frame, out.data(), scratch));
        CHECK(std::memcmp(out.data(), sf.file.bodies[0].rest.data(), sf.file.own() * sizeof(kop::Joint)) == 0);
    }

    // Just below the 10 m threshold (0.50 m * 19 = 9.5 m): accepted and stays at rest within 0.01 mm.
    {
        SyntheticFile sf = build_case(19.0f, 0.50f);
        const char* why = nullptr;
        auto style = ksm::Style::make(sf.file.set, sf.file, player, false, &why);
        CHECK(style != nullptr && why == nullptr);
        if (style) {
            ksm::Motion motion(style);
            ksm::Scratch scratch;
            CHECK(motion.valid() && scratch.reserve(*style));
            const uint32_t own = style->own_joints();
            std::vector<kop::Joint> pose = make_pose(player, style->rest_own(), own);
            std::vector<kop::Joint> out(own);
            const auto rest_fk = fk_model(player.parents, sf.file.set.parents, pose.data(), static_cast<uint32_t>(pose.size()));
            ksm::Frame frame{};
            frame.seconds = 1.0 / 60.0;
            frame.pose = pose.data();
            frame.count = static_cast<uint32_t>(pose.size());
            float max_err = 0.0f;
            for (int f = 0; f < 60; ++f) {
                CHECK(motion.step(frame, out.data(), scratch));
                std::vector<kop::Joint> solved = make_pose(player, out.data(), own);
                const auto fk = fk_model(player.parents, sf.file.set.parents, solved.data(), static_cast<uint32_t>(solved.size()));
                for (uint32_t i = 0; i < own; ++i)
                    max_err = std::max(max_err, vlen(fk[ksm::kGameJoints + i].p - rest_fk[ksm::kGameJoints + i].p));
            }
            CHECK(max_err < 1.0e-5f);
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--threads-only") == 0) {
        test_threads();
        if (g_fail) {
            std::fprintf(stderr, "strand_motion_test (--threads-only): FAIL (%d failures)\n", g_fail);
            return 1;
        }
        std::printf("strand_motion_test (--threads-only): PASS (%d checks)\n", g_checks);
        return 0;
    }
    if (argc >= 2 && std::strcmp(argv[1], "--bench") == 0) {
        run_benchmark();
        return 0;
    }

    if (argc >= 2 && argv[1][0] != '\0') test_third_party_checksums(argv[1]);
    for (int i = 2; i < argc; ++i)
        if (argv[i][0] != '\0') test_cooked_kbones(argv[i]);
    test_bent_rest_and_two_bodies();
    test_dependent_strand_on_bent_carrier();
    test_capsule_on_bent_braid_bone();
    test_oversized_rest_scaled_capsule_refusal();
    test_gaps_teleports_mount_and_figure();
    test_frame_rate_convergence();
    test_body_shapes_and_scaling();
    test_limits_and_refusals();
    test_budget();
    test_wind_and_player_rest();

    if (g_fail) {
        std::fprintf(stderr, "strand_motion_test: FAIL (%d failures / %d checks)\n", g_fail, g_checks);
        return 1;
    }
    std::printf("strand_motion_test: PASS (%d checks)\n", g_checks);
    return 0;
}
