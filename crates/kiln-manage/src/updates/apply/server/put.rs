//! Putting an update in: the new versions downloaded into the Library once, then the way the server takes them. A group
//! goes in whole or not at all; what was staged for a group that fails is canceled again.

use super::back::{self, unit};
use super::host::{files_in, lost, refused};
use super::installed::{self, Here, Installed};
use super::record::{self, Entry, Moved, State};
use super::{fail, reach, settings, trouble, Host, Reach};
use crate::library::{LibraryRef, TempDir};
use crate::manifest::ModKind;
use crate::paths::DataDirs;
use crate::semver::{ApiRequirement, SemVersion};
use crate::server::add::{self, AddOptions};
use crate::server::effects;
use crate::server::instance::{InstanceKind, ServerInstance, ServerRunner};
use crate::server::manage::{self, ModTarget, RemoveOptions, SwitchOptions};
use crate::task::Progress;
use crate::updates::apply::env::{self, Runtime};
use crate::updates::apply::{download, for_an_older_kiln, needs_newer_kiln, planning::canceled, switching, Ctx, Failed, Fetched, LeavingMod, Outcome, Plan,
    Ready, ReadyMod, Switched};
use crate::updates::choice;
use crate::{Error, ErrorCode, Result};
use serde_json::{json, Value};

/// [`crate::updates::apply::fetch`] for a server's plan: the groups downloaded, checked and in the Library, each with
/// what it needs there. Nothing on the server changes.
pub fn fetch(ctx: &Ctx, host: &dyn Host, plan: &Plan, groups: Option<&[String]>, progress: &mut dyn Progress) -> Result<Fetched> {
    let here = installed::read(ctx.dirs, host)?;
    if plan.profile != here.profile.id {
        return Err(Error::invalid("That plan is another server's."));
    }
    let games = here.runtime(ctx.dirs, host);
    let _alone = download::alone(ctx.dirs, progress)?;
    download::drop_old(ctx.dirs);
    let mut out = Fetched::default();
    let mut got = Vec::new();
    for group in plan.groups.iter().filter(|g| groups.is_none_or(|ids| ids.contains(&g.id))) {
        canceled(progress)?;
        progress.stage("download");
        match download::download_group(ctx, &here.profile, group, progress) {
            Ok(g) => got.push(g),
            Err(e) if e.code == ErrorCode::Canceled => return Err(e),
            Err(error) => out.failed.push(Failed {
                group: group.id.clone(),
                names: group.mods.iter().map(|m| m.name.clone()).collect(),
                mods: group.mods.iter().map(|m| choice::key(m.kind, &m.id)).collect(),
                error,
                api: None,
            }),
        }
    }
    for mut group in download::merged(ctx.dirs, got)? {
        canceled(progress)?;
        let own = Ready { profile: String::new(), created: String::new(), group: group.group.clone(), mods: group.mods.clone(), notes: Vec::new(),
            leaving: Vec::new(), from_site: Vec::new() };
        let done = download::complete(ctx, &here.profile, &mut group).map_err(|e| (e, None)).and_then(|()| {
            match obstacle(ctx.dirs, &here, &games, &group.mods, &still_there(&here, &group.leaving)) {
                Some(why) => Err(why),
                None => Ok(()),
            }
        });
        match done {
            Ok(()) => out.ready.push(Ready { profile: here.profile.id.clone(), created: String::new(), group: group.group, mods: group.mods, notes: group.notes,
                leaving: group.leaving, from_site: group.from_site }),
            Err((error, api)) => out.failed.push(Failed::of(&own, error, api)),
        }
    }
    Ok(out)
}

/// The parts the new version no longer has that the server still has.
fn still_there<'a>(here: &Here, leaving: &'a [LeavingMod]) -> Vec<&'a LeavingMod> {
    leaving.iter().filter(|gone| here.find(gone.kind, &gone.id).is_some()).collect()
}

