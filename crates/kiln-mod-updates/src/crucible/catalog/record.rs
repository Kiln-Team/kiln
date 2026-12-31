//! A version's signed record (the contract's 5.2): the only thing Kiln installs from. Checked in the contract's
//! order, for the version asked for, for the project the player chose it on, and against the feed's taken-back list.
//! A file may hold several mods (`parts`), the main one first. A version may have optional files beside the main one,
//! each with its own mods: what a record says of those, and nothing else in it, can change after publishing (`rev`).

use super::envelope::{self, Address, Check, required};
use super::failure::Failure;
use super::feed::{Feed, RevokedWhy};
use super::keys::Trusted;
use super::{Client, mod_kind};
use crate::manifest::ModKind;
use crate::net::Request;
use serde::Deserialize;
use std::collections::BTreeSet;
use unicode_normalization::UnicodeNormalization;

/// The largest record taken.
const MAX_RECORD: u64 = 1024 * 1024;
/// The largest file a record may name: what the site takes for one file (10 GiB).
const MAX_FILE: u64 = crate::mod_size::SITE_FILE;
/// How long (30 days) a withdrawn version can still be installed by someone who names it.
const GRACE_SECS: i64 = 30 * 24 * 60 * 60;

#[derive(Debug, Clone, PartialEq, Eq, Deserialize)]
pub struct RecordFile {
    pub role: String,
    /// The name to save it as: a plain file name.
    pub name: String,
    pub sha256: String,
    pub size: u64,
    /// `f/<sha256>.zip`.
    pub key: String,
    /// Of an optional file: what its author calls it, and one line about it. Words in another form than the contract's
    /// count as none.
    #[serde(default, deserialize_with = "title")]
    pub title: Option<String>,
    #[serde(default, deserialize_with = "about")]
    pub about: Option<String>,
    /// The mods in an optional file. None: Kiln does not install it, it is a download by hand.
    #[serde(default, deserialize_with = "present")]
    pub mods: Option<Vec<Part>>,
    /// What an optional file needs besides the record's own `deps`.
    #[serde(default, deserialize_with = "present")]
    pub deps: Option<Vec<RecordDep>>,
}

/// The longest title and line about an optional file, in characters.
const TITLE: usize = 80;
const ABOUT: usize = 200;

pub(super) fn title<'de, D: serde::Deserializer<'de>>(d: D) -> Result<Option<String>, D::Error> {
    words(d, TITLE)
}

pub(super) fn about<'de, D: serde::Deserializer<'de>>(d: D) -> Result<Option<String>, D::Error> {
    words(d, ABOUT)
}

fn words<'de, D: serde::Deserializer<'de>>(d: D, max: usize) -> Result<Option<String>, D::Error> {
    let said = serde_json::Value::deserialize(d)?;
    Ok(said.as_str().filter(|t| envelope::is_plain_text(t, max)).map(str::to_string))
}

/// `rev` of a record or of the feed's entry of it: a positive integer when it is there.
pub(super) fn revision<'de, D: serde::Deserializer<'de>>(d: D) -> Result<u64, D::Error> {
    match u64::deserialize(d)? {
        0 => Err(serde::de::Error::custom("rev is a positive integer")),
        n => Ok(n),
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Deserialize)]
pub struct RecordDep {
    /// `required`, `optional` or `incompatible`.
    #[serde(rename = "type")]
    pub kind_of: String,
    pub kind: String,
    #[serde(rename = "mod")]
    pub mod_id: String,
    pub range: String,
    /// The catalog project that carries it.
    #[serde(deserialize_with = "required")]
    pub project: Option<String>,
    /// For a dependency outside the catalog: what to show, and where to get it.
    #[serde(default)]
    pub name: Option<String>,
    #[serde(default)]
    pub url: Option<String>,
    /// It comes with Kiln, also what a later Kiln brings and this one does not know by name. Records written before
    /// December 23, 2026 do not say it.
    #[serde(default)]
    pub bundled: bool,
}

impl RecordDep {
    /// No mod to get: Kiln itself, what comes with it (EMF's `lua` too, for which the site has an address when Kiln's own
    /// does not fit), and XHL-Core, which Kiln looks for in the game and not among a profile's mods. The site's checker
    /// finds these like any other need, and the record names them so, without a project.
    pub fn nothing_to_get(&self) -> bool {
        self.of_kiln() || self.bundled || self.project.is_none() && self.url.is_none() && match mod_kind(&self.kind) {
            Some(ModKind::Kiln) => crate::library::KILN_BUNDLED_MOD_DIRS.contains(&self.mod_id.as_str()),
            Some(ModKind::Emf) => self.mod_id == "lua",
            Some(ModKind::Xhl) => self.mod_id == crate::library::XHL_CORE_ID,
            _ => false,
        }
    }

