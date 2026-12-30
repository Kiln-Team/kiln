#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Host test for kiln.map read-only row 129 watch (map.menu.{altars,towers,water,npcs,seen}) against LimitsEngine.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${KILN_OUT:-$here/../../build}/core-tests
mkdir -p "$out"
tmp=$(mktemp -d "$out/map-menu-watch.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"${CXX:-$(command -v g++ || command -v clang++)}" -std=c++20 -O1 -g -Wall -Wextra -Werror -pthread \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -isystem "$here/../abi" -isystem "$here/../src" \
    "$here/map_menu_watch_test.cpp" -o "$tmp/map_menu_watch_test"
"$tmp/map_menu_watch_test"
