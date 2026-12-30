#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Host test of how the map's icon lists are counted (LIMITS.md row 128).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
core=$here/../../../core
out=${KILN_OUT:-$here/../../../build}/markers-host-test
mkdir -p "$out"
"${CXX:-$(command -v g++ || command -v clang++)}" -std=c++20 -O1 -g -Wall -Wextra -Werror -pthread \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -isystem "$core/abi" -isystem "$core/src" -I"$core/tests" "$here/map_display_watch_test.cpp" -o "$out/map_display_watch_test"
"$out/map_display_watch_test"
