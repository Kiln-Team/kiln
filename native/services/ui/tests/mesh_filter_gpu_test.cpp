// SPDX-License-Identifier: MIT
// A mod's picture drawn small, on a real Vulkan device (a software one will do): the mesh shaders as they were and as they
// are, over the real vertex layouts, blend and offset (add_jitter), with numbers for both. No game and no window.
//
// The upscaler here is a stand-in: each render sample is put where its frame's offset says it looked, and an output pixel is
// the average of the samples within a pixel of it (a tent). DLSS and FSR weigh their history more cleverly; what this shows
// is which samples there are to weigh.
#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <vector>
#include "../mesh_camera.h"
#include "../shaders/mesh_spv.h"
#include "mesh_filter_before_spv.h"

#define REQUIRE(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
#define OK(x) REQUIRE((x) == VK_SUCCESS)

namespace {
using kui::mesh::Jitter;
using kui::mesh::MaterialVertex;
using kui::mesh::Matrix;
using kui::mesh::Projection;
using kui::mesh::Vertex;

unsigned validation_errors;
VKAPI_ATTR VkBool32 VKAPI_CALL complain(VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
                                        const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    ++validation_errors;
    std::fprintf(stderr, "validation: %s\n", data->pMessage);
    return VK_FALSE;
}

struct Picture {
    uint32_t width{}, height{};
    std::vector<uint8_t> rgba;
};
enum class Shaders { before, now, program, depth };  // depth: the pass that writes it, kWriteDepth
struct Corner {
    float x, y, u, v;  // x, y: where on the drawn picture, as parts of it from the top left
};
// Linear light, four channels a pixel.
struct Frame {
    uint32_t side{};
    std::vector<std::array<float, 4>> pixels;
    std::vector<uint16_t> bits;  // as the target holds them (colour only)
    float at(uint32_t x, uint32_t y) const { return pixels[y * side + x][0]; }
};

class Device {
    VkInstance instance{};
    VkDebugUtilsMessengerEXT messenger{};
    VkPhysicalDevice chip{};
    VkDevice d{};
    VkQueue queue{};
    VkCommandPool commands{};
    VkCommandBuffer cb{};
    VkDescriptorSetLayout set_layout{};
    VkDescriptorPool pool{};
    VkPipelineLayout layout{};
    VkRenderPass pass{}, depth_pass{};
    std::array<VkPipeline, 4> pipelines{};
    bool software_{};

    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags need) const {
        VkPhysicalDeviceMemoryProperties p{};
        vkGetPhysicalDeviceMemoryProperties(chip, &p);
        for (uint32_t i = 0; i < p.memoryTypeCount; ++i)
            if ((bits & (1u << i)) && (p.memoryTypes[i].propertyFlags & need) == need) return i;
        REQUIRE(!"no memory type");
        return 0;
    }
    VkDeviceMemory allocate(const VkMemoryRequirements& r, VkMemoryPropertyFlags need) const {
        VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, r.size, memory_type(r.memoryTypeBits, need)};
        VkDeviceMemory m{};
        OK(vkAllocateMemory(d, &a, nullptr, &m));
        return m;
    }
    struct Image {
        VkImage image{};
        VkImageView view{};
        VkDeviceMemory ram{};
    };
    Image make_image(VkFormat format, uint32_t w, uint32_t h, VkImageUsageFlags usage) const {
        Image p;
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, nullptr, 0, VK_IMAGE_TYPE_2D, format, {w, h, 1}, 1, 1,
                             VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, usage};
        OK(vkCreateImage(d, &ci, nullptr, &p.image));
        VkMemoryRequirements r{};
        vkGetImageMemoryRequirements(d, p.image, &r);
        p.ram = allocate(r, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        OK(vkBindImageMemory(d, p.image, p.ram, 0));
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, nullptr, 0, p.image, VK_IMAGE_VIEW_TYPE_2D, format,
                                 {}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        if (format == VK_FORMAT_D32_SFLOAT) vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        OK(vkCreateImageView(d, &vi, nullptr, &p.view));
        return p;
    }
    void drop(Image& p) const {
        vkDestroyImageView(d, p.view, nullptr);
        vkDestroyImage(d, p.image, nullptr);
        vkFreeMemory(d, p.ram, nullptr);
    }
    VkShaderModule module(std::span<const uint32_t> words) const {
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, words.size_bytes(), words.data()};
        VkShaderModule m{};
        OK(vkCreateShaderModule(d, &ci, nullptr, &m));
        return m;
    }
    VkPipeline pipeline(std::span<const uint32_t> vert, std::span<const uint32_t> frag, bool program, bool depth = false) const {
        VkPipelineShaderStageCreateInfo stages[2]{};
        for (int i = 0; i < 2; ++i) {
            stages[i] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
            stages[i].module = module(i ? frag : vert);
            stages[i].pName = "main";
        }
        VkVertexInputBindingDescription binding{0, uint32_t(program ? sizeof(MaterialVertex) : sizeof(Vertex)),
                                                VK_VERTEX_INPUT_RATE_VERTEX};
        const VkVertexInputAttributeDescription attributes[]{
            {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Vertex, clip)}, {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, uv)},
            {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Vertex, tint)},
            {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(MaterialVertex, parameters)},
            {4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(MaterialVertex, frame)}};
        VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, nullptr, 0, 1,
                                                   &binding, program ? 5u : 3u, attributes};
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, 0,
                                                        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
        VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, nullptr, 0, 1, nullptr,
                                                   1, nullptr};
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.lineWidth = 1;
        VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, nullptr, 0,
                                                     VK_SAMPLE_COUNT_1_BIT};
        const VkPipelineColorBlendAttachmentState over{VK_TRUE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
            VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD, 15};
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, nullptr, 0, VK_FALSE,
                                                  {}, depth ? 0u : 1u, &over};
        VkPipelineDepthStencilStateCreateInfo nearer{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, nullptr, 0,
                                                     VK_TRUE, VK_TRUE, VK_COMPARE_OP_GREATER_OR_EQUAL};
        const VkDynamicState moving[]{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0, 2, moving};
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, nullptr, 0, 2, stages, &input,
            &assembly, nullptr, &viewport, &raster, &samples, depth ? &nearer : nullptr, &blend, &dynamic, layout,
            depth ? depth_pass : pass};
        VkPipeline made{};
        OK(vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &ci, nullptr, &made));
        for (auto& s : stages) vkDestroyShaderModule(d, s.module, nullptr);
        return made;
    }

