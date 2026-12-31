// SPDX-License-Identifier: MIT
// gate: binder vfx (declares the guarded read of the effects' loader and records that texture_pool_hook.cpp makes room with)
// Puts texture_pool.h's plan into the game: the effects' texture loader is made with a pool that holds the mods' textures too, and
// makes room in it while a world runs (texture_turns.h). Without effect textures of mods nothing of the game is hooked, read or changed.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "kiln_api.h"
#include "texture_pool.h"

namespace kvx::texpool {

// kiln_plugin_main on a real game client. Changes nothing yet: set_mods does, when there is a reason to.
void start(const KilnApi* api, KilnOwner owner);

// The textures of the mods' effects as served, and the effects that name them (boot.cpp, before the game's first instruction: its
// renderer makes the pool once). The first that brings any hooks the effects' texture loader and watches the game's log for a texture
// that finds no room. {}: none (a build that was taken back).
void set_mods(std::vector<Texture> textures, std::vector<Effect> effects = {});

// Whether Kiln may hold effects at all for the whole session (Vfx.Preload). A texture held is never given back, so where not everything
// the mods bring fits the pool and Kiln cannot make room in it: no. Without mod textures: yes.
bool hold_textures();
// Whether it may hold this one: everything fits, or it is one the plan holds beside the room for the others' turns. Never an effect
// whose author wants it loaded when it plays.
bool holds(const uint8_t guid[16]);

// Whether make_room has anything to do: mods bring effect textures and the game's loader was made with Kiln watching.
bool makes_room();
// Once a frame, from the FxController's update, where the game itself loads effects and throws them out: makes room for effects whose
// textures find none. `sys`: the game's VFX system. `registered`: how many VFX it knows. `index_of`: a VFX's place in its table (-1: not known).
void make_room(uintptr_t sys, uint32_t registered, const std::function<int64_t(const uint8_t guid[16])>& index_of);

// The embedder's (game.cpp under SEH, tests without): a copy of the game's memory, and a call of the game's routine that throws an
// effect out. false: it faulted.
bool guarded_read(uintptr_t at, void* out, size_t n);
using EvictFn = void (*)(void* system, uint32_t index);
bool guarded_evict(EvictFn evict, uintptr_t sys, uint32_t index);

}  // namespace kvx::texpool
