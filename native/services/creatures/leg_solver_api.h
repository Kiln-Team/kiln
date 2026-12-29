// SPDX-License-Identifier: MIT
// Kiln / Riders shared C++20 interface. Include this in leg_walk.h, then define step below.
// Changes from leg_walk.draft.h (29 Dec):
// * Same namespace, step signature, state, three ray results and 8-ray budget. Up to 16 joints.
// * Joint adds parent-local rest and previous (last committed, mixed on reset). FrameInput
//   adds has_previous. weight is the external solver strength, [0,1]. Kiln supplies dt in
//   (0,0.1] seconds, 1/60 s on the first frame of a run. has_previous is false, and the
//   state is all zero, on the first frame of a run: after a spawn or a warp, on leaving an
//   off state, after a refused frame and after a release. Start from the clip then: Kiln
//   itself eases from what was on screen. Use previous only for your own smoothing inside
//   an accepted run. Hard limits always win.
// * Use rig.for_leg(i) inside each leg's loops for per-leg timing, clearance and rates.
//   rig.tuning remains the fallback for callers without overrides.
// * Hinge min/max remain ABSOLUTE signed planar bends,
//   atan2(axis dot (incoming cross outgoing), incoming dot outgoing) after projection
//   perpendicular to axis. The axis is a unit rig axis of the REST pose and turns with the
//   joint above: axis_now = parent_now * conj(parent_rest) * axis (rig-space rotations).
//   Kiln measures the rest bend it adds to the author's degrees, and its own final range
//   check, about that carried axis. Aiming the ball base never changes a bend.
//   Every interior joint must finish within its limits, including when the clip exceeds
//   them. Base is a ball, max_hip_swing_deg from mixed. Reach = base to ankle, rig m.
// * Work on the scratch joints only. No writes outside registered rotations. Return
//   active, leg_count and exact rays_used. A leg with land_valid = true gives a world
//   point + unit normal. land_valid = false on a single leg of an active frame says that
//   leg has no measured ground now: Kiln ignores its landing fields, still checks its
//   turns, reports Fallback for that leg only, and the other legs keep their plans.
//   On failure return inactive. Never retain query_ctx. Unknown and Miss (known empty
//   space) keep a leg's last plan for up to 0.25 s. Return inactive only when no leg has
//   known ground for 0.25 s (or no usable plan). Kiln commits state only with a
//   validated pose. Guidance fields never move the body. +Y up, +Z forward, +X right.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace kiln::leg_walk {

inline constexpr int kMaxLegs = 8;
inline constexpr int kMaxChainJoints = 16;
inline constexpr int kMaxOffStates = 96;
inline constexpr int kMaxRaysPerFrame = 8;
inline constexpr int kMaxParentWalk = 32;

inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kDegToRad = kPi / 180.0f;
inline constexpr float kRadToDeg = 180.0f / kPi;

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct Vec3d {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

// Hamilton quaternion in xyzw order (matches Enshrouded / Kiln).
struct Quat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;
};

// One joint row in parent-local space, metres.
struct Joint {
    int32_t parent = -1;
    Quat rot = {0.0f, 0.0f, 0.0f, 1.0f};
    Vec3 pos = {0.0f, 0.0f, 0.0f};
    Vec3 scale = {1.0f, 1.0f, 1.0f};
    Quat rest{}, previous{};
};

enum class GroundStatus : uint8_t {
    Hit = 0,
    Miss = 1,
    Unknown = 2,
};

struct GroundSample {
    GroundStatus status = GroundStatus::Unknown;
    float y = 0.0f;                      // World Y of hit surface (metres) when status == Hit.
    Vec3 normal = {0.0f, 1.0f, 0.0f};    // World unit normal when status == Hit.
};

// World-down ray query from (x, y_top, z) downward by max_down metres.
using GroundQueryFn = GroundSample (*)(void* ctx, double x, double y_top, double z, float max_down);

// Per-joint hinge specification in rig/body space (degrees; 0 = collinear straight continuation).
struct HingeLimit {
    // Unit hinge axis of the REST pose in rig/body space (+X right, +Y up, +Z forward).
    // It is fixed to the joint above and carried along with it:
    //   axis_now = parent_now * conj(parent_rest) * axis,
    // with both rotations in rig space (parent_rest is the product of Joint::rest down to
    // the joint above). Never use it as a fixed rig axis once a leg has turned.
    // Kiln infers and normalizes the axis at load, requiring it for a straight rest chain.
    Vec3 axis = {-1.0f, 0.0f, 0.0f};
    float min_deg = -120.0f;      // Minimum signed planar bend angle (degrees).
    float max_deg = 120.0f;       // Maximum signed planar bend angle (degrees).
    // Coupled fold weight when shortening the leg (s > 0 folds/shortens, s < 0 opens/lengthens).
    // Sign follows right-hand rule around `axis` (for axis = (-1,0,0), + rotates child forward).
    float fold_weight = 0.0f;
};

