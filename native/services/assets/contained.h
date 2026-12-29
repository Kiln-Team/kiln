// SPDX-License-Identifier: MIT
// kiln.assets: a file a mod's manifest names is read relative to that mod's assets folder (contained.cpp;
// the portable half, with its host test, is scan.cpp).
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "scan.h"
#include "blob_file.h"

namespace ka {

// The identities of the cooked files of every mod of the load order (scan_load_order with Windows queries: every enabled
// mod, with or without an assets/assets.json).
CookedIds cooked_ids_of(const std::vector<std::filesystem::path>& mod_dirs);

// A hint for distributing scarce handles. Never used to validate a file or size a read.
uint64_t blob_size_hint(const std::filesystem::path& base, const std::filesystem::path& file, bool follow_links);

// Reads a lexical mod-relative file from the same handle that is checked. Folder mods follow their links; with
// follow_links=false, package content keeps the by-name and final-handle containment/reparse checks. Cooked-file
// provenance and alias checks apply to both kinds of content. false with `why` otherwise.
bool read_contained(const std::filesystem::path& base, const std::filesystem::path& file, std::vector<uint8_t>* out, std::string* why,
                    const CookedIds* cooked_ids = nullptr, CookedPolicy policy = kCookedDefault, bool* unproven = nullptr, bool follow_links = true,
                    int64_t limit = 1ll << 31, std::shared_ptr<const BlobFile>* keep = nullptr,
                    const std::string& mod = {}, bool boot = false);

}  // namespace ka