public:
    Device() {
        const char* layer = "VK_LAYER_KHRONOS_validation";
        uint32_t n{};
        OK(vkEnumerateInstanceLayerProperties(&n, nullptr));
        std::vector<VkLayerProperties> layers(n);
        OK(vkEnumerateInstanceLayerProperties(&n, layers.data()));
        const bool validate = std::any_of(layers.begin(), layers.end(),
                                          [&](const VkLayerProperties& l) { return !std::strcmp(l.layerName, layer); });
        const char* extension = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.apiVersion = VK_API_VERSION_1_1;
        VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ici.pApplicationInfo = &app;
        if (validate) {
            ici.enabledLayerCount = 1, ici.ppEnabledLayerNames = &layer;
            ici.enabledExtensionCount = 1, ici.ppEnabledExtensionNames = &extension;
        }
        // The suite is also discovered on machines without a driver: 77 is the pipeline's "cannot run here".
        const auto created = vkCreateInstance(&ici, nullptr, &instance);
        if (created == VK_ERROR_INCOMPATIBLE_DRIVER) {
            std::puts("mesh_filter: no Vulkan driver here: skipped");
            std::exit(77);
        }
        OK(created);
        if (validate) {
            VkDebugUtilsMessengerCreateInfoEXT m{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
            m.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
            m.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
            m.pfnUserCallback = complain;
            auto make = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
            REQUIRE(make);
            OK(make(instance, &m, nullptr, &messenger));
        }
        n = 0;
        OK(vkEnumeratePhysicalDevices(instance, &n, nullptr));
        if (!n) {
            std::puts("mesh_filter: no Vulkan device here: skipped");
            std::exit(77);
        }
        std::vector<VkPhysicalDevice> chips(n);
        OK(vkEnumeratePhysicalDevices(instance, &n, chips.data()));
        // A graphics card before a software device, wherever the loader lists them.
        VkPhysicalDeviceProperties props{};
        for (size_t i = chips.size(); i-- > 0;) {
            VkPhysicalDeviceProperties p{};
            vkGetPhysicalDeviceProperties(chips[i], &p);
            if (!chip || software_ || p.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU)
                chip = chips[i], props = p, software_ = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
        }
        std::printf("mesh_filter: %s%s, validation %s\n", props.deviceName, software_ ? " (software)" : "",
                    validate ? "on" : "absent");
        vkGetPhysicalDeviceQueueFamilyProperties(chip, &n, nullptr);
        std::vector<VkQueueFamilyProperties> families(n);
        vkGetPhysicalDeviceQueueFamilyProperties(chip, &n, families.data());
        uint32_t family = 0;
        while (family < n && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
        REQUIRE(family < n);
        const float one = 1;
        VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &one};
        VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0, 1, &q};
        OK(vkCreateDevice(chip, &dci, nullptr, &d));
        vkGetDeviceQueue(d, family, 0, &queue);
        VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                                   VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, family};
        OK(vkCreateCommandPool(d, &cp, nullptr, &commands));
        VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, commands,
                                       VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        OK(vkAllocateCommandBuffers(d, &ca, &cb));
        VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &binding};
        OK(vkCreateDescriptorSetLayout(d, &sl, nullptr, &set_layout));
        VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1};
        VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 1, 1, &size};
        OK(vkCreateDescriptorPool(d, &dp, nullptr, &pool));
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &set_layout};
        OK(vkCreatePipelineLayout(d, &pl, nullptr, &layout));
        VkAttachmentDescription colour{0, VK_FORMAT_R16G16B16A16_SFLOAT, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR,
            VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
        VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, nullptr, 1, &ref};
        VkSubpassDependency after{0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT};
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, nullptr, 0, 1, &colour, 1, &sub, 1, &after};
        OK(vkCreateRenderPass(d, &rp, nullptr, &pass));
        colour.format = VK_FORMAT_D32_SFLOAT;
        ref.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        sub.colorAttachmentCount = 0, sub.pDepthStencilAttachment = &ref;
        after.srcStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        after.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        OK(vkCreateRenderPass(d, &rp, nullptr, &depth_pass));
        pipelines[int(Shaders::before)] = pipeline(mesh_before::kVertex, mesh_before::kFragment, false);
        pipelines[int(Shaders::now)] = pipeline(kui::mesh::kVertex, kui::mesh::kFragment, false);
        pipelines[int(Shaders::program)] = pipeline(kui::mesh::kProgramVertex, kui::mesh::kProgramColour, true);
        pipelines[int(Shaders::depth)] = pipeline(kui::mesh::kVertex, kui::mesh::kWriteDepth, false, true);
    }
    bool software() const { return software_; }

    // `corners`: triangles over a square picture of `side` pixels, moved by `offset` render pixels as a frame is. `instance`:
    // what Recorder puts in the draw (Target::output_pixel). `used`: a picture of the world's used size, 0 for all of it.
    // Shaders::depth gives the depth in the first channel: above 0 where the pass wrote it.
    Frame draw(Shaders shaders, const Picture& picture, std::span<const Corner> corners, uint32_t side, const Jitter& offset = {},
               uint32_t instance = 0, uint32_t used = 0) {
        const bool program = shaders == Shaders::program, depth = shaders == Shaders::depth;
        const size_t stride = program ? sizeof(MaterialVertex) : sizeof(Vertex);
        Projection camera;
        camera.projection = {};
        camera.projection.v[0] = camera.projection.v[5] = camera.projection.v[11] = 1;
        camera.projection.v[14] = .5f;
        kui::mesh::add_jitter(camera, offset, side, side);
        std::vector<uint8_t> vertices(corners.size() * stride);
        for (size_t i = 0; i < corners.size(); ++i) {
            const auto& c = corners[i];
            Vertex in{{c.x * 2 - 1, 1 - c.y * 2, 1, 1}, {c.u, c.v}, {1, 1, 1, 1}}, out{};  // y up, as the game's camera has it
            REQUIRE(camera.project(Matrix::identity(), in, out));
            out.clip[1] = -out.clip[1];  // as Recorder::record hands it over
            if (program) {
                const MaterialVertex m{out, {}, {1, 0, 0, float(used)}};
                std::memcpy(vertices.data() + i * stride, &m, sizeof m);
            } else std::memcpy(vertices.data() + i * stride, &out, sizeof out);
        }
        const size_t texels = size_t(picture.width) * picture.height * 4, target = size_t(side) * side * 8;
        const size_t at_texels = (vertices.size() + 255) & ~size_t(255), at_target = (at_texels + texels + 255) & ~size_t(255);
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, at_target + target,
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        VkBuffer buffer{};
        OK(vkCreateBuffer(d, &bi, nullptr, &buffer));
        VkMemoryRequirements r{};
        vkGetBufferMemoryRequirements(d, buffer, &r);
        const auto memory = allocate(r, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        OK(vkBindBufferMemory(d, buffer, memory, 0));
        uint8_t* host{};
        OK(vkMapMemory(d, memory, 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void**>(&host)));
        std::memcpy(host, vertices.data(), vertices.size());
        std::memcpy(host + at_texels, picture.rgba.data(), texels);
        auto src = make_image(VK_FORMAT_R8G8B8A8_UNORM, picture.width, picture.height,
                              VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        auto dst = make_image(depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_R16G16B16A16_SFLOAT, side, side,
                              (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) |
                                  VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        const auto into = depth ? depth_pass : pass;
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, nullptr, 0, into, 1, &dst.view, side, side, 1};
        VkFramebuffer framebuffer{};
        OK(vkCreateFramebuffer(d, &fi, nullptr, &framebuffer));
        OK(vkResetDescriptorPool(d, pool, 0));
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool, 1, &set_layout};
        VkDescriptorSet set{};
        OK(vkAllocateDescriptorSets(d, &ai, &set));
        VkDescriptorImageInfo info{VK_NULL_HANDLE, src.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0, 0, 1,
                                   VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &info};
        vkUpdateDescriptorSets(d, 1, &write, 0, nullptr);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        OK(vkBeginCommandBuffer(cb, &begin));
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
            src.image, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        VkBufferImageCopy upload{at_texels, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {picture.width, picture.height, 1}};
        vkCmdCopyBufferToImage(cb, buffer, src.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &upload);
        b.oldLayout = b.newLayout, b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        const VkClearValue clear{};
        const VkRect2D rect{{}, {side, side}};
        VkRenderPassBeginInfo pb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr, into, framebuffer, rect, 1, &clear};
        vkCmdBeginRenderPass(cb, &pb, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines[int(shaders)]);
        const VkViewport viewport{0, 0, float(side), float(side), 0, 1};
        vkCmdSetViewport(cb, 0, 1, &viewport);
        vkCmdSetScissor(cb, 0, 1, &rect);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
        const VkDeviceSize zero = 0;
        vkCmdBindVertexBuffers(cb, 0, 1, &buffer, &zero);
        vkCmdDraw(cb, uint32_t(corners.size()), 1, 0, instance);
        vkCmdEndRenderPass(cb);
        VkBufferImageCopy back{at_target, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {side, side, 1}};
        if (depth) back.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        vkCmdCopyImageToBuffer(cb, dst.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &back);
        VkMemoryBarrier read{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &read, 0, nullptr, 0, nullptr);
        OK(vkEndCommandBuffer(cb));
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cb};
        OK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
        OK(vkQueueWaitIdle(queue));
        Frame out;
        out.side = side;
        out.pixels.resize(size_t(side) * side);
        if (depth) for (size_t i = 0; i < out.pixels.size(); ++i) std::memcpy(&out.pixels[i][0], host + at_target + i * 4, 4);
        else {
            out.bits.resize(size_t(side) * side * 4);
            std::memcpy(out.bits.data(), host + at_target, target);
        }
        for (size_t i = 0; i < out.bits.size(); ++i) {
            const uint16_t h = out.bits[i];
            const int e = h >> 10 & 31;
            const float m = float(h & 1023) / 1024, v = e ? std::ldexp(1 + m, e - 15) : std::ldexp(m, -14);
            out.pixels[i / 4][i % 4] = h & 0x8000 ? -v : v;
        }
        vkDestroyFramebuffer(d, framebuffer, nullptr);
        drop(src), drop(dst);
        vkDestroyBuffer(d, buffer, nullptr);
        vkFreeMemory(d, memory, nullptr);
        return out;
    }
    ~Device() {
        for (auto p : pipelines) vkDestroyPipeline(d, p, nullptr);
        vkDestroyRenderPass(d, pass, nullptr);
        vkDestroyRenderPass(d, depth_pass, nullptr);
        vkDestroyPipelineLayout(d, layout, nullptr);
        vkDestroyDescriptorPool(d, pool, nullptr);
        vkDestroyDescriptorSetLayout(d, set_layout, nullptr);
        vkDestroyCommandPool(d, commands, nullptr);
        vkDestroyDevice(d, nullptr);
        if (messenger)
            reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"))(instance, messenger, nullptr);
        vkDestroyInstance(instance, nullptr);
    }
};

