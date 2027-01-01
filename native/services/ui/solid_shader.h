// SPDX-License-Identifier: MIT
// kiln.ui: solid materials' hooks in the game's Model_GBuffer_*GpuCulling2* passes (solid_shader.cpp; Kiln 1.1,
// docs/kiln/modding/materials.md, docs/re/shaders.md 8).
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

struct Shader {
    uint64_t orig_size = 0;
    uint64_t orig_hash = 0;
    uint64_t grafted_hash = 0;
    bool operator==(const Shader& other) const {
        return orig_size == other.orig_size && orig_hash == other.orig_hash && grafted_hash == other.grafted_hash;
    }
};

enum class GraftResult {
    not_gbuffer,  // not a Model_GBuffer_*GpuCulling2* fragment shader
    skipped,      // no solid surface module active this start
    off_listed,   // this (orig_size, orig_hash, grafted_hash) failed in the driver before
    refused,      // kiln.vfx refused the G-buffer shader (why set)
    grafted,      // out_words holds the grafted SPIR-V
};

// First valid candidate decides for the session, before reading or grafting.
bool wanted();

// Fast header filter (Fragment + ArrayStride 244 + ArrayStride 128); caller guards game memory with SEH.
bool candidate(const uint32_t* words, size_t count);

// Calls kiln.internal.vfx.solid::graft on base_words (stock, or pre-patched by glow/mark/overlay) without notifying
// capability subscribers (safe under shader_swap's lock). Call report_graft() after releasing the lock.
GraftResult graft(uint64_t orig_size, uint64_t orig_hash, const uint32_t* base_words, size_t base_count,
                  std::vector<uint32_t>* out_words, uint64_t* out_grafted_hash, std::string* why);
void report_graft(GraftResult result, uint64_t orig_size, const std::string& why);

void incomplete_hooks();
bool can_retry(VkDevice device, PFN_vkGetDeviceProcAddr gdpa, bool pipeline);

void grafted(uint64_t orig_size, size_t grafted_bytes);
void runs(uint64_t orig_size, size_t grafted_bytes);
void driver_refused(Shader shader, VkResult result);

// Multi-thread crash marker (kiln/state/solid-surface-patch.trying): active only while on disk.
class Attempt {
    Shader shader_{};
    bool active_ = false;
public:
    explicit Attempt(Shader shader);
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
