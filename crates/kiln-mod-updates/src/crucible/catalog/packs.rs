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
use std::path::Path;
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
    /// Who makes the project of each version looked up, and whether it has the Adult label.
    known: RefCell<BTreeMap<String, (Option<String>, bool)>>,
}

impl PackSource {
    pub fn new(dirs: &DataDirs, connect: impl Connect + 'static) -> Rc<PackSource> {
        Rc::new(PackSource { dirs: dirs.clone(), connect: Box::new(connect), records: RefCell::default(), installed: RefCell::default(), known: RefCell::default() })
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

fn name_of(m: &PackMod) -> String {
    linked::name_of(m)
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
    let what = if n == 1 { "1 mod still has to come from kiln.nexus".to_string() } else { format!("{n} mods still have to come from kiln.nexus") };
    let them = if n == 1 { "it" } else { "them" };
    let (why, message) = match reason {
        "offline" | "not-checked" | "no-catalog" => ("offline", format!("{what}: go online to install this pack.")),
        "update-kiln" => ("update-kiln", format!("{what}, which needs a newer Kiln: update Kiln, then install this pack.")),
        "canceled" => return Error::new(ErrorCode::Canceled, "Canceled."),
        _ => ("unchecked", format!("{what}, and Kiln couldn't check {them} there just now. Try again.")),
    };
    Error::new(ErrorCode::Network, message).with_detail(serde_json::json!({ "reason": "linked-offline", "why": why, "count": n }))
}

impl LinkedSource for PackSource {
    fn plain<'a>(&self, why: &'a str) -> &'a str {
        match why {
            "taken-down" => "it was taken down",
            "harmful" => "it may be harmful",
            "withdrawn" => "its author withdrew it",
            "on-hold" => "it is on hold",
            "gone" => "it isn't there any more",
            "other-file" => "its file isn't the one the pack names",
            other => other,
        }
    }

