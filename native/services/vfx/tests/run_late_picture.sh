#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# A picture that arrives while frames are drawn, on every graphics card here (late_picture_gpu.cpp). No game, no window.
#   tools/run exec <worktree> --need gpu -- bash native/services/vfx/tests/run_late_picture.sh
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
g++ -std=c++20 -O1 -Wall -Wextra -Wno-missing-field-initializers -I "$here/../../../third_party/imgui/vulkan-headers/include" \
    "$here/late_picture_gpu.cpp" -pthread -l:libvulkan.so.1 -o "$out/late_picture"
glslc --target-env=vulkan1.2 -O "$here/late_picture.comp" -o "$out/late_picture.spv"
timeout 100 "$out/late_picture" "$out/late_picture.spv"