// The picture over the whole target and a little beyond, so that a frame's offset moves no edge into view.
std::array<Corner, 6> whole() {
    constexpr float a = -.125f, b = 1.125f;
    return {{{a, a, a, a}, {b, a, b, a}, {a, b, a, b}, {a, b, a, b}, {b, a, b, a}, {b, b, b, b}}};
}
// Black and white lines `width` texels wide, upright or leaning.
Picture lines(uint32_t side, uint32_t width, bool leaning) {
    Picture p{side, side, std::vector<uint8_t>(size_t(side) * side * 4, 255)};
    for (uint32_t y = 0; y < side; ++y)
        for (uint32_t x = 0; x < side; ++x) {
            const uint32_t at = leaning ? x * 2 + y : x * 2;
            const uint8_t v = (at / (width * 2)) % 2 ? 0 : 255;
            std::fill_n(&p.rgba[(size_t(y) * side + x) * 4], 3, v);
        }
    return p;
}
float linear(uint8_t v) {
    const float c = float(v) / 255;
    return c <= .04045f ? c / 12.92f : std::pow((c + .055f) / 1.055f, 2.4f);
}
// The picture's true shrunk form: each pixel the average of the light of its block of texels.
std::vector<float> shrunk(const Picture& p, uint32_t side) {
    const uint32_t f = p.width / side;
    std::vector<float> out(size_t(side) * side);
    for (uint32_t y = 0; y < p.height; ++y)
        for (uint32_t x = 0; x < p.width; ++x)
            out[size_t(y / f) * side + x / f] += linear(p.rgba[(size_t(y) * p.width + x) * 4]) / float(f * f);
    return out;
}
// Mean difference away from the border.
double error(const std::vector<float>& got, const std::vector<float>& want, uint32_t side) {
    double sum = 0;
    size_t n = 0;
    for (uint32_t y = 6; y + 6 < side; ++y)
        for (uint32_t x = 6; x + 6 < side; ++x, ++n) sum += std::abs(got[size_t(y) * side + x] - want[size_t(y) * side + x]);
    return sum / double(n);
}
std::vector<float> red(const Frame& f) {
    std::vector<float> out(f.pixels.size());
    for (size_t i = 0; i < out.size(); ++i) out[i] = f.pixels[i][0];
    return out;
}
float halton(unsigned i, unsigned base) {
    float f = 1, r = 0;
    for (; i; i /= base) f /= float(base), r += f * float(i % base);
    return r;
}
// 64 frames, as an upscaler moves them.
std::vector<Jitter> offsets() {
    std::vector<Jitter> out;
    for (unsigned i = 1; i <= 64; ++i) out.push_back({halton(i, 2) - .5f, halton(i, 3) - .5f});
    return out;
}
struct History {
    std::vector<float> picture;
    double flicker{};  // how much a render pixel changes from frame to frame
};
// The stand-in upscaler (see the top of this file).
History upscale(const std::vector<Frame>& frames, const std::vector<Jitter>& at, uint32_t side) {
    const uint32_t from = frames[0].side;
    const float scale = float(side) / float(from);
    std::vector<float> sum(size_t(side) * side), weight(size_t(side) * side);
    for (size_t f = 0; f < frames.size(); ++f)
        for (uint32_t j = 0; j < from; ++j)
            for (uint32_t i = 0; i < from; ++i) {
                // the picture was moved by the offset, so this sample looked that much before the pixel's middle
                const float x = (float(i) + .5f - at[f].x) * scale, y = (float(j) + .5f - at[f].y) * scale;
                for (int Y = int(std::floor(y - 1.5f)); Y <= int(y + .5f); ++Y)
                    for (int X = int(std::floor(x - 1.5f)); X <= int(x + .5f); ++X) {
                        if (X < 0 || Y < 0 || X >= int(side) || Y >= int(side)) continue;
                        const float w = std::max(0.f, 1 - std::abs(float(X) + .5f - x)) * std::max(0.f, 1 - std::abs(float(Y) + .5f - y));
                        sum[size_t(Y) * side + X] += w * frames[f].at(i, j);
                        weight[size_t(Y) * side + X] += w;
                    }
            }
    History out;
    out.picture.resize(sum.size());
    const auto near = [&](float x, float y) {  // the first frame drawn up, for a pixel no sample came near
        const int i = std::clamp(int(std::floor(x)), 0, int(from) - 2), j = std::clamp(int(std::floor(y)), 0, int(from) - 2);
        const float s = std::clamp(x - float(i), 0.f, 1.f), t = std::clamp(y - float(j), 0.f, 1.f);
        return (frames[0].at(i, j) * (1 - s) + frames[0].at(i + 1, j) * s) * (1 - t) +
               (frames[0].at(i, j + 1) * (1 - s) + frames[0].at(i + 1, j + 1) * s) * t;
    };
    for (uint32_t y = 0; y < side; ++y)
        for (uint32_t x = 0; x < side; ++x) {
            const size_t n = size_t(y) * side + x;
            out.picture[n] = (sum[n] + .001f * near((float(x) + .5f) / scale - .5f, (float(y) + .5f) / scale - .5f)) / (weight[n] + .001f);
        }
    for (size_t p = 0; p < size_t(from) * from; ++p) {
        double change = 0;
        for (size_t f = 1; f < frames.size(); ++f) change += std::abs(frames[f].pixels[p][0] - frames[f - 1].pixels[p][0]);
        out.flicker += change / double(frames.size() - 1) / double(size_t(from) * from);
    }
    return out;
}

