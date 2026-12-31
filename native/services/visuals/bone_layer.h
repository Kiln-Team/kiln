// SPDX-License-Identifier: MIT
// kiln.visuals bone layer and body proportions (native/core/abi/services/kiln_bone_layer.h): capability rows
// visuals.bone_layer and visuals.body_proportions, service kiln.internal.bone_layer.
#pragma once

#include <cstdint>
#include <memory>

#include "kiln_api.h"
#include "services/kiln_caps.h"
#include "services/kiln_world.h"

namespace kbl {

void layer_init(const KilnApi* api, KilnOwner owner);
KilnResult layer_register(const KilnApi* api, KilnOwner owner);
void layer_ready(const KilnCapsApi* caps, const KilnWorldApi* world);
void layer_retire(KilnOwner owner);
void layer_unload();
// Whether lengths and thicknesses (BodyShape.Width among them) are drawn on this PC.
bool layer_draws_sizes();
// In a stage with exclusive access to RenderScene. Copies just this pose's current joint, no ongoing watch.
bool joint_matrix(const void* scene, uint32_t pose, uint32_t joint, float* matrix);
// Per-joint thickness factor for the 102 player joints of a sized entity (false when unsized or off).
bool entity_thickness(uint32_t entity, float out[102]);
struct Sizes;
// All of a sized entity's lengths and thicknesses, for the places of bones that follow the body (false when unsized or off).
bool entity_sizes(uint32_t entity, Sizes* out);
// Publishes a strand pose's local buffer for matrix thickening right after Submit, before first visible use. `own_flags`: one per
// own joint, which of them follow the body, or null: none. Both arrays belong to `set_file`.
void publish_pose_thickness(uint32_t entity, uintptr_t locals_at, uint32_t total_joints, const uint16_t* own_parents,
                            const uint8_t* own_flags, std::shared_ptr<const void> set_file, uint64_t step);
void withdraw_pose_thickness(uint32_t entity, const void* set_file);

}  // namespace kbl
