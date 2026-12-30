#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${KILN_OUT:-$here/../../../build}/content-tests
mkdir -p "$out"
cxx=${CXX:-$(command -v g++ || command -v clang++)}
"$cxx" -std=c++20 -O1 -g -Wall -Wextra -Werror -pthread -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    "$here/pregame_registry_test.cpp" -o "$out/pregame_registry_test"
"$out/pregame_registry_test"
"$cxx" -std=c++20 -O1 -g -Wall -Wextra -Werror -pthread -fsanitize=thread \
    "$here/pregame_registry_test.cpp" -o "$out/pregame_registry_test_tsan"
if command -v setarch >/dev/null 2>&1; then
    setarch "$(uname -m)" -R "$out/pregame_registry_test_tsan"
else
    "$out/pregame_registry_test_tsan"
fi
