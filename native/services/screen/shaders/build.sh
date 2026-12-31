#!/bin/bash
# Compiles the screen pass, the backdrop and the world's effects with the local glslc into build/*.spv, the files Kiln ships. Only a change to
# a shader here needs this: building Kiln itself needs no shader compiler. Checks: tests/test_gpu.py, tests/frame_gpu.py.
set -euo pipefail
cd "$(dirname "$0")"
compile() {
    glslc --target-env=vulkan1.0 --target-spv=spv1.0 -O -x hlsl -fshader-stage="$1" -fentry-point="$2" "${4:-screen.hlsl}" -o "build/$3.spv"
    if [[ ${5:-} == picture ]]; then python3 -I without_format.py "build/$3.spv"; fi
    spirv-val --target-env vulkan1.0 "build/$3.spv"
    echo "$3: $(stat -c %s "build/$3.spv") bytes"
}
compile vertex vs_main screen_vs
compile fragment ps_main screen_fs
# the backdrop's steps (chain.cpp); its vertex shader is screen_vs
compile fragment ps_main backdrop_fs backdrop.hlsl
# the effects between the world and the UI (world_pass.cpp)
compile compute cs_copy world_copy world.hlsl picture
compile compute cs_plain world_plain world.hlsl picture
compile compute cs_world world_draw world.hlsl picture
compile compute cs_amount world_amount world.hlsl
