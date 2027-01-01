// SPDX-License-Identifier: MIT
#pragma once
#include "kiln_api.h"

namespace ksaves::templates {

// kiln.saves' start: the two hooks for more than 8,192 different templates in one save, and the row saves.many_templates.
void start(const KilnApi* api, KilnOwner owner);

}  // namespace ksaves::templates
