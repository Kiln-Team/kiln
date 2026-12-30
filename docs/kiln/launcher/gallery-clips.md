# Gallery clips

In a mod's description and in the opened picture, a clip plays by itself like a GIF: silent, in a loop and
only while it is on screen. Pause and Play are in the player controls and, on Steam Deck, on their own button.
What the player chose stays. With reduced motion, without a graphics card or while the window is in the background
a clip waits for Play. The thumbnail, card and banner are still images. If the system webview cannot decode VP8,
use **Open clip in browser**.

On Linux the AppImage carries the GStreamer plugins that decode the clips (`tools/launcher/appimage-media.sh`; a release
checks they are inside), and gives GStreamer a plugin list of its own (`launcher/src-tauri/src/media.rs`).
The deb and rpm use the system's: `gstreamer1.0-plugins-good`, on Fedora `gstreamer1-plugins-good`. Without them
WebKitGTK's page process aborts at the first `<video>` or `<audio>` with a source, so the launcher asks `canPlayType`
first and shows the still with **Open clip in browser**.

Creators upload animated GIFs, VP8 or VP9 WebM and H.264 MP4 under **Pictures** on kiln.nexus.
Use **Page text** to insert a processed item at the cursor, preview it and save. The site strips audio.
Files can be up to 8 MiB, 1920 × 1080 or the portrait equivalent, 0.1–15 seconds and 2–900 frames.
Up to 6 clips fit in a project's gallery and up to 12 clips may be submitted per account per day.

The markup `![Scene description](media:img_aaaaaaaaaaaaaaaaaaaaaaaaaa)` refers to a gallery ID.
Only the first 12 visible references embed. A removed item leaves its label. Links to third-party sites
stay links. The launcher uses public, cleaned files on the catalog CDN. View private previews in the
site editor. Older launcher versions show the still poster.