/// What would not load on the server after the change: a new version that needs a newer Kiln or a mod the server does
/// not have (or loses with it), and a mod on the server that the new version or a part it takes off would no longer do
/// for.
fn obstacle(dirs: &DataDirs, here: &Here, games: &[Runtime], mods: &[ReadyMod], leaving: &[&LeavingMod])
            -> Option<(Error, Option<String>)> {
    let goes = |kind: ModKind, id: &str| leaving.iter().any(|g| g.kind == kind && g.id == id);
    let has_api = games.iter().filter_map(|g| g.kiln.as_ref()).find_map(|(_, api)| SemVersion::try_parse(api));
    for m in mods {
        let Some(manifest) = env::manifest(dirs, &m.to) else { continue };
        let range = env::needs_kiln(dirs, &m.to, games);
        let needs = has_api.as_ref().zip(ApiRequirement::try_parse(&manifest.api_version).ok());
        let api = needs.as_ref().filter(|(has, needs)| needs.asks_newer_here(has)).map(|_| manifest.api_version.clone());
        if api.is_some() || range.is_some() {
            return Some((needs_newer_kiln(m, api.as_deref(), range.as_deref(), true), api));
        }
        // (a version for an older Kiln only: the server's loader refuses it as well)
        if needs.is_some_and(|(has, needs)| !needs.admits_here(has)) {
            return Some((Error::new(ErrorCode::Refused, for_an_older_kiln(&m.name, &m.to.version, &manifest.api_version, true)), None));
        }
        if let Some(range) = env::refuses_kiln(&manifest, games) {
            let message = format!("{} {} needs Kiln {range}, which this server doesn't have. It stays as it is.", m.name, m.to.version);
            return Some((Error::new(ErrorCode::Refused, message), None));
        }
        for (id, range) in env::needs(dirs, &m.to) {
            let have = mods.iter().find(|x| x.kind == m.kind && x.id == id).map(|x| x.to.version.as_str())
                .or_else(|| here.find(m.kind, &id).filter(|x| !goes(m.kind, &id) && (x.enabled || mods.iter().any(|g| g.id == id)))
                    .map(|x| x.version.as_str()))
                .or_else(|| here.kilns.iter().find(|(kind, own, _)| *kind == m.kind && *own == id).map(|(_, _, v)| v.as_str()));
            if !have.is_some_and(|v| download::satisfies(v, &range)) {
                let message = format!("{} {} needs {id} {range}, which this server doesn't have. It stays as it is.", m.name, m.to.version);
                return Some((Error::new(ErrorCode::Refused, message), None));
            }
        }
    }
    for other in here.mods.iter().filter(|o| o.enabled && !mods.iter().any(|m| m.kind == o.kind && m.id == o.id) && !goes(o.kind, &o.id)) {
        for (id, range) in &other.needs {
            if let Some(gone) = leaving.iter().find(|g| g.kind == other.kind && g.id == *id)
                && !mods.iter().any(|m| m.kind == other.kind && m.id == *id)
            {
                let name = env::name_of(dirs, &other.from);
                let message = format!("The new version no longer has {}, which {name} needs. It waits.", gone.name);
                return Some((Error::new(ErrorCode::Refused, message).with_detail(json!({ "stops": name })), None));
            }
            if let Some(m) = mods.iter().find(|m| m.kind == other.kind && m.id == *id)
                && !download::satisfies(&m.to.version, range)
            {
                let name = env::name_of(dirs, &other.from);
                let message = format!("Updating {} would stop {name} from loading (it needs {id} {range}). It waits.", m.name);
                return Some((Error::new(ErrorCode::Refused, message).with_detail(json!({ "stops": name })), None));
            }
        }
    }
    None
}

/// Puts one downloaded group on the server: staged while it runs, written while it is stopped. `Ok(Outcome::Failed)`:
/// it stays as it was, with why. `automatic`: nobody pressed a button for it. `agreed`: the player said yes to mods
/// that change characters when players join; without it such a group fails with `consent_required`, as adding one does.
pub fn put(ctx: &Ctx, host: &dyn Host, ready: &Ready, automatic: bool, agreed: bool, progress: &mut dyn Progress) -> Result<Outcome> {
    match put_in(ctx, host, ready, automatic, agreed, progress) {
        Ok(done) => {
            let outcome = Outcome::Updated(done);
            switching::went_in(ctx, ready, &outcome);
            Ok(outcome)
        }
        Err(e) if e.code == ErrorCode::Canceled => Err(e),
        Err(e) => Ok(Outcome::Failed(Failed::of(ready, e, None))),
    }
}

