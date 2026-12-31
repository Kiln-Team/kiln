// SPDX-License-Identifier: MIT
// Host unit tests for own_follow_core.h and the matrices of bones that follow the body (body_proportions_core.h, thicken), on
// a made-up player skeleton with random poses, bone sets, lengths and thicknesses.
//
// The law: a corner that hangs on a mod's bone that follows lands where it would land if it hung on the player's bone, with the
// mod's bones at rest and a length of 1 (on a round bone: a length equal to its thickness). So the skin has no seam.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

#include "bone_test_skeleton.h"
#include "own_follow_core.h"

namespace {

int g_fail = 0;
void check(bool ok, const char* msg) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_fail;
    }
}

constexpr uint32_t kN = kop::kGameJoints;

std::mt19937 g_random(33);
float between(float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(g_random); }
uint32_t below(uint32_t n) { return std::uniform_int_distribution<uint32_t>(0, n - 1)(g_random); }
kbc::Quat any_turn() {
    for (;;) {
        const kbc::Quat q{between(-1, 1), between(-1, 1), between(-1, 1), between(-1, 1)};
        const float n = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
        if (n > 0.1f && n < 1) return kbc::normalized(q);
    }
}
void turn(kop::Joint& j, const kbc::Quat& q) { j.turn[0] = q.x, j.turn[1] = q.y, j.turn[2] = q.z, j.turn[3] = q.w; }

struct Point {
    double x = 0, y = 0, z = 0;
};
double apart(const Point& a, const Point& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }

// A joint's matrix as the engine has it: three axis rows and the place.
struct Matrix {
    double m[4][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0, 0, 0}};
    Point of(const Point& p) const {
        return {p.x * m[0][0] + p.y * m[1][0] + p.z * m[2][0] + m[3][0], p.x * m[0][1] + p.y * m[1][1] + p.z * m[2][1] + m[3][1],
                p.x * m[0][2] + p.y * m[1][2] + p.z * m[2][2] + m[3][2]};
    }
};
Matrix local(const kop::Joint& j) {
    Matrix out;
    const kop::detail::Rows r = kop::detail::rows_of(j);
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) out.m[i][k] = r.m[i][k];
    for (int k = 0; k < 3; ++k) out.m[3][k] = j.place[k];
    return out;
}
Matrix operator*(const Matrix& child, const Matrix& parent) {
    Matrix out;
    for (int i = 0; i < 4; ++i)
        for (int k = 0; k < 3; ++k)
            out.m[i][k] = child.m[i][0] * parent.m[0][k] + child.m[i][1] * parent.m[1][k] + child.m[i][2] * parent.m[2][k] +
                          (i == 3 ? parent.m[3][k] : 0);
    return out;
}

// The player's skeleton in some pose, a bone set on it and the body's proportions.
struct Scene {
    skel::Body body;
    kbl::Sizes sizes;
    kop::Set set;
    std::vector<kop::Joint> own;  // as built: rest, or with a shape

