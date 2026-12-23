//! kiln.nexus as where a pack's linked mods come from ([`crate::modpack::linked`]). The pack says which version and
//! which file; the site's signed record has the word on both, and nothing of a file that is not as both say stays in
//! the Library. A version taken back is refused as the update engine refuses it, with one difference the contract makes:
//! a new install does not take a version its author withdrew, though the pack names it.

use super::updates::ledger::{How, Ledger};
use super::updates::{Site, record_install};
use super::{Failure, Feed, ModLink, Record, RevokedWhy, Want};
use crate::library::LibraryRef;
use crate::modpack::linked::{self, CantHave, LinkedPage, LinkedSource, Need};
use crate::modpack::pack::{self, ModSource, PackMod};
use crate::paths::DataDirs;
use crate::task::{Progress, Share};
use crate::updates::apply::SiteSteps;
use crate::{Error, ErrorCode, Result, manifest::ModKind};
use std::cell::RefCell;
use std::collections::{BTreeMap, BTreeSet};
use std::rc::Rc;

use super::install::{self, Looked, Pulled};

/// What builds the site's side of one piece of work: the launcher's connections, a test's fake site.
pub trait Connect {
    fn site<'a>(&'a self, dirs: &'a DataDirs) -> Site<'a>;
}

/// The linked mods of one piece of work (one preview, install, update or repair).
pub struct PackSource {
    dirs: DataDirs,
    connect: Box<dyn Connect>,
    /// The records [`LinkedSource::look`] checked, by version id: what is then downloaded.
    records: RefCell<BTreeMap<String, (Record, Option<String>)>>,
    /// The versions that went into a profile or onto a server.
    installed: RefCell<BTreeSet<String>>,
    /// Who makes the project of each version looked up.
    makers: RefCell<BTreeMap<String, Option<String>>>,
}

impl PackSource {
    pub fn new(dirs: &DataDirs, connect: impl Connect + 'static) -> Rc<PackSource> {
        Rc::new(PackSource { dirs: dirs.clone(), connect: Box::new(connect), records: RefCell::default(), installed: RefCell::default(), makers: RefCell::default() })
    }

    /// The versions that went in since the last call, each once: the caller counts them
    /// ([`super::Client::count_install`]).
    pub fn take_installed(&self) -> Vec<String> {
        std::mem::take(&mut *self.installed.borrow_mut()).into_iter().collect()
    }
}

/// The needs of one version of the site, and the pack's own first entry for it (which says what its file is).
fn by_version<'a, 'n>(needs: &'n [Need<'a>]) -> BTreeMap<&'a str, Vec<&'n Need<'a>>> {
    let mut out: BTreeMap<&str, Vec<&Need>> = BTreeMap::new();
    for n in needs {
        if let Some(s) = &n.m.source {
            out.entry(s.version.as_str()).or_default().push(n);
        }
    }
    out
}

fn name_of(m: &PackMod) -> &str {
    m.name.as_deref().filter(|n| !n.trim().is_empty()).unwrap_or(&m.id)
}

fn names(needs: &[Need]) -> String {
    needs.iter().map(|n| name_of(n.m)).collect::<Vec<_>>().join(", ")
}

/// The refusal's parts for a window: which mods, and why.
fn cant_detail(mods: &[CantHave]) -> serde_json::Value {
    serde_json::json!({ "reason": "linked-unavailable", "mods": mods, "optionalOnly": mods.iter().all(|m| m.optional) })
}

/// Nothing could be found out about the pack's linked mods.
fn unchecked(reason: &str, n: usize) -> Error {
    let what = if n == 1 { "1 mod".to_string() } else { format!("{n} mods") };
    let (why, message) = match reason {
        "offline" | "not-checked" | "no-catalog" => ("offline", format!("This pack gets {what} from kiln.nexus: go online to install it.")),
        "update-kiln" => ("update-kiln", format!("This pack gets {what} from kiln.nexus, which needs a newer Kiln: update Kiln, then install it.")),
        "canceled" => return Error::new(ErrorCode::Canceled, "Canceled."),
        _ => ("unchecked", format!("This pack gets {what} from kiln.nexus, and Kiln couldn't check them there just now. Try again.")),
    };
    Error::new(ErrorCode::Network, message).with_detail(serde_json::json!({ "reason": "linked-offline", "why": why, "count": n }))
}

