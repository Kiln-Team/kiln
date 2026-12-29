// SPDX-License-Identifier: MIT
// Strand-solved companion models in the game's equipment slots and placed parts (strand_slots.cpp):
// capability row visuals.strands. Game-free handoff core lives in strand_slots_core.h.
#pragma once

#include <cstdint>
#include <memory>

#include "kiln_api.h"
#include "services/kiln_caps.h"
#include "services/kiln_world.h"

namespace kss {

struct RouteSnapshot;

using HairGradientOverrideFn = uint32_t (*)(uint32_t entity, bool beard);
using FigureRoutesHook = void (*)();

void strands_init(const KilnApi* api, KilnOwner owner, HairGradientOverrideFn gradient_override = nullptr);
void strands_ready(const KilnCapsApi* caps, const KilnWorldApi* world, bool own_bones_ok, bool body_places_ok);
void strands_retire(KilnOwner owner);
void strands_unload();
bool strands_available();

// Shared route table access for preview figures (strand_figure.cpp).
void set_figure_routes_hook(FigureRoutesHook fn);
std::shared_ptr<const RouteSnapshot> route_snapshot();
bool has_any_strand_sets();
bool has_strand_routes();
void refresh_routes_if_dirty();
bool is_strand_set_any(uint32_t set);

}  // namespace kss
