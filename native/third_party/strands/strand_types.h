// SPDX-License-Identifier: MIT
// Public contract for motion version 1. Include strand_pose.h for the implementation.
#pragma once
#include <cstdint>
#include <cstddef>
namespace kiln::strands::v1 {
inline constexpr unsigned MotionVersion = 1;
inline constexpr int Game = 102, Own = 153, MaxStrands = Own / 2, MaxColliders = 32;
struct Vec { float x=0, y=0, z=0; };
struct Joint {
    float turn[4]{0,0,0,1};
    float place[4]{};
    float size[4]{1,1,1,0};
};
static_assert(sizeof(Joint)==48);
struct Curve {
    float root, middle, tip;
    constexpr Curve(float all=0) : root(all),middle(all),tip(all) {}
    constexpr Curve(float a,float b,float c) : root(a),middle(b),tip(c) {}
};
struct Settings {
    Curve bendStiffness{14,10,7}, damping{9,6,4}, lag{.85f,1,1.2f};
    Curve gravityScale{1}, inertia{1}, wind{.5f}, radius{.006f}, cohesion{0};
    float delay=.14f;         // travel time of a bend from root to tip, seconds [0,0.5]
    float drag=1;             // response to relative air speed, multiplier [0,10]
    float angular=1;          // response to anchor rotation, multiplier [0,10]
    float maxSlope=.8f;       // soft limit on the free bend, tangent [0.01,4]
    float lift=0;             // conversion of vertical speed to forward bend, s/m [-4,4]
    Vec axisResponse{1,1,1};  // inertia response across/up/inward, each [0,32]
};
struct Strand {
    std::uint16_t rootJoint=0, tipJoint=0;
    Settings settings{};
    std::uint32_t colliderMask=0xffffffffu;
    std::int16_t support=-1;  // index in the combined collider array
    Vec outward{};            // bind model direction, zero asks the core to derive it
};
struct Collider {
    std::uint16_t jointA=0, jointB=0;
    Vec a{}, b{};
    float radius=.05f;
};
struct Set {
    int own=0, count=0, colliderCount=0;
    const std::int16_t* parents=nullptr;
    const Joint* bind=nullptr;
    const Strand* strands=nullptr;
    const Collider* colliders=nullptr;
    const Joint* rest=nullptr;
    unsigned version=MotionVersion;
};
struct World {
    double place[3]{};
    float turn[4]{0,0,0,1};
    float size[3]{1,1,1};
};
struct Input {
    double seconds=0;
    const Joint* game=nullptr;
    const Joint* rest=nullptr;
    World world{};
    Vec wind{};
    const float* thickness=nullptr;
};
enum class Verdict { ok, warning, refused };
struct Check {
    Verdict verdict=Verdict::ok;
    const char* field=nullptr;
    int index=-1;
    float low=0, high=0;
};
inline constexpr std::size_t state_alignment=16;
std::size_t state_size(const Set&) noexcept;
std::size_t workspace_size(const Set&) noexcept;
Check check(const Settings&) noexcept;
Check check(const Set&) noexcept;
Check configure(void* state, std::size_t bytes, const Set&) noexcept;
void start_from_rest(void* state) noexcept;
bool step(void* state, const Input&, Joint* ownOut, void* workspace) noexcept;
bool settings(const void* state, int strand, Settings& out) noexcept;
Check set(void* state, int strand, const Settings&) noexcept;
bool push(void* state, int joint, Vec impulse) noexcept;
void hold(void* state, bool pause) noexcept;
bool held(const void* state) noexcept;
} // namespace kiln::strands::v1
