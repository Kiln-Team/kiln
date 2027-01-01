// SPDX-License-Identifier: MIT
//! A mod's own files as the Editor's art reads them ([`super::modded`], [`super::modded_looks`]): from its folder, or
//! straight from its packaged `.kiln` ([`crate::mod_package::Reader`]: the checks an install makes, then one entry at a
//! time; nothing is unpacked, and the file is not kept open). Paths are relative to the mod, with forward slashes in a
//! package, where upper and lower case count alike as in a folder on Windows.

use super::modded_fp::Reads;
use crate::mod_package::Reader;
use crate::modpack::pack::fold_name;
use std::cell::RefCell;
use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::rc::Rc;

/// The largest kiln.mod.json looked at before a package is opened.
const MAX_MANIFEST: u64 = 4 << 20;

/// The most read of one package for one overlay: one entry at a time, so this bounds the time and not the memory. Mods
/// come up to about 10 GB, and a picture two materials use may be read twice.
const MAX_READ: u64 = 16 << 30;

/// Whether the mod at `path` is a packaged one.
pub(super) fn is_package(path: &Path) -> bool {
    crate::mod_package::is_package(path) && !path.is_dir()
}

/// A package's entry names and kiln.mod.json, unchecked ([`crate::mod_package::peek`]).
pub(super) fn peek(path: &Path) -> Option<(Vec<String>, Option<serde_json::Value>)> {
    let (names, manifest) = crate::mod_package::peek(path, MAX_MANIFEST)?;
    Some((names, manifest.and_then(|b| super::modded::parse_jsonc(&crate::manifest::decode_text(&b)).ok())))
}

/// Whether a package's entry `name` is content: what makes `content/` and `assets/assets.json` of a folder.
pub(super) fn is_content(name: &str) -> bool {
    let name = fold_name(name);
    name.starts_with("content/") || name == "assets/assets.json"
}

/// A relative path that stays inside the mod (no `..` out, not absolute, no drive), with forward slashes.
pub(super) fn inside(rel: &str) -> Option<String> {
    let mut parts: Vec<&str> = Vec::new();
    let p = rel.replace('\\', "/");
    if p.starts_with('/') || p.contains(':') {
        return None;
    }
    for seg in p.split('/') {
        match seg {
            "" | "." => {}
            ".." => {
                parts.pop()?;
            }
            s => parts.push(s),
        }
    }
    (!parts.is_empty()).then(|| parts.join("/"))
}

/// Why a file of a mod was not read.
#[derive(Debug, Clone, PartialEq, Eq)]
pub(super) struct Unread {
    /// In words for the player.
    pub(super) why: String,
    /// It is over a size Kiln reads (`tooLarge` in `looks.json`).
    pub(super) too_large: bool,
}

impl From<String> for Unread {
    fn from(why: String) -> Self {
        Unread { why, too_large: false }
    }
}

/// A file's bytes when it is a file of at most `max` bytes (read through `take`, so a file that grows meanwhile is
/// still cut off); `Err` says why not.
pub(super) fn read_capped(path: &Path, max: u64) -> Result<Vec<u8>, Unread> {
    use std::io::Read;
    let f = std::fs::File::open(path).map_err(|e| e.to_string())?;
    if !f.metadata().map_err(|e| e.to_string())?.is_file() {
        return Err("not a file".to_string().into());
    }
    let mut b = Vec::new();
    f.take(max + 1).read_to_end(&mut b).map_err(|e| e.to_string())?;
    if b.len() as u64 > max {
        return Err(Unread { why: format!("larger than {} MB", (max >> 20).max(1)), too_large: true });
    }
    Ok(b)
}

pub(super) enum ModTree {
    Folder {
        dir: PathBuf,
        /// The folder with every link and junction resolved.
        root: Option<PathBuf>,
        /// Notes what is read of it.
        reads: Reads,
    },
    Package {
        path: PathBuf,
        reader: RefCell<Reader>,
    },
}

impl ModTree {
    /// The mod at `path` (its folder or its `.kiln`). `Err`: why the package cannot be read, in words for the player.
    fn open(path: &Path, stop: &dyn Fn() -> bool, reads: &Reads) -> Result<ModTree, String> {
        if !is_package(path) {
            return Ok(ModTree::Folder { dir: path.to_path_buf(), root: std::fs::canonicalize(path).ok(), reads: reads.clone() });
        }
        match Reader::open(path, stop) {
            Ok(reader) => Ok(ModTree::Package { path: path.to_path_buf(), reader: RefCell::new(reader.reading(MAX_READ)) }),
            Err(e) => Err(format!(
                "{}: Kiln could not read this packaged mod, so the Editor shows nothing from it ({}). Install the mod again.",
                path.display(),
                e.message
            )),
        }
    }

    /// The package's file; none for a folder.
    pub(super) fn package(&self) -> Option<&Path> {
        match self {
            ModTree::Folder { .. } => None,
            ModTree::Package { path, .. } => Some(path),
        }
    }

    /// The names of a package's files; none for a folder.
    fn entries(&self) -> Vec<String> {
        match self {
            ModTree::Folder { .. } => Vec::new(),
            ModTree::Package { reader, .. } => reader.borrow().files().keys().cloned().collect(),
        }
    }

