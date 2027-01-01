#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Item costs, gear writes and upgrades on the storage of a player who left, with host fakes; no game or Wine.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${KILN_OUT:?set KILN_OUT}/items-host-tests
mkdir -p "$out"
g++ -std=c++20 -O1 -g -pthread -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-missing-field-initializers \
    -fsanitize=address,undefined -fno-sanitize-recover=all -D__fastcall= '-D__except(...)=catch(...)' \
    -I"$here/../../content/tests/host" -I"$here/../../../core/abi" -ffunction-sections -fdata-sections \
    "$here/storage_leave_gear_test.cpp" -Wl,--gc-sections -o "$out/storage_leave_gear_test"
"$out/storage_leave_gear_test"
