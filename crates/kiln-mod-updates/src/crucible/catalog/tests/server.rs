//! A mod's link on a server that has an older copy, or on a server on another computer: the update's own way
//! (`updates::apply::server`) with the site's rules of trust, and the automatic updates of a server from the site.

use super::updates_world::*;
use crate::crucible::catalog::install::{Found, Row};
use crate::game::{GameInstall, GameKind, PathMode, Platform};
use crate::crucible::catalog::server::{self, ServerPlan, ServerView};
use crate::server::add::AddOptions;
use crate::server::instance::{ServerInstance, ServerRunner};
use crate::task::NoProgress;
use crate::updates::apply::server::{self as updates, Admin, Host, Live};
use crate::updates::apply::Outcome;
use crate::updates::auto::{Pass, Report, Rule};
use crate::updates::choice::{self, Choice};
use crate::{Error, ErrorCode, Result};
use serde_json::{Value, json};
use std::cell::Cell;
use std::path::{Path, PathBuf};

/// A server that runs, its Kiln.Admin staging Kiln mods over a folder on this PC: its own, or one that stands for a
/// server on another computer.
pub(super) struct Staging {
    instance: ServerInstance,
    folder: PathBuf,
    pub(super) silent: Cell<bool>,
    /// The version of Kiln its Kiln.Admin says.
    kiln: String,
}

/// This build's runtime bundle, as the world has it in its Library.
fn bundle(w: &World) -> crate::bundle::RuntimeBundle {
    crate::bundle::list(&w.b.dirs).unwrap().remove(0)
}

/// A server on this PC with that Kiln installed in it, so a version's fit is known.
pub(super) fn with_kiln(w: &World) -> ServerInstance {
    let to = w.server();
    let folder = to.dir.clone().unwrap();
    std::fs::remove_dir_all(folder.join("kiln")).unwrap();
    let game = GameInstall {
        id: "g-server".into(), kind: GameKind::Server, path: folder.clone(), exe: crate::game::SERVER_EXE.into(), app_id: crate::SERVER_APP_ID,
        library: None, platform: Platform::Wine, prefix: None, build_id: None, exe_sha256: None, steam_flavor: None,
        path_mode: PathMode::Native, source: "manual".into(),
    };
    crate::install::install(&w.b.dirs, &game, &bundle(w).file, &crate::install::InstallOptions::default(), &mut NoProgress).unwrap();
    std::fs::create_dir_all(folder.join("kiln/mods")).unwrap();
    to
}

fn names(dir: &Path) -> Vec<String> {
    let mut v: Vec<String> = std::fs::read_dir(dir).into_iter().flatten().flatten().map(|e| e.file_name().to_string_lossy().into_owned()).collect();
    v.sort();
    v
}

fn write(path: &Path, data: &[u8]) {
    std::fs::create_dir_all(path.parent().unwrap()).unwrap();
    std::fs::write(path, data).unwrap();
}

fn copy_tree(from: &Path, to: &Path) {
    if from.is_file() {
        return write(to, &std::fs::read(from).unwrap());
    }
    std::fs::create_dir_all(to).unwrap();
    for e in std::fs::read_dir(from).unwrap().flatten() {
        copy_tree(&e.path(), &to.join(e.file_name()));
    }
}

fn read_json(path: &Path) -> Option<Value> {
    serde_json::from_slice(&std::fs::read(path).ok()?).ok()
}

impl Staging {
    pub(super) fn here(w: &World, on: &ServerInstance) -> Staging {
        Staging { instance: on.clone(), folder: on.dir.clone().unwrap(), silent: Cell::new(false), kiln: bundle(w).version }
    }

    /// The same folder as a server on another computer: nothing of it is read but through Kiln.Admin.
    pub(super) fn elsewhere(w: &World, on: &ServerInstance) -> Staging {
        let mut s = Staging::here(w, on);
        s.instance.dir = None;
        s.instance.remote = Some(serde_json::from_value(json!({"host": "owner@server", "dir": "/srv/enshrouded"})).unwrap());
        s
    }

    fn at(&self, rel: &str) -> PathBuf {
        self.folder.join(rel)
    }

    /// What waits for the next start: `folder`, or `-folder` for one to be taken off.
    fn staged(&self) -> Vec<String> {
        names(&self.at("kiln/staged/mods")).into_iter().map(|folder| {
            let off = read_json(&self.at("kiln/staged/mods").join(&folder).join("staged.json")).is_some_and(|s| s["remove"] == true);
            if off { format!("-{folder}") } else { folder }
        }).collect()
    }

    fn list(&self) -> Value {
        let mut folders = names(&self.at("kiln/mods"));
        folders.extend(names(&self.at("kiln/staged/mods")));
        folders.sort();
        folders.dedup();
        let units: Vec<Value> = folders.into_iter().map(|folder| {
            let now = read_json(&self.at("kiln/mods").join(&folder).join("kiln.mod.json"));
            let staged = read_json(&self.at("kiln/staged/mods").join(&folder).join("staged.json"));
            json!({"unit": format!("mod.{folder}"), "kind": "mod", "folder": folder, "enabled": true,
                "id": now.as_ref().map(|m| m["id"].clone()), "current": now.as_ref().map(|m| json!({"version": m["version"]})), "staged": staged})
        }).collect();
        json!({"units": units, "results": []})
    }

