// SPDX-License-Identifier: MIT
// kiln.ui's way to get the game's memory back into graphics memory (vram_return.h), on a real NVIDIA card. No game, no
// window. It drives the files that ship: the same conditions, the same rule, the same ask.
//
// A "holder" (this program again, as a second process) fills the card. The "player", a device that turns on what the game
// turns on, then takes 6.8 GB in the game's sizes and priorities, so that part of it ends up in normal memory. Then the
// holder ends, stays, gives part of it back, or a second one comes. Every block's read speed is measured before and after.
//
//   --mode calibrate   only the two speeds: graphics memory and normal memory
//   --mode watch       Kiln does nothing (to compare with)
//   --mode rule        vram_return.h after every frame, as vk.cpp calls it after every present
//
// Exit codes: 0 the run is complete (the numbers are in RESULT; this program does not judge them), 1 an error, 2 no block
// became slow although the card was full, 77 no Vulkan, no NVIDIA card or not the extensions here (skipped).

#define VK_NO_PROTOTYPES
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#else
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <vulkan/vulkan.h>
#include "../vram_return.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

using kui::vram::kMiB;
constexpr uint64_t kMeasureBytes = 64ull * kMiB;   // >> 6 MiB L2 cache on RTX 3080 Ti
constexpr uint64_t kBusyBytesPerBlock = 4ull * kMiB;
constexpr uint32_t kWorkgroups = 512u;
constexpr uint64_t kDesktopReserveMiB = 384ull;    // leave > 300 MiB free for desktop

std::atomic<bool> g_stop{false};

#ifdef _WIN32
BOOL WINAPI ctrl_handler(DWORD) {
    g_stop.store(true);
    return TRUE;
}
#else
void sig_handler(int) {
    g_stop.store(true);
}
#endif

double sec_since(Clock::time_point t0) {
    return std::chrono::duration<double>(Clock::now() - t0).count();
}

double median_of(std::vector<double> v) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    size_t n = v.size();
    return (n & 1) ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

// Compute shader: reads num_strips strips of count_vec4 uvec4s spaced by strip_stride_vec4
// starting at base_vec4, sums all uint lanes, and atomicAdds the workgroup sum to OutBuf.accum.
// Compiled with: glslc -O --target-env=vulkan1.1
//
// #version 450
// layout(local_size_x = 256, local_size_y = 1, local_size_z = 1) in;
// layout(std430, set = 0, binding = 0) readonly buffer SrcBuf { uvec4 data[]; };
// layout(std430, set = 0, binding = 1) buffer OutBuf { uint accum; };
// layout(push_constant) uniform PC {
//     uint base_vec4; uint count_vec4; uint strip_stride_vec4; uint num_strips;
// } pc;
// shared uint s_sum[256];
// void main() {
//     uint tid = gl_LocalInvocationID.x, gid = gl_WorkGroupID.x, nwg = gl_NumWorkGroups.x;
//     uint acc = 0u, stride = nwg * 256u;
//     for (uint s = 0u; s < pc.num_strips; ++s) {
//         uint strip_base = pc.base_vec4 + s * pc.strip_stride_vec4;
//         for (uint i = gid * 256u + tid; i < pc.count_vec4; i += stride) {
//             uvec4 v = data[strip_base + i];
//             acc += v.x + v.y + v.z + v.w;
//         }
//     }
//     s_sum[tid] = acc; barrier();
//     for (uint off = 128u; off > 0u; off >>= 1u) {
//         if (tid < off) s_sum[tid] += s_sum[tid + off];
//         barrier();
//     }
//     if (tid == 0u) atomicAdd(accum, s_sum[0]);
// }
static const uint32_t kReadShaderSpv[] = {
    0x07230203u, 0x00010300u, 0x000d000bu, 0x000000a3u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu,
    0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x0008000fu, 0x00000005u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x0000000bu, 0x00000011u, 0x00000015u,
    0x00060010u, 0x00000004u, 0x00000011u, 0x00000100u, 0x00000001u, 0x00000001u, 0x00040047u, 0x0000000bu,
    0x0000000bu, 0x0000001bu, 0x00040047u, 0x00000011u, 0x0000000bu, 0x0000001au, 0x00040047u, 0x00000015u,
    0x0000000bu, 0x00000018u, 0x00030047u, 0x00000024u, 0x00000002u, 0x00050048u, 0x00000024u, 0x00000000u,
    0x00000023u, 0x00000000u, 0x00050048u, 0x00000024u, 0x00000001u, 0x00000023u, 0x00000004u, 0x00050048u,
    0x00000024u, 0x00000002u, 0x00000023u, 0x00000008u, 0x00050048u, 0x00000024u, 0x00000003u, 0x00000023u,
    0x0000000cu, 0x00040047u, 0x0000004au, 0x00000006u, 0x00000010u, 0x00030047u, 0x0000004bu, 0x00000002u,
    0x00040048u, 0x0000004bu, 0x00000000u, 0x00000018u, 0x00050048u, 0x0000004bu, 0x00000000u, 0x00000023u,
    0x00000000u, 0x00030047u, 0x0000004du, 0x00000018u, 0x00040047u, 0x0000004du, 0x00000021u, 0x00000000u,
    0x00040047u, 0x0000004du, 0x00000022u, 0x00000000u, 0x00030047u, 0x0000008fu, 0x00000002u, 0x00050048u,
    0x0000008fu, 0x00000000u, 0x00000023u, 0x00000000u, 0x00040047u, 0x00000091u, 0x00000021u, 0x00000001u,
    0x00040047u, 0x00000091u, 0x00000022u, 0x00000000u, 0x00040047u, 0x00000097u, 0x0000000bu, 0x00000019u,
    0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00040015u, 0x00000006u, 0x00000020u,
    0x00000000u, 0x00040017u, 0x00000009u, 0x00000006u, 0x00000003u, 0x00040020u, 0x0000000au, 0x00000001u,
    0x00000009u, 0x0004003bu, 0x0000000au, 0x0000000bu, 0x00000001u, 0x0004002bu, 0x00000006u, 0x0000000cu,
    0x00000000u, 0x00040020u, 0x0000000du, 0x00000001u, 0x00000006u, 0x0004003bu, 0x0000000au, 0x00000011u,
    0x00000001u, 0x0004003bu, 0x0000000au, 0x00000015u, 0x00000001u, 0x0004002bu, 0x00000006u, 0x0000001bu,
    0x00000100u, 0x0006001eu, 0x00000024u, 0x00000006u, 0x00000006u, 0x00000006u, 0x00000006u, 0x00040020u,
    0x00000025u, 0x00000009u, 0x00000024u, 0x0004003bu, 0x00000025u, 0x00000026u, 0x00000009u, 0x00040015u,
    0x00000027u, 0x00000020u, 0x00000001u, 0x0004002bu, 0x00000027u, 0x00000028u, 0x00000003u, 0x00040020u,
    0x00000029u, 0x00000009u, 0x00000006u, 0x00020014u, 0x0000002cu, 0x0004002bu, 0x00000027u, 0x0000002fu,
    0x00000000u, 0x0004002bu, 0x00000027u, 0x00000033u, 0x00000002u, 0x0004002bu, 0x00000027u, 0x00000043u,
    0x00000001u, 0x00040017u, 0x00000047u, 0x00000006u, 0x00000004u, 0x0003001du, 0x0000004au, 0x00000047u,
    0x0003001eu, 0x0000004bu, 0x0000004au, 0x00040020u, 0x0000004cu, 0x0000000cu, 0x0000004bu, 0x0004003bu,
    0x0000004cu, 0x0000004du, 0x0000000cu, 0x00040020u, 0x00000051u, 0x0000000cu, 0x00000047u, 0x0004002bu,
    0x00000006u, 0x00000056u, 0x00000001u, 0x0004002bu, 0x00000006u, 0x0000005au, 0x00000002u, 0x0004001cu,
    0x00000069u, 0x00000006u, 0x0000001bu, 0x00040020u, 0x0000006au, 0x00000004u, 0x00000069u, 0x0004003bu,
    0x0000006au, 0x0000006bu, 0x00000004u, 0x00040020u, 0x0000006eu, 0x00000004u, 0x00000006u, 0x0004002bu,
    0x00000006u, 0x00000070u, 0x00000108u, 0x0004002bu, 0x00000006u, 0x00000072u, 0x00000080u, 0x0003001eu,
    0x0000008fu, 0x00000006u, 0x00040020u, 0x00000090u, 0x0000000cu, 0x0000008fu, 0x0004003bu, 0x00000090u,
    0x00000091u, 0x0000000cu, 0x00040020u, 0x00000092u, 0x0000000cu, 0x00000006u, 0x0006002cu, 0x00000009u,
    0x00000097u, 0x0000001bu, 0x00000056u, 0x00000056u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u,
    0x00000003u, 0x000200f8u, 0x00000005u, 0x00050041u, 0x0000000du, 0x0000000eu, 0x0000000bu, 0x0000000cu,
    0x0004003du, 0x00000006u, 0x0000000fu, 0x0000000eu, 0x00050041u, 0x0000000du, 0x00000012u, 0x00000011u,
    0x0000000cu, 0x0004003du, 0x00000006u, 0x00000013u, 0x00000012u, 0x00050041u, 0x0000000du, 0x00000016u,
    0x00000015u, 0x0000000cu, 0x0004003du, 0x00000006u, 0x00000017u, 0x00000016u, 0x00050084u, 0x00000006u,
    0x0000001cu, 0x00000017u, 0x0000001bu, 0x000200f9u, 0x0000001eu, 0x000200f8u, 0x0000001eu, 0x000700f5u,
    0x00000006u, 0x0000009du, 0x0000000cu, 0x00000005u, 0x000000a2u, 0x00000021u, 0x000700f5u, 0x00000006u,
    0x0000009cu, 0x0000000cu, 0x00000005u, 0x00000068u, 0x00000021u, 0x00050041u, 0x00000029u, 0x0000002au,
    0x00000026u, 0x00000028u, 0x0004003du, 0x00000006u, 0x0000002bu, 0x0000002au, 0x000500b0u, 0x0000002cu,
    0x0000002du, 0x0000009cu, 0x0000002bu, 0x000400f6u, 0x00000020u, 0x00000021u, 0x00000000u, 0x000400fau,
    0x0000002du, 0x0000001fu, 0x00000020u, 0x000200f8u, 0x0000001fu, 0x00050041u, 0x00000029u, 0x00000030u,
    0x00000026u, 0x0000002fu, 0x0004003du, 0x00000006u, 0x00000031u, 0x00000030u, 0x00050041u, 0x00000029u,
    0x00000034u, 0x00000026u, 0x00000033u, 0x0004003du, 0x00000006u, 0x00000035u, 0x00000034u, 0x00050084u,
    0x00000006u, 0x00000036u, 0x0000009cu, 0x00000035u, 0x00050080u, 0x00000006u, 0x00000037u, 0x00000031u,
    0x00000036u, 0x00050084u, 0x00000006u, 0x0000003au, 0x00000013u, 0x0000001bu, 0x00050080u, 0x00000006u,
    0x0000003cu, 0x0000003au, 0x0000000fu, 0x000200f9u, 0x0000003du, 0x000200f8u, 0x0000003du, 0x000700f5u,
    0x00000006u, 0x000000a2u, 0x0000009du, 0x0000001fu, 0x00000063u, 0x0000003eu, 0x000700f5u, 0x00000006u,
    0x000000a0u, 0x0000003cu, 0x0000001fu, 0x00000066u, 0x0000003eu, 0x00050041u, 0x00000029u, 0x00000044u,
    0x00000026u, 0x00000043u, 0x0004003du, 0x00000006u, 0x00000045u, 0x00000044u, 0x000500b0u, 0x0000002cu,
    0x00000046u, 0x000000a0u, 0x00000045u, 0x000400f6u, 0x0000003fu, 0x0000003eu, 0x00000000u, 0x000400fau,
    0x00000046u, 0x0000003eu, 0x0000003fu, 0x000200f8u, 0x0000003eu, 0x00050080u, 0x00000006u, 0x00000050u,
    0x00000037u, 0x000000a0u, 0x00060041u, 0x00000051u, 0x00000052u, 0x0000004du, 0x0000002fu, 0x00000050u,
    0x0004003du, 0x00000047u, 0x00000053u, 0x00000052u, 0x00050051u, 0x00000006u, 0x00000055u, 0x00000053u,
    0x00000000u, 0x00050051u, 0x00000006u, 0x00000058u, 0x00000053u, 0x00000001u, 0x00050080u, 0x00000006u,
    0x00000059u, 0x00000055u, 0x00000058u, 0x00050051u, 0x00000006u, 0x0000005cu, 0x00000053u, 0x00000002u,
    0x00050080u, 0x00000006u, 0x0000005du, 0x00000059u, 0x0000005cu, 0x00050051u, 0x00000006u, 0x00000060u,
    0x00000053u, 0x00000003u, 0x00050080u, 0x00000006u, 0x00000061u, 0x0000005du, 0x00000060u, 0x00050080u,
    0x00000006u, 0x00000063u, 0x000000a2u, 0x00000061u, 0x00050080u, 0x00000006u, 0x00000066u, 0x000000a0u,
    0x0000001cu, 0x000200f9u, 0x0000003du, 0x000200f8u, 0x0000003fu, 0x000200f9u, 0x00000021u, 0x000200f8u,
    0x00000021u, 0x00050080u, 0x00000006u, 0x00000068u, 0x0000009cu, 0x00000043u, 0x000200f9u, 0x0000001eu,
    0x000200f8u, 0x00000020u, 0x00050041u, 0x0000006eu, 0x0000006fu, 0x0000006bu, 0x0000000fu, 0x0003003eu,
    0x0000006fu, 0x0000009du, 0x000400e0u, 0x0000005au, 0x0000005au, 0x00000070u, 0x000200f9u, 0x00000073u,
    0x000200f8u, 0x00000073u, 0x000700f5u, 0x00000006u, 0x0000009eu, 0x00000072u, 0x00000020u, 0x0000008au,
    0x00000076u, 0x000500acu, 0x0000002cu, 0x00000079u, 0x0000009eu, 0x0000000cu, 0x000400f6u, 0x00000075u,
    0x00000076u, 0x00000000u, 0x000400fau, 0x00000079u, 0x00000074u, 0x00000075u, 0x000200f8u, 0x00000074u,
    0x000500b0u, 0x0000002cu, 0x0000007cu, 0x0000000fu, 0x0000009eu, 0x000300f7u, 0x0000007eu, 0x00000000u,
    0x000400fau, 0x0000007cu, 0x0000007du, 0x0000007eu, 0x000200f8u, 0x0000007du, 0x00050080u, 0x00000006u,
    0x00000082u, 0x0000000fu, 0x0000009eu, 0x00050041u, 0x0000006eu, 0x00000083u, 0x0000006bu, 0x00000082u,
    0x0004003du, 0x00000006u, 0x00000084u, 0x00000083u, 0x0004003du, 0x00000006u, 0x00000086u, 0x0000006fu,
    0x00050080u, 0x00000006u, 0x00000087u, 0x00000086u, 0x00000084u, 0x0003003eu, 0x0000006fu, 0x00000087u,
    0x000200f9u, 0x0000007eu, 0x000200f8u, 0x0000007eu, 0x000400e0u, 0x0000005au, 0x0000005au, 0x00000070u,
    0x000200f9u, 0x00000076u, 0x000200f8u, 0x00000076u, 0x000500c2u, 0x00000006u, 0x0000008au, 0x0000009eu,
    0x00000056u, 0x000200f9u, 0x00000073u, 0x000200f8u, 0x00000075u, 0x000500aau, 0x0000002cu, 0x0000008cu,
    0x0000000fu, 0x0000000cu, 0x000300f7u, 0x0000008eu, 0x00000000u, 0x000400fau, 0x0000008cu, 0x0000008du,
    0x0000008eu, 0x000200f8u, 0x0000008du, 0x00050041u, 0x00000092u, 0x00000093u, 0x00000091u, 0x0000002fu,
    0x00050041u, 0x0000006eu, 0x00000094u, 0x0000006bu, 0x0000002fu, 0x0004003du, 0x00000006u, 0x00000095u,
    0x00000094u, 0x000700eau, 0x00000006u, 0x00000096u, 0x00000093u, 0x00000056u, 0x0000000cu, 0x00000095u,
    0x000200f9u, 0x0000008eu, 0x000200f8u, 0x0000008eu, 0x000100fdu, 0x00010038u,
};

