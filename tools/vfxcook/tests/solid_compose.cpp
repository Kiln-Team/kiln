// SPDX-License-Identifier: MIT
// compose <game shader> <solid module> <out> <stages>: the stages of kiln.ui's patches of a Model_GBuffer fragment shader, one after the
// other: g held-weapon glow, m the skin mark, o character overlays, s the solid graft. For test_solid_surface.py and solid_gpu.py.
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <vector>

#include "mesh_glow_patch.h"
#include "overlay_patch.h"
#include "shaders/model_overlay_spv.h"
#include "subsurface_mark.h"
#include "vfxcook.h"

static std::vector<uint32_t> read_words(const char* path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    std::vector<uint32_t> w(static_cast<size_t>(in.tellg()) / 4);
    in.seekg(0);
    in.read(reinterpret_cast<char*>(w.data()), static_cast<std::streamsize>(w.size() * 4));
    return w;
}

int main(int argc, char** argv) {
    if (argc != 5) return 2;
    std::vector<uint32_t> fs = read_words(argv[1]);
    const std::vector<uint32_t> solid = read_words(argv[2]);
    for (const char* stage = argv[4]; *stage; ++stage) {
        std::vector<uint32_t> next;
        std::string why;
        if (*stage == 'g') {
            kui::mesh_glow::Info info;
            if (kui::mesh_glow::patch(fs.data(), fs.size(), &next, &info) != kui::mesh_glow::Verdict::patched) why = std::string("glow ") + info.why;
        } else if (*stage == 'm') {
            kui::subsurface::Info info;
            if (kui::subsurface::patch_mark(fs.data(), fs.size(), &next, &info) != kui::subsurface::Verdict::patched) why = std::string("mark ") + info.why;
        } else if (*stage == 'o') {
            kui::overlay_patch::Info info;
            if (kui::overlay_patch::link(fs.data(), fs.size(), kui::overlay_patch::kBlockSpv, sizeof(kui::overlay_patch::kBlockSpv) / 4, &next, &info) !=
                kui::overlay_patch::Verdict::linked)
                why = std::string("overlay ") + info.why;
        } else if (*stage == 's') {
            const auto info = kvb::graft_solid_surface(fs.data(), fs.size(), reinterpret_cast<const uint8_t*>(solid.data()), solid.size() * 4, &next);
            if (info.verdict != kvb::SolidGraft::grafted) why = "solid " + info.why;
        } else {
            return 2;
        }
        if (!why.empty()) {
            std::fprintf(stderr, "%s\n", why.c_str());
            return 3;
        }
        fs = std::move(next);
    }
    std::ofstream out(argv[3], std::ios::binary);
    out.write(reinterpret_cast<const char*>(fs.data()), static_cast<std::streamsize>(fs.size() * 4));
    return out ? 0 : 4;
}