struct LegConfig {
    int16_t joints[kMaxChainJoints] = {-1, -1, -1, -1, -1, -1};
    uint8_t joint_count = 0;      // Total joints in this leg chain (2..kMaxChainJoints).
    uint8_t ankle_index = 0;      // Index in [1..joint_count-1] solved by 1D fold + hip aim.
                                  // For a 5-joint hoofed leg (hip,elbow,knee,fetlock,hoof), ankle_index = 3.
                                  // For a 4-joint paw/claw leg, ankle_index = 3 (the foot itself).
    int16_t sole_joint = -1;      // Optional sole/contact joint index (-1 uses joints[joint_count-1]).
    uint8_t pair_group = 0;       // Longitudinal group: 0 = fore, 1 = hind (or 0..3 for 8-legged).
    uint8_t side = 0;             // Lateral side: 0 = left, 1 = right.
    bool sprawling = false;       // True for sprawling ball-hip legs (croc/turtle/scorpion).

    HingeLimit hinges[kMaxChainJoints] = {};  // Interior indices 1..joint_count-2.

    float rest_foot_height_m = 0.0f;  // Neutral planted end-joint Y in body space (<=0: auto-learn).
    float min_reach_m = 0.0f;         // Minimum hip-to-ankle chord (<=0: from hinge limits).
    float max_reach_m = 0.0f;         // Maximum hip-to-ankle chord (<=0: from hinge limits).
    float max_hip_swing_deg = 40.0f;  // Clamp on hip/shoulder aim rotation delta (degrees).
    float max_foot_pitch_deg = 24.0f; // Clamp on planted foot pitch slope alignment (degrees).
    float max_foot_roll_deg = 14.0f;  // Clamp on planted foot roll slope alignment (degrees).
    // Scales distal hinge fold weight (index 2 when ankle_index >= 3) while planted so
    // weight-bearing forelegs favor upper-joint bend over deep knee buckling.
    float stance_distal_fold_scale = 0.85f;
};

// Tuning in seconds, metres and degrees. Host controls which values change live.
struct LiveTuning {
    float swing_clearance_m = 0.06f;      // Clearance above mid-swing obstacles (metres).
    float max_extra_lift_m = 0.28f;       // Cap on added obstacle-clearance arc (metres).
    float plan_ahead_s = 0.45f;           // Initial swing duration estimate before stride 1 (seconds).
    float lift_threshold_m = 0.032f;      // Clip foot lift above floor to enter swing (metres).
    float land_threshold_m = 0.020f;      // Clip foot lift below which foot enters stance (metres).
    float target_smooth_rate = 10.0f;     // Landing height filter rate in early swing (1/s).
    float lock_phase = 0.75f;             // Swing phase [0..1] after which landing target freezes.
    float max_fold_deg_per_s = 340.0f;    // Rate limit on coupled fold parameter s (deg/s).
    float max_aim_deg_per_s = 260.0f;     // Rate limit on hip/shoulder aim delta (deg/s).
    float max_foot_deg_per_s = 320.0f;    // Rate limit on foot/hoof orientation delta (deg/s).
    float blend_in_s = 0.22f;             // Blend time when leaving an off state (seconds).
    float blend_out_s = 0.14f;            // Blend time when entering an off state (seconds).
    float level_deadzone_m = 0.008f;      // Vertical deadzone for bit-clean level ground (metres).
    float max_target_up_m = 0.50f;        // Soft cap on upward foot shift relative to clip (metres).
    float max_target_down_m = 0.45f;      // Soft cap on downward foot shift relative to clip (metres).
    float ray_start_above_m = 1.15f;      // Ray start height above hip/foot reference (metres).
    float ray_max_down_m = 2.60f;         // Downward ray span (metres).
    float stance_xz_lock = 0.65f;         // World-XZ plant lock strength on uneven ground [0..1].
    float max_stance_pull_m = 0.24f;      // Soft cap on planted world-XZ anchor offset from clip (metres).
    float foot_smooth_rate = 24.0f;      // Filter rate on the foot's vertical offset from the clip (1/s).
    float stance_ground_rate = 6.0f;     // Filter rate for ground height and normal under a standing foot (1/s).
    float max_ground_delta_m = 1.4f;     // Accepted ground hit above or below body_pos.y (metres).
    float swing_arc_smooth = 0.65f;      // Linear to smoothstep blend in the swing's vertical arc [0..1].
    float crest_lift_taper = 0.35f;      // Share of clip lift trimmed over a crest [0..0.8], preserving swing_clearance_m.
    float stance_release_phase = 0.22f;  // Fraction of swing to release the planted XZ offset after lift-off (0..0.5].
    float foot_align_phase = 0.35f;      // Windows at swing start and end for leaving and taking the ground slope (0..0.5].
    float foot_slope_weight = 1.0f;      // Strength of alignment to ground normal [0..1], zero keeps the clip.
    float clip_fold_speed_share = 0.18f; // Extra fold speed cap along the clip's motion as a share of joint speed [0..1].
    float min_fold_deg_per_s = 60.0f;    // Floor below which clip_fold_speed_share never throttles (deg/s).
    float max_fold_delta_deg = 90.0f;    // Cap on fold added to the clip's pose (degrees).
};

