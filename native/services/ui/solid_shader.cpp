// SPDX-License-Identifier: MIT
// gate: binder localRender (kiln.ui's own drawing and the game client's window, UI, render and upscaler memory it
// hooks or reads: the client-owned kind localRender, schema/registry/localRender.json; DESIGN 8.1 G15)
// kiln.ui: solid materials' hooks in the game's Model_GBuffer_*GpuCulling2* passes, and what they cut in its depth and shadow passes
// (Kiln 1.1; docs/kiln/modding/materials.md, docs/re/shaders.md 8, docs/re/shader-cut-and-pictures.md).
//
// Owns the switch, state files, crash marker and kiln.internal.vfx.solid reporting for solid surface shaders. The Vulkan
// module/pipeline swap itself composes as the outermost layer in mesh_glow_shader.cpp over mesh glow, subsurface mark and
// character overlays so all four share the exact same 4 Model_GBuffer_*GpuCulling2* fragment shaders with independent fallbacks:
//  1) kiln.vfx's structural graft refuses any shader it does not fully understand (inner layers / stock stay intact).
//  2) Driver refusal at vkCreateShaderModule or vkCreateGraphicsPipelines falls back to the inner layer (or stock) in the
//     same call and records "<orig_size>-<orig_hash>-<grafted_hash> v1" in kiln/state/solid-surface-patch.off.
//  3) Crash marker kiln/state/solid-surface-patch.trying catches a driver crash while compiling a pipeline with the grafted
//     shader and moves those records to solid-surface-patch.off at the next start. The game compiles on seven threads, so the marker can
//     name shaders of both parts: then the crash is put down to the cut alone, and to the look only if it happens again without it.
//  4) kiln.json "ui": {"solidSurfacePatch": false} or KILN_SOLID_SURFACE_PATCH=0 turns it off completely.
// Because the record includes the grafted hash, a different set of mod solid hooks is tried again automatically.
//
// The cut (Part::cut, since 1.1.1) goes the same way with eight more shaders: five fragment shaders of the depth and shadow passes and the
// shadow pass's vertex, emulation and mesh shader. Only while a material cuts: without one, no vertex or mesh shader is looked at. Those
// shaders have no inner layer. They stand and fall together, because a hole in one pass alone looks broken: a refusal of one, by the graft
// or by the driver, turns all of them off for the session (what is made after it is the game's own; what the game made before it keeps the
// cut until the game is restarted), and its record ("... v1 cut") names the cut module and the game's build instead of the shader, so that
// the next start leaves all of them alone from the beginning. The look goes on without the cut, and the other way round.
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
#include <utility>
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
constexpr uint32_t kPresentsCut = 7200;  // two minutes at 60 a second: the cut's passes are several shaders, and the game makes them while it starts
constexpr char kOffFile[] = "solid-surface-patch.off";
constexpr char kTryingFile[] = "solid-surface-patch.trying";

enum class Gate { off, waiting, on };
std::atomic<Gate> g_gate{Gate::off};
std::atomic<bool> g_incomplete{false};
std::atomic<const KilnVfxSolidInternalApi*> g_service{nullptr};
std::atomic<uint32_t> g_presents{0}, g_grafted_count[2]{}, g_runs_count[2]{};
std::atomic<bool> g_told_runs[2]{};
std::atomic<bool> g_cuts{false};  // a material cuts, and no shader for it was refused
std::atomic<uint32_t> g_cut_passes{0};    // KILN_VFX_SOLID_DEPTH ...: a pipeline with the cut was made there
std::atomic<bool> g_look_settled{false};  // nothing left to watch for in the G-buffer pass

static_assert(static_cast<uint32_t>(Part::look) == KILN_VFX_SOLID_LOOK && static_cast<uint32_t>(Part::cut) == KILN_VFX_SOLID_CUT);
constexpr size_t at(Part part) { return static_cast<size_t>(part); }
constexpr const char* what(Part part) { return part == Part::cut ? "depth or shadow shader" : "G-buffer shader"; }

