// SPDX-License-Identifier: MIT
// gate: binder localScreen (the game's finished picture and its command buffer, as kiln.ui hands them over: the effects between the world
// and the UI are drawn there for the client-owned kind localScreen, schema/registry/localScreen.json)
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include "world_pass.h"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#if defined(__clang__)
#pragma clang diagnostic ignored "-Wc23-extensions"
#endif

namespace kscreen {
namespace {

// Committed, built by shaders/build.sh: building Kiln needs no shader compiler.
alignas(4) const unsigned char kCopy[] = {
#embed "shaders/build/world_copy.spv"
};
alignas(4) const unsigned char kPlain[] = {
#embed "shaders/build/world_plain.spv"
};
alignas(4) const unsigned char kAmount[] = {
#embed "shaders/build/world_amount.spv"
};
alignas(4) const unsigned char kDraw[] = {
#embed "shaders/build/world_draw.spv"
};

constexpr uint32_t kSlots = 6;         // frames Kiln keeps room for; the game has 2 on their way
constexpr uint32_t kTimes = 31;        // frames the GPU time is the median of
constexpr VkDeviceSize kWorldAt = 1024;  // the World buffer behind the Frame buffer; 256 is the coarsest alignment Vulkan allows a device
constexpr VkDeviceSize kSlotBytes = 1536;
constexpr uint32_t kLayers = KILN_SCREEN_MAX_EFFECTS;
constexpr Distance kFree{-1, -1, 0, 0};  // a layer nothing uses; no effect has such a distance
enum Binding : uint32_t { kFrame, kScene, kDepth, kKept, kWorld, kEdge, kResult, kAmounts, kAmountsOut, kBindings };
constexpr VkDescriptorType kTypes[kBindings] = {
    VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
    VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_SAMPLER,
    VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,  VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
enum Step : uint32_t { kNone, kMeasured, kRead, kDrawn };
enum Set : uint32_t { kSetAmount, kSetCopy, kSetDraw, kSets };
enum Pipe : uint32_t { kPipeAmount, kPipeCopy, kPipePlain, kPipeDraw, kPipes };

// shaders/world.hlsl's World constant buffer
struct GpuDistance {
    float centre[3], sky, low, high, turned, fresh;
};
struct GpuWorld {
    float used[2], size[2], jitter[2], tangent[2], near_plane, far_plane;
    uint32_t layers;
    float hdr;
    GpuDistance at[kLayers];
};
static_assert(sizeof(GpuWorld) == 48 + 32 * kLayers);  // kiln-game-value: not a game value: what world.hlsl reads, Kiln's own
static_assert(sizeof(GpuFrame) <= kWorldAt && kWorldAt % 256 == 0 && sizeof(GpuWorld) <= kSlotBytes - kWorldAt && kSlotBytes % 256 == 0);

#define KWORLD_DEVICE_FNS(X)                                                                                                         \
    X(vkCreateImage) X(vkDestroyImage) X(vkCreateImageView) X(vkDestroyImageView) X(vkGetImageMemoryRequirements) X(vkAllocateMemory) \
    X(vkFreeMemory) X(vkBindImageMemory) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory)  \
    X(vkMapMemory) X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout)    \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateComputePipelines) X(vkDestroyPipeline) X(vkCreateDescriptorPool)   \
    X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreateQueryPool) X(vkDestroyQueryPool)       \
    X(vkCreateSampler) X(vkDestroySampler) X(vkGetQueryPoolResults) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp) X(vkCmdPipelineBarrier) X(vkCmdBindPipeline)               \
    X(vkCmdBindDescriptorSets) X(vkCmdDispatch)

struct Fns {
#define KWORLD_FN(n) PFN_##n n = nullptr;
    KWORLD_DEVICE_FNS(KWORLD_FN)
#undef KWORLD_FN
};

// What the images are made for: the picture, and with a distance the depth and how many different ones there are.
struct Shape {
    uint32_t width = 0, height = 0;
    VkFormat copy = VK_FORMAT_UNDEFINED;
    uint32_t layers = 0, depth_width = 0, depth_height = 0;
    bool picture(const Shape& s) const { return width == s.width && height == s.height && copy == s.copy; }
    bool depth(const Shape& s) const { return layers >= s.layers && depth_width == s.depth_width && depth_height == s.depth_height; }
    bool does(const Shape& s) const { return picture(s) && (!s.layers || depth(s)); }
};