    pub(super) fn restart(&self) {
        for folder in names(&self.at("kiln/staged/mods")) {
            let unit = self.at("kiln/staged/mods").join(&folder);
            let _ = std::fs::remove_dir_all(self.at("kiln/mods").join(&folder));
            if read_json(&unit.join("staged.json")).unwrap()["remove"] != true {
                copy_tree(&unit.join("files"), &self.at("kiln/mods").join(&folder));
            }
            std::fs::remove_dir_all(unit).unwrap();
        }
    }
}

struct Answers<'a>(&'a Staging);

impl Admin for Answers<'_> {
    fn has(&self, _op: &str) -> bool {
        true
    }

    fn kiln(&self) -> Option<String> {
        Some(self.0.kiln.clone())
    }

    fn call(&self, op: &str, args: Value) -> Result<Value> {
        let s = self.0;
        match op {
            "update_list" => Ok(s.list()),
            "update_stage" => {
                let folder = args["folder"].as_str().unwrap();
                let source = s.at("kiln/staged/incoming").join(args["source"].as_str().unwrap());
                let manifest = read_json(&source.join("kiln.mod.json")).unwrap();
                let unit = s.at("kiln/staged/mods").join(folder);
                copy_tree(&source, &unit.join("files"));
                write(&unit.join("staged.json"), json!({"version": manifest["version"]}).to_string().as_bytes());
                Ok(json!({"unit": format!("mod.{folder}"), "staged": {"version": manifest["version"], "staged": crate::util::now_rfc3339()}}))
            }
            "update_remove" => {
                let folder = args["folder"].as_str().unwrap();
                write(&s.at("kiln/staged/mods").join(folder).join("staged.json"), br#"{"remove": true, "version": ""}"#);
                Ok(json!({}))
            }
            // (every mod that is there loaded)
            "mods" => Ok(on(&s.folder).iter().map(|m| m.split_once(' ').unwrap())
                .map(|(id, version)| json!({"id": id, "version": version, "state": "Loaded"})).collect::<Vec<_>>().into()),
            "update_cancel" => {
                let folder = args["unit"].as_str().unwrap().strip_prefix("mod.").unwrap();
                std::fs::remove_dir_all(s.at("kiln/staged/mods").join(folder))?;
                Ok(json!({}))
            }
            other => panic!("an op the launcher should not ask for: {other}"),
        }
    }
}

impl Host for Staging {
    fn instance(&self) -> &ServerInstance {
        &self.instance
    }
    fn running(&self) -> bool {
        true
    }
    fn admin(&self) -> Result<Box<dyn Admin + '_>> {
        if self.silent.get() {
            return Err(Error::new(ErrorCode::AdminUnavailable, "The server can't be reached.").with_detail(json!({"server": "silent"})));
        }
        Ok(Box::new(Answers(self)))
    }
    fn send(&self, from: &Path, name: &str) -> Result<String> {
        copy_tree(from, &self.at("kiln/staged/incoming").join(name));
        Ok(name.into())
    }
    fn unsend(&self, name: &str) {
        let _ = std::fs::remove_dir_all(self.at("kiln/staged/incoming").join(name));
    }
    fn config_files(&self) -> Result<Vec<String>> {
        Ok(names(&self.at("kiln/config")))
    }
    fn read_config(&self, rel: &str) -> Result<Vec<u8>> {
        Ok(std::fs::read(self.at("kiln/config").join(rel))?)
    }
    fn write_config(&self, _rel: &str, _data: Option<&[u8]>) -> Result<()> {
        panic!("settings are never written under a running server")
    }
}

/// `id version` of the mods in the server's folder.
pub(super) fn on(folder: &Path) -> Vec<String> {
    let mut v: Vec<String> = names(&folder.join("kiln/mods")).iter().map(|f| {
        let m = read_json(&folder.join("kiln/mods").join(f).join("kiln.mod.json")).unwrap();
        format!("{} {}", m["id"].as_str().unwrap(), m["version"].as_str().unwrap())
    }).collect();
    v.sort();
    v
}

impl World {
    /// The window for that server.
    pub(super) fn said(&self, host: &dyn Host, slug: &str) -> (Box<Found>, ServerView, ServerPlan) {
        let found = self.found(slug, None);
        let (view, plan) = self.with_ctx(false, |ctx, site| server::view_on(ctx, site, &found, host).unwrap());
        (found, view, plan)
    }

    /// The window's button.
    pub(super) fn onto_update(&self, host: &dyn Host, found: &Found, said: &ServerView, yes: bool) -> Result<Vec<Outcome>> {
        self.with_ctx(false, |ctx, site| {
            let plan = server::as_shown_on(ctx, site, found, host, said, yes)?.update.expect("the update's way");
            let fetched = updates::fetch(ctx, host, &plan, None, &mut NoProgress)?;
            assert!(fetched.failed.is_empty(), "{:?}", fetched.failed);
            fetched.ready.iter().map(|r| updates::put(ctx, host, r, false, false, &mut NoProgress)).collect()
        })
    }
}