/// The group with what comes first in front: a mod is staged after the ones it needs.
fn ordered(dirs: &DataDirs, mods: &[ReadyMod]) -> Vec<ReadyMod> {
    let mut left: Vec<ReadyMod> = mods.to_vec();
    let mut out: Vec<ReadyMod> = Vec::new();
    while !left.is_empty() {
        let free = left.iter().position(|m| env::needs(dirs, &m.to).iter().all(|(id, _)| !left.iter().any(|x| &x.id == id)));
        out.push(left.remove(free.unwrap_or(0)));
    }
    out
}

fn moved(m: &ReadyMod, folder: String) -> Moved {
    Moved { kind: m.kind, id: m.id.clone(), name: m.name.clone(), folder, from: m.from.clone(), to: m.to.clone(), switched_on: m.switch_on,
        switched_off: false, removed: false, since: None }
}

/// A part the new version no longer has, taken off the server. (One that was switched off is switched off again by the
/// way back, as `switched_on` says.)
fn removal(here: &Here, gone: &LeavingMod) -> Moved {
    let now = here.find(gone.kind, &gone.id);
    Moved { kind: gone.kind, id: gone.id.clone(), name: gone.name.clone(), folder: now.map_or_else(|| gone.id.clone(), |n| n.folder.clone()),
        from: Some(gone.from.clone()), to: gone.from.clone(), switched_on: now.is_some_and(|n| !n.enabled), switched_off: false, removed: true,
        since: None }
}

/// What [`put`] would ask a yes to before it puts `ready` in: [`joins`] for the server as it is now.
pub fn consent(ctx: &Ctx, host: &dyn Host, ready: &Ready) -> Result<Vec<Value>> {
    Ok(joins(ctx.dirs, &installed::read(ctx.dirs, host)?, &ready.mods, &ready.leaving))
}

/// The mods of the group that change characters when players join, by the new version's words or the old one's, and the
/// parts it takes off whose skill costs go with them (`costs`, as removing such a mod asks).
pub(super) fn joins(dirs: &DataDirs, here: &Here, mods: &[ReadyMod], leaving: &[LeavingMod]) -> Vec<Value> {
    let changing = mods.iter().filter_map(|m| {
        Some(effects::of_entry(dirs, &m.to)).filter(|fx| fx.changes_characters.is_some())
            .or_else(|| here.find(m.kind, &m.id).map(|n| n.effects.clone()))
            .and_then(|fx| fx.ask_item(&m.id, &m.name))
    });
    // (a server over SSH says nothing of a mod's effects: the Library's copy does)
    let costly = |gone: &LeavingMod, n: &Installed| !n.effects.skill_costs.is_empty() || !effects::of_entry(dirs, &gone.from).skill_costs.is_empty();
    let costs = leaving.iter().filter(|gone| here.find(gone.kind, &gone.id).is_some_and(|n| costly(gone, n)))
        .map(|gone| json!({ "id": gone.id, "name": gone.name, "what": manage::SKILL_COSTS_WARNING, "costs": true }));
    changing.chain(costs).collect()
}

