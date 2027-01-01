// SPDX-License-Identifier: MIT
// kiln.screen's effect list: who plays, how far along each is, and what that makes for the shader this frame. No Vulkan and no Windows, so a
// host test runs it (tests/test_core.cpp).
#pragma once
#include <cstdint>
#include <mutex>
#include <vector>

#include "services/kiln_screen.h"

namespace kscreen {

// shaders/screen.hlsl's Frame constant buffer. Layout checked by tests/test_gpu.py against the SPIR-V.
struct GpuEffect {
    float grade[4];
    float balance[4];
    float tint[4];
    float vignette[4];
    float shape[4];
    float fill[4];
};
struct GpuFrame {
    float resolution[2];
    uint32_t count;
    uint32_t transfer;
    GpuEffect effects[KILN_SCREEN_MAX_EFFECTS];
};
static_assert(sizeof(GpuEffect) == 96 && sizeof(GpuFrame) == 16 + 96 * KILN_SCREEN_MAX_EFFECTS);

// Where an effect in the world is to be seen (kiln_screen.h distance_*). Effects with the same one share its cost.
struct Distance {
    float from = 0, full = 0, sky = 1;
    uint32_t around = KILN_SCREEN_AROUND_PLAYER;
    bool operator==(const Distance&) const = default;
};
// The distances one frame has been measured for. An effect draws through layer i + 1, 0 is everywhere (GpuEffect.shape[2]).
struct Layers {
    uint32_t count = 0;
    Distance at[KILN_SCREEN_MAX_EFFECTS];
    // 0: not among them
    uint32_t of(const Distance& d) const {
        for (uint32_t i = 0; i < count; ++i)
            if (at[i] == d) return i + 1;
        return 0;
    }
};

// What a caller handed over, which may be built against an older header: the fields its size covers, the defaults for the rest. False: too
// small to be one.
bool take_effect(const KilnScreenEffect* from, KilnScreenEffect* to);
// The effect's numbers made safe: NaN to the field's default, the rest into its range.
KilnScreenEffect sanitize(const KilnScreenEffect& raw);
// One effect at full strength, for the shader.
GpuEffect to_gpu(const KilnScreenEffect& e, float weight);
float srgb_to_linear(float v);

class Mixer {
public:
    // 0: already KILN_SCREEN_MAX_EFFECTS playing.
    uint32_t play(KilnOwner owner, const KilnScreenEffect& effect);
    bool stop(uint32_t handle, bool immediate);
    bool set_strength(uint32_t handle, float strength);
    bool playing(uint32_t handle) const;
    // effect_info (since 1.0): the strength it plays at, and its shown value, phase and time as the last compose left them. False: no
    // such effect, or it has ended. Fills every field of out but its size.
    bool info(uint32_t handle, KilnScreenEffectInfo* out) const;
    // who plays it (0: no such effect): the Gate records an old stop or strength under that owner (lane G15)
    KilnOwner owner_of(uint32_t handle) const;
    // effect_of (since 1.1.1): the effect as it plays, in full
    bool effect(uint32_t handle, KilnScreenEffect* out) const;
    uint32_t stop_owner(KilnOwner owner, bool immediate);
    // Everything, or what plays at one place (KILN_SCREEN_PLACE_*).
    void clear();
    uint32_t clear(uint32_t place);
    uint32_t count() const;
    uint32_t count(uint32_t place) const;

    // The render thread, once a frame. Moves every effect to `now` (seconds, any clock that only goes up), drops those that ended, and fills
    // frame.count and frame.effects. An effect's clock starts at the first compose that sees it, so one that waits for the pipeline to be
    // built still plays whole. Returns frame.count: 0 can also mean only that everything is faded out this instant.
    // The effects over all the game shows; those between the world and the UI have a frame of their own:
    uint32_t compose(double now, GpuFrame& frame);
    // where the game records its frame (world_pass.cpp). One with a distance this frame wasn't measured for isn't drawn. If it hasn't begun it
    // waits, but no longer than kPatience of such frames: with no depth to read, or no memory for one more distance, it would never end.
    uint32_t compose_world(double now, const Layers& layers, GpuFrame& frame);
    static constexpr double kPatience = 2;  // seconds; the images for a distance are there within a few frames
    // The different distances of what plays in the world.
    Layers distances() const;
    // While the game draws no world (a menu, a loading screen) this ends those whose time is up.
    void pass_time_without_world(double now);

private:
    struct Live {
        uint32_t handle;
        KilnOwner owner;
        KilnScreenEffect e;
        bool started = false;
        double start = 0;
        bool waiting = false;       // for a frame measured for its distance
        double waiting_since = 0;
        bool stopping = false;      // asked to stop, and compose has not yet seen it
        bool fading = false;
        double fade_start = 0;
        float fade_from = 0;
        // as the last compose left them, for info
        float shown = 0;
        uint32_t phase = KILN_SCREEN_PHASE_WAITING;
        double seen = 0;
    };
    static float level(Live& l, double now, bool* done);
    template <class Start, class Draw>
    void run(uint32_t place, double now, Start&& start, Draw&& draw);

    mutable std::mutex mu_;
    std::vector<Live> live_;  // in the order they run
    uint32_t next_ = 1;
};

}  // namespace kscreen
