#!/usr/bin/env bash
# Builds and runs kiln.worldtables' host test: ids, the handshake hash, names and the table writers, on synthetic resources. No game, no Wine.
#   native/services/worldtables/tests/run.sh [registry.bin pools.bin blueprints.bin world.bin [door-wall-model.bin [flat-roof-2m-model.bin]]]   (KILN_TERRAIN_RES: below)
# The optional files are a game's own resources (local data, never in the repo): the test then also checks that a merge with nothing to do gives
# the same bytes back, and that a new material reads back from them.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${KILN_OUT:=$here/../../../build}"
out=$KILN_OUT/worldtables-host-test
mkdir -p "$out"
python3 -I "$here/test_startup_sections.py"

cxx=(g++ -std=c++20 -O1 -g -Wall -Wextra -fsanitize=address,undefined -I"$here/.." -I"$here/../../surfaces/cook" -I"$here/../../../third_party")
"${cxx[@]}" -c "$here/../reflect.cpp" -o "$out/reflect.o"
"${cxx[@]}" -c "$here/../merge.cpp" -o "$out/merge.o"
"${cxx[@]}" -c "$here/../terrain.cpp" -o "$out/terrain.o"
"${cxx[@]}" -c "$here/../../surfaces/cook/surfacecheck.cpp" -o "$out/surfacecheck.o"

"${cxx[@]}" "$here/test_merge.cpp" "$out/reflect.o" "$out/merge.o" "$out/terrain.o" "$out/surfacecheck.o" -o "$out/test_merge"
"$out/test_merge" "$@"
# Terrain materials: the same, and with KILN_TERRAIN_RES=<folder of the game's registry.bin pools.bin world.bin vfx.bin blend.bin simple.bin> it also
# merges two into them and leaves merged-*.bin there for tests/terrain_roundtrip.py.
"${cxx[@]}" "$here/test_terrain.cpp" "$out/merge.o" "$out/terrain.o" "$out/surfacecheck.o" -o "$out/test_terrain"
"$out/test_terrain" ${KILN_TERRAIN_RES:+"$KILN_TERRAIN_RES"}
# Tool-only documents need no unrelated section to register their pools and brushes.
"${cxx[@]}" "$here/test_tool_pools.cpp" "$out/merge.o" "$out/terrain.o" "$out/surfacecheck.o" -o "$out/test_tool_pools"
"$out/test_tool_pools"
# Durable next-start pools use the reviewed shared pending-store boundary.
KILN_OUT="$KILN_OUT" bash "$here/pool_store_test.sh"
# Actual pool width qualification and 64 vs 105 admission (LIMITS.md rows 5-6).
"${cxx[@]}" "$here/test_pool_room.cpp" "$out/merge.o" "$out/terrain.o" "$out/surfacecheck.o" -o "$out/test_pool_room"
"$out/test_pool_room"
# Paging past 64 / 105 (LIMITS.md rows 5-6, PLAN-2.md part 2a step 2).
"${cxx[@]}" "$here/test_pool_pager.cpp" "$out/merge.o" "$out/terrain.o" "$out/surfacecheck.o" -o "$out/test_pool_pager"
"$out/test_pool_pager"
# Paired selector taps, cache, preview, direct picks and cycling on real typed events.
"${cxx[@]}" -D__fastcall= -I"$here/../../../core/abi" -pthread "$here/test_pool_hooks.cpp" -o "$out/test_pool_hooks"
"$out/test_pool_hooks"
# The build menu's Last Used and Favorites orders at their 64 places (kiln#538), on typed events and a copy of the game's list code.
"${cxx[@]}" -D__fastcall= -I"$here/../../../core/abi" "$here/test_material_orders.cpp" -o "$out/test_material_orders"
"$out/test_material_orders"
# The mods' shapes in the building menu (kiln#541): the production wrapper on a copy of the game's fill and its 16-row pages.
"${cxx[@]}" -D__fastcall= -I"$here/../../../core/abi" "$here/test_shape_menu.cpp" "$out/merge.o" "$out/terrain.o" "$out/surfacecheck.o" -o "$out/test_shape_menu"
"$out/test_shape_menu"
