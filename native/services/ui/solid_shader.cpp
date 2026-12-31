// SPDX-License-Identifier: MIT
// gate: binder localRender (kiln.ui's own drawing and the game client's window, UI, render and upscaler memory it
// hooks or reads: the client-owned kind localRender, schema/registry/localRender.json; DESIGN 8.1 G15)
// kiln.ui: solid materials' hooks in the game's Model_GBuffer_*GpuCulling2* passes (Kiln 1.1; docs/kiln/modding/materials.md,
// docs/re/shaders.md 8).
//
// Owns the switch, state files, crash marker and kiln.internal.vfx.solid reporting for solid surface shaders. The Vulkan
// module/pipeline swap itself composes as the outermost layer in mesh_glow_shader.cpp over mesh glow, subsurface mark and
// character overlays so all four share the exact same 4 Model_GBuffer_*GpuCulling2* fragment shaders with independent fallbacks:
//  1) kiln.vfx's structural graft refuses any shader it does not fully understand (inner layers / stock stay intact).
//  2) Driver refusal at vkCreateShaderModule or vkCreateGraphicsPipelines falls back to the inner layer (or stock) in the
//     same call and records "<orig_size>-<orig_hash>-<grafted_hash> v1" in kiln/state/solid-surface-patch.off.
//  3) Crash marker kiln/state/solid-surface-patch.trying catches a driver crash while compiling a pipeline with the grafted
//     shader and moves those records to solid-surface-patch.off at the next start.
//  4) kiln.json "ui": {"solidSurfacePatch": false} or KILN_SOLID_SURFACE_PATCH=0 turns it off completely.
// Because the record includes the grafted hash, a different set of mod solid hooks is tried again automatically.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>

#include "../vfx/kiln_vfx_solid_internal.h"
#include "services/kiln_caps.h"
#include "shader_swap.h"
#include "solid_shader.h"
#include "ui.h"