struct Images {
    Shape shape;
    std::vector<VkImage> images;
    std::vector<VkDeviceMemory> memory;
    std::vector<VkImageView> views;
    // which of them; the last two only with layers. Both stay in the general layout, as soon as they are used
    static constexpr uint32_t copy = 0, amounts = 1, kept = 2;
    bool amounts_used = false, kept_used = false;
    uint64_t last = 0;  // the last frame that used them
};

// One of the game's frames: what its commands read, so untouched until the GPU is through with it.
struct Slot {
    uint64_t frame = 0;
    Step step = kNone;
    VkDescriptorSet sets[kSets] = {};
    bool layered = false;  // an effect of this frame has a distance
    uint32_t stamps = 0;   // pairs of timestamps written
};
constexpr uint32_t kPairs = kSets;

}  // namespace

struct WorldPass::Impl {
    LogFn log_fn;
    Clock clock;
    std::thread builder;  // the present's
    std::atomic<bool> building{false};
    std::atomic<bool> is_off{false};
    std::atomic<double> last_seen{0};

    mutable std::mutex mu;  // everything below. The builder takes it only to put down what it made
    WorldStatus stats;
    VkDevice device = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    Fns fn;
    PFN_vkGetPhysicalDeviceMemoryProperties get_memory = nullptr;
    float tick_ns = 0;
    uint64_t valid_mask = 0;
    // the device's, made once
    bool made = false;
    VkShaderModule modules[kPipes] = {};
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipelines[kPipes] = {};
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
    VkBuffer uniforms = VK_NULL_HANDLE;
    VkDeviceMemory uniforms_memory = VK_NULL_HANDLE;
    uint8_t* uniforms_map = nullptr;
    VkQueryPool queries = VK_NULL_HANDLE;
    VkSampler edge = VK_NULL_HANDLE;
    // the picture's
    Shape wanted;
    uint32_t room = kLayers;     // how many distances the graphics memory has room for: less once images for more could not be made
    std::unique_ptr<Images> images, next;  // next: just built, taken when a frame begins and never within one
    std::vector<std::unique_ptr<Images>> retired;
    Layers held;                 // what each layer measures
    bool warm[kLayers] = {};     // it was drawn with: there is something to keep
    Slot slots[kSlots];
    uint64_t current = 0;        // the frame under way
    uint64_t completed = 0;
    float times[kTimes] = {};
    uint32_t times_n = 0, times_at = 0;
    bool logged_first = false;

    Impl(LogFn l, Clock c) : log_fn(l), clock(c) {}

    void logf(int level, const char* fmt, ...) {
        char text[512];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(text, sizeof text, fmt, ap);
        va_end(ap);
        if (log_fn) log_fn(level, text);
    }

    void turn_off(const char* what, VkResult r) {  // under mu
        if (is_off.exchange(true)) return;
        char text[160];
        std::snprintf(text, sizeof text, "%s could not be made (VkResult %d)", what, static_cast<int>(r));
        stats.off = true;
        stats.ready = false;
        stats.reason = text;
        logf(KILN_LOG_ERROR, "screen: effects between the world and the HUD are off, the game carries on: %s", text);
    }

    bool load(const KilnUiPreOverlay& p) {
        auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(p.get_device_proc_addr);
        auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(p.get_instance_proc_addr);
        if (!gdpa || !gipa) return false;
        const auto instance = static_cast<VkInstance>(p.instance);
        device = static_cast<VkDevice>(p.device);
        physical = static_cast<VkPhysicalDevice>(p.physical_device);
        bool ok = true;
#define KWORLD_FN(n)                                    \
    fn.n = reinterpret_cast<PFN_##n>(gdpa(device, #n)); \
    if (!fn.n) ok = false;
        KWORLD_DEVICE_FNS(KWORLD_FN)
#undef KWORLD_FN
        get_memory = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(gipa(instance, "vkGetPhysicalDeviceMemoryProperties"));
        auto props = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(instance, "vkGetPhysicalDeviceProperties"));
        auto families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(gipa(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
        if (!ok || !get_memory || !props || !families) return false;
        // The game records and presents on the same family. Without timestamps there the GPU time is not measured (0).
        VkPhysicalDeviceProperties pd{};
        props(physical, &pd);
        uint32_t n = 0;
        families(physical, &n, nullptr);
        std::vector<VkQueueFamilyProperties> f(n);
        families(physical, &n, f.data());
        const uint32_t bits = p.queue_family < n ? f[p.queue_family].timestampValidBits : 0;
        tick_ns = bits ? pd.limits.timestampPeriod : 0;
        valid_mask = bits >= 64 ? ~0ull : (1ull << bits) - 1;
        return true;
    }

    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want) const {
        VkPhysicalDeviceMemoryProperties m{};
        get_memory(physical, &m);
        for (uint32_t i = 0; i < m.memoryTypeCount; ++i)
            if ((bits & (1u << i)) && (m.memoryTypes[i].propertyFlags & want) == want) return i;
        return UINT32_MAX;
    }

