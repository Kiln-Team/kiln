#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# kiln.content: LIMITS.md rows 9, 10, 11 (recipes.workshop.*, recipes.unlocked.*, recipes.workshops) host test under ASan/UBSan.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${KILN_OUT:?set KILN_OUT to the build directory}"
out=$KILN_OUT/content-tests
mkdir -p "$out"
echo "== recipe-room-test (host)"
g++ -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -D__fastcall= -I"$here/host" -isystem "$here/../../../core/abi" "$here/recipe_room_test.cpp" "$here/../recipe_room.cpp" -o "$out/recipe-room-test"
"$out/recipe-room-test"
