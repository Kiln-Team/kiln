// SPDX-License-Identifier: MIT
#pragma once
#include "kiln_api.h"

// Private bootstrap handshake. A proxy that finds this export lets the core decide whether to load the
// chain. The proxy retains its original kiln_boot path for an older core, including a staged rollback.
#define KILN_BOOT_WITH_CHAIN "kiln_boot_with_chain"
using PrepareChainFn = void (KILN_CALL*)(bool allow_mods, bool allow_profile);
using BootWithChainFn = KilnResult (KILN_CALL*)(const KilnBootInfo*, PrepareChainFn);

// Private proxy result and process-local handoff to kiln-emf's startup notice, not a mod API.
inline constexpr uint32_t kEmfChainRefusal = 8;
inline constexpr wchar_t kEmfChainNotice[] = L"KILN_INTERNAL_EMF_CHAIN_REFUSED";
inline bool skipped_emf_chain(const KilnBootInfo& boot) {
    for (uint32_t i = 0; i < boot.chain_count; ++i)
        if (boot.chain[i].status == KILN_CHAIN_REFUSED && boot.chain[i].detail == kEmfChainRefusal) return true;
    return false;
}

// ShroudForge's own loader in the chain (its DLL exports ShroudforgeChainInfo). It starts its work when the game's entry
// point runs and ends the game when that takes longer than 30 seconds, so it is loaded last, in the late phase
// (native_mods::run_late), not before Kiln's boot. A core that does so sets the first variable while it asks the proxy
// for the chain; without it (an older core, none) the proxy loads the DLL in its place. The proxy marks the entry it
// left (KILN_CHAIN_LATE with this detail; KILN_CHAIN_FAILED with it when Windows can't load the file: then Kiln's engines
// run the mods). Kiln's ShroudForge engines step aside for a loader they find in the process:
// for this one they read its file from the second variable, set before the early plugins and cleared on every boot exit.
inline constexpr uint32_t kShroudforgeChained = 9;
inline constexpr wchar_t kShroudforgeLateVar[] = L"KILN_INTERNAL_SHROUDFORGE_LATE";
inline constexpr wchar_t kShroudforgeLoaderVar[] = L"KILN_INTERNAL_SHROUDFORGE_LOADER";
// The deferred entry of ShroudForge's own loader, nullptr when there is none.
inline const KilnChainEntry* deferred_shroudforge(const KilnBootInfo& boot) {
    for (uint32_t i = 0; i < boot.chain_count; ++i)
        if (boot.chain[i].status == KILN_CHAIN_LATE && boot.chain[i].detail == kShroudforgeChained) return &boot.chain[i];
    return nullptr;
}