    // ---- building, on the builder's thread, without the lock: nobody else touches these until `made` -------------------------------

    VkResult make_pipelines(const char** what) {
        VkResult r;
        *what = "a shader";
        const std::pair<const unsigned char*, size_t> code[kPipes] = {
            {kAmount, sizeof kAmount}, {kCopy, sizeof kCopy}, {kPlain, sizeof kPlain}, {kDraw, sizeof kDraw}};
        for (uint32_t i = 0; i < kPipes; ++i) {
            VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            ci.codeSize = code[i].second;
            ci.pCode = reinterpret_cast<const uint32_t*>(code[i].first);
            if ((r = fn.vkCreateShaderModule(device, &ci, nullptr, &modules[i])) != VK_SUCCESS) return r;
        }
        *what = "a descriptor layout";
        std::vector<VkDescriptorSetLayoutBinding> bindings;  // one layout for every step; each fills what its shader reads
        std::vector<VkDescriptorPoolSize> sizes;
        for (uint32_t i = 0; i < kBindings; ++i) {
            bindings.push_back({i, kTypes[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
            sizes.push_back({kTypes[i], kSlots * kSets});
        }
        VkDescriptorSetLayoutCreateInfo di{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        di.bindingCount = static_cast<uint32_t>(bindings.size());
        di.pBindings = bindings.data();
        if ((r = fn.vkCreateDescriptorSetLayout(device, &di, nullptr, &set_layout)) != VK_SUCCESS) return r;
        *what = "a pipeline layout";
        VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        li.setLayoutCount = 1;
        li.pSetLayouts = &set_layout;
        if ((r = fn.vkCreatePipelineLayout(device, &li, nullptr, &layout)) != VK_SUCCESS) return r;
        *what = "a pipeline";
        const char* entries[kPipes] = {"cs_amount", "cs_copy", "cs_plain", "cs_world"};
        for (uint32_t i = 0; i < kPipes; ++i) {
            VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            ci.stage.module = modules[i];
            ci.stage.pName = entries[i];
            ci.layout = layout;
            if ((r = fn.vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &ci, nullptr, &pipelines[i])) != VK_SUCCESS) return r;
        }
        *what = "the descriptors";
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets = kSlots * kSets;
        pi.poolSizeCount = static_cast<uint32_t>(sizes.size());
        pi.pPoolSizes = sizes.data();
        if ((r = fn.vkCreateDescriptorPool(device, &pi, nullptr, &descriptors)) != VK_SUCCESS) return r;
        for (Slot& s : slots) {
            VkDescriptorSetLayout same[kSets];
            std::fill(std::begin(same), std::end(same), set_layout);
            VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            ai.descriptorPool = descriptors;
            ai.descriptorSetCount = kSets;
            ai.pSetLayouts = same;
            if ((r = fn.vkAllocateDescriptorSets(device, &ai, s.sets)) != VK_SUCCESS) return r;
        }
        *what = "a sampler";
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if ((r = fn.vkCreateSampler(device, &si, nullptr, &edge)) != VK_SUCCESS) return r;
        *what = "the uniform buffer";
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = kSlots * kSlotBytes;
        bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        if ((r = fn.vkCreateBuffer(device, &bi, nullptr, &uniforms)) != VK_SUCCESS) return r;
        VkMemoryRequirements need{};
        fn.vkGetBufferMemoryRequirements(device, uniforms, &need);
        VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mi.allocationSize = need.size;
        mi.memoryTypeIndex = memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        void* map = nullptr;
        if (mi.memoryTypeIndex == UINT32_MAX) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        if ((r = fn.vkAllocateMemory(device, &mi, nullptr, &uniforms_memory)) != VK_SUCCESS ||
            (r = fn.vkBindBufferMemory(device, uniforms, uniforms_memory, 0)) != VK_SUCCESS ||
            (r = fn.vkMapMemory(device, uniforms_memory, 0, VK_WHOLE_SIZE, 0, &map)) != VK_SUCCESS)
            return r;
        uniforms_map = static_cast<uint8_t*>(map);
        if (tick_ns > 0) {
            VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
            qi.queryCount = kSlots * kPairs * 2;
            if (fn.vkCreateQueryPool(device, &qi, nullptr, &queries) != VK_SUCCESS) queries = VK_NULL_HANDLE;  // then it isn't measured
        }
        return VK_SUCCESS;
    }

    VkResult make_image(Images& to, VkFormat format, uint32_t w, uint32_t h, uint32_t layers = 0) {  // layers 0: not an array
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = format;
        ci.extent = {w, h, 1};
        ci.mipLevels = 1;
        ci.arrayLayers = std::max(layers, 1u);
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        VkResult r;
        VkImage image = VK_NULL_HANDLE;
        if ((r = fn.vkCreateImage(device, &ci, nullptr, &image)) != VK_SUCCESS) return r;
        to.images.push_back(image);
        VkMemoryRequirements need{};
        fn.vkGetImageMemoryRequirements(device, image, &need);
        VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mi.allocationSize = need.size;
        mi.memoryTypeIndex = memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkDeviceMemory memory = VK_NULL_HANDLE;
        if (mi.memoryTypeIndex == UINT32_MAX) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        if ((r = fn.vkAllocateMemory(device, &mi, nullptr, &memory)) != VK_SUCCESS) return r;
        to.memory.push_back(memory);
        if ((r = fn.vkBindImageMemory(device, image, memory, 0)) != VK_SUCCESS) return r;
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = image;
        vi.viewType = layers ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        vi.format = format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, ci.arrayLayers};
        VkImageView view = VK_NULL_HANDLE;
        if ((r = fn.vkCreateImageView(device, &vi, nullptr, &view)) != VK_SUCCESS) return r;
        to.views.push_back(view);
        return VK_SUCCESS;
    }

    VkResult make_images(Images& to) {  // in the order of Images' numbers
        const Shape& s = to.shape;
        VkResult r = make_image(to, s.copy, s.width, s.height);
        if (r == VK_SUCCESS && s.layers) r = make_image(to, VK_FORMAT_R16_SFLOAT, s.depth_width, s.depth_height, s.layers);
        if (r == VK_SUCCESS && s.layers) r = make_image(to, VK_FORMAT_R16_SFLOAT, s.width, s.height, s.layers);
        return r;
    }

    // No memory for that many distances: what plays goes on with half of them, without one at last. The next present builds that if it isn't there.
    void fewer(uint32_t layers) {  // under mu
        room = layers;
        wanted.layers = std::min(wanted.layers, room);
        if (layers) logf(KILN_LOG_WARN, "screen: the graphics memory has room for %u different distance%s of effects in the world at once: one more isn't drawn", layers, layers == 1 ? "" : "s");
        else logf(KILN_LOG_WARN, "screen: the graphics memory has no room for effects that follow the distance: they aren't drawn, the others in the world are");
    }

    void build(bool all, Shape shape) {
        const char* what = "";
        VkResult r = VK_SUCCESS;
        if (all) r = make_pipelines(&what);
        const bool ready = r == VK_SUCCESS;
        std::unique_ptr<Images> fresh;
        if (r == VK_SUCCESS && shape.width) {
            fresh = std::make_unique<Images>();
            fresh->shape = shape;
            what = "the images for effects in the world";
            r = make_images(*fresh);
        }
        {
            std::lock_guard<std::mutex> lk(mu);
            if (ready) stats.ready = made = true;
            if (r == VK_SUCCESS) {
                if (fresh) {
                    if (next) destroy(*next);  // no frame has taken them
                    next = std::move(fresh);
                }
            } else {
                if (fresh) destroy(*fresh);
                if (r == VK_ERROR_OUT_OF_DEVICE_MEMORY && ready && shape.layers) fewer(shape.layers / 2);
                else turn_off(what, r);
            }
        }
        building.store(false, std::memory_order_release);
    }

    // ---- going away ----------------------------------------------------------------------------------------------------------------

    void destroy(Images& i) {
        for (VkImageView v : i.views) fn.vkDestroyImageView(device, v, nullptr);
        for (VkImage v : i.images) fn.vkDestroyImage(device, v, nullptr);
        for (VkDeviceMemory m : i.memory) fn.vkFreeMemory(device, m, nullptr);
        i = Images{};
    }

    bool lacks() const {  // the last frames asked for images that aren't there
        const Images* newest = next ? next.get() : images.get();
        return wanted.width && !(newest && newest->shape.does(wanted));
    }

    void free_retired() {
        std::erase_if(retired, [&](std::unique_ptr<Images>& i) {
            if (i->last > completed) return false;
            destroy(*i);
            return true;
        });
    }

    void join() {
        if (builder.joinable()) builder.join();
    }

    void drop_all() {
        if (!device) return;
        if (images) destroy(*images);
        if (next) destroy(*next);
        for (auto& i : retired) destroy(*i);
        images.reset();
        next.reset();
        retired.clear();
        if (edge) fn.vkDestroySampler(device, edge, nullptr);
        edge = VK_NULL_HANDLE;
        if (queries) fn.vkDestroyQueryPool(device, queries, nullptr);
        if (uniforms) fn.vkDestroyBuffer(device, uniforms, nullptr);
        if (uniforms_memory) fn.vkFreeMemory(device, uniforms_memory, nullptr);  // unmaps it
        if (descriptors) fn.vkDestroyDescriptorPool(device, descriptors, nullptr);
        for (VkPipeline& p : pipelines)
            if (p) fn.vkDestroyPipeline(device, std::exchange(p, VK_NULL_HANDLE), nullptr);
        if (layout) fn.vkDestroyPipelineLayout(device, layout, nullptr);
        if (set_layout) fn.vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
        for (VkShaderModule& m : modules)
            if (m) fn.vkDestroyShaderModule(device, std::exchange(m, VK_NULL_HANDLE), nullptr);
        queries = VK_NULL_HANDLE;
        uniforms = VK_NULL_HANDLE;
        uniforms_memory = VK_NULL_HANDLE;
        uniforms_map = nullptr;
        descriptors = VK_NULL_HANDLE;
        layout = VK_NULL_HANDLE;
        set_layout = VK_NULL_HANDLE;
        device = VK_NULL_HANDLE;
        made = stats.ready = false;
        wanted = Shape{};
        room = kLayers;
        held = Layers{};
        completed = current = 0;  // the next device counts anew
        for (Slot& s : slots) s = Slot{};
    }

    // ---- a frame, under mu -----------------------------------------------------------------------------------------------------------

    void begin(uint64_t frame) {
        if (frame == current) return;
        current = frame;
        if (!next) return;
        if (images) retired.push_back(std::move(images));
        images = std::move(next);
        held = Layers{};  // nothing is kept in them yet, and they can have fewer layers than the ones before
    }

    // Which layer measures what. A distance keeps its layer while an effect has it, or what is kept of it would start anew. More of them than
    // there are layers: the last ones wait for the larger images.
    void assign(const Layers& need) {
        for (uint32_t i = 0; i < held.count; ++i)
            if (!need.of(held.at[i])) held.at[i] = kFree;
        for (uint32_t n = 0; n < need.count; ++n) {
            if (held.of(need.at[n])) continue;
            uint32_t i = 0;
            while (i < held.count && !(held.at[i] == kFree)) ++i;
            if (i >= images->shape.layers) break;
            held.at[i] = need.at[n];
            held.count = std::max(held.count, i + 1);
            warm[i] = false;
        }
        while (held.count && held.at[held.count - 1] == kFree) --held.count;
    }

    void collect(uint32_t slot) {
        Slot& s = slots[slot];
        const uint32_t pairs = std::exchange(s.stamps, 0);
        if (!queries || !pairs) return;
        uint64_t t[kPairs * 2] = {};
        if (fn.vkGetQueryPoolResults(device, queries, slot * kPairs * 2, pairs * 2, sizeof t, t, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
            return;
        uint64_t ticks = 0;
        for (uint32_t i = 0; i < pairs; ++i) ticks += (t[2 * i + 1] - t[2 * i]) & valid_mask;
        times[times_at] = static_cast<float>(static_cast<double>(ticks) * tick_ns / 1e6);
        times_at = (times_at + 1) % kTimes;
        times_n = std::min(times_n + 1, kTimes);
    }

    // This frame's slot, or the one that was free the longest. None: the GPU is still at all of them.
    Slot* slot_for(uint64_t frame) {
        Slot* free = nullptr;
        for (Slot& s : slots) {
            if (s.frame == frame) return &s;
            if (s.frame <= completed && (!free || s.frame < free->frame)) free = &s;
        }
        if (!free) return nullptr;
        collect(static_cast<uint32_t>(free - slots));
        free->frame = frame;
        free->step = kNone;
        return free;
    }

    // What the GPU did since the last command, timed: everything before a stamp is through when it is written.
    template <class Record>
    void timed(VkCommandBuffer cb, Slot& s, Record&& record) {
        const uint32_t at = (static_cast<uint32_t>(&s - slots) * kPairs + s.stamps) * 2;
        const bool measure = queries && s.stamps < kPairs;
        if (measure) {
            fn.vkCmdResetQueryPool(cb, queries, at, 2);
            fn.vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, at);
        }
        record();
        if (measure) {
            fn.vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, at + 1);
            ++s.stamps;
        }
    }

    static VkImageMemoryBarrier move(VkImage image, VkImageLayout from, VkImageLayout to, VkAccessFlags before, VkAccessFlags after) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask = before;
        b.dstAccessMask = after;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
        return b;
    }
    void barrier(VkCommandBuffer cb, const VkImageMemoryBarrier& b) {
        fn.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    }

    struct View {
        Binding binding;
        VkImageView view;
        VkImageLayout layout;
    };
    void point(const Slot& s, Set set, std::initializer_list<View> views) {
        const VkDeviceSize base = static_cast<VkDeviceSize>(&s - slots) * kSlotBytes;
        const VkDescriptorBufferInfo frame{uniforms, base, sizeof(GpuFrame)}, world{uniforms, base + kWorldAt, sizeof(GpuWorld)};
        VkDescriptorImageInfo info[kBindings]{};
        VkWriteDescriptorSet w[kBindings]{};
        uint32_t n = 0;
        const auto put = [&](Binding binding, const VkDescriptorBufferInfo* buffer) {
            w[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[n].dstSet = s.sets[set];
            w[n].dstBinding = binding;
            w[n].descriptorCount = 1;
            w[n].descriptorType = kTypes[binding];
            w[n].pBufferInfo = buffer;
            w[n].pImageInfo = &info[n];
            ++n;
        };
        put(kFrame, &frame);
        put(kWorld, &world);
        for (const View& v : views) {
            info[n] = {v.binding == kEdge ? edge : VK_NULL_HANDLE, v.view, v.layout};
            put(v.binding, nullptr);
        }
        fn.vkUpdateDescriptorSets(device, n, w, 0, nullptr);
    }

    void dispatch(VkCommandBuffer cb, const Slot& s, Set set, Pipe pipe, uint32_t w, uint32_t h) {
        fn.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines[pipe]);
        fn.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &s.sets[set], 0, nullptr);
        fn.vkCmdDispatch(cb, (w + 7) / 8, (h + 7) / 8, 1);
    }