fn put_in(ctx: &Ctx, host: &dyn Host, ready: &Ready, automatic: bool, agreed: bool, progress: &mut dyn Progress) -> Result<Switched> {
    let instance = host.instance();
    let _one = record::hold_soon(ctx.dirs, instance, progress)?;
    let how = reach(host)?;
    if how == Reach::Rented {
        return Err(Error::invalid("A rented server is written through its own plan."));
    }
    let here = installed::read(ctx.dirs, host)?;
    if ready.profile != here.profile.id {
        return Err(Error::invalid("That update is another server's."));
    }
    for m in &ready.mods {
        let now = here.find(m.kind, &m.id);
        let same = match &m.from {
            Some(from) => now.is_some_and(|n| n.from.version == from.version && n.from.hash == from.hash),
            None => now.is_none(),
        };
        if !same {
            return Err(Error::new(ErrorCode::Conflict, format!("{} changed on the server meanwhile. Check for updates again.", m.name)));
        }
        if now.is_some_and(|n| n.by_hand) {
            return Err(Error::new(ErrorCode::Refused, super::by_hand(&m.name)));
        }
    }
    // (a part that is gone from the server already is no longer to be taken off)
    let leaving = still_there(&here, &ready.leaving);
    for gone in &leaving {
        let now = here.find(gone.kind, &gone.id);
        if now.is_some_and(|n| n.from.version != gone.from.version || n.from.hash != gone.from.hash) {
            return Err(Error::new(ErrorCode::Conflict, format!("{} changed on the server meanwhile. Check for updates again.", gone.name)));
        }
        if now.is_some_and(|n| n.by_hand) {
            return Err(Error::new(ErrorCode::Refused, super::by_hand(&gone.name)));
        }
    }
    if how == Reach::Staged {
        let needs_stop = || fail(ErrorCode::GameRunning, trouble::NEEDS_STOP,
            "This update can only go in while the server is stopped. Stop it, then update.");
        if ready.mods.iter().any(|m| m.kind != ModKind::Kiln || m.switch_on) || leaving.iter().any(|g| g.kind != ModKind::Kiln) {
            return Err(needs_stop());
        }
        if !leaving.is_empty() && !host.admin()?.has("update_remove") {
            return Err(needs_stop());
        }
    }
    let games = here.runtime(ctx.dirs, host);
    if let Some((error, _)) = obstacle(ctx.dirs, &here, &games, &ready.mods, &leaving) {
        return Err(error);
    }
    let asks = if agreed { Vec::new() } else { joins(ctx.dirs, &here, &ready.mods, &ready.leaving) };
    if !asks.is_empty() {
        let said: Vec<String> = asks.iter().map(effects::said).collect();
        return Err(Error::new(ErrorCode::ConsentRequired, format!("Confirm first. {}.", said.join(". ")))
            .with_detail(json!({ "byHand": [], "changesCharacters": asks })));
    }
    // right before it goes on: what the mod's site pulled since it was downloaded does not
    switching::still_offered(ctx, ready)?;
    progress.stage("switch");
    give_way(ctx, host, ready.mods.iter().map(|m| (m.kind, m.id.as_str())).chain(leaving.iter().map(|g| (g.kind, g.id.as_str()))))?;
    let gone: Vec<Moved> = leaving.iter().map(|g| removal(&here, g)).collect();
    let planned = ready.mods.iter().map(|m| moved(m, here.find(m.kind, &m.id).map_or_else(|| m.id.clone(), |n| n.folder.clone())))
        .chain(gone.iter().cloned()).collect();
    let id = record::add(ctx.dirs, instance, Entry { automatic, notes: ready.notes.clone(), from_site: ready.from_site.clone(), ..Entry::waiting(how, planned) })?;
    let ids: Vec<String> = ready.mods.iter().map(|m| m.id.clone()).chain(gone.iter().map(|m| m.id.clone())).collect();
    let mut left = false;
    let done = settings::keep(ctx.dirs, host, id, &ids, &here.ids()).and_then(|()| match how {
        Reach::Staged => stage(ctx, host, &here, &ready.mods, &mut left, progress)
            .and_then(|staged| stage_removals(host, staged, &gone, &mut left))
            .map(|mods| (mods, None)),
        _ => write(ctx, host, &here, &ready.mods, &gone, &mut left, progress),
    });
    let (mods, backup) = match done {
        Ok(x) => x,
        // the entry stays: it can be taken back once the server answers, and is looked at after the next start
        Err(e) if left => return Err(only_part(ctx, host, id, &e)),
        Err(e) => {
            record::take_out(ctx.dirs, instance, |x| x.id == id)?;
            return Err(e);
        }
    };
    record::change(ctx.dirs, instance, |f| {
        // (one written while it was stopped and never started with: this one took its place)
        for e in f.entries.iter_mut().filter(|e| e.id != id && e.state == State::Waiting) {
            e.mods.retain(|old| !mods.iter().any(|m| m.kind == old.kind && m.id == old.id));
        }
        if let Some(e) = f.entries.iter_mut().find(|e| e.id == id) {
            e.mods = mods.clone();
            e.backup = backup.clone();
        }
    })?;
    record::take_out(ctx.dirs, instance, |e| e.mods.is_empty())?;
    Ok(Switched { profile: ready.profile.clone(), group: ready.group.clone(), mods: ready.mods.clone(), notes: ready.notes.clone(),
        activated: Vec::new(), not_activated: Vec::new(), history: id })
}

