//! Local, standalone Pack Studio projects. One atomic JSON record per draft. No pack source, profile,
//! sign-in, library import or game installation. A draft key stays the same when the mod ID changes.
use crate::library::TempDir;
use crate::lint::{LintReport, Severity};
use crate::manifest::KILN_MANIFEST;
use crate::modpack::{pack, studio};
use crate::paths::DataDirs;
use crate::{Error, ErrorCode, Result, hash, util};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::collections::{BTreeMap, HashSet};
use std::fs;
use std::io::Read;
use std::path::{Path, PathBuf};

const MAX_RECORD: usize = 16 << 20;

#[derive(Clone, Debug, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct Details {
    pub id: String,
    pub name: String,
    pub version: String,
    pub author: String,
    pub description: String,
    pub license: String,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct Draft {
    pub details: Details,
    /// Original JSON text including comments. An unfinished file can be saved and repaired in Raw JSON.
    pub files: BTreeMap<String, String>,
}

#[derive(Debug, Serialize)]
pub struct Listing {
    pub key: String,
    pub details: Option<Details>,
    pub error: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Base {
    pub key: String,
    pub revision: String,
}

#[derive(Debug, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Project {
    pub base: Base,
    pub draft: Draft,
    pub lint: LintReport,
    pub has_changes: bool,
}

#[derive(Debug, Serialize)]
#[serde(tag = "status", rename_all = "camelCase")]
pub enum Export {
    Exists { file: PathBuf, fingerprint: String },
    Saved { file: PathBuf },
}

fn folder(dirs: &DataDirs) -> PathBuf {
    // The leading dot excludes this folder from the list of modpacks and their valid IDs.
    studio::root(dirs).join(".datapacks")
}

fn valid_key(key: &str) -> bool {
    key.len() == 32 && key.bytes().all(|c| c.is_ascii_hexdigit() && !c.is_ascii_uppercase())
}

fn path(dirs: &DataDirs, key: &str) -> Result<PathBuf> {
    if !valid_key(key) {
        return Err(Error::invalid("Invalid data pack draft key."));
    }
    Ok(folder(dirs).join(format!("{key}.json")))
}

fn read(dirs: &DataDirs, key: &str) -> Result<(Base, Draft)> {
    let file = path(dirs, key)?;
    let meta = file.symlink_metadata().map_err(util::io_at(&file, "opening"))?;
    if !meta.is_file() || util::is_link_path(&file, &meta) || meta.len() > MAX_RECORD as u64 {
        return Err(Error::invalid("Choose a regular data pack draft of at most 16 MiB."));
    }
    let mut bytes = vec![];
    fs::File::open(&file)?.take(MAX_RECORD as u64 + 1).read_to_end(&mut bytes)?;
    if bytes.len() > MAX_RECORD {
        return Err(Error::invalid("The data pack draft exceeds 16 MiB."));
    }
    let draft: Draft = serde_json::from_slice(&bytes)?;
    draft.check_shape()?;
    Ok((Base { key: key.into(), revision: hash::sha256_hex(&bytes) }, draft))
}

pub fn list(dirs: &DataDirs) -> Result<Vec<Listing>> {
    let root = folder(dirs);
    let entries = match fs::read_dir(&root) {
        Ok(rd) => rd,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(vec![]),
        Err(e) => return Err(util::io_at(&root, "reading")(e)),
    };
    let mut rows = vec![];
    for entry in entries {
        let entry = entry?;
        let name = entry.file_name();
        let Some(key) = name.to_str().and_then(|s| s.strip_suffix(".json")).filter(|s| valid_key(s)) else { continue };
        let row = match read(dirs, key) {
            Ok((_, draft)) => Listing { key: key.into(), details: Some(draft.details), error: None },
            Err(e) => Listing { key: key.into(), details: None, error: Some(e.message) },
        };
        rows.push((entry.metadata().and_then(|m| m.modified()).ok(), row));
    }
    rows.sort_by_key(|r| std::cmp::Reverse(r.0));
    Ok(rows.into_iter().map(|(_, row)| row).collect())
}

