#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# kiln.content: a random-loot roll with more than 1,024 candidates (loot_candidates_test.cpp: loot_candidates.h over a model of
# the game's roll and shuffle draw), on the host.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${KILN_OUT:?set KILN_OUT to the build directory}"
out=$KILN_OUT/content-tests
mkdir -p "$out"
echo "== loot-candidates-test (host)"
g++ -std=c++20 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-missing-field-initializers -D__fastcall= -DSIGDB="\"$here/../../../../sigdb\"" \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$here/host" -I"$here/.." -I"$here/../../../core/abi" -I"$here/../../../core/src" -I"$here/../../../third_party" \
    "$here/loot_candidates_test.cpp" -pthread -o "$out/loot-candidates-test"
ASAN_OPTIONS=detect_leaks=1 "$out/loot-candidates-test"
