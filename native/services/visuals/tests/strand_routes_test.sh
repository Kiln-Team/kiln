#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Strand route rebuilds against real kiln.assets store.cpp + registry.cpp:
# - ASan+UBSan correctness suite (ref/blob/icon do not trigger rebuild; resource changes do; all owner cases match JSON)
# - Release (-O2) big-game measurement (300 models with routes, 5,000 refs, 3,000 blobs; never fails on slow machines)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
abi=$here/../../../core/abi
assets=$here/../../assets
out=${KILN_OUT:-$here/../../../build}/visuals-tests/strand-routes
mkdir -p "$out/asan" "$out/bench"
cxx=${CXX:-$(command -v g++ || command -v clang++)}

build_one() {
    local dir=$1 opt=$2 extra=("${@:3}")
    local aflags=(-std=c++20 "$opt" -Wall -Wextra -DKILN_ASSETS_CATALOG_TEST "${extra[@]}"
                  -I"$assets/tests/platform" -I"$assets" -I"$abi" -I"$here/../../../third_party")
    local vflags=(-std=c++20 "$opt" -Wall -Wextra -Werror -fno-fast-math -ffp-contract=off "${extra[@]}"
                  '-D__try=try' '-D__except(...)=catch (...)' -D__fastcall=
                  -I"$here/stubs" -I"$abi" -I"$abi/services" -I"$here/../../../core/include" -I"$here/.." -I"$here/../../../third_party")
    local tflags=(-std=c++20 "$opt" -Wall -Wextra -Werror -fno-fast-math -ffp-contract=off "${extra[@]}"
                  -I"$assets/tests/platform" -I"$assets" -I"$abi" -I"$abi/services" -I"$here/../../../core/include" -I"$here/.." -I"$here/../../../third_party")
    local pids=()
    for f in store carry catalog util registry; do
        "$cxx" "${aflags[@]}" -c "$assets/$f.cpp" -o "$dir/$f.o" &
        pids+=($!)
    done
    "$cxx" "${aflags[@]}" -c "$here/../../vfx/cook/contenthash.cpp" -o "$dir/contenthash.o" &
    pids+=($!)
    "$cxx" "${vflags[@]}" -c "$here/../strand_slots.cpp" -o "$dir/strand_slots.o" &
    pids+=($!)
    "$cxx" "${tflags[@]}" -c "$here/strand_routes_test.cpp" -o "$dir/strand_routes_test.o" &
    pids+=($!)
    for p in "${pids[@]}"; do wait "$p"; done
    "$cxx" "$opt" "${extra[@]}" "$dir"/*.o -o "$dir/strand-routes-test" -pthread
}

build_one "$out/asan" -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined
ASAN_OPTIONS=detect_leaks=0 "$out/asan/strand-routes-test"

build_one "$out/bench" -O2
"$out/bench/strand-routes-test" --bench

echo "strand-routes-tests: PASS"