    void own_bone(uint32_t parent, uint8_t flags) {
        set.parents.push_back(static_cast<uint16_t>(parent));
        set.swings.push_back(0);
        set.bone_flags.push_back(flags);
        kop::Joint j{{0, 0, 0, 1}, {between(-0.2f, 0.2f), between(-0.2f, 0.2f), between(-0.2f, 0.2f), 0}, {1, 1, 1, 0}};
        turn(j, any_turn());
        set.rest.push_back(j);
        own.push_back(j);
    }
    // The player's finished joints with the body's lengths, then the set's.
    std::vector<kop::Joint> pose(bool lengths = true) const {
        skel::Body b = body;
        if (lengths) kbl::apply_lengths(b.pose(), sizes, 1.f);
        std::vector<kop::Joint> out(kN);
        for (uint32_t j = 0; j < kN; ++j) {
            std::memcpy(out[j].turn, b.turns + j * 4, 16);
            std::memcpy(out[j].place, b.places + j * 4, 16);
            std::memcpy(out[j].size, b.sizes + j * 4, 16);
        }
        out.insert(out.end(), own.begin(), own.end());
        return out;
    }
    std::vector<Matrix> matrices(const std::vector<kop::Joint>& pose) const {
        std::vector<Matrix> out(pose.size());
        for (uint32_t j = 0; j < pose.size(); ++j) {
            const uint32_t up = j < kN ? body.parents[j] : set.parents[j - kN];
            out[j] = up < j ? local(pose[j]) * out[up] : local(pose[j]);
        }
        return out;
    }
    std::vector<Matrix> thickened(const std::vector<Matrix>& in) const {
        std::vector<float> m(in.size() * kbl::kMatrixFloats);
        for (size_t j = 0; j < in.size(); ++j)
            for (int r = 0; r < 4; ++r)
                for (int k = 0; k < 4; ++k) m[j * 16 + r * 4 + k] = k < 3 ? static_cast<float>(in[j].m[r][k]) : r == 3 ? 1.f : 0.f;
        kbl::Thickness t;
        if (kbl::thickness_of(sizes, static_cast<uint32_t>(in.size()), set.parents.data(), t, set.flags())) kbl::thicken(m.data(), t);
        std::vector<Matrix> out(in.size());
        for (size_t j = 0; j < in.size(); ++j)
            for (int r = 0; r < 4; ++r)
                for (int k = 0; k < 3; ++k) out[j].m[r][k] = m[j * 16 + r * 4 + k];
        return out;
    }
    // Own bone `i` put into the axes of the player's bone at the end of its chain, which is returned.
    uint32_t to_player_bone(uint32_t i, Matrix* out) const {
        *out = local(own[i]);
        uint32_t up = set.parents[i];
        for (; up >= kN; up = set.parents[up - kN]) *out = *out * local(own[up - kN]);
        return up;
    }
};

// Factors for every bone. `plain`: as the law wants them, a length of 1 and on a round bone one equal to its thickness.
void any_sizes(Scene& s, bool plain) {
    for (uint32_t j = 1; j < kN; ++j) {
        const float t = between(0.4f, 2.5f);
        s.sizes.set(j, !plain ? between(0.4f, 2.5f) : kbl::round_joint(j) ? t : 1.f, t);
    }
}
void any_pose(Scene& s) {
    for (uint32_t j = 1; j < kN; ++j) s.body.turn(j, any_turn());
}
void any_shape(Scene& s) {
    for (kop::Joint& j : s.own) {
        const kbc::Quat q = any_turn();
        kbc::Value v;
        v.channels = kbc::kTurn | kbc::kPlace | kbc::kSize;
        v.turn = q, v.place = {between(-0.1f, 0.1f), between(-0.1f, 0.1f), between(-0.1f, 0.1f)};
        v.size = {between(0.4f, 2.f), between(0.4f, 2.f), between(0.4f, 2.f)};
        kbc::turn_by_code(j.turn, j.place, j.size, v, false, 1.f);
    }
}

// Where the law puts a corner of own bone `i`: on the unscaled body it sits at `p` in the axes of the player's bone, which then
// grows by its thickness.
double off_the_law(const Scene& s, const std::vector<Matrix>& drawn, const std::vector<Matrix>& game, uint32_t i, const Point& corner) {
    Matrix to_player;
    const uint32_t p = s.to_player_bone(i, &to_player);
    const uint32_t a = kbl::in_head(p) ? kbl::kHead : p;
    Point at = to_player.of(corner);
    const float t = s.sizes.thickness[a];
    at = {kbl::round_joint(a) ? at.x * t : at.x, at.y * t, at.z * t};
    return apart(drawn[kN + i].of(corner), game[p].of(at));
}