    fn of_kiln(&self) -> bool {
        mod_kind(&self.kind) == Some(ModKind::Kiln) && self.mod_id == crate::manifest::KILN_ID
    }
}

/// One mod in a primary file that holds several, or in an optional file.
#[derive(Debug, Clone, PartialEq, Eq, Deserialize)]
pub struct Part {
    pub kind: String,
    #[serde(rename = "mod")]
    pub mod_id: String,
    pub version: String,
    pub side: String,
    #[serde(deserialize_with = "required")]
    pub api: Option<String>,
}

fn present<'de, D: serde::Deserializer<'de>, T: Deserialize<'de>>(d: D) -> Result<Option<T>, D::Error> {
    T::deserialize(d).map(Some)
}

/// A checked record, from [`Client::record`]. It says what was true then: code that waits (for a game to close, for the
/// next start) keeps the version's id and asks for its record again, so a version pulled in the meantime is noticed.
#[derive(Debug, Clone, PartialEq, Eq, Deserialize)]
pub struct Record {
    pub id: String,
    pub project: String,
    pub slug: String,
    pub kind: String,
    #[serde(rename = "mod")]
    pub mod_id: String,
    pub version: String,
    pub channel: String,
    pub files: Vec<RecordFile>,
    pub deps: Vec<RecordDep>,
    #[serde(deserialize_with = "required")]
    pub api: Option<String>,
    pub builds: Vec<String>,
    pub side: String,
    /// Publish time, milliseconds since 1970.
    pub published: i64,
    /// Present only when the file holds more than one mod: see [`Record::mods`].
    #[serde(default, deserialize_with = "present")]
    pub parts: Option<Vec<Part>>,
    /// How often what it says of its optional files changed since it was published.
    #[serde(default, deserialize_with = "revision")]
    pub rev: u64,
    /// What it says of its optional files could not be had as the feed's list has it: it is only true of the main file,
    /// and it names no optional ones.
    #[serde(skip)]
    pub main_only: bool,
    /// Its author withdrew it, and it was had only because it was asked for by name: say so before installing it. From
    /// the feed, not from the record.
    #[serde(skip)]
    pub withdrawn: bool,
}

impl Record {
    pub fn primary(&self) -> &RecordFile {
        &self.files[0]
    }

    /// The versions of Kiln the main file's mods ask for, and those of the optional file `beside`.
    pub fn kiln_ranges(&self, beside: Option<usize>) -> impl Iterator<Item = &str> {
        let more = beside.and_then(|n| self.files.get(n)).and_then(|f| f.deps.as_ref());
        self.deps.iter().chain(more.into_iter().flatten()).filter(|d| d.kind_of == "required" && d.of_kiln()).map(|d| d.range.as_str())
    }

    /// The mods the primary file holds as (kind word, mod id), the main one first.
    pub fn mods(&self) -> Vec<(&str, &str)> {
        match &self.parts {
            Some(p) => p.iter().map(|p| (p.kind.as_str(), p.mod_id.as_str())).collect(),
            None => vec![(self.kind.as_str(), self.mod_id.as_str())],
        }
    }

    /// The mods of file `n` (0: the primary one) as [`Record::mods`] gives them.
    pub fn mods_in(&self, n: usize) -> Vec<(&str, &str)> {
        match self.files.get(n).filter(|_| n > 0) {
            Some(file) => file.mods.iter().flatten().map(|p| (p.kind.as_str(), p.mod_id.as_str())).collect(),
            None if n == 0 => self.mods(),
            None => Vec::new(),
        }
    }

    /// The places in `files` of the optional files Kiln can install: their mods are named, are of kinds this Kiln knows,
    /// and are in no other file of the version.
    pub fn optional(&self) -> Vec<usize> {
        let mut had: BTreeSet<(&str, String)> = self.mods().into_iter().map(|(k, m)| (k, m.to_ascii_lowercase())).collect();
        (1..self.files.len()).filter(|&n| {
            let own: Vec<(&str, String)> = self.mods_in(n).into_iter().map(|(k, m)| (k, m.to_ascii_lowercase())).collect();
            let fine = !own.is_empty() && is_archive(&self.files[n].name)
                && own.iter().all(|m| mod_kind(m.0).is_some() && !had.contains(m));
            if fine {
                had.extend(own);
            }
            fine
        }).collect()
    }

