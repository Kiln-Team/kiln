//! What the mods' files are now, for [`super::modded::compare`]: by their content, since the game and a cook write files again
//! that say the same.
//!
//! The status asks every minute and whenever the window gets the focus, so a file is read again only when it changed:
//! its sha256 is remembered by [`crate::filecache`] (size, time, file ID and change time; kept across launcher starts).
//! Packages (up to about 10 GB) are never read whole: their size, time and directory say which they are. A runtime
//! export (`content-definitions.json`) counts without its top-level `"written"` stamp. What cannot be read is never
//! remembered: the next look tries again.

use super::mod_tree::{read_capped, Unread};
use crate::filecache::{self, FileKey};
use serde_json::Value;
use std::cell::RefCell;
use std::collections::{BTreeMap, HashMap};
use std::path::{Path, PathBuf};
use std::rc::Rc;
use std::sync::{LazyLock, Mutex};
use std::time::{SystemTime, UNIX_EPOCH};

/// Maximum export file size parsed as JSON to strip `"written"`.
const MAX_EXPORT_PARSE: u64 = 256 << 20;
/// Cap the in-memory cache so long-running sessions stay bounded.
const MAX_CACHE_ENTRIES: usize = 16_384;

/// What tells that a file is unchanged: its [`FileKey`], or on a drive that gives none (exFAT and some network drives on
/// Windows) its size and time.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Stamp {
    Key(FileKey),
    Time(u64, Option<SystemTime>),
}

impl Stamp {
    /// None: no such file.
    fn of(path: &Path) -> Option<Stamp> {
        #[cfg(windows)]
        if let Some(key) = FileKey::of(path) {
            return Some(Stamp::Key(key));
        }
        let m = std::fs::metadata(path).ok().filter(|m| m.is_file())?;
        Some(FileKey::from_metadata(&m).map_or_else(|| Stamp::Time(m.len(), m.modified().ok()), Stamp::Key))
    }
}

/// Digests that [`filecache`] does not keep: the exports' (without their stamp), and those of files without a key.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
enum CacheKind {
    Raw,
    Export,
}

type Cache = HashMap<(PathBuf, CacheKind), (Stamp, String)>;
static CACHE: LazyLock<Mutex<Cache>> = LazyLock::new(Default::default);

#[cfg(test)]
static COMPUTE_COUNTS: LazyLock<Mutex<HashMap<PathBuf, usize>>> = LazyLock::new(Default::default);

#[cfg(test)]
pub(super) fn compute_count_for(path: &Path) -> usize {
    COMPUTE_COUNTS.lock().unwrap_or_else(|e| e.into_inner()).get(path).copied().unwrap_or(0)
}

fn count(_path: &Path) {
    #[cfg(test)]
    {
        *COMPUTE_COUNTS.lock().unwrap_or_else(|e| e.into_inner()).entry(_path.to_path_buf()).or_default() += 1;
    }
}

fn cached(path: &Path, kind: CacheKind, stamp: Stamp, compute: impl FnOnce(&Path) -> Option<String>) -> Option<String> {
    let key = (path.to_path_buf(), kind);
    if let Some((have, digest)) = CACHE.lock().unwrap_or_else(|e| e.into_inner()).get(&key)
        && *have == stamp
    {
        return Some(digest.clone());
    }
    count(path);
    let digest = compute(path)?;
    // only when the file did not change while it was read
    if Stamp::of(path) == Some(stamp) {
        let mut map = CACHE.lock().unwrap_or_else(|e| e.into_inner());
        if map.len() >= MAX_CACHE_ENTRIES && !map.contains_key(&key) {
            map.clear();
        }
        map.insert(key, (stamp, digest.clone()));
    }
    Some(digest)
}

/// The sha256 of a file's content. None: it cannot be read now.
fn digest(path: &Path, stamp: Stamp) -> Option<String> {
    match stamp {
        Stamp::Key(key) => filecache::known(path, key).or_else(|| {
            count(path);
            filecache::sha256_of(path, Some(key)).ok()
        }),
        Stamp::Time(..) => cached(path, CacheKind::Raw, stamp, |p| crate::hash::sha256_file_io(p).ok().map(|(h, _)| h)),
    }
}

