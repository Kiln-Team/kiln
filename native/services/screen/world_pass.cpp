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
alignas(4) const unsigned char kDraw[] = {
#embed "shaders/build/world_draw.spv"
};

constexpr uint32_t kSlots = 6;         // frames Kiln keeps room for; the game has 2 on their way
constexpr uint32_t kTimes = 31;        // frames the GPU time is the median of
constexpr VkDeviceSize kWorldAt = 1024;  // the World buffer behind the Frame buffer; 256 is the coarsest alignment Vulkan allows a device
constexpr VkDeviceSize kSlotBytes = 1280;
enum Binding : uint32_t { kFrame = 0, kScene = 1, kWorld = 4, kResult = 6 };
enum Step : uint32_t { kNone, kRead, kDrawn };
enum Pipe : uint32_t { kPipeCopy, kPipeDraw, kPipes };

// shaders/world.hlsl's World constant buffer
struct GpuWorld {
    float hdr;
};
static_assert(sizeof(GpuFrame) <= kWorldAt && kWorldAt % 256 == 0 && sizeof(GpuWorld) <= kSlotBytes - kWorldAt && kSlotBytes % 256 == 0);

#define KWORLD_DEVICE_FNS(X)                                                                                                         \
    X(vkCreateImage) X(vkDestroyImage) X(vkCreateImageView) X(vkDestroyImageView) X(vkGetImageMemoryRequirements) X(vkAllocateMemory) \
    X(vkFreeMemory) X(vkBindImageMemory) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory)  \
    X(vkMapMemory) X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout)    \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateComputePipelines) X(vkDestroyPipeline) X(vkCreateDescriptorPool)   \
    X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreateQueryPool) X(vkDestroyQueryPool)       \
    X(vkGetQueryPoolResults) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp) X(vkCmdPipelineBarrier) X(vkCmdBindPipeline)               \
    X(vkCmdBindDescriptorSets) X(vkCmdDispatch)

struct Fns {
#define KWORLD_FN(n) PFN_##n n = nullptr;
    KWORLD_DEVICE_FNS(KWORLD_FN)
#undef KWORLD_FN
};

// What the images are made for.
struct Shape {
    uint32_t width = 0, height = 0;
    VkFormat copy = VK_FORMAT_UNDEFINED;
    bool operator==(const Shape&) const = default;
};

struct Images {
    Shape shape;
    std::vector<VkImage> images;
    std::vector<VkDeviceMemory> memory;
    VkImageView copy = VK_NULL_HANDLE;
    std::vector<VkImageView> views;
    uint64_t last = 0;  // the last frame that used them
};