impl Draft {
    fn check_shape(&self) -> Result<()> {
        let d = &self.details;
        super::validate_id(&d.id)?;
        for (label, text, limit) in [("name", &d.name, 100), ("author", &d.author, 100), ("version", &d.version, 100)] {
            if text.is_empty() || text.trim() != text || text.chars().any(char::is_control) || text.chars().count() > limit {
                return Err(Error::invalid(format!("Enter a data pack {label} of 1 to {limit} characters without surrounding spaces.")));
            }
        }
        if d.description.chars().count() > 2000 || d.license.chars().count() > 100 {
            return Err(Error::invalid("Use at most 2000 characters for the description and 100 for the license."));
        }
        if self.files.len() > 128 {
            return Err(Error::invalid("Use at most 128 data pack files."));
        }
        let mut names = HashSet::new();
        for (path, text) in &self.files {
            // The runtime discovers *.json (its JSON dialect allows comments but rejects trailing commas).
            let folded = path.to_ascii_lowercase();
            if !studio::layer_path_ok(path) || !folded.ends_with(".json") || !names.insert(folded) {
                return Err(Error::invalid(format!("{path}: use a unique content/<name>.json file.")));
            }
            if text.len() > 4 << 20 {
                return Err(Error::invalid(format!("{path} is larger than 4 MiB.")));
            }
        }
        Ok(())
    }

    fn manifest(&self) -> Result<String> {
        let d = &self.details;
        // Gate 1: relative edits stack in load order. Both sides load the same data, including new items.
        let mut value = json!({
            "id": d.id, "name": d.name, "version": d.version, "authors": [&d.author],
            "apiVersion": crate::manifest::GATE_SWITCH_API, "gate": 1, "side": "both", "clients": "mod",
        });
        if !d.description.is_empty() { value["description"] = json!(d.description); }
        if !d.license.is_empty() { value["license"] = json!(d.license); }
        if self.files.values().any(|text| crate::jsonc::parse_tree(text).is_ok_and(|n| n.get("gearRules").is_some())) {
            value["boot"] = json!(true);
        }
        let text = serde_json::to_string_pretty(&value)? + "\n";
        crate::manifest::parse_kiln(&text)?;
        Ok(text)
    }

    /// What leaves this computer holds no token or password. A draft with one can still be saved and repaired.
    fn check_private(&self) -> Result<()> {
        let manifest = self.manifest()?;
        for (name, text) in self.files.iter().map(|(k, v)| (k.as_str(), v)).chain([(KILN_MANIFEST, &manifest)]) {
            // The exported file keeps its comments, which the check by key does not see.
            let finding = pack::secret_findings(name, text).into_iter().next()
                .or_else(|| text.lines().zip(1..).find_map(|(line, n)| pack::secret_shape(line).map(|what| format!("line {n}: {what}"))));
            if let Some(finding) = finding {
                return Err(Error::new(ErrorCode::Refused, format!("{name} may hold private data ({finding}). Remove it before exporting.")));
            }
        }
        Ok(())
    }

    fn check(self, base: Base) -> Result<Project> {
        let manifest = self.manifest()?;
        let lint = crate::lint::lint_datapack(&manifest, &self.files);
        let has_changes = self.files.values().any(|text| {
            let Ok(tree) = crate::jsonc::parse_tree(text) else { return false };
            tree.members().iter().any(|m| !matches!(m.key.as_str(), "format" | "comment" | "abilities" | "options")
                && !m.key.starts_with(['@', '$']) && has_value(&m.value.to_value()))
        });
        Ok(Project { base, draft: self, lint, has_changes })
    }
}

fn has_value(value: &Value) -> bool {
    match value {
        Value::Object(o) => o.iter().any(|(k, v)| !k.starts_with('@') && has_value(v)),
        Value::Array(a) => !a.is_empty(),
        Value::Null => false,
        _ => true,
    }
}

pub fn open(dirs: &DataDirs, key: &str) -> Result<Project> {
    let (base, draft) = read(dirs, key)?;
    draft.check(base)
}

fn current(dirs: &DataDirs, base: &Base) -> Result<Draft> {
    let (actual, draft) = read(dirs, &base.key)?;
    if actual.revision != base.revision {
        return Err(Error::new(ErrorCode::Conflict, "This draft changed. Reopen it before saving or exporting."));
    }
    Ok(draft)
}

fn lock(dirs: &DataDirs) -> Result<util::LockedFile> {
    let root = folder(dirs);
    fs::create_dir_all(&root).map_err(util::io_at(&root, "creating"))?;
    let lock = util::LockedFile(fs::File::options().create(true).truncate(false).write(true).open(root.join(".lock"))?);
    lock.0.lock()?;
    Ok(lock)
}

