// SPDX-License-Identifier: MIT
// gate: binder visuals (where a mod's bones that follow the body sit on a body of other proportions, the game-free part;
// strand_slots_core.h calls it with a pose it has built; tests/own_follow_test.cpp)
//
// Since 0.2.0-dev.33.46 (mod API 0.2.86). A body's lengths and thickness move the PLACES of the player's bones
// (body_proportions_core.h, apply_lengths) and thicken every bone's MATRIX. A mod's bone that follows gets both the way the
// body under it does: its place here, its matrix in kbl::thicken. A corner that hangs on such a bone then lies where it
// would lie if it hung on the player's bone (for a length of 1; on a round bone, a length equal to its thickness), so there is
// no seam between the two.
#pragma once
#include <cmath>
#include <cstdint>
#include <vector>

#include "body_proportions_core.h"
#include "own_pose_core.h"

namespace kop {

static_assert(kFollows == kbl::kOwnFollows, "one flag, read here and where the matrices are thickened");

namespace detail {

// The turn from joint `p`'s axes into the head's, for a bone of the head's block. False: its parents aren't known.
inline bool turn_to_head(const Joint* pose, const uint16_t* player_parents, uint32_t p, kbc::Quat* out) {
    kbc::Quat q{};
    while (p != kbl::kHead) {
        if (!player_parents || p >= kGameJoints || player_parents[p] >= p) return false;
        const float* t = pose[p].turn;
        q = kbc::mul(kbc::normalized({t[0], t[1], t[2], t[3]}), q);
        p = player_parents[p];
    }
    *out = q;
    return true;
}

}  // namespace detail

// Puts the bones of `set` that follow the body where a body of `sizes` has them. `pose`: the player's finished joints (their
// places have the lengths already), then the set's own after rest, clips, shape and turns by code. `inner`: one per own bone,
// not 0 for a strand's bones after its first, whose links keep their length; null: none. `player_parents`: the player
// skeleton's, or null: a bone on a face bone is then scaled along that bone's axes instead of the head's, which is the same
// unless the head's length and thickness differ. Turns and sizes stay as they are.
inline void follow_places(const Set& set, const uint8_t* inner, const kbl::Sizes& sizes, const uint16_t* player_parents,
                          std::vector<Joint>& pose) {
    if (set.bone_flags.size() != set.own() || pose.size() != kGameJoints + set.own() || !sizes.any()) return;
    uint8_t nearest[kbc::kMaxJoints] = {};              // of each own bone: the player's bone it hangs on; the head for its block
    std::array<detail::Rows, kMaxOwn> from_anchor;      // of each own bone: its turn and size from there
    for (uint32_t i = 0; i < set.own(); ++i) {
        Joint& j = pose[kGameJoints + i];
        const uint32_t up = set.parents[i];
        const bool moves = set.has(i, kFollows) && !(inner && inner[i]);
        const detail::Rows own = detail::rows_of(j);
        if (up < kGameJoints) {
            nearest[i] = static_cast<uint8_t>(kbl::in_head(up) ? kbl::kHead : up);
            from_anchor[i] = own;
            if (!moves) continue;
            const float length = sizes.length[nearest[i]], thick = sizes.thickness[nearest[i]];
            if (length == 1.f && thick == 1.f) continue;
            kbc::Quat to_head{};
            // the head is one block: what is below it is scaled in the head's own axes, as the player's face bones are
            const bool turned = up != nearest[i] && detail::turn_to_head(pose.data(), player_parents, up, &to_head);
            kbc::Vec3 at{j.place[0], j.place[1], j.place[2]};
            if (turned) at = kbl::rotate(to_head, at);
            at = {at.x * length, at.y * thick, at.z * thick};
            if (turned) at = kbl::rotate(kbl::conj(to_head), at);
            j.place[0] = at.x, j.place[1] = at.y, j.place[2] = at.z;
            continue;
        }
        const uint32_t u = up - kGameJoints;
        nearest[i] = nearest[u];
        const detail::Rows& n = from_anchor[u];
        from_anchor[i] = own * n;
        if (!moves || !set.has(u, kFollows)) continue;
        const double t = sizes.thickness[nearest[i]];
        if (t == 1.0) continue;
        if (kbl::round_joint(nearest[i])) {
            for (int k = 0; k < 3; ++k) j.place[k] = static_cast<float>(j.place[k] * t);
            continue;
        }
        // place x N x T x N^-1 with T = (1, t, t): grown by t, but for the part along the player's bone
        const double w[3] = {n.m[1][1] * n.m[2][2] - n.m[1][2] * n.m[2][1], n.m[0][2] * n.m[2][1] - n.m[0][1] * n.m[2][2],
                             n.m[0][1] * n.m[1][2] - n.m[0][2] * n.m[1][1]};  // the first row of N^-1, times N's volume
        const double volume = n.m[0][0] * w[0] + n.m[1][0] * w[1] + n.m[2][0] * w[2];
        if (!(std::fabs(volume) > 1e-30) || !std::isfinite(volume)) continue;  // a parent with no size: nothing below it is drawn
        const double along = (1.0 - t) * (j.place[0] * n.m[0][0] + j.place[1] * n.m[1][0] + j.place[2] * n.m[2][0]) / volume;
        for (int k = 0; k < 3; ++k) j.place[k] = static_cast<float>(t * j.place[k] + along * w[k]);
    }
}

}  // namespace kop
