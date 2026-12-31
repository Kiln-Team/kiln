# Sourced by build-linux.sh: the GStreamer plugins the AppImage carries, so WebKitGTK plays the clips of mod pages.
# The AppImage's AppRun points GStreamer at $APPDIR/usr/lib/gstreamer-1.0 and nowhere else, and Tauri fills that folder only
# with its whole media framework (every plugin of the build machine). Without autoaudiosink and appsrc there, WebKitGTK
# 2.50's web process aborts at the first <video> or <audio> with a source. So: what a silent VP8 WebM needs, and nothing more.
# linuxdeploy adds the libraries these link (libvpx, libgstriff); notices.py names their packages.
appimage_media_plugins=(coreelements playback typefindfunctions app audioconvert audioresample volume autodetect matroska vpx)

# appimage_media_files: prints the JSON for Tauri's bundle.linux.appimage.files. Fails when the build machine lacks one.
appimage_media_files() {
  local d dir="" p out="" plugins=("${appimage_media_plugins[@]}")
  for d in /usr/lib/x86_64-linux-gnu /usr/lib64 /usr/lib; do
    [[ -f $d/gstreamer-1.0/libgstcoreelements.so ]] && { dir=$d/gstreamer-1.0; break; }
  done
  # one plugin since GStreamer 1.22, two before (Ubuntu 22.04)
  if [[ -f $dir/libgstvideoconvertscale.so ]]; then plugins+=(videoconvertscale); else plugins+=(videoconvert videoscale); fi
  for p in "${plugins[@]}"; do
    [[ -n $dir && -f $dir/libgst$p.so ]] || {
      echo "the AppImage needs GStreamer's plugin $p to play clips: install gstreamer1.0-plugins-base and gstreamer1.0-plugins-good (Arch: gst-plugins-base, gst-plugins-good)" >&2
      return 1
    }
    out+=",\"/usr/lib/gstreamer-1.0/libgst$p.so\":\"$dir/libgst$p.so\""
  done
  printf '{%s}' "${out#,}"
}
