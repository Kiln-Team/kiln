// SPDX-License-Identifier: MIT
// Making room in the game's effect texture pool while a world runs. When the pool's memory is full, the game gives a picture up for
// the session, and the effect that waits for it stays invisible; the idle effects that hold the room stay (docs/re/effect-pictures.md 3).
// Kiln answers "again next frame" for such a picture and throws out the mods' effects nobody has played for longest, as the game does
// itself when its texture slots run out. An effect that was thrown out loads again when it plays, as every effect of the game does.
//
// The game's memory is reached through what the embedder gives (Access), so a host test runs all of it on made-up structures
// (tests/test_texture_turns.cpp). texture_pool_hook.cpp puts it into the game.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "texture_pool.h"

namespace kvx::texpool {

// Where things are (sigdb feature vfx.texture_turns; docs/re/effect-pictures.md 2 and 3).
struct TurnsLayout {
    int64_t loader = 0, table = 0, stride = 0, idle_oldest = 0, idle_count = 0, pending = 0;  // in the VFX system
    int64_t next = 0, refs = 0, state = 0, pictures = 0;                                      // in an effect's record
    int64_t records = 0, page = 0, pool = 0, free_slots = 0;                                  // in the effects' loader
    int64_t error = 0, generation = 0;                                                        // in a picture's record
    int64_t ring_head = 0, ring_tail = 0;                                                     // in the loader's pool
};

constexpr uint64_t kWaitMs = 1500;    // a picture that finds no room for this long is said
constexpr uint32_t kSlotsKept = 16;   // texture slots kept free while effects take turns, so that the game need not throw out its own
constexpr uint64_t kLookMs = 250;     // after nothing was left to throw out: when to look again
constexpr uint64_t kLookSoonMs = 50;  // the same when the idle list has changed since, which it does in most frames of a busy place
constexpr uint64_t kAskMs = 250;      // a refused picture is tried again when more is free than then; when less is, not before this

// What the pool has, as the last frame read it.
struct Room {
    bool known = false;
    uint64_t free_bytes = 0;
    uint32_t free_slots = 0;
};

// Where an effect is on its way (Vfx.LoadInfo).
enum class Loaded : uint8_t { unknown, no, loading, yes };

class Turns {
public:
    struct Access {
        std::function<bool(uintptr_t at, void* out, size_t n)> read;         // false: not readable
        std::function<bool(uintptr_t at, const void* from, size_t n)> write;
        std::function<bool(uintptr_t sys, uint32_t index)> evict;            // the game's own routine. false: it faulted
    };
    using IndexOf = std::function<int64_t(const uint8_t guid[16])>;  // the effect's place in the system's table, -1: not known

    void set(const TurnsLayout& at, Access access);  // once, before the loader's first call
    // The game has made the effects' loader (0: none). `effects` are the mods' and `textures` what they name; `skip` the levels the
    // loader leaves out. `ahead`: the bytes kept free while effects take turns, 0: room is made only when a picture finds none.
    void begin(uintptr_t loader, const std::vector<Effect>& effects, const std::vector<Texture>& textures, uint32_t skip, uint64_t ahead, bool turns);

    // Around the game's routine that makes a picture, on whichever thread it runs.
    struct Attempt {
        bool ours = false;
        uint32_t free_pages = 0;
        uint8_t generation = 0, error = 0;
    };
    // true: no more is free than at this picture's last refusal, so answer "again next frame" without asking the game: it would make the
    // image in vain and write a line into its log.
    bool again(uintptr_t loader, uint32_t index, uint64_t now_ms, Attempt* a);
    // What to answer when the game's routine said `done` (false: the picture's bytes, or its resource, are still on their way).
    bool answer(uintptr_t loader, uint32_t index, uint64_t now_ms, const Attempt& a, bool done);

    // Once a frame, on the thread the game starts effects on. `registered`: how many effects the system knows (another number: their
    // places are looked up again).
    struct Frame {
        uint32_t evicted = 0;
        bool stuck = false;    // a picture has waited kWaitMs, and nothing is left to throw out
        bool overlap = false;  // the game makes pictures on another thread meanwhile: from now on nothing is thrown out. Said once
        bool fault = false;    // the game's structures do not read as expected, or its routine faulted: the same. Said once
    };
    Frame frame(uintptr_t sys, uint64_t now_ms, uint32_t registered, const IndexOf& index_of);

    bool active() const { return loader_.load(std::memory_order_acquire) != 0; }
    Room room() const;
    // Whether the effect at a place of the table is there. The same thread as frame().
    Loaded loaded(uintptr_t sys, uint32_t index) const;

private:
    struct Mine {
        std::array<uint8_t, 16> guid{};
        std::vector<uint32_t> pictures;  // into bytes_
        int64_t index = -1;
    };
    struct Full {  // a picture that found no room
        uint32_t free_pages = 0;
        uint8_t generation = 0;
        uint64_t since = 0, asked = 0, tried = 0;
    };
    // One look at an effect of the mods: what it holds, and whether it may go.
    enum class Hold : uint8_t { none, idle, used };

    template <class T>
    bool get(uintptr_t at, T* out) const { return access_.read(at, out, sizeof *out); }
    uintptr_t record(uintptr_t table, uint32_t index) const { return table + uint64_t{index} * static_cast<uint64_t>(at_.stride); }
    bool look(uintptr_t table, std::vector<Hold>* holds) const;
    bool throw_out(uintptr_t sys, uintptr_t table, uint32_t index, Frame* out);

    TurnsLayout at_;
    Access access_;
    std::atomic<uintptr_t> loader_{0};
    std::vector<Mine> effects_;
    std::vector<uint64_t> bytes_;                // of each picture, with the driver's room
    std::vector<std::vector<uint32_t>> users_;   // of each picture: effects_
    std::unordered_map<uint32_t, uint32_t> by_index_;
    uintptr_t sys_ = 0;
    uint32_t registered_ = 0;
    uint64_t ahead_ = 0;
    bool turns_ = false, off_ = false;
    uint64_t looked_ms_ = 0;                     // nothing was left then (0: something was), with this idle list:
    std::array<uint32_t, 2> looked_{};

    std::atomic<int> making_{0};                 // threads inside the game's routine
    std::atomic<bool> throwing_{false}, overlap_{false};
    std::atomic<std::thread::id> thrower_{};

    mutable std::mutex mu_;                      // the rest: the hook's thread and the frame's
    std::unordered_map<uint32_t, Full> full_;
    bool want_ = false;
    Room room_;
};

}  // namespace kvx::texpool