pub(super) fn history(outcomes: &[Outcome]) -> u64 {
    match outcomes {
        [Outcome::Updated(s)] => s.history,
        other => panic!("{other:?}"),
    }
}

#[test]
fn an_older_copy_on_a_stopped_server_takes_the_update_with_its_settings_and_a_way_back() {
    let mut w = world("server-older");
    let to = w.server();
    let folder = to.dir.clone().unwrap();
    w.publish(new("lamps", "1.0.0", &["lamp", "chair"]));
    w.onto(&to, "lamps", AddOptions::default()).unwrap();
    let settings = folder.join("kiln/config/lamp.json");
    write(&settings, b"mine");
    w.publish(new("lamps", "1.1.0", &["lamp"]));
    let host = Live::new(to.clone());
    let had = w.downloads();
    let (found, view, _) = w.said(&host, "lamps");
    assert_eq!((view.row.clone(), view.update, view.running), (Row::Older { have: "1.0.0".into() }, true, false));
    assert_eq!(view.leaves, ["CHAIR"]);
    assert!(view.stopped.is_none() && view.trouble.is_none(), "{view:?}");
    assert_eq!(w.downloads(), had, "looking downloads nothing");

    let id = history(&w.onto_update(&host, &found, &view, false).unwrap());
    assert_eq!(on(&folder), ["lamp 1.1.0"]);
    assert_eq!(std::fs::read(&settings).unwrap(), b"mine");
    let entries = updates::entries(&w.b.dirs, &to).unwrap();
    let gone: Vec<&str> = entries.iter().flat_map(|e| &e.mods).filter(|m| m.removed).map(|m| m.id.as_str()).collect();
    assert_eq!(gone, ["chair"]);
    assert!(matches!(w.said(&host, "lamps").1.row, Row::Same { .. }));

    // not started with since: taken back as it was
    w.with_ctx(false, |ctx, _| updates::take_back(ctx, &host, id, &mut NoProgress).map(drop).unwrap());
    assert_eq!(on(&folder), ["chair 1.0.0", "lamp 1.0.0"]);
    assert_eq!(std::fs::read(&settings).unwrap(), b"mine");
}

#[test]
fn a_running_server_takes_it_at_its_next_start_and_a_version_pulled_meanwhile_does_not_go_in() {
    let mut w = world("server-running");
    let to = w.server();
    w.publish(new("lamps", "1.0.0", &["lamp", "chair"]));
    w.onto(&to, "lamps", AddOptions::default()).unwrap();
    let pulled = w.publish(new("lamps", "1.1.0", &["lamp"]));
    let host = Staging::here(&w, &to);
    let (found, view, _) = w.said(&host, "lamps");
    assert_eq!((view.update, view.running), (true, true));

    // downloaded, then withdrawn before it is put on
    let ready = w.with_ctx(false, |ctx, site| {
        let plan = server::as_shown_on(ctx, site, &found, &host, &view, false).unwrap().update.unwrap();
        updates::fetch(ctx, &host, &plan, None, &mut NoProgress).unwrap().ready
    });
    w.take_back("lamps", &pulled, "withdrawn");
    w.with_ctx(false, |ctx, _| {
        match updates::put(ctx, &host, &ready[0], false, false, &mut NoProgress).unwrap() {
            Outcome::Failed(f) => assert!(f.error.message.contains("no longer offers"), "{:?}", f.error),
            other => panic!("{other:?}"),
        }
        // and a rented server's page is not given it either
        assert!(updates::still_offered(ctx, &ready).is_err());
    });
    assert!(host.staged().is_empty(), "{:?}", host.staged());

    w.publish(new("lamps", "1.2.0", &["lamp"]));
    let (found, view, _) = w.said(&host, "lamps");
    history(&w.onto_update(&host, &found, &view, false).unwrap());
    assert_eq!(host.staged(), ["-chair", "lamp"]);
    assert_eq!(on(&host.folder), ["chair 1.0.0", "lamp 1.0.0"], "nothing changes before the start");
    host.restart();
    assert_eq!(on(&host.folder), ["lamp 1.2.0"]);
}

#[test]
fn a_new_owner_is_asked_about_before_it_goes_onto_a_server() {
    let mut w = world("server-owner");
    let to = w.server();
    w.publish(new("lamps", "1.0.0", &["lamp"]));
    w.onto(&to, "lamps", AddOptions::default()).unwrap();
    w.belongs_to("lamps", "bbbbbbbbbbbb");
    w.publish(new("lamps", "1.1.0", &["lamp"]));
    let host = Live::new(to.clone());
    let (found, view, _) = w.said(&host, "lamps");
    assert!(view.new_owner && view.update, "{view:?}");
    let no = w.onto_update(&host, &found, &view, false).unwrap_err();
    assert_eq!(no.detail.as_ref().unwrap()["reason"], "changed", "{no:?}");
    assert_eq!(on(&host.instance().dir.clone().unwrap()), ["lamp 1.0.0"]);
    history(&w.onto_update(&host, &found, &view, true).unwrap());
    assert_eq!(on(&to.dir.clone().unwrap()), ["lamp 1.1.0"]);
}

