// SPDX-License-Identifier: MIT
// The real solid surface service's rows (vfx.surface_solid and vfx.surface_cut), with no Windows or GPU.
// Driver callbacks and G-buffer composition are exercised by native/services/ui/tests/solid_shader_test.cpp.
#include <cstdio>
#include <string_view>

#include "../cook/vfxcook.h"
#include "../solid_surface.h"
#include "services/kiln_caps.h"
#include "services/kiln_ui.h"

namespace kvx {
void vlog(int, const char*, ...) {}
}

namespace {
KilnCapsApi caps{};
bool ui = false;
bool refuse_during_report = false;
KilnServiceHeader renderer{sizeof(KilnServiceHeader), KILN_UI_VERSION};
uint32_t state, reason;          // vfx.surface_solid
std::string message;
uint32_t cut_state, cut_reason;  // vfx.surface_cut
std::string cut_message;
int errors;
const char* build_sha = "a0";

void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "solid surface state: %s (row %u/%u: %s; cut %u/%u: %s)\n", what, state, reason, message.c_str(), cut_state, cut_reason, cut_message.c_str());
    ++errors;
}

KilnResult KILN_CALL report(KilnOwner owner, KilnStr name, uint32_t s, uint32_t r, KilnStr why) {
    const std::string_view row(name.ptr, name.len);
    check(owner == 23 && (row == "vfx.surface_solid" || row == "vfx.surface_cut"), "wrong row or owner");
    if (row == "vfx.surface_cut") {
        cut_state = s;
        cut_reason = r;
        cut_message.assign(why.ptr, why.len);
        return KILN_OK;
    }
    // Model a second variant's refusal between snapshot and publication of the first pipeline's success.
    if (refuse_during_report && s == KILN_CAP_AVAILABLE)
        kvx::solid_surface::table()->report(KILN_VFX_SOLID_LOOK, KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "driver refused");
    state = s;
    reason = r;
    message.assign(why.ptr, why.len);
    return KILN_OK;
}

const void* KILN_CALL service(KilnStr name, uint32_t) {
    const std::string_view id(name.ptr, name.len);
    if (id == KILN_CAPS_SERVICE) return &caps;
    if (id == KILN_UI_SERVICE && ui) return &renderer;
    return nullptr;
}
}  // namespace