/// `<path>|<size>|<time>`, for a file that cannot be read.
fn time_line(path: &Path) -> Option<String> {
    let m = std::fs::metadata(path).ok()?;
    let at = m.modified().ok().and_then(|t| t.duration_since(UNIX_EPOCH).ok()).unwrap_or_default();
    Some(format!("{}|{}|t:{}.{}\n", path.display(), m.len(), at.as_secs(), at.subsec_nanos()))
}

/// The line of a regular file: its content. None: no such file.
pub(super) fn content_line(path: &Path) -> Option<String> {
    match digest(path, Stamp::of(path)?) {
        Some(h) => Some(format!("{}|sha256:{h}\n", path.display())),
        None => time_line(path),
    }
}

/// The line of a runtime export (`content-definitions.json`): its content without the top-level `"written"` stamp.
pub(super) fn export_line(path: &Path) -> Option<String> {
    match cached(path, CacheKind::Export, Stamp::of(path)?, hash_export) {
        Some(h) => Some(format!("{}|sha256:{h}\n", path.display())),
        None => time_line(path),
    }
}

fn hash_export(path: &Path) -> Option<String> {
    if std::fs::metadata(path).ok()?.len() > MAX_EXPORT_PARSE {
        return crate::hash::sha256_file_io(path).ok().map(|(h, _)| h);
    }
    let bytes = std::fs::read(path).ok()?;
    let parsed = serde_json::from_slice::<Value>(&bytes).ok().or_else(|| {
        let text = String::from_utf8_lossy(&bytes);
        super::modded::parse_jsonc(text.trim_start_matches('\u{feff}')).ok()
    });
    if let Some(Value::Object(mut obj)) = parsed {
        obj.remove("written");
        if let Ok(canon) = serde_json::to_vec(&Value::Object(obj)) {
            return Some(crate::hash::sha256_hex(&canon));
        }
    }
    Some(crate::hash::sha256_hex(&bytes))
}

/// The line of a `.kiln` package: its size, time and directory (every entry's name, size and CRC). The time counts too:
/// a package that was damaged and is installed again has the same size and directory, and neither the game nor a cook
/// writes a package.
pub(super) fn package_line(path: &Path) -> Option<String> {
    let line = time_line(path)?;
    Some(match crate::mod_package::directory_hash(path) {
        Some(h) => format!("{}|pkg:{h}\n", line.trim_end()),
        None => line,
    })
}

// ---------------------------------------------------------------- what a build read

/// What [`Reads`] notes of a file that is not there or could not be read.
const UNREAD: &str = "-";
/// ... and of one over the size its reader takes: `len:<size>`.
const TOO_LARGE: &str = "len:";

/// The files outside packages one build of the overlay read, each with what it was then: its content's sha256, [`UNREAD`]
/// or [`TOO_LARGE`]. The overlay keeps them (`ModdedInfo::read`), so a change of any file a mod names (a look's model, a
/// picture in a folder of its own) is seen, and one that was locked for a moment is read again. The first look counts.
#[derive(Debug, Clone, Default)]
pub(super) struct Reads(Rc<RefCell<BTreeMap<String, String>>>);

impl Reads {
    /// [`read_capped`], noted.
    pub(super) fn read(&self, path: &Path, max: u64) -> Result<Vec<u8>, Unread> {
        self.read_at(path, path, max)
    }

    /// [`Reads::read`] of `path`, which is really at `at` (its links resolved).
    pub(super) fn read_at(&self, path: &Path, at: &Path, max: u64) -> Result<Vec<u8>, Unread> {
        let key = FileKey::of(path);
        let got = read_capped(at, max);
        self.note(path, || match &got {
            Ok(bytes) => key.and_then(|k| filecache::known(path, k)).unwrap_or_else(|| {
                let sha = crate::hash::sha256_hex(bytes);
                filecache::remember(path, key, &sha);
                sha
            }),
            Err(_) => size_of(at).filter(|n| *n > max).map_or_else(|| UNREAD.to_string(), |n| format!("{TOO_LARGE}{n}")),
        });
        got
    }

