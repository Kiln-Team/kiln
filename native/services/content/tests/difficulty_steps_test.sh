#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# kiln.content: LIMITS.md row 39 (ui.difficulty.steps) host test under ASan/UBSan against real kiln::limits::LimitsEngine.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${KILN_OUT:?set KILN_OUT to the build directory}"
out=$KILN_OUT/content-tests
mkdir -p "$out"
r=$here/../registry
echo "== difficulty-steps-test (host)"
flags=(-std=c++20 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-missing-field-initializers -D__fastcall= -ffunction-sections -fdata-sections
    -fsanitize=address,undefined -fno-sanitize-recover=all -I"$here/host" -isystem "$here/../../../core/abi" -I"$here/../../../third_party")
g++ "${flags[@]}" -Werror -c "$here/difficulty_steps_test.cpp" -o "$out/difficulty_steps_test.o"
g++ "${flags[@]}" \
    "$out/difficulty_steps_test.o" "$here/registry_model_fakes.cpp" "$r/boot_bridge.cpp" "$r/model.cpp" \
    "$r/regmap.cpp" "$r/ir.cpp" "$r/compose.cpp" "$r/formulas.cpp" "$here/../gear.cpp" \
    -Wl,--gc-sections -o "$out/difficulty-steps-test"
"$out/difficulty-steps-test"
