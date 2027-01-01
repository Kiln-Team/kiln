//! Where the Library's copies came from on kiln.nexus: `<data>/updates/crucible/installed.json`. Written when Kiln
//! downloads a version and when the player says which project a mod of theirs is. It is not `receipts.json`: a build
//! without this module drops what it does not know there. A file that cannot be read is set aside, not removed: the
//! player's answers are in it.
//!
//! Copies that came out of a version's optional files are in a list beside it, `optional.json`. A Kiln that does not know
//! optional files takes a copy of the first list that is not in the version's main file for a part the author dropped, and
//! would take it out of the profile; what is only in the second one is an ordinary mod to it.

use crate::library::LibraryRef;
use crate::manifest::ModKind;
use crate::paths::DataDirs;
use crate::updates::choice;
use crate::{ErrorCode, Result};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::PathBuf;

const FORMAT: u32 = 1;
/// The most copies remembered; the ones written first go first.
const MAX_ENTRIES: usize = 4000;
/// The most earlier versions remembered of one copy.
const MAX_ALSO: usize = 32;

/// How Kiln knows that a copy is a project's. A mod that only has the project's name is not in this list: the player's
/// answer about it is ([`Answer`]).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum How {
    /// Kiln downloaded it from the site.
    Install,
    /// The player said it is that project, and its file is the one the site lists.
    Hash,
    /// A pack brought it, and the pack says it is that version.
    Pack,
}

/// One copy in the Library.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Installed {
    pub library_ref: LibraryRef,
    pub project: String,
    /// The project's version it is: the one written down last.
    pub version_id: String,
    /// Other versions with this very copy in them: what a new version did not change is one entry of the Library.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub also: Vec<String>,
    /// That version's number (the whole download's, not the mod's own).
    pub version: String,
    /// The project's owner mark when this was written. None: the site gave none.
    pub owner: Option<String>,
    pub sha256: String,
    pub slug: Option<String>,
    /// Every mod of that download, as (kind, id), as far as known.
    #[serde(default)]
    pub mods: Vec<(ModKind, String)>,
    pub how: How,
}

impl Installed {
    pub fn versions(&self) -> impl Iterator<Item = &str> {
        std::iter::once(self.version_id.as_str()).chain(self.also.iter().map(String::as_str))
    }

    /// Whether the copy is in the version `mv`.
    pub fn is(&self, mv: &str) -> bool {
        self.versions().any(|v| v == mv)
    }

    /// Whether the two came in one download.
    pub fn came_with(&self, other: &Installed) -> bool {
        self.project == other.project && self.versions().any(|v| other.is(v))
    }
}

/// "Is your mod this project?", asked once.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Question {
    pub library_ref: LibraryRef,
    pub name: String,
    pub project: String,
    pub owner: Option<String>,
    /// The project carries the Adult label, as the feed says.
    #[serde(default)]
    pub adult: bool,
    /// Set when the file is the one the site lists.
    pub file: Option<SameFile>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct SameFile {
    pub version_id: String,
    pub version: String,
    pub sha256: String,
    /// It is one of the version's optional files.
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub optional: bool,
}

impl Question {
    /// The mods of one download are one question: the same project, and the same file (or none).
    pub fn same_as(&self, other: &Question) -> bool {
        self.project == other.project && self.file == other.file
    }
}

/// What the player said, kept for good.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Answer {
    pub project: String,
    pub yes: bool,
    /// Whose the project was when the player was asked.
    #[serde(default)]
    pub owner: Option<String>,
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase", default)]
pub struct Ledger {
    format: u32,
    /// Oldest first.
    pub entries: Vec<Installed>,
    /// By `<kind>/<id>`.
    pub answers: BTreeMap<String, Answer>,
    /// By `<kind>/<id>`.
    pub questions: BTreeMap<String, Question>,
    /// The copies that came out of optional files, oldest first: `mods` and `sha256` are that file's.
    #[serde(skip)]
    pub optional: Vec<Installed>,
}

