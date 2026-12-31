// SPDX-License-Identifier: MIT
// The effects in the world (world_pass.cpp) over a fake Vulkan driver, no GPU: what is drawn when the graphics memory has no room for every
// distance, that no step ever uses more layers than its images have, and that all of it is destroyed at the end. What the steps make of a
// picture is frame_gpu.py's.
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "world_pass.h"

namespace {

int checks = 0, failures = 0;
void check(bool ok, const char* what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", what);
    }
}

// ---- the fake driver: handles are numbers, and what an image has and a descriptor set points to is kept ---------------------------------
uintptr_t last_handle = 0x1000;
std::map<uintptr_t, uint32_t> live;    // what was made and not destroyed; for an image and its view the number of layers
struct Bound {
    VkDeviceSize world = 0;
    uint32_t fewest = ~0u;             // layers of the arrays it has
};
std::map<uintptr_t, Bound> sets;
Bound bound;
uint32_t most_layers = ~0u;            // arrays with more find no memory
bool no_memory = false;                // nor does any other image
bool beyond = false;                   // a step was told of more layers than its images have
unsigned char mapped[1 << 16];

template <class H>
uintptr_t number(H h) {
    return reinterpret_cast<uintptr_t>(h);
}
template <class H, class Info>
VKAPI_ATTR VkResult VKAPI_CALL make(VkDevice, const Info*, const VkAllocationCallbacks*, H* out) {
    *out = reinterpret_cast<H>(++last_handle);
    live[last_handle] = 1;
    return VK_SUCCESS;
}
template <class H>
VKAPI_ATTR void VKAPI_CALL drop(VkDevice, H h, const VkAllocationCallbacks*) {
    if (h) live.erase(number(h));
}
VKAPI_ATTR VkResult VKAPI_CALL make_image(VkDevice d, const VkImageCreateInfo* i, const VkAllocationCallbacks* a, VkImage* out) {
    if (no_memory || (i->format == VK_FORMAT_R16_SFLOAT && i->arrayLayers > most_layers)) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    make<VkImage>(d, i, a, out);
    live[number(*out)] = i->arrayLayers;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL make_view(VkDevice d, const VkImageViewCreateInfo* i, const VkAllocationCallbacks* a, VkImageView* out) {
    make<VkImageView>(d, i, a, out);
    live[number(*out)] = i->viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY ? live[number(i->image)] : ~0u;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL needs_image(VkDevice, VkImage, VkMemoryRequirements* r) { *r = {4096, 256, 1}; }
VKAPI_ATTR void VKAPI_CALL needs_buffer(VkDevice, VkBuffer, VkMemoryRequirements* r) { *r = {4096, 256, 1}; }
VKAPI_ATTR VkResult VKAPI_CALL bind_image(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize) { return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL bind_buffer(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize) { return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL map(VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize, VkMemoryMapFlags, void** out) { return *out = mapped, VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL make_pipelines(VkDevice d, VkPipelineCache, uint32_t, const VkComputePipelineCreateInfo* i, const VkAllocationCallbacks* a, VkPipeline* out) {
    return make<VkPipeline>(d, i, a, out);
}
VKAPI_ATTR VkResult VKAPI_CALL make_sets(VkDevice, const VkDescriptorSetAllocateInfo* i, VkDescriptorSet* out) {
    for (uint32_t k = 0; k < i->descriptorSetCount; ++k) out[k] = reinterpret_cast<VkDescriptorSet>(++last_handle);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL write_sets(VkDevice, uint32_t n, const VkWriteDescriptorSet* w, uint32_t, const VkCopyDescriptorSet*) {
    Bound& b = sets[number(w->dstSet)] = {};
    for (uint32_t i = 0; i < n; ++i) {
        if (w[i].dstBinding == 4) b.world = w[i].pBufferInfo->offset;  // shaders/world.hlsl's World
        if (w[i].descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || w[i].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
            if (const auto view = live.find(number(w[i].pImageInfo->imageView)); view != live.end()) b.fewest = std::min(b.fewest, view->second);
    }
}
VKAPI_ATTR void VKAPI_CALL bind_sets(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t, const VkDescriptorSet* s, uint32_t, const uint32_t*) {
    bound = sets[number(*s)];
}
VKAPI_ATTR void VKAPI_CALL dispatch(VkCommandBuffer, uint32_t, uint32_t, uint32_t) {
    uint32_t layers;
    std::memcpy(&layers, mapped + bound.world + 40, sizeof layers);  // World.layerCount
    beyond |= bound.fewest != ~0u && layers > bound.fewest;
}
VKAPI_ATTR void VKAPI_CALL bind_pipeline(VkCommandBuffer, VkPipelineBindPoint, VkPipeline) {}
VKAPI_ATTR void VKAPI_CALL barrier(VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags, VkDependencyFlags, uint32_t, const VkMemoryBarrier*, uint32_t,
                                   const VkBufferMemoryBarrier*, uint32_t, const VkImageMemoryBarrier*) {}
VKAPI_ATTR VkResult VKAPI_CALL results(VkDevice, VkQueryPool, uint32_t, uint32_t, size_t, void*, VkDeviceSize, VkQueryResultFlags) { return VK_NOT_READY; }
VKAPI_ATTR void VKAPI_CALL reset_queries(VkCommandBuffer, VkQueryPool, uint32_t, uint32_t) {}
VKAPI_ATTR void VKAPI_CALL stamp(VkCommandBuffer, VkPipelineStageFlagBits, VkQueryPool, uint32_t) {}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL gdpa(VkDevice, const char* name) {
    const std::string_view n = name;
#define FN(vk, f) \
    if (n == #vk) return reinterpret_cast<PFN_vkVoidFunction>(static_cast<PFN_##vk>(f));
#define MADE(what) FN(vkCreate##what, (make<Vk##what, Vk##what##CreateInfo>)) FN(vkDestroy##what, drop<Vk##what>)
    MADE(Buffer) MADE(ShaderModule) MADE(DescriptorSetLayout) MADE(PipelineLayout) MADE(DescriptorPool) MADE(QueryPool) MADE(Sampler)
    FN(vkCreateImage, make_image) FN(vkDestroyImage, drop<VkImage>) FN(vkCreateImageView, make_view) FN(vkDestroyImageView, drop<VkImageView>)
    FN(vkGetImageMemoryRequirements, needs_image) FN(vkGetBufferMemoryRequirements, needs_buffer)
    FN(vkAllocateMemory, (make<VkDeviceMemory, VkMemoryAllocateInfo>)) FN(vkFreeMemory, drop<VkDeviceMemory>)
    FN(vkBindImageMemory, bind_image) FN(vkBindBufferMemory, bind_buffer) FN(vkMapMemory, map)
    FN(vkCreateComputePipelines, make_pipelines) FN(vkDestroyPipeline, drop<VkPipeline>)
    FN(vkAllocateDescriptorSets, make_sets) FN(vkUpdateDescriptorSets, write_sets)
    FN(vkGetQueryPoolResults, results) FN(vkCmdResetQueryPool, reset_queries) FN(vkCmdWriteTimestamp, stamp)
    FN(vkCmdPipelineBarrier, barrier) FN(vkCmdBindPipeline, bind_pipeline) FN(vkCmdBindDescriptorSets, bind_sets) FN(vkCmdDispatch, dispatch)
#undef MADE
#undef FN
    return nullptr;
}
VKAPI_ATTR void VKAPI_CALL memory_properties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* p) {
    *p = {};
    p->memoryTypeCount = 1;
    p->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
}
VKAPI_ATTR void VKAPI_CALL properties(VkPhysicalDevice, VkPhysicalDeviceProperties* p) { *p = {}, p->limits.timestampPeriod = 1; }
VKAPI_ATTR void VKAPI_CALL families(VkPhysicalDevice, uint32_t* n, VkQueueFamilyProperties* out) {
    *n = 1;
    if (out) *out = {}, out->timestampValidBits = 64;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL gipa(VkInstance, const char* name) {
    const std::string_view n = name;
    if (n == "vkGetPhysicalDeviceMemoryProperties") return reinterpret_cast<PFN_vkVoidFunction>(&memory_properties);
    if (n == "vkGetPhysicalDeviceProperties") return reinterpret_cast<PFN_vkVoidFunction>(&properties);
    if (n == "vkGetPhysicalDeviceQueueFamilyProperties") return reinterpret_cast<PFN_vkVoidFunction>(&families);
    return nullptr;
}

// ---- the game's frames, as kiln.ui hands them over ------------------------------------------------------------------------------------
double now = 10;
std::mutex said_mu;  // the pass logs from its builder as well
std::vector<std::string> said;
int logged(const char* part) {
    std::lock_guard<std::mutex> lk(said_mu);
    int n = 0;
    for (const auto& l : said) n += l.find(part) != std::string::npos;
    return n;
}

struct Game {
    kscreen::Mixer effects;
    kscreen::WorldPass pass{[](int, const char* text) {
        std::lock_guard<std::mutex> lk(said_mu);
        said.emplace_back(text);
    }, [] { return now; }};
    uint64_t number = 0;
    uint32_t width = 640, height = 360;
    std::vector<uint32_t> playing;

    Game() {
        live.clear(), sets.clear(), said.clear();
        most_layers = ~0u;
        no_memory = beyond = false;
    }
    ~Game() {
        check(!beyond, "no step used more layers than its images have");
        pass.gone(reinterpret_cast<void*>(3));
        check(live.empty(), "all of it is destroyed with the device");
    }
    void play(uint32_t count, float seconds = -1) {
        KilnScreenEffect e = kiln_screen_effect_defaults();
        e.place = KILN_SCREEN_PLACE_WORLD;
        e.seconds = seconds;
        for (uint32_t i = 0; i < count; ++i) {
            e.distance_from = static_cast<float>(playing.size() + 1);
            e.distance_full = 100;
            playing.push_back(effects.play(1, e));
        }
    }
    void depth() {
        KilnFinishedDepth d{};
        d.frame = ++number;
        d.completed = number > 2 ? number - 2 : 0;
        d.view = reinterpret_cast<void*>(5);
        d.width = d.tex_width = width / 2;
        d.height = d.tex_height = height / 2;
        pass.depth(d, effects);
    }
    void picture() {
        KilnFinishedPicture p{};
        p.frame = number;
        p.completed = number > 2 ? number - 2 : 0;
        p.view = reinterpret_cast<void*>(6);
        p.width = width;
        p.height = height;
        p.format = VK_FORMAT_B8G8R8A8_UNORM;
        for (const uint32_t step : {KILN_FINISHED_READ, KILN_FINISHED_WRITE}) {
            p.step = step;
            pass.picture(p, effects);
        }
    }
    void present() {  // until nothing is left to build
        KilnUiPreOverlay p{};
        p.physical_device = reinterpret_cast<void*>(2);
        p.device = reinterpret_cast<void*>(3);
        p.get_instance_proc_addr = reinterpret_cast<void*>(&gipa);
        p.get_device_proc_addr = reinterpret_cast<void*>(&gdpa);
        for (int i = 0; i < 5000 && !pass.off(); ++i) {
            pass.prepare(p);
            if (!pass.status().building) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    void frames(int n) {
        for (int i = 0; i < n; ++i) {
            now += 1.0 / 60;
            depth();
            picture();
            present();
        }
    }
    // how many of them the last frame had
    int drawn() const {
        int n = 0;
        for (const uint32_t h : playing) {
            KilnScreenEffectInfo i{};
            n += effects.info(h, &i) && i.shown > 0;
        }
        return n;
    }
};

void more_distances_than_the_memory_holds() {
    Game g;
    most_layers = 5;
    g.play(8);
    g.frames(6);
    check(g.drawn() == 4 && !g.pass.off() && g.effects.count() == 8, "room for four of eight distances: four are drawn, the place stays on");
    check(logged("room for 4 different distances") == 1 && logged("") == 2, "one line says so, beside the first effect's");
    g.effects.stop(g.playing[0], true);
    g.frames(3);
    check(g.drawn() == 4, "one of them ends: one that waited has its room");
    g.play(1, 1);
    for (int i = 0; i < 3; ++i) g.frames(1), now += 3;
    check(g.drawn() == 4 && !g.effects.playing(g.playing.back()), "one with a length that is never drawn ends all the same");
    check(g.pass.release(g.number), "the images are given back");
}

void a_bigger_window_leaves_less_room() {
    Game g;
    g.play(8);
    g.frames(4);
    check(g.drawn() == 8, "eight distances");
    most_layers = 2;
    g.width = 1920, g.height = 1080;
    g.frames(8);
    check(g.drawn() == 2 && !g.pass.off(), "a bigger window, and the memory holds two: two are drawn");
}

void no_room_for_any_distance() {
    Game g;
    most_layers = 0;
    g.play(2);
    KilnScreenEffect e = kiln_screen_effect_defaults();
    e.place = KILN_SCREEN_PLACE_WORLD;
    const uint32_t everywhere = g.effects.play(1, e);
    g.frames(6);
    KilnScreenEffectInfo i{};
    check(g.drawn() == 0 && g.effects.info(everywhere, &i) && i.shown == 1 && !g.pass.off(), "no room for any: the effect without a distance is drawn");
    check(logged("no room for effects that follow the distance") == 1, "and a line says so");
}

void no_room_for_the_picture() {
    Game g;
    no_memory = true;
    g.play(1);
    g.frames(4);
    check(g.pass.off() && logged("effects between the world and the HUD are off") == 1 && g.drawn() == 0, "no room for a copy of the picture: the place is off, with one line");
}

// A window that is dragged: the images of one size are done in the middle of a frame that already has the next size.
void images_no_frame_has_taken() {
    Game g;
    g.play(1);
    g.frames(3);
    for (int i = 0; i < 5; ++i) {
        g.width += 8;
        g.depth();
        g.picture();
        g.present();       // built for this size
        ++g.number;
        g.width += 8;
        g.picture();       // a frame without a depth takes them
        g.depth();
        g.present();
        g.width += 8;
        g.picture();       // and this one's size came while they were built
        g.present();
    }
    g.frames(3);
    check(g.drawn() == 1, "the size settles: drawn again");
}

}  // namespace

int main() {
    more_distances_than_the_memory_holds();
    a_bigger_window_leaves_less_room();
    no_room_for_any_distance();
    no_room_for_the_picture();
    images_no_frame_has_taken();
    std::printf("world pass: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
