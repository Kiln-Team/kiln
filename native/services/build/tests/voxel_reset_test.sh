#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# kiln.build's SceneChunk terrain and building-block reset preservation (voxel_reset.h + scene_reset_boxes.h) on the
# host: no game, no Wine; ASan+UBSan. The sigdb half is voxel_reset_sigdb_test.py (it needs the exes).
#   native/services/build/tests/voxel_reset_test.sh   Output: $KILN_OUT/build-voxel-reset (default /tmp/kiln-build-tests).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${KILN_OUT:=/tmp/kiln-build-tests}"
out=$KILN_OUT/build-voxel-reset
mkdir -p "$out"
"${CXX:-g++}" -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    "$here/voxel_reset_test.cpp" -o "$out/voxel-reset-test"
"$out/voxel-reset-test"