struct PushConstants {
    uint32_t base_vec4;
    uint32_t count_vec4;
    uint32_t strip_stride_vec4;
    uint32_t num_strips;
};

#define VK_INST_FNS(X)                                                                                        \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties)                       \
    X(vkGetPhysicalDeviceProperties2) X(vkGetPhysicalDeviceFeatures2)                                         \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceMemoryProperties2)                            \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkEnumerateDeviceExtensionProperties)                       \
    X(vkCreateDevice) X(vkGetDeviceProcAddr)

#define VK_DEV_FNS(X)                                                                                         \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkDeviceWaitIdle) X(vkQueueSubmit) X(vkQueueWaitIdle)            \
    X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements)                                     \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkBindBufferMemory) X(vkMapMemory) X(vkUnmapMemory)                 \
    X(vkCreateShaderModule) X(vkDestroyShaderModule)                                                          \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout)                                            \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout)                                                      \
    X(vkCreateComputePipelines) X(vkDestroyPipeline)                                                          \
    X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool)                                                      \
    X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets)                                                     \
    X(vkCreateCommandPool) X(vkDestroyCommandPool)                                                            \
    X(vkAllocateCommandBuffers) X(vkResetCommandBuffer) X(vkBeginCommandBuffer) X(vkEndCommandBuffer)         \
    X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdDispatch)                    \
    X(vkCmdFillBuffer) X(vkCmdPipelineBarrier) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp)                  \
    X(vkCreateQueryPool) X(vkDestroyQueryPool) X(vkGetQueryPoolResults)                                       \
    X(vkCreateFence) X(vkDestroyFence) X(vkResetFences) X(vkWaitForFences)

struct VkLib {
#ifdef _WIN32
    HMODULE mod = nullptr;
#else
    void* mod = nullptr;
#endif
    PFN_vkGetInstanceProcAddr gipa = nullptr;

    bool load() {
#ifdef _WIN32
        mod = LoadLibraryA("vulkan-1.dll");
        if (!mod) return false;
        gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(mod, "vkGetInstanceProcAddr"));
#else
        mod = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!mod) return false;
        gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(mod, "vkGetInstanceProcAddr"));
#endif
        return gipa != nullptr;
    }

    ~VkLib() {
        if (!mod) return;
#ifdef _WIN32
        FreeLibrary(mod);
#else
        dlclose(mod);
#endif
    }
};

struct Block {
    uint64_t size = 0;
    uint64_t alloc_size = 0;
    float priority = 0.5f;
    uint32_t mem_type = 0;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkBuffer buf = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    bool slow = false;
    double last_gbps = 0.0;
};

struct Budget {
    uint64_t budget = 0;
    uint64_t usage = 0;
    uint64_t headroom() const { return budget > usage ? budget - usage : 0; }
};

struct VkCtx {
    VkLib lib;
    VkInstance inst = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t qfamily = 0;
    uint32_t ts_valid_bits = 0;
    float ts_period_ns = 1.0f;

#define DECL(n) PFN_##n n = nullptr;
    VK_INST_FNS(DECL)
    VK_DEV_FNS(DECL)
#undef DECL
    kui::vram::Target target{};               // what vk.cpp keeps for the game's device
    kui::vram::Why why = kui::vram::Why::no_functions;

    VkPhysicalDeviceProperties props{};
    VkPhysicalDeviceDriverProperties drv_props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceMemoryProperties mem_props{};
    uint32_t vram_heap = UINT32_MAX;
    uint32_t vram_type = UINT32_MAX;
    uint32_t host_type = UINT32_MAX;
    bool has_budget = false;
    bool has_priority = false;
    bool has_pageable = false;
    bool enabled_priority = false;

    VkShaderModule shader = VK_NULL_HANDLE;
    VkDescriptorSetLayout ds_layout = VK_NULL_HANDLE;
    VkPipelineLayout pipe_layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDescriptorPool ds_pool = VK_NULL_HANDLE;
    VkCommandPool cmd_pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd_one = VK_NULL_HANDLE;
    VkCommandBuffer cmd_busy = VK_NULL_HANDLE;
    VkQueryPool query_pool = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;

    VkBuffer accum_buf = VK_NULL_HANDLE;
    VkDeviceMemory accum_mem = VK_NULL_HANDLE;
    uint32_t* accum_ptr = nullptr;
    Block warmup_blk{};

    std::vector<Block> blocks;
    uint64_t frame_counter = 0;

    ~VkCtx() { destroy(); }

    void free_block(Block& b) {
        if (!dev) return;
        if (b.buf) { vkDestroyBuffer(dev, b.buf, nullptr); b.buf = VK_NULL_HANDLE; }
        if (b.mem) { vkFreeMemory(dev, b.mem, nullptr); b.mem = VK_NULL_HANDLE; }
    }

    void free_all_blocks() {
        if (dev && vkDeviceWaitIdle) vkDeviceWaitIdle(dev);
        for (auto& b : blocks) free_block(b);
        blocks.clear();
    }

