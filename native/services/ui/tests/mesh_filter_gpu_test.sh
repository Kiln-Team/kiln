#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# The mesh shaders on a Vulkan device, as they were and as they are, drawing pictures smaller than they are. No window, no
# game; a software device (lavapipe) will do. The validation layer is used where it is installed.
# tools/run exec <worktree> --need gpu -- bash native/services/ui/tests/mesh_filter_gpu_test.sh
set -euo pipefail
cd "$(dirname "$0")"
if [[ ! -f $(g++ -print-file-name=libvulkan.so.1) ]]; then
    echo "mesh_filter: no Vulkan loader here: skipped"
    exit 77
fi
out=${KILN_OUT:-../../../build}/mesh-filter-gpu-test
mkdir -p "$out"
g++ -std=c++20 -O2 -Wall -Wextra -Wno-missing-field-initializers -I../../../core/abi \
    -I../../../third_party/imgui/vulkan-headers/include mesh_filter_gpu_test.cpp -l:libvulkan.so.1 -o "$out/mesh_filter_gpu_test"
"$out/mesh_filter_gpu_test"
