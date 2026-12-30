#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Host test of kiln.limits, kiln.internal.limits, kiln_limits_util.hpp, limits.def and LimitsEngine (ASan/UBSan, C11 + C++20):
#   native/core/tests/test-limits.sh
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${KILN_OUT:-$here/../../build}/core-tests
mkdir -p "$out"
cxx=${CXX:-$(command -v g++ || command -v clang++)}
cc=${CC:-$(command -v gcc || command -v clang)}
printf '#include "services/kiln_limits.h"\n_Static_assert(sizeof(KilnLimitsApi) == 16, "size");\nint main(void) { return 0; }\n' > "$out/limits_c.c"
"$cc" -std=c11 -Wall -Wextra -Werror -I"$here/../abi" -o "$out/limits_c" "$out/limits_c.c"
"$cxx" -std=c++20 -O1 -g -Wall -Wextra -pthread -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$here/../abi" -I"$here/../src" -o "$out/limits_test" "$here/limits_test.cpp"
"$out/limits_test" "$@"
