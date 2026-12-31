//! The pack analysis (Crucible DESIGN.md section 6): the automated checks of a Crucible pack and the identification
//! of each mod that prefills its credits. The launcher and Crucible's sandboxed check worker share this code
//! (`kilnctl pack check`, docs/kiln/launcher/crucible.md "Checks and the pack analysis").
//!
//! Two inputs: a whole `.kilnpack`, or the form Crucible stores (the index plus a folder of the files it names, each
//! called by its sha256: the mods' and the layer's archives as `pack::mod_archive` writes them, and the raw override
//! files). The stored form is assembled into a `.kilnpack` without unpacking anything (raw entry copies), then both
//! go through `pack::read`, so one set of rules (zip safety, sizes, kdh1, overrides) checks everything.
//!
//! The analysis never touches the network: GitHub and Nexus sources are named from the manifests' `updates`, not
//! fetched (match "github"/"nexus", confidence "unverified"). It never runs anything a pack holds.
//!
//! Output: [`CheckReport`], stable JSON (kind `kiln.pack-check`, format 1). `ok` is false when any finding is an
//! error; warnings and notes never block (code that touches the network, conflicts between data packs, ...).

use super::pack::{self, MAX_ENTRIES, MAX_EXPANDED, MAX_FILE, MAX_OVERRIDE, PackIndex, PackMod, ReadPack};
use crate::lint::conflicts::{self, DataConflict};
use crate::manifest::{ModKind, UpdatesSpec};
use crate::server::manage::ADMIN_ID;
use crate::{Error, ErrorCode, Result};
use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};

pub const REPORT_KIND: &str = "kiln.pack-check";
pub const REPORT_FORMAT: u32 = 1;
/// The largest local pack the launcher can check.
pub const MAX_PACK: u64 = crate::mod_size::PACK;
/// A code file larger than this is listed, not parsed.
const MAX_SCAN: u64 = 64 * 1024 * 1024;
const MAX_FINDINGS: usize = 1000;

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Level {
    /// Blocks a public pack (Crucible) and is shown before install.
    Error,
    /// Shown under "Checks"; never blocks.
    Warning,
    Note,
}

/// One result for people, with a stable code for tools.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Finding {
    pub level: Level,
    /// zip | index | hash | size | missing-file | source | blocked | secret | resolve | server-install | code | capability |
    /// KLxxx (lint) | ...
    pub code: String,
    pub message: String,
    #[serde(default, rename = "mod", skip_serializing_if = "Option::is_none")]
    pub mod_id: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub file: Option<String>,
}

/// Kiln's own mods (Crucible's data/kiln-own-mods.json): identification step 1.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct OwnMods {
    pub author: String,
    pub mods: Vec<OwnMod>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct OwnMod {
    pub kind: String,
    pub id: String,
    pub source: String,
    /// With one listed, a match is "certain"; by id alone "likely".
    #[serde(default)]
    pub kdh1: Vec<String>,
}

/// A credit confirmed in an earlier public pack (Crucible passes them): identification step 2.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct KnownCredit {
    pub kdh1: String,
    pub author: String,
    pub source: String,
}

/// What the analysis is given besides the pack.
#[derive(Debug, Clone, Default)]
pub struct CheckOptions {
    pub own: Option<OwnMods>,
    pub known: Vec<KnownCredit>,
    /// Blocked sha256 (hex) and kdh1 (`kdh1:...`) values, any case.
    pub blocked: BTreeSet<String>,
    /// The catalog for lint and the conflict analysis (`catalog`, `no_catalog`); `profile` is set by the check.
    pub lint: crate::lint::LintOptions,
    /// The Kiln and API versions the resolver checks against (default: this build's).
    pub kiln: Option<String>,
    pub api: Option<String>,
    /// Where to unpack (default: the system temp folder); a folder of its own is made and removed below it.
    pub work: Option<PathBuf>,
}

impl CheckOptions {
    /// A blocklist file: a JSON list of strings, or Crucible's admin shape `{"blocked": [{"sha256": ...}]}`.
    pub fn read_blocklist(v: &Value) -> BTreeSet<String> {
        let list = v.get("blocked").unwrap_or(v);
        list.as_array().into_iter().flatten().filter_map(|x| x.as_str().or_else(|| x.get("sha256").and_then(Value::as_str)))
            .map(|s| s.trim().to_ascii_lowercase()).filter(|s| !s.is_empty()).collect()
    }
}

/// What to check.
#[derive(Debug, Clone, Copy)]
pub enum Input<'a> {
    /// A whole .kilnpack.
    Pack(&'a Path),
    /// Crucible's stored form: the index (kiln-modpack.json as uploaded) and a folder with each file it names, as
    /// `<sha256>` (mods[].file, layer.file, overrides[].sha256).
    Stored { index: &'a Path, files: &'a Path },
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct CodeScan {
    /// Managed (.NET) assemblies, native DLLs/EXEs/.so, scripts (Lua, JS, Python, shell): paths in the mod.
    pub managed: Vec<String>,
    pub native: Vec<String>,
    pub scripts: Vec<String>,
    /// network | process | registry
    pub touches: BTreeSet<String>,
    /// Why, one line each: "kiln-x.dll imports ws2_32.dll (connect)".
    pub evidence: Vec<String>,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Capabilities {
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub features: Vec<String>,
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub advanced: bool,
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub boot: bool,
    /// kiln.mod.json "writes", as written.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub writes: Option<Value>,
}

/// One mod of the pack as the analysis saw it.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ModReport {
    pub kind: ModKind,
    pub id: String,
    pub version: String,
    pub hash: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub name: Option<String>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub authors: Vec<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub url: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub license: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub updates: Option<UpdatesSpec>,
    pub code: CodeScan,
    pub capabilities: Capabilities,
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub blocked: bool,
    /// The version on kiln.nexus the mod comes from: the pack points to it and does not carry it (format 3).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub source: Option<pack::ModSource>,
}

/// A prefilled credit row (identification, DESIGN.md 6.2; first match wins).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct CreditRow {
    pub kind: ModKind,
    pub id: String,
    pub version: String,
    pub kdh1: String,
    pub author: Option<String>,
    /// https only.
    pub source: Option<String>,
    /// kiln | crucible | github | nexus | manifest | manual
    #[serde(rename = "match")]
    pub match_kind: String,
    /// certain | likely | conflict | unverified | creator | unconfirmed | none
    pub confidence: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub nexus_mod_id: Option<u64>,
    /// Why the row needs a look (the creator's credit differs from an earlier one, ...).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub flag: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct PackInfo {
    pub id: String,
    pub name: String,
    pub version: String,
    /// Of the .kilnpack (a whole pack only).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub sha256: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub size: Option<u64>,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct Summary {
    pub errors: usize,
    pub warnings: usize,
    pub notes: usize,
}

/// The analysis (`kilnctl pack check --json`). Crucible stores it as it comes.
#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct CheckReport {
    pub format: u32,
    pub kind: &'static str,
    pub tool: &'static str,
    pub version: &'static str,
    /// No errors.
    pub ok: bool,
    /// False when the pack could not be read: the per-mod parts are then from the index alone.
    pub complete: bool,
    pub pack: Option<PackInfo>,
    pub summary: Summary,
    pub findings: Vec<Finding>,
    pub mods: Vec<ModReport>,
    pub conflicts: Vec<DataConflict>,
    pub credits: Vec<CreditRow>,
    /// The catalog lint and the conflict analysis used (none: names of the game not checked).
    pub catalog: bool,
}

struct Out {
    findings: Vec<Finding>,
}

impl Out {
    fn add(&mut self, level: Level, code: &str, message: impl Into<String>, mod_id: Option<&str>, file: Option<&str>) {
        if self.findings.len() < MAX_FINDINGS {
            self.findings.push(Finding { level, code: code.into(), message: message.into(), mod_id: mod_id.map(str::to_string), file: file.map(str::to_string) });
        }
    }
    fn error(&mut self, code: &str, message: impl Into<String>) {
        self.add(Level::Error, code, message, None, None);
    }
}

fn code_of(e: &Error) -> &'static str {
    match e.code {
        ErrorCode::HashMismatch => "hash",
        ErrorCode::Schema => "index",
        ErrorCode::Parse => "zip",
        ErrorCode::Unsupported => "format",
        ErrorCode::Refused => "refused",
        _ => "read",
    }
}

fn is_sha256(s: &str) -> bool {
    s.len() == 64 && s.bytes().all(|b| b.is_ascii_hexdigit())
}

