#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# kiln.content: a world's item list and recipe list grow when the mods need more room than the game's own 8,192 and 4,096
# (item_room_test.cpp: the real registration over lists of the game's size), on the host.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${KILN_OUT:?set KILN_OUT to the build directory}"
out=$KILN_OUT/content-tests
mkdir -p "$out"
echo "== item-room-test (host)"
g++ -std=c++20 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-unused-variable -Wno-unused-but-set-variable \
    -Wno-type-limits -D__fastcall= -DKILN_CONTENT_GAMEDATA -ffunction-sections -fdata-sections -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$here/host" -I"$here/.." -I"$here/../../../core/abi" -I"$here/../../../core/src" -I"$here/../../../third_party" \
    "$here/item_room_test.cpp" -Wl,--gc-sections -pthread -o "$out/item-room-test"
ASAN_OPTIONS=detect_leaks=0 "$out/item-room-test"
