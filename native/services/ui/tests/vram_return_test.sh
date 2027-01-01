#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# The game's memory back into graphics memory: the rule (vram_return_core.h), the conditions and the ask (vram_return.h)
# over a fake driver. No game, GPU or Wine. On a real card: vram_return_gpu_test.sh.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${KILN_OUT:=$here/../../../build}"
out=$KILN_OUT/ui-vram-return-test
mkdir -p "$out"
g++ -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$here/../../../third_party/imgui/vulkan-headers/include" "$here/vram_return_test.cpp" -o "$out/vram_return_test"
"$out/vram_return_test"
