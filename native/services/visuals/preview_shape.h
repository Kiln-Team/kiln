// SPDX-License-Identifier: MIT
// kiln.visuals: the shape of the figure in the game's own character preview (KilnBoneLayerApi.preview): capability row
// visuals.body_preview.
#pragma once

#include <cstdint>
#include <memory>

#include "bone_layer_core.h"
#include "kiln_api.h"
#include "services/kiln_bone_layer.h"
#include "services/kiln_caps.h"
#include "services/kiln_hooks.h"

namespace kps {

// What the bone layer has found on this build already.
struct Shared {
    const KilnApi* api = nullptr;
    KilnOwner owner = 0;
    const KilnHooksApi* hooks = nullptr;
    const kbl::Layout* layout = nullptr;
    const kbl::StoreLayout* store = nullptr;
    uint32_t scene_poses = 0;    // the pose store inside a RenderScene
    uintptr_t matrices_fn = 0;  // anim/PoseMatrices
};

// Once lengths and thicknesses can be drawn; without them there is no row for the preview either.
void preview_ready(const KilnCapsApi* caps, const Shared& shared);
KilnResult KILN_CALL preview_set(KilnOwner owner, float height, const KilnBoneSizeRow* rows, uint32_t count, uint32_t row_size);
KilnResult KILN_CALL preview_slot_set(KilnOwner owner, uint32_t save_slot, float height, const KilnBoneSizeRow* rows,
                                      uint32_t count, uint32_t row_size);
bool preview_draws();
// Per-joint thickness factor for the 102 player joints of the preview figure (false when unsized or off).
bool preview_thickness(const void* preview, float out[102]);
// All of the figure's lengths and thicknesses, for the places of bones that follow the body (false when unsized or off).
bool preview_sizes(const void* preview, kbl::Sizes* out);
// Publishes a preview strand pose's local buffer for matrix thickening right after Submit, before first visible use. `own_flags`:
// one per own joint, which of them follow the body, or null: none. Both arrays belong to `set_file`.
void publish_preview_pose_thickness(const void* preview, uint32_t pose_handle, uintptr_t locals_at, uint32_t total_joints,
                                    const uint16_t* own_parents, const uint8_t* own_flags, std::shared_ptr<const void> set_file);
// Removes one strand pose (pose_handle != 0) or all strand poses (pose_handle == 0) for `preview` from the thickness table.
void clear_preview_pose_thickness(const void* preview, uint32_t pose_handle = 0);
void preview_retire(KilnOwner owner);
void preview_unload();

}  // namespace kps