    /// The files directly in `sub` (`""`: the top) with the extension `ext` (any case), as `sub/name`, sorted.
    pub(super) fn list(&self, sub: &str, ext: &str) -> Vec<String> {
        let has_ext = |name: &str| Path::new(name).extension().is_some_and(|x| x.eq_ignore_ascii_case(ext));
        let joined = |name: &str| if sub.is_empty() { name.to_string() } else { format!("{sub}/{name}") };
        let mut out: Vec<String> = match self {
            ModTree::Folder { dir, .. } => std::fs::read_dir(dir.join(sub))
                .into_iter()
                .flatten()
                .flatten()
                .filter(|e| e.path().is_file())
                .map(|e| e.file_name().to_string_lossy().into_owned())
                .filter(|n| has_ext(n))
                .map(|n| joined(&n))
                .collect(),
            ModTree::Package { .. } => {
                let prefix = fold_name(&joined(""));
                self.entries()
                    .into_iter()
                    .filter(|n| fold_name(n).strip_prefix(&prefix).is_some_and(|rest| !rest.contains('/') && has_ext(rest)))
                    .collect()
            }
        };
        out.sort();
        out
    }

    /// How a problem names the file `rel`.
    pub(super) fn shown(&self, rel: &str) -> String {
        match self {
            ModTree::Folder { dir, .. } => dir.join(rel).display().to_string(),
            ModTree::Package { path, .. } => format!("{}: {rel}", path.display()),
        }
    }

    /// Whether `rel` is a file of the mod. A folder mod's `rel` is taken as written (it may lead anywhere the folder's
    /// files do); a package has only its own entries.
    pub(super) fn has(&self, rel: &Path) -> bool {
        match self {
            ModTree::Folder { dir, reads, .. } => {
                let at = dir.join(rel);
                let there = at.is_file();
                if !there {
                    reads.unread(&at);
                }
                there
            }
            ModTree::Package { reader, .. } => inside(&rel.to_string_lossy()).is_some_and(|r| reader.borrow().find(&r).is_some()),
        }
    }

    /// The bytes of `rel` ([`ModTree::has`]) when it is at most `max` bytes.
    pub(super) fn read(&self, rel: &Path, max: u64) -> Result<Vec<u8>, Unread> {
        match self {
            ModTree::Folder { dir, reads, .. } => reads.read(&dir.join(rel), max),
            ModTree::Package { reader, .. } => {
                let name = inside(&rel.to_string_lossy()).ok_or_else(|| "not a file of the package".to_string())?;
                let mut reader = reader.borrow_mut();
                let too_large = reader.too_large(&name, max);
                reader.read(&name, max).map_err(|e| Unread { why: e.message, too_large })
            }
        }
    }

    /// [`ModTree::read`] of a path a mod's file names (already [`inside`]), only when it really is in the mod: a symlink or
    /// a junction anywhere on its way that leads out of a mod's folder refuses it. `Err(None)`: not a file of the mod.
    pub(super) fn read_inside(&self, rel: &str, max: u64) -> Result<Vec<u8>, Option<Unread>> {
        match self {
            ModTree::Folder { dir, root, reads } => {
                let at = dir.join(rel);
                let real = std::fs::canonicalize(&at).ok();
                if real.as_ref().is_some_and(|r| !root.as_ref().is_some_and(|root| r.starts_with(root))) {
                    return Err(None); // whatever it holds
                }
                match real.filter(|r| r.is_file()) {
                    Some(real) => reads.read_at(&at, &real, max).map_err(Some),
                    None => {
                        if !at.is_file() {
                            reads.unread(&at);
                        }
                        Err(None)
                    }
                }
            }
            ModTree::Package { .. } => {
                if !self.has(Path::new(rel)) {
                    return Err(None);
                }
                self.read(Path::new(rel), max).map_err(Some)
            }
        }
    }

    /// The mod's `.glb` / `.gltf` files, at most `depth` folders deep, hidden ones skipped, looking at no more than `walk`
    /// entries. A folder's links are not followed.
    pub(super) fn gltf_files(&self, walk: usize, depth: usize) -> Vec<String> {
        let model = |name: &str| {
            let lower = name.to_ascii_lowercase();
            lower.ends_with(".glb") || lower.ends_with(".gltf")
        };
        let mut out = Vec::new();
        match self {
            ModTree::Folder { dir, .. } => {
                let mut stack = vec![(dir.clone(), 0usize)];
                let mut seen = 0usize;
                'walk: while let Some((d, level)) = stack.pop() {
                    let Ok(rd) = std::fs::read_dir(&d) else { continue };
                    for e in rd.flatten() {
                        seen += 1;
                        if seen > walk {
                            break 'walk;
                        }
                        let name = e.file_name().to_string_lossy().into_owned();
                        if name.starts_with('.') {
                            continue;
                        }
                        let Ok(ft) = e.file_type() else { continue };
                        let path = e.path();
                        if ft.is_dir() {
                            if level + 1 < depth {
                                stack.push((path, level + 1));
                            }
                        } else if ft.is_file() && model(&name) && let Ok(rel) = path.strip_prefix(dir) {
                            out.push(rel.to_string_lossy().replace('\\', "/"));
                        }
                    }
                }
            }
            ModTree::Package { .. } => {
                out = self
                    .entries()
                    .into_iter()
                    .filter(|n| model(n) && n.split('/').count() <= depth && !n.split('/').any(|p| p.starts_with('.')))
                    .take(walk)
                    .collect();
            }
        }
        out.sort();
        out
    }
}

/// The mods opened for one build of the overlay, each once: opening a package checks every entry's name and headers.
#[derive(Default)]
pub(super) struct Trees {
    open: HashMap<PathBuf, Result<Rc<ModTree>, String>>,
    /// The files outside packages this build has read.
    pub(super) reads: Reads,
}

impl Trees {
    pub(super) fn get(&mut self, path: &Path, stop: &dyn Fn() -> bool) -> Result<Rc<ModTree>, String> {
        let reads = &self.reads;
        self.open.entry(path.to_path_buf()).or_insert_with(|| ModTree::open(path, stop, reads).map(Rc::new)).clone()
    }
}
