#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Host boundary tests for row 128 (map.display.*) against real LimitsEngine, select.cpp, map_list.cpp, and game_rows.cpp.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${KILN_OUT:-$here/../../../build}/markers-host-test
mkdir -p "$out"
tmp=$(mktemp -d "$out/map-display-watch.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"${CXX:-$(command -v g++ || command -v clang++)}" -std=c++20 -O1 -g -Wall -Wextra -Werror -pthread \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -isystem "$here/../../../core/abi" -isystem "$here/../../../core/src" -I"$here/.." \
    "$here/map_display_watch_test.cpp" "$here/../select.cpp" "$here/../map_list.cpp" "$here/../game_rows.cpp" \
    -o "$tmp/map_display_watch_test"
"$tmp/map_display_watch_test"
