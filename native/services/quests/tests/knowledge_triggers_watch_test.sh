#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Host test for LIMITS.md row 125 (knowledge.triggers) read-only watch logic and LimitsEngine integration.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${KILN_OUT:-$here/../../../build}/quests-tests
mkdir -p "$out"
tmp=$(mktemp -d "$out/knowledge-triggers-watch.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"${CXX:-$(command -v g++ || command -v clang++)}" -std=c++20 -O1 -g -Wall -Wextra -Werror -pthread \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -isystem "$here/../../../core/abi" -isystem "$here/../../../core/src" \
    "$here/knowledge_triggers_watch_test.cpp" -o "$tmp/knowledge_triggers_watch_test"
"$tmp/knowledge_triggers_watch_test"