    void destroy() {
        if (dev) {
            if (vkDeviceWaitIdle) vkDeviceWaitIdle(dev);
            free_all_blocks();
            free_block(warmup_blk);
            if (accum_ptr && accum_mem && vkUnmapMemory) { vkUnmapMemory(dev, accum_mem); accum_ptr = nullptr; }
            if (accum_buf) { vkDestroyBuffer(dev, accum_buf, nullptr); accum_buf = VK_NULL_HANDLE; }
            if (accum_mem) { vkFreeMemory(dev, accum_mem, nullptr); accum_mem = VK_NULL_HANDLE; }
            if (fence) { vkDestroyFence(dev, fence, nullptr); fence = VK_NULL_HANDLE; }
            if (query_pool) { vkDestroyQueryPool(dev, query_pool, nullptr); query_pool = VK_NULL_HANDLE; }
            if (cmd_pool) { vkDestroyCommandPool(dev, cmd_pool, nullptr); cmd_pool = VK_NULL_HANDLE; }
            if (ds_pool) { vkDestroyDescriptorPool(dev, ds_pool, nullptr); ds_pool = VK_NULL_HANDLE; }
            if (pipeline) { vkDestroyPipeline(dev, pipeline, nullptr); pipeline = VK_NULL_HANDLE; }
            if (pipe_layout) { vkDestroyPipelineLayout(dev, pipe_layout, nullptr); pipe_layout = VK_NULL_HANDLE; }
            if (ds_layout) { vkDestroyDescriptorSetLayout(dev, ds_layout, nullptr); ds_layout = VK_NULL_HANDLE; }
            if (shader) { vkDestroyShaderModule(dev, shader, nullptr); shader = VK_NULL_HANDLE; }
            if (vkDestroyDevice) vkDestroyDevice(dev, nullptr);
            dev = VK_NULL_HANDLE;
        }
        if (inst) {
            if (vkDestroyInstance) vkDestroyInstance(inst, nullptr);
            inst = VK_NULL_HANDLE;
        }
    }

    // Returns 0 on success, 77 if skipped (no Vulkan/GPU/exts), 1 on error.
    int init(bool want_pageable, bool require_pageable, bool want_priority, int gpu_index, bool quiet) {
        if (!lib.load()) {
            if (!quiet) std::printf("vram_return: no Vulkan loader here: skipped\n");
            return 77;
        }
        auto create_inst = reinterpret_cast<PFN_vkCreateInstance>(lib.gipa(VK_NULL_HANDLE, "vkCreateInstance"));
        if (!create_inst) {
            if (!quiet) std::printf("vram_return: vkCreateInstance missing: skipped\n");
            return 77;
        }
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName = "vram_return_gpu_test";
        app.apiVersion = VK_API_VERSION_1_3;
        VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ici.pApplicationInfo = &app;
        if (create_inst(&ici, nullptr, &inst) != VK_SUCCESS) {
            if (!quiet) std::printf("vram_return: vkCreateInstance(1.3) failed: skipped\n");
            return 77;
        }
#define LOAD_I(n) n = reinterpret_cast<PFN_##n>(lib.gipa(inst, #n)); if (!n) { if (!quiet) std::printf("vram_return: missing %s\n", #n); return 77; }
        VK_INST_FNS(LOAD_I)
#undef LOAD_I

        uint32_t dev_count = 0;
        if (vkEnumeratePhysicalDevices(inst, &dev_count, nullptr) != VK_SUCCESS || dev_count == 0) {
            if (!quiet) std::printf("vram_return: no Vulkan physical device: skipped\n");
            return 77;
        }
        std::vector<VkPhysicalDevice> phys_list(dev_count);
        if (vkEnumeratePhysicalDevices(inst, &dev_count, phys_list.data()) != VK_SUCCESS) return 77;

        int picked = -1;
        if (gpu_index >= 0 && gpu_index < static_cast<int>(dev_count)) {
            picked = gpu_index;
        } else {
            for (uint32_t i = 0; i < dev_count; ++i) {
                VkPhysicalDeviceProperties p{};
                vkGetPhysicalDeviceProperties(phys_list[i], &p);
                if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) { picked = static_cast<int>(i); break; }
            }
            if (picked < 0) {
                for (uint32_t i = 0; i < dev_count; ++i) {
                    VkPhysicalDeviceProperties p{};
                    vkGetPhysicalDeviceProperties(phys_list[i], &p);
                    if (p.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU) { picked = static_cast<int>(i); break; }
                }
            }
        }
        if (picked < 0) {
            if (!quiet) std::printf("vram_return: only CPU/software Vulkan device here: skipped\n");
            return 77;
        }
        phys = phys_list[static_cast<size_t>(picked)];

        VkPhysicalDeviceProperties2 props2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        props2.pNext = &drv_props;
        vkGetPhysicalDeviceProperties2(phys, &props2);
        props = props2.properties;
        ts_period_ns = props.limits.timestampPeriod;

