#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Host test for kiln.build read-only watch limits (row 75 animation.graph.bytes, row 89 water.display.messages) against LimitsEngine.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${KILN_OUT:-$here/../../../build}/build-tests
mkdir -p "$out"
tmp=$(mktemp -d "$out/watch-limits.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"${CXX:-$(command -v g++ || command -v clang++)}" -std=c++20 -O1 -g -Wall -Wextra -Werror -pthread \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -isystem "$here/../../../core/abi" -isystem "$here/../../../core/src" \
    "$here/watch_limits_test.cpp" -o "$tmp/watch_limits_test"
"$tmp/watch_limits_test"
