// SPDX-License-Identifier: MIT
//! A removed-prop list belongs to the version of the world being restored. Older sets have
//! ordinary save entries but no list. Identify those worlds from the incoming files only.

use super::{OLD_COPIES_FOLDER, SaveDir, archive, kiln_restore_folder, restore_path};
use crate::{Error, ErrorCode, Result, hash};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};

pub(super) const LABEL: &str = "kiln-build-regions";
const SUFFIX: &str = ".removed-props.bin";

fn guid(s: &str) -> Option<String> {
    if s.len() != 32 && !(s.len() == 36 && [8, 13, 18, 23].iter().all(|&i| s.as_bytes()[i] == b'-')) {
        return None;
    }
    let id = s.replace('-', "");
    (id.len() == 32 && id.bytes().all(|b| b.is_ascii_hexdigit())).then(|| id.to_ascii_lowercase())
}

pub(super) fn is_aside(name: &str) -> bool {
    name.split_once(".before-restore-").is_some_and(|(file, _)| file.strip_suffix(SUFFIX).and_then(guid).is_some())
}

#[derive(Default)]
pub(super) struct Worlds {
    ids: BTreeSet<String>,
    lists: BTreeSet<String>,
}

impl Worlds {
    pub(super) fn add(&mut self, label: &str, rel: &str, header: impl FnOnce() -> Option<String>) {
        let id = match label {
            "kiln-worlds" | "kiln-terrain" => rel.split_once('/').and_then(|(id, _)| guid(id)),
            LABEL | "kiln-worldtables" => {
                if label == LABEL && let Some(id) = rel.strip_suffix(SUFFIX).and_then(guid) {
                    self.lists.insert(file_key(rel));
                    Some(id)
                } else {
                    rel.strip_suffix(".json").or_else(|| rel.strip_suffix(".JSON")).and_then(guid)
                }
            }
            _ if !label.starts_with("kiln-")
                && !rel.split('/').any(|s| s.eq_ignore_ascii_case("backup") || s.eq_ignore_ascii_case(OLD_COPIES_FOLDER))
                && archive::classify_save_file(rel.rsplit('/').next().unwrap())
                    .is_some_and(|s| s.is_primary && s.kind == archive::ArchiveKind::World) => header().as_deref().and_then(guid),
            _ => None,
        };
        if let Some(id) = id { self.ids.insert(id); }
    }

    pub(super) fn omitted(&self, game: Option<&Path>, saves: &[SaveDir]) -> Result<Vec<PathBuf>> {
        let mut out = Vec::new();
        if self.ids.is_empty() { return Ok(out); }
        let dir = match game {
            Some(game) => restore_path(game, kiln_restore_folder(LABEL).unwrap())?,
            None => match saves.iter().find(|d| d.label == LABEL) {
                Some(d) => d.path.clone(),
                None => return Ok(out),
            },
        };
        let entries = match std::fs::read_dir(dir) {
            Ok(entries) => entries,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(out),
            Err(e) => return Err(e.into()),
        };
        for entry in entries {
            let entry = entry?;
            let name = entry.file_name();
            let Some(name) = name.to_str() else { continue };
            if name.strip_suffix(SUFFIX).and_then(guid).is_some_and(|id| self.ids.contains(&id))
                && !self.lists.contains(&file_key(name))
            {
                let path = entry.path();
                regular_file(&path)?;
                out.push(path);
            }
        }
        out.sort();
        Ok(out)
    }
}

fn file_key(name: &str) -> String {
    if cfg!(windows) { name.to_ascii_lowercase() } else { name.into() }
}

fn regular_file(path: &Path) -> Result<()> {
    let md = std::fs::symlink_metadata(path)?;
    if !md.is_file() || crate::util::is_link_path(path, &md) {
        return Err(Error::new(ErrorCode::Refused, format!("not a regular world file: {}", path.display())));
    }
    Ok(())
}

/// Use the ordinary rollback file unless a different list needs keeping permanently.
/// A retry or a switch back can reuse an earlier copy only after verifying its bytes.
pub(super) fn aside(target: &Path, incoming: Option<&str>) -> Result<Option<PathBuf>> {
    let Some(parent) = target.parent().filter(|p| p.ends_with("kiln.build/regions")) else { return Ok(None) };
    let Some(name) = target.file_name().and_then(|s| s.to_str()) else { return Ok(None) };
    if name.strip_suffix(SUFFIX).and_then(guid).is_none() { return Ok(None); }
    regular_file(target)?;
    let sha = hash::sha256_file(target)?.0;
    if incoming.is_some_and(|s| sha.eq_ignore_ascii_case(s)) { return Ok(None); }
    let base = format!("{name}.before-restore-{sha}");
    for n in 1..10_000 {
        let path = if n == 1 { parent.join(&base) } else { parent.join(format!("{base}-{n}")) };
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