    static constexpr VkImageLayout kSampled = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kGeneral = VK_IMAGE_LAYOUT_GENERAL;
    static constexpr VkAccessFlags kReads = VK_ACCESS_SHADER_READ_BIT, kWrites = VK_ACCESS_SHADER_WRITE_BIT;

    void measure(const KilnFinishedDepth& p, const Mixer& effects) {
        const Layers need = effects.distances();
        if (!need.count) return;
        begin(p.frame);
        wanted.depth_width = p.tex_width;
        wanted.depth_height = p.tex_height;
        while (wanted.layers < std::min(need.count, room)) wanted.layers = wanted.layers ? wanted.layers * 2 : 1;
        Shape some = wanted;
        some.layers = 1;
        if (!made || !images || !images->shape.depth(some)) return;  // prepare builds them
        Slot* s = slot_for(p.frame);
        if (!s || s->step != kNone) return;
        assign(need);
        GpuWorld w{};
        w.used[0] = static_cast<float>(p.width);
        w.used[1] = static_cast<float>(p.height);
        w.size[0] = static_cast<float>(p.tex_width);
        w.size[1] = static_cast<float>(p.tex_height);
        std::copy(p.jitter, p.jitter + 2, w.jitter);
        w.tangent[0] = p.tan_x;
        w.tangent[1] = p.tan_y;
        w.near_plane = p.near_plane;
        w.far_plane = p.far_plane;
        w.layers = held.count;
        for (uint32_t i = 0; i < held.count; ++i) {
            const Distance& d = held.at[i];
            GpuDistance& g = w.at[i];
            if (d.around == KILN_SCREEN_AROUND_PLAYER) std::copy(p.centre, p.centre + 3, g.centre);
            g.sky = d.sky;
            g.low = std::min(d.from, d.full);
            g.high = std::max(std::max(d.from, d.full), g.low + 0.001f);  // the same twice: a hard edge
            g.turned = d.full < d.from ? 1.0f : 0.0f;
            g.fresh = warm[i] ? 0.0f : 1.0f;
        }
        std::memcpy(uniforms_map + (s - slots) * kSlotBytes + kWorldAt, &w, sizeof w);
        images->last = p.frame;
        point(*s, kSetAmount, {{kDepth, static_cast<VkImageView>(p.view), kSampled}, {kAmountsOut, images->views[Images::amounts], kGeneral}});
        const auto cb = static_cast<VkCommandBuffer>(p.cmd);
        const VkImage amounts = images->images[Images::amounts];
        timed(cb, *s, [&] {
            barrier(cb, move(amounts, std::exchange(images->amounts_used, true) ? kGeneral : VK_IMAGE_LAYOUT_UNDEFINED, kGeneral, 0, kWrites));
            dispatch(cb, *s, kSetAmount, kPipeAmount, std::min(p.width + 2, p.tex_width), std::min(p.height + 2, p.tex_height));
            barrier(cb, move(amounts, kGeneral, kGeneral, kWrites, kReads));
        });
        s->step = kMeasured;
    }