// A picture drawn at its own size or larger looks exactly as it did, with and without an upscaler's offset and pixel. The two
// shaders do the same sums there, but a graphics card's compiler may order them differently in each: its last bit may differ.
void unchanged(Device& device) {
    Picture noise{64, 64, std::vector<uint8_t>(64 * 64 * 4)};
    uint32_t state = 1;
    for (auto& v : noise.rgba) state = state * 1664525u + 1013904223u, v = uint8_t(state >> 24);
    const std::array<Corner, 6> exact{{{0, 0, 0, 0}, {1, 0, 1, 0}, {0, 1, 0, 1}, {0, 1, 0, 1}, {1, 0, 1, 0}, {1, 1, 1, 1}}};
    unsigned pictures = 0;
    size_t values = 0, other = 0;
    for (uint32_t side : {64u, 65u, 160u, 512u})
        for (const Jitter offset : {Jitter{}, Jitter{.3f, -.2f}})
            for (const uint32_t instance : {0u, 21845u}) {
                const auto was = device.draw(Shaders::before, noise, exact, side, offset);
                const auto is = device.draw(Shaders::now, noise, exact, side, offset, instance);
                for (size_t i = 0; i < was.bits.size(); ++i) {
                    const int step = std::abs(int(was.bits[i]) - int(is.bits[i]));
                    REQUIRE(step <= (device.software() ? 0 : 1));
                    other += step != 0;
                }
                values += was.bits.size();
                ++pictures;
            }
    std::printf("mesh_filter: at its own size and enlarged, %u pictures as before, %zu of %zu values another last bit\n", pictures,
                other, values);
}

