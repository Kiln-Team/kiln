// SPDX-License-Identifier: MIT
// kiln.screen's effects between the world and the UI (world_pass.cpp, core.cpp) on a real GPU: no window, no game. frame_gpu.py drives it and
// plays the game: it owns the device and the command buffer (../../vfx/shaders/gpu/vfxgpu.cpp), draws the world before and the UI after, and
// calls in here where kiln.ui would call kiln.screen.
#include <vulkan/vulkan.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>

#include "../core.h"
#include "../world_pass.h"

namespace {
double g_now = 0;
std::string g_log;
std::unique_ptr<kscreen::Mixer> g_mixer;
std::unique_ptr<kscreen::WorldPass> g_pass;
KilnUiPreOverlay g_present{};
uint32_t g_most = ~0u;  // distances the graphics memory has room for: an array of more layers finds none

VKAPI_ATTR VkResult VKAPI_CALL create_image(VkDevice device, const VkImageCreateInfo* i, const VkAllocationCallbacks* a, VkImage* out) {
    if (i->format == VK_FORMAT_R16_SFLOAT && i->arrayLayers > g_most) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    return vkCreateImage(device, i, a, out);
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL device_proc(VkDevice device, const char* name) {
    return std::strcmp(name, "vkCreateImage") ? vkGetDeviceProcAddr(device, name) : reinterpret_cast<PFN_vkVoidFunction>(&create_image);
}
}  // namespace

extern "C" {
void wg_open(void* const* handles, uint32_t family) {
    g_present = {};
    g_present.size = sizeof g_present;
    g_present.instance = handles[0];
    g_present.physical_device = handles[1];
    g_present.device = handles[2];
    g_present.get_instance_proc_addr = reinterpret_cast<void*>(&vkGetInstanceProcAddr);
    g_present.get_device_proc_addr = reinterpret_cast<void*>(&device_proc);
    g_present.queue_family = family;
    g_most = ~0u;
    g_log.clear();
    g_mixer = std::make_unique<kscreen::Mixer>();
    g_pass = std::make_unique<kscreen::WorldPass>([](int, const char* text) { g_log += std::string(text) + "\n"; }, [] { return g_now; });
}
void wg_close(void) {
    g_pass->gone(g_present.device);
    g_pass.reset();
}
uint32_t wg_effect_size(void) { return sizeof(KilnScreenEffect); }
void wg_defaults(KilnScreenEffect* e) { *e = kiln_screen_effect_defaults(); }
uint32_t wg_play(const KilnScreenEffect* e) { return g_mixer->play(1, *e); }
int wg_stop(uint32_t h, int immediate) { return g_mixer->stop(h, immediate != 0); }
void wg_stop_all(void) { g_mixer->clear(); }
int wg_playing(uint32_t h) { return g_mixer->playing(h); }
void wg_most(uint32_t distances) { g_most = distances; }
void wg_clock(double seconds) { g_now = seconds; }

// One present. wait: presents until all that was asked for is there; 0: it never got there.
int wg_present(int wait) {
    for (int i = 0; i < 2500; ++i) {
        g_pass->prepare(g_present);
        if (!wait || !g_pass->status().building || g_pass->off()) return !g_pass->off();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return 0;
}
void wg_depth(const KilnFinishedDepth* p) { g_pass->depth(*p, *g_mixer); }
void wg_picture(const KilnFinishedPicture* p) { g_pass->picture(*p, *g_mixer); }
int wg_release(uint64_t completed) { return g_pass->release(completed); }
void wg_status(uint64_t* frames, uint64_t* skipped, float* gpu_ms, int* off) {
    const kscreen::WorldStatus s = g_pass->status();
    *frames = s.frames;
    *skipped = s.skipped;
    *gpu_ms = s.gpu_ms;
    *off = s.off;
}
const char* wg_log(void) { return g_log.c_str(); }
}
