// SPDX-License-Identifier: MIT
// Production solid surface shader host (solid_shader.cpp + mesh_glow_shader.cpp) over synthetic patchers/grafter and a
// fake Vulkan driver recording exact module/pipeline retries, fallbacks, markers, off-lists and 7-thread concurrency.
#include <windows.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <latch>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../../vfx/kiln_vfx_solid_internal.h"
#include "../../vfx/kiln_vfx_subsurface_internal.h"
#include "../mesh_glow_patch.h"
#include "../mesh_glow_shader.h"
#include "../shader_swap.h"
#include "../solid_shader.h"
#include "../subsurface_mark.h"
#include "../subsurface_shader.h"
#include "../ui.h"
#include "services/kiln_caps.h"

namespace fs = std::filesystem;
using namespace kui;
namespace skin = kui::subsurface;

namespace {

enum Code : uint32_t {
    other = 1,
    model,
    glow,
    mark,
    glow_mark,
    solid_only,
    glow_solid,
    mark_solid,
    all3,
    // the depth and shadow passes' shaders, and those with what solid materials cut
    depth_fs,
    shadow_fs,
    shadow_vs,
    shadow_ms,
    cut_depth_fs,
    cut_shadow_fs,
    cut_shadow_vs,
    cut_shadow_ms,
};
constexpr uint32_t kCut = cut_depth_fs - depth_fs;  // from a shader to the one with the cut in it
constexpr uint32_t vertex = 0, fragment = 4, mesh = 5365;  // SPIR-V execution models

fs::path root;
std::atomic<unsigned> status_calls{}, graft_calls{}, glow_scans{}, mark_scans{}, log_lines{}, paths{};
uint64_t solid_bytes = 4096;
uint32_t hooks_salt = 1;
uint32_t skin_demand = 0;
bool solid_json_on = true, glow_on = true, reject_glow = false, reject_mark = false;
KilnResult graft_rc = KILN_OK;
std::string graft_why = "bad gbuffer shape";
bool too_small_once = false;
std::vector<uint32_t> not_gbuffer_salts;
uint64_t cut_bytes = 0;       // 0: no material cuts
uint64_t cut_hash = 0xc071;   // names the cut module
uint32_t refused_cut = 0;     // the graft refuses this shader (depth_fs ... shadow_ms)
KilnResult refused_cut_rc = KILN_ERR_INVALID_ARGUMENT;

struct Report {
    uint32_t part = 0, state = 0, reason = 0;
    std::string why;
};
std::mutex report_mu;
std::vector<Report> solid_reports;
std::atomic<uint32_t> skin_last{0};

std::latch all_modules(7), all_pipelines(7);
bool threaded = false;
std::string marked;  // the crash marker while the driver had the last pipelines (one thread)
bool expect_marker = true;
thread_local std::vector<uint32_t> modules, pipes, destroyed;
thread_local std::vector<uint32_t> deny_modules, deny_pipes;
thread_local VkResult refusal = VK_ERROR_UNKNOWN;
thread_local unsigned sequence = 0, partial = 0;
const auto device = reinterpret_cast<VkDevice>(0xabcd);
const char* const marker = "solid-surface-patch.trying";
const char* const disabled = "solid-surface-patch.off";

constexpr uint32_t inst(uint32_t wc, uint32_t op) { return (wc << 16) | op; }

std::vector<uint32_t> make_spv(uint32_t stage = fragment, bool s244 = true, bool s128 = true, uint32_t salt = 0, Code tail = model) {
    std::vector<uint32_t> w = {0x07230203u, 0x00010500u, 0u, 32u, 0u};
    w.insert(w.end(), {inst(2, 17), 1});                                     // OpCapability Shader
    w.insert(w.end(), {inst(3, 14), 0, 1});                                  // OpMemoryModel Logical GLSL450
    w.insert(w.end(), {inst(5, 15), stage, 2, 0x6e69616du, 0});               // OpEntryPoint
    if (s244) w.insert(w.end(), {inst(4, 71), 5, 6, 244});                   // ArrayStride 244
    if (s128) w.insert(w.end(), {inst(4, 71), 6, 6, 128});                   // ArrayStride 128
    w.insert(w.end(), {inst(4, 43), 7, 8, salt});                            // salt constant
    w.insert(w.end(), {inst(5, 54), 3, 2, 0, 4});                            // OpFunction
    w.insert(w.end(), {inst(2, 248), 9, inst(1, 253), inst(1, 56)});         // OpLabel, OpReturn, OpFunctionEnd
    w.push_back(tail);                                                       // sentinel tag for synthetic patchers/driver
    return w;
}

uint32_t last_code(const uint32_t* w, size_t n) { return w[n - 1] & 255u; }
uint32_t spv_salt(const uint32_t* w, size_t n) {
    // OpConstant salt sits right before OpFunction (offset n - 1 - 9 + ... -> scan for OpConstant %7 %8 salt)
    for (size_t i = 5; i + 4 <= n; ++i)
        if (w[i] == inst(4, 43) && w[i + 1] == 7 && w[i + 2] == 8) return w[i + 3];
    return 0;
}

std::string text(const char* file) {
    std::ifstream in(root / file, std::ios::binary);
    return in ? std::string(std::istreambuf_iterator<char>(in), {}) : std::string();
}

unsigned reported(uint32_t state, uint32_t reason = UINT32_MAX, const std::string& why = {}, uint32_t part = KILN_VFX_SOLID_LOOK) {
    std::lock_guard<std::mutex> lk(report_mu);
    unsigned n = 0;
    for (const auto& r : solid_reports)
        n += r.part == part && r.state == state && (reason == UINT32_MAX || r.reason == reason) && r.why.find(why) != std::string::npos;
    return n;
}
unsigned cut_reported(uint32_t state, const std::string& why = {}) {
    return reported(state, state == KILN_VFX_SOLID_OFF ? static_cast<uint32_t>(KILN_CAP_REASON_FAULTED) : UINT32_MAX, why, KILN_VFX_SOLID_CUT);
}

// ---- Fake kiln.internal.vfx.solid & kiln.internal.vfx.subsurface ----
KilnResult KILN_CALL v_solid_status(KilnVfxSolidStatus* out) {
    ++status_calls;
    if (!out || out->size < sizeof *out) return KILN_ERR_INVALID_ARGUMENT;
    out->cases = solid_bytes ? 2 : 0;
    out->hooks = solid_bytes ? 1 : 0;
    out->bytes = solid_bytes;
    out->cuts = cut_bytes ? 1 : 0;
    out->cut_bytes = cut_bytes;
    out->cut_hash = cut_bytes ? cut_hash : 0;
    return KILN_OK;
}

std::vector<uint32_t> grafted_of(const std::vector<uint32_t>& base, uint32_t salt_hooks) {
    const uint32_t prev = last_code(base.data(), base.size());
    Code next = solid_only;
    if (prev == glow) next = glow_solid;
    else if (prev == mark) next = mark_solid;
    else if (prev == glow_mark) next = all3;
    std::vector<uint32_t> out = base;
    out.push_back((salt_hooks << 8) | next);
    return out;
}

KilnResult KILN_CALL v_solid_graft(const uint32_t* fs, size_t words, uint32_t* out, size_t cap, size_t* out_words, uint32_t* part, uint32_t* pass, char* why,
                                    size_t why_cap) {
    ++graft_calls;
    *out_words = 0;
    *part = KILN_VFX_SOLID_LOOK;
    *pass = 0;
    if (why && why_cap) std::snprintf(why, why_cap, "%s", graft_why.c_str());
    if (const uint32_t code = last_code(fs, words); code >= depth_fs && code <= shadow_ms) {
        if (!cut_bytes) return KILN_ERR_NOT_FOUND;
        *part = KILN_VFX_SOLID_CUT;
        *pass = code == depth_fs ? KILN_VFX_SOLID_DEPTH : code == shadow_fs ? KILN_VFX_SOLID_SHADOW : KILN_VFX_SOLID_SHADOW_GEOMETRY;
        if (code == refused_cut) return refused_cut_rc;
        if (!out || cap < words + 1) return KILN_ERR_BUFFER_TOO_SMALL;
        std::memcpy(out, fs, words * 4);
        out[words] = code + kCut;
        *out_words = words + 1;
        return KILN_OK;
    }
    const uint32_t salt = spv_salt(fs, words);
    if (std::find(not_gbuffer_salts.begin(), not_gbuffer_salts.end(), salt) != not_gbuffer_salts.end())
        return KILN_ERR_NOT_FOUND;
    if (!solid_bytes) return KILN_ERR_UNAVAILABLE;
    if (graft_rc != KILN_OK) return graft_rc;
    const std::vector<uint32_t> in(fs, fs + words);
    const std::vector<uint32_t> g = grafted_of(in, hooks_salt);
    *out_words = g.size();
    if (too_small_once) {
        too_small_once = false;
        *out_words = cap + 9;
        return KILN_ERR_BUFFER_TOO_SMALL;
    }
    if (!out || cap < g.size()) return KILN_ERR_BUFFER_TOO_SMALL;
    std::memcpy(out, g.data(), g.size() * 4);
    return KILN_OK;
}

void KILN_CALL v_solid_report(uint32_t part, uint32_t state, uint32_t reason, const char* why) {
    std::lock_guard<std::mutex> lk(report_mu);
    solid_reports.push_back({part, state, reason, why ? why : ""});
}

KilnVfxSolidInternalApi solid_table{{sizeof(solid_table), KILN_VFX_SOLID_INTERNAL_VERSION}, v_solid_status, v_solid_graft, v_solid_report};

uint32_t KILN_CALL skin_wanted() { return skin_demand; }
void KILN_CALL skin_outcome(uint32_t state, uint32_t, const char*) {
    uint32_t cur = skin_last.load();
    while (state > cur && !skin_last.compare_exchange_weak(cur, state)) {}
}
KilnVfxSubsurfaceInternalApi skin_table{{sizeof(skin_table), KILN_VFX_SUBSURFACE_INTERNAL_VERSION}, skin_wanted, skin_outcome};

const void* KILN_CALL service(KilnStr key, uint32_t v) {
    const std::string name(key.ptr, key.len);
    if (name == KILN_VFX_SOLID_INTERNAL_SERVICE && v == KILN_VFX_SOLID_INTERNAL_VERSION) return &solid_table;
    if (name == KILN_VFX_SUBSURFACE_INTERNAL_SERVICE && v == 1) return &skin_table;
    return nullptr;
}

KilnResult KILN_CALL path(int32_t k, char* dst, size_t cap, size_t* n) {
    ++paths;
    assert(k == KILN_PATH_STATE);
    const std::string s = root.string();
    *n = s.size();
    assert(*n < cap);
    std::memcpy(dst, s.data(), *n);
    return KILN_OK;
}

std::string solid_key_record(const std::vector<uint32_t>& orig, const std::vector<uint32_t>& grafted) {
    char b[96];
    std::snprintf(b, sizeof b, "%zu-%016llx-%016llx v%u", orig.size() * 4,
                  static_cast<unsigned long long>(shader_swap::fnv64(orig.data(), orig.size() * 4)),
                  static_cast<unsigned long long>(shader_swap::fnv64(grafted.data(), grafted.size() * 4)), solid::kGraftVersion);
    return b;
}

// The record of a shader that cuts names the start's cut, not the shader the driver got: one speaks for all of them.
std::string cut_key_record(const std::vector<uint32_t>& orig) {
    char b[96];
    std::snprintf(b, sizeof b, "%zu-%016llx-%016llx v%u cut\n", orig.size() * 4,
                  static_cast<unsigned long long>(shader_swap::fnv64(orig.data(), orig.size() * 4)), static_cast<unsigned long long>(cut_hash),
                  solid::kGraftVersion);
    return b;
}

std::string glow_key_record(const std::vector<uint32_t>& orig) {
    char b[96];
    std::snprintf(b, sizeof b, "%zu-%016llx v%u", orig.size() * 4,
                  static_cast<unsigned long long>(shader_swap::fnv64(orig.data(), orig.size() * 4)), mesh_glow::kPatchVersion);
    return b;
}

// ---- Fake Vulkan driver ----
bool denied(const std::vector<uint32_t>& list, uint32_t code) {
    return std::find(list.begin(), list.end(), code) != list.end();
}
uint32_t handle_code(VkShaderModule m) { return reinterpret_cast<uintptr_t>(m) & 255u; }
bool is_solid_code(uint32_t c) { return c == solid_only || c == glow_solid || c == mark_solid || c == all3 || (c >= cut_depth_fs && c <= cut_shadow_ms); }

VkResult fake_module(VkDevice, const VkShaderModuleCreateInfo* info, const VkAllocationCallbacks*, VkShaderModule* out) {
    const uint32_t code = last_code(info->pCode, info->codeSize / 4);
    modules.push_back(code);
    if (is_solid_code(code)) {
        if (threaded) all_modules.arrive_and_wait();
        assert(fs::exists(root / marker));
    }
    if (denied(deny_modules, code)) return refusal;
    *out = reinterpret_cast<VkShaderModule>((static_cast<uintptr_t>(++sequence) << 8) | code);
    return VK_SUCCESS;
}

VkResult fake_graphics(VkDevice, VkPipelineCache, uint32_t n, const VkGraphicsPipelineCreateInfo* infos,
                       const VkAllocationCallbacks*, VkPipeline* out) {
    if (n == 2 && (infos[0].flags & VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT)) {
        assert(handle_code(infos[0].pStages[0].module) == other);
        assert(!out[0] && !out[1]);
        return VK_ERROR_UNKNOWN;
    }
    // Each pipeline stands for itself: one with a denied shader fails, the others of the batch are made.
    bool ours = false;
    std::vector<uint32_t> codes;
    std::vector<bool> bad(n);
    for (uint32_t i = 0; i < n; ++i)
        for (uint32_t s = 0; s < infos[i].stageCount; ++s) {
            const uint32_t code = handle_code(infos[i].pStages[s].module);
            ours |= is_solid_code(code);
            if (denied(deny_pipes, code)) bad[i] = true;
            if (std::find(codes.begin(), codes.end(), code) == codes.end()) codes.push_back(code);
        }
    pipes.insert(pipes.end(), codes.begin(), codes.end());
    if (ours) {
        if (threaded) all_pipelines.arrive_and_wait();
        if (expect_marker) assert(fs::exists(root / marker));
        else assert(!fs::exists(root / marker));
        assert(!fs::exists(root / "subsurface-patch.trying"));
        assert(!fs::exists(root / "mesh-glow-patch.trying"));
        if (!threaded) marked = text(marker);
    }
    if (const auto failed = std::count(bad.begin(), bad.end(), true)) {
        for (uint32_t i = 0; i < n; ++i) {
            assert(!out[i]);
            if (failed == n ? n > 1 && !i && refusal == VK_ERROR_UNKNOWN : !bad[i]) out[i] = reinterpret_cast<VkPipeline>(0xd00d);
        }
        return refusal;
    }
    for (uint32_t i = 0; i < n; ++i) out[i] = reinterpret_cast<VkPipeline>(static_cast<uintptr_t>(i + 1));
    return VK_SUCCESS;
}

void fake_destroy_module(VkDevice, VkShaderModule m, const VkAllocationCallbacks*) { destroyed.push_back(handle_code(m)); }
void fake_destroy_pipeline(VkDevice, VkPipeline p, const VkAllocationCallbacks*) {
    assert(p == reinterpret_cast<VkPipeline>(0xd00d));
    ++partial;
}
PFN_vkVoidFunction fake_proc(VkDevice, const char* name) {
    if (!std::strcmp(name, "vkDestroyPipeline")) return reinterpret_cast<PFN_vkVoidFunction>(fake_destroy_pipeline);
    if (!std::strcmp(name, "vkDestroyShaderModule")) return reinterpret_cast<PFN_vkVoidFunction>(fake_destroy_module);
    return nullptr;
}
const MeshGlowReal kModels{fake_module, fake_graphics, fake_proc};

void start(bool call_ready = true) {
    mesh_glow_shader_start();
    skin::start();
    solid::start();
    paths = 0;
    if (call_ready) {
        skin::ready();
        solid::ready();
    }
}

VkShaderModule make(const std::vector<uint32_t>& spv, VkResult expected = VK_SUCCESS, const MeshGlowReal& real = kModels) {
    VkShaderModuleCreateInfo info{};
    info.codeSize = spv.size() * 4;
    info.pCode = spv.data();
    VkShaderModule m{};
    VkResult r = VK_SUCCESS;
    if (!mesh_glow_create_shader_module(real, device, &info, nullptr, &m, &r))
        r = real.create_shader_module(device, &info, nullptr, &m);
    assert(r == expected);
    return m;
}

void build(VkShaderModule m, VkResult expected = VK_SUCCESS, uint32_t count = 2) {
    std::vector<VkPipeline> out(count, reinterpret_cast<VkPipeline>(0xbad));
    VkPipelineShaderStageCreateInfo stage{};
    stage.module = m;
    std::vector<VkGraphicsPipelineCreateInfo> infos(count);
    for (auto& i : infos) {
        i.stageCount = 1;
        i.pStages = &stage;
    }
    const VkResult r = mesh_glow_create_graphics_pipelines(kModels, device, {}, count, infos.data(), nullptr, out.data());
    assert(stage.module == m);
    assert(r == expected);
    if (r == VK_SUCCESS)
        for (auto p : out) assert(p);
}

// One pipeline for each list of shaders, in one call.
void build_batch(const std::vector<std::vector<VkShaderModule>>& batch, VkResult expected = VK_SUCCESS) {
    std::vector<std::vector<VkPipelineShaderStageCreateInfo>> stages;
    std::vector<VkGraphicsPipelineCreateInfo> infos(batch.size());
    for (const auto& shaders : batch) {
        auto& list = stages.emplace_back(shaders.size());
        for (size_t s = 0; s < shaders.size(); ++s) list[s].module = shaders[s];
    }
    for (size_t i = 0; i < batch.size(); ++i) {
        infos[i].stageCount = static_cast<uint32_t>(stages[i].size());
        infos[i].pStages = stages[i].data();
    }
    std::vector<VkPipeline> out(batch.size(), reinterpret_cast<VkPipeline>(0xbad));
    const VkResult r = mesh_glow_create_graphics_pipelines(kModels, device, {}, static_cast<uint32_t>(infos.size()), infos.data(), nullptr, out.data());
    assert(r == expected);
    if (r == VK_SUCCESS)
        for (auto p : out) assert(p);
}

std::vector<uint32_t> depth_spv(uint32_t salt = 0) { return make_spv(fragment, true, true, salt, depth_fs); }
std::vector<uint32_t> shadow_fs_spv() { return make_spv(fragment, true, true, 0, shadow_fs); }
std::vector<uint32_t> shadow_vs_spv(uint32_t salt = 0) { return make_spv(vertex, true, true, salt, shadow_vs); }
std::vector<uint32_t> shadow_ms_spv() { return make_spv(mesh, true, true, 0, shadow_ms); }

// A start with a material that cuts, and the look alone in the G-buffer's shaders.
void start_cutting() {
    cut_bytes = 2048;
    glow_on = false;
    skin_demand = 0;
    start();
}

// Every pass that cuts, as the game makes them: a depth pipeline and a shadow pipeline.
void build_cut() { build_batch({{make(depth_spv())}, {make(shadow_vs_spv()), make(shadow_fs_spv())}}); }

void concurrent() {
    skin_demand = 1;
    start();
    threaded = true;
    const auto spv = make_spv();
    std::vector<std::thread> threads;
    for (unsigned i = 0; i < 7; ++i) threads.emplace_back([i, &spv] {
        sequence = 100 * i;
        const auto m = make(spv);
        assert(handle_code(m) == all3);
        build(m);
        mesh_glow_destroy_shader_module(device, m);
    });
    for (auto& t : threads) t.join();
    assert(graft_calls == 1 && reported(KILN_VFX_SOLID_GRAFTED) == 1 && reported(KILN_VFX_SOLID_RUNS) == 1);
    assert(mesh_glow_shader_offsets(nullptr, nullptr) && skin_last.load() == KILN_VFX_SUBSURFACE_PATCHED);
    assert(!fs::exists(root / marker));
}

// The driver takes the look and the shadow shader and refuses the depth shader, all at the same moment.
void concurrent_cut() {
    start_cutting();
    threaded = true;
    const auto look = make_spv(), depth = depth_spv(), shadow = shadow_vs_spv();
    std::vector<std::thread> threads;
    for (unsigned i = 0; i < 7; ++i) threads.emplace_back([&, i] {
        sequence = 100 * i;
        deny_pipes = {cut_depth_fs};
        const auto& spv = i < 3 ? look : i < 5 ? depth : shadow;
        const auto m = make(spv);
        assert(handle_code(m) == (i < 3 ? solid_only : i < 5 ? cut_depth_fs : cut_shadow_vs));
        build(m);
        if (i >= 3 && i < 5) assert((pipes == std::vector<uint32_t>{cut_depth_fs, depth_fs}));
        mesh_glow_destroy_shader_module(device, m);
    });
    for (auto& t : threads) t.join();
    assert(graft_calls == 3 && reported(KILN_VFX_SOLID_RUNS) == 1 && reported(KILN_VFX_SOLID_OFF) == 0);
    assert(cut_reported(KILN_VFX_SOLID_GRAFTED) == 1 && cut_reported(KILN_VFX_SOLID_OFF, "driver refused") == 1);
    assert(!solid::cuts() && handle_code(make(shadow)) == shadow_vs && handle_code(make(depth)) == depth_fs);
    assert(!fs::exists(root / marker) && text(disabled) == cut_key_record(depth));
}

struct Case { const char* name; void (*run)(); };
const Case cases[]{
    {"no-module", [] {
        solid_bytes = 0;
        const auto spv = make_spv();
        const auto g = grafted_of(spv, 1);
        std::ofstream(root / marker) << solid_key_record(spv, g) << "\n";
        start();
        assert(!status_calls);
        auto m = make(spv);
        assert(handle_code(m) == glow);
        build(m);
        assert(status_calls == 1 && !graft_calls && !paths && solid_reports.empty());
        assert(fs::exists(root / marker) && !fs::exists(root / disabled));  // untouched when no solid module
        solid_bytes = 4096;  // late build waits for next start
        assert(handle_code(make(make_spv(fragment, true, true, 1))) == glow);
        assert(!graft_calls);
    }},
    {"nothing-read", [] {
        glow_on = false;
        skin_demand = 0;
        solid_bytes = 0;
        start();
        VkShaderModuleCreateInfo info{};
        info.pCode = reinterpret_cast<const uint32_t*>(1);
        info.codeSize = 1024;
        VkShaderModule m{};
        VkResult r{};
        for (int i = 0; i < 64; ++i)
            assert(!mesh_glow_create_shader_module(kModels, device, &info, nullptr, &m, &r));
        assert(!glow_scans && !mark_scans && !graft_calls && status_calls == 1 && !paths && fs::is_empty(root));
    }},
    {"overlay-off", [] {
        g_overlay_mode = OverlayMode::drawing_off;
        g_overlay_reason = "KILN_UI_OVERLAY=0";
        start();
        assert(!solid::hooks());
        assert(handle_code(make(make_spv())) == model);
        assert(!status_calls && !graft_calls && !paths);
        assert(reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_POLICY, "overlay") == 1);
    }},
    {"json-off", [] {
        solid_json_on = false;
        start();
        assert(!solid::hooks());
        assert(handle_code(make(make_spv())) == glow);
        assert(!status_calls && !graft_calls && !paths);
        assert(reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_POLICY, "ui.solidSurfacePatch") == 1);
        assert(reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_POLICY, "ui.solidSurfacePatch", KILN_VFX_SOLID_CUT) == 1);
    }},
    {"env-off", [] {
        setenv("KILN_SOLID_SURFACE_PATCH", "0", 1);
        start();
        assert(!solid::hooks());
        assert(handle_code(make(make_spv())) == glow);
        assert(reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_POLICY, "KILN_SOLID_SURFACE_PATCH=0") == 1);
    }},
    {"env-on", [] {
        solid_json_on = false;
        setenv("KILN_SOLID_SURFACE_PATCH", "1", 1);
        start();
        assert(solid::hooks());
        assert(handle_code(make(make_spv())) == glow_solid);
        assert(graft_calls == 1);
    }},
    {"old-table", [] {
        solid_table.header.size--;
        start();
        assert(handle_code(make(make_spv())) == glow && !status_calls && !graft_calls && log_lines >= 1);
    }},
    {"early", [] {
        start(false);
        assert(handle_code(make(make_spv())) == glow);
        solid::ready();
        assert(reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "before Kiln's solid surface shaders were ready") == 1);
        assert(handle_code(make(make_spv(fragment, true, true, 2))) == glow && !graft_calls);
    }},
    {"success-alone", [] {
        glow_on = false;
        skin_demand = 0;
        start();
        // non-candidates (another vertex shader, missing stride 244) bypass solid completely
        assert(handle_code(make(make_spv(vertex, true, true, 0, other))) == other);
        assert(handle_code(make(make_spv(fragment, false, true, 0, other))) == other);
        assert(!graft_calls);
        const auto spv = make_spv();
        auto m = make(spv);
        assert(handle_code(m) == solid_only && graft_calls == 1);
        assert(reported(KILN_VFX_SOLID_GRAFTED) == 1 && reported(KILN_VFX_SOLID_RUNS) == 0);
        build(m);
        assert(reported(KILN_VFX_SOLID_RUNS) == 1 && !fs::exists(root / marker) && !fs::exists(root / disabled));
        assert(!mesh_glow_shaders_patched() && !mesh_glow_shader_offsets(nullptr, nullptr));
        // second copy of same shader uses cache
        auto m2 = make(spv);
        assert(handle_code(m2) == solid_only && graft_calls == 1);
        build(m2);
        assert(reported(KILN_VFX_SOLID_RUNS) == 1);
        // destroy & device_gone forget live handles cleanly
        mesh_glow_destroy_shader_module(device, m);
        mesh_glow_device_gone(device);
        VkPipelineShaderStageCreateInfo st{};
        st.module = m2;
        VkGraphicsPipelineCreateInfo ci{};
        ci.stageCount = 1;
        ci.pStages = &st;
        VkPipeline p{};
        deny_pipes.clear();
        expect_marker = false;  // after device_gone, hook no longer wraps m2 with marker
        assert(mesh_glow_create_graphics_pipelines(kModels, device, {}, 1, &ci, nullptr, &p) == VK_SUCCESS);
    }},
    {"success-all-three", [] {
        skin_demand = 1;
        start();
        const auto spv = make_spv();
        auto m = make(spv);
        assert(handle_code(m) == all3 && graft_calls == 1);
        assert(reported(KILN_VFX_SOLID_GRAFTED) == 1 && skin_last.load() == KILN_VFX_SUBSURFACE_PATCHED);
        build(m);
        assert(reported(KILN_VFX_SOLID_RUNS) == 1 && mesh_glow_shader_offsets(nullptr, nullptr));
        assert(!fs::exists(root / marker) && !fs::exists(root / disabled));
    }},
    {"buffer-grows", [] {
        too_small_once = true;
        start();
        assert(handle_code(make(make_spv())) == glow_solid && graft_calls == 2);
    }},
    {"not-gbuffer", [] {
        not_gbuffer_salts = {7};
        start();
        const auto spv = make_spv(fragment, true, true, 7);
        assert(handle_code(make(spv)) == glow);
        assert(handle_code(make(spv)) == glow);
        assert(graft_calls == 1 && solid_reports.empty() && !fs::exists(root / disabled));
    }},
    {"graft-refused", [] {
        skin_demand = 1;
        graft_rc = KILN_ERR_INVALID_ARGUMENT;
        graft_why = "material.flags reads reserved solid tag bits";
        start();
        const auto spv = make_spv();
        auto m = make(spv);
        // inner layers (glow + mark) survive intact!
        assert(handle_code(m) == glow_mark);
        build(m);
        assert(mesh_glow_shader_offsets(nullptr, nullptr) && skin_last.load() == KILN_VFX_SUBSURFACE_PATCHED);
        assert(reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "reserved solid tag bits") == 1);
        assert(!fs::exists(root / disabled));  // structural refusal never writes .off
    }},
    {"mesh-glow-off-does-not-block-solid", [] {
        const auto spv = make_spv();
        std::ofstream(root / "mesh-glow-patch.off") << glow_key_record(spv) << "\n";
        start();
        auto m = make(spv);
        assert(handle_code(m) == solid_only && !mesh_glow_shaders_patched());
        build(m);
        assert(reported(KILN_VFX_SOLID_RUNS) == 1 && !mesh_glow_shaders_patched());
    }},
    {"mesh-glow-off-leaves-the-mark-out", [] {
        skin_demand = 1;
        const auto spv = make_spv();
        std::ofstream(root / "mesh-glow-patch.off") << glow_key_record(spv) << "\n";
        start();
        auto m = make(spv);
        assert(handle_code(m) == solid_only && !mesh_glow_shaders_patched());
        build(m);
        assert(reported(KILN_VFX_SOLID_RUNS) == 1 && skin_last.load() != KILN_VFX_SUBSURFACE_PATCHED);
    }},
    {"solid-module-refused-falls-to-mark-glow", [] {
        skin_demand = 1;
        deny_modules = {all3};
        start();
        const auto spv = make_spv();
        auto m = make(spv);
        assert(handle_code(m) == glow_mark);
        assert((modules == std::vector<uint32_t>{all3, glow_mark}));
        build(m);
        assert(mesh_glow_shader_offsets(nullptr, nullptr) && skin_last.load() == KILN_VFX_SUBSURFACE_PATCHED);
        assert(!text(disabled).empty() && !fs::exists(root / "subsurface-patch.off") && !fs::exists(root / "mesh-glow-patch.off"));
        assert(reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "driver refused") == 1);
    }},
    {"solid-and-mark-modules-refused-falls-to-glow", [] {
        skin_demand = 1;
        deny_modules = {all3, glow_mark};
        start();
        auto m = make(make_spv());
        assert(handle_code(m) == glow);
        assert((modules == std::vector<uint32_t>{all3, glow_mark, glow}));
        build(m);
        assert(mesh_glow_shader_offsets(nullptr, nullptr));
        assert(fs::exists(root / disabled) && fs::exists(root / "subsurface-patch.off") && !fs::exists(root / "mesh-glow-patch.off"));
    }},
    {"all-three-modules-refused-falls-to-stock", [] {
        skin_demand = 1;
        deny_modules = {all3, glow_mark, glow};
        start();
        auto m = make(make_spv());
        assert(handle_code(m) == model);
        assert((modules == std::vector<uint32_t>{all3, glow_mark, glow, model}));
        assert(fs::exists(root / disabled) && fs::exists(root / "subsurface-patch.off") && fs::exists(root / "mesh-glow-patch.off"));
    }},
    {"solid-only-module-refused-falls-to-stock", [] {
        glow_on = false;
        skin_demand = 0;
        deny_modules = {solid_only};
        start();
        auto m = make(make_spv());
        assert(handle_code(m) == model);
        assert((modules == std::vector<uint32_t>{solid_only, model}));
        assert(fs::exists(root / disabled) && reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED) == 1);
    }},
    {"solid-pipeline-refused-falls-to-mark-glow", [] {
        skin_demand = 1;
        deny_pipes = {all3};
        start();
        const auto spv = make_spv();
        auto m = make(spv);
        assert(handle_code(m) == all3);
        build(m);
        assert((pipes == std::vector<uint32_t>{all3, glow_mark}) && partial == 1);
        assert((destroyed == std::vector<uint32_t>{glow_mark}));
        assert(mesh_glow_shader_offsets(nullptr, nullptr) && skin_last.load() == KILN_VFX_SUBSURFACE_PATCHED);
        assert(fs::exists(root / disabled) && !fs::exists(root / "subsurface-patch.off") && !fs::exists(root / "mesh-glow-patch.off"));
        assert(reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED) == 1 && reported(KILN_VFX_SOLID_RUNS) == 0);
        // next build with same handle or new module skips solid directly
        build(m);
        assert(pipes.back() == glow_mark && handle_code(make(spv)) == glow_mark);
    }},
    {"all-three-pipelines-refused-cascades-to-stock", [] {
        skin_demand = 1;
        deny_pipes = {all3, glow_mark, glow};
        start();
        auto m = make(make_spv());
        build(m);
        assert((pipes == std::vector<uint32_t>{all3, glow_mark, glow, model}) && partial == 3);
        assert(!mesh_glow_shaders_patched());
        assert(fs::exists(root / disabled) && fs::exists(root / "subsurface-patch.off") && fs::exists(root / "mesh-glow-patch.off"));
    }},
    {"solid-and-mark-pipelines-refused-keep-the-glow", [] {
        skin_demand = 1;
        deny_pipes = {all3, glow_mark};
        start();
        auto m = make(make_spv());
        build(m);
        assert((pipes == std::vector<uint32_t>{all3, glow_mark, glow}) && partial == 2);
        // the game makes more pipelines of the same module: they keep the glow too
        build(m);
        assert(pipes.back() == glow && mesh_glow_shader_offsets(nullptr, nullptr));
        assert(!fs::exists(root / "mesh-glow-patch.off"));
    }},
    {"solid-only-pipeline-refused-falls-to-stock", [] {
        glow_on = false;
        skin_demand = 0;
        deny_pipes = {solid_only};
        start();
        auto m = make(make_spv());
        build(m);
        assert((pipes == std::vector<uint32_t>{solid_only, model}) && partial == 1);
        assert(fs::exists(root / disabled) && reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED) == 1);
    }},
    {"other-hooks-retried", [] {
        glow_on = false;
        const auto spv = make_spv();
        std::ofstream(root / disabled) << solid_key_record(spv, grafted_of(spv, 1)) << "\n";
        hooks_salt = 1;
        start();
        assert(handle_code(make(spv)) == model);
        assert(reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "solid-surface-patch.off") == 1);
    }},
    {"other-hooks-succeed", [] {
        glow_on = false;
        const auto spv = make_spv();
        std::ofstream(root / disabled) << solid_key_record(spv, grafted_of(spv, 1)) << "\n";
        hooks_salt = 2;  // different mod hook set -> different grafted hash -> retried!
        start();
        auto m = make(spv);
        assert(handle_code(m) == solid_only);
        build(m);
        assert(reported(KILN_VFX_SOLID_RUNS) == 1 && reported(KILN_VFX_SOLID_OFF) == 0);
    }},
    {"crash-marker-transfers-to-off", [] {
        glow_on = false;
        const auto spv = make_spv();
        const auto g1 = grafted_of(spv, 1);
        const solid::Shader s1{spv.size() * 4, shader_swap::fnv64(spv.data(), spv.size() * 4),
                               shader_swap::fnv64(g1.data(), g1.size() * 4)};
        const auto child = fork();
        assert(child >= 0);
        if (!child) {
            start();
            assert(solid::wanted());
            solid::Attempt crash(s1);
            _exit(crash ? 0 : 1);  // exit without destructor -> marker left on disk
        }
        int st = 0;
        assert(waitpid(child, &st, 0) == child && st == 0);
        assert(text(marker) == solid_key_record(spv, g1) + "\n");
        // Next start moves .trying to .off and skips hooks_salt=1
        start();
        assert(handle_code(make(spv)) == model);
        assert(!fs::exists(root / marker) && text(disabled) == solid_key_record(spv, g1) + "\n");
        assert(reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "solid-surface-patch.off") == 1);
    }},
    {"unreadable-off", [] {
        fs::create_directory(root / disabled);
        start();
        assert(handle_code(make(make_spv())) == glow && !graft_calls);
        assert(reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED) == 1);
    }},
    {"crash-record-not-transferred", [] {
        const auto spv = make_spv();
        std::ofstream(root / marker) << solid_key_record(spv, grafted_of(spv, 1)) << "\n";
        fs::create_directory(root / disabled);
        start();
        assert(handle_code(make(spv)) == glow && !graft_calls);
        assert(fs::exists(root / marker));  // preserved when .off cannot be written
        assert(reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED) == 1);
    }},
    {"unreadable-trying-at-start", [] {
        start();
        fs::create_directory(root / marker);
        auto m = make(make_spv());
        assert(handle_code(m) == glow);
        assert(reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "could not be read or updated") == 1);
        assert(!fs::exists(root / disabled));
    }},
    {"unwritable-trying-at-module", [] {
        start();
        // First shader passes load_files(); second distinct shader encounters unwritable .trying in Attempt::Attempt.
        assert(handle_code(make(make_spv(fragment, true, true, 1))) == glow_solid);
        fs::create_directory(root / marker);
        assert(handle_code(make(make_spv(fragment, true, true, 2))) == glow);
        assert(reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "cannot be written") == 1);
        assert(!fs::exists(root / disabled));
    }},
    {"trying-lost-before-pipeline", [] {
        start();
        auto m = make(make_spv());
        assert(handle_code(m) == glow_solid);
        fs::create_directory(root / marker);
        build(m);
        assert((pipes == std::vector<uint32_t>{glow}));
        assert(reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "cannot be written") == 1);
    }},
    {"device-lost", [] {
        refusal = VK_ERROR_DEVICE_LOST;
        deny_modules = {glow_solid};
        start();
        make(make_spv(), VK_ERROR_DEVICE_LOST);
        deny_modules.clear();
        deny_pipes = {glow_solid};
        auto m = make(make_spv());
        build(m, VK_ERROR_DEVICE_LOST);
        assert(!fs::exists(root / disabled) && reported(KILN_VFX_SOLID_OFF) == 0);
    }},
    {"compile-required", [] {
        refusal = VK_PIPELINE_COMPILE_REQUIRED;
        deny_pipes = {glow_solid};
        start();
        auto m = make(make_spv());
        build(m, VK_PIPELINE_COMPILE_REQUIRED);
        assert(reported(KILN_VFX_SOLID_RUNS) == 0 && reported(KILN_VFX_SOLID_OFF) == 0 && !fs::exists(root / disabled));
        deny_pipes.clear();
        build(m);
        assert(reported(KILN_VFX_SOLID_RUNS) == 1);
    }},
    {"early-return-unattempted", [] {
        start();
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].module = make(make_spv(vertex, false, false, 0, other));
        stages[1].module = make(make_spv());
        assert(handle_code(stages[1].module) == glow_solid);
        VkGraphicsPipelineCreateInfo infos[2]{};
        infos[0].flags = VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT;
        for (unsigned i = 0; i < 2; ++i) {
            infos[i].stageCount = 1;
            infos[i].pStages = &stages[i];
        }
        VkPipeline out[2]{};
        assert(mesh_glow_create_graphics_pipelines(kModels, device, {}, 2, infos, nullptr, out) == VK_ERROR_UNKNOWN);
        assert(!fs::exists(root / disabled) && !fs::exists(root / "mesh-glow-patch.off"));
        assert(reported(KILN_VFX_SOLID_OFF) == 0);
        build(stages[1].module);
        assert(pipes.back() == glow_solid && reported(KILN_VFX_SOLID_RUNS) == 1);
    }},
    {"incomplete-hooks-and-missing-gdpa", [] {
        start();
        MeshGlowReal no_gdpa = kModels;
        no_gdpa.gdpa = nullptr;
        assert(handle_code(make(make_spv(), VK_SUCCESS, no_gdpa)) == glow);
        assert(reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "unavailable") == 1 && !fs::exists(root / disabled));
        solid::incomplete_hooks();
        assert(handle_code(make(make_spv(fragment, true, true, 5))) == glow);
    }},
    {"watch-600-presents", [] {
        start();
        for (int i = 0; i < 599; ++i) solid::after_present();
        const unsigned before = log_lines.load();
        solid::after_present();
        assert(log_lines.load() == before + 1 && !solid::watch.load() && solid_reports.empty());
        for (int i = 0; i < 100; ++i) solid::after_present();
        assert(log_lines.load() == before + 1);
    }},
    // ---- what solid materials cut, in the depth and shadow passes (since 1.1.1) ----
    {"nothing-cuts", [] {
        glow_on = false;
        start();
        // no vertex or mesh shader is looked at, and a fragment shader of the two passes stays the game's
        assert(handle_code(make(shadow_vs_spv())) == shadow_vs && handle_code(make(shadow_ms_spv())) == shadow_ms);
        assert(!graft_calls && !solid::cuts());
        assert(handle_code(make(depth_spv())) == depth_fs && graft_calls == 1);
        assert(handle_code(make(make_spv())) == solid_only);
        assert(cut_reported(KILN_VFX_SOLID_GRAFTED) == 0 && cut_reported(KILN_VFX_SOLID_OFF) == 0);
    }},
    {"cut-runs", [] {
        start_cutting();
        const auto depth = make(depth_spv());
        assert(handle_code(depth) == cut_depth_fs && cut_reported(KILN_VFX_SOLID_GRAFTED) == 1 && cut_reported(KILN_VFX_SOLID_RUNS) == 0);
        build(depth);
        assert(marked == cut_key_record(depth_spv()));
        assert(cut_reported(KILN_VFX_SOLID_RUNS) == 0);  // a hole needs its shadow
        const auto vs = make(shadow_vs_spv()), fs = make(shadow_fs_spv()), ms = make(shadow_ms_spv());
        assert(handle_code(vs) == cut_shadow_vs && handle_code(fs) == cut_shadow_fs && handle_code(ms) == cut_shadow_ms);
        build_batch({{vs, fs}});
        assert(marked == cut_key_record(shadow_vs_spv()) + cut_key_record(shadow_fs_spv()));  // a crash is put down to both of them
        build_batch({{ms, fs}});
        assert((pipes == std::vector<uint32_t>{cut_depth_fs, cut_shadow_vs, cut_shadow_fs, cut_shadow_ms, cut_shadow_fs}));
        assert(cut_reported(KILN_VFX_SOLID_RUNS) == 1 && !fs::exists(root / marker) && !fs::exists(root / disabled));
        assert(reported(KILN_VFX_SOLID_GRAFTED) == 0 && reported(KILN_VFX_SOLID_RUNS) == 0 && !mesh_glow_shaders_patched());
        // a vertex shader without the two tables isn't one of them
        assert(handle_code(make(make_spv(vertex, false, true, 0, other))) == other && graft_calls == 4);
    }},
    {"cut-beside-glow-and-look", [] {
        cut_bytes = 2048;
        skin_demand = 1;
        start();
        const auto look = make(make_spv()), depth = make(depth_spv());
        assert(handle_code(look) == all3 && handle_code(depth) == cut_depth_fs);
        build_batch({{look}, {depth}});
        assert((pipes == std::vector<uint32_t>{all3, cut_depth_fs}) && mesh_glow_shaders_patched() == 1);
        build_batch({{make(shadow_ms_spv()), make(shadow_fs_spv())}});
        assert(reported(KILN_VFX_SOLID_RUNS) == 1 && cut_reported(KILN_VFX_SOLID_RUNS) == 1);
    }},
    {"cut-graft-refused", [] {
        refused_cut = shadow_vs;
        graft_why = "its inputs aren't the ones it had";
        start_cutting();
        const auto depth = make(depth_spv());
        assert(handle_code(depth) == cut_depth_fs);
        assert(handle_code(make(shadow_vs_spv())) == shadow_vs);
        assert(cut_reported(KILN_VFX_SOLID_OFF, "its inputs aren't the ones it had") == 1 && !solid::cuts());
        // the shader made before it goes back to the game's own, those after it aren't touched
        build(depth);
        assert((pipes == std::vector<uint32_t>{depth_fs}) && cut_reported(KILN_VFX_SOLID_RUNS) == 0);
        const unsigned asked = graft_calls;
        assert(handle_code(make(shadow_ms_spv())) == shadow_ms && graft_calls == asked);
        assert(handle_code(make(shadow_fs_spv())) == shadow_fs && handle_code(make(depth_spv(1))) == depth_fs);
        assert(cut_reported(KILN_VFX_SOLID_OFF) == 1 && cut_reported(KILN_VFX_SOLID_OFF, "after others") == 0);
        assert(text(disabled) == cut_key_record(shadow_vs_spv()));  // the next start knows it before the first of them is made
        // the look goes on
        const auto look = make(make_spv());
        assert(handle_code(look) == solid_only);
        build(look);
        assert(reported(KILN_VFX_SOLID_RUNS) == 1 && reported(KILN_VFX_SOLID_OFF) == 0);
    }},
    {"cut-graft-refused-after-others-run", [] {
        refused_cut = shadow_fs;
        start_cutting();
        build(make(depth_spv()));
        assert(pipes.back() == cut_depth_fs && handle_code(make(shadow_fs_spv())) == shadow_fs);
        assert(cut_reported(KILN_VFX_SOLID_OFF, "after others were made with the cut") == 1 && cut_reported(KILN_VFX_SOLID_RUNS) == 0);
    }},
    {"cut-graft-failed-is-not-remembered", [] {
        refused_cut = shadow_vs;
        refused_cut_rc = KILN_ERR_INTERNAL;  // no memory: nothing the shader can do about
        start_cutting();
        assert(handle_code(make(shadow_vs_spv())) == shadow_vs && cut_reported(KILN_VFX_SOLID_OFF) == 1 && !fs::exists(root / disabled));
    }},
    {"cut-refused-before", [] {
        std::ofstream(root / disabled) << cut_key_record(shadow_vs_spv());
        start_cutting();
        assert(handle_code(make(depth_spv())) == depth_fs && handle_code(make(shadow_vs_spv())) == shadow_vs && !solid::cuts());
        assert(cut_reported(KILN_VFX_SOLID_OFF, "refused with these cuts before") == 1);
        build(make(make_spv()));
        assert(pipes.back() == solid_only && reported(KILN_VFX_SOLID_RUNS) == 1);
    }},
    {"cut-shader-unknown", [] {
        start_cutting();
        build(make(make_spv()));
        build(make(depth_spv()));
        build(make(shadow_fs_spv()));  // the shadow's vertex shader is another one in this version of the game
        assert(solid::watch.load() && cut_reported(KILN_VFX_SOLID_RUNS) == 0);
        const unsigned before = log_lines;
        for (int i = 0; i < 7199; ++i) solid::after_present();
        assert(log_lines == before);
        for (int i = 0; i < 100; ++i) solid::after_present();
        assert(log_lines == before + 1 && !solid::watch.load() && solid::cuts() && cut_reported(KILN_VFX_SOLID_OFF) == 0);
    }},
    {"cut-shaders-all-known", [] {
        start_cutting();
        build(make(make_spv()));
        build_cut();
        const unsigned before = log_lines;
        for (int i = 0; i < 7300; ++i) solid::after_present();
        assert(log_lines == before && !solid::watch.load());
    }},
    {"look-graft-refused-keeps-the-cut", [] {
        graft_rc = KILN_ERR_INVALID_ARGUMENT;
        start_cutting();
        assert(handle_code(make(make_spv())) == model && reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED) == 1);
        build_cut();
        assert((pipes == std::vector<uint32_t>{cut_depth_fs, cut_shadow_vs, cut_shadow_fs}));
        assert(cut_reported(KILN_VFX_SOLID_RUNS) == 1 && cut_reported(KILN_VFX_SOLID_OFF) == 0);
    }},
    {"cut-module-refused", [] {
        deny_modules = {cut_shadow_fs};
        start_cutting();
        const auto vs = make(shadow_vs_spv()), fs = make(shadow_fs_spv());
        assert(handle_code(vs) == cut_shadow_vs && handle_code(fs) == shadow_fs);
        assert((modules == std::vector<uint32_t>{cut_shadow_vs, cut_shadow_fs, shadow_fs}));
        assert(text(disabled) == cut_key_record(shadow_fs_spv()) && !fs::exists(root / marker));
        assert(cut_reported(KILN_VFX_SOLID_OFF, "driver refused the grafted depth or shadow shader") == 1);
        build_batch({{vs, fs}});
        assert((pipes == std::vector<uint32_t>{shadow_vs, shadow_fs}));  // no hole in a shadow alone
        assert(handle_code(make(depth_spv())) == depth_fs && handle_code(make(make_spv())) == solid_only);
        assert(cut_reported(KILN_VFX_SOLID_OFF) == 1 && reported(KILN_VFX_SOLID_OFF) == 0);
    }},
    {"cut-pipeline-refused", [] {
        deny_pipes = {cut_shadow_vs};
        start_cutting();
        const auto vs = make(shadow_vs_spv()), fs = make(shadow_fs_spv());
        const unsigned before = log_lines;
        build_batch({{vs, fs}});
        assert((pipes == std::vector<uint32_t>{cut_shadow_vs, cut_shadow_fs, shadow_vs, shadow_fs}) && !partial);
        // told once for the pipeline's two shaders, with one record that speaks for the start's cut
        assert(cut_reported(KILN_VFX_SOLID_OFF, "driver refused") == 1 && log_lines == before + 1);
        assert(text(disabled) == cut_key_record(shadow_vs_spv()) && !fs::exists(root / marker));
        build_batch({{vs, fs}});
        assert(pipes.back() == shadow_fs && pipes.size() == 6 && log_lines == before + 1);
    }},
    {"mixed-batch-refused-cut-keeps-the-look", [] {
        deny_pipes = {cut_shadow_fs};
        start_cutting();
        const auto look = make(make_spv()), vs = make(shadow_vs_spv()), fs = make(shadow_fs_spv()), depth = make(depth_spv());
        build_batch({{look}, {vs, fs}, {depth}});
        assert((pipes == std::vector<uint32_t>{solid_only, cut_shadow_vs, cut_shadow_fs, cut_depth_fs, solid_only, shadow_vs, shadow_fs, depth_fs}));
        assert(partial == 2);  // the two pipelines the driver had made
        assert(reported(KILN_VFX_SOLID_RUNS) == 1 && reported(KILN_VFX_SOLID_OFF) == 0 && cut_reported(KILN_VFX_SOLID_OFF) == 1);
        assert(text(disabled) == cut_key_record(shadow_vs_spv()));
    }},
    {"mixed-batch-refused-look-keeps-the-cut", [] {
        deny_pipes = {solid_only};
        start_cutting();
        const auto look = make(make_spv()), vs = make(shadow_vs_spv()), fs = make(shadow_fs_spv());
        build_batch({{look}, {vs, fs}});
        assert((pipes == std::vector<uint32_t>{solid_only, cut_shadow_vs, cut_shadow_fs, model, cut_shadow_vs, cut_shadow_fs}) && partial == 1);
        assert(reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED) == 1 && cut_reported(KILN_VFX_SOLID_OFF) == 0);
        const auto depth = make(depth_spv());
        assert(solid::cuts() && handle_code(depth) == cut_depth_fs);
        build(depth);
        assert(cut_reported(KILN_VFX_SOLID_RUNS) == 1);
    }},
    {"cut-crash-turns-all-of-them-off", [] {
        const auto vs = shadow_vs_spv();
        const auto child = fork();
        assert(child >= 0);
        if (!child) {
            start_cutting();
            assert(solid::wanted() && solid::cuts());
            solid::Attempt crash(solid::Shader{vs.size() * 4, shader_swap::fnv64(vs.data(), vs.size() * 4), cut_hash, solid::Part::cut});
            _exit(crash ? 0 : 1);
        }
        int st = 0;
        assert(waitpid(child, &st, 0) == child && st == 0);
        assert(text(marker) == cut_key_record(vs));
        start_cutting();
        // not only the shader that was being compiled: none of them is looked at any more
        assert(handle_code(make(depth_spv())) == depth_fs);
        assert(!fs::exists(root / marker) && text(disabled) == cut_key_record(vs) && !solid::cuts());
        assert(cut_reported(KILN_VFX_SOLID_OFF, "solid-surface-patch.off") == 1);
        const unsigned asked = graft_calls;
        assert(handle_code(make(vs)) == shadow_vs && handle_code(make(shadow_ms_spv())) == shadow_ms && graft_calls == asked);
        const auto look = make(make_spv());
        assert(handle_code(look) == solid_only);
        build(look);
        assert(reported(KILN_VFX_SOLID_RUNS) == 1 && reported(KILN_VFX_SOLID_OFF) == 0 && cut_reported(KILN_VFX_SOLID_OFF) == 1);
    }},
    {"crash-with-both-is-the-cuts", [] {
        // seven threads compile at once: the marker names shaders of both parts
        const auto vs = shadow_vs_spv(), look = make_spv(), other_look = make_spv(fragment, true, true, 3);
        const std::string looks = solid_key_record(look, grafted_of(look, hooks_salt)) + "\n";
        std::ofstream(root / disabled) << solid_key_record(other_look, grafted_of(other_look, hooks_salt)) << "\n";
        const std::string before = text(disabled);
        std::ofstream(root / marker) << looks << cut_key_record(vs);
        start_cutting();
        const auto m = make(look);
        assert(handle_code(m) == solid_only && !fs::exists(root / marker) && text(disabled) == before + cut_key_record(vs));
        build(m);
        assert(reported(KILN_VFX_SOLID_RUNS) == 1 && reported(KILN_VFX_SOLID_OFF) == 0);
        assert(!solid::cuts() && cut_reported(KILN_VFX_SOLID_OFF, "solid-surface-patch.off") == 1);
    }},
    {"another-cut-is-tried-again", [] {
        std::ofstream(root / disabled) << cut_key_record(depth_spv());
        cut_hash = 0xc072;  // another mod, another shader, or another version of the graft
        start_cutting();
        build_cut();
        assert(pipes.front() == cut_depth_fs && cut_reported(KILN_VFX_SOLID_RUNS) == 1 && cut_reported(KILN_VFX_SOLID_OFF) == 0);
    }},
    {"cut-marker-unwritable", [] {
        start_cutting();
        const auto depth = make(depth_spv());
        assert(handle_code(depth) == cut_depth_fs);
        fs::create_directory(root / marker);
        build(depth);
        assert((pipes == std::vector<uint32_t>{depth_fs}) && !solid::cuts() && !fs::exists(root / disabled));
        assert(cut_reported(KILN_VFX_SOLID_OFF, "cannot be written") == 1 && reported(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "cannot be written") == 1);
    }},
    {"cut-without-a-way-back", [] {
        start_cutting();
        MeshGlowReal no_gdpa = kModels;
        no_gdpa.gdpa = nullptr;
        assert(handle_code(make(depth_spv(), VK_SUCCESS, no_gdpa)) == depth_fs);
        assert(cut_reported(KILN_VFX_SOLID_OFF, "unavailable") == 1 && reported(KILN_VFX_SOLID_OFF) == 0 && !solid::cuts());
    }},
    {"concurrent", concurrent},
    {"concurrent-cut", concurrent_cut},
};

}  // namespace