int main() {
    using namespace kvx::solid_surface;
    KilnApi api{};
    api.service = &service;
    api.side = []() -> uint32_t { return KILN_SIDE_CLIENT; };
    api.build_info = [](KilnBuildInfo* out) -> KilnResult {
        std::snprintf(out->exe_sha256, sizeof out->exe_sha256, "%s", build_sha);
        return KILN_OK;
    };
    caps.header = {sizeof caps, 1};
    caps.report = &report;
    start(&api, 23);
    const auto* t = table();
    const auto& source = kvb::linkable_solid();
    const kvb::Bytes bytes(source.data, source.data + source.size);
    check(state == KILN_CAP_PENDING && cut_state == KILN_CAP_PENDING, "before the build");
    publish(bytes, 1, 1);
    check(state == KILN_CAP_UNAVAILABLE && reason == KILN_CAP_REASON_SERVICE_MISSING, "missing kiln.ui");
    check(cut_state == KILN_CAP_UNAVAILABLE && cut_reason == KILN_CAP_REASON_SERVICE_MISSING, "missing kiln.ui, the cut");
    forget();
    ui = true;
    kvb::CookOptions settings;
    kvb::CookResult built;
    built.materials.emplace_back();  // plain opaque without shader
    publish_build(built, settings);
    check(state == KILN_CAP_PENDING, "no solid materials with shaders");
    // skip_surfaces only affects transparent Grid materials, not solid materials.
    settings.skip_surfaces = "grid layout changed";
    publish_build(built, settings);
    check(state == KILN_CAP_PENDING, "skip_surfaces leaves solid shaders pending");
    settings.skip_surfaces.clear();
    settings.skip_materials = true;
    publish_build(built, settings);
    check(state == KILN_CAP_UNAVAILABLE && reason == KILN_CAP_REASON_FAULTED, "skip_materials turns solid off");
    settings.skip_materials = false;
    built.materials.emplace_back();
    built.materials.back().effect = kvb::kEffectPbr;
    built.materials.back().mod = "example";
    built.materials.back().shader = "surfaces/build/lava.spv";
    publish_build(built, settings);
    check(state == KILN_CAP_UNAVAILABLE && reason == KILN_CAP_REASON_FAULTED, "all solid hooks refused");
    settings.skip_shader_mods.insert("example");
    publish_build(built, settings);
    check(state == KILN_CAP_UNAVAILABLE && reason == KILN_CAP_REASON_POLICY, "all solid hooks disabled by skipShaderMods");
    settings.skip_shaders = true;
    publish_build(built, settings);
    check(state == KILN_CAP_UNAVAILABLE && reason == KILN_CAP_REASON_POLICY && message.find("shaders\": false") != std::string::npos,
          "shaders off globally");
    check(cut_state == KILN_CAP_UNAVAILABLE && cut_reason == KILN_CAP_REASON_POLICY, "shaders off globally, the cut");
    settings.skip_shaders = false;
    built.materials.emplace_back();
    built.materials.back().effect = kvb::kEffectPbr;
    built.materials.back().mod = "another";
    built.materials.back().shader = "surfaces/build/frost.spv";
    publish_build(built, settings);
    check(state == KILN_CAP_UNAVAILABLE && reason == KILN_CAP_REASON_FAULTED, "the enabled mod was refused");
    built.solid_surface_module = bytes;
    built.solid_surface.cases = built.solid_surface.hooks = 1;
    publish_build(built, settings);
    check(state == KILN_CAP_PENDING, "a linked hook still waits for a pipeline even when another mod opted out");
    check(cut_state == KILN_CAP_PENDING && cut_message.find("cuts (KILN_CUT) this start") != std::string::npos, "nothing cuts");
    built.solid_cut_why = "too long";
    publish_build(built, settings);
    check(state == KILN_CAP_PENDING && cut_state == KILN_CAP_UNAVAILABLE && cut_reason == KILN_CAP_REASON_FAULTED && cut_message.find("too long") != std::string::npos,
          "a cut that wasn't linked is its own row's business");
    built.solid_cut_why.clear();
    publish(bytes, 3, 2);
    KilnVfxSolidStatus status{};
    status.size = sizeof status;
    check(t->status(&status) == KILN_OK && status.bytes == bytes.size() && status.cases == 3 && status.hooks == 2, "served module");
    check(!status.cuts && !status.cut_bytes && !status.cut_hash, "and nothing that cuts");
    t->report(KILN_VFX_SOLID_LOOK, KILN_VFX_SOLID_GRAFTED, 0, "");
    check(state == KILN_CAP_PENDING, "not active before a pipeline");
    t->report(KILN_VFX_SOLID_LOOK, KILN_VFX_SOLID_RUNS, 0, "");
    check(state == KILN_CAP_AVAILABLE, "active pipeline");
    t->report(KILN_VFX_SOLID_CUT, KILN_VFX_SOLID_RUNS, 0, "");
    check(cut_state == KILN_CAP_PENDING, "a cut nobody asked for doesn't run");
    forget();
    check(t->status(&status) == KILN_OK && status.bytes == 0 && status.cases == 0, "rollback");
    publish({}, 0, 0);
    t->report(KILN_VFX_SOLID_LOOK, KILN_VFX_SOLID_RUNS, 0, "");
    check(state == KILN_CAP_PENDING, "no stale runs after rollback");
    const auto& cut_source = kvb::linkable_cut();
    const kvb::Bytes cut_bytes(cut_source.data, cut_source.data + cut_source.size);
    const Cut cut{&cut_bytes, 2, {}};
    publish(bytes, 3, 1, KILN_CAP_REASON_NONE, {}, cut);
    check(t->status(&status) == KILN_OK && status.cuts == 2 && status.cut_bytes == cut_bytes.size() && status.cut_hash, "a start with two cutting materials");
    const uint64_t name = status.cut_hash;
    kvb::Bytes other = cut_bytes;
    other.back() ^= 1;
    publish(bytes, 3, 1, KILN_CAP_REASON_NONE, {}, Cut{&other, 2, {}});
    check(t->status(&status) == KILN_OK && status.cut_hash != name, "another cut has another name");
    publish(bytes, 3, 1, KILN_CAP_REASON_NONE, {}, cut);
    check(t->status(&status) == KILN_OK && status.cut_hash == name, "the same cut has the same name");
    build_sha = "b0";
    publish(bytes, 3, 1, KILN_CAP_REASON_NONE, {}, cut);
    check(t->status(&status) == KILN_OK && status.cut_hash != name, "in another build of the game it is worth another try");
    t->report(KILN_VFX_SOLID_CUT, KILN_VFX_SOLID_GRAFTED, 0, "");
    check(state == KILN_CAP_PENDING && cut_state == KILN_CAP_PENDING && cut_message.find("pipeline isn't made yet") != std::string::npos, "the cut waits for a pipeline");
    t->report(KILN_VFX_SOLID_CUT, KILN_VFX_SOLID_RUNS, 0, "");
    check(state == KILN_CAP_PENDING && cut_state == KILN_CAP_AVAILABLE && cut_message.find("2 solid material(s)") != std::string::npos, "the cut runs, the look not yet");
    refuse_during_report = true;
    t->report(KILN_VFX_SOLID_LOOK, KILN_VFX_SOLID_RUNS, 0, "");
    check(state == KILN_CAP_UNAVAILABLE, "an older report cannot overwrite a refusal");
    check(cut_state == KILN_CAP_AVAILABLE, "the cut goes on without the look");
    t->report(KILN_VFX_SOLID_LOOK, KILN_VFX_SOLID_RUNS, 0, "");
    t->report(KILN_VFX_SOLID_LOOK, KILN_VFX_SOLID_OFF, KILN_CAP_REASON_POLICY, "later");
    check(state == KILN_CAP_UNAVAILABLE && reason == KILN_CAP_REASON_FAULTED &&
              message.find("driver refused") != std::string::npos, "first failed variant stays off");
    t->report(KILN_VFX_SOLID_CUT, KILN_VFX_SOLID_OFF, KILN_CAP_REASON_FAULTED, "a moved input");
    t->report(KILN_VFX_SOLID_CUT, KILN_VFX_SOLID_RUNS, 0, "");
    check(cut_state == KILN_CAP_UNAVAILABLE && cut_message.find("a moved input: solid materials are drawn whole") != std::string::npos, "a refused cut stays off");
    t->report(2, KILN_VFX_SOLID_OFF, 0, "");  // no such part
    // The table's graft: not SPIR-V is another shader, whatever the start holds.
    const uint32_t junk[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    uint32_t part = 9;
    size_t words = 0;
    char why[64];
    uint32_t pass = 9;
    check(t->graft(junk, 8, nullptr, 0, &words, &part, &pass, why, sizeof why) != KILN_OK && !words && part == KILN_VFX_SOLID_LOOK && !pass, "junk isn't grafted");
    check(t->graft(junk, 8, nullptr, 0, &words, nullptr, &pass, why, sizeof why) == KILN_ERR_INVALID_ARGUMENT, "no place for the part");
    return errors ? 1 : 0;
}