impl LinkedSource for PackSource {
    fn look(&self, _pack: &str, needs: &[Need]) -> Result<Vec<(ModKind, String, String)>> {
        let site = self.connect.site(&self.dirs);
        let mut cant = Vec::new();
        for (version, needs_of) in by_version(needs) {
            let source = needs_of[0].m.source.as_ref().expect("grouped by it");
            let link = ModLink { slug: source.project.clone(), version: Some(version.to_string()) };
            let had = needs_of.iter().all(|n| n.had);
            let why = match install::look(&site, &link) {
                Looked::Found(found) => {
                    let record = &found.record;
                    let file = record.primary();
                    let parts = record.mods();
                    let holds = |m: &PackMod| parts.iter().any(|(k, id)| super::mod_kind(k) == Some(m.kind) && id.eq_ignore_ascii_case(&m.id));
                    if record.id != version || !file.sha256.eq_ignore_ascii_case(&source.sha256) || file.size != source.size
                        || !needs_of.iter().all(|n| holds(n.m))
                    {
                        Some("other-file")
                    } else if record.withdrawn && !had {
                        Some("withdrawn")
                    } else {
                        self.makers.borrow_mut().insert(version.to_string(), found.project.maker().map(str::to_string));
                        let owner = site.checked().ok().and_then(|f| f.project(&record.project).ok().flatten().and_then(|p| p.o.clone()));
                        self.records.borrow_mut().insert(version.to_string(), (record.clone(), owner));
                        None
                    }
                }
                Looked::Pulled { why, .. } => Some(match why {
                    Pulled::OnHold => "on-hold",
                    Pulled::TakenDown => "taken-down",
                    Pulled::Withdrawn => "withdrawn",
                }),
                Looked::NotFound { .. } => Some("gone"),
                Looked::Unchecked { reason, .. } => return Err(unchecked(reason, needs.len())),
            };
            if let Some(why) = why {
                cant.extend(needs_of.iter().map(|n| (n.m.kind, n.m.id.clone(), why.to_string())));
            }
        }
        Ok(cant)
    }

    fn fetch(&self, dirs: &DataDirs, pack_name: &str, needs: &[Need], progress: &mut dyn Progress) -> Result<()> {
        let site = self.connect.site(&self.dirs);
        let groups = by_version(needs);
        // one bar over all of them, each file its share by size (most of it the download)
        let size = |needs_of: &[&Need]| needs_of[0].m.source.as_ref().map_or(0, |s| s.size);
        let total = groups.values().map(|n| size(n)).fold(0u64, u64::saturating_add).max(1) as f32;
        let mut done = 0u64;
        for (version, needs_of) in groups {
            let Some((record, owner)) = self.records.borrow().get(version).cloned() else { return Err(unchecked("not-checked", needs.len())) };
            let from = done as f32 / total;
            done = done.saturating_add(size(&needs_of));
            let mut part = Share::new(progress, from, done as f32 / total);
            let file = site.client().download(&record, 0, &mut Share::new(&mut part, 0.0, 0.9))?;
            let progress = &mut Share::new(&mut part, 0.9, 1.0);
            crate::quick::validate_import_path(&file)?;
            // the entries as hints, as the pack check does: an add-on's files name neither its id nor its version
            let hints = pack::entry_hints(needs_of.iter().map(|n| n.m));
            let report = crate::library::with_import_hints(hints, || crate::library::import(dirs, std::slice::from_ref(&file), progress))?;
            let mut refs: Vec<LibraryRef> = Vec::new();
            for r in report.imported.iter().chain(&report.existing) {
                if !refs.contains(r) {
                    refs.push(r.clone());
                }
            }
            let found: Vec<(ModKind, &str)> = refs.iter().map(|r| (r.kind, r.id.as_str())).collect();
            let wrong = needs_of.iter().find(|n| !refs.iter().any(|r| is_entry(dirs, r, n.m))).map(|n| n.m)
                .or_else(|| (!record.holds_exactly(&found)).then_some(needs_of[0].m));
            if let Some(m) = wrong {
                // nothing of this file stays
                for r in &report.imported {
                    let _ = crate::library::remove(dirs, r, false);
                }
                return Err(Error::new(ErrorCode::Refused, format!(
                    "{pack_name}: the file of {} {} from kiln.nexus doesn't hold what the pack names. Nothing was installed.", name_of(m), m.version))
                    .with_detail(serde_json::json!({ "reason": "linked-wrong", "id": m.id, "name": name_of(m), "version": m.version })));
            }
            record_install(dirs, &refs, &record, owner.as_deref(), How::Pack)?;
            let _ = std::fs::remove_file(&file);
            if let Some(folder) = file.parent() {
                let _ = std::fs::remove_dir(folder);
            }
        }
        Ok(())
    }

