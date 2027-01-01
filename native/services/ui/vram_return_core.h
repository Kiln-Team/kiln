// SPDX-License-Identifier: MIT
// kiln.ui: when Kiln asks the graphics driver to take the game's memory back into graphics memory (vram_return.h).
// Only the decisions: no Vulkan call, and no clock of its own (the time is passed in).
//
// Why: the game turns on VK_EXT_pageable_device_local_memory. When the card is full while the game takes its memory,
// NVIDIA's driver then puts part of it into normal memory and leaves it there for good, also once there is room again.
// Measured on an RTX 3080 Ti with 620.85.02: taking one small block at the highest priority and giving it back makes the
// driver bring that memory back: all of it when there is room for all, otherwise a part, and then not always as much as
// would fit. That happens inside vkFreeMemory, so the picture stands still meanwhile (about 0.12 seconds per GB). So: only
// when there has been room for a while, and only a few times in a session.
#pragma once
#include <cstdint>

namespace kui::vram {

inline constexpr uint64_t kMiB = 1024ull * 1024ull;

// The numbers of the rule. kiln.ui always uses these; only the graphics-card test changes some (to ask more often).
struct Rules {
    uint64_t room_bytes = 512 * kMiB;      // the room (budget minus usage) has to be above this ...
    uint64_t room_ms = 5'000;              // ... for this long without a break
    uint64_t look_ms = 500;                // how often the budget is read
    uint64_t gap_ms = 2'000;               // no look for longer than this: nobody knows what was in between, wait again
    uint64_t ask_ms = 30'000;              // from one ask to the next
    uint64_t idle_ms = 5 * 60 * 1'000;     // ... and from one that brought nothing, while there is no more room than then
    uint64_t return_bytes = 64 * kMiB;     // an ask that brought back this much counts as a return ("more room" is this much too)
    uint64_t stop_ms = 100;                // so does one that held up the picture this long: what the game frees meanwhile hides what came back
    uint64_t return_ms = 5 * 60 * 1'000;   // from a return to the next ask
    uint32_t max_returns = 3;              // in a session; after that Kiln never asks again
};

// One per session, not per device: the limits hold for everything the player sees.
class Rule {
  public:
    explicit Rule(const Rules& rules = {}) : r_(rules) {}

    bool off() const { return off_; }
    uint32_t returns() const { return returns_; }
    const Rules& rules() const { return r_; }

    // Is the budget to be read now? False for good once the rule is off.
    bool look_due(uint64_t now_ms) const { return !off_ && (!looked_ || now_ms - last_look_ >= r_.look_ms); }

    // What the driver says now (budget 0: nothing readable). True: ask now, then tell asked().
    bool look(uint64_t now_ms, uint64_t budget, uint64_t usage) {
        if (off_) return false;
        if (looked_ && now_ms - last_look_ > r_.gap_ms) restart();  // also a clock that went back: the difference wraps
        if (asked_ && now_ms < last_ask_) last_ask_ = now_ms;       // then the whole wait begins anew, never a shorter one
        looked_ = true;
        last_look_ = now_ms;
        room_ = budget > usage ? budget - usage : 0;
        if (room_ < least_room_) least_room_ = room_;
        if (room_ <= r_.room_bytes) {
            has_room_ = false;
            return false;
        }
        if (!has_room_) has_room_ = true, room_since_ = now_ms;
        if (now_ms - room_since_ < r_.room_ms) return false;
        if (!asked_) return true;
        const bool more_room = room_ - least_room_ >= r_.return_bytes;
        return now_ms - last_ask_ >= (more_room || wait_ > r_.idle_ms ? wait_ : r_.idle_ms);
    }

    // The ask is done. `worked`: both calls went through. `back`: how much the usage rose over it. `held_ms`: how long it
    // took. True: it was a return.
    bool asked(uint64_t now_ms, bool worked, uint64_t back, double held_ms) {
        asked_ = true;
        last_ask_ = last_look_ = now_ms;
        least_room_ = room_;
        wait_ = r_.ask_ms;
        if (!worked) {
            off_ = true;
            return false;
        }
        if (back < r_.return_bytes && held_ms < static_cast<double>(r_.stop_ms)) return false;
        wait_ = r_.return_ms;
        if (++returns_ >= r_.max_returns) off_ = true;
        return true;
    }

    // Another swapchain or device, a present that did not go through, or nobody looked for a while: the time with room
    // begins anew, and the card may have been full meanwhile. The limits stay.
    void restart() { has_room_ = false, least_room_ = 0; }
    void stop() { off_ = true; }

  private:
    Rules r_;
    bool off_ = false, looked_ = false, has_room_ = false, asked_ = false;
    uint64_t last_look_ = 0, room_since_ = 0, last_ask_ = 0, wait_ = 0;
    uint64_t room_ = 0, least_room_ = UINT64_MAX;  // at the last look; the least since the last ask
    uint32_t returns_ = 0;
};

}  // namespace kui::vram