    /// The place in `files` of the file with these bytes, among the ones Kiln installs.
    pub fn file_of(&self, sha256: &str) -> Option<usize> {
        std::iter::once(0).chain(self.optional()).find(|&n| self.files[n].sha256 == sha256)
    }

    /// The optional file (its place in `files`) that brings this mod.
    pub fn optional_with(&self, kind: ModKind, id: &str) -> Option<usize> {
        self.optional().into_iter().find(|&n| self.mods_in(n).iter().any(|(k, m)| mod_kind(k) == Some(kind) && m.eq_ignore_ascii_case(id)))
    }

    /// The version has a file that is a download by hand.
    pub fn has_by_hand(&self) -> bool {
        !self.main_only && self.files.len() > 1 + self.optional().len()
    }

    /// Whether the mods found in the downloaded file `n` are exactly the ones the record names for it: kind and id, letter
    /// case ignored. Otherwise nothing goes into a profile.
    pub fn holds_exactly(&self, n: usize, found: &[(ModKind, &str)]) -> bool {
        let Some(wanted) = self.mods_in(n).into_iter().map(|(k, m)| Some((mod_kind(k)?, m.to_ascii_lowercase()))).collect::<Option<BTreeSet<_>>>()
        else {
            return false;
        };
        let found: Vec<(ModKind, String)> = found.iter().map(|(k, m)| (*k, m.to_ascii_lowercase())).collect();
        found.len() == wanted.len() && found.into_iter().collect::<BTreeSet<_>>() == wanted
    }

    /// Step 7's rules beyond the types: every value in the form the contract gives it.
    pub(super) fn well_formed(&self) -> bool {
        let identity = |k: &str, m: &str| envelope::is_kind_word(k) && envelope::is_catalog_mod_id(m);
        let mut names = BTreeSet::new();
        let files = !self.files.is_empty()
            && self.files.len() <= 64
            && self.files.iter().enumerate().all(|(i, f)| {
                (f.role == "primary") == (i == 0)
                    && plain_file_name(&f.name)
                    && names.insert(f.name.nfc().collect::<String>().to_lowercase())
                    && crate::release_binding::is_sha256_hex(&f.sha256)
                    && f.key == format!("f/{}.zip", f.sha256)
                    && f.size <= MAX_FILE
            })
            && self.files.first().is_some_and(|f| is_archive(&f.name));
        let needs = |deps: &[RecordDep]| deps.len() <= 256
            && deps.iter().all(|d| {
                identity(&d.kind, &d.mod_id)
                    && d.project.as_deref().is_none_or(envelope::is_project_id)
                    && d.url.as_deref().is_none_or(https_url)
            });
        let listed = |mods: &[Part]| {
            let mut seen = BTreeSet::new();
            mods.len() <= 20
                && mods.iter().all(|p| {
                    identity(&p.kind, &p.mod_id)
                        && (p.version.is_empty() || envelope::is_plain_text(&p.version, 64))
                        && seen.insert((p.kind.as_str(), p.mod_id.to_ascii_lowercase()))
                })
        };
        let deps = needs(&self.deps);
        let optional = self.files.iter().all(|f| {
            (f.role == "optional" || f.mods.is_none() && f.deps.is_none())
                && f.mods.as_ref().is_none_or(|m| !m.is_empty() && listed(m))
                && f.deps.as_ref().is_none_or(|d| needs(d))
        });
        let parts = self.parts.as_ref().is_none_or(|parts| {
            parts.len() >= 2
                && listed(parts)
                && parts.first().is_some_and(|p| p.kind == self.kind && p.mod_id == self.mod_id)
        });
        envelope::is_version_id(&self.id)
            && envelope::is_project_id(&self.project)
            && envelope::is_slug(&self.slug)
            && identity(&self.kind, &self.mod_id)
            && envelope::is_plain_text(&self.version, 64)
            && files
            && deps
            && optional
            && parts
    }

    /// Nothing but what the records say of their optional files differs: all that may change after publishing.
    fn same_version(&self, other: &Record) -> bool {
        self.without_optional() == other.without_optional()
    }

    /// The record with nothing said of its optional files.
    fn without_optional(&self) -> Record {
        let mut out = self.clone();
        for f in &mut out.files {
            (f.title, f.about, f.mods, f.deps) = (None, None, None, None);
        }
        Record { rev: 0, main_only: false, withdrawn: false, ..out }
    }

    /// The record for its main file alone.
    fn main_file_only(&self) -> Record {
        Record { main_only: true, rev: self.rev, ..self.without_optional() }
    }
}

/// A name the site takes for a file with mods in it.
fn is_archive(name: &str) -> bool {
    let name = name.to_ascii_lowercase();
    [".kiln", ".zip", ".7z"].iter().any(|e| name.ends_with(e))
}