/// An update of ours that waits for a start gives way to a newer change of one of its mods. It goes whole: the rest of
/// a group is never left to start without the others.
pub(super) fn give_way<'a>(ctx: &Ctx, host: &dyn Host, mods: impl Iterator<Item = (ModKind, &'a str)>) -> Result<()> {
    let mods: Vec<_> = mods.collect();
    let instance = host.instance();
    for old in record::entries(ctx.dirs, instance)? {
        if old.state != State::Waiting || old.how != Reach::Staged || !mods.iter().any(|(kind, id)| old.has(*kind, id)) {
            continue;
        }
        match back::cancel(ctx, host, &old) {
            Ok(()) => record::take_out(ctx.dirs, instance, |e| e.id == old.id)?,
            // (the server has started with it: it is what is replaced now)
            Err(e) if e.code == ErrorCode::Conflict => {}
            Err(e) => return Err(e),
        }
    }
    Ok(())
}

/// Not all of the entry is on the server and the rest could not be taken back: it stays in the list, marked so.
pub(super) fn only_part(ctx: &Ctx, host: &dyn Host, id: u64, e: &Error) -> Error {
    let _ = record::change(ctx.dirs, host.instance(), |f| f.entries.iter_mut().filter(|x| x.id == id).for_each(|x| x.part = true));
    let said = e.detail.as_ref().and_then(|d| d["said"].as_str()).unwrap_or(&e.message);
    Error::new(ErrorCode::AdminUnavailable, "Only part of this update may be on the server. When the server answers again, take it back under \
        this server's updates, or restart the server and look what loaded.").with_detail(json!({ "server": trouble::PART, "said": said }))
}

/// A stand-in server folder, so a unit is laid out exactly as the Mods page's own add would write it.
fn scratch(at: &std::path::Path) -> ServerInstance {
    ServerInstance {
        id: "kiln-update-stage".into(),
        name: "kiln-update-stage".into(),
        kind: InstanceKind::Local,
        dir: Some(at.to_path_buf()),
        port: 0,
        query_port: 0,
        wine: None,
        policy: "any".into(),
        source: "launcher".into(),
        remote: None,
        // (no process is ever looked for, as with a rented server's copy)
        runner: ServerRunner::Rented,
        prefix: None,
        backup_dir: None,
        kilnctl: None,
        stop_timeout_s: 0,
    }
}

pub(super) fn by() -> String {
    format!("kiln-launcher {}", crate::VERSION)
}

/// Stages every mod of the group through Kiln.Admin. One that does not go in takes the group's earlier ones back.
/// `left` is set when something may be waiting on the server all the same. -> what waits there now.
pub(super) fn stage(ctx: &Ctx, host: &dyn Host, here: &Here, mods: &[ReadyMod], left: &mut bool, progress: &mut dyn Progress) -> Result<Vec<Moved>> {
    if mods.is_empty() {
        return Ok(Vec::new());
    }
    let root = crate::updates::root_of(ctx.dirs);
    std::fs::create_dir_all(&root).map_err(crate::util::io_at(&root, "creating"))?;
    let scratch_dir = TempDir::new(&root, "stage")?;
    std::fs::create_dir_all(scratch_dir.path().join("kiln"))?;
    let refs: Vec<LibraryRef> = mods.iter().map(|m| m.to.clone()).collect();
    crate::server::control::sync_add(ctx.dirs, &scratch(scratch_dir.path()), &refs, progress)?;
    let mut out: Vec<Moved> = Vec::new();
    for m in ordered(ctx.dirs, mods) {
        let unit = Unit::of(ctx, here, &m)?;
        match canceled(progress).and_then(|()| stage_one(host, scratch_dir.path(), &m, &unit)) {
            Ok(done) => out.push(done),
            Err(e) => {
                let mut folders: Vec<String> = out.into_iter().map(|m| m.folder).collect();
                // (an answer that never came: it may be staged all the same)
                if lost(&e) {
                    folders.push(unit.folder);
                }
                *left |= !unstage(host, &folders);
                return Err(e);
            }
        }
    }
    Ok(out)
}

/// Asks a running server to take these parts off at its next start, after `staged`. One it does not take takes the
/// whole group back.
fn stage_removals(host: &dyn Host, mut staged: Vec<Moved>, gone: &[Moved], left: &mut bool) -> Result<Vec<Moved>> {
    for m in gone {
        let waits = || waits_since(host, &m.folder, |u| !u["staged"].is_null());
        let answer = host.admin().and_then(|a| a.call("update_remove", json!({ "folder": m.folder, "id": m.id, "by": by() })));
        if let Err(e) = answer
            && !(lost(&e) && waits().is_some())
        {
            let mut folders: Vec<String> = staged.iter().map(|m| m.folder.clone()).collect();
            if lost(&e) {
                folders.push(m.folder.clone());
            }
            *left |= !unstage(host, &folders);
            return Err(refused(e));
        }
        staged.push(Moved { since: waits().filter(|s| !s.is_empty()), ..m.clone() });
    }
    Ok(staged)
}