// Without an upscaler: a picture at a third of its size against its true shrunk form.
void minified(Device& device) {
    for (const uint32_t width : {1u, 2u, 3u})
        for (const bool leaning : {false, true}) {
            const auto picture = lines(192, width, leaning);
            const auto want = shrunk(picture, 64);
            const double was = error(red(device.draw(Shaders::before, picture, whole(), 64)), want, 64);
            const double is = error(red(device.draw(Shaders::now, picture, whole(), 64)), want, 64);
            std::printf("mesh_filter: a third of its size, %s lines %u wide: mean error %.4f before, %.4f now\n",
                        leaning ? "leaning" : "upright", width, was, is);
            // one step of the 16-bit float picture just below full white: a card may round its nine samples down to it
            // (RTX 3080 Ti: 0.000136 on average where the old shader is exact, no pixel more than one step)
            REQUIRE(is <= was + 1.0 / 2048);
            if (width == 1 && !leaning) REQUIRE(was > .25 && is < .01);
        }
}

// Under an upscaler at a third: 64 frames against the same picture drawn at full size, as it is and through the same
// 64 frames (the most this stand-in can bring back of anything).
void upscaled(Device& device) {
    constexpr uint32_t out = 192, render = 64, third = 21845;  // 65536 / 3
    const auto at = offsets();
    // A frame moved by (.3, -.2) shows at a pixel what lay that far left of and below its middle: add_jitter's signs and
    // the shaders agree. The picture's one-texel lines make a wrong sign show.
    {
        const auto picture = lines(192, 2, true);
        const Jitter j{.3f, -.2f};
        const auto moved = device.draw(Shaders::before, picture, whole(), render, j);
        double worst = 0;
        for (uint32_t y = 2; y + 2 < render; ++y)
            for (uint32_t x = 2; x + 2 < render; ++x) {
                const float px = (float(x) + .5f - j.x) * 3 - .5f, py = (float(y) + .5f - j.y) * 3 - .5f;
                const int i = int(std::floor(px)), k = int(std::floor(py));
                const float s = px - float(i), t = py - float(k);
                const auto texel = [&](int u, int v) { return linear(picture.rgba[(size_t(v) * 192 + u) * 4]); };
                const float want = (texel(i, k) * (1 - s) + texel(i + 1, k) * s) * (1 - t) +
                                   (texel(i, k + 1) * (1 - s) + texel(i + 1, k + 1) * s) * t;
                worst = std::max(worst, double(std::abs(moved.at(x, y) - want)));
            }
        std::printf("mesh_filter: a moved frame shows what lay beside its pixels, to %.4f\n", worst);
        REQUIRE(worst < .02);
    }
    struct Case {
        const char* name;
        uint32_t picture, width;
        bool leaning;
    };
    for (const Case c : {Case{"lines 1 wide", 192, 1, false}, Case{"lines 2 wide", 192, 2, false}, Case{"lines 3 wide", 192, 3, false},
                         Case{"leaning lines 2 wide", 192, 2, true}, Case{"leaning lines 3 wide", 192, 3, true},
                         Case{"twice the size, lines 2 wide", 384, 2, false}, Case{"twice the size, leaning lines 3 wide", 384, 3, true},
                         Case{"four times the size, leaning lines 5 wide", 768, 5, true}}) {
        const auto picture = lines(c.picture, c.width, c.leaning);
        // The full-size drawing: the picture on the output's pixels (their true average where it is larger than them).
        const auto full = shrunk(picture, out);
        const auto run = [&](Shaders shaders, bool move, uint32_t instance, uint32_t size = 0) {
            std::vector<Frame> frames;
            std::vector<Jitter> used;
            for (const auto& j : at) {
                used.push_back(move ? j : Jitter{});
                if (move || frames.empty()) frames.push_back(device.draw(shaders, picture, whole(), size ? size : render, used.back(), instance));
                else frames.push_back(frames.front());
            }
            return upscale(frames, used, out);
        };
        const auto full_moved = run(Shaders::now, true, 0, out);
        const auto before = run(Shaders::before, false, 0), moved = run(Shaders::before, true, 0),
                   still = run(Shaders::now, false, 0), now = run(Shaders::now, true, third);
        const double e0 = error(before.picture, full, out), e1 = error(moved.picture, full, out),
                     e2 = error(still.picture, full, out), e3 = error(now.picture, full, out);
        const double f0 = error(before.picture, full_moved.picture, out), f3 = error(now.picture, full_moved.picture, out);
        std::printf("mesh_filter: 64 frames at a third, %s: mean error against full size %.4f before, %.4f now "
                    "(offset alone %.4f, filter alone %.4f); against full size through the same frames %.4f before, %.4f now; "
                    "change from frame to frame %.4f with the offset alone, %.4f now\n",
                    c.name, e0, e3, e1, e2, f0, f3, moved.flicker, now.flicker);
        REQUIRE(e3 < e0);
        REQUIRE(f3 < f0 / 2);
        REQUIRE(now.flicker <= moved.flicker + 1e-4);
    }
}

