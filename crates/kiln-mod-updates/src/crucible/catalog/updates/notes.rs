//! What the mod list says of a mod besides its update (a version the site took back, one it no longer offers, one not
//! verified with this Kiln), and the questions about mods that may be the site's. All from what is on the disk: no
//! request.

use super::Site;
use super::ledger::{Installed, Question};
use super::steps::page_of;
use crate::crucible::catalog::{Feed, ModLink, RevokedWhy};
use crate::library::LibraryRef;
use crate::manifest::ModKind;
use crate::profile::Profile;
use crate::updates::apply::{in_library, name_of, version_of};
use crate::updates::choice;
use crate::Result;
use serde::Serialize;
use std::cmp::Ordering;
use std::collections::BTreeMap;

/// Why a version was pulled.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum Pulled {
    /// Its file may do harm. Every copy with these bytes is warned about, wherever it came from.
    Harmful,
    /// The site took it down. Only a copy that came from there, or that the player linked to it, is warned about.
    Removed,
}

/// What the list says of one mod of the profile.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct SiteNote {
    pub kind: ModKind,
    pub id: String,
    pub name: String,
    /// The version the profile has.
    pub version: String,
    /// This version was pulled: update it, go back, or remove it. Kiln removes nothing by itself.
    pub pulled: Option<Pulled>,
    /// The site offers nothing for this mod any more (on hold, withdrawn): what is installed stays.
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

/// The mods of a profile that came in one download.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Together {
    /// The name of its main mod.
    pub name: String,
    /// `<kind>/<id>`, at least two.
    pub mods: Vec<String>,
}

/// A project whose version in a profile has optional files, for the entry that opens its window.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct WithFiles {
    /// `<kind>/<id>` of its mods in the profile, those of the optional files too.
    pub mods: Vec<String>,
    /// The link of the version the profile has.
    pub link: String,
}

/// A question, asked once for all mods of a download.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Asked {
    /// About its first mod: the answer to it counts for all.
    #[serde(flatten)]
    pub question: Question,
    /// The names of all of them, and what they are called elsewhere (`<kind>/<id>`).
    pub names: Vec<String>,
    pub mods: Vec<String>,
}

pub(super) fn mods_of(profile: &Profile) -> Vec<LibraryRef> {
    ModKind::ALL.iter()
        .flat_map(|k| profile.mods.list(*k).iter().map(move |m| LibraryRef { kind: *k, id: m.id.clone(), version: m.version.clone(), hash: m.hash.clone() }))
        .collect()
}