/// How many entries a zip reader may list, read before the zip crate builds its table of every entry: a few MB of
/// central directory can claim millions of entries. The zip crate tries each end record in reach of the file's end (one
/// that does not parse gives way to an earlier one), so this is the largest claim of them all, not the last one's. Where
/// the end record names ZIP64, take its counts too. An ambiguous locator needs the slower upper bound from
/// counting all central directory headers. None when no end record is found.
pub fn claimed_entries(path: &Path) -> Option<u64> {
    use std::io::{Read, Seek, SeekFrom};
    const END: [u8; 4] = [0x50, 0x4b, 0x05, 0x06];
    let mut f = std::fs::File::open(path).ok()?;
    let len = f.metadata().ok()?.len();
    // the zip crate looks back a 64 KiB comment and an end record from the end (a little more here)
    let tail = len.min(65_536 + 22 + 76);
    f.seek(SeekFrom::Start(len - tail)).ok()?;
    let mut b = vec![0u8; tail as usize];
    f.read_exact(&mut b).ok()?;
    let word = |i: usize| u64::from(u16::from_le_bytes([b[i], b[i + 1]]));
    let dword = |i: usize| u32::from_le_bytes([b[i], b[i + 1], b[i + 2], b[i + 3]]);
    let (mut found, mut most, mut zip64) = (false, 0u64, false);
    for at in (0..b.len().saturating_sub(21)).filter(|&i| b[i..i + 4] == END) {
        let (on_disk, n) = (word(at + 8), word(at + 10));
        found = true;
        if on_disk == 0xffff || n == 0xffff || dword(at + 12) == u32::MAX || dword(at + 16) == u32::MAX
            || at >= 20 && b[at-20..at-16] == *b"PK\x06\x07" {
            // The usual ZIP64 end record immediately precedes the locator. Only trust its count when the
            // offsets agree. Ambiguous or older records still get the conservative signature scan below.
            if at >= 76 && b[at-20..at-16] == *b"PK\x06\x07" && b[at-76..at-72] == *b"PK\x06\x06" {
                let long = |i: usize| u64::from_le_bytes(b[i..i+8].try_into().unwrap());
                let pos = len - tail + at as u64 - 76;
                if long(at-12) == pos && long(at-72) == 44 && long(at-36).checked_add(long(at-28)) == Some(pos) {
                    if on_disk != 0xffff { most = most.max(on_disk); }
                    if n != 0xffff { most = most.max(n); }
                    most = most.max(long(at-52)).max(long(at-44));
                    continue;
                }
            }
            zip64 = true;
        } else {
            most = most.max(on_disk).max(n);
        }
    }
    if !found {
        return None;
    }
    if zip64 {
        most = most.max(central_headers(&mut f)?);
    }
    Some(most)
}

/// The central directory file headers (their signature) anywhere in a file: more entries no zip reader can list.
fn central_headers(f: &mut std::fs::File) -> Option<u64> {
    use std::io::{Read, Seek, SeekFrom};
    const HEADER: [u8; 4] = [0x50, 0x4b, 0x01, 0x02];
    f.seek(SeekFrom::Start(0)).ok()?;
    let mut buf = vec![0u8; 1 << 20];
    let (mut n, mut kept) = (0u64, 0usize);
    loop {
        let got = match f.read(&mut buf[kept..]) {
            Ok(0) => return Some(n),
            Ok(got) => got,
            Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
            Err(_) => return None,
        };
        let end = kept + got;
        n += memchr::memmem::find_iter(&buf[..end], &HEADER).count() as u64;
        // the last three bytes may begin a header the next read ends (counted then, never twice)
        kept = end.min(3);
        buf.copy_within(end - kept..end, 0);
    }
}

/// Runs every check and the identification. Problems of the pack are findings; Err only when the analysis itself
/// cannot run (no work folder).
pub fn check(input: Input, opts: &CheckOptions) -> Result<CheckReport> {
    let work_parent = opts.work.clone().unwrap_or_else(std::env::temp_dir);
    std::fs::create_dir_all(&work_parent).map_err(crate::util::io_at(&work_parent, "creating"))?;
    let work = crate::library::TempDir::scratch(&work_parent, "kiln-pack-check")?;
    let mut out = Out { findings: Vec::new() };
    let mut stored_index: Option<PackIndex> = None;
    let mut archive_shas: Vec<(String, String)> = Vec::new(); // (what, sha256)
    let zip_path: Option<PathBuf> = match input {
        Input::Pack(p) => {
            match std::fs::metadata(p) {
                Ok(m) if m.len() > MAX_PACK => {
                    out.error("size", format!("the pack is {} bytes: at most {} GiB", m.len(), MAX_PACK >> 30));
                    None
                }
                Ok(_) => Some(p.to_path_buf()),
                Err(e) => return Err(crate::util::io_at(p, "reading")(e)),
            }
        }
        Input::Stored { index, files } => {
            let assembled = work.path().join("pack.kilnpack");
            match assemble(index, files, &assembled, &mut out, &mut archive_shas) {
                Some(ix) => {
                    stored_index = Some(ix);
                    (!out.findings.iter().any(|f| f.level == Level::Error)).then_some(assembled)
                }
                None => None,
            }
        }
    };
    if let Some(z) = &zip_path
        && let Some(n) = claimed_entries(z)
        && n > MAX_ENTRIES as u64
    {
        out.error("zip", format!("the pack claims {n} entries: at most {MAX_ENTRIES}"));
    }
    let unpacked = work.path().join("x");
    let server_read = zip_path.as_ref().filter(|_| !out.findings.iter().any(|f| f.level == Level::Error))
        .and_then(|z| read_for_check(z, &unpacked, matches!(input, Input::Stored { .. }), &mut out));
    let read = server_read.as_ref().filter(|r| r.absent.is_empty());
    let index = server_read.as_ref().map(|r| r.index.clone()).or(stored_index).or_else(|| match input {
        Input::Pack(p) => peek_index(p),
        Input::Stored { .. } => None,
    });
    let mut report = CheckReport {
        format: REPORT_FORMAT, kind: REPORT_KIND, tool: "kiln-manage", version: crate::version(), ok: false, complete: read.is_some(),
        pack: index.as_ref().map(|ix| PackInfo {
            id: ix.id.clone(), name: ix.name.clone(), version: ix.version.clone(),
            sha256: matches!(input, Input::Pack(_)).then(|| read.map(|r| r.sha256.clone())).flatten(),
            size: matches!(input, Input::Pack(_)).then(|| read.map(|r| r.size)).flatten(),
        }),
        summary: Summary::default(), findings: Vec::new(), mods: Vec::new(), conflicts: Vec::new(), credits: Vec::new(), catalog: false,
    };
    if let Some(ix) = &index {
        let root = read.map(|_| unpacked.as_path());
        // blocklist: the archives, the overrides, every kdh1, the whole pack
        let mut blocked_ids = BTreeSet::new();
        let is_blocked = |s: &str| opts.blocked.contains(&s.trim().to_ascii_lowercase());
        for m in &ix.mods {
            let stored = m.file.as_ref().map(|f| f.sha256.as_str()).or(m.source.as_ref().map(|s| s.sha256.as_str()));
            if is_blocked(&m.hash) || stored.is_some_and(is_blocked) {
                blocked_ids.insert(m.id.clone());
                out.add(Level::Error, "blocked", format!("{} {} was taken down (a file Crucible blocked)", m.id, m.version), Some(&m.id), None);
            }
        }
        for (what, sha) in &archive_shas {
            if is_blocked(sha) && !blocked_ids.contains(what) {
                out.add(Level::Error, "blocked", format!("{what}: a file Crucible blocked"), None, None);
            }
        }
        if let Some(l) = &ix.layer
            && (is_blocked(&l.hash) || l.file.as_ref().is_some_and(|f| is_blocked(&f.sha256)))
        {
            out.add(Level::Error, "blocked", "the pack layer was taken down (a file Crucible blocked)", Some(&l.id), None);
        }
        for o in &ix.overrides {
            if is_blocked(&o.sha256) {
                out.add(Level::Error, "blocked", format!("override {} is a file Crucible blocked", o.path), None, Some(&o.path));
            }
        }
        if let Some(r) = read
            && matches!(input, Input::Pack(_))
            && is_blocked(&r.sha256)
        {
            out.error("blocked", "this pack file was taken down");
        }
        if ix.game.as_ref().is_none_or(|g| g.builds.is_empty()) {
            out.add(Level::Note, "game", "no game build is named: players get no \"made for your game\" check", None, None);
        }
        // before the packages are unpacked in place: the install takes them in their wrappers
        let admin = server_read.as_ref().and_then(|r| server_admin(r, &unpacked, &work.path().join("server")));
        // per mod (a packaged mod's package is unpacked in its place first: everything after sees what Kiln.Host loads)
        let mut nested = Nested::new(work.path().join("nested"), Limits::PACK);
        for m in &ix.mods {
            let dir = root.map(|r| r.join(&m.path));
            let packaged = dir.as_deref().and_then(|d| unpack_packaged(m, d, &mut nested, &mut out));
            let mut mr = mod_report(m, dir.as_deref(), packaged.as_deref(), &mut nested, &mut out);
            mr.blocked = blocked_ids.contains(&m.id);
            report.mods.push(mr);
        }
        if let (Some(r), Some(root)) = (read, root) {
            secrets(r, root, &mut out);
            resolve(ix, root, opts, &mut out, admin)?;
            let (conf, cat) = data_conflicts(ix, root, opts);
            for c in &conf {
                out.add(Level::Warning, crate::lint::codes::DATA_CONFLICT, c.message(), Some(&c.later.mod_id), Some(&c.later.file));
            }
            report.conflicts = conf;
            report.catalog = cat;
            lint_layer(ix, root, opts, &mut out);
        }
        if admin == Some(ServerAdmin::Refused) {
            // past Out's limit: a report with a full list of findings still gets it, and loses none of them for it
            out.findings.push(Finding { level: Level::Warning, code: "server-install".into(),
                message: ADMIN_ON_SERVER.into(), mod_id: Some(ADMIN_ID.into()), file: None });
        }
        report.credits = identify(ix, &report.mods, opts);
    } else {
        out.error("index", "no pack index could be read");
    }
    out.findings.sort_by_key(|f| f.level);
    report.summary = Summary {
        errors: out.findings.iter().filter(|f| f.level == Level::Error).count(),
        warnings: out.findings.iter().filter(|f| f.level == Level::Warning).count(),
        notes: out.findings.iter().filter(|f| f.level == Level::Note).count(),
    };
    report.ok = report.summary.errors == 0;
    report.findings = out.findings;
    Ok(report)
}