/// An absolute https address with a host and no user info, of at most 300 characters.
fn https_url(url: &str) -> bool {
    url.len() <= 300
        && url.strip_prefix("https://").is_some_and(|rest| {
            let authority = rest.split(['/', '?', '#']).next().unwrap_or("");
            !authority.is_empty() && !authority.contains('@') && url.bytes().all(|b| (0x21..=0x7e).contains(&b))
        })
}

/// The contract's form of a file name (1.10): one plain name that means the same file on every system.
pub(super) fn plain_file_name(name: &str) -> bool {
    let format_character = |c: char| {
        matches!(c, '\u{ad}' | '\u{600}'..='\u{605}' | '\u{61c}' | '\u{6dd}' | '\u{70f}' | '\u{8e2}' | '\u{180e}' | '\u{200b}'..='\u{200f}'
            | '\u{2028}'..='\u{202e}' | '\u{2060}'..='\u{2064}' | '\u{2066}'..='\u{206f}' | '\u{feff}' | '\u{fff9}'..='\u{fffb}'
            | '\u{110bd}' | '\u{13430}'..='\u{1343f}' | '\u{1bca0}'..='\u{1bca3}' | '\u{1d173}'..='\u{1d17a}' | '\u{e0001}' | '\u{e0020}'..='\u{e007f}')
    };
    let edge = |c: char| c == '.' || c.is_whitespace();
    !name.is_empty()
        && name.len() <= 255
        && name.chars().count() <= 200
        && !name.chars().any(|c| c.is_control() || format_character(c) || matches!(c, '/' | '\\' | ':' | '*' | '?' | '"' | '<' | '>' | '|'))
        && !name.starts_with(edge)
        && !name.ends_with(edge)
        && !crate::winpath::dos_device_name(name)
}

/// The signed file at a record's address: steps 1 to 7, then `other-id` and `other-project`.
pub(super) fn verify(bytes: &[u8], keys: &[Trusted], id: &str, project: Option<&str>) -> Result<Record, Check> {
    let opened = envelope::open(bytes, keys, Address::Record)?;
    let record: Record = envelope::shape(opened.payload)?;
    if !record.well_formed() {
        return Err(Check::BadPayload);
    }
    if record.id != id {
        return Err(Check::OtherId);
    }
    if project.is_some_and(|p| p != record.project) {
        return Err(Check::OtherProject);
    }
    Ok(record)
}

/// The last part of step 8: `feed` does not list the version as taken back, unless it was withdrawn and the player
/// asked for exactly this version (`exact`), who then may have it for 30 days. Whether it is such a withdrawn one.
pub(super) fn check_revoked(record: &Record, feed: &Feed, exact: bool) -> Result<bool, Failure> {
    match feed.revoked(&record.project, &record.id)? {
        None => Ok(false),
        Some(r) if exact && r.why() == RevokedWhy::Withdrawn => Ok(true),
        Some(_) => Err(Failure::Untrusted(Check::Revoked)),
    }
}

/// What a caller knows of the version it wants.
#[derive(Debug, Clone, Copy)]
pub struct Want<'a> {
    pub id: &'a str,
    /// The project it is installing for, whenever it knows one (a feed entry, the Library source, a page or a link).
    pub project: Option<&'a str>,
    /// The player's link or a pack names exactly this version. Never for a version Kiln offers by itself (an update, a
    /// mod another one needs): those are not had once their author withdrew them.
    pub exact: bool,
}

/// How old a kept record may be.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Fresh {
    /// Not below this `rev`.
    Listed(u64),
    /// The site is asked whatever is kept.
    Ask,
}