// A thin edge: a strip a pixel of the output wide, leaning, against the share of each output pixel it covers.
void thin(Device& device) {
    constexpr uint32_t out = 192, render = 64;
    const float x0 = 30.3f, y0 = 8, x1 = 150.7f, y1 = 184, half = .5f;  // output pixels
    const float len = std::hypot(x1 - x0, y1 - y0), nx = -(y1 - y0) / len * half, ny = (x1 - x0) / len * half;
    const auto corner = [&](float x, float y) { return Corner{x / out, y / out, .5f, .5f}; };
    const std::array<Corner, 6> strip{corner(x0 + nx, y0 + ny), corner(x1 + nx, y1 + ny), corner(x0 - nx, y0 - ny),
                                      corner(x0 - nx, y0 - ny), corner(x1 + nx, y1 + ny), corner(x1 - nx, y1 - ny)};
    const Picture white{1, 1, {255, 255, 255, 255}};
    std::vector<float> share(size_t(out) * out);
    for (uint32_t y = 0; y < out; ++y)
        for (uint32_t x = 0; x < out; ++x)
            for (int s = 0; s < 64; ++s) {
                const float px = float(x) + (float(s % 8) + .5f) / 8, py = float(y) + (float(s / 8) + .5f) / 8;
                const float along = ((px - x0) * (x1 - x0) + (py - y0) * (y1 - y0)) / (len * len);
                const float across = std::abs((px - x0) * (y1 - y0) - (py - y0) * (x1 - x0)) / len;
                if (along >= 0 && along <= 1 && across <= half) share[size_t(y) * out + x] += 1.f / 64;
            }
    const auto at = offsets();
    const auto run = [&](Shaders shaders, bool move) {
        std::vector<Frame> frames;
        std::vector<Jitter> used;
        for (const auto& j : at) {
            used.push_back(move ? j : Jitter{});
            frames.push_back(device.draw(shaders, white, strip, render, used.back()));
        }
        return upscale(frames, used, out);
    };
    // over the pixels the strip or either picture of it touches
    const auto before = run(Shaders::before, false), now = run(Shaders::now, true);
    double was = 0, is = 0, n = 0;
    for (size_t i = 0; i < share.size(); ++i) {
        if (share[i] < .01f && before.picture[i] < .01f && now.picture[i] < .01f) continue;
        was += std::abs(before.picture[i] - share[i]), is += std::abs(now.picture[i] - share[i]), ++n;
    }
    std::printf("mesh_filter: a strip one output pixel wide: mean error of what it covers %.4f before, %.4f now\n", was / n, is / n);
    REQUIRE(is < was);
}

