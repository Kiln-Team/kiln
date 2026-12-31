// SPDX-License-Identifier: MIT
// texture_turns.cpp as a library for effect_pictures_code_test.py, which runs it around the game's own code.
#include <cstring>
#include <string>
#include <vector>

#include "../texture_turns.h"

namespace tp = kvx::texpool;
namespace {
// as texture_turns_sigdb_test.py has them on the six builds
constexpr tp::TurnsLayout kAt{0x178, 0x1c38, 0xc0, 0x2128, 0x2130, 0x20f8, 4, 0xc, 0xe, 0x98, 0x5c8, 0x20, 0x30, 0x5a0, 0x38, 0x36, 0x528, 0x530};
struct Shim {
    tp::Turns turns;
    tp::Turns::Attempt attempt;
    std::vector<tp::Effect> effects;
    std::vector<tp::Texture> textures;
};
}  // namespace

extern "C" {
using Read = int (*)(uint64_t at, void* out, uint64_t n);
using Write = int (*)(uint64_t at, const void* from, uint64_t n);
using Evict = int (*)(uint64_t sys, uint32_t index);

Shim* turns_new(Read read, Write write, Evict evict) {
    auto* s = new Shim;
    s->turns.set(kAt, {[read](uintptr_t at, void* out, size_t n) { return read(at, out, n) != 0; },
                       [write](uintptr_t at, const void* from, size_t n) { return write(at, from, n) != 0; },
                       [evict](uintptr_t sys, uint32_t index) { return evict(sys, index) != 0; }});
    return s;
}
void turns_delete(Shim* s) { delete s; }
void turns_effect(Shim* s, uint32_t index) {
    s->effects.push_back({"Mod", {static_cast<uint8_t>(index)}, {}});
}
// A picture of the last effect: `units` of 128 KiB with the driver's one, at least 2.
void turns_picture(Shim* s, const char* name, uint32_t units) {
    s->effects.back().pictures.push_back(name);
    s->textures.push_back({"Mod", name, 1024, 128 * (units - 1), 1, 1, 16});
}
void turns_begin(Shim* s, uint64_t loader, uint64_t ahead, int turns) { s->turns.begin(loader, s->effects, s->textures, 0, ahead, turns != 0); }
int turns_again(Shim* s, uint64_t loader, uint32_t index, uint64_t now_ms) {
    s->attempt = {};
    return s->turns.again(loader, index, now_ms, &s->attempt);
}
int turns_answer(Shim* s, uint64_t loader, uint32_t index, uint64_t now_ms, int done) { return s->turns.answer(loader, index, now_ms, s->attempt, done != 0); }
// How many effects were thrown out; -1: Kiln stopped making room.
int turns_frame(Shim* s, uint64_t sys, uint64_t now_ms, uint32_t registered) {
    const tp::Turns::Frame f = s->turns.frame(sys, now_ms, registered, [](const uint8_t guid[16]) { return int64_t{guid[0]}; });
    return f.fault || f.overlap ? -1 : static_cast<int>(f.evicted);
}
}
