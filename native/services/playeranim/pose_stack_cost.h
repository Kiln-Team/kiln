// SPDX-License-Identifier: MIT
// gate: exempt kiln record (pure pose-stack scratch verifier over decoded AnimationGraphResource2_0 value trees; no game memory access)
// Shared pose-stack scratch verifier for AnimationGraphResource2_0 (portable; matched 1:1 with tools/animcook/anicook/posestack.py).
//
// Proved from JointStackInit (C 0x920670 / S 0x758690), PoseStackTop (C 0x93e370 / S 0x776c80),
// ExportJoints (C 0x92b3f0 / S 0x763ab0), PoseWorkerEval (C 0x94e57e / S 0x787c7e),
// PoseSyncEval (C 0x94dbab / S 0x7872ab), and evalPoseNode (C 0x92d910):
//   - aligned_joints = align_up(joints, 4)
//   - pose_stride    = 48 * aligned_joints + 16
//   - init_bytes     = pose_stride  (frame 0 default pose copy inside JointStackInit)
//   - Pass 0 (rootNode) and Pass 1 (postProcessRootNode, if nonzero) run in separate JointStackInit..free spans.
//   - For each pass with (peak, exit):
//       eval_bytes   = peak * pose_stride
//       export_bytes = (exit + 1) * pose_stride + 64 * aligned_joints
//       pass_need    = max(init_bytes, eval_bytes, export_bytes)
//   - Total need_bytes = max(pass0_need, pass1_need).
//   - Stock capacity is 131,072 bytes (0x20000); nothing in the game checks stack->capacity.
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "blob.h"
#include "typedb.h"

namespace kpa {

constexpr uint64_t kStockPoseStackBytes = 131072ull;  // 0x20000 (JointStackInit stock allocation and capacity)
constexpr uint64_t kMaxSkeletonJoints = 65535ull;     // u16 joint indices in ExportJoints / ModelHierarchyResource
constexpr const char* kHierarchyType = "keen::ModelHierarchyResource";

struct PoseStackNeed {
    bool ok = false;
    std::string error;            // non-empty iff !ok
    uint64_t joints = 0;          // input skeleton joint count
    uint64_t aligned_joints = 0;  // align_up(joints, 4)
    uint64_t pose_stride = 0;     // 48 * aligned_joints + 16
    uint64_t init_bytes = 0;      // frame 0 copy extent (pose_stride)
    uint64_t peak_depth = 0;      // max simultaneously live poses in any single pass
    uint64_t eval_bytes = 0;      // peak_depth * pose_stride
    uint64_t export_depth = 0;    // max exit depth across passes
    uint64_t export_bytes = 0;    // max((exit + 1) * pose_stride + 64 * aligned_joints)
    uint64_t need_bytes = 0;      // max(init_bytes, eval_bytes, export_bytes)

    // Per-node (peak, exit) memoized during measurement, keyed by node id (useful for isolating offending states).
    std::unordered_map<uint64_t, std::pair<uint64_t, uint64_t>> node_costs;
};

// Checked pose frame stride: aligned = align_up(joints, 4), stride = 48 * aligned + 16.
// False on joints == 0, joints > kMaxSkeletonJoints, or arithmetic overflow.
bool pose_stride_bytes(uint64_t joints, uint64_t* out_aligned, uint64_t* out_stride) noexcept;

// How many full pose frames fit in `capacity_bytes` (0 on invalid joints).
uint64_t pose_stack_room(uint64_t joints, uint64_t capacity_bytes = kStockPoseStackBytes) noexcept;

// Iterative, cycle-detecting, memoized scratch measurement of a decoded AnimationGraphResource2_0 paired with a
// skeleton of `joints` joints: what a creature stacks, as posestack.py counts it. ok = false on unknown node kinds,
// missing referenced nodes, cycles, malformed counts/sizes, or arithmetic overflow: such a graph is not counted, which
// says nothing against it. Callers let it through with a warning.
PoseStackNeed measure_pose_stack(const Value& graph, uint64_t joints);

// Read joint count from a raw keen::ModelHierarchyResource blob (takes max(jointCount, defaultPose.alignedJointCount)
// when defaultPose is present and sane). False if the type layout is missing or the bytes are truncated/malformed.
bool hierarchy_joint_count(const TypeDb& types, const uint8_t* data, size_t len, uint64_t* out_joints);

// Extract graph.hierarchy GUID text (lower-case, non-zero) from a decoded AnimationGraphResource2_0.
std::optional<std::string> graph_hierarchy_guid(const Value& graph);

// Collect all non-zero JointAnimation GUIDs referenced by SampleAnimationClip and BlendSpace_1D nodes.
std::vector<std::string> graph_clip_guids(const Value& graph);

// Poses to spare: a graph closer than kPosesClose to the end gets more room where it can be had, and new room is made
// for kPosesSpare more than the count, for changes that coincide.
constexpr uint64_t kPosesClose = 3;
constexpr uint64_t kPosesSpare = 8;

// Clear, deterministic message naming the mod, graph, byte demand vs capacity, joints, and depths.
std::string format_pose_refusal(std::string_view mod, std::string_view graph_label, const PoseStackNeed& need,
                                uint64_t capacity_bytes);

}  // namespace kpa