    /// Notes that `path` is not there, or could not be read.
    pub(super) fn unread(&self, path: &Path) {
        self.note(path, || UNREAD.to_string());
    }

    fn note(&self, path: &Path, what: impl FnOnce() -> String) {
        // a name that is no Unicode text would not come back from JSON as it was, and never match
        let Some(name) = path.to_str() else { return };
        if !self.0.borrow().contains_key(name) {
            let what = what();
            self.0.borrow_mut().insert(name.to_string(), what);
        }
    }

    pub(super) fn all(&self) -> BTreeMap<String, String> {
        self.0.borrow().clone()
    }
}

fn size_of(path: &Path) -> Option<u64> {
    std::fs::metadata(path).ok().filter(|m| m.is_file()).map(|m| m.len())
}

/// The files of `read` ([`Reads::all`]) that are no longer what they were, a line each.
pub(super) fn changed(read: &BTreeMap<String, String>) -> String {
    let mut out = String::new();
    for (name, was) in read {
        let path = Path::new(name);
        let now = if was.starts_with(TOO_LARGE) {
            size_of(path).map(|n| format!("{TOO_LARGE}{n}"))
        } else {
            Stamp::of(path).and_then(|stamp| digest(path, stamp))
        };
        let now = now.as_deref().unwrap_or(UNREAD);
        if now != was {
            out.push_str(&format!("{name}|{now}\n"));
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tmp(tag: &str) -> PathBuf {
        let p = std::env::temp_dir().join(format!("kiln-modded-fp-{tag}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&p);
        std::fs::create_dir_all(&p).unwrap();
        p
    }

    #[test]
    fn a_file_that_could_not_be_read_is_asked_again() {
        let root = tmp("locked");
        let f = root.join("report.json");
        std::fs::write(&f, b"{}").unwrap();
        let stamp = Stamp::of(&f).unwrap();
        assert_eq!(cached(&f, CacheKind::Export, stamp, |_| None), None);
        assert_eq!(cached(&f, CacheKind::Export, stamp, |_| Some("read".into())).as_deref(), Some("read"), "a failure is not remembered");
        assert_eq!(cached(&f, CacheKind::Export, stamp, |_| None).as_deref(), Some("read"), "a digest is, while the file is unchanged");
        std::fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn what_a_build_read_is_unchanged_until_its_files_change() {
        let root = tmp("reads");
        let put = |name: &str, b: &[u8]| {
            std::fs::write(root.join(name), b).unwrap();
            root.join(name)
        };
        let (model, large, gone) = (put("model.glb", b"model"), put("large.png", b"0123456789"), root.join("gone.bin"));
        let locked = put("locked.png", b"locked");
        let reads = Reads::default();
        assert_eq!(reads.read(&model, 8).unwrap(), b"model");
        assert!(reads.read(&large, 8).is_err());
        assert!(reads.read(&gone, 8).is_err());
        let all = reads.all();
        assert_eq!(all[model.to_str().unwrap()], crate::hash::sha256_hex(b"model"));
        assert_eq!((all[large.to_str().unwrap()].as_str(), all[gone.to_str().unwrap()].as_str()), ("len:10", UNREAD));
        assert_eq!(changed(&all), "", "nothing changed: a file that is too large or missing is no reason to build again");

        // another process held the file while the build ran, and does not now
        assert!(reads.read_at(&locked, &gone, 8).is_err());
        assert_eq!(changed(&reads.all()).lines().count(), 1);

        put("model.glb", b"another"); // not of the same size: two writes in one tick of the clock have one time
        put("large.png", b"small");
        put("gone.bin", b"here");
        assert_eq!(changed(&all).lines().count(), 3, "{}", changed(&all));
        std::fs::remove_dir_all(&root).unwrap();
    }
}
