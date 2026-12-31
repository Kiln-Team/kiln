#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
ui=$here/..
out=${KILN_OUT:-$here/../../../build}/solid-shader-test
mkdir -p "$out"
common=(-std=c++20 -O1 -g -Wall -Wextra -Werror -pthread -I"$here/../../../core/abi")
host=(-DVK_NO_PROTOTYPES '-D__declspec(x)=' -I"$here/fog_host" -I"$here/../../../third_party"
      -I"$here/../../../third_party/imgui/vulkan-headers/include"
      "$here/solid_shader_test.cpp" "$ui/mesh_glow_shader.cpp" "$ui/overlay_patch.cpp" "$ui/solid_shader.cpp" "$ui/subsurface_shader.cpp")
for san in address,undefined thread; do
    g++ "${common[@]}" -fsanitize="$san" "${host[@]}" -o "$out/host"
    if [[ "$san" == thread ]]; then
        "$out/host" "$out" threads
        "$out/host" "$out" cut
        echo "solid shader: TSan passed"
    else
        "$out/host" "$out"
    fi
done
