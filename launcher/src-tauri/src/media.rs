//! Clips in the Linux launcher (mod pages): WebKitGTK plays them through GStreamer. The AppImage carries the plugins they
//! need (tools/launcher/appimage-media.sh), and its AppRun names that folder and no other as the system's.
//!
//! GStreamer keeps a list of the plugins it found, by default in the user's cache, for every program of that user. The
//! AppImage's folder has another name at each start (its mount), so with that file each start of the launcher would
//! replace the desktop's list, and the next player or browser would look through all of its plugins again. So inside an
//! AppImage the launcher has a list of its own, made in its own process: GStreamer's helper for that is the host's, of
//! another version. A deb or rpm uses the system's plugins and its list, as every program there does.
use kiln_manage::hostenv::{MEDIA_SET, REGISTRY_FORK_VAR, REGISTRY_VAR};
use std::ffi::OsString;
use std::path::Path;

/// What to set, from the AppImage's folder, the user's cache folder and the environment. Nothing without the plugins, and
/// nothing when the player (or the launcher that started this one) already chose a list.
fn variables(appdir: Option<&Path>, cache: Option<&Path>, var: impl Fn(&str) -> Option<OsString>) -> Vec<(&'static str, OsString)> {
    let (Some(appdir), Some(cache)) = (appdir, cache) else { return Vec::new() };
    if !appdir.join("usr/lib/gstreamer-1.0").is_dir() || [REGISTRY_VAR, "GST_REGISTRY"].iter().any(|v| var(v).is_some()) {
        return Vec::new();
    }
    let mut out = vec![(REGISTRY_VAR, cache.join("gstreamer-1.0/kiln-launcher.bin").into_os_string())];
    if var(REGISTRY_FORK_VAR).is_none() {
        out.push((REGISTRY_FORK_VAR, "no".into()));
    }
    out
}

/// Before GTK and WebKit start, from main while it is the only thread; the web process inherits it. A program of the host
/// never gets these (kiln_manage::hostenv).
pub fn prepare() {
    let appdir = std::env::var_os("APPDIR");
    let cache = crate::fonthang::user_cache_dir(); // <cache>/fontconfig
    let set = variables(appdir.as_deref().map(Path::new), cache.as_deref().and_then(Path::parent), |v| std::env::var_os(v));
    if set.is_empty() {
        return;
    }
    let names: Vec<&str> = set.iter().map(|(k, _)| *k).collect();
    // SAFETY: main, before any thread exists (the caller's contract).
    unsafe {
        std::env::set_var(MEDIA_SET, names.join(","));
        for (k, v) in &set {
            std::env::set_var(k, v);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_an_appimage_with_plugins_gets_a_list_of_its_own() {
        let app = std::env::temp_dir().join(format!("kl-media-{}", std::process::id()));
        let cache = Path::new("/home/p/.cache");
        std::fs::create_dir_all(&app).unwrap();
        let none = |_: &str| None;
        assert!(variables(None, Some(cache), none).is_empty(), "a deb");
        assert!(variables(Some(&app), Some(cache), none).is_empty(), "an AppImage without plugins");
        std::fs::create_dir_all(app.join("usr/lib/gstreamer-1.0")).unwrap();
        assert!(variables(Some(&app), None, none).is_empty(), "no cache folder known");
        assert_eq!(
            variables(Some(&app), Some(cache), none),
            [(REGISTRY_VAR, OsString::from("/home/p/.cache/gstreamer-1.0/kiln-launcher.bin")), (REGISTRY_FORK_VAR, "no".into())]
        );
        for theirs in [REGISTRY_VAR, "GST_REGISTRY"] {
            assert!(variables(Some(&app), Some(cache), |v| (v == theirs).then(|| "/x".into())).is_empty(), "{theirs} is the player's");
        }
        assert_eq!(variables(Some(&app), Some(cache), |v| (v == REGISTRY_FORK_VAR).then(|| "yes".into())).len(), 1, "their fork setting stays");
        std::fs::remove_dir_all(&app).unwrap();
    }
}
