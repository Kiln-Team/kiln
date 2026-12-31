// SPDX-License-Identifier: MIT
// The camera of the frame that is being drawn (kiln#528).
//
// The game's scene draw writes the view state's matrices as its last act. Every stage of a model lies inside that draw, so
// there the state still holds the matrices of the frame before, and a model drawn with them trails by one frame while the
// camera turns or moves. The draw's input holds this frame's camera all the time: the game makes its view matrix from it at
// the start and copies it into the state at the end (docs/re/client-upscale.md).
#pragma once
#include <cmath>
#include <numbers>
#include "../camera/photo_link.h"
#include "mesh_recorder.h"
#include "render_math.h"

namespace kui::mesh {
// `c` holds the state's matrices. The view becomes the one the game makes from `in` (its rotation turned round, one over the
// scale, the place in 32.32 metres). Of the projection only the lens' opening is brought up to date: the aspect, the planes
// and a cut of Kiln's in it stay as the game had them. False: `in` is no camera, and `c` stays as it was.
inline bool this_frame(const kphoto::View& in, Projection& c) {
    double length = 0;
    for (float q : in.rotation) length += double(q) * q;
    if (!(std::abs(length - 1) < 1e-3)) return false;
    for (float s : in.scale) if (!std::isfinite(s) || !(s > 0)) return false;
    Matrix view = Matrix::identity();
    for (unsigned axis = 0; axis < 3; ++axis) {  // the camera's right, up and forward in the world
        const double unit[3] = {axis == 0 ? 1. : 0., axis == 1 ? 1. : 0., axis == 2 ? 1. : 0.};
        double world[3], along = 0;
        krender::quat_rotate(in.rotation, unit, world);
        for (unsigned i = 0; i < 3; ++i) {
            world[i] /= in.scale[axis];
            view.v[i * 4 + axis] = float(world[i]);
            along += double(in.position[i]) / 4294967296.0 * world[i];
        }
        view.v[12 + axis] = float(-along);
    }
    if (!view.valid()) return false;
    c.view = view;
    auto& p = c.projection.v;
    if (!in.kind && p[11] == 1 && p[5] != 0 && in.fov > 0 && in.fov < std::numbers::pi_v<float>) {
        const float zoom = 1 / std::tan(in.fov / 2) / std::abs(p[5]);
        if (std::isfinite(zoom) && std::abs(zoom - 1) > 1e-5f) p[0] *= zoom, p[5] *= zoom;
    }
    return true;
}
}  // namespace kui::mesh
