// SPDX-License-Identifier: MIT
// kiln.vfx's solid surface modules for kiln.ui (kiln_vfx_solid_internal.h, kiln.internal.vfx.solid; docs/kiln/modding/materials.md).
//
// The boot build links every solid material whose hook passed into one solid surface module (cook/spvlink.cpp link_solid_module), those
// whose shader cuts (KILN_CUT, since 1.1.1) into a second one (link_cut_module), and publishes both here. kiln.ui, when the game creates a
// shader that may be one of a Model_GBuffer_*GpuCulling2* pass, asks for the graft (cook/solid_graft.cpp graft_solid_surface): the game's
// shader (possibly pre-patched by mesh glow / subsurface / overlay) with kiln_solid_dispatch in it, which modifies the G-buffer surface
// for a tagged mod material and leaves every other material bit-for-bit unchanged. The shaders of the depth and shadow passes get the
// cut the same way (cook/cut_graft.cpp graft_cut). kiln.ui hands the driver that shader and reports how it went; the rows
// vfx.surface_solid (the look) and vfx.surface_cut (the cut) say it, each for itself:
//  - pending (session) until the game made the pipeline: no module yet, no solid material asked for a shader (or cuts) this start, or the
//    grafted shader went to the driver and its pipeline isn't made yet;
//  - available once a pipeline with the grafted shader was made (the cut: one in each of its three places): it runs in the game's pass;
//  - unavailable when kiln.ui leaves the game's shader as it is (switched off, refused by the graft or the driver), with kiln.ui's reason.
// Wherever the hooks don't run, solid materials draw with the game's own shaders and their own textures, and whole where the cut doesn't.
#include "solid_surface.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>

#include "cook/vfxcook.h"
#include "core.h"
#include "services/kiln_caps.h"
#include "services/kiln_ui.h"