// A picture of the world fills only a part of its image: shrunk, none of the rest comes in. An opaque picture stays opaque,
// which is what depth and motion ask for.
void used_part(Device& device) {
    constexpr uint32_t side = 192, part = 96;
    auto picture = lines(side, 1, true);
    for (uint32_t y = 0; y < side; ++y)
        for (uint32_t x = 0; x < side; ++x)
            if (x >= part || y >= part) {
                auto* p = &picture.rgba[(size_t(y) * side + x) * 4];
                p[0] = 255, p[1] = p[2] = 0;
            }
    const uint32_t used = 1 + (part - 1) + (part - 1) * 4096;
    for (uint32_t target : {16u, 32u, 40u}) {
        const auto f = device.draw(Shaders::program, picture, whole(), target, {}, 0, used);
        for (const auto& p : f.pixels) REQUIRE(std::abs(p[0] - p[1]) < 1e-3f && p[3] >= .999f);
    }
    std::puts("mesh_filter: shrunk, a picture of the world keeps to its used part, and an opaque one stays opaque");
}
// Which pixels write depth (motion asks the same): those that show at least half opaque texels. So a shrunk cut-out keeps its
// edge, and a see-through picture writes none however small it is drawn.
void opaque_part(Device& device) {
    const std::array<Corner, 6> exact{{{0, 0, 0, 0}, {1, 0, 1, 0}, {0, 1, 0, 1}, {0, 1, 0, 1}, {1, 0, 1, 0}, {1, 1, 1, 1}}};
    constexpr uint32_t target = 64;
    unsigned edge = 0;
    for (const uint32_t times : {1u, 3u}) {  // at its own size, and at a third of it with every texel under one place
        const uint32_t side = target * times;
        Picture disc{side, side, std::vector<uint8_t>(size_t(side) * side * 4, 255)}, glass = disc, solid = disc;
        const auto inside = [&](uint32_t x, uint32_t y) {
            return std::hypot(float(x) / float(side) - .497f, float(y) / float(side) - .503f) < .37f;
        };
        for (uint32_t y = 0; y < side; ++y)
            for (uint32_t x = 0; x < side; ++x) {
                disc.rgba[(size_t(y) * side + x) * 4 + 3] = inside(x, y) ? 255 : 0;
                glass.rgba[(size_t(y) * side + x) * 4 + 3] = 153;
            }
        const auto cut = device.draw(Shaders::depth, disc, exact, target), clear = device.draw(Shaders::depth, glass, exact, target),
                   full = device.draw(Shaders::depth, solid, exact, target);
        for (uint32_t y = 0; y < target; ++y)
            for (uint32_t x = 0; x < target; ++x) {
                uint32_t shown = 0;
                for (uint32_t t = 0; t < times * times; ++t) shown += inside(x * times + t % times, y * times + t / times);
                const bool whole = shown == times * times;
                if (shown * 10 >= times * times * 6) REQUIRE(cut.at(x, y) == .5f);
                if (shown * 10 <= times * times * 4) REQUIRE(cut.at(x, y) == 0);
                edge += !whole && cut.at(x, y) > 0;
                REQUIRE(clear.at(x, y) == 0 && full.at(x, y) == .5f);
            }
    }
    REQUIRE(edge > 40);
    std::printf("mesh_filter: a cut-out at a third writes depth where half a pixel is opaque (%u pixels of its edge), and a "
                "see-through picture none\n", edge);
}
}  // namespace

int main() {
    {
        Device device;
        unchanged(device);
        minified(device);
        upscaled(device);
        thin(device);
        used_part(device);
        opaque_part(device);
    }
    REQUIRE(!validation_errors);
    std::puts("mesh_filter: passed");
}
