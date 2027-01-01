// SPDX-License-Identifier: MIT
// gate: binder localRender (vk.cpp's part: reads the create info the game hands to Vulkan for its device; the rest are Kiln's own Vulkan calls)
// kiln.ui: asks NVIDIA's driver under Wine to take the game's memory back into graphics memory once there is room again
// (kiln.json ui.videoMemoryReturn, KILN_UI_VIDEO_MEMORY_RETURN). The rule is vram_return_core.h; this is the Vulkan side:
// which devices it may run on, and the ask itself. vk.cpp, the fake-driver test and the graphics-card test all use this
// file, so what was measured is what runs.
//
// Kiln hooks none of the game's memory calls and touches none of its blocks. The ask is one block of Kiln's own, taken and
// given back at once. Its caller holds off the end of the device meanwhile (vk.cpp, g_vram_mu).
#pragma once
#include <chrono>
#include <cstdint>
#include <cstring>
#include <vector>
#include <vulkan/vulkan.h>
#include "vram_return_core.h"

namespace kui::vram {

inline constexpr uint64_t kAskBytes = kMiB;    // enough: the driver looks at all memory of the device, whatever the size
inline constexpr float kAskPriority = 1.0f;    // below the game's own (0.5 and 0.75) the block never gets onto a full card
inline constexpr uint32_t kVendorNvidia = 0x10DE;  // kiln-game-value: not a game value: NVIDIA's PCI vendor number

enum class Why : uint32_t { ok, switched_off, not_wine, not_nvidia, extensions, no_budget, no_memory_type, no_functions };
inline const char* why_text(Why w) {
    switch (w) {
        case Why::ok: return "on";
        case Why::switched_off: return "it is switched off";
        case Why::not_wine: return "the game does not run under Wine or Proton";
        case Why::not_nvidia: return "the card does not run on NVIDIA's own driver";
        case Why::extensions: return "the game did not turn on both memory features (VK_EXT_pageable_device_local_memory, VK_EXT_memory_priority)";
        case Why::no_budget: return "the driver does not say how much graphics memory is free";
        case Why::no_memory_type: return "the card has no graphics memory of its own";
        case Why::no_functions: return "the driver's memory functions were not found";
    }
    return "?";
}

// A device Kiln may ask on, with all it needs for it.
struct Target {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    uint32_t type = UINT32_MAX, heap = UINT32_MAX;
    PFN_vkGetPhysicalDeviceMemoryProperties2 memory = nullptr;
    PFN_vkAllocateMemory allocate = nullptr;
    PFN_vkFreeMemory free = nullptr;
};

// What the conditions are read from.
struct Found {
    bool on = false, wine = false;
    const VkDeviceCreateInfo* game = nullptr;  // as the game made it
    PFN_vkGetPhysicalDeviceProperties2 properties = nullptr;
};

// Both extensions in the game's create info, and both features on. The chain is the game's own memory: bounded.
inline bool game_turned_on(const VkDeviceCreateInfo* ci) {
    if (!ci || !ci->ppEnabledExtensionNames) return false;
    bool pageable = false, priority = false;
    for (uint32_t i = 0; i < ci->enabledExtensionCount; ++i) {
        const char* name = ci->ppEnabledExtensionNames[i];
        if (!name) continue;
        pageable |= std::strcmp(name, VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME) == 0;
        priority |= std::strcmp(name, VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME) == 0;
    }
    if (!pageable || !priority) return false;
    bool pageable_on = false, priority_on = false;
    auto* p = static_cast<const VkBaseInStructure*>(ci->pNext);
    for (int i = 0; p && i < 64; ++i, p = p->pNext) {
        if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT)
            pageable_on |= reinterpret_cast<const VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT*>(p)->pageableDeviceLocalMemory == VK_TRUE;
        else if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT)
            priority_on |= reinterpret_cast<const VkPhysicalDeviceMemoryPriorityFeaturesEXT*>(p)->memoryPriority == VK_TRUE;
    }
    return pageable_on && priority_on;
}

// NVIDIA's own driver, not Mesa's for the same cards: only there was this measured. A driver that does not name itself
// leaves the struct as it is.
inline bool nvidia_driver(PFN_vkGetPhysicalDeviceProperties2 fn, VkPhysicalDevice physical) {
    if (!fn) return false;
    VkPhysicalDeviceDriverProperties driver{};
    driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
    VkPhysicalDeviceProperties2 p{};
    p.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p.pNext = &driver;
    fn(physical, &p);
    return p.properties.vendorID == kVendorNvidia && driver.driverID == VK_DRIVER_ID_NVIDIA_PROPRIETARY;
}

struct Reading {
    uint64_t budget = 0, usage = 0;
    uint64_t room() const { return budget > usage ? budget - usage : 0; }
};
inline VkPhysicalDeviceMemoryProperties read_memory(const Target& t, VkPhysicalDeviceMemoryBudgetPropertiesEXT& b) {
    b = {};
    b.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
    VkPhysicalDeviceMemoryProperties2 m{};
    m.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
    m.pNext = &b;
    t.memory(t.physical, &m);
    return m.memoryProperties;
}
inline Reading read(const Target& t) {
    VkPhysicalDeviceMemoryBudgetPropertiesEXT b;
    (void)read_memory(t, b);
    return {b.heapBudget[t.heap], b.heapUsage[t.heap]};
}

