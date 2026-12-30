#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Host test for kiln.ui read-only watch limits (row 131 ui.widgets.*) against LimitsEngine.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${KILN_OUT:-$here/../../../build}/ui-host-test
mkdir -p "$out"
tmp=$(mktemp -d "$out/ui-watch-limits.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"${CXX:-$(command -v g++ || command -v clang++)}" -std=c++20 -O1 -g -Wall -Wextra -Werror -pthread \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -isystem "$here/../../../core/abi" -isystem "$here/../../../core/src" \
    "$here/ui_watch_limits_test.cpp" -o "$tmp/ui_watch_limits_test"
"$tmp/ui_watch_limits_test"
