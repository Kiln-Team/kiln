// SPDX-License-Identifier: MIT
// kiln.camera: a view that was drawn once and has to move along with a target from then on. A blend starts from such a
// view. Kept as a place in the world it falls behind a target that moves (by up to 0.26 * speed * blend: 7.8 m at
// 30 m/s and 1 s) and then rushes after it; kept beside its target it only does what the blend says.
//
// Only the target's position counts, never its rotation: the view must not swing when the target leans or turns. The
// player's own view does count where one of theirs is blended into another one of theirs (Orbit).
#ifndef KILN_CAMERA_FOLLOW_HOLD_H
#define KILN_CAMERA_FOLLOW_HOLD_H

#include "sampler.h"
#include "timeline.h"

namespace kcam {

// The target a view stands beside, and where that target was when the view was drawn. entity 0: beside nobody.
struct Hold {
    uint32_t entity = 0;
    Vec3 at;
};

inline Vec3 sample_position(const Sample& s) { return {s.position[0], s.position[1], s.position[2]}; }
inline Hold hold_on(const Sample& s) { return Hold{s.entity, sample_position(s)}; }

// Moves `view` as far as its target has moved since `hold` was taken. Without a usable sample of that target (null, or
// somebody else's) the view stays where it is.
inline void carry(View* view, Hold* hold, const Sample* target) {
    if (!target || !hold->entity || target->entity != hold->entity) return;
    const Vec3 now = sample_position(*target);
    view->position = view->position + (now - hold->at);
    hold->at = now;
}

// How a view stands that the player turns round a point: `arm` from that point, as they look at `look`.
struct Orbit {
    Vec3 arm;
    Quat look;
};

// The view goes along as the player turns theirs to `look`: what is left of a blend is its numbers alone.
inline void go_round(View* view, Orbit* orbit, const Quat& look) {
    const Quat& was = orbit->look;
    if (look.x == was.x && look.y == was.y && look.z == was.z && look.w == was.w) return;
    const Quat by = normalize(mul(look, Quat{-was.x, -was.y, -was.z, was.w}));
    const Vec3 arm = rotate(by, orbit->arm);
    view->position = view->position + (arm - orbit->arm);
    view->rotation = normalize(mul(by, view->rotation));
    *orbit = {arm, look};
}

}  // namespace kcam
#endif
