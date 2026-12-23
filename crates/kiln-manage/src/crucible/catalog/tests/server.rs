//! A mod's link on a server that has an older copy, or on a server on another computer: the update's own way
//! (`updates::apply::server`) with the site's rules of trust, and the automatic updates of a server from the site.

use super::updates_world::*;
use super::*;
use crate::crucible::catalog::install::{Found, Row};
use crate::game::{GameInstall, GameKind, PathMode, Platform};
use crate::crucible::catalog::server::{self, ServerPlan, ServerView};
use crate::server::add::AddOptions;
use crate::server::instance::ServerInstance;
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
struct Staging {
    instance: ServerInstance,
    folder: PathBuf,
    silent: Cell<bool>,
    /// The version of Kiln its Kiln.Admin says.
    kiln: String,
}

/// This build's runtime bundle, as the world has it in its Library.
fn bundle(w: &World) -> crate::bundle::RuntimeBundle {
    crate::bundle::list(&w.b.dirs).unwrap().remove(0)
}

/// A server on this PC with that Kiln installed in it, so a version's fit is known.
fn with_kiln(w: &World) -> ServerInstance {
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
    fn here(w: &World, on: &ServerInstance) -> Staging {
        Staging { instance: on.clone(), folder: on.dir.clone().unwrap(), silent: Cell::new(false), kiln: bundle(w).version }
    }

    /// The same folder as a server on another computer: nothing of it is read but through Kiln.Admin.
    fn elsewhere(w: &World, on: &ServerInstance) -> Staging {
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

    fn restart(&self) {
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
fn on(folder: &Path) -> Vec<String> {
    let mut v: Vec<String> = names(&folder.join("kiln/mods")).iter().map(|f| {
        let m = read_json(&folder.join("kiln/mods").join(f).join("kiln.mod.json")).unwrap();
        format!("{} {}", m["id"].as_str().unwrap(), m["version"].as_str().unwrap())
    }).collect();
    v.sort();
    v
}

impl World {
    /// The window for that server.
    fn said(&self, host: &dyn Host, slug: &str) -> (Box<Found>, ServerView, ServerPlan) {
        let found = self.found(slug, None);
        let (view, plan) = self.with_ctx(false, |ctx, site| server::view_on(ctx, site, &found, host).unwrap());
        (found, view, plan)
    }

    /// The window's button.
    fn onto_update(&self, host: &dyn Host, found: &Found, said: &ServerView, yes: bool) -> Result<Vec<Outcome>> {
        self.with_ctx(false, |ctx, site| {
            let plan = server::as_shown_on(ctx, site, found, host, said, yes)?.update.expect("the update's way");
            let fetched = updates::fetch(ctx, host, &plan, None, &mut NoProgress)?;
            assert!(fetched.failed.is_empty(), "{:?}", fetched.failed);
            fetched.ready.iter().map(|r| updates::put(ctx, host, r, false, false, &mut NoProgress)).collect()
        })
    }
}

fn history(outcomes: &[Outcome]) -> u64 {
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

    // the Kiln there is too old for the next one
    w.publish(New { api: ">=0.3.0", ..new("lamps", "2.0.0", &["lamp"]) });
    let (_, view, plan) = w.said(&host, "lamps");
    assert!(matches!(view.row, Row::NeedsKiln { .. }) && plan.is_empty(), "{view:?}");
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

    // not a day old yet, and the server's switch is off
    w.publish(New { age: 23 * HOUR, ..of_server("1.1.0") });
    assert!(pass(&w, &host).updated.is_empty());
    choice::set_server(&w.b.dirs, &to.id, true).unwrap();
    let report = pass(&w, &host);
    assert!(waits(&report, Rule::TooNew), "{report:?}");
    assert_eq!(on(&folder), had);
    // two hours later it is, and goes
    w.b.advance(2 * HOUR);
    w.serve();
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