/// Takes back what was just asked of the server, over a new connection when the last one broke. -> whether all of it
/// is gone for certain.
pub(super) fn unstage(host: &dyn Host, folders: &[String]) -> bool {
    folders.iter().fold(true, |gone, folder| {
        let answer = host.admin().and_then(|a| a.call("update_cancel", json!({ "unit": unit(folder) })));
        gone & answer.map_or_else(|e| nothing_waits(&e), |_| true)
    })
}

/// Kiln.Admin's answer when there is nothing to cancel. (While it still copies a mod it refuses with other words.)
pub(super) fn nothing_waits(e: &Error) -> bool {
    !lost(e) && e.message.contains("nothing is staged")
}

/// Since when a change of this unit waits on the server, by its clock (empty when it says none); None: none waits, or
/// it doesn't answer. For an answer that never came.
pub(super) fn waits_since(host: &dyn Host, folder: &str, is: impl Fn(&Value) -> bool) -> Option<String> {
    let list = host.admin().ok()?.call("update_list", json!({})).ok()?;
    let found = back::unit_of(&list, folder);
    is(found).then(|| [&found["staged"]["staged"], &found["rollback"]["requested"]].into_iter().find_map(Value::as_str).unwrap_or_default().to_string())
}

/// What a mod is staged as.
struct Unit {
    /// Its name under `kiln/mods` afterwards: a folder, or a package file.
    folder: String,
    package: bool,
}

impl Unit {
    fn of(ctx: &Ctx, here: &Here, m: &ReadyMod) -> Result<Unit> {
        let record = crate::library::record(ctx.dirs, &m.to)?;
        if let Some(file) = crate::mod_package::payload(&record) {
            return Ok(Unit { folder: file.to_string(), package: true });
        }
        // (its folder there, unless what is there now is a package)
        let folder = here.find(m.kind, &m.id).map(|n| n.folder.as_str()).filter(|f| !f.to_ascii_lowercase().ends_with(".kiln")).unwrap_or(&m.id);
        Ok(Unit { folder: folder.to_string(), package: false })
    }
}

fn stage_one(host: &dyn Host, scratch: &std::path::Path, m: &ReadyMod, unit: &Unit) -> Result<Moved> {
    let local = scratch.join("kiln/mods").join(if unit.package { unit.folder.as_str() } else { m.id.as_str() });
    let nonce = crate::hash::hex(&crate::util::random_bytes::<6>()?);
    // (a package's source must be named `.kiln`)
    let name = format!("update-{nonce}-{}", if unit.package { unit.folder.as_str() } else { m.id.as_str() });
    let mut args = json!({ "kind": "mod", "id": m.id, "label": "update", "by": by() });
    let files = if unit.package { vec![(name.clone(), local.clone())] } else { files_in(&local)? };
    // (Kiln.Admin compares what arrived with this before it takes it)
    args["files"] = files.into_iter().map(|(path, file)| Ok(json!({ "path": path, "sha256": crate::hash::sha256_file(&file)?.0 })))
        .collect::<Result<Vec<Value>>>()?.into();
    if !unit.package {
        args["folder"] = unit.folder.as_str().into();
    }
    let answer = host.send(&local, &name).and_then(|source| {
        args["source"] = source.into();
        host.admin()?.call("update_stage", args)
    });
    host.unsend(&name);
    let version = m.to.version.as_str();
    let (folder, since) = match answer {
        Ok(a) => (a["unit"].as_str().and_then(|u| u.strip_prefix("mod.")).unwrap_or(&unit.folder).to_string(), a["staged"]["staged"].as_str().map(str::to_string)),
        Err(e) if lost(&e) => match waits_since(host, &unit.folder, |u| u["staged"]["version"] == version) {
            Some(since) => (unit.folder.clone(), Some(since)),
            None => return Err(refused(e)),
        },
        Err(e) => return Err(refused(e)),
    };
    Ok(Moved { since: since.filter(|s| !s.is_empty()), ..moved(m, folder) })
}