    void read(const KilnFinishedPicture& p, Mixer& effects) {
        // As many bits as the picture has, or a pixel no effect changes would come back rounded. The order of the channels is the copy's own.
        const auto format = static_cast<VkFormat>(p.format);
        const bool eight = format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_R8G8B8A8_UNORM;
        begin(p.frame);
        wanted.width = p.width;
        wanted.height = p.height;
        wanted.copy = eight ? VK_FORMAT_R8G8B8A8_UNORM : p.hdr ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        if (!made || !images || !images->shape.picture(wanted)) return;  // prepare builds them
        Slot* s = slot_for(p.frame);
        if (!s) {
            ++stats.skipped;
            return;
        }
        if (s->step > kMeasured) return;
        GpuFrame frame{};
        if (!effects.compose_world(clock(), s->step == kMeasured ? held : Layers{}, frame)) return;
        s->layered = std::any_of(frame.effects, frame.effects + frame.count, [](const GpuEffect& e) { return e.shape[2] > 0; });
        frame.resolution[0] = static_cast<float>(p.width);
        frame.resolution[1] = static_cast<float>(p.height);
        const float hdr = p.hdr ? 1.0f : 0.0f;
        uint8_t* to = uniforms_map + (s - slots) * kSlotBytes;
        std::memcpy(to, &frame, sizeof frame);
        std::memcpy(to + kWorldAt + offsetof(GpuWorld, hdr), &hdr, sizeof hdr);
        images->last = p.frame;
        point(*s, kSetCopy, {{kScene, static_cast<VkImageView>(p.view), kSampled}, {kResult, images->views[Images::copy], kGeneral}});
        const auto cb = static_cast<VkCommandBuffer>(p.cmd);
        const VkImage copy = images->images[Images::copy];
        timed(cb, *s, [&] {
            barrier(cb, move(copy, VK_IMAGE_LAYOUT_UNDEFINED, kGeneral, 0, kWrites));
            dispatch(cb, *s, kSetCopy, kPipeCopy, p.width, p.height);
            barrier(cb, move(copy, kGeneral, kSampled, kWrites, kReads));
        });
        s->step = kRead;
    }

