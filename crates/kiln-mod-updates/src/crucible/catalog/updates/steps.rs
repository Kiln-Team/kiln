//! The steps of an update only the site can answer: the signed record of each new version, the mods that come and go
//! with a download, the download itself, and one more look right before it goes into a profile.

use super::Site;
use super::check::{page, source_info};
use super::ledger::{How, Installed, Ledger};
use super::notes::Pulled;
use crate::crucible::catalog::record::Part;
use crate::crucible::catalog::{Check, Failure, Feed, FeedProject, Record, RecordDep, RevokedWhy, Want, mod_kind, project_of_source};
use crate::library::{ImportHints, LibraryRef};
use crate::manifest::{ModKind, Side};
use crate::paths::DataDirs;
use crate::profile::{Profile, ProfileMod};
use crate::semver::VersionRange;
use crate::task::Progress;
use crate::updates::apply::server::server_of;
use crate::updates::apply::{
    Addition, Blocked, Ctx, Group, LeavingMod, Plan, PlanMod, Ready, Refused, Runtime, SiteRelease, SiteSteps, SiteVersion, Source, Wanted, Why,
    change_notes, fixed, in_library, name_of, needed_newer, newer, shown, version_of,
};
use crate::updates::choice::{self, Choice};
use crate::updates::github_select::Declared;
use crate::updates::receipt::SourceReceipt;
use crate::updates::{CandidateIdentity, ModUpdateStatus, Provider, UpdateState};
use crate::{Error, ErrorCode, Result};
use std::collections::BTreeSet;

/// The most mods one update brings along.
const MAX_NEEDED: usize = 32;

/// Writes down that these Library entries are what a record's download holds: the launcher's updates and installs, and
/// packs ([`How::Pack`]), call it. `owner`: the project's owner mark, from the feed.
pub fn record_install(dirs: &DataDirs, refs: &[LibraryRef], record: &Record, owner: Option<&str>, how: How) -> Result<()> {
    record_file(dirs, refs, record, 0, owner, how)
}

/// [`record_install`] for the file `n` of the record (0: the main one, else an optional one).
pub(in crate::crucible::catalog) fn record_file(dirs: &DataDirs, refs: &[LibraryRef], record: &Record, n: usize, owner: Option<&str>, how: How)
                                                -> Result<()> {
    let (mods, sha256) = (mods_in(record, n), record.files.get(n).map(|f| f.sha256.clone()).unwrap_or_default());
    let put = if n == 0 { Ledger::put } else { Ledger::put_optional };
    Ledger::change(dirs, |ledger| {
        for r in refs {
            put(ledger, Installed {
                library_ref: r.clone(),
                project: record.project.clone(),
                version_id: record.id.clone(),
                also: Vec::new(),
                version: record.version.clone(),
                owner: owner.map(str::to_string),
                sha256: sha256.clone(),
                slug: Some(record.slug.clone()),
                mods: mods.clone(),
                how,
            });
        }
    })
}

/// Writes down that these Library entries, already on disk with the exact files of `record`, belong to its project
/// ([`How::Hash`]), each as a copy out of the file that has it. Clears any open matching question for them and records
/// the player's yes.
pub(in crate::crucible::catalog) fn record_take_over(dirs: &DataDirs, refs: &[LibraryRef], record: &Record, owner: Option<&str>) -> Result<()> {
    if refs.is_empty() {
        return Ok(());
    }
    Ledger::change(dirs, |ledger| {
        for r in refs {
            let key = choice::key(r.kind, &r.id);
            ledger.questions.remove(&key);
            ledger.answers.insert(key, super::ledger::Answer { project: record.project.clone(), yes: true, owner: owner.map(str::to_string) });
        }
    })?;
    let file = |r: &LibraryRef| of_record(record, r.kind, &r.id).map_or(0, |of| of.file);
    for n in refs.iter().map(file).collect::<BTreeSet<_>>() {
        let of_file: Vec<LibraryRef> = refs.iter().filter(|r| file(r) == n).cloned().collect();
        record_file(dirs, &of_file, record, n, owner, How::Hash)?;
    }
    Ok(())
}

/// The mods a record's main file holds, without the ones of a kind this Kiln does not know.
pub(in crate::crucible::catalog) fn mods_of(record: &Record) -> Vec<(ModKind, String)> {
    mods_in(record, 0)
}

/// [`mods_of`] for the file `n` of the record.
pub(in crate::crucible::catalog) fn mods_in(record: &Record, n: usize) -> Vec<(ModKind, String)> {
    record.mods_in(n).into_iter().filter_map(|(k, m)| Some((mod_kind(k)?, m.to_string()))).collect()
}

/// What an optional file is called: its author's word for it, else its name.
pub(in crate::crucible::catalog) fn file_title(record: &Record, n: usize) -> String {
    record.files.get(n).map(|f| shown(f.title.as_deref().unwrap_or(&f.name))).unwrap_or_default()
}

/// What a record says of one of its mods, whichever of its files it is in: its own version (the download's when it has none), side and API range.
pub(in crate::crucible::catalog) struct OfRecord {
    pub version: String,
    pub side: Side,
    pub api: Option<String>,
    /// The file it is in, by its place in the record; 0: the main one.
    pub file: usize,
}

pub(in crate::crucible::catalog) fn side(word: &str) -> Side {
    serde_json::from_value(serde_json::Value::String(word.to_string())).unwrap_or(Side::Both)
}

pub(in crate::crucible::catalog) fn of_record(record: &Record, kind: ModKind, id: &str) -> Option<OfRecord> {
    let is = |k: &str, m: &str| mod_kind(k) == Some(kind) && m.eq_ignore_ascii_case(id);
    let part = |parts: &[Part], file: usize| parts.iter().find(|p| is(&p.kind, &p.mod_id)).map(|p| OfRecord {
        version: if p.version.is_empty() { record.version.clone() } else { p.version.clone() },
        side: side(&p.side),
        api: p.api.clone(),
        file,
    });
    let main = match &record.parts {
        Some(parts) => part(parts, 0),
        None => is(&record.kind, &record.mod_id)
            .then(|| OfRecord { version: record.version.clone(), side: side(&record.side), api: record.api.clone(), file: 0 }),
    };
    main.or_else(|| record.optional_with(kind, id).and_then(|n| part(record.files[n].mods.as_deref()?, n)))
}

fn declared(of: &OfRecord) -> Option<Declared> {
    of.api.clone().map(|api_version| Declared { side: of.side, api_version })
}

/// The project and version a status of the site's offers.
fn offered(s: &ModUpdateStatus) -> Option<(&str, &str)> {
    let source = s.source.as_ref().filter(|x| x.provider == Provider::Catalog)?;
    Some((project_of_source(&source.destination)?, s.candidate_identity.as_ref()?.release_id.as_deref()?))
}