namespace kui::solid {

std::atomic<bool> watch{false};

namespace {

constexpr uint32_t kPresentsWatched = 600;
constexpr char kOffFile[] = "solid-surface-patch.off";
constexpr char kTryingFile[] = "solid-surface-patch.trying";

enum class Gate { off, waiting, on };
std::atomic<Gate> g_gate{Gate::off};
std::atomic<bool> g_incomplete{false};
std::atomic<const KilnVfxSolidInternalApi*> g_service{nullptr};
std::atomic<uint32_t> g_presents{0}, g_grafted_count{0}, g_runs_count{0};
std::atomic<bool> g_told_runs{false};

std::mutex g_decision_mu;
std::string g_disabled;  // empty when enabled by switches and overlay mode
bool g_early = false;
bool g_told_off = false;
bool g_said_table = false;
bool g_said_marker = false;

std::mutex g_files_mu;
std::filesystem::path g_off_path, g_trying_path;
std::vector<Shader> g_off_list;
std::vector<Shader> g_trying_list;

std::string record_of(const Shader& s) {
    char b[96];
    std::snprintf(b, sizeof b, "%llu-%016llx-%016llx v%u",
                  static_cast<unsigned long long>(s.orig_size),
                  static_cast<unsigned long long>(s.orig_hash),
                  static_cast<unsigned long long>(s.grafted_hash),
                  kGraftVersion);
    return b;
}

bool parse_record(const std::string& line, Shader* out, unsigned* version) {
    unsigned long long size = 0, orig = 0, grafted = 0;
    unsigned v = 0;
    if (std::sscanf(line.c_str(), "%llu-%llx-%llx v%u", &size, &orig, &grafted, &v) != 4) return false;
    *out = Shader{size, orig, grafted};
    *version = v;
    return true;
}

bool is_off_locked(const Shader& s) {
    return std::find(g_off_list.begin(), g_off_list.end(), s) != g_off_list.end();
}

bool write_trying_locked() {
    if (g_trying_list.empty()) {
        shader_swap::remove_file(g_trying_path);
        return true;
    }
    std::string text;
    std::vector<Shader> uniq;
    for (const Shader& s : g_trying_list) {
        if (std::find(uniq.begin(), uniq.end(), s) != uniq.end()) continue;
        uniq.push_back(s);
        text += record_of(s);
        text += '\n';
    }
    return shader_swap::write_text(g_trying_path, text, false);
}

bool load_files() {
    const std::filesystem::path off_path = shader_swap::state_file(kOffFile);
    const std::filesystem::path trying_path = shader_swap::state_file(kTryingFile);
    if (off_path.empty() || trying_path.empty()) return false;
    bool crashed = false;
    std::error_code ec;
    if (std::filesystem::exists(trying_path, ec)) {
        if (std::filesystem::is_directory(trying_path, ec)) return false;
        std::ifstream in(trying_path, std::ios::binary);
        if (!in) return false;
        const std::string trying((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (in.bad()) return false;
        std::string append_lines;
        for (size_t at = 0; at < trying.size();) {
            size_t end = trying.find('\n', at);
            if (end == std::string::npos) end = trying.size();
            std::string line = trying.substr(at, end - at);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            Shader s;
            unsigned v = 0;
            if (parse_record(line, &s, &v) && v == kGraftVersion) {
                crashed = true;
                append_lines += line;
                append_lines += '\n';
            }
            at = end + 1;
        }
        if (crashed) {
            if (!shader_swap::write_text(off_path, append_lines, true)) {
                logf(KILN_LOG_WARN,
                     "ui: solid surface patch: the game ended while a grafted G-buffer pipeline was compiling last time, "
                     "and kiln/state/%s could not be written (record stays in kiln/state/%s)",
                     kOffFile, kTryingFile);
                return false;
            }
            logf(KILN_LOG_WARN,
                 "ui: solid surface patch: the game ended while a pipeline with the grafted G-buffer shader was being "
                 "compiled last time: the game's shader stays for those hooks (delete kiln/state/%s to try again)",
                 kOffFile);
        }
        shader_swap::remove_file(trying_path);
    }
    if (std::filesystem::exists(off_path, ec)) {
        if (std::filesystem::is_directory(off_path, ec)) return false;
        std::ifstream in(off_path, std::ios::binary);
        if (!in) return false;
    }
    std::lock_guard<std::mutex> lk(g_files_mu);
    g_off_path = off_path;
    g_trying_path = trying_path;
    g_off_list.clear();
    const std::string off = shader_swap::read_text(g_off_path);
    for (size_t at = 0; at < off.size();) {
        size_t end = off.find('\n', at);
        if (end == std::string::npos) end = off.size();
        Shader s;
        unsigned v = 0;
        if (parse_record(off.substr(at, end - at), &s, &v) && v == kGraftVersion && !is_off_locked(s))
            g_off_list.push_back(s);
        at = end + 1;
    }
    return true;
}

void tell_vfx(uint32_t state, uint32_t reason, const std::string& why) {
    watch.store(false, std::memory_order_relaxed);
    if (state == KILN_VFX_SOLID_OFF) {
        std::lock_guard<std::mutex> lk(g_decision_mu);
        if (g_told_off) return;
        g_told_off = true;
    }
    try {
        if (const auto* api = g_service.load(std::memory_order_acquire))
            api->report(state, reason, why.c_str());
    } catch (...) {
    }
}

}  // namespace

void start() {
    const int forced = chat_env_switch("KILN_SOLID_SURFACE_PATCH");
    const bool enabled = forced >= 0 ? forced == 1 : chat_kiln_json_option("solidSurfacePatch", true);
    std::string why;
    if (!enabled)
        why = forced == 0 ? "turned off by KILN_SOLID_SURFACE_PATCH=0" : "turned off by kiln.json ui.solidSurfacePatch";
    else if (!overlay_drawing_on())
        why = "off because Kiln's overlay Vulkan hooks are off (" + g_overlay_reason + ")";
    {
        std::lock_guard<std::mutex> lk(g_decision_mu);
        g_disabled = why;
        g_early = false;
        g_told_off = false;
        g_said_table = false;
        g_said_marker = false;
    }
    if (why.empty()) {
        g_gate.store(Gate::waiting, std::memory_order_release);
        logf(KILN_LOG_INFO, "ui: solid surface patch: on (kiln.json \"ui\": {\"solidSurfacePatch\": false} or KILN_SOLID_SURFACE_PATCH=0 turns it off)");
    } else {
        g_gate.store(Gate::off, std::memory_order_release);
        logf(KILN_LOG_INFO, "ui: solid surface patch: off (%s)", why.c_str());
    }
}

bool hooks() { return g_gate.load(std::memory_order_acquire) != Gate::off; }

void ready() {
    if (!g_api || !g_api->service) {
        g_gate.store(Gate::off, std::memory_order_release);
        return;
    }
    const auto* api = static_cast<const KilnVfxSolidInternalApi*>(
        g_api->service(KilnStr{KILN_VFX_SOLID_INTERNAL_SERVICE, sizeof(KILN_VFX_SOLID_INTERNAL_SERVICE) - 1},
                       KILN_VFX_SOLID_INTERNAL_VERSION));
    if (!api || api->header.version != KILN_VFX_SOLID_INTERNAL_VERSION || api->header.size < sizeof(*api) ||
        !api->status || !api->graft || !api->report) {
        if (api) {
            bool say = false;
            {
                std::lock_guard<std::mutex> lk(g_decision_mu);
                say = !g_said_table;
                g_said_table = true;
            }
            if (say)
                logf(KILN_LOG_WARN, "ui: solid surface patch: kiln.vfx's solid table is another version (v%u, %u B): G-buffer shaders stay as they are",
                     api->header.version, api->header.size);
        }
        g_gate.store(Gate::off, std::memory_order_release);
        return;
    }
    std::string disabled;
    bool missed = false;
    {
        std::lock_guard<std::mutex> lk(g_decision_mu);
        g_service.store(api, std::memory_order_release);
        disabled = g_disabled;
        missed = g_early;
        watch.store(disabled.empty() && !missed, std::memory_order_relaxed);
    }
    if (!disabled.empty())
        tell_vfx(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_POLICY, "kiln.ui's solid surface patch is " + disabled);
    else if (missed)
        tell_vfx(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "shader creation began before Kiln's solid surface shaders were ready");
}

bool wanted() {
    const Gate v = g_gate.load(std::memory_order_acquire);
    if (v != Gate::waiting) return v == Gate::on;
    std::unique_lock<std::mutex> lk(g_decision_mu);
    if (g_gate.load(std::memory_order_acquire) != Gate::waiting)
        return g_gate.load(std::memory_order_acquire) == Gate::on;
    const auto* api = g_service.load(std::memory_order_acquire);
    if (!api) {
        g_early = true;
        g_gate.store(Gate::off, std::memory_order_release);
        return false;
    }
    KilnVfxSolidStatus st{};
    st.size = sizeof st;
    const bool has_module = api->status(&st) == KILN_OK && st.bytes > 0;
    if (!has_module) {
        // No mod asked for a solid surface shader this start: leave vfx.surface_solid pending (never OFF).
        g_gate.store(Gate::off, std::memory_order_release);
        watch.store(false, std::memory_order_relaxed);
        return false;
    }
    bool files_ok = false;
    try {
        files_ok = load_files();
    } catch (...) {
        files_ok = false;
    }
    if (!files_ok) {
        g_gate.store(Gate::off, std::memory_order_release);
        lk.unlock();
        tell_vfx(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "kiln/state/solid-surface-patch files could not be read or updated");
        return false;
    }
    g_gate.store(Gate::on, std::memory_order_release);
    return true;
}

bool candidate(const uint32_t* w, size_t count) {
    if (count < 5 || w[0] != 0x07230203u) return false;
    bool fragment = false, stride244 = false, stride128 = false;
    for (size_t i = 5; i < count;) {
        const uint32_t op = w[i] & 0xffffu, wc = w[i] >> 16;
        if (wc == 0 || i + wc > count) return false;
        if (op == 54) break;                                                             // OpFunction
        if (op == 15 && wc >= 3 && w[i + 1] == 4) fragment = true;                       // OpEntryPoint Fragment
        if (op == 71 && wc == 4 && w[i + 2] == 6) {                                      // OpDecorate ArrayStride
            if (w[i + 3] == 244) stride244 = true;                                       // PbrRfxRenderMaterial
            else if (w[i + 3] == 128) stride128 = true;                                  // RenderInstanceData
        }
        i += wc;
    }
    return fragment && stride244 && stride128;
}

GraftResult graft(uint64_t orig_size, uint64_t orig_hash, const uint32_t* base_words, size_t base_count,
                  std::vector<uint32_t>* out_words, uint64_t* out_grafted_hash, std::string* why) {
    const auto* api = g_service.load(std::memory_order_acquire);
    if (!api) return GraftResult::skipped;
    KilnVfxSolidStatus st{};
    st.size = sizeof st;
    if (api->status(&st) != KILN_OK || st.bytes == 0) return GraftResult::skipped;
    std::vector<uint32_t> out(base_count + static_cast<size_t>(st.bytes / 4) + 1024);
    char buf[512]{};
    size_t got = 0;
    KilnResult rc = api->graft(base_words, base_count, out.data(), out.size(), &got, buf, sizeof buf);
    if (rc == KILN_ERR_BUFFER_TOO_SMALL && got > out.size()) {
        out.resize(got);
        rc = api->graft(base_words, base_count, out.data(), out.size(), &got, buf, sizeof buf);
    }
    if (rc == KILN_ERR_NOT_FOUND) return GraftResult::not_gbuffer;
    if (rc == KILN_ERR_UNAVAILABLE) return GraftResult::skipped;
    if (rc != KILN_OK || got == 0 || got > out.size()) {
        if (why) *why = buf[0] ? std::string(buf) : "kiln.vfx could not graft it (" + std::to_string(static_cast<int>(rc)) + ")";
        return GraftResult::refused;
    }
    out.resize(got);
    const uint64_t grafted_hash = shader_swap::fnv64(out.data(), out.size() * 4);
    bool listed = false;
    {
        std::lock_guard<std::mutex> lk(g_files_mu);
        listed = is_off_locked(Shader{orig_size, orig_hash, grafted_hash});
    }
    if (listed) return GraftResult::off_listed;
    if (out_words) *out_words = std::move(out);
    if (out_grafted_hash) *out_grafted_hash = grafted_hash;
    return GraftResult::grafted;
}

void report_graft(GraftResult result, uint64_t orig_size, const std::string& why) {
    if (result == GraftResult::refused) {
        logf(KILN_LOG_WARN,
             "ui: solid surface patch: the game's G-buffer shader (%llu B) stays without solid hooks: %s; solid materials draw with the game's own shaders",
             static_cast<unsigned long long>(orig_size), why.c_str());
        tell_vfx(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "kiln.vfx refused the game's G-buffer shader: " + why);
    } else if (result == GraftResult::off_listed) {
        logf(KILN_LOG_WARN,
             "ui: solid surface patch: a G-buffer shader (%llu B) was left without solid hooks: it is on kiln/state/%s (delete the file to try again)",
             static_cast<unsigned long long>(orig_size), kOffFile);
        tell_vfx(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED,
                 "the game's G-buffer shader with these solid hooks failed in the driver before (kiln/state/solid-surface-patch.off)");
    }
}

void incomplete_hooks() { g_incomplete.store(true, std::memory_order_release); }

bool can_retry(VkDevice device, PFN_vkGetDeviceProcAddr gdpa, bool pipeline) {
    if (!g_incomplete.load(std::memory_order_acquire) && pipeline && gdpa &&
        gdpa(device, "vkDestroyShaderModule") && gdpa(device, "vkDestroyPipeline"))
        return true;
    logf(KILN_LOG_WARN, "ui: solid surface patch: the Vulkan functions needed to retry with the game's shader are unavailable");
    tell_vfx(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "the Vulkan functions needed to retry with the game's shader are unavailable");
    return false;
}

void grafted(uint64_t, size_t) {
    if (g_grafted_count.fetch_add(1, std::memory_order_acq_rel) == 0 &&
        g_runs_count.load(std::memory_order_acquire) == 0)
        tell_vfx(KILN_VFX_SOLID_GRAFTED, KILN_CAP_REASON_NONE, "");
}

void runs(uint64_t orig_size, size_t grafted_bytes) {
    g_runs_count.fetch_add(1, std::memory_order_release);
    if (!g_told_runs.exchange(true, std::memory_order_acq_rel)) {
        logf(KILN_LOG_INFO, "ui: solid surface patch: the game's G-buffer shader (%llu B) runs the solid materials' hooks (%zu B grafted)",
             static_cast<unsigned long long>(orig_size), grafted_bytes);
        tell_vfx(KILN_VFX_SOLID_RUNS, KILN_CAP_REASON_NONE, "");
    }
}

void driver_refused(Shader shader, VkResult result) {
    bool saved = false;
    {
        std::lock_guard<std::mutex> lk(g_files_mu);
        if (!is_off_locked(shader)) {
            g_off_list.push_back(shader);
            saved = shader_swap::write_text(g_off_path, record_of(shader) + "\n", true);
        } else {
            saved = true;
        }
    }
    logf(KILN_LOG_WARN,
         "ui: solid surface patch: the driver refused the grafted G-buffer shader (%d): the previous shader is used, and stays so for these hooks%s",
         static_cast<int>(result), saved ? " (delete kiln/state/solid-surface-patch.off to try again)" : " (kiln/state/solid-surface-patch.off could not be written)");
    tell_vfx(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED,
             "the driver refused the grafted G-buffer shader (VkResult " + std::to_string(static_cast<int>(result)) + ")");
}

Attempt::Attempt(Shader shader) : shader_(shader), active_(false) {
    try {
        std::lock_guard<std::mutex> lk(g_files_mu);
        g_trying_list.push_back(shader_);
        if (write_trying_locked()) {
            active_ = true;
            return;
        }
        g_trying_list.pop_back();
        if (g_trying_list.empty()) shader_swap::remove_file(g_trying_path);
    } catch (...) {
    }
    bool first = false;
    {
        std::lock_guard<std::mutex> lk(g_decision_mu);
        first = !g_said_marker;
        g_said_marker = true;
    }
    if (first) {
        logf(KILN_LOG_WARN, "ui: solid surface patch: kiln/state/%s cannot be written: solid hooks are left out for this start", kTryingFile);
        tell_vfx(KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "kiln/state/solid-surface-patch.trying cannot be written");
    }
}

Attempt::~Attempt() {
    if (!active_) return;
    try {
        std::lock_guard<std::mutex> lk(g_files_mu);
        const auto it = std::find(g_trying_list.begin(), g_trying_list.end(), shader_);
        if (it != g_trying_list.end()) g_trying_list.erase(it);
        write_trying_locked();
    } catch (...) {
    }
}

void present() {
    if (g_presents.fetch_add(1, std::memory_order_relaxed) + 1 < kPresentsWatched) return;
    if (!watch.exchange(false, std::memory_order_relaxed)) return;
    if (g_grafted_count.load(std::memory_order_relaxed) == 0) {
        const auto* api = g_service.load(std::memory_order_acquire);
        KilnVfxSolidStatus st{};
        st.size = sizeof st;
        if (api && api->status(&st) == KILN_OK && st.bytes > 0)
            logf(KILN_LOG_WARN, "ui: solid surface patch: the game has made no Model_GBuffer shader yet: the solid materials' hooks wait for it");
    }
}

}  // namespace kui::solid