    void write(const KilnFinishedPicture& p) {
        Slot* s = nullptr;
        for (Slot& one : slots)
            if (one.frame == p.frame && one.step == kRead) s = &one;
        if (!s || !images || images->last != p.frame) return;
        const View scene{kScene, images->views[Images::copy], kSampled}, result{kResult, static_cast<VkImageView>(p.view), kGeneral};
        const auto cb = static_cast<VkCommandBuffer>(p.cmd);
        if (s->layered) {
            point(*s, kSetDraw, {scene, result, {kAmounts, images->views[Images::amounts], kGeneral}, {kKept, images->views[Images::kept], kGeneral},
                                 {kEdge, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED}});
            timed(cb, *s, [&] {
                // the last frame's values are read and this one's written
                const bool used = std::exchange(images->kept_used, true);
                barrier(cb, move(images->images[Images::kept], used ? kGeneral : VK_IMAGE_LAYOUT_UNDEFINED, kGeneral, used ? kWrites : 0, kReads | kWrites));
                dispatch(cb, *s, kSetDraw, kPipeDraw, p.width, p.height);
            });
            std::fill(warm, warm + held.count, true);
        } else {
            point(*s, kSetDraw, {scene, result});
            timed(cb, *s, [&] { dispatch(cb, *s, kSetDraw, kPipePlain, p.width, p.height); });
        }
        s->step = kDrawn;
        ++stats.frames;
        stats.width = p.width;
        stats.height = p.height;
        if (!logged_first) {
            logged_first = true;
            logf(KILN_LOG_INFO, "screen: the first effect between the world and the HUD is drawn: %u x %u, format %u, %s", p.width, p.height, p.format,
                 p.hdr ? "HDR" : "SDR");
        }
    }
};

