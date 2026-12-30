// SPDX-License-Identifier: MIT
// kiln.content: runtime coordinator for LIMITS.md rows 9, 10 and 11 (recipes.workshop.*, recipes.unlocked.*,
// recipes.workshops). Sizes workshop recipe lists, client UI unlocked recipe lists, and the workshop map together
// as ONE transaction before RecipeFinishLoading builds them, and handles checked live WorkshopMapRehash growth.
#pragma once
#include <cstdint>

#include "kiln_api.h"

namespace kc::recipe_room {

// Called once in kiln_plugin_main after resolve() and near_alloc_boot(). Resolves features/qualifications,
// probes live code bytes for foreign loaders, and installs kc::g_recipe_room_ops for newcontent.cpp.
void boot(const KilnApi* api, KilnOwner owner);

// Called in on_ready() AFTER gd_boot_patches_ready() and nc_ready(). Subscribes to kiln.assets
// when_resources_ready so the pre-construction census sees the final served archive + boot definitions + packs.
void on_ready();

}  // namespace kc::recipe_room
