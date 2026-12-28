//! `<data>/updates/crucible/`: what the client keeps between runs. Nothing in it is trusted: a file that is too large,
//! no plain file or broken is thrown away, a link in its place is removed and never followed, and signed files are
//! checked again every time they are read. Each folder is bounded; the oldest files go first.

use crate::paths::DataDirs;
use crate::util::LockedFile;
use crate::{Error, Result};
use serde::Serialize;
use serde::de::DeserializeOwned;
use std::path::{Path, PathBuf};
use std::time::{Duration, SystemTime};

/// Bounds of one folder of the cache.
pub struct Bound {
    pub files: usize,
    pub bytes: u64,
    /// Files written longer ago are dropped too.
    pub age: Option<Duration>,
}

pub const RECORDS: Bound = Bound { files: 256, bytes: 16 * 1024 * 1024, age: None };
/// Answers are used for minutes, so none stays for longer.
pub const ANSWERS: Bound = Bound { files: 32, bytes: 4 * 1024 * 1024, age: Some(Duration::from_secs(5 * 60)) };
/// The catalog's pages: also what is shown, with its age, when the site cannot be asked.
pub const BROWSE: Bound = Bound { files: 300, bytes: 24 * 1024 * 1024, age: Some(Duration::from_secs(14 * 24 * 3600)) };
/// What a write leaves behind when Kiln is killed in the middle of it (`util::write_atomic_exclusive`).
const TEMP_SUFFIX: &str = ".kiln-tmp";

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

    /// A folder of the cache (`""`: the cache itself). A link or a file in its place is removed, not what the link
    /// leads to: only Kiln's own folder is read, written or emptied.
    fn own_folder(&self, folder: &str) -> PathBuf {
        let path = self.path(folder);
        for place in [&self.root, &path] {
            if std::fs::symlink_metadata(place).is_ok_and(|m| !m.is_dir()) {
                drop_file(place);
            }
        }
        path
    }

    fn own_path(&self, name: &str) -> PathBuf {
        let (folder, file) = name.rsplit_once('/').unwrap_or(("", name));
        self.own_folder(folder).join(file)
    }

    /// The bytes of a kept file of at most `max`; anything else there is removed. A file that cannot be read just now
    /// (Windows, while another launcher replaces it) stays.
    pub fn read(&self, name: &str, max: u64) -> Option<Vec<u8>> {
        let path = self.own_path(name);
        let meta = std::fs::symlink_metadata(&path).ok()?;
        if !meta.is_file() || meta.len() > max {
            drop_file(&path);
            return None;
        }
        match crate::quick::read_in_memory(&path) {
            Ok(b) if b.len() as u64 <= max => Some(b),
            Ok(_) => {
                drop_file(&path);
                None
            }
            Err(_) => None,
        }
    }

    pub fn write(&self, name: &str, bytes: &[u8]) -> Result<()> {
        crate::util::write_atomic_exclusive(&self.own_path(name), bytes)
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
        std::fs::read_dir(self.own_folder(folder))
            .into_iter()
            .flatten()
            .flatten()
            .filter_map(|e| e.file_name().into_string().ok())
            .collect()
    }

    /// Keeps a folder within its bound.
    pub fn trim(&self, folder: &str, bound: &Bound) {
        let mut files: Vec<(SystemTime, u64, PathBuf)> = std::fs::read_dir(self.own_folder(folder))
            .into_iter()
            .flatten()
            .flatten()
            .filter_map(|e| {
                let m = std::fs::symlink_metadata(e.path()).ok()?;
                m.is_file().then(|| (m.modified().unwrap_or(SystemTime::UNIX_EPOCH), m.len(), e.path()))
            })
            .collect();
        // newest first: what stays is what was written last
        files.sort_by_key(|f| std::cmp::Reverse(f.0));
        let mut bytes = 0u64;
        for (i, (written, len, path)) in files.into_iter().enumerate() {
            bytes = bytes.saturating_add(len);
            if i >= bound.files || bytes > bound.bytes || bound.age.is_some_and(|age| older(written, age)) {
                drop_file(&path);
            }
        }
    }

    /// Drops what writes that were killed left in the cache's own folder ([`Cache::trim`] sees to the others).
    pub fn drop_leftovers(&self) {
        for name in self.names("").into_iter().filter(|n| n.ends_with(TEMP_SUFFIX)) {
            let path = self.path(&name);
            // a younger one may be another launcher's, at work
            if std::fs::symlink_metadata(&path).and_then(|m| m.modified()).is_ok_and(|t| older(t, Duration::from_secs(3600))) {
                drop_file(&path);
            }
        }
    }

    /// Holds one of the cache's locks across threads and processes.
    pub fn lock(&self, name: &str) -> Result<LockedFile> {
        let path = self.own_path(name);
        std::fs::create_dir_all(&self.root).map_err(crate::util::io_at(&self.root, "creating"))?;
        let file = std::fs::OpenOptions::new().create(true).truncate(false).write(true).open(&path).map_err(crate::util::io_at(&path, "opening"))?;
        file.lock().map_err(crate::util::io_at(&path, "locking"))?;
        Ok(LockedFile(file))
    }
}

/// Whether a file's time is longer ago than `age`; one from the future (the clock went back) is not.
fn older(written: SystemTime, age: Duration) -> bool {
    written.elapsed().is_ok_and(|e| e > age)
}

/// Removes a file, a folder with all that is in it, or a link (never what it leads to).
fn drop_file(path: &Path) {
    if std::fs::remove_file(path).is_ok() {
        return;
    }
    match std::fs::symlink_metadata(path) {
        Ok(m) if m.is_dir() => drop(std::fs::remove_dir_all(path)),
        // Windows removes a link to a folder as a folder
        Ok(_) => drop(std::fs::remove_dir(path)),
        Err(_) => {}
    }
}