#[test]
fn a_server_on_another_computer_gets_a_new_mod_the_updates_way_and_a_silent_one_says_so() {
    let mut w = world("server-elsewhere");
    let to = w.server();
    w.publish(new("lamps", "1.0.0", &["lamp"]));
    let host = Staging::elsewhere(&w, &to);
    host.silent.set(true);
    let (_, view, plan) = w.said(&host, "lamps");
    assert_eq!(view.trouble.as_ref().unwrap()["kind"], "silent", "{view:?}");
    assert!(view.stopped.as_ref().unwrap().again && view.update && plan.is_empty());

    host.silent.set(false);
    let (found, view, _) = w.said(&host, "lamps");
    assert_eq!((view.row.clone(), view.update), (Row::New, true));
    assert!(view.stopped.is_none(), "{view:?}");
    history(&w.onto_update(&host, &found, &view, false).unwrap());
    assert_eq!(host.staged(), ["lamp"]);
    host.restart();
    assert_eq!(on(&host.folder), ["lamp 1.0.0"]);
    assert!(matches!(w.said(&host, "lamps").1.row, Row::Same { .. }));

    // which Kiln it has is known; one Kiln has never seen is said to be that
    let mut other = Staging::elsewhere(&w, &to);
    other.kiln = "0.1.0-other".into();
    w.publish(new("lamps", "1.1.0", &["lamp"]));
    assert!(!w.said(&host, "lamps").1.unknown_fit);
    assert!(w.said(&other, "lamps").1.unknown_fit);

    // the Kiln there is too old for the next one
    w.publish(New { api: ">=0.3.0", ..new("lamps", "2.0.0", &["lamp"]) });
    let (_, view, plan) = w.said(&host, "lamps");
    assert!(matches!(view.row, Row::NeedsKiln { .. }) && plan.is_empty(), "{view:?}");
    // or too new
    w.publish(New { api: "0.1.x", ..new("lamps", "3.0.0", &["lamp"]) });
    let (_, view, plan) = w.said(&host, "lamps");
    assert!(matches!(view.row, Row::OlderKiln { .. }) && plan.is_empty(), "{view:?}");
}

/// The server's own add flow never looks at the Kiln a mod's file asks for, and the server would not load it.
#[test]
fn a_new_mod_whose_own_file_asks_for_a_newer_kiln_does_not_go_onto_a_server() {
    let mut w = world("server-kiln-range");
    let to = with_kiln(&w);
    w.publish(New { kiln: Some(">=0.2"), ..new("lights", "1.0.0", &["light"]) });
    let (view, plan) = w.on_server(&to, "lights");
    assert!(view.row == Row::New && view.stopped.is_none() && !plan.is_empty(), "the Kiln it asks for is there: {view:?}");
    w.publish(New { kiln: Some(">=1.0.0-beta.1"), ..new("lanterns", "1.0.0", &["lantern"]) });
    let (view, plan) = w.on_server(&to, "lanterns");
    assert!(matches!(&view.row, Row::NeedsKiln { api: None, needs_kiln: Some(_), .. }) && plan.is_empty(), "before the download: {view:?}");

    // a record that doesn't say it: the file does
    w.publish(New { kiln: Some(">=1.0.0-beta.1"), unsaid: true, ..new("lamps", "1.0.0", &["lamp"]) });
    let (view, plan) = w.on_server(&to, "lamps");
    assert!(view.row == Row::New && !plan.is_empty(), "{view:?}");
    let e = w.with_ctx(false, |ctx, site| server::fetch(ctx, site, &plan, &mut NoProgress).unwrap_err());
    assert_eq!((e.code, e.message.as_str()),
        (ErrorCode::Unsupported, "LAMP 1.0.0 needs a newer Kiln on this server (Kiln >=1.0.0-beta.1). Update Kiln there first."));
    assert_eq!(e.detail, Some(json!({"needsKiln": ">=1.0.0-beta.1"})));
    // now that its file is here, the window says it before the button
    let (view, plan) = w.on_server(&to, "lamps");
    assert!(matches!(&view.row, Row::NeedsKiln { api: None, needs_kiln: Some(range), .. } if range == ">=1.0.0-beta.1"), "{view:?}");
    assert!(plan.is_empty() && on(to.dir.as_ref().unwrap()).is_empty());

    // a server whose Kiln Kiln can't name rules nothing out
    std::fs::write(to.dir.as_ref().unwrap().join("kiln/kiln-core.dll"), b"another build").unwrap();
    let (view, plan) = w.on_server(&to, "lamps");
    assert!(view.row == Row::InLibrary && !plan.is_empty(), "{view:?}");
    w.with_ctx(false, |ctx, site| server::fetch(ctx, site, &plan, &mut NoProgress).unwrap());
}