        uint32_t ext_count = 0;
        vkEnumerateDeviceExtensionProperties(phys, nullptr, &ext_count, nullptr);
        std::vector<VkExtensionProperties> exts(ext_count);
        vkEnumerateDeviceExtensionProperties(phys, nullptr, &ext_count, exts.data());
        auto has_ext = [&](const char* name) {
            for (const auto& e : exts) if (std::strcmp(e.extensionName, name) == 0) return true;
            return false;
        };
        has_budget = has_ext(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        has_priority = has_ext(VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME);
        has_pageable = has_ext(VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME);

        VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT q_pageable{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT};
        VkPhysicalDeviceMemoryPriorityFeaturesEXT q_prio{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT};
        VkPhysicalDeviceFeatures2 q_feats{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        q_feats.pNext = &q_prio;
        q_prio.pNext = &q_pageable;
        vkGetPhysicalDeviceFeatures2(phys, &q_feats);

        if (!has_budget) {
            if (!quiet) std::printf("vram_return: VK_EXT_memory_budget unsupported on %s: skipped\n", props.deviceName);
            return 77;
        }
        if (want_priority && (!has_priority || !q_prio.memoryPriority)) {
            if (!quiet) std::printf("vram_return: VK_EXT_memory_priority unsupported on %s: skipped\n", props.deviceName);
            return 77;
        }
        if (require_pageable && (!has_pageable || !q_pageable.pageableDeviceLocalMemory)) {
            if (!quiet) std::printf("vram_return: VK_EXT_pageable_device_local_memory unsupported on %s: skipped\n", props.deviceName);
            return 77;
        }

        uint32_t qcount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(phys, &qcount, nullptr);
        std::vector<VkQueueFamilyProperties> qprops(qcount);
        vkGetPhysicalDeviceQueueFamilyProperties(phys, &qcount, qprops.data());
        qfamily = UINT32_MAX;
        for (uint32_t i = 0; i < qcount; ++i) {
            if ((qprops[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && (qprops[i].queueFlags & VK_QUEUE_TRANSFER_BIT)) {
                qfamily = i;
                ts_valid_bits = qprops[i].timestampValidBits;
                if (qprops[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) break;  // prefer universal queue like a game
            }
        }
        if (qfamily == UINT32_MAX) {
            if (!quiet) std::printf("vram_return: no compute+transfer queue: skipped\n");
            return 77;
        }

        std::vector<const char*> enable_exts;
        enable_exts.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        if (want_priority && has_priority && q_prio.memoryPriority) {
            enable_exts.push_back(VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME);
            enabled_priority = true;
        } else {
            want_priority = false;
            enabled_priority = false;
        }
        if (want_pageable && has_pageable && q_pageable.pageableDeviceLocalMemory) {
            enable_exts.push_back(VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME);
        } else {
            want_pageable = false;
        }

        VkPhysicalDeviceMemoryPriorityFeaturesEXT en_prio{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT};
        en_prio.memoryPriority = VK_TRUE;
        VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT en_pageable{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT};
        en_pageable.pageableDeviceLocalMemory = VK_TRUE;

        void* dci_next = nullptr;
        if (want_pageable) { en_pageable.pNext = dci_next; dci_next = &en_pageable; }
        if (want_priority) { en_prio.pNext = dci_next; dci_next = &en_prio; }

        float qprio = 1.0f;
        VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qci.queueFamilyIndex = qfamily;
        qci.queueCount = 1;
        qci.pQueuePriorities = &qprio;

        VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        dci.pNext = dci_next;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        dci.enabledExtensionCount = static_cast<uint32_t>(enable_exts.size());
        dci.ppEnabledExtensionNames = enable_exts.data();

        VkResult r = vkCreateDevice(phys, &dci, nullptr, &dev);
        if (r != VK_SUCCESS) {
            if (!quiet) std::printf("vram_return: vkCreateDevice failed (%d)\n", static_cast<int>(r));
            return 1;
        }
#define LOAD_D(n) n = reinterpret_cast<PFN_##n>(vkGetDeviceProcAddr(dev, #n)); if (!n) { std::fprintf(stderr, "missing %s\n", #n); return 1; }
        VK_DEV_FNS(LOAD_D)
#undef LOAD_D
        target.instance = inst;
        target.physical = phys;
        target.device = dev;
        target.memory = vkGetPhysicalDeviceMemoryProperties2;
        target.allocate = vkAllocateMemory;
        target.free = vkFreeMemory;
        // `wine`: this stands in for the game under Proton also where it runs as a Linux program
        why = kui::vram::check(target, {.on = true, .wine = true, .game = &dci, .properties = vkGetPhysicalDeviceProperties2});
        vkGetDeviceQueue(dev, qfamily, 0, &queue);

        vkGetPhysicalDeviceMemoryProperties(phys, &mem_props);
        if (!pick_memory_types()) {
            std::fprintf(stderr, "vram_return: failed to find pure DEVICE_LOCAL and HOST_VISIBLE memory types\n");
            return 1;
        }
        if (!quiet) {
            uint32_t v = props.driverVersion;
            std::printf("gpu: %s | driver=%s (%s) raw=%u.%u.%u | api=%u.%u.%u | exts: budget=%d prio=%d pageable=%d\n",
                        props.deviceName, drv_props.driverName, drv_props.driverInfo,
                        (v >> 22) & 0x3ffu, (v >> 14) & 0xffu, (v >> 6) & 0xffu,
                        VK_API_VERSION_MAJOR(props.apiVersion), VK_API_VERSION_MINOR(props.apiVersion),
                        VK_API_VERSION_PATCH(props.apiVersion),
                        has_budget ? 1 : 0, has_priority ? 1 : 0, has_pageable ? 1 : 0);
            std::printf("vram_heap=%u (%llu MiB) vram_type=%u host_type=%u ts_bits=%u ts_period=%.2fns\n",
                        vram_heap,
                        static_cast<unsigned long long>(mem_props.memoryHeaps[vram_heap].size / kMiB),
                        vram_type, host_type, ts_valid_bits, ts_period_ns);
        }
        return init_compute() ? 0 : 1;
    }

    bool pick_memory_types() {
        // Probe buffer requirements to honor memoryTypeBits for storage + transfer_dst buffers.
        VkBuffer probe = VK_NULL_HANDLE;
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = kMiB;
        bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(dev, &bci, nullptr, &probe) != VK_SUCCESS) return false;
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(dev, probe, &req);
        vkDestroyBuffer(dev, probe, nullptr);

        uint64_t best_vram_heap_size = 0;
        for (uint32_t h = 0; h < mem_props.memoryHeapCount; ++h) {
            if (mem_props.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                if (mem_props.memoryHeaps[h].size > best_vram_heap_size) {
                    best_vram_heap_size = mem_props.memoryHeaps[h].size;
                    vram_heap = h;
                }
            }
        }
        if (vram_heap == UINT32_MAX) return false;

        // Pure DEVICE_LOCAL (no HOST_VISIBLE) on the largest device-local heap, matching game pools.
        for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
            if (!(req.memoryTypeBits & (1u << i))) continue;
            const auto& mt = mem_props.memoryTypes[i];
            if (mt.heapIndex == vram_heap &&
                (mt.propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) &&
                !(mt.propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
                vram_type = i;
                break;
            }
        }
        // Fallback if unified memory GPU has only DEVICE_LOCAL | HOST_VISIBLE.
        if (vram_type == UINT32_MAX) {
            for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
                if (!(req.memoryTypeBits & (1u << i))) continue;
                const auto& mt = mem_props.memoryTypes[i];
                if (mt.heapIndex == vram_heap && (mt.propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
                    vram_type = i;
                    break;
                }
            }
        }

        // System RAM (non-device-local heap), HOST_VISIBLE | HOST_COHERENT.
        for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
            if (!(req.memoryTypeBits & (1u << i))) continue;
            const auto& mt = mem_props.memoryTypes[i];
            bool heap_dl = (mem_props.memoryHeaps[mt.heapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0;
            constexpr VkMemoryPropertyFlags need = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            if (!heap_dl && (mt.propertyFlags & need) == need) {
                host_type = i;
                if (!(mt.propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) break;
            }
        }
        return vram_type != UINT32_MAX && host_type != UINT32_MAX;
    }

    bool init_compute() {
        VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        smci.codeSize = sizeof(kReadShaderSpv);
        smci.pCode = kReadShaderSpv;
        if (vkCreateShaderModule(dev, &smci, nullptr, &shader) != VK_SUCCESS) return false;

        VkDescriptorSetLayoutBinding bindings[2]{};
        bindings[0].binding = 0;
        bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[0].descriptorCount = 1;
        bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        bindings[1].binding = 1;
        bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[1].descriptorCount = 1;
        bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

        VkDescriptorSetLayoutCreateInfo dslci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        dslci.bindingCount = 2;
        dslci.pBindings = bindings;
        if (vkCreateDescriptorSetLayout(dev, &dslci, nullptr, &ds_layout) != VK_SUCCESS) return false;

        VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PushConstants)};
        VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        plci.setLayoutCount = 1;
        plci.pSetLayouts = &ds_layout;
        plci.pushConstantRangeCount = 1;
        plci.pPushConstantRanges = &pcr;
        if (vkCreatePipelineLayout(dev, &plci, nullptr, &pipe_layout) != VK_SUCCESS) return false;

        VkComputePipelineCreateInfo cpci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpci.stage.module = shader;
        cpci.stage.pName = "main";
        cpci.layout = pipe_layout;
        if (vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpci, nullptr, &pipeline) != VK_SUCCESS) return false;

        VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 512};
        VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpci.maxSets = 256;
        dpci.poolSizeCount = 1;
        dpci.pPoolSizes = &pool_size;
        if (vkCreateDescriptorPool(dev, &dpci, nullptr, &ds_pool) != VK_SUCCESS) return false;

        VkCommandPoolCreateInfo cmdpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        cmdpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cmdpci.queueFamilyIndex = qfamily;
        if (vkCreateCommandPool(dev, &cmdpci, nullptr, &cmd_pool) != VK_SUCCESS) return false;

        VkCommandBuffer bufs[2]{};
        VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cbai.commandPool = cmd_pool;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 2;
        if (vkAllocateCommandBuffers(dev, &cbai, bufs) != VK_SUCCESS) return false;
        cmd_one = bufs[0];
        cmd_busy = bufs[1];

        VkQueryPoolCreateInfo qpci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qpci.queryCount = 2;
        if (vkCreateQueryPool(dev, &qpci, nullptr, &query_pool) != VK_SUCCESS) return false;

        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (vkCreateFence(dev, &fci, nullptr, &fence) != VK_SUCCESS) return false;

        // Small host-visible accumulator buffer (4 bytes) so GPU writes are observable.
        VkBufferCreateInfo abci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        abci.size = 256;
        abci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        abci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(dev, &abci, nullptr, &accum_buf) != VK_SUCCESS) return false;
        VkMemoryRequirements areq{};
        vkGetBufferMemoryRequirements(dev, accum_buf, &areq);
        VkMemoryAllocateInfo amai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        amai.allocationSize = areq.size;
        amai.memoryTypeIndex = host_type;
        if (vkAllocateMemory(dev, &amai, nullptr, &accum_mem) != VK_SUCCESS) return false;
        if (vkBindBufferMemory(dev, accum_buf, accum_mem, 0) != VK_SUCCESS) return false;
        void* mapped = nullptr;
        if (vkMapMemory(dev, accum_mem, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) return false;
        accum_ptr = static_cast<uint32_t*>(mapped);
        *accum_ptr = 0;

        // Small 4 MiB buffer (fits in L2 cache) used to force GPU clocks to P0 before bandwidth reads.
        if (alloc_block(4ull * kMiB, vram_type, 1.0f, enabled_priority, 0x33333333u, warmup_blk) != VK_SUCCESS) {
            return false;
        }
        return true;
    }

    // Drive GPU at high SM/L2 utilization for ~350 ms so dynamic power management ramps from P8 to P0.
    VkResult warmup_to_p0(int ms = 350) {
        if (!warmup_blk.buf) return VK_SUCCESS;
        PushConstants pc{};
        pc.base_vec4 = 0;
        pc.count_vec4 = static_cast<uint32_t>((4ull * kMiB) / 16ull);
        pc.strip_stride_vec4 = 0;
        pc.num_strips = 64;  // 256 MiB from L2 cache per dispatch -> 100% SM load, ~0.3 ms

        auto until = Clock::now() + std::chrono::milliseconds(ms);
        while (!g_stop.load() && Clock::now() < until) {
            VkResult r = vkResetCommandBuffer(cmd_one, 0);
            if (r != VK_SUCCESS) return r;
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            r = vkBeginCommandBuffer(cmd_one, &bi);
            if (r != VK_SUCCESS) return r;
            vkCmdBindPipeline(cmd_one, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
            vkCmdBindDescriptorSets(cmd_one, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_layout, 0, 1, &warmup_blk.set, 0, nullptr);
            vkCmdPushConstants(cmd_one, pipe_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            for (int k = 0; k < 8; ++k) vkCmdDispatch(cmd_one, kWorkgroups, 1, 1);
            r = vkEndCommandBuffer(cmd_one);
            if (r != VK_SUCCESS) return r;
            r = submit_and_wait(cmd_one);
            if (r != VK_SUCCESS) return r;
        }
        return VK_SUCCESS;
    }

    Budget query_budget() const {
        VkPhysicalDeviceMemoryBudgetPropertiesEXT mb{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
        VkPhysicalDeviceMemoryProperties2 mp2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
        mp2.pNext = &mb;
        vkGetPhysicalDeviceMemoryProperties2(phys, &mp2);
        return {mb.heapBudget[vram_heap], mb.heapUsage[vram_heap]};
    }

    VkResult submit_and_wait(VkCommandBuffer cmd) {
        VkResult r = vkResetFences(dev, 1, &fence);
        if (r != VK_SUCCESS) return r;
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        r = vkQueueSubmit(queue, 1, &si, fence);
        if (r != VK_SUCCESS) return r;
        return vkWaitForFences(dev, 1, &fence, VK_TRUE, 30'000'000'000ull);
    }

    void write_descriptor(VkDescriptorSet set, VkBuffer src) {
        VkDescriptorBufferInfo src_info{src, 0, VK_WHOLE_SIZE};
        VkDescriptorBufferInfo out_info{accum_buf, 0, 256};
        VkWriteDescriptorSet writes[2]{};
        writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[0].dstSet = set;
        writes[0].dstBinding = 0;
        writes[0].descriptorCount = 1;
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[0].pBufferInfo = &src_info;
        writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[1].dstSet = set;
        writes[1].dstBinding = 1;
        writes[1].descriptorCount = 1;
        writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[1].pBufferInfo = &out_info;
        vkUpdateDescriptorSets(dev, 2, writes, 0, nullptr);
    }

    VkResult fill_buffer(VkBuffer buf, uint32_t pattern) {
        VkResult r = vkResetCommandBuffer(cmd_one, 0);
        if (r != VK_SUCCESS) return r;
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        r = vkBeginCommandBuffer(cmd_one, &bi);
        if (r != VK_SUCCESS) return r;
        vkCmdFillBuffer(cmd_one, buf, 0, VK_WHOLE_SIZE, pattern);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd_one, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
        r = vkEndCommandBuffer(cmd_one);
        if (r != VK_SUCCESS) return r;
        return submit_and_wait(cmd_one);
    }

    VkResult alloc_block(uint64_t size, uint32_t mem_type, float priority, bool set_prio,
                         uint32_t fill_pattern, Block& out) {
        out.size = size;
        out.priority = priority;
        out.mem_type = mem_type;

        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = size;
        bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkResult r = vkCreateBuffer(dev, &bci, nullptr, &out.buf);
        if (r != VK_SUCCESS) return r;

        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(dev, out.buf, &req);
        if (!(req.memoryTypeBits & (1u << mem_type))) {
            vkDestroyBuffer(dev, out.buf, nullptr);
            out.buf = VK_NULL_HANDLE;
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }

        VkMemoryPriorityAllocateInfoEXT prio_ai{VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT};
        prio_ai.priority = priority;
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.pNext = set_prio ? &prio_ai : nullptr;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = mem_type;
        out.alloc_size = req.size;
        r = vkAllocateMemory(dev, &mai, nullptr, &out.mem);
        if (r != VK_SUCCESS) {
            vkDestroyBuffer(dev, out.buf, nullptr);
            out.buf = VK_NULL_HANDLE;
            return r;
        }
        r = vkBindBufferMemory(dev, out.buf, out.mem, 0);
        if (r != VK_SUCCESS) { free_block(out); return r; }

        VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        dsai.descriptorPool = ds_pool;
        dsai.descriptorSetCount = 1;
        dsai.pSetLayouts = &ds_layout;
        r = vkAllocateDescriptorSets(dev, &dsai, &out.set);
        if (r != VK_SUCCESS) { free_block(out); return r; }
        write_descriptor(out.set, out.buf);

        r = fill_buffer(out.buf, fill_pattern);
        if (r != VK_SUCCESS) { free_block(out); return r; }
        return VK_SUCCESS;
    }

    // Measure sustained GPU read bandwidth (decimal GB/s) on one block by reading 64 MiB
    // distributed across the entire block in 2 MiB strips (or 2x32 MiB passes for <64 MiB blocks).
    VkResult measure_block(const Block& b, double& out_gbps) {
        PushConstants pc{};
        uint64_t bytes_read = 0;
        if (b.size >= kMeasureBytes) {
            constexpr uint64_t strip_bytes = 2ull * kMiB;
            constexpr uint32_t strips = static_cast<uint32_t>(kMeasureBytes / strip_bytes);  // 32
            uint64_t max_start = b.size - strip_bytes;
            uint64_t step_bytes = (strips > 1) ? (max_start / (strips - 1)) : 0;
            step_bytes &= ~15ull;  // 16-byte align
            pc.base_vec4 = 0;
            pc.count_vec4 = static_cast<uint32_t>(strip_bytes / 16ull);
            pc.strip_stride_vec4 = static_cast<uint32_t>(step_bytes / 16ull);
            pc.num_strips = strips;
            bytes_read = static_cast<uint64_t>(strips) * strip_bytes;
        } else {
            // Block is 32..63 MiB: read full block (>> 6 MiB L2) twice so total read >= 64 MiB.
            uint64_t strip_bytes = b.size & ~15ull;
            uint32_t passes = static_cast<uint32_t>((kMeasureBytes + strip_bytes - 1) / strip_bytes);
            pc.base_vec4 = 0;
            pc.count_vec4 = static_cast<uint32_t>(strip_bytes / 16ull);
            pc.strip_stride_vec4 = 0;
            pc.num_strips = passes;
            bytes_read = static_cast<uint64_t>(passes) * strip_bytes;
        }

        VkResult r = vkResetCommandBuffer(cmd_one, 0);
        if (r != VK_SUCCESS) return r;
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        r = vkBeginCommandBuffer(cmd_one, &bi);
        if (r != VK_SUCCESS) return r;

        if (ts_valid_bits > 0) {
            vkCmdResetQueryPool(cmd_one, query_pool, 0, 2);
            vkCmdWriteTimestamp(cmd_one, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, query_pool, 0);
        }
        vkCmdBindPipeline(cmd_one, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(cmd_one, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_layout, 0, 1, &b.set, 0, nullptr);
        vkCmdPushConstants(cmd_one, pipe_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd_one, kWorkgroups, 1, 1);
        if (ts_valid_bits > 0) {
            vkCmdWriteTimestamp(cmd_one, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, query_pool, 1);
        }
        r = vkEndCommandBuffer(cmd_one);
        if (r != VK_SUCCESS) return r;

        auto t0 = Clock::now();
        r = submit_and_wait(cmd_one);
        double cpu_s = sec_since(t0);
        if (r != VK_SUCCESS) return r;

        double dt_s = cpu_s;
        if (ts_valid_bits > 0) {
            uint64_t ts[2]{};
            r = vkGetQueryPoolResults(dev, query_pool, 0, 2, sizeof(ts), ts, sizeof(uint64_t),
                                      VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
            if (r == VK_SUCCESS && ts[1] > ts[0]) {
                uint64_t mask = (ts_valid_bits >= 64) ? ~0ull : ((1ull << ts_valid_bits) - 1ull);
                uint64_t delta = (ts[1] - ts[0]) & mask;
                dt_s = static_cast<double>(delta) * static_cast<double>(ts_period_ns) * 1e-9;
            }
        }
        out_gbps = (dt_s > 0.0) ? (static_cast<double>(bytes_read) / (dt_s * 1e9)) : 0.0;
        return VK_SUCCESS;
    }

    // One keep-busy frame reading kBusyBytesPerBlock from every block, rotating offsets each frame.
    VkResult run_busy_frame() {
        if (blocks.empty()) return VK_SUCCESS;
        VkResult r = vkResetCommandBuffer(cmd_busy, 0);
        if (r != VK_SUCCESS) return r;
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        r = vkBeginCommandBuffer(cmd_busy, &bi);
        if (r != VK_SUCCESS) return r;

        vkCmdBindPipeline(cmd_busy, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        uint64_t f = frame_counter++;
        for (const auto& b : blocks) {
            uint64_t chunk = std::min<uint64_t>(b.size, kBusyBytesPerBlock);
            uint64_t chunks = std::max<uint64_t>(1, b.size / chunk);
            uint64_t off_bytes = (f % chunks) * chunk;
            PushConstants pc{};
            pc.base_vec4 = static_cast<uint32_t>(off_bytes / 16ull);
            pc.count_vec4 = static_cast<uint32_t>(chunk / 16ull);
            pc.strip_stride_vec4 = 0;
            pc.num_strips = 1;
            vkCmdBindDescriptorSets(cmd_busy, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_layout, 0, 1, &b.set, 0, nullptr);
            vkCmdPushConstants(cmd_busy, pipe_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            vkCmdDispatch(cmd_busy, 128, 1, 1);
        }
        r = vkEndCommandBuffer(cmd_busy);
        if (r != VK_SUCCESS) return r;
        return submit_and_wait(cmd_busy);
    }

    VkResult run_busy_until(Clock::time_point until, Clock::time_point deadline) {
        while (!g_stop.load()) {
            auto now = Clock::now();
            if (now >= until || now >= deadline) break;
            auto f0 = now;
            VkResult r = run_busy_frame();
            if (r != VK_SUCCESS) return r;
            auto target_next = f0 + std::chrono::microseconds(16667);  // ~60 Hz
            auto wake = std::min({target_next, until, deadline});
            if (Clock::now() < wake) std::this_thread::sleep_until(wake);
        }
        return VK_SUCCESS;
    }
};

struct MeasureSummary {
    uint64_t slow_bytes = 0;
    uint64_t fast_bytes = 0;
    int slow_count = 0;
    int fast_count = 0;
    double slow_min = 0, slow_med = 0, slow_max = 0;
    double fast_min = 0, fast_med = 0, fast_max = 0;
    Budget budget{};
};

VkResult measure_all(VkCtx& ctx, double border_gbps, MeasureSummary& out, bool print_blocks) {
    // Force GPU out of idle P8 into full P0 clocks before measuring block bandwidth.
    VkResult wr = ctx.warmup_to_p0(400);
    if (wr != VK_SUCCESS) return wr;
    uint32_t acc_before = *ctx.accum_ptr;
    std::vector<double> slow_speeds, fast_speeds;
    out = {};
    for (size_t i = 0; i < ctx.blocks.size(); ++i) {
        auto& b = ctx.blocks[i];
        double gbps = 0.0;
        VkResult r = ctx.measure_block(b, gbps);
        if (r != VK_SUCCESS) return r;
        b.last_gbps = gbps;
        b.slow = (gbps < border_gbps);
        if (b.slow) {
            out.slow_bytes += b.size;
            out.slow_count++;
            slow_speeds.push_back(gbps);
        } else {
            out.fast_bytes += b.size;
            out.fast_count++;
            fast_speeds.push_back(gbps);
        }
        if (print_blocks) {
            std::printf("  blk %02zu: %4llu MiB  prio=%.2f  %7.1f GB/s  %s\n",
                        i, static_cast<unsigned long long>(b.size / kMiB), b.priority, gbps,
                        b.slow ? "SLOW" : "fast");
        }
    }
    uint32_t acc_after = *ctx.accum_ptr;
    if (acc_after == acc_before && !ctx.blocks.empty()) {
        std::fprintf(stderr, "vram_return: GPU accumulator did not change during measurement!\n");
        return VK_ERROR_UNKNOWN;
    }
    if (!slow_speeds.empty()) {
        std::sort(slow_speeds.begin(), slow_speeds.end());
        out.slow_min = slow_speeds.front();
        out.slow_med = median_of(slow_speeds);
        out.slow_max = slow_speeds.back();
    }
    if (!fast_speeds.empty()) {
        std::sort(fast_speeds.begin(), fast_speeds.end());
        out.fast_min = fast_speeds.front();
        out.fast_med = median_of(fast_speeds);
        out.fast_max = fast_speeds.back();
    }
    out.budget = ctx.query_budget();
    return VK_SUCCESS;
}

// ---- Holder process management (self-spawned with --holder) ----

struct HolderProc {
#ifdef _WIN32
    HANDLE proc = nullptr;
    HANDLE job = nullptr;
    HANDLE stdin_w = nullptr;
    HANDLE stdout_r = nullptr;
    int pid = 0;
#else
    pid_t pid = -1;
    int stdin_w = -1;
    int stdout_r = -1;
#endif

    ~HolderProc() { stop(); }

    bool start(const char* self_path, uint64_t target_free_mib, int timeout_sec, int gpu_index, uint64_t hold_mib = 0, bool wait_go = false) {
#ifdef _WIN32
        char exe_path[MAX_PATH]{};
        if (!GetModuleFileNameA(nullptr, exe_path, MAX_PATH)) return false;
        (void)self_path;

        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        HANDLE in_r = nullptr, in_w = nullptr, out_r = nullptr, out_w = nullptr;
        if (!CreatePipe(&in_r, &in_w, &sa, 0)) return false;
        if (!CreatePipe(&out_r, &out_w, &sa, 0)) { CloseHandle(in_r); CloseHandle(in_w); return false; }
        SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);

        job = CreateJobObjectA(nullptr, nullptr);
        if (job) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
            jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
        }

        std::string cmd = std::string("\"") + exe_path + "\" --holder --target-free-mib " +
                          std::to_string(target_free_mib) + " --timeout " + std::to_string(timeout_sec);
        if (hold_mib > 0) cmd += " --hold-mib " + std::to_string(hold_mib);
        if (wait_go) cmd += " --wait-go";
        if (gpu_index >= 0) cmd += " --gpu " + std::to_string(gpu_index);

        STARTUPINFOA si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = in_r;
        si.hStdOutput = out_w;
        si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        PROCESS_INFORMATION pi{};
        BOOL ok = CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi);
        CloseHandle(in_r);
        CloseHandle(out_w);
        if (!ok) {
            CloseHandle(in_w);
            CloseHandle(out_r);
            return false;
        }
        if (job) AssignProcessToJobObject(job, pi.hProcess);
        CloseHandle(pi.hThread);
        proc = pi.hProcess;
        pid = static_cast<int>(pi.dwProcessId);
        stdin_w = in_w;
        stdout_r = out_r;
#else
        int in_p[2]{-1, -1}, out_p[2]{-1, -1};
        if (pipe(in_p) != 0) return false;
        if (pipe(out_p) != 0) { close(in_p[0]); close(in_p[1]); return false; }

        pid_t parent_pid = getpid();
        pid_t c = fork();
        if (c < 0) {
            close(in_p[0]); close(in_p[1]); close(out_p[0]); close(out_p[1]);
            return false;
        }
        if (c == 0) {
            prctl(PR_SET_PDEATHSIG, SIGTERM);
            if (getppid() != parent_pid) _exit(0);
            dup2(in_p[0], STDIN_FILENO);
            dup2(out_p[1], STDOUT_FILENO);
            close(in_p[0]); close(in_p[1]); close(out_p[0]); close(out_p[1]);
            std::string tfree = std::to_string(target_free_mib);
            std::string tsec = std::to_string(timeout_sec);
            std::string gidx = std::to_string(gpu_index);
            std::string hmib = std::to_string(hold_mib);
            std::vector<const char*> args = {
                self_path, "--holder", "--target-free-mib", tfree.c_str(), "--timeout", tsec.c_str()
            };
            if (hold_mib > 0) { args.push_back("--hold-mib"); args.push_back(hmib.c_str()); }
            if (wait_go) args.push_back("--wait-go");
            if (gpu_index >= 0) { args.push_back("--gpu"); args.push_back(gidx.c_str()); }
            args.push_back(nullptr);
            execv("/proc/self/exe", const_cast<char* const*>(args.data()));
            execv(self_path, const_cast<char* const*>(args.data()));
            _exit(127);
        }
        close(in_p[0]);
        close(out_p[1]);
        pid = c;
        stdin_w = in_p[1];
        stdout_r = out_p[0];
#endif
        return wait_line(wait_go ? "WAITING" : "READY ");
    }

    bool say(const std::string& line) {
#ifdef _WIN32
        DWORD written = 0;
        return stdin_w && WriteFile(stdin_w, line.data(), static_cast<DWORD>(line.size()), &written, nullptr) && written == line.size();
#else
        return stdin_w >= 0 && write(stdin_w, line.data(), line.size()) == static_cast<ssize_t>(line.size());
#endif
    }

    // The holder's lines up to the one that begins with `want`. False: it failed or went away.
    bool wait_line(const char* want) {
        std::string line;
        char ch = 0;
        while (true) {
#ifdef _WIN32
            DWORD got = 0;
            if (!ReadFile(stdout_r, &ch, 1, &got, nullptr) || got == 0) break;
#else
            ssize_t got = read(stdout_r, &ch, 1);
            if (got <= 0) break;
#endif
            if (ch == '\n') {
                std::printf("holder[pid=%d]: %s\n", static_cast<int>(pid), line.c_str());
                std::fflush(stdout);
                if (line.rfind(want, 0) == 0) return true;
                if (line.rfind("FAIL ", 0) == 0) return false;
                line.clear();
            } else if (ch != '\r') {
                line.push_back(ch);
            }
        }
        return false;
    }

    void stop() {
#ifdef _WIN32
        if (stdin_w) {
            const char msg[] = "quit\n";
            DWORD written = 0;
            WriteFile(stdin_w, msg, sizeof(msg) - 1, &written, nullptr);
            CloseHandle(stdin_w);
            stdin_w = nullptr;
        }
        if (stdout_r) { CloseHandle(stdout_r); stdout_r = nullptr; }
        if (proc) {
            if (WaitForSingleObject(proc, 5000) == WAIT_TIMEOUT) {
                TerminateProcess(proc, 1);
                WaitForSingleObject(proc, 2000);
            }
            CloseHandle(proc);
            proc = nullptr;
        }
        if (job) { CloseHandle(job); job = nullptr; }
        pid = 0;
#else
        if (stdin_w >= 0) {
            const char msg[] = "quit\n";
            ssize_t ignored = write(stdin_w, msg, sizeof(msg) - 1);
            (void)ignored;
            close(stdin_w);
            stdin_w = -1;
        }
        if (stdout_r >= 0) { close(stdout_r); stdout_r = -1; }
        if (pid > 0) {
            int st = 0;
            bool reaped = false;
            for (int i = 0; i < 50; ++i) {
                pid_t w = waitpid(pid, &st, WNOHANG);
                if (w == pid || w < 0) { reaped = true; break; }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            if (!reaped) {
                kill(pid, SIGTERM);
                for (int i = 0; i < 20; ++i) {
                    pid_t w = waitpid(pid, &st, WNOHANG);
                    if (w == pid || w < 0) { reaped = true; break; }
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
            }
            if (!reaped) {
                kill(pid, SIGKILL);
                waitpid(pid, &st, 0);
            }
            pid = -1;
        }
#endif
    }
};

// What the parent told the holder: "quit" (also when its end of the pipe is gone), "go", "give N"; empty: nothing yet.
std::string holder_told() {
    char buf[64]{};
#ifdef _WIN32
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    DWORD avail = 0, got = 0;
    if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) return "quit";
    if (!avail) return {};
    if (!ReadFile(h, buf, std::min<DWORD>(avail, sizeof(buf) - 1), &got, nullptr) || got == 0) return "quit";
#else
    pollfd pfd{STDIN_FILENO, POLLIN | POLLHUP | POLLERR, 0};
    int pr = poll(&pfd, 1, 0);
    if (pr < 0) return errno == EINTR ? std::string{} : "quit";
    if (pr == 0) return {};
    if (!(pfd.revents & POLLIN)) return "quit";
    if (read(STDIN_FILENO, buf, sizeof(buf) - 1) <= 0) return "quit";
#endif
    return std::strstr(buf, "quit") ? "quit" : buf;
}

int run_holder(uint64_t target_free_mib, uint64_t hold_mib, int timeout_sec, int gpu_index, bool wait_go) {
    auto deadline = Clock::now() + std::chrono::seconds(timeout_sec);
#ifdef _WIN32
    SetConsoleCtrlHandler(ctrl_handler, TRUE);
#else
    signal(SIGTERM, sig_handler);
    signal(SIGINT, sig_handler);
    signal(SIGALRM, sig_handler);
    alarm(static_cast<unsigned int>(timeout_sec));
#endif
    VkCtx ctx;
    // Holder enables priority=1.0 (if supported) and explicitly does NOT enable pageable memory,
    // so its allocations stay pinned in VRAM like a competing foreground application.
    int rc = ctx.init(/*want_pageable=*/false, /*require_pageable=*/false,
                      /*want_priority=*/true, gpu_index, /*quiet=*/true);
    if (rc != 0) {
        std::printf("FAIL init rc=%d\n", rc);
        std::fflush(stdout);
        return rc;
    }

    if (wait_go) {
        std::printf("WAITING\n");
        std::fflush(stdout);
        for (;;) {
            const std::string told = holder_told();
            if (told == "quit" || g_stop.load() || Clock::now() >= deadline) { ctx.destroy(); return 0; }
            if (told.rfind("go", 0) == 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    Budget b0 = ctx.query_budget();
    uint64_t target_free_bytes = target_free_mib * kMiB;
    uint64_t floor_free_bytes = std::min<uint64_t>(512ull * kMiB, target_free_bytes);
    uint64_t want_hold = (hold_mib > 0)
        ? (hold_mib * kMiB)
        : ((b0.headroom() > target_free_bytes) ? (b0.headroom() - target_free_bytes) : 0);
    uint64_t held = 0;

    while (!g_stop.load() && Clock::now() < deadline && held < want_hold) {
        uint64_t remain = want_hold - held;
        if (hold_mib == 0) {
            Budget b = ctx.query_budget();
            uint64_t hr = b.headroom();
            if (hr <= target_free_bytes || hr <= floor_free_bytes) break;
            remain = std::min(remain, hr - target_free_bytes);
            if (hr < (remain >= 256ull * kMiB ? 256ull * kMiB : 64ull * kMiB) + floor_free_bytes) break;
        }
        uint64_t chunk = (remain >= 256ull * kMiB) ? (256ull * kMiB) : (64ull * kMiB);
        if (chunk > remain) break;

        Block blk{};
        VkResult r = ctx.alloc_block(chunk, ctx.vram_type, 1.0f, ctx.has_priority,
                                     0x20202020u + static_cast<uint32_t>(ctx.blocks.size()), blk);
        if (r != VK_SUCCESS) {
            std::fprintf(stderr, "holder: alloc %llu MiB returned %d (stopping holder growth)\n",
                         static_cast<unsigned long long>(chunk / kMiB), static_cast<int>(r));
            break;
        }
        ctx.blocks.push_back(blk);
        held += chunk;
    }

    double holder_gbps = 0.0;
    if (!ctx.blocks.empty()) {
        ctx.measure_block(ctx.blocks.back(), holder_gbps);
    }
    Budget b1 = ctx.query_budget();
    std::printf("READY held_mib=%llu blocks=%zu holder_gbps=%.1f budget_mib=%llu usage_mib=%llu headroom_mib=%llu\n",
                static_cast<unsigned long long>(held / kMiB), ctx.blocks.size(), holder_gbps,
                static_cast<unsigned long long>(b1.budget / kMiB),
                static_cast<unsigned long long>(b1.usage / kMiB),
                static_cast<unsigned long long>(b1.headroom() / kMiB));
    std::fflush(stdout);

    // Keep holder's allocations actively read (~20 Hz) until told to quit or parent exits.
    while (!g_stop.load() && Clock::now() < deadline) {
        const std::string told = holder_told();
        if (told == "quit") break;
        if (told.rfind("give ", 0) == 0) {
            const uint64_t want = std::strtoull(told.c_str() + 5, nullptr, 10) * kMiB;
            uint64_t given = 0;
            while (given < want && !ctx.blocks.empty()) {
                given += ctx.blocks.back().size;
                ctx.free_block(ctx.blocks.back());
                ctx.blocks.pop_back();
            }
            std::printf("GAVE %llu MiB\n", static_cast<unsigned long long>(given / kMiB));
            std::fflush(stdout);
        }
        if (!ctx.blocks.empty()) {
            VkResult r = ctx.run_busy_frame();
            if (r != VK_SUCCESS) break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(45));
    }
    ctx.destroy();
    return 0;
}

struct CalResult {
    double vram_gbps = 0.0;
    double host_gbps = 0.0;
    double border_gbps = 0.0;
};

int run_calibrate(int gpu_index, CalResult& out) {
    VkCtx ctx;
    int rc = ctx.init(/*want_pageable=*/true, /*require_pageable=*/true,
                      /*want_priority=*/true, gpu_index, /*quiet=*/false);
    if (rc != 0) return rc;

    Budget b0 = ctx.query_budget();
    std::printf("initial_budget: budget=%llu MiB usage=%llu MiB headroom=%llu MiB\n",
                static_cast<unsigned long long>(b0.budget / kMiB),
                static_cast<unsigned long long>(b0.usage / kMiB),
                static_cast<unsigned long long>(b0.headroom() / kMiB));

    Block vram_blk{}, host_blk{};
    if (ctx.alloc_block(kMeasureBytes, ctx.vram_type, 1.0f, true, 0x01020304u, vram_blk) != VK_SUCCESS ||
        ctx.alloc_block(kMeasureBytes, ctx.host_type, 0.5f, false, 0x05060708u, host_blk) != VK_SUCCESS) {
        std::fprintf(stderr, "vram_return: failed to allocate 64 MiB calibration buffers\n");
        ctx.free_block(vram_blk);
        ctx.free_block(host_blk);
        return 1;
    }

    // Warm up clocks to P0.
    ctx.warmup_to_p0(400);
    double tmp = 0.0;
    for (int i = 0; i < 3; ++i) ctx.measure_block(vram_blk, tmp);

    std::vector<double> vram_s, host_s;
    for (int i = 0; i < 7; ++i) {
        double g = 0.0;
        if (ctx.measure_block(vram_blk, g) != VK_SUCCESS) return 1;
        vram_s.push_back(g);
        if (ctx.measure_block(host_blk, g) != VK_SUCCESS) return 1;
        host_s.push_back(g);
    }
    ctx.free_block(vram_blk);
    ctx.free_block(host_blk);

    out.vram_gbps = median_of(vram_s);
    out.host_gbps = median_of(host_s);
    out.border_gbps = std::sqrt(out.vram_gbps * out.host_gbps);
    double ratio = (out.host_gbps > 0.0) ? (out.vram_gbps / out.host_gbps) : 0.0;

    std::printf("calibration: vram=%.1f GB/s host=%.1f GB/s ratio=%.2fx border=%.1f GB/s\n",
                out.vram_gbps, out.host_gbps, ratio, out.border_gbps);
    std::fflush(stdout);
    if (ratio < 3.0) {
        std::fprintf(stderr, "vram_return: calibration ratio %.2fx < 3.0x: measurement not good enough\n", ratio);
        return 1;
    }
    return 0;
}

struct BlockSpec {
    uint64_t mib;
    float prio;
};

// Matches Enshrouded's allocation profile from PLAN.md section 5 B:
// Phase A: ~3.7 GB at priority 0.5 (600, 8x256, 6x128, 3x64, 3x32 = 3704 MiB).
// Phase B: ~3.0 GB at priority 0.75 in blocks of 32 to 500 MiB (3072 MiB).
std::vector<BlockSpec> build_schedule(uint64_t avail_mib, uint64_t& out_phase_a_mib, uint64_t& out_total_mib) {
    static const BlockSpec kBase[] = {
        {600, 0.5f},
        {256, 0.5f}, {256, 0.5f}, {256, 0.5f}, {256, 0.5f},
        {256, 0.5f}, {256, 0.5f}, {256, 0.5f}, {256, 0.5f},
        {128, 0.5f}, {128, 0.5f}, {128, 0.5f}, {128, 0.5f}, {128, 0.5f}, {128, 0.5f},
        {64,  0.5f}, {64,  0.5f}, {64,  0.5f},
        {32,  0.5f}, {32,  0.5f}, {32,  0.5f},
        // Phase B (render memory / world data)
        {500, 0.75f}, {448, 0.75f}, {384, 0.75f}, {320, 0.75f},
        {256, 0.75f}, {256, 0.75f}, {256, 0.75f}, {192, 0.75f},
        {128, 0.75f}, {128, 0.75f}, {96,  0.75f}, {64,  0.75f}, {44,  0.75f},
    };
    uint64_t base_total = 0;
    for (const auto& s : kBase) base_total += s.mib;

    double scale = 1.0;
    if (avail_mib > kDesktopReserveMiB + 512 && avail_mib - kDesktopReserveMiB < base_total) {
        scale = static_cast<double>(avail_mib - kDesktopReserveMiB) / static_cast<double>(base_total);
    }
    std::vector<BlockSpec> out;
    out_phase_a_mib = 0;
    out_total_mib = 0;
    for (const auto& s : kBase) {
        uint64_t m = std::max<uint64_t>(32, static_cast<uint64_t>(std::llround(s.mib * scale)));
        out.push_back({m, s.prio});
        if (s.prio < 0.6f) out_phase_a_mib += m;
        out_total_mib += m;
    }
    if (scale < 0.999) {
        std::printf("schedule_scaled: avail=%llu MiB reserve=%llu MiB scale=%.3f total=%llu MiB\n",
                    static_cast<unsigned long long>(avail_mib),
                    static_cast<unsigned long long>(kDesktopReserveMiB),
                    scale, static_cast<unsigned long long>(out_total_mib));
    }
    return out;
}

struct FrameRec {
    double t_s = 0.0;  // from the event on; before it: negative
    double ms = 0.0;
    bool asked = false;
};

double pct_of(std::vector<double> v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    return v[static_cast<size_t>(std::floor(p * static_cast<double>(v.size() - 1)))];
}

void print_frames(const char* tag, const std::vector<FrameRec>& frames, double from_s, double to_s) {
    std::vector<double> ms;
    double with_ask = 0.0, without = 0.0;
    for (const auto& f : frames) {
        if (f.t_s < from_s || f.t_s >= to_s) continue;
        ms.push_back(f.ms);
        (f.asked ? with_ask : without) = std::max(f.ms, f.asked ? with_ask : without);
    }
    const auto over33 = std::count_if(ms.begin(), ms.end(), [](double v) { return v > 33.0; });
    std::printf("FRAMES %s n=%zu med=%.2fms p95=%.2fms max=%.2fms over33ms=%d longest_with_ask=%.2fms longest_without=%.2fms\n",
                tag, ms.size(), median_of(ms), pct_of(ms, 0.95), std::max(with_ask, without), static_cast<int>(over33), with_ask, without);
}

enum class Mode { Calibrate, Watch, Rule };
enum class Holder { Ends, Stays, None, GivesPart };

struct Options {
    Mode mode = Mode::Calibrate;
    Holder holder = Holder::Ends;
    uint64_t target_free_mib = 4096;
    uint64_t give_mib = 0;         // GivesPart
    bool second_holder = false;    // takes 4 GB in the middle of the return (watch: five seconds after the event)
    int wait_sec = 60;
    kui::vram::Rules rules{};      // as shipped unless an --ask option changes them
    std::string csv;
    int timeout_sec = 240;
    int gpu_index = -1;
    bool verbose = false;
};

// The second holder begins exactly while the driver brings the memory back: the free call of the ask is told apart here,
// in front of the driver's own. What ships is not changed for it.
HolderProc* g_second = nullptr;
PFN_vkFreeMemory g_real_free = nullptr;
std::atomic<bool> g_second_told{false};
void VKAPI_CALL free_and_tell(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks* callbacks) {
    if (g_second && !g_second_told.exchange(true)) g_second->say("go\n");
    g_real_free(device, memory, callbacks);
}

int run_test(const Options& o, VkCtx& player, HolderProc& holder, HolderProc& second, double border, const MeasureSummary& held,
             Clock::time_point deadline) {
    std::vector<bool> start_slow, before;
    uint64_t taken = player.warmup_blk.alloc_size;
    for (const auto& b : player.blocks) start_slow.push_back(b.slow), taken += b.alloc_size;
    before = start_slow;

    kui::vram::Session session(o.rules);
    kui::vram::Target target = player.target;
    if (o.mode == Mode::Rule) {
        if (o.second_holder) g_second = &second, g_real_free = target.free, target.free = free_and_tell;
        session.device_made(target);
    }
    const auto epoch = Clock::now();
    std::vector<FrameRec> frames;
    std::vector<double> take_ms, free_ms, look_us;
    double event_s = 0.0, longest_ask_ms = 0.0, back_at_s = -1.0;
    uint64_t returned_mib = 0;
    int asks = 0, returns = 0;

    // One frame of about 60 a second; the rule's step is inside its time, as it is inside the game's present.
    auto frame = [&]() -> VkResult {
        const auto f0 = Clock::now();
        const VkResult r = player.run_busy_frame();
        if (r != VK_SUCCESS) return r;
        bool asked = false;
        if (o.mode == Mode::Rule) {
            const auto now = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - epoch).count());
            const bool looks = session.rule.look_due(now);
            const auto s0 = Clock::now();
            const auto step = session.after_present(player.dev, r, 1, now);
            const double us = sec_since(s0) * 1e6;
            asked = step.asked;
            if (looks && !asked) look_us.push_back(us);
            if (asked) {
                ++asks;
                returns += step.returned;
                take_ms.push_back(step.ask.take_ms);
                free_ms.push_back(step.ask.free_ms);
                longest_ask_ms = std::max({longest_ask_ms, step.ask.take_ms, step.ask.free_ms});
                if (step.returned) returned_mib += step.ask.back() / kMiB;
                std::printf("ask %d t=%.2fs VkResult=%d room=%llu MiB usage %llu -> %llu KiB (back %llu MiB) take=%.3fms free=%.3fms%s\n", asks,
                            sec_since(epoch) - event_s, static_cast<int>(step.ask.result),
                            static_cast<unsigned long long>(step.ask.before.room() / kMiB),
                            static_cast<unsigned long long>(step.ask.before.usage / 1024),
                            static_cast<unsigned long long>(step.ask.after.usage / 1024),
                            static_cast<unsigned long long>(step.ask.back() / kMiB), step.ask.take_ms, step.ask.free_ms,
                            step.returned ? " RETURN" : "");
                std::fflush(stdout);
            }
        }
        frames.push_back({sec_since(epoch), std::chrono::duration<double, std::milli>(Clock::now() - f0).count(), asked});
        const uint64_t used = player.query_budget().usage;
        if (back_at_s < 0 && event_s > 0 && held.slow_bytes && taken <= used + held.slow_bytes / 20) back_at_s = sec_since(epoch) - event_s;
        const auto wake = std::min(f0 + std::chrono::microseconds(16667), deadline);
        if (Clock::now() < wake) std::this_thread::sleep_until(wake);
        return VK_SUCCESS;
    };
    auto frames_until = [&](Clock::time_point until) -> VkResult {
        while (!g_stop.load() && Clock::now() < until && Clock::now() < deadline)
            if (const VkResult r = frame(); r != VK_SUCCESS) return r;
        return VK_SUCCESS;
    };

    if (frames_until(epoch + std::chrono::seconds(10)) != VK_SUCCESS) return std::printf("RESULT GPU error before the event\n"), 1;
    if (o.holder == Holder::Ends) holder.stop();
    if (o.holder == Holder::GivesPart && !(holder.say("give " + std::to_string(o.give_mib) + "\n") && holder.wait_line("GAVE")))
        return std::printf("RESULT the holder gave nothing back\n"), 1;
    const auto event = Clock::now();
    event_s = sec_since(epoch);
    {
        const Budget b = player.query_budget();
        std::printf("event: %s; budget=%llu usage=%llu MiB\n",
                    o.holder == Holder::Ends ? "the holder ended" : o.holder == Holder::Stays ? "none, the holder stays"
                    : o.holder == Holder::None ? "none, no holder" : "the holder gave part back",
                    static_cast<unsigned long long>(b.budget / kMiB), static_cast<unsigned long long>(b.usage / kMiB));
        std::fflush(stdout);
    }
    std::vector<double> looks = o.holder == Holder::Ends || o.holder == Holder::GivesPart ? std::vector<double>{5, 20, 60}
                                                                                       : std::vector<double>{10, 20, 30, 40, 50, 60};
    int newly = 0, newly_max = 0;
    MeasureSummary ms{};
    for (double look : looks) {
        if (look > o.wait_sec + 0.01) break;
        if (o.second_holder && o.mode == Mode::Watch && look > 5.0 && !g_second_told.exchange(true)) second.say("go\n");
        if (frames_until(event + std::chrono::milliseconds(static_cast<int>(look * 1000))) != VK_SUCCESS)
            return std::printf("RESULT GPU error or lost device at %.1fs\n", sec_since(event)), 1;
        if (measure_all(player, border, ms, o.verbose) != VK_SUCCESS)
            return std::printf("RESULT GPU error or lost device while measuring at %.0fs\n", look), 1;
        int changed = 0;
        newly = 0;
        for (size_t i = 0; i < player.blocks.size(); ++i) {
            newly += !start_slow[i] && player.blocks[i].slow;
            changed += before[i] != player.blocks[i].slow;
            before[i] = player.blocks[i].slow;
        }
        newly_max = std::max(newly_max, newly);
        std::printf("look t=%.1fs: slow=%llu MiB (%d blocks) newly_slow=%d changed=%d budget=%llu usage=%llu MiB\n", sec_since(event),
                    static_cast<unsigned long long>(ms.slow_bytes / kMiB), ms.slow_count, newly, changed,
                    static_cast<unsigned long long>(ms.budget.budget / kMiB), static_cast<unsigned long long>(ms.budget.usage / kMiB));
        std::fflush(stdout);
    }
    if (o.second_holder) {
        const bool up = g_second_told.load() && second.wait_line("READY ");
        std::printf("second holder: %s\n", !g_second_told.load() ? "never told to begin" : up ? "has its memory" : "FAILED");
    }
    for (auto& f : frames) f.t_s -= event_s;
    print_frames("before", frames, -1e9, 0.0);
    print_frames("after", frames, 0.0, 1e9);
    if (!look_us.empty())
        std::printf("LOOKS n=%zu med=%.0fus max=%.0fus\n", look_us.size(), median_of(look_us), *std::max_element(look_us.begin(), look_us.end()));
    if (asks)
        std::printf("ASKS n=%d returns=%d take_med=%.3fms take_max=%.3fms free_med=%.3fms free_max=%.3fms longest_call=%.3fms\n", asks, returns,
                    median_of(take_ms), *std::max_element(take_ms.begin(), take_ms.end()), median_of(free_ms),
                    *std::max_element(free_ms.begin(), free_ms.end()), longest_ask_ms);
    if (!o.csv.empty())
        if (FILE* fp = std::fopen(o.csv.c_str(), "w")) {
            std::fprintf(fp, "t_s,frame_ms,asked\n");
            for (const auto& f : frames) std::fprintf(fp, "%.4f,%.3f,%d\n", f.t_s, f.ms, f.asked ? 1 : 0);
            std::fclose(fp);
        }
    const double slow0 = static_cast<double>(held.slow_bytes), slow1 = static_cast<double>(ms.slow_bytes);
    std::printf("RESULT slow_start=%llu MiB slow_end=%llu MiB back=%.1f%% back95_after=%.2fs newly_slow_end=%d newly_slow_max=%d asks=%d returns=%d returned=%llu MiB off=%d\n",
                static_cast<unsigned long long>(held.slow_bytes / kMiB), static_cast<unsigned long long>(ms.slow_bytes / kMiB),
                slow0 > 0 ? 100.0 * std::max(0.0, slow0 - slow1) / slow0 : 100.0, back_at_s, newly, newly_max, asks, returns,
                static_cast<unsigned long long>(returned_mib), session.rule.off() ? 1 : 0);
    std::fflush(stdout);
    return 0;
}

int usage() {
    std::printf("vram_return_gpu_test --mode calibrate|watch|rule\n"
                "  --holder ends|stays|none|gives-part   what the other program does after 10 seconds (ends)\n"
                "  --target-free-mib N   what the holder leaves free at the start (4096)\n"
                "  --give-mib N          with gives-part: how much it gives back\n"
                "  --second-holder       another program takes 4 GB in the middle of the return\n"
                "  --wait-sec N          how long to look after that (60)\n"
                "  --ask-every-ms N      only to test: ask this often, without the limit on returns\n"
                "  --ask-room-mib N      only to test: ask from this much room on, without waiting for it\n"
                "  --frame-csv PATH --timeout S --gpu N --verbose\n");
    return 1;
}

}  // namespace

int main(int argc, char** argv) {
    Options o;
    bool is_holder = false, wait_go = false;
    uint64_t hold_mib = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        auto number = [&]() { return std::strtoull(value().c_str(), nullptr, 10); };
        if (a == "--mode") {
            const std::string m = value();
            if (m != "calibrate" && m != "watch" && m != "rule") return usage();
            o.mode = m == "calibrate" ? Mode::Calibrate : m == "watch" ? Mode::Watch : Mode::Rule;
        } else if (a == "--holder") {
            // alone: this process is the holder
            if (i + 1 >= argc || argv[i + 1][0] == '-') { is_holder = true; continue; }
            const std::string h = value();
            if (h != "ends" && h != "stays" && h != "none" && h != "gives-part") return usage();
            o.holder = h == "ends" ? Holder::Ends : h == "stays" ? Holder::Stays : h == "none" ? Holder::None : Holder::GivesPart;
        } else if (a == "--target-free-mib") o.target_free_mib = number();
        else if (a == "--give-mib") o.give_mib = number();
        else if (a == "--second-holder") o.second_holder = true;
        else if (a == "--wait-sec") o.wait_sec = static_cast<int>(number());
        else if (a == "--ask-every-ms") o.rules.ask_ms = o.rules.idle_ms = o.rules.return_ms = number(), o.rules.look_ms = 100, o.rules.max_returns = UINT32_MAX;
        else if (a == "--ask-room-mib") o.rules.room_bytes = number() * kMiB, o.rules.room_ms = 0;
        else if (a == "--frame-csv") o.csv = value();
        else if (a == "--timeout") o.timeout_sec = static_cast<int>(number());
        else if (a == "--gpu") o.gpu_index = static_cast<int>(number());
        else if (a == "--hold-mib") hold_mib = number();
        else if (a == "--wait-go") wait_go = true;
        else if (a == "--verbose") o.verbose = true;
        else return usage();
    }
    if (is_holder) return run_holder(o.target_free_mib, hold_mib, o.timeout_sec, o.gpu_index, wait_go);

    const auto deadline = Clock::now() + std::chrono::seconds(o.timeout_sec);
#ifdef _WIN32
    SetConsoleCtrlHandler(ctrl_handler, TRUE);
    const int self_pid = static_cast<int>(GetCurrentProcessId());
#else
    signal(SIGTERM, sig_handler);
    signal(SIGINT, sig_handler);
    signal(SIGALRM, sig_handler);
    signal(SIGPIPE, SIG_IGN);  // a holder that is gone
    alarm(static_cast<unsigned int>(o.timeout_sec));
    const int self_pid = static_cast<int>(getpid());
#endif
    std::printf("===");
    for (int i = 1; i < argc; ++i) std::printf(" %s", argv[i]);
    std::printf(" === pid=%d\n", self_pid);
    std::fflush(stdout);

    CalResult cal{};
    if (const int rc = run_calibrate(o.gpu_index, cal); rc != 0) return rc;
    if (o.mode == Mode::Calibrate) return 0;

    uint64_t avail0_mib = 0;
    {
        VkCtx probe;
        if (const int rc = probe.init(false, false, false, o.gpu_index, true); rc != 0) return rc;
        avail0_mib = probe.query_budget().headroom() / kMiB;
    }
    uint64_t phase_a_mib = 0, total_mib = 0;
    const auto schedule = build_schedule(avail0_mib, phase_a_mib, total_mib);
    std::printf("plan: free=%llu MiB, the holder leaves %llu MiB, the player takes %llu MiB (%zu blocks, %llu MiB of it at 0.50)\n",
                static_cast<unsigned long long>(avail0_mib), static_cast<unsigned long long>(o.target_free_mib),
                static_cast<unsigned long long>(total_mib), schedule.size(), static_cast<unsigned long long>(phase_a_mib));
    std::fflush(stdout);

    HolderProc holder, second;
    if (o.holder != Holder::None) {
        if (!holder.start(argv[0], o.target_free_mib, o.timeout_sec, o.gpu_index)) {
            std::fprintf(stderr, "vram_return: the holder did not start\n");
            return 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }
    VkCtx player;
    if (const int rc = player.init(true, true, true, o.gpu_index, true); rc != 0) return rc;
    std::printf("vram_return.h on this device: %s (memory type %u, heap %u)\n", kui::vram::why_text(player.why), player.target.type, player.target.heap);
    if (o.mode == Mode::Rule && player.why != kui::vram::Why::ok) return 77;
    for (size_t i = 0; i < schedule.size(); ++i) {
        if (g_stop.load() || Clock::now() >= deadline) return 1;
        Block b{};
        const VkResult r = player.alloc_block(schedule[i].mib * kMiB, player.vram_type, schedule[i].prio, player.enabled_priority,
                                              0x10101010u + static_cast<uint32_t>(i), b);
        if (r != VK_SUCCESS) {
            std::fprintf(stderr, "vram_return: block %zu (%llu MiB) was refused (%d)\n", i, static_cast<unsigned long long>(schedule[i].mib), static_cast<int>(r));
            return 1;
        }
        player.blocks.push_back(b);
    }
    if (o.second_holder && !second.start(argv[0], 0, o.timeout_sec, o.gpu_index, 4096, /*wait_go=*/true)) {
        std::fprintf(stderr, "vram_return: the second holder did not start\n");
        return 1;
    }
    if (player.run_busy_until(Clock::now() + std::chrono::seconds(1), deadline) != VK_SUCCESS) return 1;
    MeasureSummary held{};
    if (measure_all(player, cal.border_gbps, held, o.verbose) != VK_SUCCESS) return 1;
    std::printf("start: slow=%llu MiB (%d blocks, %.1f/%.1f/%.1f GB/s) fast=%llu MiB (%d blocks, %.1f/%.1f/%.1f GB/s) budget=%llu usage=%llu MiB\n",
                static_cast<unsigned long long>(held.slow_bytes / kMiB), held.slow_count, held.slow_min, held.slow_med, held.slow_max,
                static_cast<unsigned long long>(held.fast_bytes / kMiB), held.fast_count, held.fast_min, held.fast_med, held.fast_max,
                static_cast<unsigned long long>(held.budget.budget / kMiB), static_cast<unsigned long long>(held.budget.usage / kMiB));
    std::fflush(stdout);
    if (held.slow_bytes == 0 && o.holder != Holder::None) {
        std::printf("RESULT the card was full, but no block became slow\n");
        return 2;
    }
    const int rc = run_test(o, player, holder, second, cal.border_gbps, held, deadline);
    player.destroy();
    second.stop();
    holder.stop();
    return rc;
}