    /// Offline, the last list that passed stands, however old it is; with none ever, nothing is known against a mod the
    /// Library already has, so it installs as offline does.
    fn check_again(&self, _pack: &str, needs: &[Need]) -> Result<()> {
        let site = self.connect.site(&self.dirs);
        let Some(feed) = site.checked().ok().map(|f| f.as_ref().clone()).or_else(|| site.client().kept_feed()) else { return Ok(()) };
        let ledger = Ledger::read(&self.dirs);
        for (version, needs_of) in by_version(needs) {
            let Some(project) = self.project_of(&site, &ledger, version, needs_of[0].m) else { continue };
            let had = needs_of.iter().all(|n| n.had);
            let why = why_not(&feed, &project, version, had);
            if let Some(why) = why {
                let names = names(&needs_of.iter().map(|n| **n).collect::<Vec<_>>());
                let mods: Vec<CantHave> = needs_of.iter().map(|n| CantHave::of(n.m, why)).collect();
                return Err(Error::new(ErrorCode::Refused, format!("Nothing was changed: {names} can't be had from kiln.nexus now ({}).", linked::plain(why)))
                    .with_detail(cant_detail(&mods)));
            }
        }
        Ok(())
    }

    fn installed(&self, mods: &[&PackMod]) {
        self.installed.borrow_mut().extend(mods.iter().filter_map(|m| m.source.as_ref()).map(|s| s.version.clone()));
    }

    fn check_entries(&self, refs: &[LibraryRef]) -> Result<()> {
        let ledger = Ledger::read(&self.dirs);
        let linked: Vec<&LibraryRef> = refs.iter().filter(|r| ledger.of(r).is_some_and(|c| c.how == How::Pack)).collect();
        if linked.is_empty() {
            return Ok(());
        }
        let site = self.connect.site(&self.dirs);
        // (offline, the last list that passed stands)
        let _ = site.checked();
        match linked.iter().find(|r| site.taken_back(r)) {
            Some(r) => {
                let down = CantHave { kind: r.kind, id: r.id.clone(), name: r.id.clone(), version: r.version.clone(), why: "taken-down".into(),
                    optional: false, have: Vec::new() };
                Err(Error::new(ErrorCode::Refused,
                    format!("{} {} was taken down since, so Kiln doesn't put it on the server. Nothing was changed.", r.id, r.version))
                    .with_detail(cant_detail(&[down])))
            }
            None => Ok(()),
        }
    }

    /// The page of each, and its maker where the look or the site says; the site is left alone after one answer that
    /// does not come, so a window opens without the network too.
    fn may_link(&self) -> Result<bool> {
        match self.connect.site(&self.dirs).client().index_with("pack-links") {
            Ok(_) => Ok(true),
            Err(Failure::NO_CATALOG) => Ok(false),
            Err(f) => Err(f.into()),
        }
    }