void the_law() {
    double worst = 0, worst_shaped = 0;
    for (int round = 0; round < 400; ++round) {
        Scene s;
        any_pose(s);
        any_sizes(s, true);
        const uint32_t bones = 1 + below(24);
        for (uint32_t i = 0; i < bones; ++i) {
            // deep chains as well as many roots; the head, a face bone, a shoulder and a plain bone in every round
            static constexpr uint32_t kRoots[] = {17, 25, 39, 69, 15, 1, 3, 41, 73};
            const bool root = i == 0 || below(4) == 0;
            s.own_bone(root ? (below(3) ? kRoots[below(9)] : 1 + below(kN - 1)) : kN + (below(3) ? i - 1 : below(i)), kop::kFollows);
        }
        for (const bool shaped : {false, true}) {
            if (shaped) any_shape(s);
            std::vector<kop::Joint> pose = s.pose();
            const std::vector<Matrix> game = s.matrices(pose);
            kop::follow_places(s.set, nullptr, s.sizes, s.body.parents, pose);
            const std::vector<Matrix> drawn = s.thickened(s.matrices(pose));
            for (uint32_t i = 0; i < bones; ++i)
                for (int n = 0; n < 4; ++n) {
                    const Point corner{between(-0.3f, 0.3f), between(-0.3f, 0.3f), between(-0.3f, 0.3f)};
                    double& w = shaped ? worst_shaped : worst;
                    w = std::max(w, off_the_law(s, drawn, game, i, corner));
                }
        }
    }
    std::printf("own_follow_test: the law holds to %.2g m at rest, %.2g m with a shape\n", worst, worst_shaped);
    check(worst < 1e-5, "a corner on a bone that follows lands where it would on the player's bone");
    check(worst_shaped < 1e-4, "with a shape: as if the adjusted part hung on the body before it was scaled");
}

// The same said with the player's own skin: one corner, once on the player's bone and once on the mod's.
void no_seam_with_the_skin() {
    double worst = 0;
    for (uint32_t p : {3u, 15u, 17u, 41u, 39u, 69u, 74u}) {
        for (int n = 0; n < 50; ++n) {
            Scene s;
            any_pose(s);
            any_sizes(s, true);
            s.own_bone(p, kop::kFollows);
            s.own_bone(kN, kop::kFollows);
            s.own_bone(kN + 1, kop::kFollows);
            std::vector<kop::Joint> pose = s.pose();
            kop::follow_places(s.set, nullptr, s.sizes, s.body.parents, pose);
            const std::vector<Matrix> drawn = s.thickened(s.matrices(pose));
            for (uint32_t i = 0; i < 3; ++i) {
                const Point corner{between(-0.3f, 0.3f), between(-0.3f, 0.3f), between(-0.3f, 0.3f)};
                Matrix to_player;
                s.to_player_bone(i, &to_player);
                worst = std::max(worst, apart(drawn[kN + i].of(corner), drawn[p].of(to_player.of(corner))));
            }
        }
    }
    check(worst < 1e-5, "the mod's corner and the skin's stay together, on thick and on round bones");
}

// Edge case: a scale of 1.5 with a thickness of 1.2 is 1.8 across the bone, never more, at any rest turn and depth.
void scale_and_thickness_once() {
    double worst = 0;
    for (int n = 0; n < 200; ++n) {
        Scene s;
        any_pose(s);
        const uint32_t p = n % 2 ? 41 : 17;
        s.sizes.set(p, 1.f, 1.2f);
        s.own_bone(p, kop::kFollows);
        if (n % 4 > 1) s.own_bone(kN, kop::kFollows);
        const uint32_t last = s.set.own() - 1;
        for (int k = 0; k < 3; ++k) s.own[last].size[k] = 1.5f;
        std::vector<kop::Joint> pose = s.pose();
        const std::vector<Matrix> game = s.matrices(pose);
        kop::follow_places(s.set, nullptr, s.sizes, s.body.parents, pose);
        const std::vector<Matrix> drawn = s.thickened(s.matrices(pose));
        // a step in the player bone's axes, in the own bone's, before and after
        Matrix to_player;
        s.to_player_bone(last, &to_player);
        for (int axis = 0; axis < 3; ++axis) {
            // the own bone's step that runs along `axis` of the player's bone: rows are square to each other here
            double step[3];
            for (int k = 0; k < 3; ++k) step[k] = to_player.m[k][axis] / 1.5;
            const Point from{0, 0, 0}, to{step[0], step[1], step[2]};
            const double grown = apart(drawn[kN + last].of(from), drawn[kN + last].of(to));
            const double want = axis == 0 && p != 17 ? 1.5 : 1.8;
            worst = std::max(worst, std::fabs(grown - want));
        }
        (void)game;
    }
    check(worst < 1e-4, "scale 1.5 with thickness 1.2: 1.8 across the player's bone, 1.5 along it, whatever the own bone's turn is");
}