/// The Mods page's own add on a stopped server, with what it replaces kept in the server's mod backups. All of it or
/// nothing; `left` is set when neither could be had.
fn write(ctx: &Ctx, host: &dyn Host, here: &Here, mods: &[ReadyMod], gone: &[Moved], left: &mut bool, progress: &mut dyn Progress)
         -> Result<(Vec<Moved>, Option<String>)> {
    let instance = host.instance();
    // an update staged while it ran and never started would undo this one at the next start
    let folders = mods.iter().filter_map(|m| here.find(m.kind, &m.id)).map(|now| now.folder.as_str()).chain(gone.iter().map(|m| m.folder.as_str()));
    back::clear_units(instance.local_dir()?, folders)?;
    let refs: Vec<LibraryRef> = mods.iter().map(|m| m.to.clone()).collect();
    // (the player was asked above, with the same words the add would use)
    let yes = AddOptions { replace_by_hand: false, changes_characters: true };
    let (items, backup) = if refs.is_empty() {
        (Vec::new(), None)
    } else {
        let added = add::add_with(ctx.dirs, instance, &refs, yes, progress)?;
        (added.items, added.backup)
    };
    let folder = |m: &ReadyMod| {
        let item = items.iter().find(|i| i.entry.kind == m.kind && i.entry.id == m.id);
        item.and_then(|i| i.to.as_deref()).and_then(|to| to.rsplit('/').next()).map(str::to_string)
            .or_else(|| here.find(m.kind, &m.id).map(|n| n.folder.clone())).unwrap_or_else(|| m.id.clone())
    };
    let mut out: Vec<Moved> = mods.iter().map(|m| Moved { switched_on: false, ..moved(m, folder(m)) }).collect();
    for (i, _) in mods.iter().enumerate().filter(|(_, m)| m.switch_on) {
        if let Err(e) = manage::switch(instance, &out[i].folder, true, SwitchOptions { skill_costs: true, changes_characters: true }) {
            *left = back::revert(ctx, host, &Entry { backup, ..Entry::waiting(Reach::Direct, out) }, progress).is_err();
            return Err(e);
        }
        out[i].switched_on = true;
    }
    out.extend(gone.iter().cloned());
    let targets: Vec<ModTarget> = gone.iter().map(|m| ModTarget { kind: Some(m.kind), folder: m.folder.clone() }).collect();
    if !targets.is_empty()
        && let Err(e) = manage::remove(ctx.dirs, instance, &targets, RemoveOptions { by_hand: false, skill_costs: true }, progress)
    {
        *left = back::revert(ctx, host, &Entry { backup, ..Entry::waiting(Reach::Direct, out) }, progress).is_err();
        return Err(e);
    }
    Ok((out, backup))
}

/// Right before a rented server's page writes what was downloaded for it: a version its site pulled meanwhile does not.
pub fn still_offered(ctx: &Ctx, ready: &[Ready]) -> Result<()> {
    ready.iter().try_for_each(|r| switching::still_offered(ctx, r))
}

/// What a rented server got through its own plan, for its "What changed". `backup`: the plan's.
pub fn record_written(ctx: &Ctx, host: &dyn Host, ready: &[Ready], backup: Option<String>) -> Result<u64> {
    let here = installed::read(ctx.dirs, host)?;
    let mods = ready.iter().flat_map(|r| &r.mods).map(|m| moved(m, here.find(m.kind, &m.id).map_or_else(|| m.id.clone(), |n| n.folder.clone())));
    let gone = ready.iter().flat_map(|r| &r.leaving).map(|g| removal(&here, g));
    // (file access shows nothing of a start, so there is nothing to wait for)
    let entry = Entry { backup, state: State::Done, told: true, ..Entry::waiting(Reach::Rented, mods.chain(gone).collect()) };
    let history = record::add(ctx.dirs, host.instance(), entry)?;
    for r in ready {
        let done = Switched { profile: r.profile.clone(), group: r.group.clone(), mods: r.mods.clone(), notes: r.notes.clone(),
            activated: Vec::new(), not_activated: Vec::new(), history };
        switching::went_in(ctx, r, &Outcome::Updated(done));
    }
    Ok(history)
}
