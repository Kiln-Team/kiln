// SPDX-License-Identifier: MIT
// gate: binder localRender (finished_frame.cpp: the player's own picture, between the world and the UI)
// The finished picture (since 1.1.1): what the frame stages, the depth tap and the camera hand to finished_frame.cpp.
#pragma once
#include <cstdint>

#include "faces_core.h"
#include "frame_stages.h"

namespace kui::finished_frame {

// One frame's camera and player, taken when the depth tap records its command.
struct Place {
    uint64_t number = 0, completed = 0;  // 0: this frame's depth is for nobody
    float tan_x = 0, tan_y = 0;
    float centre[3] = {};
    bool player = false;
};

// The service's table (finished_frame_internal.h), for ui.cpp.
const void* table();
// on_ready, after faces::ready: what sigdb found. Nothing is linked.
void ready();
void shutdown();

// The camera of the frame about to be recorded, on the thread that records it (render.cpp on_frame_ready): the world's own
// numbers, 32.32 metres and a unit quaternion.
bool wants_camera();
void camera(const int64_t (&position)[3], const float (&rotation)[4], float fov_y, float aspect);

// The router: the pass that finishes the picture was recorded. The depth tap: its command is about to be.
void visit(const stages::Frame&, const stages::Stage&);
void take(bool depth, const char* why, const stages::Frame&, Place&);

// The game's executor (faces_depth.cpp's link).
void depth(VkCommandBuffer, VkImageView, const kfaces::DepthFrame&, const Place&);
void execute(VkCommandBuffer, uint32_t seq, uint32_t slot);
}  // namespace kui::finished_frame
