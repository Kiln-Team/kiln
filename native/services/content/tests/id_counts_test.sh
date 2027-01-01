#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# kiln.content: the live count of a world's item list and recipe list for `kiln limits` and Kiln.Limits.GetRoom
# (id_counts_test.cpp: the real registration over lists of the game's size, the core's limits engine), on the host.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${KILN_OUT:?set KILN_OUT to the build directory}"
out=$KILN_OUT/content-tests
mkdir -p "$out"
echo "== id-counts-test (host)"
g++ -std=c++20 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-unused-variable -Wno-unused-but-set-variable \
    -Wno-type-limits -D__fastcall= -ffunction-sections -fdata-sections -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$here/host" -I"$here/.." -I"$here/../../../core/abi" -I"$here/../../../core/src" -I"$here/../../../third_party" \
    "$here/id_counts_test.cpp" -Wl,--gc-sections -pthread -o "$out/id-counts-test"
ASAN_OPTIONS=detect_leaks=0 "$out/id-counts-test"