#[test]
fn a_rented_server_that_kiln_never_read_is_not_said_to_have_no_kiln() {
    let mut w = world("server-unread");
    let mut to = w.server();
    w.publish(new("lamps", "1.0.0", &["lamp"]));
    to.runner = ServerRunner::Rented;
    to.dir = to.dir.map(|d| d.join("never-read"));
    let host = Staging::here(&w, &to);
    let (_, view, plan) = w.said(&host, "lamps");
    assert_eq!(view.trouble.as_ref().unwrap()["kind"], "unread", "{view:?}");
    assert!(view.row == Row::New && view.stopped.as_ref().unwrap().again && plan.is_empty(), "{view:?}");
}

/// One pass over the server, after a check.
fn pass(w: &World, host: &dyn Host) -> Report {
    let statuses = w.check();
    let profile = updates::profile_id(&host.instance().id);
    w.with_ctx(false, |ctx, _| updates::auto(ctx, host, &statuses, &Pass { profile: &profile, busy: &|| false, now: w.secs() }, &mut NoProgress))
}

fn waits(report: &Report, rule: Rule) -> bool {
    report.updated.is_empty() && report.waiting.iter().any(|x| x.rules.contains(&rule))
}

#[test]
fn a_server_updates_itself_from_the_site_only_when_every_rule_allows() {
    crate::quick::deadline::run(automatic_server_update);
}

fn automatic_server_update() {
    let mut w = world("server-auto");
    let to = with_kiln(&w);
    let folder = to.dir.clone().unwrap();
    let of_server = |version| New { side: "server", ..new("lamps", version, &["lamp"]) };
    w.publish(of_server("1.0.0"));
    w.publish(new("oil", "1.0.0", &["oil"]));
    w.onto(&to, "lamps", AddOptions::default()).unwrap();
    w.onto(&to, "oil", AddOptions::default()).unwrap();
    choice::set_automatic(&w.b.dirs, true).unwrap();
    choice::set_mod(&w.b.dirs, crate::manifest::ModKind::Kiln, "lamp", Choice::Automatic).unwrap();
    let host = Live::new(to.clone());
    let had = vec!["lamp 1.0.0".to_string(), "oil 1.0.0".to_string()];

    // out for a minute, and the server's switch is off
    w.publish(New { age: 60, ..of_server("1.1.0") });
    assert!(pass(&w, &host).updated.is_empty());
    assert_eq!(on(&folder), had);
    choice::set_server(&w.b.dirs, &to.id, true).unwrap();
    let report = pass(&w, &host);
    assert_eq!(report.updated.len(), 1, "{report:?}");
    assert_eq!(on(&folder), ["lamp 1.1.0", "oil 1.0.0"]);

    // one the players need too never goes by itself
    choice::set_mod(&w.b.dirs, crate::manifest::ModKind::Kiln, "oil", Choice::Automatic).unwrap();
    w.publish(new("oil", "1.1.0", &["oil"]));
    let report = pass(&w, &host);
    assert!(waits(&report, Rule::SharedWithServer), "{report:?}");

    // a pulled one is not even offered
    let pulled = w.publish(of_server("1.2.0"));
    w.take_back("lamps", &pulled, "withdrawn");
    assert!(pass(&w, &host).updated.is_empty());

    // and neither is one from a new owner
    w.belongs_to("lamps", "bbbbbbbbbbbb");
    w.publish(of_server("1.3.0"));
    let report = pass(&w, &host);
    assert!(waits(&report, Rule::OtherOwner), "{report:?}");
    assert_eq!(on(&folder), ["lamp 1.1.0", "oil 1.0.0"]);
}

/// Puts the newest version of `slug` on a server that runs and starts it. -> the entry's number.
fn starts_with(w: &World, host: &Staging, slug: &str) -> u64 {
    let (found, view, _) = w.said(host, slug);
    let id = history(&w.onto_update(host, &found, &view, false).unwrap());
    host.restart();
    let done = w.with_ctx(false, |ctx, _| updates::check(ctx, host).unwrap());
    assert!(done.iter().any(|e| e.id == id && e.state == updates::State::Done), "{done:?}");
    id
}