/// The project and version a planned or brought mod is from.
fn from(source: &Source) -> Option<(&str, &str)> {
    match source {
        Source::Catalog { project, version_id, .. } => Some((project, version_id)),
        _ => None,
    }
}

/// Where file `n` of `record` comes from, for a mod that is `version` in it. `listed`: its project, as the feed has it now.
fn source_of(listed: &FeedProject, record: &Record, n: usize, version: String) -> Source {
    let file = &record.files[n];
    Source::Catalog {
        project: record.project.clone(),
        version_id: record.id.clone(),
        version,
        sha256: file.sha256.clone(),
        size: file.size,
        beta: record.channel != "release" || listed.release.as_ref().is_none_or(|r| r.mv != record.id),
        same_source: None,
        owner: listed.o.clone(),
        owner_changed: None,
        named: false,
    }
}

/// The versions of the site a group installs, each once.
fn versions_of(group: &Group) -> BTreeSet<(String, String)> {
    group.mods.iter().filter_map(|m| from(&m.source)).map(|(p, v)| (p.to_string(), v.to_string())).collect()
}

pub(in crate::crucible::catalog) fn entry<'a>(profile: &'a Profile, kind: ModKind, id: &str) -> Option<&'a ProfileMod> {
    profile.mods.list(kind).iter().find(|m| m.id.eq_ignore_ascii_case(id))
}

/// The copy of a mod the profile has.
fn copy_in(profile: &Profile, kind: ModKind, id: &str) -> Option<LibraryRef> {
    entry(profile, kind, id).map(|m| LibraryRef { kind, id: m.id.clone(), version: m.version.clone(), hash: m.hash.clone() })
}

pub(in crate::crucible::catalog) fn lists(mods: &[(ModKind, String)], kind: ModKind, id: &str) -> bool {
    mods.iter().any(|(k, m)| *k == kind && m.eq_ignore_ascii_case(id))
}

/// Whether a version is in a range; one that cannot be read is given the benefit of the doubt.
pub(in crate::crucible::catalog) fn fits(range: &str, version: &str) -> bool {
    match (VersionRange::try_parse(range), version_of(version)) {
        (Ok(range), Some(v)) => range.satisfies(&v),
        _ => true,
    }
}

/// A range as a player reads it.
fn versions_in(range: &str) -> String {
    match range.trim().strip_prefix(">=").map(str::trim).filter(|v| version_of(v).is_some()) {
        Some(v) => format!("{v} or newer"),
        None => shown(range),
    }
}

/// The player's answer to a failure to get a version.
fn refused(name: &str, f: &Failure) -> Refused {
    match f {
        Failure::Untrusted(Check::Revoked) | Failure::Gone => (Why::Unavailable, format!("This version of {name} is no longer offered on kiln.nexus.")),
        Failure::UpdateKiln { .. } => (Why::NeedsNewerKiln, format!("kiln.nexus needs a newer Kiln before it can offer {name}. Update Kiln first.")),
        _ => unchecked(name),
    }
}

fn unchecked(name: &str) -> Refused {
    (Why::NotChecked, format!("Couldn't check {name} on kiln.nexus. Try again in a moment."))
}

/// Why a group cannot go, with the page of the mod it is about when that is another one.
pub(in crate::crucible::catalog) type Stopped = (Why, String, Option<String>);

/// Where a group goes.
#[derive(Clone, Copy)]
pub(in crate::crucible::catalog) struct Place<'a> {
    pub ctx: &'a Ctx<'a>,
    /// A profile, or a server's mods read as one.
    pub profile: &'a Profile,
    pub games: &'a [Runtime],
    /// The mods the other groups of the same plan change or bring.
    pub others: &'a [(ModKind, String)],
}

/// The mods a version needs that are not there as it needs them.
#[derive(Default)]
pub(in crate::crucible::catalog) struct Needed {
    /// The ones that are missing.
    pub brings: Vec<Addition>,
    /// The ones there in a version it does not work with, and what goes with their new version.
    pub mods: Vec<PlanMod>,
    /// One of either that another group of the plan changes or brings: the two go together.
    pub with: Option<(ModKind, String)>,
}

impl Needed {
    fn has(&self, kind: ModKind, id: &str) -> bool {
        self.brings.iter().any(|a| a.kind == kind && a.id.eq_ignore_ascii_case(id)) || self.mods.iter().any(|m| m.kind == kind && m.id.eq_ignore_ascii_case(id))
    }
}

/// A need the copy that is there does not meet.
struct Unmet<'a> {
    dep: &'a RecordDep,
    name: &'a str,
    /// Who needs it.
    by: &'a str,
    have: LibraryRef,
}