// The card's own memory as the game's large blocks use it: the largest device-local heap, a type the processor does not see.
inline bool pick_type(const VkPhysicalDeviceMemoryProperties& m, uint32_t& type, uint32_t& heap) {
    type = heap = UINT32_MAX;
    VkDeviceSize best = 0;
    for (uint32_t h = 0; h < m.memoryHeapCount && h < VK_MAX_MEMORY_HEAPS; ++h)
        if ((m.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && m.memoryHeaps[h].size > best)
            best = m.memoryHeaps[h].size, heap = h;
    if (heap == UINT32_MAX) return false;
    for (uint32_t i = 0; i < m.memoryTypeCount && i < VK_MAX_MEMORY_TYPES; ++i) {
        const auto flags = m.memoryTypes[i].propertyFlags;
        if (m.memoryTypes[i].heapIndex == heap && (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) && !(flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
            type = i;
            return true;
        }
    }
    return false;
}

// All conditions, once per device. Fills t.type and t.heap. Nothing is taken from the device here.
inline Why check(Target& t, const Found& f) {
    if (!f.on) return Why::switched_off;
    if (!f.wine) return Why::not_wine;
    if (!nvidia_driver(f.properties, t.physical)) return Why::not_nvidia;
    if (!game_turned_on(f.game)) return Why::extensions;
    if (!t.memory) return Why::no_budget;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT b;
    const VkPhysicalDeviceMemoryProperties m = read_memory(t, b);
    if (!pick_type(m, t.type, t.heap)) return Why::no_memory_type;
    if (!b.heapBudget[t.heap]) return Why::no_budget;
    if (!t.device || !t.allocate || !t.free) return Why::no_functions;
    return Why::ok;
}

struct Asked {
    VkResult result = VK_SUCCESS;
    Reading before, after;
    double take_ms = 0, free_ms = 0;
    uint64_t back() const { return after.usage > before.usage ? after.usage - before.usage : 0; }
};
// The ask: one small block at the highest priority, given back at once. The driver moves the memory inside the second call.
inline Asked ask(const Target& t) {
    using clock = std::chrono::steady_clock;
    const auto ms = [](clock::time_point from) { return std::chrono::duration<double, std::milli>(clock::now() - from).count(); };
    Asked a;
    a.before = read(t);
    VkMemoryPriorityAllocateInfoEXT priority{};
    priority.sType = VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT;
    priority.priority = kAskPriority;
    VkMemoryAllocateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    info.pNext = &priority;
    info.allocationSize = kAskBytes;
    info.memoryTypeIndex = t.type;
    VkDeviceMemory block = VK_NULL_HANDLE;
    const auto take = clock::now();
    a.result = t.allocate(t.device, &info, nullptr, &block);
    a.take_ms = ms(take);
    if (a.result != VK_SUCCESS) return a;
    const auto give = clock::now();
    t.free(t.device, block, nullptr);
    a.free_ms = ms(give);
    a.after = read(t);
    return a;
}

// The devices and the rule together: one step after each of the game's presents. Not locked: the caller's.
class Session {
  public:
    explicit Session(const Rules& rules = {}) : rule(rules) {}
    Rule rule;

    void device_made(const Target& t) {
        device_gone(t.device);  // an older one that had this handle
        targets_.push_back(t);
        rule.restart();
    }
    void device_gone(VkDevice device) {
        std::erase_if(targets_, [&](const Target& t) { return t.device == device; });
    }
    void instance_gone(VkInstance instance) {
        std::erase_if(targets_, [&](const Target& t) { return t.instance == instance; });
    }

    struct Step {
        bool asked = false, returned = false;
        Asked ask;
    };
    // After the game's present on `device` came back with `present`. `swapchains`: how many the game has made so far; a new
    // one (a start, a resize) begins the wait anew.
    Step after_present(VkDevice device, VkResult present, uint64_t swapchains, uint64_t now_ms) {
        Step s;
        if (rule.off()) return s;
        if (present == VK_ERROR_DEVICE_LOST) {
            rule.stop();
            return s;
        }
        if (present < 0 || device != device_ || swapchains != swapchains_) {
            device_ = device, swapchains_ = swapchains;
            rule.restart();
        }
        if (present < 0 || !rule.look_due(now_ms)) return s;
        const Target* t = nullptr;
        for (const Target& one : targets_)
            if (one.device == device) t = &one;
        if (!t) return s;
        const Reading r = read(*t);
        if (!rule.look(now_ms, r.budget, r.usage)) return s;
        s.asked = true;
        s.ask = ask(*t);
        s.returned = rule.asked(now_ms, s.ask.result == VK_SUCCESS, s.ask.back(), s.ask.take_ms + s.ask.free_ms);
        return s;
    }

  private:
    std::vector<Target> targets_;
    VkDevice device_ = VK_NULL_HANDLE;
    uint64_t swapchains_ = 0;
};

}  // namespace kui::vram
