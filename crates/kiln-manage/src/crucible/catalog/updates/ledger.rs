//! Where the Library's copies came from on kiln.nexus: `<data>/updates/crucible/installed.json`. Written when Kiln
//! downloads a version, when the player says which project a mod of theirs is, and when a check finds that a copy's
//! file is one the site lists. It is not `receipts.json`: a build without this module drops what it does not know
//! there. A file that cannot be read is set aside, not removed: the player's answers are in it.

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

/// How Kiln knows that a copy is a project's.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum How {
    /// Kiln downloaded it from the site.
    Install,
    /// The player said it is that project, and its file is one the site lists.
    Hash,
    /// The player said it is that project; only the mod's name matched.
    Name,
    /// A pack brought it, and the pack says it is that version.
    Pack,
    /// Its file is one the site lists, and the player has not said anything: only for the warning on a pulled version.
    Seen,
}

impl How {
    /// Kiln or the player says whose it is: a check asks that project about it.
    pub(super) fn confirmed(self) -> bool {
        !matches!(self, How::Seen)
    }

    /// Kiln saw the bytes: a name alone never makes an automatic update.
    pub(super) fn saw_the_file(self) -> bool {
        matches!(self, How::Install | How::Hash | How::Pack)
    }
}

/// One copy in the Library.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Installed {
    pub library_ref: LibraryRef,
    pub project: String,
    /// The project's version it is. None: matched by name, so nobody knows which.
    pub version_id: Option<String>,
    /// That version's number (the whole download's, not the mod's own).
    pub version: Option<String>,
    /// The project's owner mark when this was written.
    pub owner: Option<String>,
    pub sha256: Option<String>,
    pub slug: Option<String>,
    /// Every mod of that download, as (kind, id); empty when not known.
    #[serde(default)]
    pub mods: Vec<(ModKind, String)>,
    pub how: How,
}

/// "Is your mod this project?", asked once.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Question {
    pub library_ref: LibraryRef,
    pub name: String,
    pub project: String,
    /// Set when the file is one the site lists.
    pub version_id: Option<String>,
    pub version: Option<String>,
    pub owner: Option<String>,
    pub sha256: Option<String>,
}

/// What the player said, kept for good.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Answer {
    pub project: String,
    pub yes: bool,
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
}

fn path(dirs: &DataDirs) -> PathBuf {
    crate::updates::root_of(dirs).join("crucible").join("installed.json")
}

impl Ledger {
    /// The list, empty when there is none. A newer Kiln's reads as empty and is not written.
    pub fn read(dirs: &DataDirs) -> Ledger {
        let p = path(dirs);
        match crate::util::read_json::<Ledger>(&p) {
            Ok(Some(l)) if l.format <= FORMAT => l,
            Ok(Some(l)) => Ledger { format: l.format, ..Ledger::default() },
            Err(e) if e.code == ErrorCode::Parse => {
                let _ = std::fs::rename(&p, crate::util::with_suffix(&p, ".unreadable"));
                Ledger::default()
            }
            _ => Ledger::default(),
        }
    }

    /// Changes the list on disk; it is written only when `change` changed it.
    pub fn change<T>(dirs: &DataDirs, change: impl FnOnce(&mut Ledger) -> T) -> Result<T> {
        let _lock = crate::updates::lock(dirs)?;
        let mut ledger = Ledger::read(dirs);
        let newer = ledger.format > FORMAT;
        let before = ledger.clone();
        let out = change(&mut ledger);
        if !newer && ledger != before {
            ledger.format = FORMAT;
            let extra = ledger.entries.len().saturating_sub(MAX_ENTRIES);
            ledger.entries.drain(..extra);
            crate::util::write_json_atomic(&path(dirs), &ledger)?;
        }
        Ok(out)
    }

    /// What is known for sure of this copy.
    pub fn of(&self, r: &LibraryRef) -> Option<&Installed> {
        self.any(r).filter(|i| i.how.confirmed())
    }

    /// That, or what a check saw in its file.
    pub fn any(&self, r: &LibraryRef) -> Option<&Installed> {
        self.entries.iter().find(|i| &i.library_ref == r)
    }

    /// Writes down a copy, in the place of what was known of it. What a check merely saw never replaces that.
    pub fn put(&mut self, new: Installed) {
        match self.entries.iter_mut().find(|i| i.library_ref == new.library_ref) {
            Some(i) if new.how == How::Seen && i.how.confirmed() => {}
            // a check does not know the slug: what an install learned stays
            Some(i) => {
                let slug = new.slug.clone().or_else(|| i.slug.clone().filter(|_| i.project == new.project));
                *i = Installed { slug, ..new };
            }
            None => self.entries.push(new),
        }
    }

    pub fn answered(&self, r: &LibraryRef) -> Option<&Answer> {
        self.answers.get(&choice::key(r.kind, &r.id))
    }

    /// The player's answer to the question about the mod `kind`/`id`. -> false: nothing was asked.
    pub fn answer(&mut self, kind: ModKind, id: &str, yes: bool) -> bool {
        let key = choice::key(kind, id);
        let Some(q) = self.questions.remove(&key) else { return false };
        self.answers.insert(key, Answer { project: q.project.clone(), yes });
        if yes && q.version_id.is_some() {
            let mods = vec![(q.library_ref.kind, q.library_ref.id.clone())];
            self.put(Installed { library_ref: q.library_ref, project: q.project, version_id: q.version_id, version: q.version, owner: q.owner,
                sha256: q.sha256, slug: None, mods, how: How::Hash });
        }
        true
    }
}