#[test]
fn a_version_pulled_while_it_waits_for_a_restart_is_taken_back() {
    let mut w = world("server-recall");
    let to = w.server();
    let host = Staging::elsewhere(&w, &to);
    w.publish(new("lamps", "1.0.0", &["lamp", "chair"]));
    starts_with(&w, &host, "lamps");
    let recall = |w: &World| w.with_ctx(false, |ctx, _| updates::recall(ctx, &host));
    for (n, (version, why)) in [("1.1.0", "withdrawn"), ("1.2.0", "hidden"), ("1.3.0", "removed")].into_iter().enumerate() {
        let mv = w.publish(new("lamps", version, &["lamp"]));
        let (found, view, _) = w.said(&host, "lamps");
        let id = history(&w.onto_update(&host, &found, &view, false).unwrap());
        assert_eq!(host.staged(), ["-chair", "lamp"]);
        assert!(recall(&w).unwrap().is_empty(), "{version} is still offered");
        assert_eq!(host.staged(), ["-chair", "lamp"]);

        w.take_back("lamps", &mv, why);
        // (known since the last check: nothing here asks the site)
        assert!(recall(&w).unwrap().is_empty());
        w.check();
        // a server that doesn't answer keeps it until the next look, and that is known
        host.silent.set(true);
        assert!(recall(&w).is_err());
        let entry = |id| updates::entries(&w.b.dirs, &host.instance).unwrap().into_iter().find(|e| e.id == id).unwrap();
        assert_eq!(entry(id).state, updates::State::Waiting);
        assert!(w.with_ctx(false, |ctx, _| updates::pulled(ctx, &entry(id))));
        host.silent.set(false);
        // (the page's look and the daily one do the same)
        let gone = if n == 0 { w.with_ctx(false, |ctx, _| updates::check(ctx, &host).unwrap()) } else { recall(&w).unwrap() };
        assert_eq!(gone.iter().map(|e| (e.id, e.state, e.pulled, e.told)).collect::<Vec<_>>(), [(id, updates::State::TakenBack, true, false)]);
        assert!(host.staged().is_empty(), "{:?}", host.staged());
        host.restart();
        assert_eq!(on(&host.folder), ["chair 1.0.0", "lamp 1.0.0"]);
    }
    // one the server has started with stays: its row says what the site says
    let mv = w.publish(new("lamps", "1.4.0", &["lamp", "chair"]));
    let (found, view, _) = w.said(&host, "lamps");
    history(&w.onto_update(&host, &found, &view, false).unwrap());
    host.restart();
    w.take_back("lamps", &mv, "removed");
    w.check();
    assert!(recall(&w).unwrap().is_empty());
    assert_eq!(on(&host.folder), ["chair 1.4.0", "lamp 1.4.0"]);
}

#[test]
fn a_server_never_goes_back_to_a_version_pulled_since() {
    let mut w = world("server-back-pulled");
    let to = w.server();
    let host = Staging::elsewhere(&w, &to);
    let first = w.publish(new("lamps", "1.0.0", &["lamp"]));
    starts_with(&w, &host, "lamps");
    w.publish(new("lamps", "1.1.0", &["lamp"]));
    let id = starts_with(&w, &host, "lamps");
    let preview = |w: &World| w.with_ctx(false, |ctx, _| updates::preview(ctx, &host, id));
    assert!(preview(&w).is_ok());
    w.take_back("lamps", &first, "removed");
    w.check();
    // (a rented server's page asks the same before it puts its backup back)
    // (a download of one mod goes by its title on the site)
    let no = preview(&w).unwrap_err();
    assert_eq!(no.detail.unwrap(), json!({"reason": "pulled", "name": "LAMPS", "version": "1.0.0"}));
    let no = w.with_ctx(false, |ctx, _| updates::go_back(ctx, &host, id, updates::SettingsChoice::Keep, &mut NoProgress)).unwrap_err();
    assert_eq!(no.detail.unwrap()["reason"], "pulled");
    assert!(host.staged().is_empty());

    // and one that was written into a stopped server's folder is not taken back to it either
    let mut w = world("server-take-back-pulled");
    let to = w.server();
    let first = w.publish(new("lamps", "1.0.0", &["lamp"]));
    w.onto(&to, "lamps", AddOptions::default()).unwrap();
    w.publish(new("lamps", "1.1.0", &["lamp"]));
    let host = Live::new(to.clone());
    let (found, view, _) = w.said(&host, "lamps");
    let id = history(&w.onto_update(&host, &found, &view, false).unwrap());
    w.take_back("lamps", &first, "removed");
    w.check();
    let no = w.with_ctx(false, |ctx, _| updates::take_back(ctx, &host, id, &mut NoProgress)).unwrap_err();
    assert_eq!(no.detail.unwrap()["reason"], "pulled");
    assert_eq!(on(&to.dir.unwrap()), ["lamp 1.1.0"]);
}

/// The update of `lamp` on a server, after a check.
fn planned(w: &World, host: &dyn Host, id: &str) -> crate::updates::apply::Plan {
    let wanted = w.wanted(&[id]);
    w.with_ctx(false, |ctx, _| updates::plan(ctx, host, &wanted, &mut NoProgress).unwrap())
}

#[test]
fn a_part_that_was_put_there_by_hand_keeps_its_download_as_it_is() {
    let mut w = world("server-hand-part");
    let to = w.server();
    let folder = to.dir.clone().unwrap();
    w.publish(new("lamps", "1.0.0", &["lamp", "chair"]));
    w.onto(&to, "lamps", AddOptions::default()).unwrap();
    std::fs::remove_file(folder.join("kiln/mods/chair/.kiln-source.json")).unwrap();
    w.publish(new("lamps", "1.1.0", &["lamp", "chair"]));
    let host = Live::new(to.clone());
    let had = w.downloads();
    let plan = planned(&w, &host, "lamp");
    assert!(plan.groups.is_empty() && plan.download_bytes == 0, "{plan:?}");
    let mut why: Vec<_> = plan.blocked.iter().map(|b| (b.id.as_str(), b.why)).collect();
    why.sort_by_key(|(id, _)| *id);
    assert_eq!(why, [("chair", crate::updates::apply::Why::ByHand), ("lamp", crate::updates::apply::Why::Unavailable)]);
    assert_eq!(w.downloads(), had);
    assert_eq!(on(&folder), ["chair 1.0.0", "lamp 1.0.0"]);
}