    fn look(&self, _pack: &str, needs: &[Need], canceled: &dyn Fn() -> bool) -> Result<Vec<(ModKind, String, String)>> {
        let site = self.connect.site(&self.dirs);
        let mut cant = Vec::new();
        for (version, needs_of) in by_version(needs) {
            if canceled() {
                return Err(Error::new(ErrorCode::Canceled, "Canceled."));
            }
            let source = needs_of[0].m.source.as_ref().expect("grouped by it");
            let link = ModLink { slug: source.project.clone(), version: Some(version.to_string()) };
            let had = needs_of.iter().all(|n| n.had);
            let why = match install::look(&site, &link) {
                Looked::Found(found) => {
                    let record = &found.record;
                    let file = record.primary();
                    let parts = record.mods();
                    if parts.iter().any(|(k, _)| super::mod_kind(k).is_none()) {
                        return Err(unchecked("update-kiln", needs.len()));
                    }
                    let holds = |m: &PackMod| parts.iter().any(|(k, id)| super::mod_kind(k) == Some(m.kind) && id.eq_ignore_ascii_case(&m.id));
                    if record.id != version || !file.sha256.eq_ignore_ascii_case(&source.sha256) || file.size != source.size
                        || !needs_of.iter().all(|n| holds(n.m))
                    {
                        Some("other-file")
                    } else if record.withdrawn && !had {
                        Some("withdrawn")
                    } else {
                        self.known.borrow_mut().insert(version.to_string(), (found.project.maker().map(linked::said), found.project.adult));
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

    fn fetch(&self, dirs: &DataDirs, pack_name: &str, needs: &[Need], room: u64, progress: &mut dyn Progress) -> Result<()> {
        let site = self.connect.site(&self.dirs);
        let groups = by_version(needs);
        // one bar over all of them, each file its share by size (most of it the download)
        let size = |needs_of: &[&Need]| needs_of[0].m.source.as_ref().map_or(0, |s| s.size);
        let total = groups.values().map(|n| size(n)).fold(0u64, u64::saturating_add).max(1) as f32;
        let (mut done, mut left) = (0u64, room);
        let mut came: Vec<LibraryRef> = Vec::new();
        for (version, needs_of) in groups {
            let Some((record, owner)) = self.records.borrow().get(version).cloned() else { return Err(unchecked("not-checked", needs.len())) };
            let from = done as f32 / total;
            done = done.saturating_add(size(&needs_of));
            let mut part = Share::new(progress, from, done as f32 / total);
            let file = site.client().download(&record, 0, &mut Share::new(&mut part, 0.0, 0.9))?;
            let new = take_in(dirs, pack_name, &record, owner.as_deref(), &needs_of, &file, left, &mut Share::new(&mut part, 0.9, 1.0));
            // Cancellation during import or a disk shortfall can be retried with the checked download.
            if !matches!(&new, Err(Stop::Other(e)) if matches!(e.code, ErrorCode::Io | ErrorCode::Canceled)) {
                let _ = std::fs::remove_file(&file);
                if let Some(folder) = file.parent() {
                    let _ = std::fs::remove_dir(folder);
                }
            }
            match new {
                Ok((new, unpacked)) => {
                    came.extend(new);
                    left -= unpacked;
                }
                Err(Stop::TooMuch) => {
                    drop_all(dirs, &came);
                    return Err(linked::unpacks_to_too_much());
                }
                Err(Stop::Other(e)) => return Err(e),
            }
        }
        Ok(())
    }

    /// Offline, the last list that passed stands, however old it is; with none ever, nothing is known against a mod the
    /// Library already has, so it installs as offline does.
    fn check_again(&self, _pack: &str, needs: &[Need]) -> Result<()> {
        let Some((needs_of, why)) = self.held_back(needs).into_iter().next() else { return Ok(()) };
        let names = names(&needs_of.iter().map(|n| **n).collect::<Vec<_>>());
        let mods: Vec<CantHave> = needs_of.iter().map(|n| CantHave::of(n.m, why)).collect();
        Err(Error::new(ErrorCode::Refused, format!("Nothing was changed: {names} can't be had from kiln.nexus now ({}).", self.plain(why)))
            .with_detail(cant_detail(&mods)))
    }

    fn taken_back(&self, needs: &[Need]) -> Vec<(ModKind, String, String)> {
        self.held_back(needs).into_iter().flat_map(|(needs_of, why)| needs_of.into_iter().map(move |n| (n.m.kind, n.m.id.clone(), why.to_string()))).collect()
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
                let name = crate::library::record(&self.dirs, r).ok().and_then(|x| x.name).map(|n| linked::said(&n)).filter(|n| !n.is_empty())
                    .unwrap_or_else(|| r.id.clone());
                Err(Error::new(ErrorCode::Refused, format!("{name} {} was taken down since, so Kiln doesn't put it on the server. Nothing was changed.", r.version))
                    .with_detail(serde_json::json!({ "reason": "linked-down", "id": r.id, "name": name, "version": r.version })))
            }
            None => Ok(()),
        }
    }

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
            let Some((project, versions)) = self.came_from(&feed, &ledger, &receipts, r)? else { return Ok(None) };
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

    fn left_out(&self, refs: &[LibraryRef]) -> Result<Vec<bool>> {
        if refs.is_empty() {
            return Ok(Vec::new());
        }
        let site = self.connect.site(&self.dirs);
        let feed = site.checked()?;
        let ledger = Ledger::read(&self.dirs);
        let receipts = crate::updates::receipt::load(&self.dirs)?;
        refs.iter().map(|r| Ok(match self.came_from(&feed, &ledger, &receipts, r)? {
            Some((project, _)) => feed.project(&project)?.is_some_and(|p| p.no_packs),
            None => false,
        })).collect()
    }

    /// The page of each, and its maker and its Adult label where the look, the site or the signed list says; the site is
    /// left alone after one answer that does not come, so a window opens without the network too.
    fn about(&self, needs: &[Need]) -> Vec<LinkedPage> {
        let site = self.connect.site(&self.dirs);
        let listed = std::cell::OnceCell::new();
        let listed_adult = |project: &str| listed.get_or_init(|| site.client().kept_feed()).as_ref().is_some_and(|f| f.project(project).ok().flatten().is_some_and(|p| p.adult));
        let mut asking = true;
        let mut out = Vec::new();
        for (version, needs_of) in by_version(needs) {
            let Some(source) = needs_of[0].m.source.as_ref() else { continue };
            let known = self.known.borrow().get(version).cloned();
            let (maker, adult) = match known {
                Some(known) => known,
                None if asking => match site.client().project(&source.project) {
                    // (the page and the list can have been cached at different times: either one's label counts)
                    Ok(p) => (p.maker().map(linked::said), p.adult || listed_adult(&p.id)),
                    Err(super::Failure::NotFound | super::Failure::Gone) => (None, false),
                    Err(_) => {
                        asking = false;
                        (None, false)
                    }
                },
                None => (None, false),
            };
            let page = format!("https://kiln.nexus/mods/{}", source.project);
            out.extend(needs_of.iter().map(|n| LinkedPage { kind: n.m.kind, id: n.m.id.clone(), maker: maker.clone(), page: page.clone(), adult }));
        }
        out
    }
}

impl PackSource {
    /// The versions among `needs` that the site takes no longer, each with its mods and why. By the last list that
    /// passed (offline it stands, however old); with none ever, nothing is known.
    fn held_back<'n, 'm>(&self, needs: &'n [Need<'m>]) -> Vec<(Vec<&'n Need<'m>>, &'static str)> {
        let site = self.connect.site(&self.dirs);
        let Some(feed) = site.checked().ok().map(|f| f.as_ref().clone()).or_else(|| site.client().kept_feed()) else { return Vec::new() };
        let ledger = Ledger::read(&self.dirs);
        by_version(needs).into_iter().filter_map(|(version, needs_of)| {
            let project = self.project_of(&site, &ledger, version, needs_of[0].m)?;
            let why = why_not(&feed, &project, version, needs_of.iter().all(|n| n.had))?;
            Some((needs_of, why))
        }).collect()
    }

    /// Where a copy is from on the site, as the project and the versions it may be (the newest first): what was written
    /// down when it was installed, else whose newest file it is. None: nobody knows it there.
    fn came_from(&self, feed: &Feed, ledger: &Ledger, receipts: &crate::updates::receipt::ReceiptFile, r: &LibraryRef) -> Result<Option<(String, Vec<String>)>> {
        if let Some(copy) = ledger.of(r) {
            return Ok(Some((copy.project.clone(), std::iter::once(copy.version_id.clone()).chain(copy.also.iter().rev().cloned()).collect())));
        }
        let sha = receipts.receipt(r).and_then(|x| x.artifact_sha256.clone())
            .or_else(|| crate::library::path_of(&self.dirs, r).ok().and_then(|at| crate::updates::coordinator::package_sha256(&self.dirs, r, &at)));
        Ok(match sha {
            Some(sha) => feed.by_file(r.kind.as_str(), &r.id, &sha)?.map(|(p, e)| (p.p.clone(), vec![e.mv.clone()])),
            None => None,
        })
    }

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

/// The Library's entries that came out of this very file.
fn out_of(dirs: &DataDirs, file: &Path) -> Vec<LibraryRef> {
    let file = file.display().to_string();
    let versions = |e: crate::library::LibraryEntry| {
        let (kind, id) = (e.kind, e.id);
        e.versions.into_iter().filter(|v| v.source.as_ref().is_some_and(|s| s.from == file))
            .map(move |v| LibraryRef { kind, id: id.clone(), version: v.version, hash: v.hash }).collect::<Vec<_>>()
    };
    crate::library::list(dirs, None).unwrap_or_default().into_iter().flat_map(versions).collect()
}

/// Takes entries back out that this very install brought, with what was written down about them.
fn drop_all(dirs: &DataDirs, refs: &[LibraryRef]) {
    for r in refs {
        let _ = crate::library::remove(dirs, r, false);
    }
    let _ = Ledger::change(dirs, |ledger| {
        for list in [&mut ledger.entries, &mut ledger.optional] {
            list.retain(|e| !refs.contains(&e.library_ref));
        }
    });
}

/// Why a file did not go in.
enum Stop {
    /// It unpacks to more than there is room for.
    TooMuch,
    Other(Error),
}

impl From<Error> for Stop {
    fn from(e: Error) -> Stop {
        Stop::Other(e)
    }
}

/// One downloaded file into the Library, when it holds what the record and the pack both say and unpacks to at most
/// `left`. -> what is new there, and what all of it unpacks to. An error (also a stop or a full disk halfway): nothing of
/// the file stays, and what the player had is as it was.
#[allow(clippy::too_many_arguments)]
fn take_in(dirs: &DataDirs, pack_name: &str, record: &Record, owner: Option<&str>, needs_of: &[&Need], file: &Path, left: u64,
    progress: &mut dyn Progress) -> std::result::Result<(Vec<LibraryRef>, u64), Stop> {
    let before = out_of(dirs, file);
    let receipts = crate::updates::receipt::load(dirs)?;
    let taken = import_checked(dirs, pack_name, record, needs_of, file, progress).map_err(Stop::from).and_then(|(new, had)| {
        // (what the file holds beside the pack's mods counts too: it is on the disk all the same)
        let unpacked = new.iter().chain(&had).map(|r| linked::unpacked(dirs, r)).fold(0u64, u64::saturating_add);
        if unpacked > left {
            return Err(Stop::TooMuch);
        }
        note(dirs, &new, &had, record, owner)?;
        keep_receipts(dirs, &receipts, record, &new)?;
        Ok((new, unpacked))
    });
    if taken.is_err() {
        drop_all(dirs, &out_of(dirs, file).into_iter().filter(|r| !before.contains(r)).collect::<Vec<_>>());
        let _ = keep_receipts(dirs, &receipts, record, &[]);
    }
    taken
}

/// The import binds what it finds to its file; a copy the player has from elsewhere (not one of `new`) stays bound to
/// its own, as `was` says.
fn keep_receipts(dirs: &DataDirs, was: &crate::updates::receipt::ReceiptFile, record: &Record, new: &[LibraryRef]) -> Result<()> {
    let sha256 = Some(record.primary().sha256.as_str());
    crate::updates::receipt::update(dirs, |f| {
        let bound: Vec<LibraryRef> = f.receipts.iter()
            .filter(|x| x.artifact_sha256.as_deref() == sha256 && !new.contains(&x.library_ref) && was.receipt(&x.library_ref) != Some(x))
            .map(|x| x.library_ref.clone()).collect();
        f.receipts.retain(|x| !bound.contains(&x.library_ref));
        f.receipts.extend(bound.iter().filter_map(|r| was.receipt(r).cloned()));
        (!bound.is_empty(), ())
    })
}

/// Imports the file. -> its mods: the new ones, and the ones the Library had.
fn import_checked(dirs: &DataDirs, pack_name: &str, record: &Record, needs_of: &[&Need], file: &Path, progress: &mut dyn Progress)
    -> Result<(Vec<LibraryRef>, Vec<LibraryRef>)> {
    crate::quick::preflight_import_path(file)?;
    // the pack's entries as hints, as the pack check does: an add-on's files name neither its id nor its version. A bare
    // file of one mod gets the record's id, as it does when the site's own page installs it
    let mut hints = pack::entry_hints(needs_of.iter().map(|n| n.m));
    if record.parts.is_none() {
        hints.unnamed_id = Some(record.mod_id.clone()).filter(|id| crate::manifest::is_mod_id(id));
        hints.version = Some(record.version.clone());
    }
    let report = crate::library::with_import_hints(hints, || crate::library::import_download(dirs, file, progress))?;
    let mut new: Vec<LibraryRef> = Vec::new();
    for r in report.imported {
        // (a mod that is in the archive twice is one entry)
        if !new.contains(&r) {
            new.push(r);
        }
    }
    let mut had: Vec<LibraryRef> = Vec::new();
    for r in report.existing {
        if !new.contains(&r) && !had.contains(&r) {
            had.push(r);
        }
    }
    let refs = || new.iter().chain(&had);
    let found: Vec<(ModKind, &str)> = refs().map(|r| (r.kind, r.id.as_str())).collect();
    let wrong = needs_of.iter().find(|n| !refs().any(|r| is_entry(dirs, r, n.m))).map(|n| n.m)
        .or_else(|| (!record.holds_exactly(0, &found)).then_some(needs_of[0].m));
    if let Some(m) = wrong {
        drop_all(dirs, &new);
        return Err(Error::new(ErrorCode::Refused, format!(
            "{}: the file of {} {} from kiln.nexus doesn't hold what the pack names. Nothing was installed.", linked::said(pack_name), name_of(m), linked::said(&m.version)))
            .with_detail(serde_json::json!({ "reason": "linked-wrong", "id": m.id, "name": name_of(m), "version": linked::said(&m.version) })));
    }
    Ok((new, had))
}

/// Writes down where the new entries came from. One the Library had keeps what is known of it: a pack a stranger made
/// must not decide where the player's own copy gets its updates. Of the same project, this is one more version it is in.
fn note(dirs: &DataDirs, new: &[LibraryRef], had: &[LibraryRef], record: &Record, owner: Option<&str>) -> Result<()> {
    record_install(dirs, new, record, owner, How::Pack)?;
    let ledger = Ledger::read(dirs);
    for r in had {
        if let Some(copy) = ledger.of(r).filter(|c| c.project == record.project && !c.is(&record.id)) {
            record_install(dirs, std::slice::from_ref(r), record, copy.owner.as_deref(), copy.how)?;
        }
    }
    Ok(())
}

/// Whether the Library entry is exactly the pack's: kind, id, version, hash and, for a package, what it holds.
fn is_entry(dirs: &DataDirs, r: &LibraryRef, m: &PackMod) -> bool {
    r.kind == m.kind && r.id == m.id && r.version == m.version && r.hash == m.hash
        && m.content_hash.as_ref().is_none_or(|want| crate::library::record(dirs, r).ok().and_then(|rec| rec.content_hash).as_ref() == Some(want))
}
