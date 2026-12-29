// SPDX-License-Identifier: MIT
// Strand-solved companion models in the game's equipment slots and placed parts (strand_slots.cpp):
// capability row visuals.strands. Game-free handoff core lives in strand_slots_core.h.
#pragma once

#include <cstdint>

#include "kiln_api.h"
#include "services/kiln_caps.h"
#include "services/kiln_world.h"

namespace kss {

using HairGradientOverrideFn = uint32_t (*)(uint32_t entity, bool beard);

void strands_init(const KilnApi* api, KilnOwner owner, HairGradientOverrideFn gradient_override = nullptr);
void strands_ready(const KilnCapsApi* caps, const KilnWorldApi* world, bool own_bones_ok, bool body_places_ok);
void strands_retire(KilnOwner owner);
void strands_unload();
bool strands_available();

}  // namespace kss
