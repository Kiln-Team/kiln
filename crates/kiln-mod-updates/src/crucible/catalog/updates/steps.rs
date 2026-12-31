//! The steps of an update only the site can answer: the signed record of each new version, the mods that come and go
//! with a download, the download itself, and one more look right before it goes into a profile.

use super::Site;
use super::check::page;
use super::ledger::{How, Installed, Ledger};
use super::notes::Pulled;
use crate::crucible::catalog::{Check, Failure, Record, RecordDep, RevokedWhy, Want, mod_kind, project_of_source};
use crate::library::{ImportHints, LibraryRef};
use crate::manifest::{ModKind, Side};
use crate::paths::DataDirs;
use crate::profile::{Profile, ProfileMod};
use crate::semver::VersionRange;
use crate::task::Progress;
use crate::updates::apply::server::server_of;
use crate::updates::apply::{
    Addition, Blocked, Ctx, Group, LeavingMod, Plan, PlanMod, Ready, Refused, SiteRelease, SiteSteps, SiteVersion, Source, Wanted, Why, change_notes,
    in_library, name_of, newer, shown, version_of,
};
use crate::updates::choice::{self, Choice};
use crate::updates::github_select::Declared;
use crate::updates::receipt::SourceReceipt;
use crate::updates::{ModUpdateStatus, Provider, UpdateState};
use crate::{Error, ErrorCode, Result};
use std::collections::BTreeSet;

/// The most mods one update brings along.
const MAX_NEEDED: usize = 32;

/// Writes down that these Library entries are what a record's download holds: the launcher's updates and installs, and
/// packs ([`How::Pack`]), call it. `owner`: the project's owner mark, from the feed.
pub fn record_install(dirs: &DataDirs, refs: &[LibraryRef], record: &Record, owner: Option<&str>, how: How) -> Result<()> {
    let mods = mods_of(record);
    Ledger::change(dirs, |ledger| {
        for r in refs {
            ledger.put(Installed {
                library_ref: r.clone(),
                project: record.project.clone(),
                version_id: record.id.clone(),
                also: Vec::new(),
                version: record.version.clone(),
                owner: owner.map(str::to_string),
                sha256: record.primary().sha256.clone(),
                slug: Some(record.slug.clone()),
                mods: mods.clone(),
                how,
            });
        }
    })
}

/// Writes down that these Library entries, already on disk with the exact file of `record`, belong to its project
/// ([`How::Hash`]). Clears any open matching question for them and records the player's yes.
pub(in crate::crucible::catalog) fn record_take_over(dirs: &DataDirs, refs: &[LibraryRef], record: &Record, owner: Option<&str>) -> Result<()> {
    if refs.is_empty() {
        return Ok(());
    }
    let mods = mods_of(record);
    Ledger::change(dirs, |ledger| {
        for r in refs {
            let key = choice::key(r.kind, &r.id);
            ledger.questions.remove(&key);
            ledger.answers.insert(key, super::ledger::Answer { project: record.project.clone(), yes: true, owner: owner.map(str::to_string) });
            ledger.put(Installed {
                library_ref: r.clone(),
                project: record.project.clone(),
                version_id: record.id.clone(),
                also: Vec::new(),
                version: record.version.clone(),
                owner: owner.map(str::to_string),
                sha256: record.primary().sha256.clone(),
                slug: Some(record.slug.clone()),
                mods: mods.clone(),
                how: How::Hash,
            });
        }
    })
}

/// The mods a record's file holds, without the ones of a kind this Kiln does not know.
pub(in crate::crucible::catalog) fn mods_of(record: &Record) -> Vec<(ModKind, String)> {
    record.mods().into_iter().filter_map(|(k, m)| Some((mod_kind(k)?, m.to_string()))).collect()
}

/// What a record says of one of its mods: its own version (the download's when it has none), side and API range.
pub(in crate::crucible::catalog) struct OfRecord {
    pub version: String,
    pub side: Side,
    pub api: Option<String>,
}

pub(in crate::crucible::catalog) fn side(word: &str) -> Side {
    serde_json::from_value(serde_json::Value::String(word.to_string())).unwrap_or(Side::Both)
}

