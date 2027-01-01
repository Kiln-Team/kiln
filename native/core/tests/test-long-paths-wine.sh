#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Process-wide long-path support (native/core/src/long_paths.h) on the Windows code path under headless Wine:
# built with clang-cl against the xwin SDK. No game, no CMake. Under Wine, long paths already work before the PEB
# flag is set, so this verifies that kiln_enable_long_paths() does no harm and all Win32/std::filesystem calls work
# on 259-, 260- and 305-character paths and >248-character directories; the test prints what Wine cannot prove
# (real-Windows pre-flag refusal is proven on native Windows win1).
#   native/core/tests/test-long-paths-wine.sh
# Output: $KILN_OUT/long-paths-wine when KILN_OUT is set, else a private temporary directory removed on exit.
# The Wine prefix: $KILN_WINEPREFIX when set, else <output>/pfx (an inherited WINEPREFIX is ignored).
# With KILN_BUILD_ONLY=1 it stops after building long_paths_win_test.exe.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
if [[ -n ${KILN_OUT:-} ]]; then
  out=$KILN_OUT/long-paths-wine
  mkdir -p "$out"
else
  out=$(mktemp -d "${TMPDIR:-/tmp}/kiln-long-paths-wine.XXXXXX")
  trap 'rm -rf "$out"' EXIT
fi
xwin=${XWIN_ROOT:-$HOME/.cache/cargo-xwin/xwin}
[[ -d $xwin/crt/include ]] || { printf 'No xwin SDK under %s; run `cargo xwin env` once\n' "$xwin" >&2; exit 2; }
inc=(-imsvc "$xwin/crt/include" -imsvc "$xwin/sdk/include/ucrt" -imsvc "$xwin/sdk/include/um" -imsvc "$xwin/sdk/include/shared")
libdirs=(-libpath:"$xwin/crt/lib/x86_64" -libpath:"$xwin/sdk/lib/um/x86_64" -libpath:"$xwin/sdk/lib/ucrt/x86_64")
cl=(clang-cl --target=x86_64-pc-windows-msvc /std:c++20 /EHsc /W4 /WX /O1 /MT -Wno-msvc-not-found -fuse-ld=lld "${inc[@]}"
    /DUNICODE /D_UNICODE /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS -I"$here/../src")
"${cl[@]}" "$here/long_paths_win_test.cpp" /Fe:"$out/long_paths_win_test.exe" /link "${libdirs[@]}" >/dev/null
[[ ${KILN_BUILD_ONLY:-} == 1 ]] && exit 0
out=$(cd "$out" && pwd)
export WINEPREFIX=${KILN_WINEPREFIX:-$out/pfx}
mkdir -p "$WINEPREFIX"
unset DISPLAY
export WAYLAND_DISPLAY=kiln-no-display WINEDLLOVERRIDES=winedbg.exe=d WINEDEBUG=-all
[[ -f $WINEPREFIX/system.reg ]] || timeout 120s wine wineboot -i >/dev/null 2>&1
rm -rf "$out/scratch"
mkdir -p "$out/scratch"
scratch_win=$(winepath -w "$out/scratch" 2>/dev/null)
set +e
( cd "$out" && timeout 180s wine long_paths_win_test.exe "$scratch_win" )
rc=$?
timeout 60s wineserver -w
set -e
rm -rf "$out/scratch"
exit $rc
