// SPDX-License-Identifier: MIT
// The camera of the frame that is being drawn (kiln#528).
//
// The game's scene draw writes the view state's matrices as its last act. Every stage of a model lies inside that draw, so
// there the state still holds the matrices of the frame before, and a model drawn with them trails by one frame while the
// camera turns or moves. The draw's input holds this frame's camera all the time: the game makes its view matrix from it at
// the start and copies it into the state at the end (docs/re/client-upscale.md).
#pragma once
#include <algorithm>
#include <array>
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

// The frame's temporal offset: how far the game moves this frame's picture for its upscaler, in render pixels (x right,
// y down). SceneRender adds it to its projection for every draw of the scene and hands the pair to the upscaler at its
// end (docs/re/client-upscale.md). Zero: none.
struct Jitter {
    float x{}, y{};
};

// The game's pair as it keeps it: two floats and a byte. 0: the frame has no offset (the floats may be anything), 1: it has
// one, of at most a pixel. False: neither, so what was read is not that pair.
inline bool jitter_pair(const float (&at)[2], uint8_t there, Jitter& out) {
    out = {};
    if (!there) return true;
    if (there != 1 || !(std::abs(at[0]) <= 1) || !(std::abs(at[1]) <= 1)) return false;
    out = {at[0], at[1]};
    return true;
}

// The offset in a perspective whose w is the view's depth, as SceneRender puts it there: clip space moved by
// (2x / width, -2y / height). No offset leaves a projection without one.
inline void add_jitter(Projection& c, const Jitter& j, uint32_t width, uint32_t height) {
    // 0 - y: no offset must stay plus zero, so that cameras compare equal byte for byte.
    c.projection.v[8] = 2 * j.x / float(width);
    c.projection.v[9] = 0.f - 2 * j.y / float(height);
}

// Which offset a frame's early stages draw with. The game hands its pair on only at the end (PassRecord: BeforeAA), so a
// stage reads it where SceneRender keeps it, and BeforeAA proves that place: what was read against what the game hands on.
// A pair is used only once a frame of this session and upscaler setting has agreed, and never again for a setting where
// one differed by more than a hundredth of a pixel: a wrong offset makes a picture tremble, which is worse than none.
// After eight such settings the place is wrong, not a setting: none is used again until the game restarts.
// One for each drawer, on the render thread.
class JitterCheck {
public:
    // The world session and the game's upscaler predicate: the mode and the four enable bytes.
    struct Setting {
        uint32_t session{};
        uint8_t mode{};
        std::array<uint8_t, 4> enabled{};
        bool operator==(const Setting&) const = default;
    };
    // A pair, and whether it could be read.
    struct Read {
        bool ok{};
        Jitter pair{};
    };
    static constexpr float kTolerance = 0.01f;  // pixels
    // Call at every early stage of a frame that draws; `truth` at BeforeAA only. The first call of a frame reads, and
    // every call of that frame gets the same answer. `differs`: a pair of this setting differed for the first time.
    Jitter at(uint64_t frame, const Setting& s, const Read& stack, const Read* truth, bool& differs) {
        differs = false;
        const bool first = !latched_ || frame != frame_ || !(s == setting_);
        if (first) {
            latched_ = true;
            frame_ = frame;
            setting_ = s;
            read_ = stack;
            on_ = stack.ok && proven_ && good_ == s;
            checked_ = false;
        }
        if (truth && !checked_) {
            checked_ = true;
            if (read_.ok && truth->ok && std::abs(read_.pair.x - truth->pair.x) <= kTolerance &&
                std::abs(read_.pair.y - truth->pair.y) <= kTolerance) {
                if (!refused(s)) good_ = s, proven_ = true;
            } else if (!refused(s)) {
                differs = true;
                refused_[refusals_++] = s;
                proven_ = false;  // another setting shows itself again, if there is still room
                if (first) on_ = false;  // no pass of this frame has drawn with it yet
            }
        }
        return on_ ? read_.pair : Jitter{};
    }
    // The frame of the last call draws with its pair, also where that pair is "none".
    bool on() const { return on_; }
    const Setting& setting() const { return setting_; }

private:
    bool refused(const Setting& s) const {
        const auto end = refused_.begin() + refusals_;
        return refusals_ == refused_.size() || std::find(refused_.begin(), end, s) != end;
    }
    bool latched_{}, on_{}, checked_{}, proven_{};
    uint64_t frame_{};
    Setting setting_{}, good_{};
    Read read_{};
    std::array<Setting, 8> refused_{};
    size_t refusals_{};
};
}  // namespace kui::mesh
