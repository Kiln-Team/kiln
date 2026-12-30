#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Host test of how the game's fixed UI tables are counted (LIMITS.md row 131).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
core=$here/../../../core
out=${KILN_OUT:-$here/../../../build}/ui-host-test
mkdir -p "$out"
"${CXX:-$(command -v g++ || command -v clang++)}" -std=c++20 -O1 -g -Wall -Wextra -Werror -pthread \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -isystem "$core/abi" -isystem "$core/src" -I"$core/tests" "$here/ui_watch_limits_test.cpp" -o "$out/ui_watch_limits_test"
"$out/ui_watch_limits_test"
