#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# More than 8,192 different templates in one save: the containers and the map of numbers on the host; no Wine or game.
# With KILN_SERVER_EXE or KILN_CLIENT_EXE also the places in the game's code (save_templates_sigdb_test.py).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${KILN_OUT:-$here/../../../build}/saves-host-tests
mkdir -p "$out"
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Werror \
    "$here/save_templates_test.cpp" -o "$out/save_templates_test"
"$out/save_templates_test" "$here/../../../../docs/kiln/services/saves.md"
images=()
if [[ -n "${KILN_SERVER_EXE:-}" ]]; then images+=(--server "$KILN_SERVER_EXE"); fi
if [[ -n "${KILN_CLIENT_EXE:-}" ]]; then images+=(--client "$KILN_CLIENT_EXE"); fi
if ((${#images[@]})); then python3 -I "$here/save_templates_sigdb_test.py" "${images[@]}"; fi
