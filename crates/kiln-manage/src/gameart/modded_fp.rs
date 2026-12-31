//! Content-based fingerprint lines for [`super::modded::fingerprint_with_source`].
//!
//! Status polls run periodically and on every window focus, so regular files are hashed only when their `(size, mtime,
//! inode)` changes and the resulting digest is cached in memory. Big `.kiln` packages (up to ~10 GB) are never hashed
//! whole: their central-directory hash (`mod_package::directory_hash`) and byte length identify them without relying on
//! mtime, falling back to mtime only when the zip directory cannot be read. Runtime exports (`content-definitions.json`)
//! are hashed with their top-level `"written"` timestamp removed so rewriting the same definitions with a new stamp does
//! not invalidate the overlay.

use serde_json::Value;
use std::collections::HashMap;
use std::fs::Metadata;
use std::path::{Path, PathBuf};
use std::sync::{LazyLock, Mutex};
use std::time::UNIX_EPOCH;

/// Maximum export file size parsed as JSON to strip `"written"` (matches `modded::MAX_DATA`).
const MAX_EXPORT_PARSE: u64 = 256 << 20;
/// Cap the in-memory stat->hash cache so long-running sessions stay bounded.
const MAX_CACHE_ENTRIES: usize = 16_384;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
struct StatKey {
    len: u64,
    mtime_secs: i64,
    mtime_nanos: u32,
    ino: u64,
}

impl StatKey {
    fn of(m: &Metadata) -> Self {
        let (mtime_secs, mtime_nanos) = match m.modified().ok() {
            Some(t) => match t.duration_since(UNIX_EPOCH) {
                Ok(d) => (d.as_secs() as i64, d.subsec_nanos()),
                Err(e) => {
                    let d = e.duration();
                    (-(d.as_secs() as i64), d.subsec_nanos())
                }
            },
            None => (0, 0),
        };
        #[cfg(unix)]
        let ino = std::os::unix::fs::MetadataExt::ino(m);
        #[cfg(not(unix))]
        let ino = 0;
        Self { len: m.len(), mtime_secs, mtime_nanos, ino }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
enum CacheKind {
    Raw,
    Export,
}

#[derive(Debug, Clone, PartialEq, Eq, Hash)]
struct CacheKey {
    path: PathBuf,
    kind: CacheKind,
}

#[derive(Debug, Clone)]
struct CacheEntry {
    stat: StatKey,
    digest: Option<String>,
}

static CACHE: LazyLock<Mutex<HashMap<CacheKey, CacheEntry>>> = LazyLock::new(Default::default);

#[cfg(test)]
static COMPUTE_COUNTS: LazyLock<Mutex<HashMap<PathBuf, usize>>> = LazyLock::new(Default::default);

#[cfg(test)]
pub(super) fn compute_count_for(path: &Path) -> usize {
    COMPUTE_COUNTS
        .lock()
        .unwrap_or_else(|e| e.into_inner())
        .get(path)
        .copied()
        .unwrap_or(0)
}

fn cached_digest(path: &Path, kind: CacheKind, stat: StatKey, compute: impl FnOnce(&Path) -> Option<String>) -> Option<String> {
    let key = CacheKey { path: path.to_path_buf(), kind };
    {
        let map = CACHE.lock().unwrap_or_else(|e| e.into_inner());
        if let Some(entry) = map.get(&key)
            && entry.stat == stat
        {
            return entry.digest.clone();
        }
    }
    #[cfg(test)]
    {
        let mut counts = COMPUTE_COUNTS.lock().unwrap_or_else(|e| e.into_inner());
        *counts.entry(path.to_path_buf()).or_default() += 1;
    }
    let digest = compute(path);
    let mut map = CACHE.lock().unwrap_or_else(|e| e.into_inner());
    if map.len() >= MAX_CACHE_ENTRIES && !map.contains_key(&key) {
        map.clear();
    }
    map.insert(key, CacheEntry { stat, digest: digest.clone() });
    digest
}

fn time_fallback(path: &Path, stat: StatKey) -> String {
    format!("{}|{}|t:{}.{}\n", path.display(), stat.len, stat.mtime_secs, stat.mtime_nanos)
}

/// Content fingerprint line for a regular file, cached by `(size, mtime, inode)` so unchanged files are not re-read.
/// Falls back to `(size, mtime)` only if the file cannot be read.
pub(super) fn content_line(path: &Path) -> Option<String> {
    let meta = std::fs::metadata(path).ok()?;
    if !meta.is_file() {
        return None;
    }
    let stat = StatKey::of(&meta);
    let digest = cached_digest(path, CacheKind::Raw, stat, |p| crate::hash::sha256_file_io(p).ok().map(|(h, _)| h));
    Some(match digest {
        Some(h) => format!("{}|{}|sha256:{h}\n", path.display(), stat.len),
        None => time_fallback(path, stat),
    })
}

/// Content fingerprint line for a runtime export (`content-definitions.json`): hashes the JSON without its top-level
/// `"written"` timestamp (and without raw byte length, so a stamp of another length still matches), cached by stat.
pub(super) fn export_line(path: &Path) -> Option<String> {
    let meta = std::fs::metadata(path).ok()?;
    if !meta.is_file() {
        return None;
    }
    let stat = StatKey::of(&meta);
    let digest = cached_digest(path, CacheKind::Export, stat, |p| hash_export(p, stat.len));
    Some(match digest {
        Some(h) => format!("{}|sha256:{h}\n", path.display()),
        None => time_fallback(path, stat),
    })
}

fn hash_export(path: &Path, len: u64) -> Option<String> {
    if len > MAX_EXPORT_PARSE {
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

/// Fingerprint line for a `.kiln` package: byte length and zip central-directory hash (never hashing the whole package,
/// and independent of mtime). Falls back to mtime only when the zip directory cannot be read.
pub(super) fn package_line(path: &Path) -> Option<String> {
    let meta = std::fs::metadata(path).ok()?;
    if !meta.is_file() {
        return None;
    }
    let stat = StatKey::of(&meta);
    Some(match crate::mod_package::directory_hash(path) {
        Some(h) => format!("{}|{}|pkg:{h}\n", path.display(), stat.len),
        None => time_fallback(path, stat),
    })
}
