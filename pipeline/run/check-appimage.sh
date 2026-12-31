#!/usr/bin/env bash
# The AppImage of one launcher kind starts here and passes its own --selftest, on a display, a home and a data folder of its own. It also
# carries every GStreamer plugin that clips need (tools/launcher/appimage-media.sh): without them WebKitGTK plays none.
# usage: check-appimage.sh linux direct | nexus/linux nexus
set -euo pipefail
source pipeline/run/runtime-version.sh
source pipeline/run/private-display.sh
mkdir "$TMPDIR"/{home,data,tmp}
app=$(launcher "$1" _amd64.AppImage)
code=0
env -i PATH=/usr/bin:/bin PIPE_MARK="$PIPE_MARK" HOME="$TMPDIR/home" TMPDIR="$TMPDIR/tmp" XDG_RUNTIME_DIR="$TMPDIR/tmp" DISPLAY="$DISPLAY" \
  KILN_DATA_DIR="$TMPDIR/data" KILN_STEAM_ROOTS="$TMPDIR/steam" \
  dbus-run-session -- "$app" --selftest --out "$TMPDIR/selftest.json" || code=$?
[[ -s $TMPDIR/selftest.json ]] || { echo "the AppImage ended $code and left no --selftest report"; exit 1; }
python3 -I pipeline/run/selftest-report.py "$TMPDIR/selftest.json" "$2" "$version"
((code == 0)) || { echo "the AppImage's --selftest ended $code"; exit 1; }
source tools/launcher/appimage-media.sh
mkdir "$TMPDIR/media"
(cd "$TMPDIR/media" && for f in 'usr/lib/gstreamer-1.0/*' 'usr/lib/libvpx.so*'; do env -u APPIMAGE_EXTRACT_AND_RUN "$app" --appimage-extract "$f" >/dev/null; done)
for p in "${appimage_media_plugins[@]}"; do
  [[ -f $TMPDIR/media/squashfs-root/usr/lib/gstreamer-1.0/libgst$p.so ]] || { echo "the AppImage lacks GStreamer's plugin $p: clips would not play"; exit 1; }
done
compgen -G "$TMPDIR/media/squashfs-root/usr/lib/libvpx.so*" >/dev/null || { echo "the AppImage lacks libvpx: clips would not play"; exit 1; }
