// SPDX-License-Identifier: MIT
//! Removed-prop lists travel as ordinary regions entries. Displaced versions use the same
//! content-based names for backups, archives, transfers and profile switches.

use super::normalize_world_id;
use crate::{Error, ErrorCode, Result, hash};
use std::path::{Path, PathBuf};

pub(super) const LABEL: &str = "kiln-build-regions";
const SUFFIX: &str = ".removed-props.bin";

pub(super) fn world(name: &str) -> Option<String> {
    normalize_world_id(name.strip_suffix(SUFFIX)?).filter(|id| id.len() == 32)
}

pub(super) fn is_aside(name: &str) -> bool {
    name.split_once(".before-restore-").is_some_and(|(file, _)| world(file).is_some())
}

pub(super) fn list_name(path: &Path) -> Option<&str> {
    if !path.parent()?.ends_with("kiln.build/regions") { return None; }
    let name = path.file_name()?.to_str()?;
    world(name)?;
    Some(name)
}

pub(super) fn regular_file(path: &Path) -> Result<()> {
    let md = std::fs::symlink_metadata(path)?;
    if !md.is_file() || crate::util::is_link_path(path, &md) {
        return Err(Error::new(ErrorCode::Refused, format!("not a regular world file: {}", path.display())));
    }
    Ok(())
}

/// Use the ordinary rollback file unless a different list needs keeping permanently.
/// A retry or a switch back can reuse an earlier copy only after verifying its bytes.
pub(super) fn aside(target: &Path, incoming: Option<&str>) -> Result<Option<PathBuf>> {
    let Some(name) = list_name(target) else { return Ok(None) };
    regular_file(target)?;
    let sha = hash::sha256_file(target)?.0;
    if incoming.is_some_and(|s| sha.eq_ignore_ascii_case(s)) { return Ok(None); }
    let base = format!("{name}.before-restore-{sha}");
    for n in 1..10_000 {
        let path = if n == 1 { target.with_file_name(&base) } else { target.with_file_name(format!("{base}-{n}")) };
        match std::fs::symlink_metadata(&path) {
            Ok(m) if m.is_file() && !crate::util::is_link_path(&path, &m) && hash::sha256_file(&path)?.0 == sha => return Ok(None),
            Ok(_) => continue,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(Some(path)),
            Err(e) => return Err(e.into()),
        }
    }
    Err(Error::new(ErrorCode::Conflict, "no free name for the original removed-prop list"))
}

/// Publish only a complete rollback copy. Keep the live name in place until the atomic replacement.
pub(super) fn preserve(target: &Path, original: &mut PathBuf, incoming: &str) -> Result<()> {
    super::preserve_original(target, original)?;
    if let Some(aside) = aside(target, Some(incoming))? {
        crate::util::rename_no_replace_new(original, &aside)?;
        *original = aside;
        crate::durable::flush_dir(target.parent().unwrap())?;
    }
    Ok(())
}

pub(super) fn temporary(path: &Path) -> bool {
    path.file_name().is_some_and(|s| s.to_string_lossy().ends_with(".kiln-tmp"))
}
