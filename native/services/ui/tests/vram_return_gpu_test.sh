#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# kiln-suite: off (fills the graphics card for a minute: run it by its path, never beside a game)
# kiln.ui's vram_return.h on a real NVIDIA card (what is measured: vram_return_gpu_test.cpp). No game and no window.
# Exits 77 without Vulkan, an NVIDIA card or the extensions. Not part of run.sh: it fills the graphics card for a minute,
# so nothing else may use the card meanwhile. The second process ends with the first one.
#
#   tools/run exec <worktree> --need gpu -- bash native/services/ui/tests/vram_return_gpu_test.sh --mode rule [options]
#   ... vram_return_gpu_test.sh --proton <prefix of its own> --mode rule [options]    the Windows program under Proton
#   ... vram_return_gpu_test.sh --build-only | --build-win
#
# KILN_PROTON_WINE: the Proton to use (its files/bin/wine).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${KILN_OUT:=$here/../../../build}"
out=$KILN_OUT/vram-return-gpu-test
mkdir -p "$out"

vk_inc="$here/../../../third_party/imgui/vulkan-headers/include"

build_linux() {
    g++ -std=c++20 -O2 -Wall -Wextra -Wno-missing-field-initializers -pthread \
        -I"$vk_inc" "$here/vram_return_gpu_test.cpp" -ldl -o "$out/vram_return_gpu_test"
}

build_win() {
    local xwin="${XWIN_ROOT:-$HOME/.cache/cargo-xwin/xwin}"
    if [[ ! -f "$xwin/sdk/include/um/windows.h" ]]; then
        echo "vram_return: no xwin Windows SDK under $xwin" >&2
        exit 1
    fi
    clang-cl --target=x86_64-pc-windows-msvc -fuse-ld=lld-link -Wno-msvc-not-found \
        /nologo /std:c++20 /O2 /W4 -Wno-missing-field-initializers /MT /EHsc \
        /imsvc "$xwin/crt/include" \
        /imsvc "$xwin/sdk/include/ucrt" \
        /imsvc "$xwin/sdk/include/um" \
        /imsvc "$xwin/sdk/include/shared" \
        /I"$vk_inc" \
        "$here/vram_return_gpu_test.cpp" \
        "/Fe:$out/vram_return_gpu_test.exe" \
        "/Fo:$out/vram_return_gpu_test.obj" \
        /link /NOLOGO \
        "/libpath:$xwin/crt/lib/x86_64" \
        "/libpath:$xwin/sdk/lib/um/x86_64" \
        "/libpath:$xwin/sdk/lib/ucrt/x86_64" \
        kernel32.lib
}

case "${1:-}" in
    --build-only)
        build_linux
        echo "built: $out/vram_return_gpu_test"
        exit 0
        ;;
    --build-win)
        build_win
        echo "built: $out/vram_return_gpu_test.exe"
        exit 0
        ;;
    --proton)
        shift
        pfx="${1:?pass isolated Wine/Proton prefix path after --proton}"
        shift
        if [[ ! -f $(g++ -print-file-name=libvulkan.so.1) ]]; then
            echo "vram_return: no Vulkan loader here: skipped"
            exit 77
        fi
        build_win
        proton_wine="${KILN_PROTON_WINE:-$HOME/.local/share/Steam/compatibilitytools.d/GE-Proton11-11-x86_64/files/bin/wine}"
        if [[ ! -x "$proton_wine" ]]; then
            echo "vram_return: Proton wine binary not found at $proton_wine" >&2
            exit 1
        fi
        mkdir -p "$pfx"
        export WINEPREFIX="$pfx"
        export WINEDEBUG=-all
        export WINEDLLOVERRIDES="mscoree=;mshtml=;winedbg.exe=d"
        export PROTON_ENABLE_NVAPI=0
        [[ -f "$pfx/system.reg" ]] || "$proton_wine" wineboot -i >/dev/null 2>&1 || true
        timeout -k 10 300 "$proton_wine" "$out/vram_return_gpu_test.exe" "$@" | tr -d '\r'
        exit "${PIPESTATUS[0]}"
        ;;
esac

if [[ ! -f $(g++ -print-file-name=libvulkan.so.1) ]]; then
    echo "vram_return: no Vulkan loader here: skipped"
    exit 77
fi
build_linux
timeout -k 10 300 "$out/vram_return_gpu_test" "$@"