    /// From the record of the copy's install, else by its file: the newest version it is in that a new pack may still
    /// point to (not taken back, and not withdrawn: no new install takes that).
    fn find(&self, refs: &[LibraryRef]) -> Result<Vec<Option<ModSource>>> {
        if refs.is_empty() {
            return Ok(Vec::new());
        }
        let site = self.connect.site(&self.dirs);
        let feed = site.checked()?;
        let ledger = Ledger::read(&self.dirs);
        let receipts = crate::updates::receipt::load(&self.dirs)?;
        refs.iter().map(|r| {
            let (project, versions) = match ledger.of(r) {
                Some(copy) => (copy.project.clone(), std::iter::once(copy.version_id.clone()).chain(copy.also.iter().rev().cloned()).collect()),
                None => {
                    let sha = receipts.receipt(r).and_then(|x| x.artifact_sha256.clone())
                        .or_else(|| crate::library::path_of(&self.dirs, r).ok().and_then(|at| crate::updates::coordinator::package_sha256(&self.dirs, r, &at)));
                    let found = match sha {
                        Some(sha) => feed.by_file(r.kind.as_str(), &r.id, &sha)?.map(|(p, e)| (p.p.clone(), vec![e.mv.clone()])),
                        None => None,
                    };
                    let Some(found) = found else { return Ok(None) };
                    found
                }
            };
            for mv in versions {
                match site.client().record_by(&Want { id: &mv, project: Some(&project), exact: false }, &feed) {
                    Ok(record) if record.mods().iter().any(|(k, id)| super::mod_kind(k) == Some(r.kind) && id.eq_ignore_ascii_case(&r.id)) => {
                        let file = record.primary();
                        return Ok(Some(ModSource { kind: pack::SOURCE_KILN_NEXUS.into(), project: record.slug.clone(), version: record.id.clone(),
                            sha256: file.sha256.clone(), size: file.size }));
                    }
                    // nobody could be asked: nothing is said about the copy
                    Err(f @ (Failure::Unavailable(_) | Failure::UpdateKiln { .. } | Failure::Canceled | Failure::Disk(_))) => return Err(f.into()),
                    Ok(_) | Err(_) => {}
                }
            }
            Ok(None)
        }).collect()
    }

    fn about(&self, needs: &[Need]) -> Vec<LinkedPage> {
        let site = self.connect.site(&self.dirs);
        let mut asking = true;
        let mut out = Vec::new();
        for (version, needs_of) in by_version(needs) {
            let Some(source) = needs_of[0].m.source.as_ref() else { continue };
            let known = self.makers.borrow().get(version).cloned();
            let maker = match known {
                Some(maker) => maker,
                None if asking => match site.client().project(&source.project) {
                    Ok(p) => p.maker().map(str::to_string),
                    Err(super::Failure::NotFound | super::Failure::Gone) => None,
                    Err(_) => {
                        asking = false;
                        None
                    }
                },
                None => None,
            };
            let page = format!("https://kiln.nexus/mods/{}", source.project);
            out.extend(needs_of.iter().map(|n| LinkedPage { kind: n.m.kind, id: n.m.id.clone(), maker: maker.clone(), page: page.clone() }));
        }
        out
    }
}

impl PackSource {
    /// The project a version belongs to: what the Library's record says, else the signed record, else the site.
    fn project_of(&self, site: &Site, ledger: &Ledger, version: &str, m: &PackMod) -> Option<String> {
        ledger.of(&m.library_ref()).filter(|c| c.is(version)).map(|c| c.project.clone())
            .or_else(|| self.records.borrow().get(version).map(|(r, _)| r.project.clone()))
            .or_else(|| site.client().kept_record(version).map(|r| r.project))
            .or_else(|| site.client().version(version).ok().map(|v| v.project.id))
    }
}

/// Why this version does not go in, as a word ([`linked::plain`]). `had`: it is in the profile already, so only what the
/// update engine takes out of a profile counts.
fn why_not(feed: &Feed, project: &str, version: &str, had: bool) -> Option<&'static str> {
    // (a list that cannot be read says nothing)
    let revoked = feed.revoked(project, version).ok()?.map(|r| r.why());
    match revoked {
        Some(RevokedWhy::Harmful) => Some("harmful"),
        Some(RevokedWhy::Removed) => Some("taken-down"),
        Some(RevokedWhy::Hidden) if !had => Some("on-hold"),
        Some(RevokedWhy::Withdrawn) if !had => Some("withdrawn"),
        Some(_) => None,
        None if !had && feed.project(project).is_ok_and(|p| p.is_none()) => Some("gone"),
        None => None,
    }
}

/// Whether the Library entry is exactly the pack's: kind, id, version, hash and, for a package, what it holds.
fn is_entry(dirs: &DataDirs, r: &LibraryRef, m: &PackMod) -> bool {
    r.kind == m.kind && r.id == m.id && r.version == m.version && r.hash == m.hash
        && m.content_hash.as_ref().is_none_or(|want| crate::library::record(dirs, r).ok().and_then(|rec| rec.content_hash).as_ref() == Some(want))
}
