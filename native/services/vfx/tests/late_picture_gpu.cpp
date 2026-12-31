// SPDX-License-Identifier: MIT
// A picture that arrives while the game is drawing, done the way the game does it (docs/re/effect-pictures.md): one block of
// memory for all pictures; the frame's thread makes the image, its view and its place in the block; another thread copies the
// bytes on the transfer queue; then the picture's slot in the one big texture table is written while earlier frames that use
// the table are still in flight, and the next frame reads it. No game, no window. Runs on every graphics card in the PC.
//
// Passes when every frame before reads nothing, every frame from the first one after reads every texel right, and no frame's
// own work waits for the upload. Prints what the frame's thread pays per picture and what the driver asks for its memory.
#include <vulkan/vulkan.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>
#include <vector>

using Clock = std::chrono::steady_clock;
static double us(Clock::time_point a) { return std::chrono::duration<double, std::micro>(Clock::now() - a).count(); }
#define VK(x) do { const VkResult r_ = (x); if (r_ < 0) { std::printf("FAIL %s: %d (line %d)\n", #x, int(r_), __LINE__); std::exit(1); } } while (0)

namespace {
constexpr uint32_t kTable = 512, kSlot = 300, kInFlight = 2;
constexpr VkFormat kFormat = VK_FORMAT_BC7_UNORM_BLOCK;

uint32_t memory_type(VkPhysicalDevice p, uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties m;
    vkGetPhysicalDeviceMemoryProperties(p, &m);
    for (uint32_t i = 0; i < m.memoryTypeCount; ++i)
        if (bits >> i & 1 && (m.memoryTypes[i].propertyFlags & want) == want) return i;
    std::puts("FAIL no memory type");
    std::exit(1);
}

struct Buffer {
    VkBuffer b{};
    VkDeviceMemory m{};
    uint8_t* at{};
};

struct Card {
    VkPhysicalDevice phys{};
    VkDevice dev{};
    VkQueue draw{}, copy{};
    uint32_t draw_family = 0, copy_family = 0;

    Buffer buffer(VkDeviceSize n, VkBufferUsageFlags use) const {
        Buffer out;
        VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        ci.size = n;
        ci.usage = use;
        VK(vkCreateBuffer(dev, &ci, nullptr, &out.b));
        VkMemoryRequirements r;
        vkGetBufferMemoryRequirements(dev, out.b, &r);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = r.size;
        ai.memoryTypeIndex = memory_type(phys, r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VK(vkAllocateMemory(dev, &ai, nullptr, &out.m));
        VK(vkBindBufferMemory(dev, out.b, out.m, 0));
        VK(vkMapMemory(dev, out.m, 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void**>(&out.at)));
        return out;
    }
};

struct Picture {
    VkImage image{};
    VkImageView view{};
    VkMemoryRequirements need{};
};

VkImageCreateInfo image_info(uint32_t side, uint32_t levels) {
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = kFormat;
    ci.extent = {side, side, 1};
    ci.mipLevels = levels;
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    return ci;
}

// What the frame's thread does for a picture: image, view, place in the pool.
Picture make(const Card& c, VkDeviceMemory pool, VkDeviceSize at, uint32_t side, uint32_t levels) {
    Picture p;
    const VkImageCreateInfo ci = image_info(side, levels);
    VK(vkCreateImage(c.dev, &ci, nullptr, &p.image));
    vkGetImageMemoryRequirements(c.dev, p.image, &p.need);
    VK(vkBindImageMemory(c.dev, p.image, pool, (at + p.need.alignment - 1) / p.need.alignment * p.need.alignment));
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = p.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = kFormat;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1};
    VK(vkCreateImageView(c.dev, &vi, nullptr, &p.view));
    return p;
}

void drop(const Card& c, Picture& p) {
    vkDestroyImageView(c.dev, p.view, nullptr);
    vkDestroyImage(c.dev, p.image, nullptr);
    p = {};
}

// One 16-byte BC7 block of one plain grey, `v` of 128: mode 5, both ends the same, so every index gives that value.
void grey_block(uint8_t out[16], uint32_t v) {
    unsigned __int128 b = 1u << 5;  // mode 5: six bits, then two of rotation
    int at = 8;
    for (int channel = 0; channel < 3; ++channel)
        for (int end = 0; end < 2; ++end, at += 7) b |= static_cast<unsigned __int128>(v & 127) << at;
    for (int end = 0; end < 2; ++end, at += 8) b |= static_cast<unsigned __int128>(255) << at;
    std::memcpy(out, &b, 16);
}
uint32_t grey_of(uint32_t x, uint32_t y) { return (x * 7 + y * 13) % 127 + 1; }

struct Push {
    uint32_t slot, there, side, frame;
};
}  // namespace

