#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Host test of limits_watch.h (the tables Kiln only counts) with the real LimitsEngine.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
core=$here/..
out=${KILN_OUT:-$here/../../build}/core-tests
mkdir -p "$out"
"${CXX:-$(command -v g++ || command -v clang++)}" -std=c++20 -O1 -g -Wall -Wextra -Werror -pthread \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -isystem "$core/abi" -isystem "$core/src" -I"$core/tests" "$here/limits_watch_test.cpp" -o "$out/limits_watch_test"
"$out/limits_watch_test"