struct RigConfig {
    int leg_count = 0;
    LegConfig legs[kMaxLegs] = {};
    uint32_t off_states[kMaxOffStates] = {};
    int off_state_count = 0;
    LiveTuning tuning = {};
    LiveTuning leg_tuning[kMaxLegs] = {};
    bool per_leg = false;
    const LiveTuning& for_leg(int i) const noexcept { return per_leg ? leg_tuning[i] : tuning; }
};

struct FrameInput {
    Vec3d body_pos = {0.0, 0.0, 0.0};
    Quat body_rot = {0.0f, 0.0f, 0.0f, 1.0f};
    Vec3 body_scale = {1.0f, 1.0f, 1.0f};
    float dt_s = 1.0f / 60.0f;
    uint32_t state_id = 0;
    float weight = 1.0f;  // External blend multiplier [0..1].
    bool has_previous = false;
};

struct LegOutput {
    Vec3d land_world = {0.0, 0.0, 0.0};
    Vec3 land_normal = {0.0f, 1.0f, 0.0f};
    float land_dy = 0.0f;      // Planned landing Y minus current body_pos.y (metres).
    float swing_phase = 0.0f;  // 0 in stance, [0..1] across swing.
    bool land_valid = false;
    bool planted = true;
};

struct StepOutput {
    LegOutput legs[kMaxLegs] = {};
    int leg_count = 0;
    int rays_used = 0;
    // Planned body guidance for the back derived from fore/hind landing targets.
    float planned_body_dy = 0.0f;
    float planned_pitch_rad = 0.0f;  // Nose-up positive (radians).
    float planned_roll_rad = 0.0f;   // +X side higher positive (radians).
    bool plan_valid = false;
    bool active = false;
};

struct LegState {
    bool initialized = false;
    bool planted = true;
    float rest_foot_y = 0.0f;
    float swing_time_s = 0.0f;
    float est_swing_dur_s = 0.45f;
    float clip_peak_lift_m = 0.22f;
    float cur_swing_peak_m = 0.0f;
    float est_land_body_x = 0.0f;
    float est_land_body_z = 0.0f;
    bool has_land_body_xz = false;

    // Lift-off and landing heights in world coordinates.
    double lift_world_x = 0.0;
    double lift_world_z = 0.0;
    float lift_world_y = 0.0f;

    Vec3d land_world = {0.0, 0.0, 0.0};
    Vec3 land_normal = {0.0f, 1.0f, 0.0f};
    bool land_valid = false;

    // Obstacle clearance tracking across the current swing.
    float max_mid_ground_y = -1e6f;
    bool has_mid_ground = false;
    uint8_t probe_step = 0;

    // Planted world lock.
    Vec3d planted_world = {0.0, 0.0, 0.0};
    Vec3 planted_normal = {0.0f, 1.0f, 0.0f};
    bool planted_valid = false;
    float planted_age_s = 0.0f;

    // Rate-limited solver states (all relative to clip -> 0 on level ground).
    float prev_fold_s = 0.0f;
    Quat prev_aim_delta = {0.0f, 0.0f, 0.0f, 1.0f};
    Quat prev_foot_delta = {0.0f, 0.0f, 0.0f, 1.0f};
    float smooth_y_err = 0.0f;
    float smooth_ground_y = 0.0f;
    bool has_smooth_ground = false;
};

struct CreatureState {
    bool initialized = false;
    Vec3d prev_body_pos = {0.0, 0.0, 0.0};
    Vec3d smooth_body_pos = {0.0, 0.0, 0.0};
    Vec3 vel_world = {0.0f, 0.0f, 0.0f};
    float prev_yaw = 0.0f;
    float yaw_rate = 0.0f;
    float since_move_s = 0.0f;
    float active_weight = 1.0f;
    uint32_t prev_state_id = 0;
    uint8_t rr_cursor = 0;
    LegState legs[kMaxLegs] = {};
};

inline StepOutput step(const RigConfig& rig, CreatureState& state, const FrameInput& frame,
                       Joint* joints, int joint_count, GroundQueryFn query, void* query_ctx) noexcept;

}  // namespace kiln::leg_walk
