// SPDX-License-Identifier: MIT
// A driver that counts every call vram_return.h makes, and says what was wrong with one. For vram_return_test.cpp and
// vk_vsync_test.cpp.
#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "../vram_return.h"

namespace kui::vram::fake {
template <class T> T handle(uintptr_t v) { return reinterpret_cast<T>(v); }
inline const auto kInstance = handle<VkInstance>(1);
inline const auto kPhysical = handle<VkPhysicalDevice>(2);
inline const auto kDevice = handle<VkDevice>(3), kOther = handle<VkDevice>(4);
inline const auto kBlock = handle<VkDeviceMemory>(0x77);

struct Driver {
    VkPhysicalDevice physical = kPhysical;
    VkDevice device = kDevice;
    uint32_t vendor = kVendorNvidia;
    VkDriverId id = VK_DRIVER_ID_NVIDIA_PROPRIETARY;
    bool names_itself = true;
    uint64_t budget = 10'000 * kMiB, usage = 2'000 * kMiB;
    uint64_t outside = 0;  // what the next free brings back
    bool no_type = false;
    VkResult answer = VK_SUCCESS;
    int properties = 0, reads = 0, takes = 0, gives = 0, alive = 0;
    std::string wrong;
    void (*in_take)() = nullptr;  // called inside the calls
    void (*in_give)() = nullptr;
};
inline Driver d;

inline void VKAPI_CALL properties(VkPhysicalDevice p, VkPhysicalDeviceProperties2* out) {
    ++d.properties;
    if (p != d.physical) d.wrong += "properties of another card; ";
    out->properties.vendorID = d.vendor;
    for (auto* n = static_cast<VkBaseOutStructure*>(out->pNext); n; n = n->pNext)
        if (n->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES && d.names_itself)
            reinterpret_cast<VkPhysicalDeviceDriverProperties*>(n)->driverID = d.id;
}
// As NVIDIA lists them: a small device-local heap first, the card's own, normal memory.
inline void VKAPI_CALL memory(VkPhysicalDevice p, VkPhysicalDeviceMemoryProperties2* out) {
    ++d.reads;
    if (p != d.physical) d.wrong += "memory of another card; ";
    auto& m = out->memoryProperties;
    m = {};
    m.memoryHeapCount = 3;
    m.memoryHeaps[0] = {246 * kMiB, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT};
    m.memoryHeaps[1] = {12'288 * kMiB, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT};
    m.memoryHeaps[2] = {48'000 * kMiB, 0};
    m.memoryTypeCount = 5;
    constexpr auto local = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, seen = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    m.memoryTypes[0] = {0, 2};
    m.memoryTypes[1] = {VkMemoryPropertyFlags(local) | seen, 0};
    m.memoryTypes[2] = {VkMemoryPropertyFlags(local) | seen, 1};
    m.memoryTypes[3] = {d.no_type ? VkMemoryPropertyFlags(local) | seen : VkMemoryPropertyFlags(local), 1};
    m.memoryTypes[4] = {seen, 2};
    for (auto* n = static_cast<VkBaseOutStructure*>(out->pNext); n; n = n->pNext)
        if (n->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT) {
            auto* b = reinterpret_cast<VkPhysicalDeviceMemoryBudgetPropertiesEXT*>(n);
            b->heapBudget[0] = 200 * kMiB;
            b->heapBudget[1] = d.budget, b->heapUsage[1] = d.usage;
            b->heapBudget[2] = 40'000 * kMiB;
        }
}
inline VkResult VKAPI_CALL take(VkDevice device, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks* cb, VkDeviceMemory* out) {
    ++d.takes;
    if (d.in_take) d.in_take();
    const auto* priority = static_cast<const VkMemoryPriorityAllocateInfoEXT*>(info->pNext);
    if (device != d.device || cb || info->allocationSize != kMiB || info->memoryTypeIndex != 3) d.wrong += "another allocation than meant; ";
    if (!priority || priority->sType != VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT || priority->priority != 1.0f || priority->pNext)
        d.wrong += "not at the highest priority; ";
    if (d.answer != VK_SUCCESS) return d.answer;
    ++d.alive;
    d.usage += info->allocationSize;
    *out = kBlock;
    return VK_SUCCESS;
}
inline void VKAPI_CALL give(VkDevice device, VkDeviceMemory block, const VkAllocationCallbacks* cb) {
    ++d.gives;
    if (d.in_give) d.in_give();
    if (device != d.device || block != kBlock || cb || d.alive != 1) d.wrong += "freed something else; ";
    --d.alive;
    d.usage += d.outside - kMiB;
    d.outside = 0;
}

// The game's create info: both extensions, both features, among others.
struct Game {
    VkPhysicalDeviceFeatures2 first{};
    VkPhysicalDeviceMemoryPriorityFeaturesEXT priority{};
    VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT pageable{};
    std::vector<const char*> exts = {"VK_KHR_swapchain", VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME, VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME};
    VkDeviceCreateInfo ci{};
    Game() {
        first.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        first.pNext = &priority;
        priority.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT;
        priority.memoryPriority = VK_TRUE;
        priority.pNext = &pageable;
        pageable.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT;
        pageable.pageableDeviceLocalMemory = VK_TRUE;
        ci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        ci.pNext = &first;
        link();
    }
    Game(const Game&) = delete;
    void link() { ci.enabledExtensionCount = static_cast<uint32_t>(exts.size()), ci.ppEnabledExtensionNames = exts.data(); }
};

inline Target target() {
    Target t;
    t.instance = kInstance, t.physical = d.physical, t.device = d.device;
    t.memory = memory, t.allocate = take, t.free = give;
    return t;
}
}  // namespace kui::vram::fake
