#!/usr/bin/env bash
# The larger VFX table without a game: the writer (expand.{h,cpp}) over the constructor's instructions of client 27410447,
# and the runtime around it (expand_runtime.{h,cpp}) with stand-ins for the game's memory and Kiln's service tables.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${KILN_OUT:=$here/../../../build}"
out=$KILN_OUT/vfx-expansion
mkdir -p "$out"
flags=(-std=c++20 -O0 -g0 -Wall -Wextra -Werror -fsanitize=address,undefined -I"$here/.." -I"$here/../../../core/abi")
g++ "${flags[@]}" "$here/test_expand.cpp" "$here/../expand.cpp" -o "$out/test_expand"
"$out/test_expand"
g++ "${flags[@]}" -DKILN_VFX_EXPAND_TEST "$here/test_expand_runtime.cpp" "$here/../expand_runtime.cpp" "$here/../expand.cpp" \
    -o "$out/test_expand_runtime"
"$out/test_expand_runtime"
g++ "${flags[@]}" -I"$here/../../../third_party" "$here/test_mesh_room.cpp" "$here/../mesh_room.cpp" "$here/../cook/budget.cpp" \
    -o "$out/test_mesh_room"
"$out/test_mesh_room"
g++ -std=c++20 -O0 -g0 -Wall -Wextra -Werror -fsanitize=address,undefined -I"$here/.." -isystem "$here/../../../core/abi" \
    -DKILN_VFX_MESH_ROOM_TEST -isystem "$here/../../../third_party" "$here/test_mesh_room_runtime.cpp" \
    "$here/../mesh_room_runtime.cpp" "$here/../mesh_room.cpp" -o "$out/test_mesh_room_runtime"
"$out/test_mesh_room_runtime"
g++ "${flags[@]}" -I"$here/../../../third_party" "$here/test_effect_room.cpp" "$here/../effect_room.cpp" "$here/../cook/budget.cpp" \
    -o "$out/test_effect_room"
"$out/test_effect_room"
g++ -std=c++20 -O0 -g0 -Wall -Wextra -Werror -fsanitize=address,undefined -I"$here/.." -isystem "$here/../../../core/abi" \
    -DKILN_VFX_EFFECT_ROOM_TEST -DKILN_VFX_MESH_ROOM_TEST -isystem "$here/../../../third_party" "$here/test_effect_room_runtime.cpp" \
    "$here/../effect_room_runtime.cpp" "$here/../effect_room.cpp" "$here/../mesh_room_runtime.cpp" "$here/../mesh_room.cpp" \
    -o "$out/test_effect_room_runtime"
"$out/test_effect_room_runtime"
