//! The steps of an update only the site can answer: the signed record of each new version, the mods that come and go
//! with a download, the download itself, and one more question right before it goes into a profile.

use super::Site;
use super::check::{kind_of, page};
use super::ledger::{How, Installed, Ledger};
use crate::crucible::catalog::{Check, Failure, Record, RecordDep, Want};
use crate::library::{ImportHints, LibraryRef};
use crate::manifest::{ModKind, Side};
use crate::paths::DataDirs;
use crate::profile::{Profile, ProfileMod};
use crate::semver::VersionRange;
use crate::task::Progress;
use crate::updates::apply::{
    Addition, Blocked, Ctx, Group, LeavingMod, Plan, PlanMod, Ready, SiteLocal, SiteRelease, SiteSteps, Source, Wanted, Why,
    change_notes, in_library, name_of, newer, shown, version_of,
};
use crate::updates::choice::{self, Choice};
use crate::updates::github_select::Declared;
use crate::updates::receipt::{self, SourceReceipt};
use crate::updates::{ModUpdateStatus, Provider, UpdateState};
use crate::{Error, ErrorCode, Result};
use std::collections::BTreeSet;

/// The most mods one update brings along.
const MAX_NEEDED: usize = 32;

/// Writes down that these Library entries are what a record's download holds: the launcher's updates and installs, and
/// packs ([`How::Pack`]), call it. `owner`: the project's owner mark, from the feed.
pub fn record_install(dirs: &DataDirs, refs: &[LibraryRef], record: &Record, owner: Option<&str>, how: How) -> Result<()> {
    let mods: Vec<(ModKind, String)> = record.mods().into_iter().filter_map(|(k, m)| Some((kind_of(k)?, m.to_string()))).collect();
    Ledger::change(dirs, |ledger| {
        for r in refs {
            ledger.put(Installed {
                library_ref: r.clone(),
                project: record.project.clone(),
                version_id: Some(record.id.clone()),
                version: Some(record.version.clone()),
                owner: owner.map(str::to_string),
                sha256: Some(record.primary().sha256.clone()),
                slug: Some(record.slug.clone()),
                mods: mods.clone(),
                how,
            });
        }
    })
}

/// What a record says of one of its mods: its own version (the download's when it has none), side and API range.
struct OfRecord {
    version: String,
    side: Side,
    api: Option<String>,
}

fn side(word: &str) -> Side {
    serde_json::from_value(serde_json::Value::String(word.to_string())).unwrap_or(Side::Both)
}

fn of_record(record: &Record, kind: ModKind, id: &str) -> Option<OfRecord> {
    let is = |k: &str, m: &str| kind_of(k) == Some(kind) && m.eq_ignore_ascii_case(id);
    match &record.parts {
        Some(parts) => parts.iter().find(|p| is(&p.kind, &p.mod_id)).map(|p| OfRecord {
            version: if p.version.is_empty() { record.version.clone() } else { p.version.clone() },
            side: side(&p.side),
            api: p.api.clone(),
        }),
        None => is(&record.kind, &record.mod_id).then(|| OfRecord { version: record.version.clone(), side: side(&record.side), api: record.api.clone() }),
    }
}

fn holds(record: &Record, kind: ModKind, id: &str) -> bool {
    of_record(record, kind, id).is_some()
}

fn declared(of: &OfRecord) -> Option<Declared> {
    of.api.clone().map(|api_version| Declared { side: of.side, api_version })
}

/// The project and version a status of the site's offers.
fn offered(s: &ModUpdateStatus) -> Option<(String, String)> {
    let source = s.source.as_ref().filter(|x| x.provider == Provider::Catalog)?;
    let project = crate::crucible::catalog::project_of_source(&source.destination)?;
    let mv = s.candidate_identity.as_ref()?.release_id.clone()?;
    Some((project.to_string(), mv))
}

/// The project and version a planned or brought mod is from.
fn from(source: &Source) -> Option<(&str, &str)> {
    match source {
        Source::Catalog { project, version_id, .. } => Some((project, version_id)),
        _ => None,
    }
}

fn entry<'a>(profile: &'a Profile, kind: ModKind, id: &str) -> Option<&'a ProfileMod> {
    profile.mods.list(kind).iter().find(|m| m.id.eq_ignore_ascii_case(id))
}