namespace kui {
const KilnApi* g_api = nullptr;
bool vk_install() { return true; }
uint64_t vk_presents() { return 0; }
void logf(int, const char* fmt, ...) {
    if (std::strstr(fmt, "solid surface patch")) ++log_lines;
}
bool chat_kiln_json_option(const char* key, bool fallback) {
    if (!std::strcmp(key, "meshGlowPatch")) return glow_on;
    if (!std::strcmp(key, "solidSurfacePatch")) return solid_json_on;
    return fallback;
}
int chat_env_switch(const char* name) {
    const auto* env = std::getenv(name);
    return !env ? -1 : std::strcmp(env, "1") == 0 ? 1 : std::strcmp(env, "0") == 0 ? 0 : -1;
}
namespace mesh_glow {
bool candidate(const uint32_t* w, size_t n) { ++glow_scans; return last_code(w, n) == model; }
Verdict patch(const uint32_t* w, size_t n, std::vector<uint32_t>* out, Info* info) {
    if (reject_glow) return Verdict::refused;
    info->member3_offset = 40;
    info->member4_offset = 44;
    out->assign(w, w + n);
    out->push_back(glow);
    return Verdict::patched;
}
}  // namespace mesh_glow
namespace subsurface {
bool lighting_candidate(const uint32_t*, size_t) { return false; }
bool mark_candidate(const uint32_t* w, size_t n) { ++mark_scans; return last_code(w, n) == model; }
Verdict patch_lighting(const uint32_t*, size_t, std::vector<uint32_t>*, Info*) { return Verdict::not_candidate; }
Verdict patch_mark(const uint32_t* w, size_t n, std::vector<uint32_t>* out, Info*) {
    if (reject_mark) return Verdict::refused;
    out->assign(w, w + n);
    out->push_back(last_code(w, n) == glow ? glow_mark : mark);
    return Verdict::patched;
}
}  // namespace subsurface
}  // namespace kui

int main(int argc, char** argv) {
    assert(argc >= 2);
    KilnApi api{};
    api.path = path;
    api.service = service;
    g_api = &api;
    unsetenv("KILN_MESH_GLOW_PATCH");
    unsetenv("KILN_SUBSURFACE");
    unsetenv("KILN_SOLID_SURFACE_PATCH");
    if (argc == 3) {  // TSan: threads directly, without fork
        root = fs::path(argv[1]) / "tsan";
        fs::remove_all(root);
        fs::create_directories(root);
        std::strcmp(argv[2], "cut") ? concurrent() : concurrent_cut();
        return 0;
    }
    unsigned failures = 0;
    for (const auto& test : cases) {
        root = fs::path(argv[1]) / test.name;
        fs::remove_all(root);
        fs::create_directories(root);
        const auto child = fork();
        assert(child >= 0);
        if (!child) {
            test.run();
            _exit(0);
        }
        int status = 0;
        if (waitpid(child, &status, 0) != child || status) {
            std::fprintf(stderr, "FAILED: %s\n", test.name);
            ++failures;
        }
    }
    std::printf("solid shader: %zu cases, %u failed\n", std::size(cases), failures);
    return failures ? 1 : 0;
}