/// Keep the first missing-file error of a whole-pack read. When the server accepts the omissions,
/// the verified server part can still reach placement. No other check sees an incomplete pack.
///
/// `filled`: the zip was put together here, with the pointed-to mods' files in it. A .kilnpack as it is holds none of
/// them: each is an error, and the check is not complete.
fn read_for_check(zip: &Path, root: &Path, filled: bool, out: &mut Out) -> Option<ReadPack> {
    let first_missing = std::cell::OnceCell::new();
    let may_lack = |m: &PackMod| {
        first_missing.get_or_init(|| pack::missing_mod(&m.id));
        !pack::placed_on_server(m, &BTreeMap::new())
    };
    let result = if filled { pack::read_filled(zip, Some(root), &may_lack) } else { pack::read_partial(zip, None, Some(root), &may_lack) };
    for m in result.iter().filter(|_| !filled).flat_map(|r| &r.index.mods).filter(|m| m.source.is_some()) {
        out.add(Level::Error, "missing-file", format!("mod {}: it comes from the mod's own page, so its files are not in this pack and were not checked", m.id), Some(&m.id), None);
    }
    if let Some(e) = first_missing.into_inner() {
        out.error(code_of(&e), e.message);
        return result.ok();
    }
    match result {
        Ok(r) => Some(r),
        Err(e) => {
            let detail = e.detail.as_ref().and_then(Value::as_array).map(|a| a.iter().filter_map(Value::as_str).map(str::to_string).collect::<Vec<_>>());
            match detail {
                Some(d) if !d.is_empty() => d.into_iter().for_each(|m| out.error(code_of(&e), m)),
                _ => out.error(code_of(&e), e.message),
            }
            None
        }
    }
}

/// The index of a .kilnpack without the other checks (for a report on a pack that fails them).
fn peek_index(p: &Path) -> Option<PackIndex> {
    if claimed_entries(p).is_some_and(|n| n > MAX_ENTRIES as u64) {
        return None;
    }
    let f = std::fs::File::open(p).ok()?;
    let mut a = zip::ZipArchive::new(f).ok()?;
    let e = a.by_name(super::MANIFEST).ok()?;
    let b = super::read_manifest(e).ok()?;
    serde_json::from_slice(&b).ok()
}

/// Crucible's stored form -> a .kilnpack at `out_zip` (raw entry copies; nothing is unpacked). Returns the index when it
/// parses; problems go to `out`.
fn assemble(index: &Path, files: &Path, out_zip: &Path, out: &mut Out, shas: &mut Vec<(String, String)>) -> Option<PackIndex> {
    use std::io::{Read, Write};
    let bytes = match std::fs::File::open(index) {
        Ok(f) => {
            let mut b = Vec::new();
            if f.take((4 << 20) + 1).read_to_end(&mut b).is_err() || b.len() > 4 << 20 {
                out.error("index", "the index is not readable or larger than 4 MiB");
                return None;
            }
            b
        }
        Err(e) => {
            out.error("index", format!("the index cannot be read: {e}"));
            return None;
        }
    };
    let ix: PackIndex = match serde_json::from_slice::<Value>(&bytes) {
        Ok(v) if !matches!(v.get("format").and_then(Value::as_u64), Some(2 | 3)) => {
            out.error("format", "not a Crucible pack index (format 2 or 3)");
            return None;
        }
        Ok(v) => match serde_json::from_value(v) {
            Ok(ix) => ix,
            Err(e) => {
                out.error("index", format!("{}: {e}", super::MANIFEST));
                return None;
            }
        },
        Err(e) => {
            out.error("index", format!("{}: {e}", super::MANIFEST));
            return None;
        }
    };
    if let Err(e) = pack::check_index(&ix) {
        let d = e.detail.as_ref().and_then(Value::as_array).cloned().unwrap_or_default();
        if d.is_empty() { out.error("index", e.message) } else { d.iter().filter_map(Value::as_str).for_each(|m| out.error("index", m)) }
        return Some(ix);
    }
    // every file first: present, the size and sha256 the index gives, the limits
    let mut total = 0u64;
    let mut ok = true;
    let check_file = |what: &str, sha: &str, size: Option<u64>, max: u64, total: &mut u64, out: &mut Out| -> Option<PathBuf> {
        let sha = sha.to_ascii_lowercase();
        if !is_sha256(&sha) {
            out.error("index", format!("{what}: no sha256 of its file"));
            return None;
        }
        let p = files.join(&sha);
        let meta = match std::fs::symlink_metadata(&p) {
            Ok(m) if m.is_file() => m,
            _ => {
                out.error("missing-file", format!("{what}: its file {sha} is not there"));
                return None;
            }
        };
        if meta.len() > max {
            out.error("size", format!("{what}: {} bytes, at most {max}", meta.len()));
            return None;
        }
        if let Some(s) = size && s != meta.len() {
            out.error("size", format!("{what}: {} bytes, the index says {s}", meta.len()));
            return None;
        }
        *total += meta.len();
        match crate::hash::sha256_file(&p) {
            Ok((have, _)) if have == sha => Some(p),
            Ok((have, _)) => {
                out.error("hash", format!("{what}: the file hashes to {have}, the index says {sha}"));
                None
            }
            Err(e) => {
                out.error("read", format!("{what}: {}", e.message));
                None
            }
        }
    };
    let mut parts: Vec<(String, PathBuf, bool)> = Vec::new(); // (zip path or prefix, file, plugin)
    // the mods on kiln.nexus, by the version file that holds them: not part of the pack's size
    let mut pointed: BTreeMap<(&str, u64), Vec<&PackMod>> = BTreeMap::new();
    for m in &ix.mods {
        let what = format!("mod {}", m.id);
        if let Some(s) = &m.source {
            shas.push((m.id.clone(), s.sha256.clone()));
            pointed.entry((s.sha256.as_str(), s.size)).or_default().push(m);
            continue;
        }
        let Some(f) = &m.file else {
            out.error("index", format!("{what}: mods[].file (the archive Crucible stores) is missing"));
            ok = false;
            continue;
        };
        shas.push((m.id.clone(), f.sha256.to_ascii_lowercase()));
        match check_file(&what, &f.sha256, Some(f.size), MAX_FILE, &mut total, out) {
            Some(p) => parts.push((m.path.clone(), p, m.kind == ModKind::Plugin)),
            None => ok = false,
        }
    }
    if let Some(l) = &ix.layer {
        match &l.file {
            Some(f) => {
                shas.push((l.id.clone(), f.sha256.to_ascii_lowercase()));
                match check_file("the pack layer", &f.sha256, Some(f.size), MAX_FILE, &mut total, out) {
                    Some(p) => parts.push((l.path.clone(), p, false)),
                    None => ok = false,
                }
            }
            None => {
                out.error("index", "layer.file (the archive Crucible stores) is missing");
                ok = false;
            }
        }
    }
    let mut blobs = Vec::new();
    for o in &ix.overrides {
        match check_file(&format!("override {}", o.path), &o.sha256, o.size, MAX_OVERRIDE, &mut total, out) {
            Some(p) => blobs.push((o.zip_path(), p)),
            None => ok = false,
        }
    }
    if total > MAX_PACK {
        out.error("size", format!("the pack's files are {total} bytes: at most {} GiB", MAX_PACK >> 30));
        ok = false;
    }
    // with the mods it links to, a pack holds to the same limits as if it carried them: the files' sizes before one is
    // read, and what they unpack to while they are
    let linked = pointed.keys().fold(0u64, |n, (_, size)| n.saturating_add(*size));
    let fits = linked == 0 || total.saturating_add(linked) <= MAX_PACK;
    if !fits && total <= MAX_PACK {
        out.error("size", format!("the pack and the mods it links to are {} bytes together: at most {} GiB", total.saturating_add(linked), MAX_PACK >> 30));
    }
    ok &= fits;
    // the parts of each kiln.nexus file, for the zip: (path in it, file)
    let mut loose: Vec<(String, PathBuf)> = Vec::new();
    let site = out_zip.with_file_name("site");
    let mut room = MAX_EXPANDED;
    for (n, ((sha, size), mods)) in pointed.iter().enumerate().take_while(|_| fits) {
        let ids: Vec<&str> = mods.iter().take(5).map(|m| m.id.as_str()).collect();
        let what = format!("{} {}{} (linked)", if mods.len() == 1 { "mod" } else { "mods" }, ids.join(", "), if mods.len() > ids.len() { "…" } else { "" });
        // Crucible leaves out the file of a version nobody can get any more
        if !files.join(sha).is_file() {
            out.error("missing-file", format!("{what}: the version this pack links to is no longer given out"));
            ok = false;
            continue;
        }
        let taken = check_file(&what, sha, Some(*size), MAX_FILE, &mut 0, out)
            .and_then(|p| site_parts(&p, mods, &site.join(n.to_string()), &mut room, shas, out));
        match taken {
            Some(files) => loose.extend(files),
            None => ok = false,
        }
        if room == 0 {
            out.error("size", format!("the mods this pack links to unpack to more than {} together", mib(MAX_EXPANDED)));
            ok = false;
            break;
        }
    }
    if !ok {
        return Some(ix);
    }
    let r = (|| -> std::result::Result<(), String> {
        let packed_bound = loose.iter().try_fold(total, |sum, (_, path)|
            std::fs::metadata(path).map(|m| sum.saturating_add(m.len()))).map_err(|e| e.to_string())?;
        crate::mod_size::room(out_zip, packed_bound, 0, false, 1).map_err(|e| e.message)?;
        let f = std::fs::File::create(out_zip).map_err(|e| e.to_string())?;
        let mut w = zip::ZipWriter::new(f);
        let opts = zip::write::SimpleFileOptions::default().compression_method(zip::CompressionMethod::Stored);
        // the files a version's archive gave, unpacked by now: not at their full size a second time
        let packed = opts.compression_method(zip::CompressionMethod::Deflated).compression_level(Some(1));
        w.start_file(super::MANIFEST, opts).map_err(|e| e.to_string())?;
        w.write_all(&bytes).map_err(|e| e.to_string())?;
        let mut entries = 0usize;
        for (prefix, p, plugin) in &parts {
            let mut a = pack::open_pack_zip(p).map_err(|e| format!("{prefix}: {e}"))?;
            entries += a.len();
            if entries > MAX_ENTRIES {
                return Err(format!("the pack's archives hold more than {MAX_ENTRIES} entries"));
            }
            let mut files_in = 0;
            for i in 0..a.len() {
                let e = a.by_index_raw(i).map_err(|e| format!("{prefix}: {e}"))?;
                let name = e.name().map_err(|e| format!("{prefix}: {e}"))?.to_string();
                if e.is_dir() {
                    drop(e);
                    let dir = a.by_index(i).map_err(|e| e.to_string())?;
                    crate::quick::copy_zip_entry(dir, std::io::sink(), 0, &mut crate::task::NoProgress, "Checking pack")
                        .map_err(|e| e.message)?;
                    continue;
                }
                files_in += 1;
                let to = if *plugin {
                    if files_in > 1 {
                        return Err(format!("{prefix}: a plugin's archive holds one file"));
                    }
                    prefix.clone()
                } else {
                    format!("{prefix}/{name}")
                };
                w.raw_copy_file_rename(e, to).map_err(|e| format!("{prefix}: {e}"))?;
            }
        }
        for (to, p) in &loose {
            entries += 1;
            if entries > MAX_ENTRIES {
                return Err(format!("the pack's mods hold more than {MAX_ENTRIES} files"));
            }
            let mut src = std::fs::File::open(p).map_err(|e| e.to_string())?;
            let len = src.metadata().map_err(|e| e.to_string())?.len();
            w.start_file(to.as_str(), packed.large_file(len >= 0xFFFF_0000)).map_err(|e| e.to_string())?;
            std::io::copy(&mut src, &mut w).map_err(|e| e.to_string())?;
            // Check between mods, allowing room for the last file written.
            if std::fs::metadata(out_zip).map_err(|e| e.to_string())?.len() > MAX_PACK + MAX_FILE {
                return Err(format!("the pack and the mods it links to are more than {} packed", mib(MAX_PACK)));
            }
        }
        let mut override_bytes = 0;
        for (to, p) in &blobs {
            w.start_file(to.as_str(), opts).map_err(|e| e.to_string())?;
            let bytes = pack::read_pack_override(p, &mut override_bytes).map_err(|e| e.message)?;
            w.write_all(&bytes).map_err(|e| e.to_string())?;
        }
        w.finish().map_err(|e| e.to_string())?;
        Ok(())
    })();
    // in the zip now: gone before the zip is unpacked beside them
    remove_tree(&site);
    if let Err(e) = r {
        out.error("zip", e);
    }
    Some(ix)
}