pub(in crate::crucible::catalog) fn of_record(record: &Record, kind: ModKind, id: &str) -> Option<OfRecord> {
    let is = |k: &str, m: &str| mod_kind(k) == Some(kind) && m.eq_ignore_ascii_case(id);
    match &record.parts {
        Some(parts) => parts.iter().find(|p| is(&p.kind, &p.mod_id)).map(|p| OfRecord {
            version: if p.version.is_empty() { record.version.clone() } else { p.version.clone() },
            side: side(&p.side),
            api: p.api.clone(),
        }),
        None => is(&record.kind, &record.mod_id).then(|| OfRecord { version: record.version.clone(), side: side(&record.side), api: record.api.clone() }),
    }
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
fn fits(range: &str, version: &str) -> bool {
    match (VersionRange::try_parse(range), version_of(version)) {
        (Ok(range), Some(v)) => range.satisfies(&v),
        _ => true,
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
    /// download, and what was in the one `asked` came in.
    fn others(&self, profile: &Profile, asked: &LibraryRef, project: &str, mv: &str) -> Vec<LibraryRef> {
        let Ok(record) = self.record_of(project, mv) else { return Vec::new() };
        let ledger = self.ledger();
        let had = ledger.of(asked).filter(|c| c.project == project).map(|c| c.mods.clone()).unwrap_or_default();
        let mut out: Vec<LibraryRef> = Vec::new();
        for (kind, id) in mods_of(&record).into_iter().chain(had) {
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

    /// The mods `record` needs that neither the profile nor the plan has: the Library's when it has one that fits, else
    /// the ones their projects offer. Err: one that cannot be had here, or one that cannot stay beside it.
    pub(in crate::crucible::catalog) fn needed(&self, profile: &Profile, record: &Record, by: &str, planned: &[(ModKind, String)]) -> std::result::Result<Vec<Addition>, Stopped> {
        let feed = self.checked().map_err(|f| { let (why, message) = refused(by, &f); (why, message, None) })?;
        let library = crate::library::list(self.client.dirs, None).unwrap_or_default();
        let mut out: Vec<Addition> = Vec::new();
        let mut queue: Vec<(RecordDep, String)> = record.deps.iter().map(|d| (d.clone(), by.to_string())).collect();
        while let Some((dep, needed_by)) = queue.pop() {
            let name = shown(dep.name.as_deref().unwrap_or(&dep.mod_id));
            let kind = mod_kind(&dep.kind);
            let have = kind.and_then(|k| entry(profile, k, &dep.mod_id));
            if dep.kind_of == "incompatible" {
                // (a mod that changes with this update is judged when its new version is here)
                if let Some(have) = have.filter(|m| m.enabled && fits(&dep.range, &m.version) && !kind.is_some_and(|k| lists(planned, k, &m.id))) {
                    return Err((Why::Unavailable, format!("{needed_by} doesn't work together with {name} {}. Switch {name} off or remove it first.", have.version), None));
                }
                continue;
            }
            if dep.kind_of != "required" || have.is_some() || dep.nothing_to_get() {
                continue;
            }
            let manual = || {
                let how = if dep.url.is_some() { "Get it on its page first." } else { "Add it yourself first." };
                (Why::Unavailable, format!("{needed_by} needs {name}, which Kiln can't get from kiln.nexus. {how}"), dep.url.clone())
            };
            let Some(kind) = kind else { return Err(manual()) };
            if lists(planned, kind, &dep.mod_id) || out.iter().any(|a| a.kind == kind && a.id.eq_ignore_ascii_case(&dep.mod_id)) {
                continue;
            }
            if out.len() >= MAX_NEEDED {
                return Err(manual());
            }
            let held = library.iter().filter(|e| e.kind == kind && e.id.eq_ignore_ascii_case(&dep.mod_id)).flat_map(|e| e.versions.iter().map(move |v| (e, v)))
                .filter(|(_, v)| fits(&dep.range, &v.version))
                .map(|(e, v)| LibraryRef { kind, id: e.id.clone(), version: v.version.clone(), hash: v.hash.clone() })
                .filter(|r| in_library(self.client.dirs, r) && !self.taken_back(r))
                .max_by(|a, b| crate::bundle::compare_versions(&a.version, &b.version));
            if let Some(r) = held {
                // (what it needs itself may not be there any more)
                let known = self.ledger().of(&r).and_then(|c| self.client.kept_record(&c.version_id).or_else(|| self.record_of(&c.project, &c.version_id).ok()));
                queue.extend(known.iter().flat_map(|found| &found.deps).map(|d| (d.clone(), name.clone())));
                out.push(Addition { kind, id: r.id, name, version: r.version, source: Source::Library { hash: r.hash }, needed_by: Some(needed_by) });
                continue;
            }
            let project = dep.project.as_deref().ok_or_else(manual)?;
            let failed = |f: Failure| match f {
                Failure::NotFound | Failure::Gone | Failure::Untrusted(Check::Revoked) => manual(),
                f => { let (why, message) = refused(&name, &f); (why, message, None) }
            };
            let (Some(listed), Some(newest)) = (feed.project(project).map_err(failed)?, feed.newest(project).map_err(failed)?) else { return Err(manual()) };
            let found = self.record_of(project, &newest.mv).map_err(failed)?;
            let of = of_record(&found, kind, &dep.mod_id).filter(|of| fits(&dep.range, &of.version)).ok_or_else(manual)?;
            queue.extend(found.deps.iter().map(|d| (d.clone(), name.clone())));
            out.push(Addition {
                kind,
                id: dep.mod_id.clone(),
                name,
                version: of.version.clone(),
                source: Source::Catalog {
                    project: project.to_string(),
                    version_id: newest.mv.clone(),
                    version: of.version,
                    sha256: found.primary().sha256.clone(),
                    size: found.primary().size,
                    beta: found.channel != "release" || listed.release.as_ref().is_none_or(|r| r.mv != newest.mv),
                    same_source: None,
                    owner: listed.o.clone(),
                    owner_changed: None,
                    named: false,
                },
                needed_by: Some(needed_by),
            });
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

    /// What comes and goes with one group. Err: why the group cannot go.
    fn arrange(&self, profile: &Profile, group: &mut Group) -> std::result::Result<(), Stopped> {
        for (project, mv) in versions_of(group) {
            let of_this = |m: &&PlanMod| from(&m.source).is_some_and(|(_, v)| v == mv);
            let Some(first) = group.mods.iter().find(of_this).cloned() else { continue };
            let name = first.name;
            let record = self.record_of(&project, &mv).map_err(|f| { let (why, message) = refused(&name, &f); (why, message, None) })?;
            if record.mods().iter().any(|(word, _)| mod_kind(word).is_none()) {
                return Err((Why::NeedsNewerKiln, format!("{name} holds a kind of mod this Kiln doesn't know. Update Kiln first."), None));
            }
            let before = self.came_in(&group.mods.iter().filter(of_this).map(|m| &m.from).collect::<Vec<_>>(), &project);
            // a mod the new version no longer has leaves
            let gone: Vec<LeavingMod> = group.mods.iter().filter(|m| of_this(m) && of_record(&record, m.kind, &m.id).is_none())
                .map(|m| LeavingMod { kind: m.kind, id: m.id.clone(), name: m.name.clone(), from: m.from.clone(),
                    enabled: entry(profile, m.kind, &m.id).is_some_and(|x| x.enabled) })
                .collect();
            group.mods.retain(|m| !gone.iter().any(|l| l.kind == m.kind && l.id == m.id));
            group.leaves.extend(gone);
            if !group.mods.iter().any(|m| of_this(&m)) {
                return Err((Why::NotNewer, format!("The new version no longer has {name}. What you have stays."), None));
            }
            // a new part comes along; one the player took out of the profile before stays out
            for (kind, id) in mods_of(&record) {
                if entry(profile, kind, &id).is_some() || before.is_empty() || lists(&before, kind, &id) {
                    continue;
                }
                let Some(of) = of_record(&record, kind, &id) else { continue };
                // (a server takes no part only the game runs)
                if of.side == Side::Client && server_of(&profile.id).is_some() {
                    continue;
                }
                let mut source = first.source.clone();
                if let Source::Catalog { version, same_source, owner_changed, .. } = &mut source {
                    (*version, *same_source, *owner_changed) = (of.version.clone(), None, None);
                }
                group.brings.push(Addition { kind, name: id.clone(), id, version: of.version, source, needed_by: None });
            }
            let planned: Vec<(ModKind, String)> = group.mods.iter().map(|m| (m.kind, m.id.clone()))
                .chain(group.brings.iter().map(|a| (a.kind, a.id.clone())))
                .chain(group.leaves.iter().map(|l| (l.kind, l.id.clone())))
                .collect();
            let needed = self.needed(profile, &record, &name, &planned)?;
            group.brings.extend(needed);
        }
        Ok(())
    }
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
        self.ledger().entries.iter()
            .find(|c| c.how != How::Pack && c.project == project && c.is(mv) && own(&c.library_ref) && in_library(self.client.dirs, &c.library_ref))
            .map(|c| c.library_ref.clone())
    }

    fn kiln_ranges(&self, s: &ModUpdateStatus) -> Vec<String> {
        let record = offered(s).and_then(|(_, mv)| self.client.kept_record(mv));
        record.map(|r| r.kiln_ranges().map(str::to_string).collect()).unwrap_or_default()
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
        let source = Source::Catalog {
            project: project.to_string(),
            version_id: mv.to_string(),
            version: of.as_ref().map_or_else(|| record.version.clone(), |of| of.version.clone()),
            sha256: record.primary().sha256.clone(),
            size: record.primary().size,
            beta: record.channel != "release" || listed.release.as_ref().is_none_or(|e| e.mv != mv),
            same_source: self.same_source(from, project),
            owner: listed.o.clone(),
            owner_changed: ledger.owner_of(from, project).zip(listed.o.as_deref()).map(|(had, now)| had != now),
            named: false,
        };
        Ok(SiteRelease {
            source,
            published: Some(crate::util::rfc3339(record.published / 1000)),
            // for showing only: without them the update is offered all the same
            notes: if self.unattended { None } else { self.client.version(mv).ok().and_then(|v| change_notes(&v.changelog)) },
            size: Some(record.primary().size),
            declared: of.as_ref().and_then(declared),
        })
    }

    fn complete(&self, profile: &Profile, plan: &mut Plan) {
        one_group_each(&mut plan.groups);
        for mut group in std::mem::take(&mut plan.groups) {
            let asked = group.mods.clone();
            let arranged = match self.held_back(profile, &group, &plan.blocked) {
                Some(why) => Err(why),
                None => self.arrange(profile, &mut group),
            };
            match arranged {
                Ok(()) => plan.groups.push(group),
                Err((why, message, page_url)) => plan.blocked.extend(asked.into_iter().map(|m| Blocked {
                    kind: m.kind, id: m.id, name: m.name, version: Some(m.version), why, message: message.clone(), api: None, needs_kiln: None,
                    page_url: page_url.clone().or(m.page_url),
                })),
            }
        }
    }

    fn fetch(&self, ctx: &Ctx, name: &str, source: &Source, progress: &mut dyn Progress) -> Result<Vec<LibraryRef>> {
        let Source::Catalog { project, version_id, owner, named, .. } = source else { return Err(Error::invalid("not a version of the site")) };
        // asked about again: what was planned may have been taken back since, or have changed hands
        let record = self.record_named(project, version_id, *named)?;
        if self.checked()?.project(project)?.map(|p| &p.o) != Some(owner) {
            return Err(Error::new(ErrorCode::Conflict, format!("{name} comes from someone else now. Update it only if you trust them."))
                .with_detail(serde_json::json!({ "reason": "new-owner" })));
        }
        let refs = match self.held(&record) {
            Some(held) => held,
            None => self.bring(ctx, name, &record, progress)?,
        };
        // (also of what was here: the player has said yes to this owner, or was not asked)
        record_install(ctx.dirs, &refs, &record, owner.as_deref(), How::Install)?;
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
            let mut said = had.iter().map(|m| choices.of(m.kind, &m.id));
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
    /// What the Library holds of exactly this version: all its mods, or None.
    pub(in crate::crucible::catalog) fn held(&self, record: &Record) -> Option<Vec<LibraryRef>> {
        let held: Vec<LibraryRef> = self.ledger().entries.iter()
            .filter(|c| c.how != How::Pack && c.project == record.project && c.is(&record.id) && in_library(self.client.dirs, &c.library_ref))
            .map(|c| c.library_ref.clone())
            .collect();
        record.mods().iter().all(|(k, m)| held.iter().any(|r| mod_kind(k) == Some(r.kind) && r.id.eq_ignore_ascii_case(m))).then_some(held)
    }

    /// The download of `record`, checked and imported. -> its mods.
    fn bring(&self, ctx: &Ctx, name: &str, record: &Record, progress: &mut dyn Progress) -> Result<Vec<LibraryRef>> {
        let file = self.client.download_locked(record, 0, progress)?;
        progress.stage("import");
        crate::quick::preflight_import_path(&file)?;
        // a bare file says no name, version or id of its own; one of several mods takes none from the record
        let hints = if record.parts.is_none() {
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
        if !record.holds_exactly(&found) {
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