impl Site<'_> {
    /// The record of a version, against a feed that passed a check within the last minute.
    fn record_of(&self, project: &str, version_id: &str) -> std::result::Result<Record, Failure> {
        self.record_named(project, version_id, false)
    }

    /// [`Site::record_of`]; `named`: the player's link names this very version, so a withdrawn one is still had for a while.
    pub(in crate::crucible::catalog) fn record_named(&self, project: &str, version_id: &str, named: bool) -> std::result::Result<Record, Failure> {
        let feed = self.checked()?;
        self.client.record_by(&Want { id: version_id, project: Some(project), exact: named }, &feed)
    }

    /// The version of this mod in the download `mv`, when that download's record is here.
    pub(super) fn part_version(&self, mv: &str, r: &LibraryRef) -> Option<String> {
        self.client.kept_record(mv).and_then(|record| of_record(&record, r.kind, &r.id)).map(|of| of.version)
    }

    /// The mod is another source's, whatever a download of `project` holds: its copy came from there, the player chose
    /// one for it or said that it is not the project's, or its own manifest names one.
    pub(in crate::crucible::catalog) fn elsewhere(&self, r: &LibraryRef, project: &str) -> bool {
        let Ok(receipts) = self.receipts() else { return true };
        if receipts.manual(r.kind, &r.id).is_some() {
            return true;
        }
        let ledger = self.ledger();
        if let Some(copy) = ledger.of(r) {
            return copy.project != project;
        }
        ledger.answered(r).is_some_and(|a| a.yes != (a.project == project))
            || receipts.receipt(r).and_then(SourceReceipt::source).is_some()
            || receipts.source(r.kind, &r.id).is_some()
            || crate::library::path_of(self.client.dirs, r).is_ok_and(|folder| crate::updates::coordinator::authored(r.kind, &folder).is_some())
    }

    /// Whether the version `mv` of `project`, whose file is `sha`, brought all of `copies` that anything is known of.
    pub(super) fn brought_by(&self, project: &str, mv: &str, sha: Option<&str>, copies: &[&LibraryRef]) -> bool {
        let (ledger, receipts) = (self.ledger(), self.receipts().ok());
        let is = |r: &LibraryRef| match ledger.of(r).filter(|c| c.project == project) {
            Some(copy) => Some(copy.is(mv)),
            // the same file from elsewhere
            None => receipts.as_ref().and_then(|x| x.receipt(r)).and_then(|x| x.artifact_sha256.as_deref()).filter(|had| Some(*had) == sha).map(|_| true),
        };
        let known: Vec<bool> = copies.iter().filter_map(|r| is(r)).collect();
        !known.is_empty() && known.into_iter().all(|x| x)
    }

    /// Whether the copy in `r` came from `project`, as Kiln saw. None: nothing says.
    pub(in crate::crucible::catalog) fn same_source(&self, r: &LibraryRef, project: &str) -> Option<bool> {
        match self.ledger().of(r) {
            Some(copy) => Some(copy.project == project),
            None => self.receipts().ok()?.receipt(r).and_then(SourceReceipt::source).map(|_| false),
        }
    }

    /// The profile's copies that go with `asked` when it gets the version `mv` of `project`: what else is in that
    /// download, what was in the one `asked` came in, and the mods of the project's optional files with its main ones.
    fn others(&self, profile: &Profile, asked: &LibraryRef, project: &str, mv: &str) -> Vec<LibraryRef> {
        let Ok(record) = self.record_of(project, mv) else { return Vec::new() };
        let ledger = self.ledger();
        let had = ledger.of(asked).filter(|c| c.project == project).map(|c| c.mods.clone()).unwrap_or_default();
        let beside = super::notes::mods_of(profile).into_iter()
            .filter(|r| (ledger.is_optional(r) || ledger.is_optional(asked)) && ledger.of(r).is_some_and(|c| c.project == project))
            .map(|r| (r.kind, r.id));
        let mut out: Vec<LibraryRef> = Vec::new();
        for (kind, id) in mods_of(&record).into_iter().chain(had).chain(beside) {
            let Some(have) = copy_in(profile, kind, &id) else { continue };
            if have == *asked || out.contains(&have) || self.elsewhere(&have, project) {
                continue;
            }
            let goes = match ledger.of(&have) {
                Some(copy) => !copy.is(mv),
                // one the player brought: never taken out, and never made older
                None => of_record(&record, kind, &id).is_some_and(|of| newer(&of.version, &have.version)),
            };
            if goes {
                out.push(have);
            }
        }
        out
    }

    /// The mods `record` needs that are neither in the plan nor there in a version it works with: the Library's when it
    /// has one that fits, else the ones their projects offer. `files`: the version's files that go in (0: the main one),
    /// whose needs count; an optional one that needs a mod of another optional one brings that. `on`: it will be on, so
    /// what it needs has to fit. Err: one that cannot be had here, or one that cannot stay beside it.
    pub(in crate::crucible::catalog) fn needed(&self, at: &Place, record: &Record, files: &BTreeSet<usize>, by: &str, on: bool, planned: &[(ModKind, String)])
                                               -> std::result::Result<Needed, Stopped> {
        let feed = self.checked().map_err(|f| { let (why, message) = refused(by, &f); (why, message, None) })?;
        let mut out = Needed::default();
        let of_file = |n: usize| -> Vec<(RecordDep, String, bool)> {
            let (deps, by) = if n == 0 { (Some(&record.deps), by.to_string()) } else { (record.files[n].deps.as_ref(), file_title(record, n)) };
            deps.into_iter().flatten().map(|d| (d.clone(), by.clone(), on)).collect()
        };
        let mut queue: Vec<(RecordDep, String, bool)> = files.iter().flat_map(|n| of_file(*n)).collect();
        while let Some((dep, needed_by, on)) = queue.pop() {
            let name = shown(dep.name.as_deref().unwrap_or(&dep.mod_id));
            let kind = mod_kind(&dep.kind);
            let have = kind.and_then(|k| entry(at.profile, k, &dep.mod_id));
            if dep.kind_of == "incompatible" {
                // (a mod that changes with this update is judged when its new version is here)
                if let Some(have) = have.filter(|m| m.enabled && fits(&dep.range, &m.version) && !kind.is_some_and(|k| lists(planned, k, &m.id))) {
                    return Err((Why::Unavailable, format!("{needed_by} doesn't work together with {name} {}. Switch {name} off or remove it first.", have.version), None));
                }
                continue;
            }
            if dep.kind_of != "required" || dep.nothing_to_get() || have.is_some_and(|m| !on || fits(&dep.range, &m.version)) {
                continue;
            }
            let manual = || {
                let how = if dep.url.is_some() { "Get it on its page first." } else { "Add it yourself first." };
                (Why::Unavailable, format!("{needed_by} needs {name}, which Kiln can't get from kiln.nexus. {how}"), dep.url.clone())
            };
            let Some(kind) = kind else { return Err(manual()) };
            if lists(planned, kind, &dep.mod_id) || out.has(kind, &dep.mod_id) {
                continue;
            }
            if lists(at.others, kind, &dep.mod_id) {
                out.with = Some((kind, dep.mod_id));
                return Ok(out);
            }
            if out.brings.len() + out.mods.len() >= MAX_NEEDED {
                return Err(manual());
            }
            // a mod of another optional file of this version: that file comes, all of it
            if have.is_none()
                && dep.project.as_deref() == Some(record.project.as_str())
                && let Some(n) = record.optional_with(kind, &dep.mod_id)
            {
                let listed = feed.project(&record.project).ok().flatten().ok_or_else(manual)?;
                for (kind, id) in mods_in(record, n) {
                    let Some(of) = of_record(record, kind, &id) else { continue };
                    if entry(at.profile, kind, &id).is_some() || lists(planned, kind, &id) || of.side == Side::Client && server_of(&at.profile.id).is_some() {
                        continue;
                    }
                    let source = source_of(listed, record, n, of.version.clone());
                    out.brings.push(Addition { kind, name: id.clone(), id, version: of.version, source, needed_by: Some(needed_by.clone()), chosen: false });
                }
                queue.extend(of_file(n));
                continue;
            }
            if let Some(have) = have {
                let have = LibraryRef { kind, id: have.id.clone(), version: have.version.clone(), hash: have.hash.clone() };
                // (as the player's list calls it)
                let name = Some(name_of(self.client.dirs, &have)).filter(|n| *n != have.id).unwrap_or(name);
                let newer = self.newer_needed(at, &feed, &Unmet { dep: &dep, name: &name, by: &needed_by, have })?;
                for m in newer.into_iter().filter(|m| !lists(planned, m.kind, &m.id)) {
                    if lists(at.others, m.kind, &m.id) {
                        out.with = Some((m.kind, m.id));
                        return Ok(out);
                    }
                    if out.has(m.kind, &m.id) {
                        continue;
                    }
                    // (what a version of the site's needs is looked at with what comes and goes with it)
                    if let Source::Library { hash } = &m.source {
                        let new = LibraryRef { kind: m.kind, id: m.id.clone(), version: m.version.clone(), hash: hash.clone() };
                        queue.extend(self.needs_of_copy(&new).into_iter().map(|d| (d, m.name.clone(), true)));
                    }
                    out.mods.push(m);
                }
                continue;
            }
            if let Some(r) = self.in_library_for(kind, &dep, None) {
                queue.extend(self.needs_of_copy(&r).into_iter().map(|d| (d, name.clone(), true)));
                out.brings.push(Addition { kind, id: r.id, name, version: r.version, source: Source::Library { hash: r.hash }, needed_by: Some(needed_by), chosen: false });
                continue;
            }
            let project = dep.project.as_deref().ok_or_else(manual)?;
            let failed = |f: Failure| match f {
                Failure::NotFound | Failure::Gone | Failure::Untrusted(Check::Revoked) => manual(),
                f => { let (why, message) = refused(&name, &f); (why, message, None) }
            };
            let (Some(listed), Some(newest)) = (feed.project(project).map_err(failed)?, feed.newest(project).map_err(failed)?) else { return Err(manual()) };
            let found = self.record_of(project, &newest.mv).map_err(failed)?;
            // (a project that has it in an optional file alone does not bring it)
            let of = of_record(&found, kind, &dep.mod_id).filter(|of| of.file == 0 && fits(&dep.range, &of.version)).ok_or_else(manual)?;
            queue.extend(found.deps.iter().map(|d| (d.clone(), name.clone(), true)));
            out.brings.push(Addition {
                kind,
                id: dep.mod_id.clone(),
                name,
                source: source_of(listed, &found, 0, of.version.clone()),
                version: of.version,
                needed_by: Some(needed_by),
                chosen: false,
            });
        }
        Ok(out)
    }

    /// The Library's newest copy that `dep` works with; `have`: never an older one than this.
    fn in_library_for(&self, kind: ModKind, dep: &RecordDep, have: Option<&LibraryRef>) -> Option<LibraryRef> {
        let library = crate::library::list(self.client.dirs, None).unwrap_or_default();
        library.iter().filter(|e| e.kind == kind && e.id.eq_ignore_ascii_case(&dep.mod_id)).flat_map(|e| e.versions.iter().map(move |v| (e, v)))
            .filter(|(_, v)| fits(&dep.range, &v.version) && have.is_none_or(|h| !newer(&h.version, &v.version)))
            .map(|(e, v)| LibraryRef { kind, id: e.id.clone(), version: v.version.clone(), hash: v.hash.clone() })
            .filter(|r| in_library(self.client.dirs, r) && !self.taken_back(r))
            .max_by(|a, b| crate::bundle::compare_versions(&a.version, &b.version))
    }

    /// What a copy in the Library needs, when it is a version of the site's. (What it needs may not be there any more.)
    fn needs_of_copy(&self, r: &LibraryRef) -> Vec<RecordDep> {
        let ledger = self.ledger();
        let Some(copy) = ledger.of(r) else { return Vec::new() };
        self.client.kept_record(&copy.version_id).or_else(|| self.record_of(&copy.project, &copy.version_id).ok())
            .map(|found| {
                let beside = found.optional_with(r.kind, &r.id).and_then(|n| found.files[n].deps.clone()).unwrap_or_default();
                found.deps.into_iter().chain(beside).collect()
            }).unwrap_or_default()
    }

    /// The version that meets a need the copy in the profile does not: the Library's, else what the mod's project offers,
    /// with the other mods of that download the profile has. Err: why it stays, in one sentence.
    fn newer_needed(&self, at: &Place, feed: &Feed, unmet: &Unmet) -> std::result::Result<Vec<PlanMod>, Stopped> {
        let Unmet { dep, name, by, have } = unmet;
        let kind = have.kind;
        let needs = format!("{by} needs {name} {}", versions_in(&dep.range));
        let stop = |rest: &str, page: Option<String>| (Why::Unavailable, format!("{needs}{rest}"), page);
        let stays = |r: &LibraryRef, name: &str| match fixed(self.client.dirs, at.profile, r.kind, &r.id) {
            Ok(None) => Ok(()),
            Ok(Some(why)) => Err(stop(&format!(", but {name} stays on {}: {why}. Change that in its menu first.", r.version), None)),
            Err(e) => Err(stop(&format!(", and Kiln can't change it: {}", e.message), None)),
        };
        stays(have, name)?;
        let ledger = self.ledger();
        let project = dep.project.clone().or_else(|| ledger.of(have).map(|c| c.project.clone()));
        // (a copy nothing is known of is the player's own: another file is not put in its place unasked)
        let own = project.as_deref().filter(|p| {
            (ledger.of(have).is_some() || ledger.linked(have).is_some_and(|a| a.project == **p)) && !self.elsewhere(have, p)
        });
        let owner = |project: &str| feed.project(project).ok().flatten().and_then(|p| p.o.clone());
        let plan = |r: &LibraryRef, s: &ModUpdateStatus, in_library: bool| {
            let Some(entry) = entry(at.profile, r.kind, &r.id) else { return Err(stop(".", None)) };
            needed_newer(at.ctx, at.profile, at.games, s, entry, in_library).map_err(|b| match b.why {
                Why::NotChecked => (b.why, b.message, b.page_url),
                // (its own sentence: the reasons' words are about the mod that is asked for)
                _ => (Why::Unavailable, b.message, b.page_url),
            })
        };

        let mut version = None;
        if let Some(pick) = self.in_library_for(kind, dep, Some(have)) {
            // one that is this project's too goes in as its download: with the parts that come and go
            let known = ledger.of(&pick).filter(|c| c.how != How::Pack && own == Some(c.project.as_str()) && c.owner == owner(&c.project));
            match known.and_then(|c| Some((c.version_id.clone(), self.record_of(&c.project, &c.version_id).ok()?))) {
                Some(found) => version = Some(found),
                None => {
                    let mut s = ModUpdateStatus::new(pick, name, None);
                    s.candidate_version = Some(s.library_ref.version.clone());
                    return Ok(vec![PlanMod { needed_by: Some(by.to_string()), ..plan(have, &s, true)? }]);
                }
            }
        }
        let in_library = version.is_some();
        let Some(project) = own else {
            // (its page there is the other way to get it)
            let there = project.as_deref().and_then(|p| Some(page(&self.record_of(p, &feed.newest(p).ok()??.mv).ok()?.slug)));
            let rest = format!(", and the {} you have isn't from kiln.nexus. Update it where you got it, then try again.", have.version);
            return Err(stop(&rest, there.or_else(|| dep.url.clone())));
        };
        let (mv, found) = match version {
            Some(found) => found,
            None => {
                let none = || stop(&format!(", and kiln.nexus offers no version that fits. You have {}.", have.version), ledger.of(have).and_then(page_of));
                let failed = |f: Failure| match f {
                    Failure::NotFound | Failure::Gone | Failure::Untrusted(Check::Revoked) => none(),
                    f => { let (why, message) = refused(name, &f); (why, message, None) }
                };
                let newest = feed.newest(project).map_err(failed)?.ok_or_else(none)?;
                (newest.mv.clone(), self.record_of(project, &newest.mv).map_err(failed)?)
            }
        };
        let there = Some(page(&found.slug));
        if ledger.owner_of(have, project).zip(owner(project).as_deref()).is_some_and(|(had, now)| had != now) && !in_library {
            let rest = format!(", and {name} comes from someone else now. Update {name} by itself first, if you trust them.");
            return Err(stop(&rest, there));
        }
        match of_record(&found, kind, &have.id) {
            Some(of) if fits(&dep.range, &of.version) && !newer(&have.version, &of.version) => {}
            Some(of) => {
                let rest = format!(". You have {}, and the newest on kiln.nexus is {}.", have.version, of.version);
                return Err(stop(&rest, there));
            }
            None => return Err(stop(&format!(", but the newest version on kiln.nexus no longer holds it. You have {}.", have.version), there)),
        }
        let mut out = Vec::new();
        for r in std::iter::once(have.clone()).chain(self.others(at.profile, have, project, &mv)) {
            let part = r != *have;
            let its = if part { name_of(self.client.dirs, &r) } else { name.to_string() };
            if part {
                stays(&r, &its)?;
            }
            let mut s = ModUpdateStatus::new(r.clone(), &its, Some(source_info(project))).with_state(UpdateState::Available);
            s.candidate_version = Some(found.version.clone());
            s.candidate_identity = Some(CandidateIdentity { release_id: Some(mv.clone()), ..Default::default() });
            s.page_url = there.clone();
            let mut m = plan(&r, &s, false)?;
            if let Source::Catalog { owner_changed, .. } = &mut m.source
                && in_library
            {
                // (its copy in the Library is of the one it belongs to now: the player took it from them before)
                *owner_changed = owner_changed.map(|_| false);
            }
            m.needed_by = (!part).then(|| by.to_string());
            out.push(m);
        }
        Ok(out)
    }

    /// A mod of the group's downloads that is blocked keeps all of the group. One with nothing newer is no such mod.
    fn held_back(&self, profile: &Profile, group: &Group, blocked: &[Blocked]) -> Option<Stopped> {
        let ledger = self.ledger();
        let versions = versions_of(group);
        let stops = |b: &&Blocked| {
            let Some(have) = copy_in(profile, b.kind, &b.id).filter(|_| b.why != Why::NotNewer) else { return false };
            let came_along = || ledger.of(&have).is_some_and(|c| group.mods.iter().filter_map(|m| ledger.of(&m.from)).any(|m| m.came_with(c)));
            versions.iter().any(|(project, mv)| {
                !self.elsewhere(&have, project) && (came_along() || self.record_of(project, mv).is_ok_and(|r| of_record(&r, b.kind, &b.id).is_some()))
            })
        };
        blocked.iter().find(stops).map(|b| (b.why, b.message.clone(), b.page_url.clone()))
    }

    /// The mods of the download these copies came in together, as Kiln wrote it down. A copy that later versions have
    /// too speaks for the version all of them share.
    fn came_in(&self, copies: &[&LibraryRef], project: &str) -> Vec<(ModKind, String)> {
        let ledger = self.ledger();
        let copies: Vec<&Installed> = copies.iter().filter_map(|r| ledger.of(r)).filter(|c| c.project == project).collect();
        let shared: Vec<&&Installed> = copies.iter().filter(|c| copies.iter().all(|o| o.is(&c.version_id))).collect();
        let of: Vec<&&Installed> = if shared.is_empty() { copies.iter().collect() } else { shared };
        of.into_iter().flat_map(|c| c.mods.iter().cloned()).collect()
    }

    /// What comes, changes and goes with one group, for each of its versions but the ones in `done`, and for the ones those
    /// need. -> a mod of another group of the plan that it needs newer: the two have to go together. Err: why the group
    /// cannot go.
    pub(in crate::crucible::catalog) fn arrange(&self, at: &Place, group: &mut Group, mut done: BTreeSet<(String, String)>)
                                                -> std::result::Result<Option<(ModKind, String)>, Stopped> {
        let profile = at.profile;
        while let Some((project, mv)) = versions_of(group).into_iter().find(|v| !done.contains(v)) {
            done.insert((project.clone(), mv.clone()));
            let of_this = |m: &&PlanMod| from(&m.source).is_some_and(|(_, v)| v == mv);
            let Some(first) = group.mods.iter().find(of_this).cloned() else { continue };
            let record = self.record_of(&project, &mv).map_err(|f| { let (why, message) = refused(&first.name, &f); (why, message, None) })?;
            let file = |kind: ModKind, id: &str| of_record(&record, kind, id).map(|of| of.file);
            // the main file's mod speaks for the version
            let first = group.mods.iter().find(|m| of_this(m) && file(m.kind, &m.id) == Some(0)).cloned().unwrap_or(first);
            let name = first.name;
            if record.mods().iter().any(|(word, _)| mod_kind(word).is_none()) {
                return Err((Why::NeedsNewerKiln, format!("{name} holds a kind of mod this Kiln doesn't know. Update Kiln first."), None));
            }
            let ledger = self.ledger();
            // what the main file does not hold waits for a record that says whether an optional one does
            if record.main_only && group.mods.iter().any(|m| of_this(&m) && file(m.kind, &m.id).is_none()) {
                let (why, message) = unchecked(&name);
                return Err((why, message, None));
            }
            let (beside, own): (Vec<&LibraryRef>, Vec<&LibraryRef>) = group.mods.iter().filter(of_this).map(|m| &m.from).partition(|r| ledger.is_optional(r));
            let (before_main, before_beside) = (self.came_in(&own, &project), self.came_in(&beside, &project));
            // a mod the new version no longer has leaves
            let gone: Vec<LeavingMod> = group.mods.iter().filter(|m| of_this(m) && file(m.kind, &m.id).is_none())
                .map(|m| LeavingMod { kind: m.kind, id: m.id.clone(), name: m.name.clone(), from: m.from.clone(),
                    enabled: entry(profile, m.kind, &m.id).is_some_and(|x| x.enabled), chosen: false })
                .collect();
            group.mods.retain(|m| !gone.iter().any(|l| l.kind == m.kind && l.id == m.id));
            // (an optional file's mods go by themselves too, once the main mod is there in the version that has no such file)
            let beside_main = gone.iter().all(|l| ledger.is_optional(&l.from)) && mods_of(&record).iter().any(|(k, id)| entry(profile, *k, id).is_some());
            group.leaves.extend(gone);
            if !group.mods.iter().any(|m| of_this(&m)) {
                if beside_main {
                    continue;
                }
                return Err((Why::NotNewer, format!("The new version no longer has {name}. What you have stays."), None));
            }
            // the optional files the profile has a mod of come along in their new version
            let files: BTreeSet<usize> = group.mods.iter().filter(of_this).filter_map(|m| file(m.kind, &m.id)).collect();
            // a new part comes along; one the player took out of the profile before stays out
            let own_parts = if before_main.is_empty() { Vec::new() } else { mods_of(&record) };
            for (kind, id) in own_parts.into_iter().chain(files.iter().filter(|n| **n > 0).flat_map(|n| mods_in(&record, *n))) {
                if entry(profile, kind, &id).is_some() || lists(&before_main, kind, &id) || lists(&before_beside, kind, &id) {
                    continue;
                }
                let Some(of) = of_record(&record, kind, &id) else { continue };
                // (a server takes no part only the game runs)
                if of.side == Side::Client && server_of(&profile.id).is_some() {
                    continue;
                }
                let mut source = first.source.clone();
                if let Source::Catalog { version, sha256, size, same_source, owner_changed, .. } = &mut source {
                    let from = &record.files[of.file];
                    (*version, *sha256, *size) = (of.version.clone(), from.sha256.clone(), from.size);
                    (*same_source, *owner_changed) = (None, None);
                }
                group.brings.push(Addition { kind, name: id.clone(), id, version: of.version, source, needed_by: None, chosen: false });
            }
            let planned: Vec<(ModKind, String)> = group.mods.iter().map(|m| (m.kind, m.id.clone()))
                .chain(group.brings.iter().map(|a| (a.kind, a.id.clone())))
                .chain(group.leaves.iter().map(|l| (l.kind, l.id.clone())))
                .collect();
            // (one that stays off loads nothing: what it needs may stay as it is)
            let on = group.mods.iter().filter(of_this).any(|m| m.needed_by.is_some() || entry(profile, m.kind, &m.id).is_some_and(|x| x.enabled));
            let needed = self.needed(at, &record, &files, &name, on, &planned)?;
            if needed.with.is_some() {
                return Ok(needed.with);
            }
            group.brings.extend(needed.brings);
            group.mods.extend(needed.mods);
        }
        Ok(None)
    }
}