namespace kvx::solid_surface {
namespace {

constexpr char kRow[] = "vfx.surface_solid";
constexpr char kCutRow[] = "vfx.surface_cut";
constexpr uint32_t kParts = 2;  // KILN_VFX_SOLID_LOOK, KILN_VFX_SOLID_CUT

const KilnApi* g_api = nullptr;
KilnOwner g_self = 0;
std::mutex g_mu;
std::shared_ptr<const std::vector<uint8_t>> g_module;  // this start's solid surface module, or null
std::shared_ptr<const std::vector<uint8_t>> g_cut_module;  // and what of it cuts, or null
uint32_t g_cases = 0, g_hooks = 0, g_cuts = 0;
uint64_t g_cut_hash = 0;
std::string g_cut_why;                                 // a material cuts and there is no module
bool g_published = false;                              // the boot build ran (and published, possibly nothing)
uint32_t g_off_reason = KILN_CAP_REASON_NONE;          // the boot build's: no hook can run this start (publish's off_reason)
std::string g_off_why;
bool g_unregistered = false;                           // kiln-core refused the table (unpublished)
struct Outcome {
    uint32_t state = 0;  // kiln.ui's last report (KILN_VFX_SOLID_*), 0: none yet
    uint32_t reason = KILN_CAP_REASON_NONE;
    std::string why;
};
Outcome g_ui[kParts];

struct Row {
    uint32_t state = KILN_CAP_PENDING, reason = KILN_CAP_REASON_SESSION;
    std::string text;
};

// A part's row from the state; under g_mu.
Row row_locked(uint32_t part) {
    const Outcome& ui = g_ui[part];
    const bool cut = part == KILN_VFX_SOLID_CUT;
    Row r;
    if (g_unregistered) {
        r.state = KILN_CAP_UNAVAILABLE;
        r.reason = KILN_CAP_REASON_FAULTED;
        r.text = "kiln.internal.vfx.solid could not be registered: solid materials draw with the game's own shaders";
        return r;
    }
    if (g_published && g_off_reason != KILN_CAP_REASON_NONE) {
        r.state = KILN_CAP_UNAVAILABLE;
        r.reason = g_off_reason;
        r.text = g_off_why;
        return r;
    }
    if (ui.state == KILN_VFX_SOLID_OFF) {
        r.state = KILN_CAP_UNAVAILABLE;
        r.reason = ui.reason;
        r.text = ui.why + (cut ? ": solid materials are drawn whole" : ": solid materials draw with the game's own shaders");
        return r;
    }
    if (cut) {
        if (!g_cut_why.empty()) {
            r.state = KILN_CAP_UNAVAILABLE;
            r.reason = KILN_CAP_REASON_FAULTED;
            r.text = "what solid materials' shaders cut could not be linked (" + g_cut_why + "): they are drawn whole";
        } else if (g_cut_module && ui.state == KILN_VFX_SOLID_RUNS) {
            r.state = KILN_CAP_AVAILABLE;
            r.reason = KILN_CAP_REASON_NONE;
            r.text = "kiln.ui cuts " + std::to_string(g_cuts) + " solid material(s) in the game's depth and shadow passes";
        } else if (!g_published) r.text = "kiln.vfx builds the solid materials' hooks when the mods load";
        else if (!g_cut_module) r.text = "no solid material's shader cuts (KILN_CUT) this start";
        else if (ui.state == KILN_VFX_SOLID_GRAFTED) r.text = "the game's depth or shadow shader has the cut; its pipeline isn't made yet";
        else r.text = "the cut is built; kiln.ui grafts it when the game creates its depth and shadow shaders";
        return r;
    }
    if (g_module && ui.state == KILN_VFX_SOLID_RUNS) {
        r.state = KILN_CAP_AVAILABLE;
        r.reason = KILN_CAP_REASON_NONE;
        r.text = "kiln.ui runs " + std::to_string(g_cases) + " solid material(s) with " + std::to_string(g_hooks) +
                 " hook(s) in the game's Model_GBuffer pass";
        return r;
    }
    if (!g_published) r.text = "kiln.vfx builds the solid materials' hooks when the mods load";
    else if (!g_module) r.text = "no solid material asked for a shader this start";
    else if (ui.state == KILN_VFX_SOLID_GRAFTED) r.text = "the game's Model_GBuffer shader has the hooks; its pipeline isn't made yet";
    else r.text = "the hooks are built; kiln.ui grafts them when the game creates its Model_GBuffer shaders";
    return r;
}

void report(uint32_t part, const Row& r) {
    if (!g_api || !g_self) return;
    const auto* caps = static_cast<const KilnCapsApi*>(g_api->service(KilnStr{KILN_CAPS_SERVICE, sizeof(KILN_CAPS_SERVICE) - 1}, 1));
    if (!caps || caps->header.size < offsetof(KilnCapsApi, report) + sizeof(void*) || !caps->report) return;
    const KilnStr name = part == KILN_VFX_SOLID_CUT ? KilnStr{kCutRow, sizeof(kCutRow) - 1} : KilnStr{kRow, sizeof(kRow) - 1};
    caps->report(g_self, name, r.state, r.reason, KilnStr{r.text.data(), r.text.size()});
}

void refresh() {
    // kiln.caps can call subscribers, so report unlocked. Serialize snapshots so an in-flight success
    // cannot overwrite a newer refusal from a second driver thread or a subscriber.
    static bool reporting = false, again = false;
    std::unique_lock lk(g_mu);
    if (reporting) {
        again = true;
        return;
    }
    do {
        again = false;
        const std::array<Row, kParts> rows{row_locked(KILN_VFX_SOLID_LOOK), row_locked(KILN_VFX_SOLID_CUT)};
        reporting = true;
        lk.unlock();
        for (uint32_t part = 0; part < kParts; ++part) report(part, rows[part]);
        lk.lock();
        reporting = false;
    } while (again);
}

void copy_text(const std::string& s, char* out, size_t cap) {
    if (!out || !cap) return;
    const size_t n = std::min(s.size(), cap - 1);
    std::memcpy(out, s.data(), n);
    out[n] = 0;
}

KilnResult KILN_CALL t_status(KilnVfxSolidStatus* out) {
    if (!out || out->size < sizeof(KilnVfxSolidStatus)) return KILN_ERR_INVALID_ARGUMENT;
    std::lock_guard lk(g_mu);
    out->cases = g_module ? g_cases : 0;
    out->hooks = g_module ? g_hooks : 0;
    out->cuts = g_cut_module ? g_cuts : 0;
    out->bytes = g_module ? g_module->size() : 0;
    out->cut_bytes = g_cut_module ? g_cut_module->size() : 0;
    out->cut_hash = g_cut_module ? g_cut_hash : 0;
    return KILN_OK;
}

KilnResult hand_over(const std::vector<uint32_t>& grafted, uint32_t* out, size_t cap_words, size_t* out_words) {
    *out_words = grafted.size();
    if (!out || cap_words < grafted.size()) return KILN_ERR_BUFFER_TOO_SMALL;
    std::memcpy(out, grafted.data(), grafted.size() * 4);
    return KILN_OK;
}

void say_no_pictures(std::once_flag& said, const std::string& why) {
    if (!why.empty())
        std::call_once(said, [&] { KV_W("vfx: solid materials' own pictures read as black in this game version: %s", why.c_str()); });
}

KilnResult KILN_CALL t_graft(const uint32_t* code, size_t words, uint32_t* out, size_t cap_words, size_t* out_words, uint32_t* part, uint32_t* pass, char* why,
                           size_t why_cap) {
    if (!code || !out_words || !part || !pass) {
        copy_text("no shader", why, why_cap);
        return KILN_ERR_INVALID_ARGUMENT;
    }
    *out_words = 0;
    *part = KILN_VFX_SOLID_LOOK;
    *pass = 0;
    try {
        static std::once_flag said;
        std::shared_ptr<const std::vector<uint8_t>> module, cut;
        {
            std::lock_guard lk(g_mu);
            module = g_module;
            cut = g_cut_module;
        }
        std::vector<uint32_t> grafted;
        const kvb::SolidGraftInfo g =
            kvb::graft_solid_surface(code, words, module ? module->data() : nullptr, module ? module->size() : 0, &grafted);
        if (g.verdict == kvb::SolidGraft::not_gbuffer) {
            if (cut) {
                const kvb::CutGraftInfo c = kvb::graft_cut(code, words, cut->data(), cut->size(), &grafted);
                if (c.pass != kvb::CutPass::none) {
                    *part = KILN_VFX_SOLID_CUT;
                    *pass = c.pass == kvb::CutPass::depth ? KILN_VFX_SOLID_DEPTH : c.pass == kvb::CutPass::shadow ? KILN_VFX_SOLID_SHADOW : KILN_VFX_SOLID_SHADOW_GEOMETRY;
                    copy_text(c.why, why, why_cap);
                    if (!c.grafted) return KILN_ERR_INVALID_ARGUMENT;
                    say_no_pictures(said, c.no_pictures);
                    return hand_over(grafted, out, cap_words, out_words);
                }
            }
            copy_text(g.why, why, why_cap);
            return KILN_ERR_NOT_FOUND;
        }
        copy_text(g.why, why, why_cap);
        if (!module) {
            copy_text("no solid material of a mod has a shader that passed its checks this start", why, why_cap);
            return KILN_ERR_UNAVAILABLE;
        }
        if (g.verdict == kvb::SolidGraft::refused) return KILN_ERR_INVALID_ARGUMENT;
        say_no_pictures(said, g.no_pictures);
        return hand_over(grafted, out, cap_words, out_words);
    } catch (const std::exception& e) {
        copy_text(std::string("the graft failed (") + e.what() + ")", why, why_cap);
        return KILN_ERR_INTERNAL;
    } catch (...) {
        copy_text("the graft failed", why, why_cap);
        return KILN_ERR_INTERNAL;
    }
}

void KILN_CALL t_report(uint32_t part, uint32_t state, uint32_t reason, const char* why) {
    if (part >= kParts || state < KILN_VFX_SOLID_GRAFTED || state > KILN_VFX_SOLID_OFF) return;
    const bool cut = part == KILN_VFX_SOLID_CUT;
    try {
        std::string said;
        bool wanted = false;
        {
            std::lock_guard lk(g_mu);
            Outcome& ui = g_ui[part];
            wanted = (cut ? g_cut_module : g_module) != nullptr;
            // OFF stays for the session with its first why: some draw of that part (a refused variant, a switch) falls back to the game's own
            // shader even if another variant has the graft
            if (ui.state == KILN_VFX_SOLID_OFF) return;
            if (state != KILN_VFX_SOLID_OFF && !wanted) return;  // a late pipeline after rollback
            if (state == KILN_VFX_SOLID_GRAFTED && ui.state == KILN_VFX_SOLID_RUNS) return;  // another copy of a shader that already runs
            if (state == ui.state) return;                                                   // nothing new
            ui.state = state;
            // switched off (policy) or anything else that left the game's shader as it is (faulted); not-applicable is only a game
            // build's per-build evidence (kiln_caps.h), never kiln.ui's to give
            ui.reason = state == KILN_VFX_SOLID_OFF && reason == KILN_CAP_REASON_POLICY ? KILN_CAP_REASON_POLICY : KILN_CAP_REASON_FAULTED;
            ui.why = why && *why ? std::string(why, strnlen(why, 400))
                                 : std::string(cut ? "kiln.ui left the game's depth and shadow shaders as they are" : "kiln.ui left the game's Model_GBuffer shader as it is");
            said = ui.why;
        }
        if (state == KILN_VFX_SOLID_OFF) {
            if (!cut) KV_W("vfx: %s: solid materials draw with the game's own shaders", said.c_str());
            else if (wanted) KV_W("vfx: %s: solid materials are drawn whole", said.c_str());  // nothing cuts: nothing to say
        } else if (state == KILN_VFX_SOLID_RUNS) {
            KV_I("vfx: kiln.ui runs %s", cut ? "what solid materials' shaders cut in the game's depth and shadow passes" : "the solid materials' hooks in the game's Model_GBuffer pass");
        }
        refresh();
    } catch (...) {
    }
}

const KilnVfxSolidInternalApi kTable = {
    {sizeof(KilnVfxSolidInternalApi), KILN_VFX_SOLID_INTERNAL_VERSION},
    &t_status,
    &t_graft,
    &t_report,
};

}  // namespace

void start(const KilnApi* api, KilnOwner self) {
    g_api = api;
    g_self = self;
    refresh();
}

void publish(const std::vector<uint8_t>& module, uint32_t cases, uint32_t hooks, uint32_t off_reason, const std::string& off_why, const Cut& cut) {
    try {
        // All services have registered by the boot build. A disabled or absent kiln.ui gets no on_ready or presents.
        const bool missing = off_reason == KILN_CAP_REASON_NONE && g_api &&
                             !g_api->service(KilnStr{KILN_UI_SERVICE, sizeof(KILN_UI_SERVICE) - 1}, 1);
        constexpr char no_ui[] = "kiln.ui is missing or disabled: solid materials draw with the game's own shaders";
        if (missing && !module.empty()) KV_W("vfx: %s", no_ui);
        const bool off = missing || off_reason != KILN_CAP_REASON_NONE;
        auto made = module.empty() || off ? nullptr : std::make_shared<const std::vector<uint8_t>>(module);
        auto cuts = !made || !cut.module || cut.module->empty() ? nullptr : std::make_shared<const std::vector<uint8_t>>(*cut.module);
        uint64_t cut_hash = 0xcbf29ce484222325ull ^ kvb::kCutGraftVersion;
        const auto name = [&](uint8_t b) { cut_hash = (cut_hash ^ b) * 0x100000001b3ull; };
        if (cuts) {
            for (const uint8_t b : *cuts) name(b);
            // a refusal is of these shaders of the game: after an update the cut is tried again
            KilnBuildInfo build{};
            build.size = sizeof build;
            if (g_api && g_api->build_info && g_api->build_info(&build) == KILN_OK)
                for (size_t i = 0; i < sizeof build.exe_sha256 && build.exe_sha256[i]; ++i) name(static_cast<uint8_t>(build.exe_sha256[i]));
        }
        {
            std::lock_guard lk(g_mu);
            g_module = std::move(made);
            g_cut_module = std::move(cuts);
            g_cuts = g_cut_module ? cut.cases : 0;
            g_cut_hash = cut_hash;
            g_cut_why = off || g_cut_module ? std::string() : cut.off_why;
            g_cases = g_module ? cases : 0;
            g_hooks = g_module ? hooks : 0;
            g_off_reason = off_reason;
            g_off_why = off_why;
            if (missing) {
                g_off_reason = KILN_CAP_REASON_SERVICE_MISSING;
                g_off_why = no_ui;
            } else if (off && g_off_why.empty())
                g_off_why = "solid materials' hooks are off this start";
            g_published = true;
        }
        refresh();
    } catch (...) {  // out of memory copying the module: no hook this start, stock PBR draws
        {
            std::lock_guard lk(g_mu);
            g_module = g_cut_module = nullptr;
            g_cases = g_hooks = g_cuts = 0;
            g_off_reason = KILN_CAP_REASON_FAULTED;
            g_off_why = "kiln.vfx could not keep the solid surface module: solid materials draw with the game's own shaders";
            g_published = true;
        }
        refresh();
    }
}

void publish_build(const kvb::CookResult& r, const kvb::CookOptions& opt) {
    if (opt.skip_materials)
        publish({}, 0, 0, KILN_CAP_REASON_FAULTED,
                "this game build changed what Kiln's materials are written for: solid surface shaders are off until Kiln is updated");
    else if (opt.skip_shaders)
        publish({}, 0, 0, KILN_CAP_REASON_POLICY,
                "mods' own shaders are off (kiln/config/vfx.json \"shaders\": false): solid materials draw with the game's own shaders");
    else if (!r.solid_surface_module.empty())
        publish(r.solid_surface_module, r.solid_surface.cases, r.solid_surface.hooks, KILN_CAP_REASON_NONE, {},
                Cut{&r.solid_cut_module, r.solid_cut.cases, r.solid_cut_why});
    else {
        // Only served Pbr materials that asked for a shader matter. The cook already warned about each missing hook or failed link.
        bool skipped = false;
        for (const auto& m : r.materials) {
            if (m.effect != kvb::kEffectPbr || m.shader.empty()) continue;
            if (!opt.skip_shader_mods.count(m.mod))
                return publish({}, 0, 0, KILN_CAP_REASON_FAULTED,
                               "no enabled solid surface hook passed its checks and linked: solid materials draw with the game's own shaders");
            skipped = true;
        }
        if (skipped)
            publish({}, 0, 0, KILN_CAP_REASON_POLICY,
                    "skipShaderMods covers every solid material with a shader: they draw with the game's own shaders");
        else
            publish({}, 0, 0);
    }
}

// Called by build_forget under boot.cpp's lock: the row is not reported from here (kiln.caps may call its subscribers); the next publish does.
void forget() {
    std::lock_guard lk(g_mu);
    g_module = g_cut_module = nullptr;
    g_cases = g_hooks = g_cuts = 0;
    g_cut_why.clear();
    g_off_reason = KILN_CAP_REASON_NONE;
    g_off_why.clear();
    g_published = false;
    for (Outcome& ui : g_ui)
        if (ui.state != KILN_VFX_SOLID_OFF) ui.state = 0;
}

void unpublished() {
    {
        std::lock_guard lk(g_mu);
        g_unregistered = true;
    }
    refresh();
}

const KilnVfxSolidInternalApi* table() { return &kTable; }

}  // namespace kvx::solid_surface
