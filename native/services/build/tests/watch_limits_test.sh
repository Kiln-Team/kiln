#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Host test of how the animation heaps and water messages are counted (LIMITS.md rows 75 and 89).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
core=$here/../../../core
out=${KILN_OUT:-$here/../../../build}/build-tests
mkdir -p "$out"
# The production count, over a heap and a registry slot of the test.
sed -n -e '/^struct Heap {/,/^};/p' -e '/^WatchHost host(/,/^}/p' -e '/^bool still_grows(/,/^}/p' \
    -e '/^bool count_heap(/,/^}/p' -e '/^constexpr uint64_t kBudgetCacheMs/p' "$here/../watch_limits.cpp" > "$out/watch_limits_count.inc"
"${CXX:-$(command -v g++ || command -v clang++)}" -std=c++20 -O1 -g -Wall -Wextra -Werror -pthread \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -isystem "$core/abi" -isystem "$core/src" -I"$core/tests" -I"$out" "$here/watch_limits_test.cpp" -o "$out/watch_limits_test"
"$out/watch_limits_test"