// A part's place on a body with other lengths: where a player's bone at the same spot would be.
void places_as_the_players() {
    double worst = 0;
    for (int n = 0; n < 200; ++n) {
        Scene s;
        any_pose(s);
        any_sizes(s, false);
        for (uint32_t c : {4u, 12u, 16u, 25u, 20u, 31u, 41u, 72u, 45u, 40u}) {  // beside each of these
            s.own_bone(s.body.parents[c], kop::kFollows);
            std::memcpy(s.own.back().place, s.body.places + c * 4, 12);
        }
        std::vector<kop::Joint> pose = s.pose();
        kop::follow_places(s.set, nullptr, s.sizes, s.body.parents, pose);
        const std::vector<Matrix> m = s.matrices(pose);
        uint32_t i = 0;
        for (uint32_t c : {4u, 12u, 16u, 25u, 20u, 31u, 41u, 72u, 45u, 40u}) worst = std::max(worst, apart(m[kN + i++].of({}), m[c].of({})));
    }
    check(worst < 1e-5, "lengths and thickness move a following bone as they move the player's bone beside it, on the face too");
    // The player skeleton isn't known yet: along the face bone's own axes, the same for a head that only grows.
    Scene s;
    any_pose(s);
    s.sizes.set(17, 1.4f, 1.4f);
    s.own_bone(25, kop::kFollows);
    std::vector<kop::Joint> known = s.pose(), unknown = known;
    kop::follow_places(s.set, nullptr, s.sizes, s.body.parents, known);
    kop::follow_places(s.set, nullptr, s.sizes, nullptr, unknown);
    for (int k = 0; k < 3; ++k) check(std::fabs(known[kN].place[k] - unknown[kN].place[k]) < 1e-6f, "without the player's parents: the same on an even head");
}

// Whoever doesn't ask for it has the pose and the matrices of the versions before, bit for bit.
void not_following_is_as_before() {
    for (int n = 0; n < 100; ++n) {
        Scene s;
        any_pose(s);
        any_sizes(s, false);
        for (uint32_t i = 0; i < 12; ++i) s.own_bone(i % 4 ? kN + i - 1 : below(2) ? 17 + below(22) : 1 + below(kN - 1), n % 2 ? kop::kAdjustable : 0);
        if (n % 3 == 0) s.set.bone_flags.clear();  // a file without the block
        const std::vector<kop::Joint> was = s.pose();
        std::vector<kop::Joint> now = was;
        kop::follow_places(s.set, nullptr, s.sizes, s.body.parents, now);
        check(!std::memcmp(was.data(), now.data(), was.size() * sizeof(kop::Joint)), "no bone follows: the pose stays bit for bit");

        kbl::Thickness t;
        kbl::thickness_of(s.sizes, kN + 12, s.set.parents.data(), t, s.set.flags());
        std::vector<float> a((kN + 12) * 16), b;
        for (float& f : a) f = between(-2, 2);
        b = a;
        kbl::thicken(a.data(), t);
        // the rule before there was one to follow: a factor per row, the head's for what is below it
        bool head[kbl::kMaxJoints] = {};
        for (uint32_t j = 0; j < kN + 12; ++j) {
            head[j] = j < kN ? kbl::in_head(j) : head[s.set.parents[j - kN]];
            const float f = j < kN ? s.sizes.thickness[j] : head[j] ? s.sizes.thickness[kbl::kHead] : 1.f;
            for (uint32_t row = head[j] || (j < kN && kbl::round_joint(j)) ? 0 : 1; row < 3; ++row)
                for (uint32_t k = 0; k < 3; ++k) b[j * 16 + row * 4 + k] *= f;
        }
        check(!std::memcmp(a.data(), b.data(), a.size() * 4), "no bone follows: the matrices are thickened as before, bit for bit");
    }
    // and nothing at all without proportions
    Scene s;
    s.own_bone(41, kop::kFollows);
    const std::vector<kop::Joint> was = s.pose();
    std::vector<kop::Joint> now = was;
    kop::follow_places(s.set, nullptr, s.sizes, s.body.parents, now);
    check(!std::memcmp(was.data(), now.data(), was.size() * sizeof(kop::Joint)), "the game's own body: the pose stays bit for bit");
}