// One of the game's frames: what its commands read, so untouched until the GPU is through with it.
struct Slot {
    uint64_t frame = 0;
    Step step = kNone;
    VkDescriptorSet sets[kPipes] = {};
    uint32_t stamps = 0;  // pairs of timestamps written
};
constexpr uint32_t kPairs = kPipes;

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
    // the picture's
    Shape wanted;
    std::unique_ptr<Images> images;
    std::vector<std::unique_ptr<Images>> retired;
    Slot slots[kSlots];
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
        const std::pair<const unsigned char*, size_t> code[kPipes] = {{kCopy, sizeof kCopy}, {kDraw, sizeof kDraw}};
        for (uint32_t i = 0; i < kPipes; ++i) {
            VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            ci.codeSize = code[i].second;
            ci.pCode = reinterpret_cast<const uint32_t*>(code[i].first);
            if ((r = fn.vkCreateShaderModule(device, &ci, nullptr, &modules[i])) != VK_SUCCESS) return r;
        }
        *what = "a descriptor layout";
        const std::pair<uint32_t, VkDescriptorType> kinds[] = {{kFrame, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER},
                                                               {kScene, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE},
                                                               {kWorld, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER},
                                                               {kResult, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE}};
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        std::vector<VkDescriptorPoolSize> sizes;
        for (const auto& [binding, type] : kinds) {
            bindings.push_back({binding, type, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
            sizes.push_back({type, kSlots * kPipes});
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
        const char* entries[kPipes] = {"cs_copy", "cs_world"};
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
        pi.maxSets = kSlots * kPipes;
        pi.poolSizeCount = static_cast<uint32_t>(sizes.size());
        pi.pPoolSizes = sizes.data();
        if ((r = fn.vkCreateDescriptorPool(device, &pi, nullptr, &descriptors)) != VK_SUCCESS) return r;
        for (Slot& s : slots) {
            VkDescriptorSetLayout same[kPipes];
            std::fill(std::begin(same), std::end(same), set_layout);
            VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            ai.descriptorPool = descriptors;
            ai.descriptorSetCount = kPipes;
            ai.pSetLayouts = same;
            if ((r = fn.vkAllocateDescriptorSets(device, &ai, s.sets)) != VK_SUCCESS) return r;
        }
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

    VkResult make_image(Images& to, VkFormat format, uint32_t w, uint32_t h, VkImageView* view) {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = format;
        ci.extent = {w, h, 1};
        ci.mipLevels = ci.arrayLayers = 1;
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
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if ((r = fn.vkCreateImageView(device, &vi, nullptr, view)) != VK_SUCCESS) return r;
        to.views.push_back(*view);
        return VK_SUCCESS;
    }

    VkResult make_images(Images& to) { return make_image(to, to.shape.copy, to.shape.width, to.shape.height, &to.copy); }

    void build(bool all, Shape shape) {
        const char* what = "";
        VkResult r = VK_SUCCESS;
        if (all) r = make_pipelines(&what);
        std::unique_ptr<Images> fresh;
        if (r == VK_SUCCESS && shape.width) {
            fresh = std::make_unique<Images>();
            fresh->shape = shape;
            what = "the copy of the picture";
            r = make_images(*fresh);
        }
        {
            std::lock_guard<std::mutex> lk(mu);
            if (r != VK_SUCCESS) {
                if (fresh) destroy(*fresh);
                turn_off(what, r);
            } else {
                if (all) stats.ready = made = true;
                if (fresh) {
                    if (images) retired.push_back(std::move(images));
                    images = std::move(fresh);
                }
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
        for (auto& i : retired) destroy(*i);
        images.reset();
        retired.clear();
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
        completed = 0;  // the next device counts anew
        for (Slot& s : slots) s = Slot{};
    }

    // ---- a frame, under mu -----------------------------------------------------------------------------------------------------------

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

    void point(const Slot& s, Pipe pipe, VkImageView scene, VkImageView result) {
        const VkDeviceSize base = static_cast<VkDeviceSize>(&s - slots) * kSlotBytes;
        const VkDescriptorBufferInfo buffers[2] = {{uniforms, base, sizeof(GpuFrame)}, {uniforms, base + kWorldAt, sizeof(GpuWorld)}};
        const VkDescriptorImageInfo in{VK_NULL_HANDLE, scene, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}, out{VK_NULL_HANDLE, result, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w[4]{};
        auto put = [&, n = 0u](uint32_t binding, VkDescriptorType type, const VkDescriptorBufferInfo* b, const VkDescriptorImageInfo* i) mutable {
            w[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[n].dstSet = s.sets[pipe];
            w[n].dstBinding = binding;
            w[n].descriptorCount = 1;
            w[n].descriptorType = type;
            w[n].pBufferInfo = b;
            w[n++].pImageInfo = i;
        };
        put(kFrame, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &buffers[0], nullptr);
        put(kWorld, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &buffers[1], nullptr);
        put(kScene, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, nullptr, &in);
        put(kResult, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, nullptr, &out);
        fn.vkUpdateDescriptorSets(device, 4, w, 0, nullptr);
    }

    void dispatch(VkCommandBuffer cb, const Slot& s, Pipe pipe, uint32_t w, uint32_t h) {
        fn.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines[pipe]);
        fn.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &s.sets[pipe], 0, nullptr);
        fn.vkCmdDispatch(cb, (w + 7) / 8, (h + 7) / 8, 1);
    }

    void read(const KilnFinishedPicture& p, Mixer& effects) {
        // As many bits as the picture has, or a pixel no effect changes would come back rounded. The order of the channels is the copy's own.
        const auto format = static_cast<VkFormat>(p.format);
        const bool eight = format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_R8G8B8A8_UNORM;
        wanted = {p.width, p.height, eight ? VK_FORMAT_R8G8B8A8_UNORM : p.hdr ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_A2B10G10R10_UNORM_PACK32};
        if (!made || !images || images->shape != wanted) return;  // prepare builds them
        Slot* s = slot_for(p.frame);
        if (!s) {
            ++stats.skipped;
            return;
        }
        if (s->step != kNone) return;
        GpuFrame frame{};
        if (!effects.compose_world(clock(), frame)) return;
        frame.resolution[0] = static_cast<float>(p.width);
        frame.resolution[1] = static_cast<float>(p.height);
        const GpuWorld world{p.hdr ? 1.0f : 0.0f};
        uint8_t* to = uniforms_map + (s - slots) * kSlotBytes;
        std::memcpy(to, &frame, sizeof frame);
        std::memcpy(to + kWorldAt, &world, sizeof world);
        images->last = p.frame;
        point(*s, kPipeCopy, static_cast<VkImageView>(p.view), images->copy);
        const auto cb = static_cast<VkCommandBuffer>(p.cmd);
        timed(cb, *s, [&] {
            barrier(cb, move(images->images[0], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_SHADER_WRITE_BIT));
            dispatch(cb, *s, kPipeCopy, p.width, p.height);
            barrier(cb, move(images->images[0], VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT,
                             VK_ACCESS_SHADER_READ_BIT));
        });
        s->step = kRead;
    }

    void write(const KilnFinishedPicture& p) {
        Slot* s = nullptr;
        for (Slot& one : slots)
            if (one.frame == p.frame && one.step == kRead) s = &one;
        // the images can have been changed for others between the two steps: then this frame stays as it is
        if (!s || !images || images->last != p.frame) return;
        point(*s, kPipeDraw, images->copy, static_cast<VkImageView>(p.view));
        const auto cb = static_cast<VkCommandBuffer>(p.cmd);
        timed(cb, *s, [&] { dispatch(cb, *s, kPipeDraw, p.width, p.height); });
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
    const bool images = d.wanted.width && (!d.images || d.images->shape != d.wanted);
    if (d.made && !images) return;
    d.building.store(true, std::memory_order_relaxed);
    d.builder = std::thread([&d, all = !d.made, shape = images ? d.wanted : Shape{}] { d.build(all, shape); });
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
    s.building = d.building.load(std::memory_order_acquire) || !d.made || (d.wanted.width && (!d.images || d.images->shape != d.wanted));
    if (d.times_n) {
        float v[kTimes];
        std::copy(d.times, d.times + d.times_n, v);
        std::nth_element(v, v + d.times_n / 2, v + d.times_n);
        s.gpu_ms = v[d.times_n / 2];
    }
    return s;
}

}  // namespace kscreen