static int run(VkPhysicalDevice phys, const std::vector<uint32_t>& code) {
    VkPhysicalDeviceProperties pp;
    vkGetPhysicalDeviceProperties(phys, &pp);
    VkPhysicalDeviceVulkan12Features has12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 has{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &has12};
    vkGetPhysicalDeviceFeatures2(phys, &has);
    if (!has.features.textureCompressionBC || !has12.descriptorBindingSampledImageUpdateAfterBind || !has12.descriptorBindingPartiallyBound ||
        !has12.runtimeDescriptorArray || !has12.descriptorBindingUpdateUnusedWhilePending) {
        std::printf("SKIP %s: not a card the game runs on (no BC7 or no texture table)\n", pp.deviceName);
        return 0;
    }
    Card c;
    c.phys = phys;
    uint32_t n = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &n, nullptr);
    std::vector<VkQueueFamilyProperties> families(n);
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &n, families.data());
    c.draw_family = c.copy_family = n;
    for (uint32_t i = 0; i < n; ++i) {
        const VkQueueFlags f = families[i].queueFlags;
        if (f & VK_QUEUE_GRAPHICS_BIT && c.draw_family == n) c.draw_family = i;
        if (f & VK_QUEUE_TRANSFER_BIT && !(f & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) && c.copy_family == n) c.copy_family = i;
    }
    if (c.draw_family == n) return 0;
    const bool own_queue = c.copy_family != n;
    if (!own_queue) c.copy_family = c.draw_family;
    const float one[2] = {1, 1};
    VkDeviceQueueCreateInfo q[2]{{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}, {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}};
    q[0].queueFamilyIndex = c.draw_family;
    q[1].queueFamilyIndex = c.copy_family;
    q[0].queueCount = q[1].queueCount = 1;
    q[0].pQueuePriorities = q[1].pQueuePriorities = one;
    VkPhysicalDeviceVulkan12Features want12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    want12.descriptorIndexing = has12.descriptorIndexing;
    want12.descriptorBindingSampledImageUpdateAfterBind = want12.descriptorBindingPartiallyBound = VK_TRUE;
    want12.descriptorBindingUpdateUnusedWhilePending = want12.runtimeDescriptorArray = VK_TRUE;
    want12.timelineSemaphore = VK_TRUE;
    VkPhysicalDeviceFeatures2 want{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &want12};
    want.features.textureCompressionBC = VK_TRUE;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &want};
    di.queueCreateInfoCount = own_queue ? 2 : 1;
    di.pQueueCreateInfos = q;
    VK(vkCreateDevice(phys, &di, nullptr, &c.dev));
    vkGetDeviceQueue(c.dev, c.draw_family, 0, &c.draw);
    vkGetDeviceQueue(c.dev, c.copy_family, 0, &c.copy);
    std::printf("== %s, pictures copied on %s\n", pp.deviceName, own_queue ? "a transfer queue of its own" : "the drawing queue (it has no other)");

    // The pool, as large as the game's own.
    VkImage probe;
    const VkImageCreateInfo pi = image_info(128, 1);
    VK(vkCreateImage(c.dev, &pi, nullptr, &probe));
    VkMemoryRequirements pr;
    vkGetImageMemoryRequirements(c.dev, probe, &pr);
    vkDestroyImage(c.dev, probe, nullptr);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = VkDeviceSize{256} << 20;
    ai.memoryTypeIndex = memory_type(phys, pr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory pool;
    VK(vkAllocateMemory(c.dev, &ai, nullptr, &pool));

    // 1. What a picture costs the frame's thread, and what the driver asks for it.
    for (const uint32_t side : {128u, 512u, 1024u, 2048u, 4096u}) {
        uint32_t levels = 0;
        VkDeviceSize bytes = 0;
        for (uint32_t s = side; s; s >>= 1, ++levels) bytes += VkDeviceSize{(s + 3) / 4} * ((s + 3) / 4) * 16;
        std::vector<double> t, back;
        Picture p;
        for (int k = 0; k < 200; ++k) {
            const auto a = Clock::now();
            p = make(c, pool, VkDeviceSize(k % 8) << 24, side, levels);
            t.push_back(us(a));
            if (k == 199) break;
            const auto b = Clock::now();
            drop(c, p);
            back.push_back(us(b));
        }
        std::sort(t.begin(), t.end());
        std::sort(back.begin(), back.end());
        std::printf("   %4u x %-4u %7.2f MiB of levels, the driver asks %7.2f MiB in steps of %3llu KiB; made in %.1f us (slowest of 200: %.1f), given back in %.1f us\n", side, side,
                    double(bytes) / 1048576, double(p.need.size) / 1048576, static_cast<unsigned long long>(p.need.alignment / 1024), t[100], t.back(), back[100]);
        const bool quick = t[100] < 500;
        drop(c, p);
        if (!quick) {
            std::puts("FAIL making a picture takes the frame's thread more than half a millisecond");
            return 1;
        }
    }

    // 2. One 2048 x 2048 picture arrives while frames are drawn.
    constexpr uint32_t side = 2048, levels = 12;
    VkDescriptorSetLayoutBinding binds[2]{};
    binds[0] = {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kTable, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    binds[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    const VkDescriptorBindingFlags flags[2] = {VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
                                                   VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT, 0};
    VkDescriptorSetLayoutBindingFlagsCreateInfo bf{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    bf.bindingCount = 2;
    bf.pBindingFlags = flags;
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &bf};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    li.bindingCount = 2;
    li.pBindings = binds;
    VkDescriptorSetLayout set_layout;
    VK(vkCreateDescriptorSetLayout(c.dev, &li, nullptr, &set_layout));
    const VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kTable}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    dp.maxSets = 1;
    dp.poolSizeCount = 2;
    dp.pPoolSizes = sizes;
    VkDescriptorPool dpool;
    VK(vkCreateDescriptorPool(c.dev, &dp, nullptr, &dpool));
    VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    da.descriptorPool = dpool;
    da.descriptorSetCount = 1;
    da.pSetLayouts = &set_layout;
    VkDescriptorSet set;
    VK(vkAllocateDescriptorSets(c.dev, &da, &set));
    constexpr uint32_t kFrames = 4000;
    const Buffer result = c.buffer(kFrames * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    std::memset(result.at, 0, kFrames * 16);
    const VkDescriptorBufferInfo rb{result.b, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set;
    w.dstBinding = 1;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w.pBufferInfo = &rb;
    vkUpdateDescriptorSets(c.dev, 1, &w, 0, nullptr);
    const VkPushConstantRange pc{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &set_layout;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &pc;
    VkPipelineLayout layout;
    VK(vkCreatePipelineLayout(c.dev, &pl, nullptr, &layout));
    VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    sm.codeSize = code.size() * 4;
    sm.pCode = code.data();
    VkShaderModule module;
    VK(vkCreateShaderModule(c.dev, &sm, nullptr, &module));
    VkComputePipelineCreateInfo cp{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cp.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main", nullptr};
    cp.layout = layout;
    VkPipeline pipe;
    VK(vkCreateComputePipelines(c.dev, nullptr, 1, &cp, nullptr, &pipe));

    VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpi.queueFamilyIndex = c.draw_family;
    VkCommandPool draw_pool, copy_pool;
    VK(vkCreateCommandPool(c.dev, &cpi, nullptr, &draw_pool));
    cpi.queueFamilyIndex = c.copy_family;
    VK(vkCreateCommandPool(c.dev, &cpi, nullptr, &copy_pool));
    VkCommandBuffer cmd[kInFlight + 1], copy_cmd;
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ca.commandPool = draw_pool;
    ca.commandBufferCount = kInFlight + 1;
    VK(vkAllocateCommandBuffers(c.dev, &ca, cmd));
    ca.commandPool = copy_pool;
    ca.commandBufferCount = 1;
    VK(vkAllocateCommandBuffers(c.dev, &ca, &copy_cmd));
    VkFence fence[kInFlight + 1], copied;
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VK(vkCreateFence(c.dev, &fi, nullptr, &copied));
    fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    for (auto& f : fence) VK(vkCreateFence(c.dev, &fi, nullptr, &f));

    // The picture's bytes, somewhere in the PC's memory as the game's file reader leaves them.
    std::vector<uint8_t> bytes;
    std::vector<VkBufferImageCopy> regions;
    for (uint32_t level = 0; level < levels; ++level) {
        const uint32_t s = side >> level, blocks = (s + 3) / 4;
        VkBufferImageCopy r{};
        r.bufferOffset = bytes.size();
        r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
        r.imageExtent = {s, s, 1};
        regions.push_back(r);
        for (uint32_t y = 0; y < blocks; ++y)
            for (uint32_t x = 0; x < blocks; ++x) {
                bytes.resize(bytes.size() + 16);
                grey_block(bytes.data() + bytes.size() - 16, grey_of(x, y));
            }
    }
    const Buffer upload = c.buffer(bytes.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT);

    Picture picture;
    std::thread streaming;
    std::atomic<bool> recorded{false}, there{false};
    bool handed_in = false;
    std::vector<double> before, during, after;
    uint32_t frame = 0, asked_at = 0, first = 0;
    double loading = 0;
    Clock::time_point asked;
    for (; frame < kFrames; ++frame) {
        const uint32_t k = frame % (kInFlight + 1);
        VK(vkWaitForFences(c.dev, 1, &fence[k], VK_TRUE, UINT64_MAX));  // the frame's pace: the card, two frames behind
        VK(vkResetFences(c.dev, 1, &fence[k]));
        const auto start = Clock::now();
        if (frame == 200) {
            asked_at = frame;
            asked = start;
            picture = make(c, pool, 0, side, levels);
            streaming = std::thread([&] {
                std::memcpy(upload.at, bytes.data(), bytes.size());
                VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                VK(vkBeginCommandBuffer(copy_cmd, &bi));
                VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b.image = picture.image;
                b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1};
                vkCmdPipelineBarrier(copy_cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
                vkCmdCopyBufferToImage(copy_cmd, upload.b, picture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, uint32_t(regions.size()), regions.data());
                b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                b.dstAccessMask = 0;
                b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                b.srcQueueFamilyIndex = c.copy_family;
                b.dstQueueFamilyIndex = c.draw_family;
                vkCmdPipelineBarrier(copy_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
                VK(vkEndCommandBuffer(copy_cmd));
                recorded = true;
                if (!own_queue) return;  // one queue may not be used from two threads: the frame hands it in
                VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                si.commandBufferCount = 1;
                si.pCommandBuffers = &copy_cmd;
                VK(vkQueueSubmit(c.copy, 1, &si, copied));
                VK(vkWaitForFences(c.dev, 1, &copied, VK_TRUE, UINT64_MAX));
                there = true;
            });
        }
        if (!own_queue && recorded && !handed_in) {
            handed_in = true;
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            si.commandBufferCount = 1;
            si.pCommandBuffers = &copy_cmd;
            VK(vkQueueSubmit(c.draw, 1, &si, copied));
        }
        if (handed_in && !first && vkGetFenceStatus(c.dev, copied) == VK_SUCCESS) there = true;
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK(vkBeginCommandBuffer(cmd[k], &bi));
        if (there && !first) {
            // The game's order in a frame: take the picture over, write its slot, then draw.
            first = frame;
            loading = us(asked) / 1000;
            VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            b.oldLayout = own_queue ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            b.srcQueueFamilyIndex = c.copy_family;
            b.dstQueueFamilyIndex = c.draw_family;
            b.image = picture.image;
            b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1};
            vkCmdPipelineBarrier(cmd[k], VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
            const VkDescriptorImageInfo ii{nullptr, picture.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet s{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            s.dstSet = set;
            s.dstArrayElement = kSlot;
            s.descriptorCount = 1;
            s.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            s.pImageInfo = &ii;
            vkUpdateDescriptorSets(c.dev, 1, &s, 0, nullptr);
        }
        vkCmdBindPipeline(cmd[k], VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        vkCmdBindDescriptorSets(cmd[k], VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
        const Push push{kSlot, first ? 1u : 0u, side, frame};
        vkCmdPushConstants(cmd[k], layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, &push);
        vkCmdDispatch(cmd[k], side / 4 / 8, side / 4 / 8, 1);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cmd[k], VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        VK(vkEndCommandBuffer(cmd[k]));
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd[k];
        VK(vkQueueSubmit(c.draw, 1, &si, fence[k]));
        (first && frame >= first ? after : asked_at ? during : before).push_back(us(start));
        if (first && frame == first + 200) {
            ++frame;
            break;
        }
    }
    if (streaming.joinable()) streaming.join();
    VK(vkDeviceWaitIdle(c.dev));
    int bad = 0;
    for (uint32_t f = 0; f < frame; ++f) {
        uint32_t seen[4];
        std::memcpy(seen, result.at + f * 16, 16);
        const uint32_t blocks = side / 4 * (side / 4);
        // {blocks read right, blocks read wrong, blocks gone through}; a frame before the picture reads none
        const bool now = first && f >= first;
        if (seen[0] != (now ? blocks : 0) || seen[1] != 0 || seen[2] != blocks) {
            if (!bad++) std::printf("FAIL frame %u: %u right, %u wrong of %u\n", f, seen[0], seen[1], seen[2]);
        }
    }
    std::sort(before.begin(), before.end());
    std::vector<double> late = during;
    late.insert(late.end(), after.begin(), after.begin() + std::min<size_t>(after.size(), 3));
    const double worst = *std::max_element(late.begin(), late.end());
    std::printf("   2048 x 2048 (5.3 MiB): asked for in frame %u, drawn in frame %u, %.1f ms later; the frame's own work took %.0f us before, %.0f us at most meanwhile\n", asked_at,
                first, loading, before[before.size() / 2], worst);
    if (!first) std::puts("FAIL the picture never came");
    if (worst > 2000) std::puts("FAIL a frame waited");
    vkDestroyDevice(c.dev, nullptr);  // the test ends here: the driver takes its objects back
    if (bad || !first || worst > 2000) return 1;
    std::printf("PASS %s: every frame before read nothing, every one of the %zu after read the whole picture right, and no frame waited\n", pp.deviceName, after.size());
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    std::ifstream f(argv[1], std::ios::binary);
    const std::vector<char> raw((std::istreambuf_iterator<char>(f)), {});
    std::vector<uint32_t> code(raw.size() / 4);
    std::memcpy(code.data(), raw.data(), code.size() * 4);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_2;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    VkInstance instance;
    if (vkCreateInstance(&ci, nullptr, &instance) != VK_SUCCESS) {
        std::puts("SKIP no Vulkan here");
        return 0;
    }
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(instance, &n, nullptr);
    std::vector<VkPhysicalDevice> cards(n);
    vkEnumeratePhysicalDevices(instance, &n, cards.data());
    int rc = 0;
    for (const VkPhysicalDevice p : cards) rc |= run(p, code);
    return rc;
}