void exceptions_in_a_set() {
    Scene s;
    any_pose(s);
    s.sizes.set(41, 1.3f, 1.7f);
    s.own_bone(41, kop::kFollows);       // 0
    s.own_bone(kN, 0);                   // 1: a horn that doesn't
    s.own_bone(kN + 1, kop::kFollows);   // 2: on one that doesn't
    s.own_bone(kN, kop::kFollows);       // 3: a strand's first
    s.own_bone(kN + 3, kop::kFollows);   // 4: and its next
    const std::vector<uint8_t> inner{0, 0, 0, 0, 1};
    const std::vector<kop::Joint> was = s.pose();
    std::vector<kop::Joint> now = was;
    kop::follow_places(s.set, inner.data(), s.sizes, s.body.parents, now);
    const auto moved = [&](uint32_t i) { return std::memcmp(was[kN + i].place, now[kN + i].place, 12) != 0; };
    check(moved(0) && !moved(1) && !moved(2) && moved(3) && !moved(4),
          "a place moves only for a bone that follows on one that does; a strand's links keep their length");
    for (uint32_t i = 0; i < 5; ++i)
        check(!std::memcmp(was[kN + i].turn, now[kN + i].turn, 16) && !std::memcmp(was[kN + i].size, now[kN + i].size, 16), "turns and sizes stay");
    kbl::Thickness t;
    check(kbl::thickness_of(s.sizes, kN + 5, s.set.parents.data(), t, s.set.flags()), "there is a thickness");
    check(t.along[kN] == 41 && t.factor[kN] == 1.7f && t.factor[kN + 1] == 1.f && !t.along[kN + 1] && t.along[kN + 2] == 41,
          "each bone's own flag says whether it is thickened");
}

void nothing_breaks_it() {
    for (int n = 0; n < 2000; ++n) {
        Scene s;
        any_pose(s);
        any_sizes(s, false);
        for (uint32_t i = 0; i < 8; ++i) s.own_bone(i ? kN + below(i) : 41, kop::kFollows);
        for (kop::Joint& j : s.own)
            for (float& f : j.size)
                if (!below(4)) f = below(2) ? 0.f : between(-1e-6f, 1e-6f);
        if (!below(4))
            for (float& f : s.own[below(8)].turn) f = 0;
        std::vector<kop::Joint> pose = s.pose();
        kop::follow_places(s.set, nullptr, s.sizes, s.body.parents, pose);
        for (const kop::Joint& j : pose)
            for (float f : j.place) check(std::isfinite(f), "a bone shrunk to nothing makes no place that isn't a number");
        for (const Matrix& m : s.thickened(s.matrices(pose)))
            for (const auto& row : m.m)
                for (double f : row) check(std::isfinite(f), "and no matrix");
        if (g_fail) return;
    }
    // a pose of another length, and a player's bone with no size
    Scene s;
    s.own_bone(41, kop::kFollows);
    s.sizes.set(41, 1.f, 2.f);
    std::vector<kop::Joint> shorter(kN);
    kop::follow_places(s.set, nullptr, s.sizes, s.body.parents, shorter);
    float flat[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, zero[16] = {};
    kbl::thicken_along(flat, zero, 2.f);
    check(flat[0] == 1 && flat[5] == 1 && flat[10] == 1, "nothing is read off a bone with no size");
}

}  // namespace

int main() {
    the_law();
    no_seam_with_the_skin();
    scale_and_thickness_once();
    places_as_the_players();
    not_following_is_as_before();
    exceptions_in_a_set();
    nothing_breaks_it();
    if (!g_fail) std::printf("own_follow_test: PASS\n");
    return g_fail ? 1 : 0;
}
