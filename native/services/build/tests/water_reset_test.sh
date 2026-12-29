#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# kiln.build's SceneChunk water reset and static-water reload preservation (water_reset.h) on the host:
# no game, no Wine; ASan+UBSan. The sigdb half is water_reset_sigdb_test.py (it needs the exes).
#   native/services/build/tests/water_reset_test.sh   Output: $KILN_OUT/build-water-reset (default /tmp/kiln-build-tests).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${KILN_OUT:=/tmp/kiln-build-tests}"
out=$KILN_OUT/build-water-reset
mkdir -p "$out"
"${CXX:-g++}" -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    "$here/water_reset_test.cpp" -o "$out/water-reset-test"
"$out/water-reset-test"