std::mutex g_decision_mu;
std::string g_disabled;  // empty when enabled by switches and overlay mode
bool g_early = false;
bool g_told_off[2]{};
bool g_said_table = false;
bool g_said_marker = false;

std::mutex g_files_mu;
std::filesystem::path g_off_path, g_trying_path;
std::vector<Shader> g_off_list;
std::vector<Shader> g_trying_list;

std::string record_of(const Shader& s) {
    char b[96];
    std::snprintf(b, sizeof b, "%llu-%016llx-%016llx v%u%s",
                  static_cast<unsigned long long>(s.orig_size),
                  static_cast<unsigned long long>(s.orig_hash),
                  static_cast<unsigned long long>(s.grafted_hash),
                  kGraftVersion, s.part == Part::cut ? " cut" : "");
    return b;
}

bool parse_record(const std::string& line, Shader* out, unsigned* version) {
    unsigned long long size = 0, orig = 0, grafted = 0;
    unsigned v = 0;
    char part[8]{};
    if (std::sscanf(line.c_str(), "%llu-%llx-%llx v%u%7s", &size, &orig, &grafted, &v, part) < 4) return false;
    *out = Shader{size, orig, grafted, std::strcmp(part, "cut") ? Part::look : Part::cut};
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
        std::string append_lines[2];
        for (size_t at = 0; at < trying.size();) {
            size_t end = trying.find('\n', at);
            if (end == std::string::npos) end = trying.size();
            std::string line = trying.substr(at, end - at);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            Shader s;
            unsigned v = 0;
            if (parse_record(line, &s, &v) && v == kGraftVersion) {
                crashed = true;
                append_lines[kui::solid::at(s.part)] += line + '\n';
            }
            at = end + 1;
        }
        if (crashed) {
            // The look never falls with the cut: with both in the driver's hands, the cut goes first.
            const bool cut = !append_lines[kui::solid::at(Part::cut)].empty();
            if (!shader_swap::write_text(off_path, append_lines[cut], true)) {
                logf(KILN_LOG_WARN,
                     "ui: solid surface patch: the game ended while a grafted pipeline was compiling last time, "
                     "and kiln/state/%s could not be written (record stays in kiln/state/%s)",
                     kOffFile, kTryingFile);
                return false;
            }
            logf(KILN_LOG_WARN,
                 "ui: solid surface patch: the game ended while a pipeline with a grafted shader was being "
                 "compiled last time: the game's shader stays for %s (delete kiln/state/%s to try again)",
                 cut ? "what solid materials cut" : "those hooks", kOffFile);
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

// The record of a refused shader goes to the off list. False when the file could not be written.
bool remember(const Shader& shader) {
    std::lock_guard<std::mutex> lk(g_files_mu);
    if (is_off_locked(shader)) return true;
    g_off_list.push_back(shader);
    return shader_swap::write_text(g_off_path, record_of(shader) + "\n", true);
}

void tell_vfx(Part part, uint32_t state, uint32_t reason, std::string why) {
    if (part == Part::look) {
        g_look_settled.store(true, std::memory_order_relaxed);
        if (!cuts()) watch.store(false, std::memory_order_relaxed);
    }
    if (state == KILN_VFX_SOLID_OFF) {
        if (part == Part::cut) {
            g_cuts.store(false, std::memory_order_release);
            if (g_runs_count[at(part)].load(std::memory_order_acquire))
                why += " after others were made with the cut (until the game is restarted, a hole and its shadow may not match)";
        }
        std::lock_guard<std::mutex> lk(g_decision_mu);
        if (g_told_off[at(part)]) return;
        g_told_off[at(part)] = true;
    }
    try {
        if (const auto* api = g_service.load(std::memory_order_acquire))
            api->report(static_cast<uint32_t>(part), state, reason, why.c_str());
    } catch (...) {
    }
}

// What both parts go by failed or is switched off.
void tell_off(uint32_t reason, const std::string& why) {
    tell_vfx(Part::look, KILN_VFX_SOLID_OFF, reason, why);
    tell_vfx(Part::cut, KILN_VFX_SOLID_OFF, reason, why);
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
        g_told_off[0] = g_told_off[1] = false;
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
        tell_off(KILN_CAP_REASON_POLICY, "kiln.ui's solid surface patch is " + disabled);
    else if (missed)
        tell_off(KILN_CAP_REASON_FAULTED, "shader creation began before Kiln's solid surface shaders were ready");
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
        tell_off(KILN_CAP_REASON_FAULTED, "kiln/state/solid-surface-patch files could not be read or updated");
        return false;
    }
    bool failed_before = false;
    if (st.cut_bytes) {
        {
            std::lock_guard<std::mutex> files(g_files_mu);
            failed_before = std::any_of(g_off_list.begin(), g_off_list.end(), [&](const Shader& s) { return s.grafted_hash == st.cut_hash; });
        }
        g_cuts.store(!failed_before, std::memory_order_release);
    }
    g_gate.store(Gate::on, std::memory_order_release);
    if (failed_before) {
        lk.unlock();
        logf(KILN_LOG_WARN, "ui: solid surface patch: the game's depth and shadow shaders were left without what solid materials cut: they are on kiln/state/%s "
             "(delete the file to try again)", kOffFile);
        tell_vfx(Part::cut, KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED,
                 "a depth or shadow shader was refused with these cuts before (kiln/state/solid-surface-patch.off)");
    }
    return true;
}

bool cuts() { return g_cuts.load(std::memory_order_acquire); }

bool candidate(const uint32_t* w, size_t count, bool geometry) {
    if (count < 5 || w[0] != 0x07230203u) return false;
    bool stage = false, stride244 = false, stride128 = false;
    for (size_t i = 5; i < count;) {
        const uint32_t op = w[i] & 0xffffu, wc = w[i] >> 16;
        if (wc == 0 || i + wc > count) return false;
        if (op == 54) break;                                                             // OpFunction
        if (op == 15 && wc >= 3) {                                                       // OpEntryPoint
            if (w[i + 1] == 4) stage = true;                                             // Fragment
            else if (geometry && (w[i + 1] == 0 || w[i + 1] == 5365)) stage = true;      // Vertex, MeshEXT
        }
        if (op == 71 && wc == 4 && w[i + 2] == 6) {                                      // OpDecorate ArrayStride
            if (w[i + 3] == 244) stride244 = true;                                       // PbrRfxRenderMaterial
            else if (w[i + 3] == 128) stride128 = true;                                  // RenderInstanceData
        }
        i += wc;
    }
    return stage && stride244 && stride128;
}

GraftResult graft(uint64_t orig_size, uint64_t orig_hash, const uint32_t* base_words, size_t base_count,
                  std::vector<uint32_t>* out_words, Shader* shader, std::string* why) {
    *shader = Shader{orig_size, orig_hash, 0};
    const auto* api = g_service.load(std::memory_order_acquire);
    if (!api) return GraftResult::skipped;
    KilnVfxSolidStatus st{};
    st.size = sizeof st;
    if (api->status(&st) != KILN_OK || st.bytes == 0) return GraftResult::skipped;
    std::vector<uint32_t> out(base_count + static_cast<size_t>(std::max(st.bytes, st.cut_bytes) / 4) + 1024);
    char buf[512]{};
    size_t got = 0;
    uint32_t part = KILN_VFX_SOLID_LOOK;
    KilnResult rc = api->graft(base_words, base_count, out.data(), out.size(), &got, &part, &shader->pass, buf, sizeof buf);
    if (rc == KILN_ERR_BUFFER_TOO_SMALL && got > out.size()) {
        out.resize(got);
        rc = api->graft(base_words, base_count, out.data(), out.size(), &got, &part, &shader->pass, buf, sizeof buf);
    }
    shader->part = part == KILN_VFX_SOLID_CUT ? Part::cut : Part::look;
    if (rc == KILN_ERR_NOT_FOUND) return GraftResult::not_gbuffer;
    if (rc == KILN_ERR_UNAVAILABLE || (shader->part == Part::cut && !cuts())) return GraftResult::skipped;
    if (rc != KILN_OK || got == 0 || got > out.size()) {
        if (shader->part == Part::cut && rc == KILN_ERR_INVALID_ARGUMENT) shader->grafted_hash = st.cut_hash;  // the shader's fault: remembered
        if (why) *why = buf[0] ? std::string(buf) : "kiln.vfx could not graft it (" + std::to_string(static_cast<int>(rc)) + ")";
        return GraftResult::refused;
    }
    out.resize(got);
    shader->grafted_hash = shader->part == Part::cut ? st.cut_hash : shader_swap::fnv64(out.data(), out.size() * 4);
    bool listed = false;
    {
        std::lock_guard<std::mutex> lk(g_files_mu);
        listed = is_off_locked(*shader);
    }
    if (listed) return GraftResult::off_listed;
    if (out_words) *out_words = std::move(out);
    return GraftResult::grafted;
}

void report_graft(GraftResult result, const Shader& shader, const std::string& why) {
    const uint64_t orig_size = shader.orig_size;
    if (shader.part == Part::cut) {  // off-listed is wanted()'s to say
        if (result != GraftResult::refused) return;
        if (shader.grafted_hash) remember(shader);
        logf(KILN_LOG_WARN, "ui: solid surface patch: a depth or shadow shader of the game (%llu B) can't take what solid materials cut: %s; all of them stay the game's own",
             static_cast<unsigned long long>(orig_size), why.c_str());
        tell_vfx(Part::cut, KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "kiln.vfx refused a depth or shadow shader of the game: " + why);
    } else if (result == GraftResult::refused) {
        logf(KILN_LOG_WARN,
             "ui: solid surface patch: the game's G-buffer shader (%llu B) stays without solid hooks: %s; solid materials draw with the game's own shaders",
             static_cast<unsigned long long>(orig_size), why.c_str());
        tell_vfx(Part::look, KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "kiln.vfx refused the game's G-buffer shader: " + why);
    } else if (result == GraftResult::off_listed) {
        logf(KILN_LOG_WARN,
             "ui: solid surface patch: a G-buffer shader (%llu B) was left without solid hooks: it is on kiln/state/%s (delete the file to try again)",
             static_cast<unsigned long long>(orig_size), kOffFile);
        tell_vfx(Part::look, KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED,
                 "the game's G-buffer shader with these solid hooks failed in the driver before (kiln/state/solid-surface-patch.off)");
    }
}

void incomplete_hooks() { g_incomplete.store(true, std::memory_order_release); }

bool can_retry(VkDevice device, PFN_vkGetDeviceProcAddr gdpa, bool pipeline, Part part) {
    if (!g_incomplete.load(std::memory_order_acquire) && pipeline && gdpa &&
        gdpa(device, "vkDestroyShaderModule") && gdpa(device, "vkDestroyPipeline"))
        return true;
    logf(KILN_LOG_WARN, "ui: solid surface patch: the Vulkan functions needed to retry with the game's shader are unavailable");
    tell_vfx(part, KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "the Vulkan functions needed to retry with the game's shader are unavailable");
    return false;
}

void grafted(const Shader& shader) {
    const size_t k = at(shader.part);
    if (g_grafted_count[k].fetch_add(1, std::memory_order_acq_rel) == 0 && g_runs_count[k].load(std::memory_order_acquire) == 0)
        tell_vfx(shader.part, KILN_VFX_SOLID_GRAFTED, KILN_CAP_REASON_NONE, "");
}

void runs(const Shader& shader, size_t grafted_bytes) {
    g_runs_count[at(shader.part)].fetch_add(1, std::memory_order_release);
    if (shader.part == Part::cut && (g_cut_passes.fetch_or(shader.pass, std::memory_order_acq_rel) | shader.pass) != KILN_VFX_SOLID_PASSES)
        return;  // a hole needs all three
    if (!g_told_runs[at(shader.part)].exchange(true, std::memory_order_acq_rel)) {
        logf(KILN_LOG_INFO, "ui: solid surface patch: the game's %s (%llu B) runs %s (%zu B grafted)", what(shader.part),
             static_cast<unsigned long long>(shader.orig_size), shader.part == Part::cut ? "what solid materials cut" : "the solid materials' hooks", grafted_bytes);
        tell_vfx(shader.part, KILN_VFX_SOLID_RUNS, KILN_CAP_REASON_NONE, "");
    }
}

void driver_refused(const Shader& shader, VkResult result) {
    const bool saved = remember(shader);
    logf(KILN_LOG_WARN,
         "ui: solid surface patch: the driver refused the grafted %s (%d): the previous shader is used, and stays so for these hooks%s",
         what(shader.part), static_cast<int>(result), saved ? " (delete kiln/state/solid-surface-patch.off to try again)" : " (kiln/state/solid-surface-patch.off could not be written)");
    tell_vfx(shader.part, KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED,
             std::string("the driver refused the grafted ") + what(shader.part) + " (VkResult " + std::to_string(static_cast<int>(result)) + ")");
}

Attempt::Attempt(std::vector<Shader> shaders) : shaders_(std::move(shaders)), active_(false) {
    try {
        std::lock_guard<std::mutex> lk(g_files_mu);
        const size_t before = g_trying_list.size();
        g_trying_list.insert(g_trying_list.end(), shaders_.begin(), shaders_.end());
        if (write_trying_locked()) {
            active_ = true;
            return;
        }
        g_trying_list.resize(before);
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
        tell_off(KILN_CAP_REASON_FAULTED, "kiln/state/solid-surface-patch.trying cannot be written");
    }
}

Attempt::~Attempt() {
    if (!active_) return;
    try {
        std::lock_guard<std::mutex> lk(g_files_mu);
        for (const Shader& shader : shaders_) {
            const auto it = std::find(g_trying_list.begin(), g_trying_list.end(), shader);
            if (it != g_trying_list.end()) g_trying_list.erase(it);
        }
        write_trying_locked();
    } catch (...) {
    }
}

void present() {
    const uint32_t presents = g_presents.fetch_add(1, std::memory_order_relaxed) + 1;
    if (presents < kPresentsWatched) return;
    if (!g_look_settled.exchange(true, std::memory_order_relaxed) && g_grafted_count[at(Part::look)].load(std::memory_order_relaxed) == 0) {
        const auto* api = g_service.load(std::memory_order_acquire);
        KilnVfxSolidStatus st{};
        st.size = sizeof st;
        if (api && api->status(&st) == KILN_OK && st.bytes > 0)
            logf(KILN_LOG_WARN, "ui: solid surface patch: the game has made no Model_GBuffer shader yet: the solid materials' hooks wait for it");
    }
    if (cuts() && presents < kPresentsCut) return;
    if (!watch.exchange(false, std::memory_order_relaxed) || !cuts()) return;
    // A shader the graft doesn't know (another version of the game) is left alone without a refusal: this is where that is said.
    std::string missing;
    const uint32_t ran = g_cut_passes.load(std::memory_order_acquire);
    for (const auto& [pass, name] : {std::pair{KILN_VFX_SOLID_DEPTH, "depth"}, std::pair{KILN_VFX_SOLID_SHADOW, "shadow"},
                                     std::pair{KILN_VFX_SOLID_SHADOW_GEOMETRY, "shadow vertex or mesh"}})
        if (!(ran & pass)) missing += (missing.empty() ? "" : ", ") + std::string(name);
    if (!missing.empty())
        logf(KILN_LOG_WARN, "ui: solid surface patch: the game has made no %s shader yet that Kiln knows how to cut: holes in solid materials and their shadows may not match",
             missing.c_str());
}

}  // namespace kui::solid