/// `optional.json`.
#[derive(Debug, Default, Serialize, Deserialize)]
#[serde(rename_all = "camelCase", default)]
struct Optional {
    format: u32,
    entries: Vec<Installed>,
}

fn path(dirs: &DataDirs, name: &str) -> PathBuf {
    crate::updates::root_of(dirs).join("crucible").join(name)
}

const MAIN: &str = "installed.json";
const OPTIONAL: &str = "optional.json";

/// The file's content; one that cannot be read is set aside and counts as absent.
fn read<T: serde::de::DeserializeOwned>(dirs: &DataDirs, name: &str) -> Option<T> {
    let p = path(dirs, name);
    match crate::util::read_json::<T>(&p) {
        Ok(read) => read,
        Err(e) => {
            if e.code == ErrorCode::Parse {
                let _ = std::fs::rename(&p, crate::util::with_suffix(&p, ".unreadable"));
            }
            None
        }
    }
}

impl Ledger {
    /// The list, empty when there is none. A newer Kiln's reads as empty and is not written.
    pub fn read(dirs: &DataDirs) -> Ledger {
        Ledger::read_both(dirs).0
    }

    /// With the format of the second list.
    fn read_both(dirs: &DataDirs) -> (Ledger, u32) {
        let mut ledger = match read::<Ledger>(dirs, MAIN) {
            Some(l) if l.format > FORMAT => Ledger { format: l.format, ..Ledger::default() },
            other => other.unwrap_or_default(),
        };
        let beside: Optional = read(dirs, OPTIONAL).unwrap_or_default();
        if beside.format <= FORMAT {
            // (a crash between the two writes can leave a copy in both)
            ledger.optional = beside.entries.into_iter().filter(|o| ledger.entries.iter().all(|e| e.library_ref != o.library_ref)).collect();
        }
        (ledger, beside.format)
    }

    /// Changes the list on disk; it is written only when `change` changed it.
    pub fn change<T>(dirs: &DataDirs, change: impl FnOnce(&mut Ledger) -> T) -> Result<T> {
        let _lock = crate::updates::lock(dirs)?;
        let (mut ledger, beside) = Ledger::read_both(dirs);
        let newer = ledger.format > FORMAT;
        let mut before = ledger.clone();
        let out = change(&mut ledger);
        let trim = |list: &mut Vec<Installed>| drop(list.drain(..list.len().saturating_sub(MAX_ENTRIES)));
        if beside <= FORMAT && ledger.optional != before.optional {
            trim(&mut ledger.optional);
            crate::util::write_json_atomic(&path(dirs, OPTIONAL), &Optional { format: FORMAT, entries: ledger.optional.clone() })?;
        }
        before.optional.clone_from(&ledger.optional);
        if !newer && ledger != before {
            ledger.format = FORMAT;
            trim(&mut ledger.entries);
            crate::util::write_json_atomic(&path(dirs, MAIN), &ledger)?;
        }
        Ok(out)
    }

    /// Every copy from the site: out of a version's main file, then out of optional files.
    pub fn all(&self) -> impl DoubleEndedIterator<Item = &Installed> + Clone {
        self.entries.iter().chain(&self.optional)
    }

    /// What is known of this copy.
    pub fn of(&self, r: &LibraryRef) -> Option<&Installed> {
        self.all().find(|i| &i.library_ref == r)
    }

    /// The copy came out of an optional file.
    pub fn is_optional(&self, r: &LibraryRef) -> bool {
        self.optional.iter().any(|i| &i.library_ref == r)
    }

    /// The project the player linked a mod to by its name alone.
    pub fn linked(&self, r: &LibraryRef) -> Option<&Answer> {
        self.answered(r).filter(|a| a.yes)
    }

    pub fn answered(&self, r: &LibraryRef) -> Option<&Answer> {
        self.answers.get(&choice::key(r.kind, &r.id))
    }

