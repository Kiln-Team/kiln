// SPDX-License-Identifier: MIT
// Poses for the bone sets of mods: the player's 102 finished joints and the mod's own after them (own_pose.cpp).
#pragma once
#include <cstdint>
#include <memory>
#include <vector>

#include "kiln_api.h"

struct KilnOwnBonesDrawn;
namespace kst {
struct File;
}

namespace kop {
struct Joint;
struct Set;
struct ShapeRow;
struct TuningRow;

// The pose a model on this bone set is bound to. 0: there is none yet (don't draw it). A set whose bones all swing by
// themselves uses the character's normal pose. Asking counts as "wanted" for two steps. Simulation step only.
uint32_t pose_for(uint32_t entity, uint32_t set);

struct OwnPoseRef {
    uint32_t set;
    uint32_t pose;
    uint32_t own_joints;      // joints after the player's 102
    const uint16_t* parents;  // one per own joint, numbers in the set's skeleton
    std::shared_ptr<const void> set_file;  // `parents` and `flags` are valid while this is held
    const uint8_t* flags;     // one per own joint (kFollows, kAdjustable), or null: the set has no rig block
};
// The poses the entity has now. count: how many there are, also when capacity is smaller.
bool own_poses(uint32_t entity, OwnPoseRef* out, uint32_t capacity, uint32_t* count);

// Narrow hooks registered by strand_slots.cpp so own_pose.cpp has no link dependency on it.
struct StrandHooks {
    void (*on_sets)(KilnOwner owner, std::vector<std::shared_ptr<const kst::File>> files) = nullptr;
    void (*on_retire)(KilnOwner owner) = nullptr;
    bool (*pose_stage_wanted)() = nullptr;
    bool (*needs_pose_prepare)(uint32_t entity) = nullptr;
    void (*prepare_entity)(void* scene, uint64_t session, uint32_t entity, uint32_t base_pose, int64_t now_ms) = nullptr;
    void (*flush_retiring)(void* scene, uint64_t session) = nullptr;
    bool (*own_poses)(uint32_t entity, OwnPoseRef* out, uint32_t capacity, uint32_t* count) = nullptr;
    bool (*drawn)(uint32_t entity, uint32_t set, uint32_t joint, KilnOwnBonesDrawn* out) = nullptr;
    void (*on_stage_unhealthy)() = nullptr;
};

void set_strand_hooks(const StrandHooks* hooks);
void wake_stage();
bool stage_healthy();
bool available();
// Whether the set's file has strands or a rig block: its pose is the strands' runtime's and its models have companions.
bool is_strand_set(uint32_t set);
void build_for_entity(uint32_t entity, const Set& set, const Joint* game_102, const Joint* own_rest, int64_t now_ms,
                      std::vector<Joint>& out);
// `save_slot`: a character of the main menu's list, or -1: the figure of the editor, barber, inventory and dye window.
void build_for_preview(int32_t save_slot, const Set& set, const Joint* game_102, const Joint* own_rest, std::vector<Joint>& out);
bool copy_player_parents(uint16_t out[102]);
// For a set's springs (spring_motion_core.h): the shape a character or a preview's figure has, and what they are multiplied by.
std::vector<ShapeRow> shapes_of(uint32_t entity, uint32_t set);
std::vector<ShapeRow> preview_shapes_of(int32_t save_slot, uint32_t set);
float spring_strength(uint32_t set);
// How mods tune them (Table::spring_tunings): the rows and the number they stand at; untouched while that is `known`.
uint32_t spring_tunings(uint32_t set, uint32_t known, std::vector<TuningRow>& out);
}  // namespace kop
