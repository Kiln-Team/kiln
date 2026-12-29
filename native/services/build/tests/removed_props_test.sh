#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# kiln.build's mod-removed baked world prop preservation (removed_props.h) on the host: no game, no Wine; ASan+UBSan.
# The sigdb half is removed_props_sigdb_test.py (it needs the exes).
#   native/services/build/tests/removed_props_test.sh   Output: $KILN_OUT/build-removed-props (default /tmp/kiln-build-tests).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${KILN_OUT:=/tmp/kiln-build-tests}"
out=$KILN_OUT/build-removed-props
mkdir -p "$out"
"${CXX:-g++}" -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    "$here/removed_props_test.cpp" -o "$out/removed-props-test"
"$out/removed-props-test"