fn ref_of(kind: ModKind, m: &ProfileMod) -> LibraryRef {
    LibraryRef { kind, id: m.id.clone(), version: m.version.clone(), hash: m.hash.clone() }
}

/// The player's answer to a failure to get a version.
fn refused(name: &str, f: &Failure) -> (Why, String) {
    match f {
        Failure::Untrusted(Check::Revoked) | Failure::Gone => (Why::Unavailable, format!("This version of {name} is no longer offered on kiln.nexus.")),
        Failure::UpdateKiln { .. } => (Why::NeedsNewerKiln, format!("kiln.nexus needs a newer Kiln before it can offer {name}. Update Kiln first.")),
        _ => (Why::NotChecked, format!("Couldn't check {name}. Check for updates again.")),
    }
}

impl Site<'_> {
    fn record_of(&self, project: &str, version_id: &str) -> std::result::Result<Record, Failure> {
        self.client.record(&Want { id: version_id, project: Some(project), exact: false })
    }

    /// The owner mark of a project by the last check.
    fn owner(&self, project: &str) -> Option<String> {
        self.client.last_check().ok().and_then(|f| f.project(project).ok().flatten().map(|p| p.o.clone()))
    }

    /// Whether the copy in `r` came from `project`, as Kiln saw. None: nothing says.
    fn same_source(&self, ledger: &Ledger, receipts: &receipt::ReceiptFile, r: &LibraryRef, project: &str) -> Option<bool> {
        match ledger.of(r) {
            Some(copy) if copy.how.saw_the_file() => Some(copy.project == project),
            Some(copy) => (copy.project != project).then_some(false),
            None => receipts.receipt(r).and_then(SourceReceipt::source).map(|_| false),
        }
    }

    /// The mods of the profile that are in the offered download with the status's mod, or were in the one the profile's
    /// copy came from, and the offered download's version.
    fn others(&self, ctx: &Ctx, profile: &Profile, s: &ModUpdateStatus) -> Option<(String, Vec<(ModKind, ProfileMod)>)> {
        let (project, mv) = offered(s)?;
        let record = self.record_of(&project, &mv).ok()?;
        let ledger = Ledger::read(ctx.dirs);
        let asked = &s.library_ref;
        let mine = entry(profile, asked.kind, &asked.id).and_then(|m| ledger.of(&ref_of(asked.kind, m))).map(|c| c.mods.clone()).unwrap_or_default();
        let all = record.mods().into_iter().filter_map(|(k, m)| Some((kind_of(k)?, m.to_string()))).map(|m| (m, true))
            .chain(mine.into_iter().map(|m| (m, false)));
        let mut out: Vec<(ModKind, ProfileMod)> = Vec::new();
        for ((kind, id), in_new) in all {
            let Some(have) = entry(profile, kind, &id) else { continue };
            if (kind, &have.id) == (asked.kind, &asked.id) || out.iter().any(|(k, m)| (*k, &m.id) == (kind, &have.id)) {
                continue;
            }
            let copy = ledger.of(&ref_of(kind, have));
            // already that version, or another project's copy of the same mod; one the new version dropped goes only
            // when it came from here
            if copy.is_some_and(|c| c.version_id.as_deref() == Some(&mv) || c.project != project) || (!in_new && copy.is_none()) {
                continue;
            }
            out.push((kind, have.clone()));
        }
        Some((record.version, out))
    }

    /// The mods `record` needs that neither the profile, the plan nor the Library has, from their projects. Err: one that
    /// cannot be had here, with its page when it has one.
    fn needed(&self, ctx: &Ctx, profile: &Profile, record: &Record, by: &str, planned: &[(ModKind, String)])
              -> std::result::Result<Vec<Addition>, (String, Option<String>)> {
        let library = crate::library::list(ctx.dirs, None).unwrap_or_default();
        let mut out: Vec<Addition> = Vec::new();
        let mut queue: Vec<(RecordDep, String)> = record.deps.iter().map(|d| (d.clone(), by.to_string())).collect();
        while let Some((dep, needed_by)) = queue.pop() {
            if dep.kind_of != "required" {
                continue;
            }
            let shown_as = shown(dep.name.as_deref().unwrap_or(&dep.mod_id));
            let manual = || (format!("{needed_by} needs {shown_as}, which Kiln can't get from kiln.nexus. Get it on its page first."), dep.url.clone());
            let Some(kind) = kind_of(&dep.kind) else { return Err(manual()) };
            let has = |k: ModKind, m: &str| k == kind && m.eq_ignore_ascii_case(&dep.mod_id);
            if entry(profile, kind, &dep.mod_id).is_some() || planned.iter().any(|(k, m)| has(*k, m)) || out.iter().any(|a| has(a.kind, &a.id)) {
                continue;
            }
            let fits = |version: &str| match (VersionRange::try_parse(&dep.range), version_of(version)) {
                (Ok(range), Some(v)) => range.satisfies(&v),
                _ => true,
            };
            // the download brings the Library's along
            if library.iter().any(|e| e.kind == kind && e.id.eq_ignore_ascii_case(&dep.mod_id) && e.versions.iter().any(|v| fits(&v.version))) {
                continue;
            }
            let Some(project) = dep.project.as_deref() else { return Err(manual()) };
            let newest = self.client.last_check().ok().and_then(|f| {
                let entry = f.newest(project).ok()??;
                let beta = f.project(project).ok()??.release.as_ref().is_none_or(|r| r.mv != entry.mv);
                Some((entry.mv.clone(), beta, f.generated / 1000))
            });
            let Some((mv, beta, signed)) = newest else { return Err(manual()) };
            let Ok(found) = self.record_of(project, &mv) else { return Err(manual()) };
            let Some(of) = of_record(&found, kind, &dep.mod_id).filter(|of| fits(&of.version)) else { return Err(manual()) };
            if out.len() >= MAX_NEEDED {
                return Err(manual());
            }
            let name = shown(dep.name.as_deref().unwrap_or(&dep.mod_id));
            queue.extend(found.deps.iter().map(|d| (d.clone(), name.clone())));
            out.push(Addition {
                kind,
                id: dep.mod_id.clone(),
                name,
                version: of.version.clone(),
                source: Source::Catalog {
                    project: project.to_string(),
                    version_id: mv,
                    version: of.version,
                    sha256: found.primary().sha256.clone(),
                    size: found.primary().size,
                    beta,
                    signed,
                    same_source: None,
                    owner_changed: None,
                },
                needed_by: Some(needed_by),
            });
        }
        Ok(out)
    }

    /// What comes and goes with one group. Err: why the group cannot go.
    fn arrange(&self, ctx: &Ctx, profile: &Profile, group: &mut Group) -> std::result::Result<(), (Why, String, Option<String>)> {
        let versions: BTreeSet<(String, String)> =
            group.mods.iter().filter_map(|m| from(&m.source)).map(|(p, v)| (p.to_string(), v.to_string())).collect();
        if versions.is_empty() {
            return Ok(());
        }
        let ledger = Ledger::read(ctx.dirs);
        let choices = choice::load(ctx.dirs).choices;
        let mut leaves: Vec<LeavingMod> = Vec::new();
        for (project, mv) in versions {
            let name = group.mods.iter().find(|m| from(&m.source).is_some_and(|(_, v)| v == mv)).map(|m| m.name.clone()).unwrap_or_default();
            let record = self.record_of(&project, &mv).map_err(|f| {
                let (why, message) = refused(&name, &f);
                (why, message, None)
            })?;
            let of_this = |m: &PlanMod| from(&m.source).is_some_and(|(_, v)| v == mv);
            // the download it replaces, as Kiln saw it: what was in it then
            let before: Vec<(ModKind, String)> = group.mods.iter().filter(|m| of_this(m))
                .filter_map(|m| ledger.of(&m.from)).flat_map(|c| c.mods.iter().cloned()).collect();
            // a mod the new version no longer has leaves
            for m in group.mods.iter().filter(|m| of_this(m) && !holds(&record, m.kind, &m.id)) {
                let enabled = entry(profile, m.kind, &m.id).is_some_and(|x| x.enabled);
                leaves.push(LeavingMod { kind: m.kind, id: m.id.clone(), name: m.name.clone(), from: m.from.clone(), enabled });
            }
            // a new part comes along; one the player took out of the profile before stays out
            let source = group.mods.iter().find(|m| of_this(m)).map(|m| m.source.clone());
            for (kind_word, id) in record.mods() {
                let Some(kind) = kind_of(kind_word) else {
                    return Err((Why::NeedsNewerKiln, format!("{name} holds a kind of mod this Kiln doesn't know. Update Kiln first."), None));
                };
                let listed = |list: &[(ModKind, String)]| list.iter().any(|(k, m)| *k == kind && m.eq_ignore_ascii_case(id));
                if entry(profile, kind, id).is_some() || before.is_empty() || listed(&before) {
                    continue;
                }
                let (Some(of), Some(Source::Catalog { project, version_id, sha256, size, beta, signed, .. })) =
                    (of_record(&record, kind, id), &source)
                else {
                    continue;
                };
                group.brings.push(Addition {
                    kind,
                    id: id.to_string(),
                    name: id.to_string(),
                    version: of.version.clone(),
                    source: Source::Catalog { project: project.clone(), version_id: version_id.clone(), version: of.version, sha256: sha256.clone(),
                        size: *size, beta: *beta, signed: *signed, same_source: None, owner_changed: None },
                    needed_by: None,
                });
            }
            let planned: Vec<(ModKind, String)> = group.mods.iter().map(|m| (m.kind, m.id.clone()))
                .chain(group.brings.iter().map(|a| (a.kind, a.id.clone())))
                .collect();
            let needed = self.needed(ctx, profile, &record, &name, &planned).map_err(|(message, url)| (Why::Unavailable, message, url))?;
            group.brings.extend(needed);
        }
        // a part that leaves and was not asked about itself: the player's "stay" holds for it too
        if let Some(stays) = leaves.iter().find(|l| choices.of(l.kind, &l.id) == Choice::Stay) {
            return Err((Why::Stays, format!("{} stays on the version you have, as you chose, and the new version no longer has it.", stays.name), None));
        }
        group.mods.retain(|m| !leaves.iter().any(|l| l.kind == m.kind && l.id == m.id));
        group.leaves = leaves;
        Ok(())
    }
}