/// The mods a group changes or brings.
fn touched(group: &Group) -> Vec<(ModKind, String)> {
    group.mods.iter().map(|m| (m.kind, m.id.clone())).chain(group.brings.iter().map(|a| (a.kind, a.id.clone()))).collect()
}

/// The mods of one download are one group, whatever their kinds.
fn one_group_each(groups: &mut Vec<Group>) {
    let mut i = 0;
    while i < groups.len() {
        let mine = versions_of(&groups[i]);
        match (i + 1..groups.len()).find(|&j| !versions_of(&groups[j]).is_disjoint(&mine)) {
            Some(j) => {
                let other = groups.remove(j);
                groups[i].mods.extend(other.mods);
            }
            None => i += 1,
        }
    }
}

impl SiteSteps for Site<'_> {
    fn with_siblings(&self, ctx: &Ctx, profile: &Profile, wanted: &[Wanted]) -> Vec<Wanted> {
        let mut out = wanted.to_vec();
        for w in wanted {
            let r = &w.status.library_ref;
            let Some(have) = copy_in(profile, r.kind, &r.id) else { continue };
            let (Some((project, mv)), Some(version)) = (offered(&w.status), self.newer_than(&w.status, &have)) else { continue };
            for other in self.others(profile, &have, project, mv) {
                let at = out.iter().position(|o| o.status.library_ref.kind == other.kind && o.status.library_ref.id == other.id);
                if at.is_some_and(|i| offered(&out[i].status) == Some((project, mv)) && self.newer_than(&out[i].status, &other).is_some()) {
                    continue;
                }
                let mut status = w.status.clone();
                status.name = name_of(ctx.dirs, &other);
                status.installed_version = other.version.clone();
                status.library_ref = other;
                status.state = UpdateState::Available;
                status.candidate_version = Some(version.clone());
                // (a yes is about one mod)
                let sibling = Wanted { status, confirmed: false };
                match at {
                    Some(i) => out[i] = sibling,
                    None => out.push(sibling),
                }
            }
        }
        out
    }

    fn newer_than(&self, s: &ModUpdateStatus, have: &LibraryRef) -> Option<String> {
        if s.stale || !matches!(s.state, UpdateState::Available | UpdateState::NewUpload | UpdateState::Current) {
            return None;
        }
        let (project, mv) = offered(s)?;
        let version = self.offered_version(s, project, mv)?;
        self.is_newer(project, mv, &version, have).then_some(version)
    }

    fn brought(&self, s: &ModUpdateStatus, copies: &[&LibraryRef]) -> bool {
        let Some((project, mv)) = offered(s) else { return false };
        self.brought_by(project, mv, s.candidate_identity.as_ref().and_then(|c| c.artifact_sha256.as_deref()), copies)
    }

    fn taken_back(&self, r: &LibraryRef) -> bool {
        self.kept().is_some_and(|feed| self.pulled(&feed, r).is_some())
    }

    fn gone(&self, v: &SiteVersion) -> bool {
        // (as `check_again` judges; a list that cannot be read says nothing)
        let Some(feed) = self.kept() else { return false };
        match feed.revoked(&v.project, &v.version_id).ok().flatten().map(|r| r.why()) {
            Some(RevokedWhy::Withdrawn) if v.named => false,
            Some(_) => true,
            None => feed.project(&v.project).is_ok_and(|p| p.is_none()),
        }
    }

    fn local(&self, s: &ModUpdateStatus) -> std::result::Result<Option<Declared>, Refused> {
        let ((project, mv), Some(feed)) = (offered(s).ok_or_else(|| unchecked(&s.name))?, self.kept()) else { return Err(unchecked(&s.name)) };
        if feed.revoked(project, mv).map_err(|f| refused(&s.name, &f))?.is_some() {
            return Err(refused(&s.name, &Failure::Gone));
        }
        // the part's own needs when its record is here, else what the list says of the download
        Ok(match self.client.kept_record(mv) {
            Some(record) => of_record(&record, s.library_ref.kind, &s.library_ref.id).as_ref().and_then(declared),
            None => feed.newest(project).ok().flatten().filter(|e| e.mv == mv).and_then(|e| e.api.clone())
                .map(|api_version| Declared { side: Side::Both, api_version }),
        })
    }

    fn copy_here(&self, s: &ModUpdateStatus) -> Option<LibraryRef> {
        let (project, mv) = offered(s)?;
        let own = |r: &LibraryRef| r.kind == s.library_ref.kind && r.id.eq_ignore_ascii_case(&s.library_ref.id);
        self.ledger().all()
            .find(|c| c.how != How::Pack && c.project == project && c.is(mv) && own(&c.library_ref) && in_library(self.client.dirs, &c.library_ref))
            .map(|c| c.library_ref.clone())
    }

    fn kiln_ranges(&self, s: &ModUpdateStatus) -> Vec<String> {
        let record = offered(s).and_then(|(_, mv)| self.client.kept_record(mv));
        record.map(|r| {
            let file = r.optional_with(s.library_ref.kind, &s.library_ref.id);
            r.kiln_ranges(file).map(str::to_string).collect()
        }).unwrap_or_default()
    }

    fn marked_for(&self, s: &ModUpdateStatus, builds: &[&str]) -> bool {
        // (the list, not the record: an author marks a version for a new build without publishing it again)
        let (Some((project, mv)), Some(feed)) = (offered(s), self.kept()) else { return false };
        let entry = feed.newest(project).ok().flatten().filter(|e| e.mv == mv);
        entry.is_some_and(|e| e.b.iter().any(|b| b == "any") || builds.iter().all(|b| e.b.iter().any(|x| x == b)))
    }

    fn release(&self, s: &ModUpdateStatus, from: &LibraryRef) -> std::result::Result<SiteRelease, Refused> {
        let (project, mv) = offered(s).ok_or_else(|| unchecked(&s.name))?;
        let feed = self.checked().map_err(|f| refused(&s.name, &f))?;
        let record = self.record_of(project, mv).map_err(|f| refused(&s.name, &f))?;
        let listed = feed.project(project).map_err(|f| refused(&s.name, &f))?.ok_or_else(|| refused(&s.name, &Failure::Gone))?;
        // a mod the new version no longer has is planned all the same, and taken out when the plan is put together
        let of = of_record(&record, from.kind, &from.id);
        let ledger = self.ledger();
        // (a mod known by its name alone is compared by its own number, which only the record says)
        if ledger.of(from).is_none() && !of.as_ref().is_some_and(|of| newer(&of.version, &from.version)) {
            return Err((Why::NotNewer, format!("{} has no newer version.", s.name)));
        }
        let file = of.as_ref().map_or(0, |of| of.file);
        let mut source = source_of(listed, &record, file, of.as_ref().map_or_else(|| record.version.clone(), |of| of.version.clone()));
        if let Source::Catalog { same_source, owner_changed, .. } = &mut source {
            *same_source = self.same_source(from, project);
            *owner_changed = ledger.owner_of(from, project).zip(listed.o.as_deref()).map(|(had, now)| had != now);
        }
        Ok(SiteRelease {
            source,
            published: Some(crate::util::rfc3339(record.published / 1000)),
            // for showing only: without them the update is offered all the same
            notes: if self.unattended { None } else { self.client.version(mv).ok().and_then(|v| change_notes(&v.changelog)) },
            size: Some(record.files[file].size),
            declared: of.as_ref().and_then(declared),
        })
    }

    fn complete(&self, ctx: &Ctx, profile: &Profile, games: &[Runtime], plan: &mut Plan) {
        one_group_each(&mut plan.groups);
        let mut asked = std::mem::take(&mut plan.groups);
        let mut done: Vec<std::result::Result<Group, Stopped>> = Vec::new();
        while let Some(group) = asked.get(done.len()) {
            let mut group = group.clone();
            // (a group that is put together already has what it needs too: two that need the same mod go together)
            let theirs: Vec<Vec<(ModKind, String)>> = asked.iter().enumerate().map(|(i, asked)| match done.get(i) {
                _ if i == done.len() => Vec::new(),
                Some(Ok(whole)) => touched(whole),
                _ => touched(asked),
            }).collect();
            let others = theirs.concat();
            let arranged = match self.held_back(profile, &group, &plan.blocked) {
                Some(why) => Err(why),
                None => self.arrange(&Place { ctx, profile, games, others: &others }, &mut group, BTreeSet::new()),
            };
            let with = match arranged {
                Ok(with) => with,
                Err(why) => {
                    done.push(Err(why));
                    continue;
                }
            };
            let Some(other) = with.and_then(|(kind, id)| theirs.iter().position(|mods| lists(mods, kind, &id))) else {
                done.push(Ok(group));
                continue;
            };
            // the two are one group, which is put together anew
            let mods = asked.remove(other).mods;
            if other < done.len() {
                drop(done.remove(other));
            }
            asked[done.len()].mods.extend(mods);
        }
        for (asked, arranged) in asked.into_iter().zip(done) {
            match arranged {
                Ok(group) => plan.groups.push(group),
                Err((why, message, page_url)) => plan.blocked.extend(asked.mods.into_iter().map(|m| Blocked {
                    kind: m.kind, id: m.id, name: m.name, version: Some(m.version), why, message: message.clone(), api: None, needs_kiln: None,
                    page_url: page_url.clone().or(m.page_url),
                })),
            }
        }
    }

    fn fetch(&self, ctx: &Ctx, name: &str, source: &Source, progress: &mut dyn Progress) -> Result<Vec<LibraryRef>> {
        let Source::Catalog { project, version_id, sha256, owner, named, .. } = source else { return Err(Error::invalid("not a version of the site")) };
        // asked about again: what was planned may have been taken back since, or have changed hands
        let record = self.record_named(project, version_id, *named)?;
        if self.checked()?.project(project)?.map(|p| &p.o) != Some(owner) {
            return Err(Error::new(ErrorCode::Conflict, format!("{name} comes from someone else now. Update it only if you trust them."))
                .with_detail(serde_json::json!({ "reason": "new-owner" })));
        }
        // (what a record says of an optional file may have changed since: one it no longer names is not installed)
        let n = record.file_of(sha256).ok_or_else(|| Error::new(ErrorCode::Conflict,
            format!("kiln.nexus says something else of the file with {name} now, so Kiln didn't install it. Try again in a moment.")))?;
        let refs = match self.held(&record, n) {
            Some(held) => held,
            None => self.bring(ctx, name, &record, n, progress)?,
        };
        // (also of what was here: the player has said yes to this owner, or was not asked)
        record_file(ctx.dirs, &refs, &record, n, owner.as_deref(), How::Install)?;
        self.read_again();
        Ok(refs)
    }

    fn check_again(&self, ready: &Ready) -> Result<()> {
        let names = ready.mods.iter().map(|m| m.name.as_str()).collect::<Vec<_>>().join(", ");
        let waits = || Error::new(ErrorCode::Network, format!("Couldn't check {names} on kiln.nexus, so the update waits."));
        // offline, the last list that passed stands, however old it is
        let feed = self.checked().ok().or_else(|| self.kept()).ok_or_else(waits)?;
        let gone = || Error::new(ErrorCode::Refused, format!("Nothing changed: kiln.nexus no longer offers the new version of {names}."));
        let harmful = || Error::new(ErrorCode::Refused, format!("Nothing changed: kiln.nexus says the new file of {names} may be harmful."));
        for v in &ready.from_site {
            match feed.revoked(&v.project, &v.version_id).map_err(|_| waits())?.map(|r| r.why()) {
                Some(RevokedWhy::Harmful) => return Err(harmful()),
                Some(RevokedWhy::Withdrawn) if v.named => {}
                Some(_) => return Err(gone()),
                None => {}
            }
            let listed = feed.project(&v.project).map_err(|_| waits())?.ok_or_else(gone)?;
            if listed.o != v.owner {
                return Err(Error::new(ErrorCode::Conflict, format!("Nothing changed: the new version of {names} comes from someone else now. Check for updates again.")));
            }
        }
        // (a needed mod may have come out of the Library)
        match ready.mods.iter().find_map(|m| self.pulled(&feed, &m.to)) {
            Some(Pulled::Harmful) => Err(harmful()),
            Some(Pulled::Removed) => Err(gone()),
            None => Ok(()),
        }
    }

    fn switched(&self, ready: &Ready) {
        self.installed.borrow_mut().extend(ready.from_site.iter().map(|v| v.version_id.clone()));
        // one choice counts for all mods of a download: a part that is new in it follows the ones that were there
        let dirs = self.client.dirs;
        let (ledger, choices) = (self.ledger(), choice::load(dirs).choices);
        for v in &ready.from_site {
            let (had, new): (Vec<_>, Vec<_>) = ready.mods.iter().filter(|m| ledger.of(&m.to).is_some_and(|c| c.is(&v.version_id))).partition(|m| m.from.is_some());
            // (an optional file that is added later: the mods of the version that are there)
            let there: Vec<(ModKind, String)> = if had.is_empty() {
                ledger.entries.iter().filter(|c| c.project == v.project && c.is(&v.version_id)).map(|c| (c.library_ref.kind, c.library_ref.id.clone()))
                    .filter(|(kind, id)| !new.iter().any(|m| m.kind == *kind && m.id == *id)).collect()
            } else {
                had.iter().map(|m| (m.kind, m.id.clone())).collect()
            };
            let mut said = there.iter().map(|(kind, id)| choices.of(*kind, id));
            if let Some(first) = said.next().filter(|c| *c != Choice::Ask)
                && said.all(|c| c == first)
                && !new.is_empty()
            {
                let new: Vec<(ModKind, String)> = new.into_iter().map(|m| (m.kind, m.id.clone())).collect();
                let _ = choice::set_mods(dirs, &new, first);
            }
        }
    }
}

