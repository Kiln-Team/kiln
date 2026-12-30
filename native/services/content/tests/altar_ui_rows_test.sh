#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# kiln.content: LIMITS.md row 96 (ui.altar.rows inner list + ui.altar.borders diagnostic) host test under ASan/UBSan
# against real kiln::limits::LimitsEngine and real altar_ui_guard.cpp.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${KILN_OUT:?set KILN_OUT to the build directory}"
out=$KILN_OUT/content-tests
mkdir -p "$out"
echo "== altar-ui-rows-test (host)"
"${CXX:-c++}" -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all -I"$here/host" -isystem "$here/../../../core/abi" \
    "$here/altar_ui_rows_test.cpp" -o "$out/altar-ui-rows-test"
"$out/altar-ui-rows-test"