#[test]
fn a_part_the_new_version_dropped_stays_while_a_mod_put_there_by_hand_needs_it() {
    let mut w = world("server-hand-needs");
    let to = w.server();
    let folder = to.dir.clone().unwrap();
    w.publish(new("lamps", "1.0.0", &["lamp", "chair"]));
    w.onto(&to, "lamps", AddOptions::default()).unwrap();
    write(&folder.join("kiln/mods/table/kiln.mod.json"), json!({"id": "table", "name": "Table", "version": "3.0.0", "apiVersion": "0.2",
        "side": "both", "entryAssembly": "M.dll", "dependencies": {"chair": "*"}}).to_string().as_bytes());
    write(&folder.join("kiln/mods/table/M.dll"), b"table");
    w.publish(new("lamps", "1.1.0", &["lamp"]));
    let host = Live::new(to.clone());
    let plan = planned(&w, &host, "lamp");
    let fetched = w.with_ctx(false, |ctx, _| updates::fetch(ctx, &host, &plan, None, &mut NoProgress).unwrap());
    assert!(fetched.ready.is_empty(), "{:?}", fetched.ready);
    assert!(fetched.failed[0].error.message.contains("no longer has CHAIR"), "{:?}", fetched.failed[0].error);
}

#[test]
fn a_dropped_part_can_come_back_or_nothing_changes() {
    let mut w = world("server-dropped-back");
    let to = w.server();
    let folder = to.dir.clone().unwrap();
    // (the launcher knows this server)
    write(&w.b.dirs.root.join("servers/local.json"), &serde_json::to_vec(&to).unwrap());
    w.publish(new("lamps", "1.0.0", &["lamp", "chair"]));
    w.onto(&to, "lamps", AddOptions::default()).unwrap();
    w.publish(new("lamps", "1.1.0", &["lamp"]));
    let host = Live::new(to.clone());
    let (found, view, _) = w.said(&host, "lamps");
    let id = history(&w.onto_update(&host, &found, &view, false).unwrap());
    assert_eq!(on(&folder), ["lamp 1.1.0"]);
    // Clean up leaves it: the server's backup has only what was replaced
    let unused = crate::library::unused(&w.b.dirs).unwrap();
    assert!(unused.iter().all(|r| r.id != "chair"), "{unused:?}");
    // gone all the same (the player removed it): nothing changes, not half of it
    let chair = updates::entries(&w.b.dirs, &to).unwrap()[0].mods.iter().find(|m| m.removed).unwrap().to.clone();
    let lost = w.b.dirs.root.join("lost");
    let kept = crate::library::path_of(&w.b.dirs, &chair).unwrap().parent().unwrap().to_path_buf();
    std::fs::rename(&kept, &lost).unwrap();
    let take = || w.with_ctx(false, |ctx, _| updates::take_back(ctx, &host, id, &mut NoProgress));
    assert_eq!(take().unwrap_err().code, ErrorCode::NotFound);
    assert_eq!(on(&folder), ["lamp 1.1.0"]);
    std::fs::rename(&lost, &kept).unwrap();
    take().unwrap();
    assert_eq!(on(&folder), ["chair 1.0.0", "lamp 1.0.0"]);
}