/// A folder of the check's own, gone with what an import left read-only in it (what stays goes with the work folder).
fn remove_tree(dir: &Path) {
    if dir.exists() {
        let _ = crate::util::make_tree_writable(dir);
        let _ = std::fs::remove_dir_all(dir);
    }
}

/// The parts `mods` name of one version's file from kiln.nexus, taken the way the launcher takes a mod from there: its
/// Library imports the whole file (here a new one below `work`), so the hash compared is the one an install would have.
/// -> every file of those parts by its path in the pack's zip. `shas` gets the hashes of every mod the file holds, named
/// or not (they all come with it): the blocklist is asked about each. room: the bytes such files may still unpack to, all
/// of the pack's together; 0 afterwards when this one took more (one archive is held to the import's own limits before).
/// None: the findings say why.
fn site_parts(file: &Path, mods: &[&PackMod], work: &Path, room: &mut u64, shas: &mut Vec<(String, String)>, out: &mut Out) -> Option<Vec<(String, PathBuf)>> {
    use std::io::Read;
    let first = mods.first()?;
    let cannot = |out: &mut Out, why: String| {
        for m in mods {
            out.add(Level::Error, "source", format!("mod {}: {why}", m.id), Some(&m.id), None);
        }
    };
    if claimed_entries(file).is_some_and(|n| n > MAX_ENTRIES as u64) {
        cannot(out, format!("its file on the mod's own page holds more than {MAX_ENTRIES} files"));
        return None;
    }
    let mut head = [0u8; 4];
    let got = std::fs::File::open(file).and_then(|mut f| f.read(&mut head)).unwrap_or(0);
    // the file is called by its sha256 here: the Library goes by the name's ending, and names a mod that states no id
    // after the file
    let id = &first.id;
    let names: Vec<String> = match &head[..got.min(2)] {
        b"MZ" => vec![first.path.rsplit('/').next().filter(|_| first.kind == ModKind::Plugin).map_or_else(|| format!("{id}.dll"), str::to_string)],
        b"7z" => vec![format!("{id}.7z")],
        b"Ra" => vec![format!("{id}.rar")],
        // a package and a plain archive are both zips
        _ if mods.iter().any(|m| m.content_hash.is_some()) => vec![crate::mod_package::filename(id), format!("{id}.zip")],
        _ => vec![format!("{id}.zip"), crate::mod_package::filename(id)],
    };
    // what the first import that worked says is wrong, else why none did
    let mut problems: Vec<(&'static str, &str, String)> = Vec::new();
    let mut unread: Vec<(&'static str, &str, String)> = Vec::new();
    for (i, name) in names.iter().enumerate() {
        let dir = work.join(i.to_string());
        let dirs = crate::paths::DataDirs::at(dir.join("data"));
        let copy = dir.join("in").join(name);
        let report = crate::mod_size::room(&dir, first.source.as_ref()?.size, 0, false, 1)
            .and_then(|()| std::fs::create_dir_all(dir.join("in")).and_then(|()| std::fs::copy(file, &copy)).map_err(Error::from))
            .and_then(|_| crate::quick::preflight_import_path(&copy))
            .and_then(|()| crate::library::with_import_hints(pack::entry_hints(mods.iter().copied()),
                || crate::library::import(&dirs, std::slice::from_ref(&copy), &mut crate::task::NoProgress)))
            .and_then(|report| Ok((report, crate::library::list(&dirs, None)?)));
        let _ = std::fs::remove_dir_all(dir.join("in"));
        let mut made = Vec::new();
        walk(&dir, &mut made);
        *room = room.saturating_sub(made.iter().filter_map(|(_, p)| std::fs::symlink_metadata(p).ok()).map(|m| m.len()).sum());
        if *room == 0 {
            remove_tree(work);
            return None;
        }
        let (report, listed) = match report {
            Ok(r) => r,
            Err(e) => {
                remove_tree(&dir);
                unread = mods.iter().map(|m| ("source", m.id.as_str(), format!("its file on the mod's own page cannot be read: {}", e.message))).collect();
                continue;
            }
        };
        let held: Vec<&crate::library::LibraryRef> = report.imported.iter().chain(&report.existing).collect();
        // a package's own identity, which its Library entry's hash is not
        let content = |r: &crate::library::LibraryRef| listed.iter().filter(|e| e.kind == r.kind && e.id == r.id).flat_map(|e| &e.versions)
            .find(|v| v.version == r.version && v.hash == r.hash).and_then(|v| v.content_hash.clone());
        let mut files = Vec::new();
        let mut wrong: Vec<(&'static str, &str, String)> = Vec::new();
        for m in mods {
            let found = held.iter().find(|r| r.kind == m.kind && r.id == m.id && r.hash == m.hash)
                .and_then(|r| Some((content(r), r.version.as_str(), pack::library_part(&dirs, r)?)));
            let another = |there: &str, here: &str| ("hash", m.id.as_str(),
                format!("the file on the mod's own page holds another build of it than this pack names. Add it again from there ({there} there, {here} in the pack)"));
            match found {
                Some((c, _, _)) if c != m.content_hash => wrong.push(another(c.as_deref().unwrap_or("no package"), m.content_hash.as_deref().unwrap_or("no package"))),
                // a profile names a Library entry by its number too: with another one the pack installs and does not load it
                Some((_, version, _)) if version != m.version => wrong.push(("version", &m.id,
                    format!("its file on the mod's own page is version {version} of it, and this pack says {}. Add it again from there", m.version))),
                Some((_, _, part)) => files.extend(part.into_iter().map(|(rel, p)| {
                    (if m.kind == ModKind::Plugin { m.path.clone() } else { format!("{}/{rel}", m.path) }, p)
                })),
                None => wrong.push(match held.iter().find(|r| r.kind == m.kind && r.id == m.id) {
                    Some(r) => another(&r.hash, &m.hash),
                    None => ("source", &m.id, format!("its file on the mod's own page holds no {} mod {}{}", m.kind.as_str(), m.id,
                        report.skipped.first().map(|s| format!(" ({})", s.reason)).unwrap_or_default())),
                }),
            }
        }
        if wrong.is_empty() {
            for r in &held {
                shas.push((first.id.clone(), r.hash.clone()));
                shas.extend(content(r).map(|c| (first.id.clone(), c)));
            }
            return Some(files);
        }
        remove_tree(&dir);
        if problems.is_empty() {
            problems = wrong;
        }
    }
    for (code, id, why) in if problems.is_empty() { unread } else { problems } {
        out.add(Level::Error, code, format!("mod {id}: {why}"), Some(id), None);
    }
    None
}

/// The `.kiln` packages of a pack's mods, each unpacked once into the check's work folder by the launcher's own reader
/// (`mod_package::content` and `Content::unpack`: its rules for names, links, sizes and CRCs). The reader is bounded
/// only by the sizes a package declares, so the pack's limits apply first, to all of a pack's packages together, read
/// from each central directory before anything is inflated: [`MAX_FILE`] an entry, [`MAX_EXPANDED`] and
/// [`MAX_ENTRIES`] in all. Depth one: a package inside a package is never opened.
struct Nested {
    dir: PathBuf,
    made: usize,
    limits: Limits,
    expanded: u64,
    entries: u64,
    /// Each package opened so far: the folder it is unpacked in, or why it is not.
    opened: BTreeMap<PathBuf, std::result::Result<PathBuf, Shut>>,
}

/// What a pack's packages may hold together ([`Nested`]): the pack's own limits.
#[derive(Debug, Clone, Copy)]
struct Limits {
    file: u64,
    expanded: u64,
    entries: u64,
}

impl Limits {
    const PACK: Limits = Limits { file: MAX_FILE, expanded: MAX_EXPANDED, entries: MAX_ENTRIES as u64 };
}

/// Why a package was not opened.
#[derive(Debug, Clone, PartialEq, Eq)]
enum Shut {
    /// Over the pack's limits, as its central directory says: Kiln may well read it, the check does not.
    Limits(String),
    /// Not a package Kiln's reader takes (it would not install either).
    Unreadable(String),
}

impl Nested {
    fn new(dir: PathBuf, limits: Limits) -> Self {
        Nested { dir, made: 0, limits, expanded: 0, entries: 0, opened: BTreeMap::new() }
    }

    fn next_dir(&mut self, tag: &str) -> PathBuf {
        self.made += 1;
        self.dir.join(format!("{tag}-{}", self.made))
    }

    /// The folder `pkg` is unpacked in (once), or why it is not.
    fn open(&mut self, pkg: &Path) -> std::result::Result<PathBuf, Shut> {
        if let Some(r) = self.opened.get(pkg) {
            return r.clone();
        }
        let r = self.unpack(pkg);
        self.opened.insert(pkg.to_path_buf(), r.clone());
        r
    }

    fn unpack(&mut self, pkg: &Path) -> std::result::Result<PathBuf, Shut> {
        self.admit(pkg)?;
        let unreadable = |e: Error| Shut::Unreadable(e.message);
        let c = crate::mod_package::content(pkg).map_err(unreadable)?;
        std::fs::create_dir_all(&self.dir).map_err(|e| Shut::Unreadable(e.to_string()))?;
        let to = self.next_dir("package");
        c.unpack(pkg, &to).map_err(unreadable)?;
        // the host's copy is read-only; the check's goes with its work folder on every system
        let _ = crate::util::make_tree_writable(&to);
        Ok(to)
    }

    /// The pack's limits, from the package's central directory alone (nothing is inflated): every entry, the sizes they
    /// declare (the reader then holds each to its size), and the count, with this pack's packages before it.
    fn admit(&mut self, pkg: &Path) -> std::result::Result<(), Shut> {
        let Limits { file, expanded, entries } = self.limits;
        let unreadable = |e: zip::result::ZipError| Shut::Unreadable(crate::util::zip_says(&e));
        let too_many = || Shut::Limits(format!("the pack's packages hold more than {entries} entries"));
        let claimed = claimed_entries(pkg).ok_or_else(|| Shut::Unreadable("not a zip archive".into()))?;
        if self.entries.saturating_add(claimed) > entries {
            return Err(too_many());
        }
        let f = std::fs::File::open(pkg).map_err(|e| Shut::Unreadable(e.to_string()))?;
        let allowance = crate::mod_size::expanded(f.metadata().map_err(|e| Shut::Unreadable(e.to_string()))?.len());
        let mut a = zip::ZipArchive::new(f).map_err(unreadable)?;
        // the count the table holds, whatever the end record said
        if self.entries.saturating_add(a.len() as u64) > entries {
            return Err(too_many());
        }
        let mut total = 0u64;
        for i in 0..a.len() {
            let size = a.by_index_raw(i).map_err(unreadable)?.size();
            if size > file {
                return Err(Shut::Limits(format!("an entry declares {size} bytes, more than {} a file", mib(file))));
            }
            total = total.saturating_add(size);
        }
        if total > allowance {
            return Err(Shut::Limits(crate::mod_size::too_large(allowance).message));
        }
        if self.expanded.saturating_add(total) > expanded {
            return Err(Shut::Limits(format!("the pack's packages unpack to more than {} together", mib(expanded))));
        }
        self.entries += a.len() as u64;
        self.expanded += total;
        Ok(())
    }
}

/// Bytes as people read a limit: "512 MiB", "4 GiB" (a test's small limits in bytes).
fn mib(n: u64) -> String {
    match n {
        n if n >= 1 << 30 && n % (1 << 30) == 0 => format!("{} GiB", n >> 30),
        n if n >= 1 << 20 && n % (1 << 20) == 0 => format!("{} MiB", n >> 20),
        n => format!("{n} bytes"),
    }
}

impl Drop for Nested {
    /// A package the reader gave up on half way may leave read-only files behind; the work folder goes whole.
    fn drop(&mut self) {
        let _ = crate::util::make_tree_writable(&self.dir);
    }
}

/// A packaged Kiln mod (its index entry has a contentHash): Crucible stores its Library wrapper (kiln.mod.json, its
/// icons and `<id>.kiln`), and the launcher installs it only when the wrapper is that package's own and the package is
/// the contentHash's (`mod_package::pack_import_path`). The check asks the same, then puts the package, unpacked, in
/// the wrapper's place: the code scan, the resolver, the data conflicts and lint see the mod as Kiln.Host loads it
/// (the package's manifest, entry assembly, side and API version). Returns the package's file name.
fn unpack_packaged(m: &PackMod, dir: &Path, nested: &mut Nested, out: &mut Out) -> Option<String> {
    let expected = m.content_hash.as_deref().filter(|_| m.kind == ModKind::Kiln && dir.is_dir())?;
    let file = crate::mod_package::filename(&m.id);
    let id = Some(m.id.as_str());
    let what = format!("{} {}", m.id, m.version);
    let pkg = dir.join(&file);
    if !std::fs::symlink_metadata(&pkg).is_ok_and(|x| x.is_file()) {
        out.add(Level::Error, "package", format!("{what}: the index names a packaged mod (contentHash), but its archive holds no {file}"), id, Some(&file));
        return None;
    }
    // a package that cannot be read: the code scan says so (it opens every .kiln of a mod)
    let unpacked = nested.open(&pkg).ok()?;
    // the install's own rule, to the letter (mod_package::pack_import_path)
    match crate::hash::mod_identity(dir).and_then(|wrapper| crate::mod_package::wrapper_content_hash(dir, &file, &wrapper)) {
        Ok(have) if have == expected => {}
        Ok(have) => {
            out.add(Level::Error, "package", format!("{what}: {file} is {have}, the index's contentHash says {expected}"), id, Some(&file));
            return None;
        }
        Err(e) if e.code == ErrorCode::HashMismatch => {
            out.add(Level::Error, "package", format!("{what}: its kiln.mod.json or icon is not the one in {file} (the launcher refuses it)"), id, Some(&file));
            return None;
        }
        Err(e) => {
            out.add(Level::Error, "package", format!("{what}: the launcher would not install {file}: {}", e.message), id, Some(&file));
            return None;
        }
    }
    let aside = nested.next_dir("wrapper");
    if let Err(e) = std::fs::rename(dir, &aside) {
        out.add(Level::Error, "read", format!("{what}: {e}"), id, None);
        return None;
    }
    if let Err(e) = std::fs::rename(&unpacked, dir) {
        let _ = std::fs::rename(&aside, dir);
        out.add(Level::Error, "read", format!("{what}: {e}"), id, None);
        return None;
    }
    nested.opened.remove(&pkg);
    Some(file)
}

/// `packaged`: the mod's folder holds its package, unpacked by [`unpack_packaged`] (that file's name).
fn mod_report(m: &PackMod, dir: Option<&Path>, packaged: Option<&str>, nested: &mut Nested, out: &mut Out) -> ModReport {
    let mut r = ModReport {
        kind: m.kind, id: m.id.clone(), version: m.version.clone(), hash: m.hash.clone(), name: m.name.clone(), authors: vec![], url: None,
        license: None, updates: None, code: CodeScan::default(), capabilities: Capabilities::default(), blocked: false, source: m.source.clone(),
    };
    let Some(dir) = dir else { return r };
    match m.kind {
        ModKind::Kiln => {
            if let Ok(k) = crate::manifest::read_kiln(dir) {
                r.name = Some(k.name.clone());
                r.authors = k.authors.clone();
                r.url = k.url.clone();
                r.license = k.license.clone();
                r.updates = k.updates.clone();
                r.capabilities = Capabilities { features: k.features.clone(), advanced: k.advanced, boot: k.boot, writes: None };
            }
            if let Ok(t) = std::fs::read(dir.join(crate::hash::MOD_MANIFEST))
                && let Ok(v) = crate::jsonc::parse(&crate::manifest::decode_text(&t))
            {
                r.capabilities.writes = v.get("writes").cloned();
            }
        }
        ModKind::Native => {
            if let Ok(n) = crate::manifest::read_native(dir) {
                r.name = n.name.clone();
                r.authors = match n.authors { Some(crate::manifest::OneOrMany::One(a)) => vec![a], Some(crate::manifest::OneOrMany::Many(v)) => v, None => vec![] };
                r.url = n.url.clone();
                r.license = n.license.clone();
                r.updates = n.updates.clone();
            }
        }
        ModKind::Plugin => {}
        _ => {
            if let Some(v) = crate::engine_mods::manifest_json(dir) {
                let s = |k: &str| v.get(k).and_then(Value::as_str).map(str::to_string);
                r.name = s("name").or(r.name);
                r.authors = match v.get("authors").or_else(|| v.get("author")) {
                    Some(Value::String(a)) => vec![a.clone()],
                    Some(Value::Array(a)) => a.iter().filter_map(Value::as_str).map(str::to_string).collect(),
                    _ => vec![],
                };
                r.url = s("url").or_else(|| s("homepage")).or_else(|| s("website"));
                r.license = s("license");
            }
        }
    }
    r.code = scan_code(m, dir, packaged, nested, out);
    let id = Some(m.id.as_str());
    let c = &r.code;
    let count = c.managed.len() + c.native.len() + c.scripts.len();
    if count > 0 {
        let mut what = Vec::new();
        if !c.managed.is_empty() { what.push(format!("{} .NET assembl{}", c.managed.len(), if c.managed.len() == 1 { "y" } else { "ies" })); }
        if !c.native.is_empty() { what.push(format!("{} native file{}", c.native.len(), if c.native.len() == 1 { "" } else { "s" })); }
        if !c.scripts.is_empty() { what.push(format!("{} script{}", c.scripts.len(), if c.scripts.len() == 1 { "" } else { "s" })); }
        out.add(Level::Note, "code", format!("{} carries code: {}", m.id, what.join(", ")), id, None);
    }
    for t in &c.touches {
        let what = match t.as_str() { "network" => "uses the network", "process" => "can start or write to other programs", "registry" => "reads or writes the Windows registry", _ => t.as_str() };
        let ev: Vec<&str> = c.evidence.iter().filter(|e| e.contains(&format!("[{t}]"))).map(String::as_str).take(3).collect();
        out.add(Level::Warning, &format!("code-{t}"), format!("{} {what} ({})", m.id, ev.join("; ").replace(&format!(" [{t}]"), "")), id, None);
    }
    let caps = &r.capabilities;
    if caps.boot {
        out.add(Level::Note, "capability", format!("{} runs at boot (\"boot\")", m.id), id, None);
    }
    if caps.writes.as_ref().is_some_and(|w| !w.is_null()) {
        out.add(Level::Note, "capability", format!("{} writes files outside its config (\"writes\": {})", m.id, caps.writes.as_ref().unwrap()), id, None);
    }
    if !caps.features.is_empty() {
        out.add(Level::Note, "capability", format!("{} needs features: {}", m.id, caps.features.join(", ")), id, None);
    }
    r
}

const NET_DLLS: [&str; 11] = ["ws2_32.dll", "wsock32.dll", "wininet.dll", "winhttp.dll", "urlmon.dll", "dnsapi.dll", "iphlpapi.dll", "mswsock.dll", "httpapi.dll", "websocket.dll", "netapi32.dll"];
const PROCESS_FNS: [&str; 16] = [
    "CreateProcessA", "CreateProcessW", "CreateProcessAsUserA", "CreateProcessAsUserW", "CreateProcessWithLogonW", "CreateProcessWithTokenW",
    "ShellExecuteA", "ShellExecuteW", "ShellExecuteExA", "ShellExecuteExW", "WinExec", "CreateRemoteThread", "CreateRemoteThreadEx",
    "WriteProcessMemory", "NtCreateUserProcess", "RtlCreateUserProcess",
];
/// Names a managed assembly's metadata holds when it uses these (type and namespace names).
const MANAGED_MARKERS: [(&str, &str); 9] = [
    ("System.Net.Http", "network"), ("System.Net.Sockets", "network"), ("System.Net.WebSockets", "network"), ("HttpWebRequest", "network"),
    ("WebClient", "network"), ("ProcessStartInfo", "process"), ("RegistryKey", "registry"), ("Microsoft.Win32.Registry", "registry"),
    ("System.Net.NetworkInformation", "network"),
];

fn ext(rel: &str) -> String {
    rel.rsplit('/').next().and_then(|n| n.rsplit_once('.')).map(|(_, x)| x.to_ascii_lowercase()).unwrap_or_default()
}

/// The code a mod carries: its own files, and those of each `.kiln` package in it ([`Nested`], depth one). `packaged`:
/// its folder holds its package, unpacked by [`unpack_packaged`] (paths are shown inside that file, as for any package).
fn scan_code(m: &PackMod, root: &Path, packaged: Option<&str>, nested: &mut Nested, out: &mut Out) -> CodeScan {
    let mut c = CodeScan::default();
    let id = Some(m.id.as_str());
    let deeper = |rel: &str, out: &mut Out| {
        out.add(Level::Note, "package", format!("{}: {rel} is a package inside a package, not opened (Kiln never loads one)", m.id), id, Some(rel));
    };
    let mut files = Vec::new();
    if root.is_file() {
        files.push((root.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default(), root.to_path_buf()));
    } else {
        walk(root, &mut files);
    }
    for (rel, p) in files {
        let rel = match packaged { Some(pkg) => format!("{pkg}/{rel}"), None => rel };
        if ext(&rel) != crate::mod_package::EXTENSION {
            scan_file(&mut c, rel, &p);
        } else if packaged.is_some() {
            deeper(&rel, out);
        } else {
            match nested.open(&p) {
                Ok(dir) => {
                    let mut inner = Vec::new();
                    walk(&dir, &mut inner);
                    for (r, ip) in inner {
                        let r = format!("{rel}/{r}");
                        if ext(&r) == crate::mod_package::EXTENSION { deeper(&r, out) } else { scan_file(&mut c, r, &ip) }
                    }
                }
                Err(e) => {
                    // a packaged mod's own package: what Kiln.Host loads goes unchecked (and an unreadable one does not
                    // install); any other is a file the mod's code may read
                    let own = m.content_hash.is_some() && rel == crate::mod_package::filename(&m.id);
                    let level = if own { Level::Error } else { Level::Warning };
                    let why = match e {
                        Shut::Limits(why) => format!("is over the limits the check opens packages to ({why})"),
                        Shut::Unreadable(why) => format!("is no .kiln package Kiln can read ({why})"),
                    };
                    out.add(level, "package", format!("{}: {rel} {why}, so the code in it was not checked", m.id), id, Some(&rel));
                }
            }
        }
    }
    c.evidence.truncate(50);
    c
}

/// One file of a mod by its path there: a PE (managed or native, what it imports), a native library, a script.
fn scan_file(c: &mut CodeScan, rel: String, p: &Path) {
    let x = ext(&rel);
    match x.as_str() {
        "dll" | "exe" | "asi" | "sys" => {
            let small = std::fs::metadata(p).is_ok_and(|m| m.len() <= MAX_SCAN);
            let bytes = if small { std::fs::read(p).ok() } else { None };
            let facts = bytes.as_deref().and_then(|b| crate::pe::code_facts(b).ok());
            match (&facts, &bytes) {
                (Some(f), Some(b)) if f.managed => {
                    c.managed.push(rel.clone());
                    for (marker, what) in MANAGED_MARKERS {
                        if crate::pe::contains_text(b, marker) {
                            c.touches.insert(what.to_string());
                            c.evidence.push(format!("{rel} references {marker} [{what}]"));
                        }
                    }
                }
                (Some(f), _) => {
                    c.native.push(rel.clone());
                    for (dll, fns) in &f.imports {
                        if NET_DLLS.contains(&dll.as_str()) {
                            c.touches.insert("network".into());
                            c.evidence.push(format!("{rel} imports {dll} ({}) [network]", fns.iter().take(4).cloned().collect::<Vec<_>>().join(", ")));
                        }
                        let pf: Vec<&str> = fns.iter().map(String::as_str).filter(|f| PROCESS_FNS.contains(f)).collect();
                        if !pf.is_empty() {
                            c.touches.insert("process".into());
                            c.evidence.push(format!("{rel} imports {} [process]", pf.join(", ")));
                        }
                        let reg: Vec<&str> = fns.iter().map(String::as_str)
                            .filter(|f| f.starts_with("Reg") && (dll == "advapi32.dll" || dll == "kernelbase.dll" || dll.starts_with("api-ms-win-core-registry"))).collect();
                        if !reg.is_empty() {
                            c.touches.insert("registry".into());
                            c.evidence.push(format!("{rel} imports {} [registry]", reg.iter().take(4).cloned().collect::<Vec<_>>().join(", ")));
                        }
                    }
                }
                _ => c.native.push(rel.clone()), // too large, or not a PE we read: listed as native code
            }
        }
        "so" | "dylib" => c.native.push(rel),
        "lua" | "js" | "mjs" | "py" | "ps1" | "psm1" | "bat" | "cmd" | "sh" | "vbs" => c.scripts.push(rel),
        _ => {}
    }
}

/// Every file below `root` by its path there ('/' between folders), in name order, folders where they sort. Links are
/// never followed. No depth limit (a file deep down is still seen: a pack's folders are as deep as its zip says), and at
/// most [`MAX_ENTRIES`] + 1 files (no pack, and none of its packages together, holds more).
fn walk(root: &Path, out: &mut Vec<(String, PathBuf)>) {
    let sorted = |dir: &Path| {
        let mut v: Vec<_> = std::fs::read_dir(dir).map(|rd| rd.flatten().collect()).unwrap_or_default();
        v.sort_by_key(|e| e.file_name());
        v.into_iter()
    };
    let mut stack = vec![(sorted(root), String::new())];
    while let Some((entries, rel)) = stack.last_mut() {
        let Some(e) = entries.next() else {
            stack.pop();
            continue;
        };
        let name = e.file_name().to_string_lossy().into_owned();
        let r = if rel.is_empty() { name } else { format!("{rel}/{name}") };
        match e.file_type() {
            Ok(t) if t.is_dir() => stack.push((sorted(&e.path()), r)),
            Ok(t) if t.is_file() => {
                out.push((r, e.path()));
                if out.len() > MAX_ENTRIES {
                    return;
                }
            }
            _ => {}
        }
    }
}

/// The overrides, the server settings and the layer's settings-like files: the secret scan of the build, again.
fn secrets(r: &ReadPack, root: &Path, out: &mut Out) {
    for ((_, path), bytes) in &r.overrides {
        for f in pack::secret_findings(path, &crate::manifest::decode_text(bytes)) {
            out.add(Level::Error, "secret", format!("something private may be in an override: {f}"), None, Some(path));
        }
    }
    if let Some(s) = r.index.server.as_ref().and_then(|s| s.settings.as_ref()) {
        for f in pack::secret_value_findings("server settings", s) {
            out.add(Level::Error, "secret", format!("something private may be in the server settings: {f}"), None, None);
        }
    }
    if let Some(l) = &r.index.layer {
        let mut files = Vec::new();
        walk(&root.join(&l.path), &mut files);
        for (rel, p) in files {
            if crate::settings_files::is_settings_extension(&rel) && std::fs::metadata(&p).is_ok_and(|m| m.len() <= 4 << 20)
                && let Ok(b) = std::fs::read(&p)
            {
                for f in pack::secret_findings(&format!("layer/{rel}"), &crate::manifest::decode_text(&b)) {
                    out.add(Level::Error, "secret", format!("something private may be in the pack layer: {f}"), Some(&l.id), Some(&format!("layer/{rel}")));
                }
            }
        }
    }
}

/// The Kiln mods (and the layer) through the resolver on each side they run on: dependencies, incompatible mods,
/// load order cycles, inside the pack.
fn resolve(ix: &PackIndex, root: &Path, opts: &CheckOptions, out: &mut Out, server_admin: Option<ServerAdmin>) -> Result<()> {
    use crate::manifest::RunSide;
    use crate::resolver::{Candidate, Environment, ModState, resolve};
    use pack::Need;
    let kiln = opts.kiln.clone().unwrap_or_else(|| crate::version().to_string());
    let api = opts.api.clone().unwrap_or_else(|| crate::profile::KILN_API.to_string());
    let mut seen = BTreeSet::new();
    let (admin, component) = crate::runtime_parts::bundled_admin()?;
    let found = format!(", found {} {}", admin.manifest.id, admin.manifest.version);
    let bundled = format!("{found} (the one that comes with Kiln)");
    for side in [RunSide::Server, RunSide::Client] {
        let mut cands = Vec::new();
        let mut required = BTreeMap::new();
        for m in ix.mods.iter().filter(|m| m.kind == ModKind::Kiln && m.on(&BTreeMap::new())) {
            let need = if side == RunSide::Server { m.env().server } else { m.env().client };
            if need == Need::Unsupported {
                continue;
            }
            // the install leaves this copy out (server_admin): the server runs the one that comes with Kiln
            if side == RunSide::Server && m.id == ADMIN_ID && server_admin == Some(ServerAdmin::NotNeeded) {
                continue;
            }
            let dir = root.join(&m.path);
            let (manifest, error) = match crate::manifest::read_kiln(&dir) {
                Ok(k) => (Some(k), None),
                Err(e) => (None, Some(e.message)),
            };
            required.insert(m.id.clone(), m.dep == pack::Dep::Required);
            cands.push(Candidate { dir: m.path.clone(), manifest, error });
        }
        if let Some(l) = &ix.layer {
            let dir = root.join(&l.path);
            if let Ok(k) = crate::manifest::read_kiln(&dir) {
                required.insert(l.id.clone(), true);
                cands.push(Candidate { dir: l.path.clone(), manifest: Some(k), error: None });
            }
        }
        if cands.is_empty() {
            continue;
        }
        // A profile folder wins over a runtime drop-in (ModManager.LoadAll). Respect both the
        // pack's listed id and the actual manifest, even if one is wrong or unreadable.
        let on: Vec<_> = cands.iter().filter_map(|c| c.manifest.as_ref()).collect();
        let supplied = required.contains_key(&admin.manifest.id) || on.iter().any(|m| m.id == admin.manifest.id);
        let use_admin = !supplied && (component.is_default_for(side) || (component.is_for(side)
            && !crate::runtime_parts::needed(&on, std::slice::from_ref(&admin)).is_empty()));
        if use_admin {
            cands.push(Candidate { dir: admin.folder.clone(), manifest: Some(admin.manifest.clone()), error: None });
        }
        let env = Environment { kiln: kiln.clone(), api: api.clone(), side, unavailable_features: vec![], loaded: vec![], hosting: side == RunSide::Client };
        let res = match resolve(&cands, &env) {
            Ok(r) => r,
            Err(e) => {
                out.add(Level::Warning, "resolve", format!("the load order could not be worked out: {}", e.message), None, None);
                continue;
            }
        };
        for r in res.rejected {
            if r.state == ModState::Skipped || (use_admin && r.dir == admin.folder) {
                continue;
            }
            // A dependent can repeat the version failure in its own reason. Label the found copy
            // before deduplication, as the same version can come from different sources on each side.
            let reason = if use_admin { r.reason.replacen(&found, &bundled, 1) } else { r.reason };
            if !seen.insert((r.id.clone(), reason.clone())) {
                continue;
            }
            // a mod newer than this checker's Kiln is the player's launcher's question, not the pack's fault
            let newer_kiln = reason.starts_with("needs Kiln");
            let level = if newer_kiln || !required.get(&r.id).copied().unwrap_or(true) { Level::Warning } else { Level::Error };
            let on = if side == RunSide::Server { "servers" } else { "game clients" };
            out.add(level, "resolve", format!("{} does not load on {on}: {reason}", r.id), Some(&r.id), None);
        }
    }
    Ok(())
}

/// The `server-install` warning ([`server_admin`]): the install's refusal of a pack's own Kiln.Admin, for its author.
const ADMIN_ON_SERVER: &str = "A local dedicated server won't install this pack while it includes kiln-admin. \
    Remove the bundled copy or exclude it from the server side. Kiln supplies its own.";

/// What a local dedicated server's install (pack::install_server) does with the kiln-admin copy a pack puts on a server.
#[derive(Clone, Copy, PartialEq, Eq)]
enum ServerAdmin {
    /// Left out: its manifest says side "client". The server runs the Kiln.Admin that comes with Kiln.
    NotNeeded,
    /// Refused as part of Kiln, and the whole pack with it (server::manage::exact).
    Refused,
}

/// Asks the install's own plan for that copy ([`pack::plan_new_server`]) on a new, empty server in `scratch`. `None`: the
/// pack puts no kiln-admin on a server, or the install can't take the copy (its own failure, not Kiln.Admin's refusal).
/// The copy alone decides it: the rest of the pack can stop the install earlier, but never makes a server take the copy.
/// So no other mod is imported, which for a large pack would flush every file and write it all to disk once more.
/// `unpacked`: the pack as its zip lays it out, packages still in their wrappers.
fn server_admin(r: &ReadPack, unpacked: &Path, scratch: &Path) -> Option<ServerAdmin> {
    let m = r.index.find(ModKind::Kiln, ADMIN_ID).filter(|m| pack::placed_on_server(m, &BTreeMap::new()))?;
    let named = |items: &[crate::server::add::ServerAddItem]| items.iter().any(|i| i.entry.kind == m.kind && i.entry.id == m.id);
    let plan = pack::plan_new_server(m, unpacked, scratch).ok()?;
    if named(&plan.not_needed) {
        return Some(ServerAdmin::NotNeeded);
    }
    named(&plan.refused).then_some(ServerAdmin::Refused)
}

/// Kiln mods' data packs in load order (the creator's order, else the index's), the layer last.
fn data_conflicts(ix: &PackIndex, root: &Path, opts: &CheckOptions) -> (Vec<DataConflict>, bool) {
    let kiln: Vec<&PackMod> = ix.mods.iter().filter(|m| m.kind == ModKind::Kiln).collect();
    let mut order: Vec<&PackMod> = ix.order.kiln.iter().filter_map(|id| kiln.iter().find(|m| &m.id == id).copied()).collect();
    for m in &kiln {
        if !order.iter().any(|o| o.id == m.id) {
            order.push(m);
        }
    }
    let mut packs: Vec<conflicts::ModPacks> = order.iter().map(|m| conflicts::read_mod(&m.id, &root.join(&m.path))).collect();
    if let Some(l) = &ix.layer {
        packs.push(conflicts::read_mod(&l.id, &root.join(&l.path)));
    }
    packs.retain(|p| !p.files.is_empty());
    conflicts::analyze_with(&packs, &opts.lint)
}

/// kiln lint on the layer with the pack's Kiln mods as its profile (DESIGN.md 6.1). Errors block; warnings show.
/// The errors about one broken block (KL314, KL327) warn: the game leaves that block out and loads the rest.
fn lint_layer(ix: &PackIndex, root: &Path, opts: &CheckOptions, out: &mut Out) {
    let Some(l) = &ix.layer else { return };
    let layer = root.join(&l.path);
    if !layer.is_dir() {
        return;
    }
    let mut lo = opts.lint.clone();
    let mods = root.join(pack::MODS_DIR).join("kiln");
    lo.profile = mods.is_dir().then_some(mods);
    let rep = crate::lint::lint_paths(&[layer], &lo);
    let prefix = format!("{}/", root.display());
    for d in rep.diagnostics {
        let left_out = d.code == crate::lint::codes::BLOCK_REF || d.code == crate::lint::codes::BLOCK_COOK;
        let level = match d.severity {
            crate::lint::Severity::Error if !left_out => Level::Error,
            crate::lint::Severity::Error | crate::lint::Severity::Warning => Level::Warning,
            _ => continue,
        };
        if d.code == crate::lint::codes::DATA_CONFLICT {
            continue; // the pack's own conflict analysis lists every pair
        }
        let file = d.file.strip_prefix(&prefix).unwrap_or(&d.file).to_string();
        out.add(level, &d.code, format!("{} ({}:{})", d.message, file, d.line), Some(&l.id), Some(&file));
    }
}

fn https(s: &str) -> Option<String> {
    let t = s.trim();
    (t.starts_with("https://") && t.len() > 8 && !t.contains(char::is_whitespace)).then(|| t.to_string())
}

/// Credits, first match wins: Kiln's own list, earlier credits on Crucible, GitHub / Nexus from the manifest's
/// "updates" (named, not fetched), the manifest's authors and url, the creator's credit, nothing.
pub fn identify(ix: &PackIndex, mods: &[ModReport], opts: &CheckOptions) -> Vec<CreditRow> {
    ix.mods.iter().map(|m| {
        let mr = mods.iter().find(|r| r.id == m.id && r.kind == m.kind);
        let row = |author: Option<String>, source: Option<String>, kind: &str, conf: &str| CreditRow {
            kind: m.kind, id: m.id.clone(), version: m.version.clone(), kdh1: m.hash.clone(), author, source, match_kind: kind.into(),
            confidence: conf.into(), nexus_mod_id: None, flag: None,
        };
        let creator = m.credit.as_ref();
        let mut r = (|| {
            if let Some(own) = &opts.own
                && let Some(o) = own.mods.iter().find(|o| o.id == m.id && o.kind == m.kind.as_str())
            {
                let sure = o.kdh1.iter().any(|h| h.eq_ignore_ascii_case(&m.hash));
                return row(Some(own.author.clone()), https(&o.source), "kiln", if sure { "certain" } else { "likely" });
            }
            let known: Vec<&KnownCredit> = opts.known.iter().filter(|k| k.kdh1.eq_ignore_ascii_case(&m.hash)).collect();
            if let Some(k) = known.first() {
                let differ = known.iter().any(|o| o.author != k.author || o.source != k.source);
                let mut r = row(Some(k.author.clone()), https(&k.source), "crucible", if differ { "conflict" } else { "likely" });
                if differ {
                    r.flag = Some("earlier packs credit this mod differently".into());
                }
                return r;
            }
            let authors = mr.map(|r| r.authors.join(", ")).filter(|a| !a.is_empty());
            match mr.and_then(|r| r.updates.as_ref()) {
                Some(UpdatesSpec::Github { repository, .. }) => {
                    let owner = repository.split('/').next().unwrap_or_default().to_string();
                    return row(authors.or(Some(owner)), Some(format!("https://github.com/{repository}")), "github", "unverified");
                }
                Some(UpdatesSpec::Nexus { mod_id, .. }) => {
                    let mut r = row(authors, Some(format!("https://www.nexusmods.com/enshrouded/mods/{mod_id}")), "nexus", "unverified");
                    r.nexus_mod_id = Some(*mod_id);
                    return r;
                }
                None => {}
            }
            let url = mr.and_then(|r| r.url.as_deref()).and_then(https);
            if authors.is_some() || url.is_some() {
                return row(authors, url, "manifest", "unconfirmed");
            }
            if let Some(c) = creator {
                return row(Some(c.author.clone()), https(&c.source), "manual", "creator");
            }
            row(None, None, "manual", "none")
        })();
        // the creator's own credit that names someone else than an earlier, confirmed one
        if let Some(c) = creator
            && r.match_kind == "crucible"
            && r.source.as_deref() != Some(c.source.as_str())
            && r.flag.is_none()
        {
            r.flag = Some(format!("the creator credits {} ({}), earlier packs {}", c.author, c.source, r.source.clone().unwrap_or_default()));
        }
        if r.nexus_mod_id.is_none()
            && let Some(id) = r.source.as_deref().and_then(nexus_id)
        {
            r.nexus_mod_id = Some(id);
        }
        r
    }).collect()
}

/// The Nexus mod id of an Enshrouded mod page URL.
fn nexus_id(url: &str) -> Option<u64> {
    let rest = url.strip_prefix("https://www.nexusmods.com/enshrouded/mods/").or_else(|| url.strip_prefix("https://nexusmods.com/enshrouded/mods/"))?;
    rest.split(['/', '?', '#']).next()?.parse().ok()
}

#[cfg(test)]
#[path = "check_tests.rs"]
mod tests;