/// The mods of one download are one group, whatever their kinds.
fn one_group_each(groups: &mut Vec<Group>) {
    let versions = |g: &Group| g.mods.iter().filter_map(|m| from(&m.source).map(|(_, v)| v.to_string())).collect::<BTreeSet<_>>();
    let mut i = 0;
    while i < groups.len() {
        let mine = versions(&groups[i]);
        match (i + 1..groups.len()).find(|&j| !versions(&groups[j]).is_disjoint(&mine)) {
            Some(j) => {
                let other = groups.remove(j);
                groups[i].mods.extend(other.mods);
            }
            None => i += 1,
        }
    }
}

fn blocked_as(m: &PlanMod, why: Why, message: &str, page_url: Option<String>) -> Blocked {
    Blocked { kind: m.kind, id: m.id.clone(), name: m.name.clone(), version: Some(m.version.clone()), why, message: message.to_string(), api: None,
        page_url: page_url.or_else(|| m.page_url.clone()) }
}

impl SiteSteps for Site<'_> {
    fn siblings(&self, ctx: &Ctx, profile: &Profile, wanted: &[Wanted]) -> Vec<Wanted> {
        let key = |w: &Wanted| (w.status.library_ref.kind, w.status.library_ref.id.clone());
        let mut have: Vec<(ModKind, String)> = wanted.iter().map(key).collect();
        let mut out = Vec::new();
        for w in wanted {
            let r = &w.status.library_ref;
            match w.status.state {
                UpdateState::Available | UpdateState::NewUpload => {}
                // the Library has the newer download already, this profile an older one
                UpdateState::Current if entry(profile, r.kind, &r.id).is_some_and(|m| newer(&r.version, &m.version)) => {}
                _ => continue,
            }
            let Some((version, others)) = self.others(ctx, profile, &w.status) else { continue };
            for (kind, m) in others {
                if have.contains(&(kind, m.id.clone())) {
                    continue;
                }
                have.push((kind, m.id.clone()));
                let mut status = w.status.clone();
                status.library_ref = ref_of(kind, &m);
                status.installed_version = m.version.clone();
                status.name = name_of(ctx.dirs, &status.library_ref);
                // (the planner takes a `current` status only for the copy the Library has newer itself)
                if status.state == UpdateState::Current {
                    status.state = UpdateState::Available;
                    status.candidate_version = Some(version.clone());
                }
                out.push(Wanted { status, confirmed: w.confirmed });
            }
        }
        out
    }

    fn local(&self, ctx: &Ctx, s: &ModUpdateStatus) -> std::result::Result<SiteLocal, (Why, String)> {
        let _ = ctx;
        let gone = || (Why::Unavailable, format!("This version of {} is no longer offered on kiln.nexus.", s.name));
        let (project, mv) = offered(s).ok_or_else(|| (Why::NotChecked, format!("Couldn't check {}. Check for updates again.", s.name)))?;
        let feed = self.client.kept_feed();
        if self.client.known_revoked().iter().any(|r| r.mv == mv) {
            return Err(gone());
        }
        let r = &s.library_ref;
        // the part's own needs when its record is here, else what the list says of the download
        let declared = match self.client.kept_record(&mv) {
            Some(record) => of_record(&record, r.kind, &r.id).as_ref().and_then(declared),
            None => feed.as_ref().and_then(|f| f.newest(&project).ok().flatten()).filter(|e| e.mv == mv)
                .and_then(|e| e.api.clone()).map(|api_version| Declared { side: Side::Both, api_version }),
        };
        Ok(SiteLocal { declared })
    }

    fn release(&self, ctx: &Ctx, s: &ModUpdateStatus, from: &LibraryRef) -> std::result::Result<SiteRelease, (Why, String)> {
        let unchecked = || (Why::NotChecked, format!("Couldn't check {}. Check for updates again.", s.name));
        let (project, mv) = offered(s).ok_or_else(unchecked)?;
        let record = self.record_of(&project, &mv).map_err(|f| refused(&s.name, &f))?;
        let feed = self.client.last_check().map_err(|f| refused(&s.name, &f))?;
        let listed = feed.project(&project).map_err(|f| refused(&s.name, &f))?.ok_or_else(unchecked)?;
        let r = &s.library_ref;
        let ledger = Ledger::read(ctx.dirs);
        let receipts = receipt::load(ctx.dirs).map_err(|_| unchecked())?;
        // a mod the new version no longer has is planned all the same, and taken out when the plan is put together
        let of = of_record(&record, r.kind, &r.id);
        // whose the copy is that the profile has, not the one the Library may hold already
        let had = ledger.of(from).and_then(|c| c.owner.clone());
        let source = Source::Catalog {
            project: project.clone(),
            version_id: mv.clone(),
            version: of.as_ref().map_or_else(|| record.version.clone(), |of| of.version.clone()),
            sha256: record.primary().sha256.clone(),
            size: record.primary().size,
            beta: listed.release.as_ref().is_none_or(|e| e.mv != mv),
            signed: feed.generated / 1000,
            same_source: self.same_source(&ledger, &receipts, from, &project),
            owner_changed: had.map(|had| had != listed.o),
        };
        Ok(SiteRelease {
            source,
            published: Some(crate::util::rfc3339(record.published / 1000)),
            // for showing only: without them the update is offered all the same
            notes: self.client.version(&mv).ok().and_then(|v| change_notes(&v.changelog)),
            size: Some(record.primary().size),
            declared: of.as_ref().and_then(declared),
        })
    }

    fn complete(&self, ctx: &Ctx, profile: &Profile, plan: &mut Plan) -> Result<()> {
        one_group_each(&mut plan.groups);
        // the downloads in the plan, to tie a mod that has no update to the mods that have one
        let records: Vec<Record> = plan.groups.iter().flat_map(|g| &g.mods).filter_map(|m| from(&m.source))
            .collect::<BTreeSet<_>>().into_iter().filter_map(|(p, v)| self.record_of(p, v).ok()).collect();
        let mut groups = Vec::new();
        for mut group in std::mem::take(&mut plan.groups) {
            // one mod of a download that cannot go keeps all of it (a mod with nothing newer is no such one)
            let stops = plan.blocked.iter().find(|b| {
                b.why != Why::NotNewer
                    && records.iter().any(|record| holds(record, b.kind, &b.id) && group.mods.iter().any(|m| from(&m.source).is_some_and(|(_, v)| v == record.id)))
            }).map(|b| (b.why, b.message.clone(), b.page_url.clone()));
            let arranged = match stops {
                Some(why) => Err(why),
                None => self.arrange(ctx, profile, &mut group),
            };
            match arranged {
                Ok(()) => groups.push(group),
                Err((why, message, page_url)) => plan.blocked.extend(group.mods.iter().map(|m| blocked_as(m, why, &message, page_url.clone()))),
            }
        }
        plan.groups = groups;
        Ok(())
    }

    fn fetch(&self, ctx: &Ctx, _: ModKind, _: &str, name: &str, source: &Source, progress: &mut dyn Progress) -> Result<Vec<LibraryRef>> {
        let Some((project, mv)) = from(source) else { return Err(Error::invalid("not a version of the site")) };
        // asked about again: what was planned may have been taken back since
        let record = self.record_of(project, mv)?;
        // what the Library holds of exactly this version
        let ledger = Ledger::read(ctx.dirs);
        let held: Vec<LibraryRef> = ledger.entries.iter()
            .filter(|c| c.how == How::Install && c.version_id.as_deref() == Some(mv) && in_library(ctx.dirs, &c.library_ref))
            .map(|c| c.library_ref.clone())
            .collect();
        if record.mods().iter().all(|(k, m)| held.iter().any(|r| kind_of(k) == Some(r.kind) && r.id.eq_ignore_ascii_case(m))) {
            return Ok(held);
        }
        let file = self.client.download_locked(&record, 0, progress)?;
        progress.stage("import");
        crate::quick::validate_import_path(&file)?;
        // a bare file says no name or version of its own; one of several mods takes none from the record
        let hints = if record.parts.is_none() {
            ImportHints { title: Some(name.to_string()), version: Some(record.version.clone()), ..Default::default() }
        } else {
            ImportHints::default()
        };
        let report = crate::library::with_import_hints(hints, || crate::library::import(ctx.dirs, std::slice::from_ref(&file), progress))?;
        let skipped = report.skipped.first().map(|s| format!(" {}", s.reason)).unwrap_or_default();
        let refs: Vec<LibraryRef> = report.imported.into_iter().chain(report.existing).collect();
        let found: Vec<(ModKind, &str)> = refs.iter().map(|r| (r.kind, r.id.as_str())).collect();
        if !record.holds_exactly(&found) {
            return Err(Error::new(ErrorCode::Refused,
                format!("The file of {name} from kiln.nexus doesn't hold exactly the mods the site says, so Kiln didn't install it.{skipped}")));
        }
        record_install(ctx.dirs, &refs, &record, self.owner(project).as_deref(), How::Install)?;
        let _ = std::fs::remove_file(&file);
        if let Some(folder) = file.parent() {
            let _ = std::fs::remove_dir(folder);
        }
        Ok(refs)
    }

    fn check_again(&self, _: &Ctx, ready: &Ready) -> Result<()> {
        let names = ready.mods.iter().map(|m| m.name.as_str()).collect::<Vec<_>>().join(", ");
        for v in &ready.from_site {
            let pulled = match self.record_of(&v.project, &v.version_id) {
                Ok(_) => false,
                Err(Failure::Untrusted(Check::Revoked) | Failure::Gone) => true,
                // the site can't be asked: what an earlier check saw stands
                Err(_) => self.client.known_revoked().iter().any(|r| r.mv == v.version_id),
            };
            if pulled {
                return Err(Error::new(ErrorCode::Refused,
                    format!("kiln.nexus took back this version after it was downloaded, so {names} didn't change.")));
            }
        }
        Ok(())
    }

    fn switched(&self, _: &Ctx, ready: &Ready) {
        self.installed.borrow_mut().extend(ready.from_site.iter().map(|v| v.version_id.clone()));
    }
}

/// A project's page, from what an install wrote down.
pub(super) fn page_of(copy: &Installed) -> Option<String> {
    copy.slug.as_deref().map(page)
}