/// Moves a draft to Kiln's backups, as deleting a modpack's draft does. One that cannot be read goes the same way.
pub fn delete(dirs: &DataDirs, key: &str) -> Result<()> {
    let file = path(dirs, key)?;
    let _lock = lock(dirs)?;
    let to = dirs.backups().join("studio").join("datapacks");
    fs::create_dir_all(&to).map_err(util::io_at(&to, "creating"))?;
    let dest = to.join(format!("{key}-{}.json", util::now_rfc3339().replace([':', '-'], "")));
    fs::rename(&file, &dest).map_err(util::io_at(&file, "moving"))
}

pub fn save(dirs: &DataDirs, base: Option<&Base>, draft: Draft) -> Result<Project> {
    draft.check_shape()?;
    let bytes = serde_json::to_vec(&draft)?;
    if bytes.len() > MAX_RECORD {
        return Err(Error::invalid("The data pack draft exceeds 16 MiB."));
    }
    let key = match base {
        Some(b) => b.key.clone(),
        None => hash::hex(&util::random_bytes::<16>()?),
    };
    let file = path(dirs, &key)?;
    let project = draft.check(Base { key, revision: hash::sha256_hex(&bytes) })?;
    // Compare and replace under one lock. Two editors cannot silently discard one another's saves.
    let _lock = lock(dirs)?;
    if let Some(b) = base {
        current(dirs, b)?;
    } else if file.try_exists()? {
        return Err(Error::new(ErrorCode::Conflict, "Draft already exists. Try again."));
    }
    util::write_atomic_durable_exclusive(&file, &bytes)?;
    Ok(project)
}

pub fn pick(dirs: &DataDirs, key: &str, section: &str, query: &str, hidden: bool) -> Result<Vec<studio::PickHit>> {
    let (_, draft) = read(dirs, key)?;
    let mut added = vec![];
    for text in draft.files.values() {
        studio::add_picks(&mut added, &draft.details.id, text);
    }
    Ok(studio::pick_from(added, section, query, 40, hidden))
}

fn fingerprint(path: &Path) -> Result<Option<String>> {
    match path.symlink_metadata() {
        Ok(m) if m.is_file() && !util::is_link_path(path, &m) => Ok(Some(hash::sha256_file(path)?.0)),
        Ok(_) => Err(Error::invalid(format!("{} is not a regular file.", path.display()))),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(None),
        Err(e) => Err(util::io_at(path, "reading")(e)),
    }
}

/// An ordinary save never replaces a file. Confirmation names both the draft revision and the existing bytes.
/// The first call returning Exists has not written anything. Cancel simply drops that answer.
pub fn export(dirs: &DataDirs, base: &Base, out: &Path, replace: Option<&str>) -> Result<Export> {
    if !out.is_absolute() || !out.is_dir() {
        return Err(Error::invalid("Choose an existing folder for the .kiln file."));
    }
    let project = current(dirs, base)?.check(base.clone())?;
    if let Some(d) = project.lint.diagnostics.iter().find(|d| d.severity == Severity::Error) {
        return Err(Error::invalid(format!("{}:{} {} {}", d.file, d.line, d.code, d.message)));
    }
    if !project.has_changes {
        return Err(Error::invalid("Add at least one change before exporting."));
    }
    project.draft.check_private()?;
    let draft = project.draft;
    let d = &draft.details;
    let file = out.join(format!("{}-{}.kiln", d.id, d.version));
    let changed = || Error::new(ErrorCode::Conflict, "The destination changed. Choose the folder again.");
    match (fingerprint(&file)?, replace) {
        (Some(fingerprint), None) => return Ok(Export::Exists { file, fingerprint }),
        (old, expected) if old.as_deref() != expected => return Err(changed()),
        _ => {}
    }
    let temp = TempDir::create_new(out.join(format!(".kiln-export-{}", hash::hex(&util::random_bytes::<16>()?))))?;
    let packed = temp.path().join("draft.kiln");
    let mut zip = crate::bundle::ZipOut::create(&packed, 0)?;
    zip.add(KILN_MANIFEST, draft.manifest()?.as_bytes(), false)?;
    for (path, text) in &draft.files {
        zip.add(path, text.as_bytes(), false)?;
    }
    zip.finish()?;
    // Use the same full package and inventory check as a library import before touching an existing file.
    crate::mod_package::manifest(&packed)?;
    if replace.is_some() {
        if fingerprint(&file)?.as_deref() != replace { return Err(changed()); }
        util::rename_replace_new(&packed, &file)?;
    } else if !util::rename_no_replace(&packed, &file).map_err(util::io_at(&file, "saving"))? {
        return Err(changed());
    }
    Ok(Export::Saved { file })
}

#[cfg(test)]
mod tests;