WorldPass::WorldPass(LogFn log, Clock clock) : d_(std::make_unique<Impl>(log, clock)) {}
WorldPass::~WorldPass() { d_->join(); }  // the device may be gone already: nothing is destroyed here

void WorldPass::prepare(const KilnUiPreOverlay& p) {
    Impl& d = *d_;
    if (d.is_off.load(std::memory_order_relaxed)) return;
    if (d.building.load(std::memory_order_acquire)) return;
    d.join();
    std::lock_guard<std::mutex> lk(d.mu);
    if (d.is_off.load(std::memory_order_relaxed)) return;
    if (d.device && d.device != p.device) return;  // gone comes first
    if (!d.device && !d.load(p)) {
        d.device = VK_NULL_HANDLE;
        return d.turn_off("the list of Vulkan's functions", VK_ERROR_INITIALIZATION_FAILED);
    }
    d.free_retired();
    const bool images = d.lacks();
    if (d.made && !images) return;
    d.building.store(true, std::memory_order_relaxed);
    d.builder = std::thread([&d, all = !d.made, shape = images ? d.wanted : Shape{}] { d.build(all, shape); });
}

void WorldPass::depth(const KilnFinishedDepth& p, const Mixer& effects) {
    Impl& d = *d_;
    if (d.is_off.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> lk(d.mu);
    d.completed = std::max(d.completed, p.completed);
    d.measure(p, effects);
}

void WorldPass::picture(const KilnFinishedPicture& p, Mixer& effects) {
    Impl& d = *d_;
    if (p.step == KILN_FINISHED_READ) d.last_seen.store(d.clock(), std::memory_order_relaxed);
    if (d.is_off.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> lk(d.mu);
    d.completed = std::max(d.completed, p.completed);
    if (p.step == KILN_FINISHED_READ) d.read(p, effects);
    else d.write(p);
}

bool WorldPass::release(uint64_t completed) {
    Impl& d = *d_;
    if (d.building.load(std::memory_order_acquire)) return false;
    d.join();
    std::lock_guard<std::mutex> lk(d.mu);
    d.completed = std::max(d.completed, completed);
    d.wanted = Shape{};
    d.held = Layers{};
    if (d.next) {  // no frame has used them
        d.destroy(*d.next);
        d.next.reset();
    }
    if (d.images && d.images->last <= d.completed) {
        d.destroy(*d.images);
        d.images.reset();
    }
    d.free_retired();
    return !d.images && d.retired.empty();
}

void WorldPass::gone(void* device) {
    Impl& d = *d_;
    d.join();
    std::lock_guard<std::mutex> lk(d.mu);
    if (d.device && d.device == device) d.drop_all();
}

bool WorldPass::off() const { return d_->is_off.load(std::memory_order_relaxed); }
double WorldPass::last_picture() const { return d_->last_seen.load(std::memory_order_relaxed); }

WorldStatus WorldPass::status() const {
    const Impl& d = *d_;
    std::lock_guard<std::mutex> lk(d.mu);
    WorldStatus s = d.stats;
    s.building = d.building.load(std::memory_order_acquire) || !d.made || d.lacks();
    if (d.times_n) {
        float v[kTimes];
        std::copy(d.times, d.times + d.times_n, v);
        std::nth_element(v, v + d.times_n / 2, v + d.times_n);
        s.gpu_ms = v[d.times_n / 2];
    }
    return s;
}

}  // namespace kscreen