impl Site<'_> {
    /// Whether and why the copy `r` was pulled. A copy that is in several versions was only when all of them were.
    pub(super) fn pulled(&self, feed: &Feed, r: &LibraryRef) -> Option<Pulled> {
        let ledger = self.ledger();
        let by_version = ledger.of(r).and_then(|copy| {
            let whys: Option<Vec<RevokedWhy>> = copy.versions().map(|mv| feed.revoked(&copy.project, mv).ok().flatten().map(|x| x.why())).collect();
            let whys = whys?;
            match () {
                _ if whys.iter().any(|w| !matches!(w, RevokedWhy::Harmful | RevokedWhy::Removed)) => None,
                _ if whys.contains(&RevokedWhy::Harmful) => Some(Pulled::Harmful),
                _ => Some(Pulled::Removed),
            }
        });
        match by_version {
            Some(Pulled::Harmful) => by_version,
            _ if feed.names_harmful_files() && self.file_of(r).is_some_and(|sha| feed.harmful_file(&sha)) => Some(Pulled::Harmful),
            _ => by_version,
        }
    }

    /// The sha256 of the file a copy came out of. A package from before Kiln wrote that down is hashed now.
    fn file_of(&self, r: &LibraryRef) -> Option<String> {
        let known = self.receipts().ok().and_then(|x| x.receipt(r).and_then(|x| x.artifact_sha256.clone()));
        known.or_else(|| crate::updates::coordinator::package_sha256(self.client.dirs, r, &crate::library::path_of(self.client.dirs, r).ok()?))
    }

    /// What the list says of the mods of `profile`: only of the ones there is something to say about.
    pub fn notes(&self, profile: &str) -> Result<Vec<SiteNote>> {
        self.notes_of(&crate::profile::get(self.client.dirs, profile)?)
    }

    /// [`Site::notes`] for mods that are no saved profile: a server's ([`crate::updates::apply::server::listed`]).
    pub fn notes_of(&self, profile: &Profile) -> Result<Vec<SiteNote>> {
        let dirs = self.client.dirs;
        let ledger = self.ledger();
        // a pulled version stays pulled however old the list is; what is offered is the last list's word
        let Some(feed) = self.kept() else { return Ok(Vec::new()) };
        if ledger.all().next().is_none() && ledger.answers.is_empty() && !feed.names_harmful_files() {
            return Ok(Vec::new());
        }
        let mods = mods_of(profile);
        let mut library = None;
        let mut out = Vec::new();
        for r in &mods {
            let copy = ledger.of(r);
            let project = copy.map(|c| c.project.as_str()).or_else(|| ledger.linked(r).map(|a| a.project.as_str()));
            let pulled = self.pulled(&feed, r);
            let (mut gone, mut outdated, mut owner_changed) = (false, false, false);
            // (a part of the list that is not here says nothing)
            if let Some((id, Ok(listed))) = project.map(|p| (p, feed.project(p))) {
                let newest = feed.newest(id).ok().flatten().filter(|_| listed.is_some_and(|p| p.has(r.kind.as_str(), &r.id)));
                // an earlier version the site went back to is nothing for this copy either
                let withdrawn = || copy.is_some_and(|c| c.versions().all(|mv| matches!(feed.revoked(id, mv), Ok(Some(_)))));
                gone = newest.is_none_or(|e| withdrawn() && !self.is_newer(id, &e.mv, &e.v, r));
                if let Some(listed) = listed {
                    outdated = listed.release.iter().chain(listed.beta.iter())
                        .any(|e| copy.is_some_and(|c| c.is(&e.mv)) && e.c.as_deref() == Some("stale"));
                    owner_changed = ledger.owner_of(r, id).zip(listed.o.as_deref()).is_some_and(|(had, now)| had != now);
                }
            }
            if !(pulled.is_some() || gone || outdated || owner_changed) {
                continue;
            }
            let go_back = if pulled.is_some() {
                if library.is_none() {
                    library = Some(crate::library::list(dirs, None)?);
                }
                self.go_back(&feed, library.iter().flatten(), r)
            } else {
                None
            };
            let with = copy.map(|c| {
                mods.iter().filter(|o| *o != r && ledger.of(o).is_some_and(|o| o.came_with(c))).map(|o| choice::key(o.kind, &o.id)).collect()
            }).unwrap_or_default();
            out.push(SiteNote {
                kind: r.kind,
                id: r.id.clone(),
                name: name_of(dirs, r),
                version: r.version.clone(),
                pulled,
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

    /// The newest earlier version of `r` in the Library that was not pulled itself.
    fn go_back<'l>(&self, feed: &Feed, library: impl Iterator<Item = &'l crate::library::LibraryEntry>, r: &LibraryRef) -> Option<LibraryRef> {
        let older = |v: &str| version_of(v).zip(version_of(&r.version)).is_some_and(|(a, b)| a.compare(&b) == Ordering::Less);
        library.filter(|e| e.kind == r.kind && e.id == r.id).flat_map(|e| &e.versions)
            .filter(|v| older(&v.version))
            .map(|v| LibraryRef { kind: r.kind, id: r.id.clone(), version: v.version.clone(), hash: v.hash.clone() })
            .filter(|v| in_library(self.client.dirs, v) && self.pulled(feed, v).is_none())
            .max_by(|a, b| crate::bundle::compare_versions(&a.version, &b.version))
    }

    /// The downloads of `profile` that hold several of its mods: a choice about updates counts for all of one.
    pub fn downloads(&self, profile: &str) -> Result<Vec<Together>> {
        self.downloads_of(&crate::profile::get(self.client.dirs, profile)?)
    }

    /// [`Site::downloads`] for mods that are no saved profile.
    pub fn downloads_of(&self, profile: &Profile) -> Result<Vec<Together>> {
        let dirs = self.client.dirs;
        let ledger = self.ledger();
        if ledger.all().next().is_none() {
            return Ok(Vec::new());
        }
        let mods = mods_of(profile);
        let mut out: Vec<Together> = Vec::new();
        for r in &mods {
            let key = choice::key(r.kind, &r.id);
            if ledger.of(r).is_none() || out.iter().any(|t| t.mods.contains(&key)) {
                continue;
            }
            let of = ledger.download_of(r.kind, &r.id);
            let here: Vec<&LibraryRef> = mods.iter().filter(|m| of.iter().any(|(k, id)| *k == m.kind && id.eq_ignore_ascii_case(&m.id))).collect();
            if here.len() > 1 {
                // the main mod is the first of a main file's
                let main = here.iter().filter(|m| !ledger.is_optional(m)).find_map(|m| ledger.of(m)).or(ledger.of(r)).and_then(|c| c.mods.first());
                let named = here.iter().find(|m| main.is_some_and(|(k, id)| *k == m.kind && id.eq_ignore_ascii_case(&m.id))).unwrap_or(&here[0]);
                out.push(Together { name: name_of(dirs, named), mods: here.iter().map(|m| choice::key(m.kind, &m.id)).collect() });
            }
        }
        Ok(out)
    }

    /// The projects of `profile` with optional files to add or to take away, from what is kept: no request.
    pub fn with_files(&self, profile: &str) -> Result<Vec<WithFiles>> {
        self.with_files_of(&crate::profile::get(self.client.dirs, profile)?)
    }

    /// [`Site::with_files`] for mods that are no saved profile.
    pub fn with_files_of(&self, profile: &Profile) -> Result<Vec<WithFiles>> {
        let ledger = self.ledger();
        let Some(feed) = self.kept().filter(|_| ledger.all().next().is_some()) else { return Ok(Vec::new()) };
        let mut projects: BTreeMap<&str, Vec<&Installed>> = BTreeMap::new();
        let mods = mods_of(profile);
        for copy in mods.iter().filter_map(|r| ledger.of(r)) {
            projects.entry(&copy.project).or_default().push(copy);
        }
        let mut out = Vec::new();
        for (project, copies) in projects {
            // (the main file says which version it is; the main one may have been taken out by hand)
            let main = copies.iter().find(|c| !ledger.is_optional(&c.library_ref)).unwrap_or(&copies[0]);
            let mv = main.version_id.as_str();
            let record = self.client.kept_record(mv);
            let has = copies.iter().any(|c| ledger.is_optional(&c.library_ref)) || match &record {
                Some(r) if r.rev >= feed.rev(mv) => !r.optional().is_empty(),
                _ => feed.project(project).ok().flatten().is_some_and(|p| !p.opt.is_empty()),
            };
            let Some(slug) = record.map(|r| r.slug).or_else(|| copies.iter().find_map(|c| c.slug.clone())).filter(|_| has) else { continue };
            // (without a version it means the one that is offered now)
            let newest = feed.newest(project).ok().flatten().is_some_and(|e| e.mv == mv);
            let link = ModLink { slug, version: (!newest).then(|| mv.to_string()) }.url();
            out.push(WithFiles { mods: copies.iter().map(|c| choice::key(c.library_ref.kind, &c.library_ref.id)).collect(), link });
        }
        Ok(out)
    }

    /// The questions the player has not answered, about mods still in the Library: one for each download.
    pub fn questions(&self) -> Vec<Asked> {
        let mut out: Vec<Asked> = Vec::new();
        for q in self.ledger().questions.values().filter(|q| in_library(self.client.dirs, &q.library_ref)) {
            let at = out.iter().position(|a| a.question.same_as(q)).unwrap_or_else(|| {
                out.push(Asked { question: q.clone(), names: Vec::new(), mods: Vec::new() });
                out.len() - 1
            });
            out[at].names.push(q.name.clone());
            out[at].mods.push(choice::key(q.library_ref.kind, &q.library_ref.id));
        }
        out
    }
}
