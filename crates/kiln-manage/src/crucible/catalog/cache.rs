//! `<data>/updates/crucible/`: what the client keeps between runs. Nothing in it is trusted: a file that is too large,
//! no plain file or unreadable is thrown away, and signed files are checked again every time they are read. Each
//! folder is bounded; the oldest files go first.

use crate::paths::DataDirs;
use crate::util::LockedFile;
use crate::{Error, Result};
use serde::Serialize;
use serde::de::DeserializeOwned;
use std::path::{Path, PathBuf};

/// Bounds of one folder of the cache.
pub struct Bound {
    pub files: usize,
    pub bytes: u64,
}

pub const RECORDS: Bound = Bound { files: 256, bytes: 16 * 1024 * 1024 };
pub const ANSWERS: Bound = Bound { files: 128, bytes: 8 * 1024 * 1024 };

pub struct Cache {
    root: PathBuf,
}

impl Cache {
    pub fn new(dirs: &DataDirs) -> Cache {
        Cache { root: crate::updates::root_of(dirs).join("crucible") }
    }

    pub fn path(&self, name: &str) -> PathBuf {
        self.root.join(name)
    }

    /// The bytes of a kept file of at most `max`; anything else there is removed.
    pub fn read(&self, name: &str, max: u64) -> Option<Vec<u8>> {
        let path = self.path(name);
        let meta = std::fs::symlink_metadata(&path).ok()?;
        if !meta.is_file() || meta.len() > max {
            drop_file(&path);
            return None;
        }
        match std::fs::read(&path) {
            Ok(b) if b.len() as u64 <= max => Some(b),
            _ => {
                drop_file(&path);
                None
            }
        }
    }

    pub fn write(&self, name: &str, bytes: &[u8]) -> Result<()> {
        crate::util::write_atomic_exclusive(&self.path(name), bytes)
    }

    /// A kept JSON file; one that does not read is removed.
    pub fn read_json<T: DeserializeOwned>(&self, name: &str, max: u64) -> Option<T> {
        let bytes = self.read(name, max)?;
        match serde_json::from_slice(&bytes) {
            Ok(v) => Some(v),
            Err(_) => {
                self.remove(name);
                None
            }
        }
    }

    pub fn write_json<T: Serialize>(&self, name: &str, value: &T) -> Result<()> {
        self.write(name, &serde_json::to_vec(value).map_err(Error::from)?)
    }

    pub fn remove(&self, name: &str) {
        drop_file(&self.path(name));
    }

    /// The names of the files in a folder of the cache.
    pub fn names(&self, folder: &str) -> Vec<String> {
        std::fs::read_dir(self.path(folder))
            .into_iter()
            .flatten()
            .flatten()
            .filter_map(|e| e.file_name().into_string().ok())
            .collect()
    }

    /// Keeps a folder within its bound.
    pub fn trim(&self, folder: &str, bound: &Bound) {
        let mut files: Vec<(std::time::SystemTime, u64, PathBuf)> = std::fs::read_dir(self.path(folder))
            .into_iter()
            .flatten()
            .flatten()
            .filter_map(|e| {
                let m = std::fs::symlink_metadata(e.path()).ok()?;
                m.is_file().then(|| (m.modified().unwrap_or(std::time::UNIX_EPOCH), m.len(), e.path()))
            })
            .collect();
        // newest first: what stays is what was written last
        files.sort_by_key(|f| std::cmp::Reverse(f.0));
        let mut bytes = 0u64;
        for (i, (_, len, path)) in files.into_iter().enumerate() {
            bytes = bytes.saturating_add(len);
            if i >= bound.files || bytes > bound.bytes {
                drop_file(&path);
            }
        }
    }

    /// Holds one of the cache's locks across threads and processes.
    pub fn lock(&self, name: &str) -> Result<LockedFile> {
        std::fs::create_dir_all(&self.root).map_err(crate::util::io_at(&self.root, "creating"))?;
        let path = self.path(name);
        let file = std::fs::OpenOptions::new().create(true).truncate(false).write(true).open(&path).map_err(crate::util::io_at(&path, "opening"))?;
        file.lock().map_err(crate::util::io_at(&path, "locking"))?;
        Ok(LockedFile(file))
    }
}

fn drop_file(path: &Path) {
    if std::fs::remove_file(path).is_err() && std::fs::symlink_metadata(path).is_ok_and(|m| m.is_dir()) {
        let _ = std::fs::remove_dir_all(path);
    }
}
