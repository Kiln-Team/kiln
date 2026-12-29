// SPDX-License-Identifier: MIT
// Strand-solved companion models on the character preview figures in inventory, tinting, barber and character creator
// (strand_figure.cpp): capability row visuals.strands_figure. Game-free controller lives in strand_figure_core.h.
#pragma once

#include "kiln_api.h"
#include "services/kiln_caps.h"

namespace ksf {

void figure_init(const KilnApi* api, KilnOwner owner);
void figure_ready(const KilnCapsApi* caps);
void figure_unload();
bool figure_available();

}  // namespace ksf
