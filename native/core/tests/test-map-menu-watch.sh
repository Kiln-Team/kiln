#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Host test of how the map's filter lists are counted (LIMITS.md row 129).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
core=$here/..
out=${KILN_OUT:-$here/../../build}/core-tests
mkdir -p "$out"
"${CXX:-$(command -v g++ || command -v clang++)}" -std=c++20 -O1 -g -Wall -Wextra -Werror -pthread \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -isystem "$core/abi" -isystem "$core/src" -I"$core/tests" "$here/map_menu_watch_test.cpp" -o "$out/map_menu_watch_test"
"$out/map_menu_watch_test"
