//! What the mod list says of a mod besides its update (a version the site took back, one it no longer offers, one not
//! verified with this Kiln), and the questions about mods that may be the site's. All from what is on the disk: no
//! request.

use super::Site;
use super::ledger::{Ledger, Question};
use super::steps::page_of;
use crate::crucible::catalog::{Feed, RevokedWhy};
use crate::library::LibraryRef;
use crate::manifest::ModKind;
use crate::updates::apply::{in_library, name_of, version_of};
use crate::updates::choice;
use crate::Result;
use serde::Serialize;
use std::cmp::Ordering;

/// What the list says of one mod of the profile.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct SiteNote {
    pub kind: ModKind,
    pub id: String,
    pub name: String,
    /// The version the profile has.
    pub version: String,
    /// The site took this version back: Remove it, or go back. Kiln removes nothing by itself.
    pub pulled: bool,
    /// The site offers nothing of this project any more (on hold, withdrawn): what is installed stays.
    pub gone: bool,
    /// The site's `stale`: the version failed a later check against a newer Kiln.
    pub outdated: bool,
    /// The project has another owner than when this copy was installed.
    pub owner_changed: bool,
    /// With `pulled`: the newest earlier version in the Library that was not pulled itself.
    pub go_back: Option<LibraryRef>,
    /// The profile's other mods (`<kind>/<id>`) that came in the same download.
    pub with: Vec<String>,
    pub page_url: Option<String>,
}

fn pulled(why: RevokedWhy) -> bool {
    matches!(why, RevokedWhy::Quarantined | RevokedWhy::Removed)
}

impl Site<'_> {
    /// What the list says of the mods of `profile`: only of the ones there is something to say about.
    pub fn notes(&self, profile: &str) -> Result<Vec<SiteNote>> {
        let dirs = self.client.dirs;
        let profile = crate::profile::get(dirs, profile)?;
        let ledger = Ledger::read(dirs);
        if ledger.entries.is_empty() && ledger.answers.is_empty() {
            return Ok(Vec::new());
        }
        // a pulled version stays pulled however old the list is; what is offered is the last list's word
        let revoked = self.client.known_revoked();
        let feed: Option<Feed> = self.client.kept_feed();
        let why = |mv: &str| revoked.iter().find(|r| r.mv == mv).map(|r| r.why());
        let library = crate::library::list(dirs, None)?;
        let mods: Vec<(ModKind, LibraryRef)> = ModKind::ALL.iter()
            .flat_map(|k| profile.mods.list(*k).iter().map(move |m| (*k, LibraryRef { kind: *k, id: m.id.clone(), version: m.version.clone(), hash: m.hash.clone() })))
            .collect();
        let mut out = Vec::new();
        for (kind, r) in &mods {
            let copy = ledger.any(r);
            let project = ledger.of(r).map(|c| c.project.as_str()).or_else(|| ledger.answered(r).filter(|a| a.yes).map(|a| a.project.as_str()));
            let version_id = copy.and_then(|c| c.version_id.as_deref());
            let listed = project.and_then(|p| feed.as_ref().map(|f| f.project(p).map(|x| (p, x.cloned()))));
            let (mut gone, mut outdated, mut owner_changed) = (false, false, false);
            if let Some(Ok((id, listed))) = listed {
                gone = feed.as_ref().is_some_and(|f| matches!(f.newest(id), Ok(None)));
                if let Some(listed) = listed {
                    outdated = listed.release.iter().chain(listed.beta.iter())
                        .any(|e| Some(e.mv.as_str()) == version_id && e.c.as_deref() == Some("stale"));
                    owner_changed = ledger.of(r).and_then(|c| c.owner.as_deref()).is_some_and(|had| had != listed.o);
                }
            }
            let took_back = version_id.and_then(why);
            let is_pulled = took_back.is_some_and(pulled);
            gone |= took_back.is_some_and(|w| !pulled(w));
            if !(is_pulled || gone || outdated || owner_changed) {
                continue;
            }
            let go_back = is_pulled.then(|| {
                let older = |v: &str| version_of(v).zip(version_of(&r.version)).is_some_and(|(a, b)| a.compare(&b) == Ordering::Less);
                library.iter().filter(|e| e.kind == *kind && e.id == r.id).flat_map(|e| &e.versions)
                    .filter(|v| older(&v.version))
                    .map(|v| LibraryRef { kind: *kind, id: r.id.clone(), version: v.version.clone(), hash: v.hash.clone() })
                    .filter(|v| in_library(dirs, v) && !ledger.any(v).and_then(|c| c.version_id.as_deref()).and_then(why).is_some_and(pulled))
                    .max_by(|a, b| crate::bundle::compare_versions(&a.version, &b.version))
            }).flatten();
            let with = version_id.map(|mv| {
                mods.iter().filter(|(_, o)| o != r && ledger.any(o).and_then(|c| c.version_id.as_deref()) == Some(mv))
                    .map(|(k, o)| choice::key(*k, &o.id)).collect()
            }).unwrap_or_default();
            out.push(SiteNote {
                kind: *kind,
                id: r.id.clone(),
                name: name_of(dirs, r),
                version: r.version.clone(),
                pulled: is_pulled,
                gone,
                outdated,
                owner_changed,
                go_back,
                with,
                page_url: copy.and_then(page_of),
            });
        }
        Ok(out)
    }

    /// The questions the player has not answered, about mods still in the Library.
    pub fn questions(&self) -> Vec<Question> {
        Ledger::read(self.client.dirs).questions.into_values().filter(|q| in_library(self.client.dirs, &q.library_ref)).collect()
    }

    /// Keeps the player's answer. -> false: nothing was asked about this mod.
    pub fn answer(&self, kind: ModKind, id: &str, yes: bool) -> Result<bool> {
        Ledger::change(self.client.dirs, |ledger| ledger.answer(kind, id, yes))
    }
}
