// SPDX-License-Identifier: MIT
// kiln.vfx's solid surface modules for kiln.ui (kiln_vfx_solid_internal.h): this start's solid materials' hooks, linked at boot, grafted
// into the game's Model_GBuffer_*GpuCulling2* fragment shaders, and what they cut into its depth and shadow shaders, when kiln.ui asks;
// and the rows vfx.surface_solid and vfx.surface_cut from what kiln.ui says.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "kiln_api.h"
#include "kiln_vfx_solid_internal.h"

namespace kvb {
struct CookOptions;
struct CookResult;
}

namespace kvx::solid_surface {

// What of the start's materials cuts (KILN_CUT): the linked module, or why there is none although a material asked for it.
struct Cut {
    const std::vector<uint8_t>* module = nullptr;
    uint32_t cases = 0;
    std::string off_why;
};

// With kiln.vfx's table, before the mods load: the rows, pending (what they wait for).
void start(const KilnApi* api, KilnOwner self);
// A completed boot build. Keep the reason for a missing module with the row that reports it.
void publish_build(const kvb::CookResult& r, const kvb::CookOptions& opt);
// The boot build served: its solid surface module (empty: no solid material has a hook that passed). off_reason other than
// KILN_CAP_REASON_NONE: no hook can run this start (a switch, this game build, a failed build); off_why is both rows' text then.
void publish(const std::vector<uint8_t>& module, uint32_t cases, uint32_t hooks, uint32_t off_reason = 0, const std::string& off_why = {},
             const Cut& cut = {});
// The boot generation was taken back: no module.
void forget();
// kiln-core refused the table: kiln.ui can't ask for the graft this start, and the rows say so.
void unpublished();
// kiln.internal.vfx.solid v2.
const KilnVfxSolidInternalApi* table();

}  // namespace kvx::solid_surface
