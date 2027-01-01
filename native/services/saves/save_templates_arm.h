// SPDX-License-Identifier: MIT
#pragma once
#include "kiln_api.h"

namespace ksaves::templates {

// kiln.saves' start: the two hooks for more than 8,192 different templates in one save, and the row saves.many_templates.
void start(const KilnApi* api, KilnOwner owner);

// Around the game's world write, on its save thread. write_ends: how many different templates it held when they were more than the
// game's own room, else 0.
void write_begins();
uint32_t write_ends();

}  // namespace ksaves::templates