    /// Whose the project of this copy was when it came in, or when the player linked the mod to it.
    pub fn owner_of(&self, r: &LibraryRef, project: &str) -> Option<&str> {
        match self.of(r) {
            Some(copy) => copy.owner.as_deref().filter(|_| copy.project == project),
            None => self.linked(r).filter(|a| a.project == project).and_then(|a| a.owner.as_deref()),
        }
    }

    /// Writes down a copy, in the place of what was known of it. Of the same project, that stays known as another
    /// version it is in.
    pub fn put(&mut self, new: Installed) {
        let new = self.in_place(new);
        self.entries.push(new);
    }

    /// [`Ledger::put`] for a copy out of an optional file. (A mod may move between a version's main file and an optional
    /// one from one version to the next.)
    pub fn put_optional(&mut self, new: Installed) {
        let new = self.in_place(new);
        self.optional.push(new);
    }

    fn in_place(&mut self, new: Installed) -> Installed {
        let take = |list: &mut Vec<Installed>| list.iter().position(|i| i.library_ref == new.library_ref).map(|at| list.remove(at));
        let Some(had) = take(&mut self.entries).or(take(&mut self.optional)) else { return new };
        let same = had.project == new.project;
        let mut also: Vec<String> = if same { had.also.into_iter().chain([had.version_id]).filter(|v| *v != new.version_id).collect() } else { Vec::new() };
        also.drain(..also.len().saturating_sub(MAX_ALSO));
        // the slug is a page's address: one that was learned stays while nobody knows better
        let slug = new.slug.clone().or(had.slug.filter(|_| same));
        Installed { slug, also, ..new }
    }

    /// The player's answer to the question about the mod `kind`/`id`, and about the others of its download. -> false:
    /// nothing was asked.
    pub fn answer(&mut self, kind: ModKind, id: &str, yes: bool) -> bool {
        let Some(asked) = self.questions.get(&choice::key(kind, id)).cloned() else { return false };
        let (answered, open): (BTreeMap<_, _>, BTreeMap<_, _>) = std::mem::take(&mut self.questions).into_iter().partition(|(_, q)| q.same_as(&asked));
        self.questions = open;
        let mods: Vec<(ModKind, String)> = answered.values().map(|q| (q.library_ref.kind, q.library_ref.id.clone())).collect();
        for (key, q) in answered {
            self.answers.insert(key, Answer { project: q.project.clone(), yes, owner: q.owner.clone() });
            if let Some(file) = q.file.filter(|_| yes) {
                let put = if file.optional { Ledger::put_optional } else { Ledger::put };
                put(self, Installed { library_ref: q.library_ref, project: q.project, version_id: file.version_id, also: Vec::new(), version: file.version,
                    owner: q.owner, sha256: file.sha256, slug: None, mods: mods.clone(), how: How::Hash });
            }
        }
        true
    }

    /// The mods that came with `kind`/`id` from its project, itself among them, out of whichever of its files: they are one
    /// download, so one choice counts for all of them. Empty: it is not the site's, or the only one.
    pub fn download_of(&self, kind: ModKind, id: &str) -> Vec<(ModKind, String)> {
        let is = |k: &ModKind, m: &str| *k == kind && m.eq_ignore_ascii_case(id);
        let Some(project) = self.all().rev().find(|e| is(&e.library_ref.kind, &e.library_ref.id)).map(|e| &e.project) else { return Vec::new() };
        let mut out: Vec<(ModKind, String)> = Vec::new();
        // the Library's own spelling of an id first
        let refs = self.all().filter(|e| &e.project == project).map(|e| (e.library_ref.kind, &e.library_ref.id));
        let named = self.all().filter(|e| &e.project == project).flat_map(|e| e.mods.iter().map(|(k, m)| (*k, m)));
        for (k, m) in refs.chain(named) {
            if !out.iter().any(|(had, x)| *had == k && x.eq_ignore_ascii_case(m)) {
                out.push((k, m.clone()));
            }
        }
        if out.len() > 1 { out } else { Vec::new() }
    }
}