#[test]
fn a_dropped_part_with_cheaper_skills_is_asked_about_on_a_server_elsewhere_too() {
    let mut w = world("server-costs");
    let to = w.server();
    w.publish(new("lamps", "1.0.0", &["lamp", "chair"]));
    let host = Staging::elsewhere(&w, &to);
    starts_with(&w, &host, "lamps");
    // (what the Library's copy of the part holds)
    let chair = crate::library::list(&w.b.dirs, None).unwrap().into_iter().find(|e| e.id == "chair").unwrap();
    let chair = crate::library::LibraryRef { kind: chair.kind, id: chair.id.clone(), version: chair.versions[0].version.clone(), hash: chair.versions[0].hash.clone() };
    write(&crate::library::path_of(&w.b.dirs, &chair).unwrap().join("content/skills.json"), br#"{"skills": {"costs": {"all": 0}}}"#);
    w.publish(new("lamps", "1.1.0", &["lamp"]));
    let (found, view, _) = w.said(&host, "lamps");
    w.with_ctx(false, |ctx, site| {
        let plan = server::as_shown_on(ctx, site, &found, &host, &view, false).unwrap().update.unwrap();
        let ready = updates::fetch(ctx, &host, &plan, None, &mut NoProgress).unwrap().ready.remove(0);
        let asks = updates::consent(ctx, &host, &ready).unwrap();
        assert!(asks.len() == 1 && asks[0]["id"] == "chair" && asks[0]["costs"] == true, "{asks:?}");
        assert!(matches!(updates::put(ctx, &host, &ready, false, false, &mut NoProgress).unwrap(), Outcome::Failed(_)));
        assert!(host.staged().is_empty());
        assert!(matches!(updates::put(ctx, &host, &ready, false, true, &mut NoProgress).unwrap(), Outcome::Updated(_)));
    });
}

#[test]
fn same_file_from_manifest_github_on_local_and_remote_server_reports_source() {
    use crate::crucible::catalog::at_once::{self, Ask, Press};
    use crate::crucible::catalog::updates::marks::{self, At, Has};
    use crate::manifest::{ModKind, UpdatesSpec};
    use crate::updates::receipt;
    use crate::updates::status::SourceOrigin;

    let spec = UpdatesSpec::Github { repository: "ember/lamp".into(), tag_pattern: "v{version}".into(), asset: None, channel: Default::default() };

    for kind in ["local", "remote"] {
        let mut w = world(&format!("server-manifest-gh-same-{kind}"));
        let to = with_kiln(&w);
        let zip = zip_with_updates(&["lamp"], "1.15.1", "gh-srv", &[], &[], "server", false, Some("ember/lamp"));
        let (mv, _) = w.publish_bytes(New { side: "server", ..new("lamps", "1.15.1", &["lamp"]) }, zip.clone());
        let refs = w.import_bytes("lamp-srv", &zip);
        receipt::update(&w.b.dirs, |f| { f.accept(ModKind::Kiln, "lamp", &spec, SourceOrigin::Manifest, w.secs()); (true, ()) }).unwrap();
        crate::server::add::add_with(&w.b.dirs, &to, &refs, AddOptions::default(), &mut NoProgress).unwrap();
        w.b.client().check_feed().unwrap();

        let local = Live::new(to.clone());
        let far = Staging::elsewhere(&w, &to);
        let host: &dyn Host = if kind == "local" { &local } else { &far };

        let mark = |w: &World| {
            let id = super::updates_world::id_of("prj_", "lamps");
            w.with_ctx(false, |ctx, site| marks::marks(ctx, site, &At::Server(host), &[id.clone()], &|_| None).unwrap().marks.remove(&id).unwrap())
        };
        assert_eq!(mark(&w).have, Has::Elsewhere, "{kind}");
        let (found, view, plan) = w.said(host, "lamps");
        let json = serde_json::to_value(&view.row).unwrap();
        assert_eq!((&json["row"], &json["from"]), (&json!("same"), &json!("github")), "{kind}: {json}");
        assert_eq!(at_once::press_server(&found, &view, &plan), Press::TakeOver, "{kind}");

        let dl_before = w.downloads();
        // install window path (as_shown) requires confirmation and links without downloading or staging anything
        assert!(w.with_ctx(false, |ctx, site| server::take_over_as_shown_on(ctx, site, &found, host, &view, false)).is_err());
        let linked = if kind == "local" {
            w.with_ctx(false, |ctx, site| server::take_over_on(ctx, site, &found, host).unwrap())
        } else {
            w.with_ctx(false, |ctx, site| server::take_over_as_shown_on(ctx, site, &found, host, &view, true).unwrap())
        };
        assert_eq!(linked, 1, "{kind}");
        assert_eq!(w.downloads(), dl_before, "{kind}: no download");
        assert!(far.staged().is_empty(), "{kind}: nothing staged on remote server");
        let m = mark(&w);
        assert_eq!((m.have, m.version_id.as_deref(), m.update), (Has::Installed, Some(mv.as_str()), false), "{kind}: {m:?}");
        let (found2, view2, plan2) = w.said(host, "lamps");
        assert_eq!(at_once::press_server(&found2, &view2, &plan2), Press::Have, "{kind}");

        // later version on kiln.nexus is offered as an update for the server
        w.publish(New { side: "server", ..new("lamps", "1.16.0", &["lamp"]) });
        w.b.client().check_feed().unwrap();
        let m = mark(&w);
        assert_eq!((m.have, m.update, m.offer.as_ref().map(|o| o.version.as_str())), (Has::Installed, true, Some("1.16.0")), "{kind}: {m:?}");
        let (_, view3, _) = w.said(host, "lamps");
        assert_eq!((view3.row, view3.update), (Row::Older { have: "1.15.1".into() }, true), "{kind}");
    }

    // manual source on a server with same bytes still asks first
    let mut w = world("server-manual-same");
    let to = with_kiln(&w);
    let zip = zip_with_updates(&["lamp"], "1.15.1", "gh-srv-man", &[], &[], "server", false, Some("ember/lamp"));
    w.publish_bytes(New { side: "server", ..new("lamps", "1.15.1", &["lamp"]) }, zip.clone());
    let refs = w.import_bytes("lamp-srv-man", &zip);
    receipt::set_manual_source(&w.b.dirs, ModKind::Kiln, "lamp", &spec, true, w.secs()).unwrap();
    crate::server::add::add_with(&w.b.dirs, &to, &refs, AddOptions::default(), &mut NoProgress).unwrap();
    let host = Live::new(to);
    let (found, view, plan) = w.said(&host, "lamps");
    assert_eq!(at_once::press_server(&found, &view, &plan), Press::Ask(Ask::Elsewhere));
}
