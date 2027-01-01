#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# The watch for a world save that is never finished, on the host; no Wine or game.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${KILN_OUT:-$here/../../../build}/saves-host-tests
mkdir -p "$out"
"${CXX:-c++}" -std=c++20 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Werror \
    "$here/save_watch_test.cpp" -o "$out/save_watch_test"
"$out/save_watch_test"