impl Client<'_> {
    /// The record of a version, for installing it: the kept one or a fresh one, checked, and against a feed that passed
    /// a check. Without such a feed there is no record ("couldn't check").
    pub fn record(&self, want: &Want<'_>) -> Result<Record, Failure> {
        if !envelope::is_version_id(want.id) {
            return Err(Failure::NotFound);
        }
        self.record_by(want, &self.check_feed()?)
    }

    /// [`Client::record`] against a feed the caller has just had from [`Client::check_feed`].
    pub(super) fn record_by(&self, want: &Want<'_>, feed: &Feed) -> Result<Record, Failure> {
        self.not_taken_back(self.signed_record(want, Fresh::Listed(feed.rev(want.id)))?, feed, want.exact)
    }

    /// [`Client::record_by`] for a window that opens on one version: when the feed does not name the version (an older
    /// one, by its link), nothing says whether the kept record is still the last word on its optional files, so the site
    /// is asked.
    pub(super) fn record_shown(&self, want: &Want<'_>, feed: &Feed) -> Result<Record, Failure> {
        let fresh = if feed.names(want.id) { Fresh::Listed(feed.rev(want.id)) } else { Fresh::Ask };
        self.not_taken_back(self.signed_record(want, fresh)?, feed, want.exact)
    }

    fn not_taken_back(&self, mut record: Record, feed: &Feed, exact: bool) -> Result<Record, Failure> {
        if check_revoked(&record, feed, exact)? {
            self.still_in_grace(&record)?;
            record.withdrawn = true;
        }
        Ok(record)
    }

    /// The record of a version, the kept one or a fresh one, checked for what was asked: whether the version was taken
    /// back since is not looked at yet. The kept one does while its `rev` is not below the one the feed names. A fetched
    /// one that is still below it is an old copy on the way here: not kept, so the next look asks again. What cannot be
    /// had as the feed names it, or says something else of the version itself than the kept one, leaves the main file:
    /// that part of a record never changes.
    fn signed_record(&self, want: &Want<'_>, fresh: Fresh) -> Result<Record, Failure> {
        if !envelope::is_version_id(want.id) {
            return Err(Failure::NotFound);
        }
        let name = format!("records/{}.json", want.id);
        let check = |bytes: &[u8]| verify(bytes, &self.keys, want.id, want.project).map_err(Failure::Untrusted);
        let kept = self.cache.read(&name, MAX_RECORD).filter(|b| {
            let good = verify(b, &self.keys, want.id, None).is_ok();
            if !good {
                self.cache.remove(&name);
            }
            good
        });
        let keep = |bytes: &[u8]| {
            self.cache.write(&name, bytes).map_err(Failure::disk)?;
            self.cache.trim("records", &super::cache::RECORDS);
            Ok(())
        };
        let least = if let Fresh::Listed(rev) = fresh { rev } else { 0 };
        let had = match &kept {
            Some(bytes) => {
                let record = check(bytes)?;
                keep(bytes)?;
                if fresh != Fresh::Ask && record.rev >= least {
                    return Ok(record);
                }
                Some(record)
            }
            None => None,
        };
        let fetched = self.fetch_record(want.id).and_then(|bytes| Ok((check(&bytes)?, bytes)));
        match (fetched, had) {
            (Ok((new, bytes)), had) if new.rev >= least.max(had.as_ref().map_or(0, |h| h.rev)) && had.as_ref().is_none_or(|h| new.same_version(h)) => {
                keep(&bytes)?;
                Ok(new)
            }
            // (one from before the last change, as a cache on the way may still have it: Kiln has seen a later one)
            (Ok((new, _)), Some(had)) if fresh == Fresh::Ask && new.rev < had.rev && new.same_version(&had) => Ok(had),
            (_, Some(had)) => Ok(had.main_file_only()),
            (Ok((new, _)), None) => Ok(new.main_file_only()),
            (Err(f), None) => Err(f),
        }
    }

    fn fetch_record(&self, id: &str) -> Result<Vec<u8>, Failure> {
        let (_, index) = self.index_with("mods")?;
        let url = index.record.replace("{id}", id);
        let resp = self.send(Request::get(&url).header("Accept", "application/json").max_response(MAX_RECORD))?;
        if resp.status != 200 {
            return Err(self.refused(&url, resp.status, &resp));
        }
        Ok(resp.body)
    }

    /// The record of a version as it is kept, checked again, without a request. It says nothing of whether the
    /// version was taken back since.
    pub(super) fn kept_record(&self, id: &str) -> Option<Record> {
        if !envelope::is_version_id(id) {
            return None;
        }
        let bytes = self.cache.read(&format!("records/{id}.json"), MAX_RECORD)?;
        verify(&bytes, &self.keys, id, None).ok()
    }

    /// A withdrawn version named exactly: the site still serves it, and not for longer than the grace period.
    fn still_in_grace(&self, record: &Record) -> Result<(), Failure> {
        let v = self.version(&record.id)?;
        if v.project.id != record.project {
            return Err(Failure::Untrusted(Check::OtherProject));
        }
        match v.state.as_str() {
            "published" => Ok(()),
            "withdrawn" => match crate::util::parse_rfc3339(&v.state_at) {
                Some(at) if self.now() / 1000 - at <= GRACE_SECS => Ok(()),
                Some(_) => Err(Failure::Gone),
                None => Err(Failure::BAD_ANSWER),
            },
            _ => Err(Failure::Untrusted(Check::Revoked)),
        }
    }
}