impl Site<'_> {
    /// What the Library holds of the file `n` of this version: all its mods, or None. (A version may bring the very file
    /// an earlier one had.)
    pub(in crate::crucible::catalog) fn held(&self, record: &Record, n: usize) -> Option<Vec<LibraryRef>> {
        let (mods, sha256) = (record.mods_in(n), &record.files[n].sha256);
        let held: Vec<LibraryRef> = self.ledger().all()
            .filter(|c| c.how != How::Pack && c.project == record.project && (c.is(&record.id) || c.sha256 == *sha256))
            .filter(|c| in_library(self.client.dirs, &c.library_ref))
            .map(|c| c.library_ref.clone())
            .filter(|r| mods.iter().any(|(k, m)| mod_kind(k) == Some(r.kind) && r.id.eq_ignore_ascii_case(m)))
            .collect();
        mods.iter().all(|(k, m)| held.iter().any(|r| mod_kind(k) == Some(r.kind) && r.id.eq_ignore_ascii_case(m))).then_some(held)
    }

    /// Whether the Library holds all of this file of the version, so nothing of it is downloaded.
    pub(in crate::crucible::catalog) fn holds(&self, version_id: &str, sha256: &str) -> bool {
        self.client.kept_record(version_id).is_some_and(|record| record.file_of(sha256).is_some_and(|n| self.held(&record, n).is_some()))
    }

    /// The download of the file `n` of `record`, checked and imported. -> its mods.
    fn bring(&self, ctx: &Ctx, name: &str, record: &Record, n: usize, progress: &mut dyn Progress) -> Result<Vec<LibraryRef>> {
        let file = self.client.download_locked(record, n, progress)?;
        progress.stage("import");
        crate::quick::preflight_import_path(&file)?;
        // a bare file says no name, version or id of its own; one of several mods takes none from the record, and every mod
        // of an optional file states its id
        let hints = if n > 0 {
            ImportHints { version: Some(record.version.clone()).filter(|_| record.mods_in(n).len() == 1), ..Default::default() }
        } else if record.parts.is_none() {
            let unnamed_id = Some(record.mod_id.clone()).filter(|id| crate::manifest::is_mod_id(id));
            ImportHints { title: Some(name.to_string()), version: Some(record.version.clone()), unnamed_id, ..Default::default() }
        } else {
            ImportHints::default()
        };
        let report = crate::library::with_import_hints(hints, || crate::library::import_download(ctx.dirs, &file, progress))?;
        let skipped = report.skipped.first().map(|s| format!(" {}", s.reason)).unwrap_or_default();
        let mut refs: Vec<LibraryRef> = Vec::new();
        for r in report.imported.iter().chain(&report.existing) {
            // (a mod that is in the archive twice is one entry)
            if !refs.contains(r) {
                refs.push(r.clone());
            }
        }
        let found: Vec<(ModKind, &str)> = refs.iter().map(|r| (r.kind, r.id.as_str())).collect();
        // (what the import left out besides them, an engine's loader for one, is none of the mods: the site's check says so too)
        if !record.holds_exactly(n, &found) {
            // nothing of it stays: with the site's id for a file that states none, it would look like this mod
            for r in &report.imported {
                let _ = crate::library::remove(ctx.dirs, r, false);
            }
            return Err(Error::new(ErrorCode::Refused,
                format!("The file of {name} from kiln.nexus doesn't hold exactly the mods the site says, so Kiln didn't install it.{skipped}")));
        }
        let _ = std::fs::remove_file(&file);
        if let Some(folder) = file.parent() {
            let _ = std::fs::remove_dir(folder);
        }
        Ok(refs)
    }
}

/// A project's page, from what an install wrote down.
pub(super) fn page_of(copy: &Installed) -> Option<String> {
    copy.slug.as_deref().map(page)
}
