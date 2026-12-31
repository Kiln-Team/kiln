// SPDX-License-Identifier: MIT
// kiln.screen's Vulkan work between the finished world and the game's UI (since 1.1.1; docs/re/frame-order.md). Where pass.cpp has a submit
// of its own at present, this records into the game's command buffer: kiln.ui calls picture() twice a frame inside the game's executor
// (../ui/finished_frame_internal.h), first to read the picture, then to write it. depth() comes before both, in a frame whose depth Kiln
// can read, and measures the distances of that frame's effects. No Windows here: tests/worldgpu.cpp runs the same code.
//
// The promise: the game's frame never waits for this. Pipelines and images are built on a thread of their own; until they are there the game's
// picture stays as it is, and an effect's clock hasn't started. What a frame used is touched again only once the game says that frame has left
// the GPU. Any failure turns this place off with one log line; the effects over the whole screen go on.
//
// Threads: prepare, release and gone come from kiln.ui's present (never two at once), depth and picture from the game's executor, the rest from
// anywhere.
#pragma once
#include <cstdint>
#include <memory>
#include <string>

#include "../ui/finished_frame_internal.h"
#include "core.h"
#include "pass.h"
#include "services/kiln_ui.h"

namespace kscreen {

struct WorldStatus {
    bool off = false;
    bool ready = false;    // the pipelines are there
    bool building = false; // what the last frames asked for isn't all there yet
    uint64_t frames = 0;   // drawn in
    uint64_t skipped = 0;  // left alone: the GPU hadn't finished any of the frames Kiln keeps room for
    uint32_t width = 0, height = 0;
    float gpu_ms = 0;      // median of up to 31 frames, 0: not measured
    std::string reason;
};

class WorldPass {
public:
    using Clock = double (*)();
    WorldPass(LogFn log, Clock clock);
    ~WorldPass();

    // Once a present while an effect plays in the world: takes the device, starts building what the last frames asked for and frees what no
    // frame uses any more. Never waits for the GPU.
    void prepare(const KilnUiPreOverlay& p);
    // The scene's depth. Does nothing without an effect that has a distance.
    void depth(const KilnFinishedDepth& p, const Mixer& effects);
    // Both steps of a frame. Fills the effects from the mixer.
    void picture(const KilnFinishedPicture& p, Mixer& effects);
    // Frees the images once no effect plays here; `completed`: the game's frames up to this one have left the GPU. False: not yet, ask again.
    // The pipelines stay.
    bool release(uint64_t completed);
    // The device goes, and with it all of this.
    void gone(void* device);

    bool off() const;
    double last_picture() const;  // the clock at the game's last finished picture, 0: none yet
    WorldStatus status() const;

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}  // namespace kscreen
