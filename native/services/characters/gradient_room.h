// SPDX-License-Identifier: MIT
#pragma once
#include "kiln_api.h"

namespace kiln::gradroom {
void initialize(const KilnApi* api, KilnOwner owner);
void shutdown();
}  // namespace kiln::gradroom
