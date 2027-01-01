// SPDX-License-Identifier: MIT
// kiln.ui: solid materials' hooks in the game's Model_GBuffer_*GpuCulling2* passes, and what they cut (KILN_CUT, since 1.1.1) in its
// depth and shadow passes (solid_shader.cpp; Kiln 1.1, docs/kiln/modding/materials.md, docs/re/shaders.md 8).
// The grafted copy composes on top of mesh_glow / subsurface_mark / overlay_patch inside mesh_glow_shader.cpp,
// with its own 4-layer safety (structural match, kiln/state/solid-surface-patch.off, solid-surface-patch.trying,
// kiln.json ui.solidSurfacePatch / KILN_SOLID_SURFACE_PATCH) so a solid shader refusal never disables the inner layers.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

namespace kui::solid {

constexpr uint32_t kGraftVersion = 1;

// The two things that happen to a solid material's shaders, each with a row of its own. They share the switch, the files and the marker.
enum class Part : uint32_t {
    look,  // the G-buffer pass: vfx.surface_solid
    cut,   // the depth and shadow passes: vfx.surface_cut. Eight shaders that only make sense together: one refused, and all of them are off
};

struct Shader {
    uint64_t orig_size = 0;
    uint64_t orig_hash = 0;
    uint64_t grafted_hash = 0;  // of the grafted shader. Part::cut: KilnVfxSolidStatus::cut_hash, so that one record speaks for all of them
    Part part = Part::look;
    uint32_t pass = 0;  // Part::cut: where it goes (KILN_VFX_SOLID_DEPTH, _SHADOW, _SHADOW_GEOMETRY)
    bool operator==(const Shader& other) const {
        return orig_size == other.orig_size && orig_hash == other.orig_hash && grafted_hash == other.grafted_hash;
    }
};

enum class GraftResult {
    not_gbuffer,  // no shader that takes a graft: neither the G-buffer's nor, while something cuts, one of the depth and shadow passes
    skipped,      // no solid surface module active this start
    off_listed,   // this (orig_size, orig_hash, grafted_hash) failed in the driver before
    refused,      // kiln.vfx refused the shader (why set)
    grafted,      // out_words holds the grafted SPIR-V
};

// First valid candidate decides for the session, before reading or grafting.
bool wanted();

// After wanted(): a material cuts holes this start, and nothing has turned that off. While it is false, no vertex or mesh shader is looked at.
bool cuts();

// Fast header filter (Fragment, with `geometry` Vertex and MeshEXT too, + ArrayStride 244 + ArrayStride 128); caller guards game memory with SEH.
bool candidate(const uint32_t* words, size_t count, bool geometry);

// Calls kiln.internal.vfx.solid::graft on base_words (stock, or pre-patched by glow/mark/overlay) without notifying
// capability subscribers (safe under shader_swap's lock). *shader is what was grafted or refused: its part too. Call report_graft() after
// releasing the lock.
GraftResult graft(uint64_t orig_size, uint64_t orig_hash, const uint32_t* base_words, size_t base_count,
                  std::vector<uint32_t>* out_words, Shader* shader, std::string* why);
void report_graft(GraftResult result, const Shader& shader, const std::string& why);

void incomplete_hooks();
bool can_retry(VkDevice device, PFN_vkGetDeviceProcAddr gdpa, bool pipeline, Part part);

void grafted(const Shader& shader);
void runs(const Shader& shader, size_t grafted_bytes);
void driver_refused(const Shader& shader, VkResult result);

// Multi-thread crash marker (kiln/state/solid-surface-patch.trying): active only while on disk. Names every shader the driver is given.
class Attempt {
    std::vector<Shader> shaders_;
    bool active_ = false;
public:
    explicit Attempt(const Shader& shader) : Attempt(std::vector<Shader>{shader}) {}
    explicit Attempt(std::vector<Shader> shaders);
    ~Attempt();
    Attempt(const Attempt&) = delete;
    Attempt& operator=(const Attempt&) = delete;
    explicit operator bool() const { return active_; }
};

extern std::atomic<bool> watch;
void present();
inline void after_present() {
    if (watch.load(std::memory_order_relaxed)) present();
}

}  // namespace kui::solid
