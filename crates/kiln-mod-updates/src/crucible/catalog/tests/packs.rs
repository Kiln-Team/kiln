//! A pack's linked mods taken from the site ([`crate::crucible::catalog::packs`]), against the fake site: looked up by
//! the version the pack names, checked against the record and the pack, refused as a version taken back is.

use super::site::ok;
use super::updates_world::{New, World, new, world};
use super::*;
use crate::crucible::catalog::Want;
use crate::crucible::catalog::packs::{Connect, PackSource};
use crate::crucible::catalog::updates::ledger::Ledger;
use crate::crucible::catalog::updates::{How, Site as Nexus, record_install};
use crate::modpack::studio;
use crate::updates::receipt::{ReceiptProvider, SourceReceipt};
use crate::library::{self, LibraryRef};
use crate::modpack::ModpackSource;
use crate::modpack::linked;
use crate::modpack::pack::{self, InstallRequest, PackIndex};
use crate::manifest::ModKind;
use crate::task::{NoProgress, Progress};
use crate::{ErrorCode, profile};
use serde_json::{Value, json};
use std::io::Write;
use std::path::PathBuf;
use std::rc::Rc;
use std::sync::Arc;
use std::sync::atomic::{AtomicI64, Ordering};

/// The site as this test's launcher asks it.
struct Fake {
    site: Arc<super::site::Site>,
    clock: Arc<AtomicI64>,
}

impl Connect for Fake {
    fn site<'a>(&'a self, dirs: &'a DataDirs) -> Nexus<'a> {
        let clock = self.clock.clone();
        Nexus::new(Client::new(dirs, &*self.site, &*self.site, &*self.site)
            .with_keys_for_tests(test_keys())
            .with_clock_for_tests(move || clock.load(Ordering::SeqCst))
            .with_version_for_tests("0.2.0-dev.33.26"))
    }
}

/// A published version and what a pack made from its file names.
struct Published {
    mv: String,
    project: String,
    mods: Vec<LibraryRef>,
    sha256: String,
    size: u64,
}

/// Publishes `project` `version` holding `mods`; its file as a maker's Library took it.
fn publish(w: &mut World, project: &'static str, version: &str, mods: &'static [&'static str]) -> Published {
    publish_as(w, new(project, version, mods), mods).0
}

/// (the version, how many parts of its file the maker's Library left out)
fn publish_as(w: &mut World, v: New, mods: &'static [&'static str]) -> (Published, usize) {
    let (project, version) = (v.project.to_string(), v.version.to_string());
    let mv = w.publish(v);
    let client = w.b.client();
    let record = client.record(&Want { id: &mv, project: None, exact: true }).unwrap();
    let file = client.download(&record, 0, &mut NoProgress).unwrap();
    let maker = DataDirs::at(w.b.dirs.root.parent().unwrap().join(format!("maker-{project}-{version}")));
    let done = library::import(&maker, &[file], &mut NoProgress).unwrap();
    let mods = mods.iter().map(|m| done.imported.iter().find(|r| r.id == *m).unwrap().clone()).collect();
    (Published { mv, project, mods, sha256: record.primary().sha256.clone(), size: record.primary().size }, done.skipped.len())
}

/// The entry of one of a published version's mods, as a pack writes it.
fn entry(p: &Published, r: &LibraryRef) -> Value {
    json!({ "kind": "kiln", "id": r.id, "version": r.version, "path": format!("mods/kiln/{}", r.id), "hash": r.hash, "name": r.id.to_uppercase(),
        "source": { "type": "kiln.nexus", "project": p.project, "version": p.mv, "sha256": p.sha256, "size": p.size } })
}

/// A .kilnpack of format 3 with these entries (it carries nothing).
fn pack_of(w: &World, name: &str, mods: Vec<Value>) -> PathBuf {
    let at = w.b.dirs.root.parent().unwrap().join(format!("{name}.kilnpack"));
    let ix = json!({ "format": 3, "kind": "pack", "id": "evening", "name": "Evening", "version": "1.0.0", "mods": mods });
    let ix: PackIndex = serde_json::from_value(ix).unwrap();
    pack::check_index(&ix).unwrap();
    let mut z = zip::ZipWriter::new(std::fs::File::create(&at).unwrap());
    z.start_file("kiln-modpack.json", zip::write::SimpleFileOptions::default()).unwrap();
    z.write_all(&serde_json::to_vec_pretty(&ix).unwrap()).unwrap();
    z.finish().unwrap();
    at
}

/// A player's data folder (nothing of the maker's or of the world's in it).
pub(super) fn player(w: &World, name: &str) -> DataDirs {
    DataDirs::at(w.b.dirs.root.parent().unwrap().join(format!("player-{name}")))
}

pub(super) fn source(w: &World, dirs: &DataDirs) -> Rc<PackSource> {
    PackSource::new(dirs, Fake { site: w.b.site.clone(), clock: w.b.clock.clone() })
}

pub(super) fn install(s: &Rc<PackSource>, dirs: &DataDirs, file: &std::path::Path) -> crate::Result<pack::InstallResult> {
    let req = InstallRequest { source: ModpackSource::Path { path: file.to_path_buf(), sha256: None }, consent: true, allow_http: false, name: None,
        optional: Default::default(), activate: None };
    linked::with_linked(Some(s.clone()), || pack::install(dirs, None, &req, &mut NoProgress))
}

/// How many files were asked of the file host.
fn downloads(w: &World) -> usize {
    w.b.site.seen().iter().filter(|r| r.url.starts_with("https://cdn.frostdev.io/f/")).count()
}

fn empty(dirs: &DataDirs) -> bool {
    library::list(dirs, None).unwrap().is_empty() && pack::instances(dirs).unwrap().is_empty()
}

#[test]
fn a_pack_takes_a_linked_file_with_a_part_that_the_import_leaves_out() {
    let mut w = world("pack-left-out");
    let (lamps, left_out) = publish_as(&mut w, New { left_out: true, ..new("lamps", "1.0.0", &["lamps"]) }, &["lamps"]);
    assert_eq!(left_out, 1);
    let dirs = player(&w, "l");
    let file = pack_of(&w, "left-out", vec![entry(&lamps, &lamps.mods[0])]);
    install(&source(&w, &dirs), &dirs, &file).unwrap();
    assert_eq!(library::list(&dirs, None).unwrap().iter().map(|m| m.id.as_str()).collect::<Vec<_>>(), ["lamps"]);
}

#[test]
fn looking_up_stops_between_two_mods_when_the_task_is_canceled() {
    let mut w = world("pack-cancel");
    let lamps = publish(&mut w, "lamps", "1.9.0", &["lamps"]);
    let dirs = player(&w, "c");
    let m: pack::PackMod = serde_json::from_value(entry(&lamps, &lamps.mods[0])).unwrap();
    let needs = [linked::Need { m: &m, had: false }];
    w.b.site.forget();
    let e = linked::LinkedSource::look(&*source(&w, &dirs), "Evening", &needs, &|| true).unwrap_err();
    assert_eq!(e.code, ErrorCode::Canceled, "{e:?}");
    assert_eq!(w.b.site.urls(), Vec::<String>::new());
}

#[test]
fn a_linked_mod_for_adults_has_the_label_also_when_only_the_signed_list_says_so() {
    let mut w = world("packs-adult");
    let lamps = publish(&mut w, "lamps", "1.9.0", &["lamps"]);
    let kit = publish(&mut w, "kit", "2.0.0", &["axe", "saw"]);
    w.projects.get_mut("kit").unwrap().adult = true;
    w.serve();
    let file = pack_of(&w, "p", vec![entry(&lamps, &lamps.mods[0]), entry(&kit, &kit.mods[0]), entry(&kit, &kit.mods[1])]);
    let dirs = player(&w, "a");
    let s = source(&w, &dirs);
    let labels = |s: &Rc<PackSource>| {
        let seen = linked::with_linked(Some(s.clone()), || pack::inspect(&dirs, &file, None)).unwrap().linked.unwrap();
        seen.pages.iter().map(|p| (p.id.clone(), p.adult)).collect::<Vec<_>>()
    };
    let want = [("lamps", false), ("axe", true), ("saw", true)].map(|(id, adult)| (id.to_string(), adult));
    assert_eq!(labels(&s), want);
    // all of it in the Library: nothing is looked up, the page's window still says it
    install(&s, &dirs, &file).unwrap();
    assert_eq!(labels(&source(&w, &dirs)), want);
}

#[test]
fn a_linked_pack_installs_from_the_site_one_download_for_each_version() {
    let mut w = world("packs-healthy");
    let lamps = publish(&mut w, "lamps", "1.9.0", &["lamps"]);
    let kit = publish(&mut w, "kit", "2.0.0", &["axe", "saw"]);
    let file = pack_of(&w, "p", vec![entry(&lamps, &lamps.mods[0]), entry(&kit, &kit.mods[0]), entry(&kit, &kit.mods[1])]);
    let dirs = player(&w, "a");
    w.b.site.forget();

    let s = source(&w, &dirs);
    let seen = linked::with_linked(Some(s.clone()), || pack::inspect(&dirs, &file, None)).unwrap().linked.unwrap();
    assert_eq!((seen.count, seen.missing, seen.download, seen.fetches), (3, 3, lamps.size + kit.size, true), "{seen:?}");
    assert!(seen.cant.is_empty() && seen.problem.is_none(), "{seen:?}");
    assert_eq!(downloads(&w), 0, "the window downloads nothing");
    // each with its page, and who makes it
    assert_eq!(seen.pages.len(), 3, "{seen:?}");
    assert!(seen.pages.iter().all(|p| p.maker.is_some() && p.page.starts_with("https://kiln.nexus/mods/")), "{seen:?}");

    let done = install(&s, &dirs, &file).unwrap();
    assert_eq!(downloads(&w), 2, "one for each version");
    assert_eq!(done.profile.mods.kiln.iter().map(|m| m.id.as_str()).collect::<Vec<_>>(), ["lamps", "axe", "saw"]);
    // written down as the pack's, counted once for each version
    let ledger = Ledger::read(&dirs);
    for (p, r) in [(&lamps, &lamps.mods[0]), (&kit, &kit.mods[0]), (&kit, &kit.mods[1])] {
        let c = ledger.of(r).unwrap();
        assert_eq!((c.how, c.is(&p.mv)), (How::Pack, true), "{c:?}");
    }
    let mut counted = s.take_installed();
    counted.sort();
    let mut want = vec![lamps.mv.clone(), kit.mv.clone()];
    want.sort();
    assert_eq!(counted, want);
    assert!(s.take_installed().is_empty());

    // the Library has it all: the same pack again downloads nothing, online or not
    install(&source(&w, &dirs), &dirs, &file).unwrap();
    w.b.site.set_down("frostdev.io", true);
    w.b.site.set_down("kiln.nexus", true);
    w.b.site.set_down("cdn.frostdev.io", true);
    w.b.site.forget();
    install(&source(&w, &dirs), &dirs, &file).unwrap();
    assert_eq!(downloads(&w), 0);
    // and a PC that has none of them is told to go online, before anything is written
    let fresh = player(&w, "offline");
    let s = source(&w, &fresh);
    let seen = linked::with_linked(Some(s), || pack::inspect(&fresh, &file, None)).unwrap().linked.unwrap();
    assert_eq!((seen.problem.as_deref(), seen.cant.len(), seen.pages.len()), (Some("offline"), 0, 0), "{seen:?}");
    let e = install(&source(&w, &fresh), &fresh, &file).unwrap_err();
    assert_eq!(e.message, "3 mods still have to come from kiln.nexus: go online to install this pack.");
    assert!(linked::is_about(&e) && empty(&fresh), "{e:?}");
}

#[test]
fn nothing_that_is_not_what_the_pack_and_the_record_both_say_stays() {
    let mut w = world("packs-wrong");
    let lamps = publish(&mut w, "lamps", "1.9.0", &["lamps"]);
    let kit = publish(&mut w, "kit", "2.0.0", &["axe", "saw"]);
    let refused = |w: &World, name: &str, mods: Vec<Value>, says: &str| {
        let file = pack_of(w, name, mods);
        let dirs = player(w, name);
        let e = install(&source(w, &dirs), &dirs, &file).unwrap_err();
        assert!(e.message.contains(says), "{name}: {}", e.message);
        assert!(linked::is_about(&e), "{name}: {e:?}");
        assert!(empty(&dirs), "{name}: {:?}", library::list(&dirs, None).unwrap());
    };
    let changed = |p: &Published, r: &LibraryRef, field: &str, value: Value| {
        let mut e = entry(p, r);
        e["source"][field] = value;
        e
    };
    // another file or size than the record's
    refused(&w, "sha", vec![changed(&lamps, &lamps.mods[0], "sha256", "b".repeat(64).into())], "its file isn't the one the pack names");
    refused(&w, "size", vec![changed(&lamps, &lamps.mods[0], "size", (lamps.size + 1).into())], "its file isn't the one the pack names");
    // a mod that is no part of that file
    let mut stranger = entry(&kit, &kit.mods[0]);
    stranger["id"] = "gamma".into();
    stranger["path"] = "mods/kiln/gamma".into();
    refused(&w, "part", vec![stranger], "its file isn't the one the pack names");
    // another version number or hash than the file holds: found after the download, and nothing of the file stays
    let mut number = entry(&lamps, &lamps.mods[0]);
    number["version"] = "2.0.0".into();
    refused(&w, "number", vec![number], "doesn't hold what the pack names");
    let mut hash = entry(&kit, &kit.mods[1]);
    hash["hash"] = format!("kdh1:{}", "c".repeat(64)).into();
    refused(&w, "hash", vec![entry(&kit, &kit.mods[0]), hash], "doesn't hold what the pack names");
    // the file host sends other bytes: refused by the record's hash
    w.b.site.put(&format!("https://cdn.frostdev.io/f/{}.zip", lamps.sha256), ok(b"not it".to_vec()));
    let file = pack_of(&w, "bytes", vec![entry(&lamps, &lamps.mods[0])]);
    let dirs = player(&w, "bytes");
    let e = install(&source(&w, &dirs), &dirs, &file).unwrap_err();
    assert!(linked::is_about(&e) && empty(&dirs), "{e:?}");
}

#[test]
fn a_version_taken_back_is_not_installed_and_one_taken_back_meanwhile_stops_the_switch() {
    let mut w = world("packs-taken");
    let lamps = publish(&mut w, "lamps", "1.9.0", &["lamps"]);
    let kit = publish(&mut w, "kit", "2.0.0", &["axe"]);
    let file = pack_of(&w, "p", vec![entry(&lamps, &lamps.mods[0]), entry(&kit, &kit.mods[0])]);
    let needs = pack::read(&file, None, None).unwrap().index;
    let needs: Vec<linked::Need> = needs.mods.iter().map(|m| linked::Need { m, had: false }).collect();
    let had: Vec<linked::Need> = needs.iter().map(|n| linked::Need { had: true, ..*n }).collect();

    // healthy: looked up, fetched, nothing against it
    let dirs = player(&w, "a");
    let s = source(&w, &dirs);
    linked::LinkedSource::look(&*s, "Evening", &needs, &|| false).unwrap();
    linked::LinkedSource::fetch(&*s, &dirs, "Evening", &needs, u64::MAX, &mut NoProgress).unwrap();
    linked::LinkedSource::check_again(&*s, "Evening", &needs).unwrap();
    linked::LinkedSource::check_entries(&*s, &lamps.mods).unwrap();

    // withdrawn by its author since: a new install is refused, a profile that has it keeps it
    w.version_page("lamps", &lamps.mv, "withdrawn", w.secs() * 1000, &["lamps"]);
    w.take_back("lamps", &lamps.mv, "withdrawn");
    let e = linked::LinkedSource::check_again(&*s, "Evening", &needs).unwrap_err();
    assert_eq!(e.message, "Nothing was changed: LAMPS can't be had from kiln.nexus now (its author withdrew it).");
    assert_eq!(e.detail.as_ref().unwrap()["reason"], "linked-unavailable");
    linked::LinkedSource::check_again(&*s, "Evening", &had).unwrap();
    linked::LinkedSource::check_entries(&*s, &lamps.mods).unwrap();
    let fresh = player(&w, "withdrawn");
    let e = install(&source(&w, &fresh), &fresh, &file).unwrap_err();
    assert!(e.message.contains("LAMPS 1.9.0: its author withdrew it") && empty(&fresh), "{}", e.message);
    // the window says so before: nothing of it would download
    let seen = linked::with_linked(Some(source(&w, &fresh)), || pack::inspect(&fresh, &file, None)).unwrap().linked.unwrap();
    assert_eq!(seen.cant.iter().map(|c| (c.id.as_str(), c.why.as_str())).collect::<Vec<_>>(), [("lamps", "withdrawn")]);
    assert_eq!(seen.download, kit.size);

    // taken down: refused for both, and kept off a server
    w.take_back("kit", &kit.mv, "removed");
    let e = linked::LinkedSource::check_again(&*s, "Evening", &had).unwrap_err();
    assert!(e.message.contains("AXE") && e.message.contains("it was taken down"), "{}", e.message);
    let e = linked::LinkedSource::check_entries(&*s, &kit.mods).unwrap_err();
    assert_eq!(e.code, ErrorCode::Refused);
    let detail = e.detail.unwrap();
    assert_eq!((detail["reason"].as_str(), detail["id"].as_str(), detail["version"].as_str()), (Some("linked-down"), Some("axe"), Some("2.0.0")));
    let fresh = player(&w, "removed");
    let e = install(&source(&w, &fresh), &fresh, &file).unwrap_err();
    assert!(e.message.contains("AXE 2.0.0: it was taken down") && e.message.contains("LAMPS 1.9.0: its author withdrew it"), "all at once: {}", e.message);
    assert!(empty(&fresh));
    assert_eq!(profile::list(&fresh).unwrap().len(), 0);
}

#[test]
fn a_pack_never_decides_where_a_copy_the_player_had_comes_from() {
    let mut w = world("packs-theirs");
    let kit = publish(&mut w, "kit", "2.0.0", &["axe", "saw"]);
    let old = publish(&mut w, "lamps", "1.9.0", &["lamps"]);
    let dirs = player(&w, "a");
    // the player's own axe, the very same files, from somewhere else; and lamps from its page on the site
    let axe = downloaded(&w, &dirs, &kit, false).into_iter().find(|r| r.id == "axe").unwrap();
    library::remove(&dirs, &kit.mods[1], false).unwrap();
    let theirs = "7".repeat(64);
    crate::updates::receipt::update(&dirs, |f| {
        f.bind_archive(std::slice::from_ref(&axe), &theirs);
        (true, ())
    }).unwrap();
    let lamps = downloaded(&w, &dirs, &old, true);
    // a pack whose file turns out wrong changes nothing of it either
    let mut wrong = entry(&kit, &kit.mods[1]);
    wrong["hash"] = format!("kdh1:{}", "c".repeat(64)).into();
    let e = install(&source(&w, &dirs), &dirs, &pack_of(&w, "wrong", vec![wrong])).unwrap_err();
    assert_eq!(e.detail.as_ref().unwrap()["reason"], "linked-wrong", "{e:?}");
    let has = |id: &str| library::list(&dirs, None).unwrap().iter().any(|e| e.id == id);
    assert!(has("axe") && !has("saw"));
    assert_eq!(crate::updates::receipt::load(&dirs).unwrap().receipt(&axe).and_then(|r| r.artifact_sha256.clone()), Some(theirs.clone()));
    let file = pack_of(&w, "p", vec![entry(&kit, &kit.mods[0]), entry(&kit, &kit.mods[1]), entry(&old, &old.mods[0])]);
    let done = install(&source(&w, &dirs), &dirs, &file).unwrap();
    assert_eq!(done.profile.mods.kiln.len(), 3);
    let ledger = Ledger::read(&dirs);
    assert!(ledger.of(&axe).is_none(), "nobody said it is that project's: {:?}", ledger.of(&axe));
    assert_eq!(ledger.of(&kit.mods[1]).unwrap().how, How::Pack);
    assert_eq!(ledger.of(&lamps[0]).unwrap().how, How::Install, "from its page, as before");
    let receipts = crate::updates::receipt::load(&dirs).unwrap();
    assert_eq!(receipts.receipt(&axe).and_then(|r| r.artifact_sha256.clone()), Some(theirs), "its own file is still what updates compare");
}

#[test]
fn a_file_that_names_no_id_comes_in_under_the_sites_id() {
    let mut w = world("packs-bare");
    let mv = w.publish(New { kind: "plugin", bare: Some("Lamp.dll"), ..new("lamps", "1.0.0", &["lamp-plugin"]) });
    let client = w.b.client();
    let record = client.record(&Want { id: &mv, project: None, exact: true }).unwrap();
    let dll = crate::pe::build_test_dll(&["kiln_plugin_main"], b"1.0.0 Lamp.dll");
    let at = w.b.dirs.root.parent().unwrap().join("maker/Lamp.dll");
    std::fs::create_dir_all(at.parent().unwrap()).unwrap();
    std::fs::write(&at, dll).unwrap();
    let maker = player(&w, "maker");
    let made = library::import(&maker, &[at], &mut NoProgress).unwrap().imported[0].clone();
    let e = json!({ "kind": "plugin", "id": "lamp-plugin", "version": made.version, "path": "mods/plugin/Lamp.dll", "hash": made.hash, "name": "Lamp",
        "source": { "type": "kiln.nexus", "project": "lamps", "version": mv, "sha256": record.primary().sha256, "size": record.primary().size } });
    let file = pack_of(&w, "p", vec![e]);
    let dirs = player(&w, "a");
    let done = install(&source(&w, &dirs), &dirs, &file).unwrap();
    assert_eq!(done.profile.mods.plugin.iter().map(|m| m.id.as_str()).collect::<Vec<_>>(), ["lamp-plugin"]);
}

#[test]
fn a_file_that_stops_halfway_or_unpacks_to_too_much_leaves_nothing() {
    let mut w = world("packs-halfway");
    let kit = publish(&mut w, "kit", "2.0.0", &["axe", "saw"]);
    let lamps = publish(&mut w, "lamps", "1.9.0", &["lamps"]);
    let file = pack_of(&w, "p", vec![entry(&lamps, &lamps.mods[0]), entry(&kit, &kit.mods[0])]);
    let ix = pack::read(&file, None, None).unwrap().index;
    let needs: Vec<linked::Need> = ix.mods.iter().map(|m| linked::Need { m, had: false }).collect();
    // cancelled at each step there is, until one run gets through: nothing stays, whichever it was, also not when one
    // of the file's two mods was in already
    struct Stops {
        after: u32,
        asked: std::cell::Cell<u32>,
        half: std::rc::Rc<std::cell::Cell<bool>>,
        dirs: DataDirs,
    }
    impl Progress for Stops {
        fn report(&mut self, _: Option<f32>, _: &str) {}
        fn canceled(&self) -> bool {
            self.asked.set(self.asked.get() + 1);
            let stop = self.asked.get() > self.after;
            if stop && library::list(&self.dirs, None).unwrap().len() == 1 {
                self.half.set(true);
            }
            stop
        }
    }
    let half = std::rc::Rc::new(std::cell::Cell::new(false));
    let mut stopped = 0;
    loop {
        let dirs = player(&w, &format!("stop-{stopped}"));
        let s = source(&w, &dirs);
        linked::LinkedSource::look(&*s, "Evening", &needs[1..], &|| false).unwrap();
        let mut stops = Stops { after: stopped, asked: 0.into(), half: half.clone(), dirs: dirs.clone() };
        match linked::LinkedSource::fetch(&*s, &dirs, "Evening", &needs[1..], u64::MAX, &mut stops) {
            Ok(()) => break,
            Err(e) => assert!(e.code == ErrorCode::Canceled && empty(&dirs) && Ledger::read(&dirs).entries.is_empty(), "{stopped}: {e:?}"),
        }
        stopped += 1;
        assert!(stopped < 200, "it never gets through");
    }
    assert!(stopped > 0, "nothing asks whether to stop");
    eprintln!("stopped at {stopped} steps, with one mod in: {}", half.get());

    // the limit counts every mod of a file, also the one the pack doesn't name, and stops the second try as the first
    let dirs = player(&w, "b");
    let s = source(&w, &dirs);
    linked::LinkedSource::look(&*s, "Evening", &needs, &|| false).unwrap();
    linked::LinkedSource::fetch(&*s, &dirs, "Evening", &needs, u64::MAX, &mut NoProgress).unwrap();
    let all: u64 = library::list(&dirs, None).unwrap().iter().flat_map(|e| &e.versions).map(|v| linked::unpacked(&dirs, &LibraryRef { kind: ModKind::Kiln,
        id: v.manifest.as_ref().unwrap()["id"].as_str().unwrap().into(), version: v.version.clone(), hash: v.hash.clone() })).sum();
    for (room, fits) in [(all - 1, false), (all, true)] {
        let dirs = player(&w, &format!("room-{room}"));
        for _ in 0..2 {
            let s = source(&w, &dirs);
            linked::LinkedSource::look(&*s, "Evening", &needs, &|| false).unwrap();
            let got = linked::LinkedSource::fetch(&*s, &dirs, "Evening", &needs, room, &mut NoProgress);
            assert_eq!((got.is_ok(), empty(&dirs)), (fits, !fits), "{got:?}");
            assert_eq!(Ledger::read(&dirs).entries.is_empty(), !fits);
        }
    }
}

#[test]
fn a_pack_dropped_on_a_server_goes_on_without_an_optional_mod_that_is_gone() {
    crate::quick::deadline::run(linked_server_drop);
}

fn linked_server_drop() {
    let mut w = world("packs-dropped");
    let lamps = publish(&mut w, "lamps", "1.9.0", &["lamps"]);
    let kit = publish(&mut w, "kit", "2.0.0", &["axe"]);
    let optional = |on: bool| {
        let mut e = entry(&kit, &kit.mods[0]);
        if on {
            e["dep"] = "optional".into();
            e["default"] = true.into();
        }
        pack_of(&w, if on { "optional" } else { "needed" }, vec![entry(&lamps, &lamps.mods[0]), e])
    };
    let (file, needed) = (optional(true), optional(false));
    let server = w.b.dirs.root.parent().unwrap().join("server");
    std::fs::create_dir_all(&server).unwrap();
    let onto = |w: &World, dirs: &DataDirs, file: &PathBuf| linked::with_linked(Some(source(w, dirs)), ||
        crate::server::add::plan_paths_with(dirs, &server, std::slice::from_ref(file), false, &mut NoProgress)).unwrap();
    let goes = |p: &crate::server::add::ServerAddPlan| p.items.iter().map(|i| i.entry.id.clone()).collect::<Vec<_>>();

    let dirs = player(&w, "well");
    let plan = onto(&w, &dirs, &file);
    assert_eq!((goes(&plan), plan.pack_skipped.len(), plan.skipped.len()), (vec!["lamps".into(), "axe".into()], 0, 0), "{plan:?}");

    w.version_page("kit", &kit.mv, "withdrawn", w.secs() * 1000, &["axe"]);
    w.take_back("kit", &kit.mv, "withdrawn");
    let dirs = player(&w, "gone");
    let plan = onto(&w, &dirs, &file);
    assert_eq!((goes(&plan), plan.skipped.len()), (vec!["lamps".to_string()], 0), "{plan:?}");
    let off: Vec<_> = plan.pack_skipped.iter().map(|s| (s.entry.id.as_str(), s.name.as_str(), s.why, s.reason.is_some())).collect();
    assert_eq!(off, [("axe", "AXE", crate::server::add::PackSkip::Refused, true)]);

    // one the pack needs stops the pack, and nothing of it comes into the Library
    let dirs = player(&w, "needed");
    let plan = onto(&w, &dirs, &needed);
    assert!(goes(&plan).is_empty() && plan.skipped.len() == 1 && empty(&dirs), "{plan:?}");
}

// ------------------------------------------------------------------------------------------- Pack Studio's side

/// The site says whether packs may link.
pub(super) fn links_on(w: &World, on: bool) {
    let mut ix = super::json("index.json");
    if on {
        ix["features"].as_array_mut().unwrap().push("pack-links".into());
    }
    for base in [NEXUS, FROSTDEV] {
        w.b.site.put(&format!("{base}/"), ok(ix.to_string().into_bytes()));
    }
    // an index read moments ago is believed for five minutes
    w.b.advance(6 * 60 * 1000);
}

/// The maker's Library with a published version's mods, as a download from the site leaves them. `noted`: written down
/// as such; else the player brought the file, and Kiln only knows the file's hash.
fn downloaded(w: &World, maker: &DataDirs, p: &Published, noted: bool) -> Vec<LibraryRef> {
    let client = w.b.client();
    let record = client.record(&Want { id: &p.mv, project: None, exact: true }).unwrap();
    let file = client.download(&record, 0, &mut NoProgress).unwrap();
    let done = library::import(maker, &[file], &mut NoProgress).unwrap();
    let refs: Vec<LibraryRef> = p.mods.iter().map(|m| done.imported.iter().chain(&done.existing).find(|r| r.id == m.id).unwrap().clone()).collect();
    if noted {
        record_install(maker, &refs, &record, None, How::Install).unwrap();
    } else {
        crate::updates::receipt::update(maker, |f| {
            f.receipts.extend(refs.iter().map(|r| SourceReceipt { library_ref: r.clone(), provider: ReceiptProvider::Local, destination: String::new(),
                mod_id: r.id.clone(), installed_version: r.version.clone(), release_id: None, tag: None, asset_id: None, artifact_sha256: Some(p.sha256.clone()),
                file_chain_id: None, file_version_id: None, metadata_sha256: None, policy_version: crate::updates::POLICY_VERSION }));
            (true, ())
        }).unwrap();
    }
    refs
}

/// A mod of the maker's own, on no site.
fn by_hand(dirs: &DataDirs, id: &str, version: &str) -> LibraryRef {
    let d = dirs.root.parent().unwrap().join(format!("hand-{id}-{version}/{id}"));
    std::fs::create_dir_all(&d).unwrap();
    std::fs::write(d.join("kiln.mod.json"), format!(r#"{{ "id": "{id}", "version": "{version}", "apiVersion": "0.2", "entryAssembly": "M.dll", "side": "both" }}"#)).unwrap();
    std::fs::write(d.join("M.dll"), format!("{id} {version} by hand")).unwrap();
    library::import(dirs, &[d], &mut NoProgress).unwrap().imported[0].clone()
}

fn put_in_profile(dirs: &DataDirs, pid: &str, refs: &[LibraryRef]) {
    let mut p = profile::get(dirs, pid).unwrap();
    for r in refs {
        p.mods.kiln.retain(|m| m.id != r.id);
        p.mods.kiln.push(profile::ProfileMod { id: r.id.clone(), version: r.version.clone(), hash: r.hash.clone(), enabled: true });
    }
    profile::save(dirs, &p).unwrap();
}

fn studio_of(maker: &DataDirs, refs: &[LibraryRef]) -> studio::Studio {
    let pid = profile::create(maker, "Evening", None).unwrap().id;
    put_in_profile(maker, &pid, refs);
    studio::create(maker, &studio::NewPack { name: "Evening".into(), from: Some(pid), id: None }).unwrap()
}

fn mod_of<'a>(st: &'a studio::Studio, id: &str) -> &'a studio::StudioMod {
    st.mods.iter().find(|m| m.id == id).unwrap()
}

pub(super) fn with_site<T>(w: &World, dirs: &DataDirs, f: impl FnOnce() -> T) -> T {
    linked::with_linked(Some(source(w, dirs)), f)
}

#[test]
fn a_studio_pack_links_the_mods_whose_copy_is_a_version_of_the_site() {
    let mut w = world("studio-links");
    let lamps = publish(&mut w, "lamps", "1.9.0", &["lamps"]);
    let kit = publish(&mut w, "kit", "2.0.0", &["axe", "saw"]);
    let maker = player(&w, "maker");
    let mut refs = downloaded(&w, &maker, &lamps, true);
    refs.extend(downloaded(&w, &maker, &kit, false));
    refs.push(by_hand(&maker, "mine", "1.0.0"));
    let st = studio_of(&maker, &refs);
    assert!(st.mods.iter().all(|m| !m.link && m.linked.is_none()));

    // not while the site does not say so
    links_on(&w, false);
    let seen = with_site(&w, &maker, || studio::links(&maker, &st.dir)).unwrap();
    assert_eq!((seen.offered, seen.can.len()), (false, 0));

    links_on(&w, true);
    let seen = with_site(&w, &maker, || studio::links(&maker, &st.dir)).unwrap();
    assert!(seen.offered);
    assert_eq!(seen.can, ["kiln/lamps", "kiln/axe", "kiln/saw"], "by its record, or by its file");
    assert!(seen.studio.mods.iter().all(|m| !m.link), "in the pack until the maker says");

    let st = with_site(&w, &maker, || studio::set_links(&maker, &st.dir, &seen.can, true)).unwrap();
    let s = mod_of(&st, "lamps").linked.clone().unwrap();
    assert_eq!((s.kind.as_str(), s.project.as_str(), s.version.as_str(), s.sha256.as_str(), s.size), ("kiln.nexus", "lamps", lamps.mv.as_str(), lamps.sha256.as_str(), lamps.size));
    assert_eq!(mod_of(&st, "axe").linked.as_ref().map(|s| s.version.as_str()), Some(kit.mv.as_str()));
    assert!(mod_of(&st, "mine").linked.is_none());
    // no credit is asked for a linked mod
    let needs = studio::public_needs(&st);
    assert!(needs[0].starts_with("credits for ") && !needs[0].contains(',') && needs[0].to_lowercase().contains("mine"), "{needs:?}");

    // format 3, none of the linked mods' files, and at least the first Kiln that installs it
    let built = studio::build(&maker, &st.dir, None, &mut NoProgress).unwrap();
    assert_eq!(built.index.format, 3);
    let asks = built.index.kiln.clone().unwrap();
    assert_eq!(asks, format!(">={}-beta", pack::links_floor(false)));
    assert!(!pack::kiln_takes(&asks, "0.2.0-dev.33.26"));
    let names: Vec<String> = zip::ZipArchive::new(std::fs::File::open(&built.file).unwrap()).unwrap().file_names().filter_map(std::result::Result::ok).map(|n| n.into_owned()).collect();
    assert!(names.iter().any(|n| n.starts_with("mods/kiln/mine/")), "{names:?}");
    assert!(!names.iter().any(|n| ["lamps", "axe", "saw"].iter().any(|id| n.starts_with(&format!("mods/kiln/{id}/")))), "{names:?}");
    // and a player gets all of it, from the first Kiln on that installs it (this source may still be an earlier one)
    let dirs = player(&w, "b");
    let before = downloads(&w);
    let done = install(&source(&w, &dirs), &dirs, &built.file);
    if pack::kiln_takes(&asks, crate::version()) {
        assert_eq!(done.unwrap().profile.mods.kiln.len(), 4);
        // "Test this pack" has the linked mods in the maker's Library: nothing is downloaded
        let before = downloads(&w);
        let tried = with_site(&w, &maker, || studio::test(&maker, &st.dir, None, &mut NoProgress)).unwrap();
        assert_eq!((tried.profile.mods.kiln.len(), downloads(&w)), (4, before));
        studio::test_end(&maker, &st.dir, None).unwrap();
    } else {
        assert_eq!(done.unwrap_err().message, format!("This pack needs Kiln {asks}. Update Kiln first."));
        assert!(empty(&dirs) && downloads(&w) == before);
    }

    // back into the pack: format 2 again
    let st = studio::set_links(&maker, &st.dir, &seen.can, false).unwrap();
    assert!(st.source.links.is_empty());
    let built = studio::build(&maker, &st.dir, None, &mut NoProgress).unwrap();
    assert_eq!(built.index.format, 2);
    assert!(built.index.mods.iter().all(|m| m.source.is_none()));
}

#[test]
fn a_mod_whose_author_wants_it_in_no_pack_is_named_and_only_the_maker_links_it() {
    let mut w = world("studio-leave");
    let lamps = publish(&mut w, "lamps", "1.9.0", &["lamps"]);
    let kit = publish(&mut w, "kit", "2.0.0", &["axe", "saw"]);
    let maker = player(&w, "maker");
    let mut refs = downloaded(&w, &maker, &lamps, true);
    refs.extend(downloaded(&w, &maker, &kit, false));
    refs.push(by_hand(&maker, "mine", "1.0.0"));
    let st = studio_of(&maker, &refs);
    w.projects.get_mut("kit").unwrap().no_packs = true;
    w.serve();

    links_on(&w, true);
    let seen = with_site(&w, &maker, || studio::links(&maker, &st.dir)).unwrap();
    // both of the file's mods, whether known by the record or by the file; a mod of no site is not guessed at
    assert_eq!(seen.leave, ["kiln/axe", "kiln/saw"]);
    assert_eq!(seen.can, ["kiln/lamps", "kiln/axe", "kiln/saw"], "the maker may still choose: the mod may be theirs");
    assert!(seen.studio.mods.iter().all(|m| !m.link), "nothing links by itself");
    let st = with_site(&w, &maker, || studio::set_links(&maker, &st.dir, &["kiln/axe".to_string()], true)).unwrap();
    assert!(mod_of(&st, "axe").linked.is_some(), "chosen, it is linked");

    // said with links off too: the site refuses such a mod's file as well
    links_on(&w, false);
    let dir = st.dir.clone();
    let st = with_site(&w, &maker, || studio::set_links(&maker, &dir, &["kiln/axe".to_string()], false)).unwrap();
    let seen = with_site(&w, &maker, || studio::links(&maker, &st.dir)).unwrap();
    assert_eq!((seen.offered, seen.can.len(), seen.leave.len()), (false, 0, 2));
}

#[test]
fn a_link_survives_an_update_of_the_mod_or_says_it_goes_into_the_pack() {
    let mut w = world("studio-update");
    let lamps = publish(&mut w, "lamps", "1.9.0", &["lamps"]);
    let maker = player(&w, "maker");
    let st = studio_of(&maker, &downloaded(&w, &maker, &lamps, true));
    let dir = st.dir.clone();
    let pid = st.source.profile.clone();
    links_on(&w, true);
    with_site(&w, &maker, || studio::set_links(&maker, &dir, &["kiln/lamps".to_string()], true)).unwrap();

    // the maker's copy gets a new version: looked up again, linked to that one
    let lamps2 = publish(&mut w, "lamps", "2.0.0", &["lamps"]);
    put_in_profile(&maker, &pid, &downloaded(&w, &maker, &lamps2, true));
    let st = studio::open(&maker, &dir).unwrap();
    assert!(mod_of(&st, "lamps").link && mod_of(&st, "lamps").linked.is_none(), "not looked up yet");
    let st = with_site(&w, &maker, || studio::links(&maker, &dir)).unwrap().studio;
    assert_eq!(mod_of(&st, "lamps").linked.as_ref().map(|s| s.version.as_str()), Some(lamps2.mv.as_str()));

    // offline, what was found stands: the pack builds with it, and nothing is changed
    for host in ["frostdev.io", "kiln.nexus", "cdn.frostdev.io"] {
        w.b.site.set_down(host, true);
    }
    assert_eq!(studio::build(&maker, &dir, None, &mut NoProgress).unwrap().index.format, 3);
    w.b.advance(2 * HOUR * 24);
    assert!(with_site(&w, &maker, || studio::links(&maker, &dir)).is_err());
    assert!(mod_of(&studio::open(&maker, &dir).unwrap(), "lamps").linked.is_some());
    for host in ["frostdev.io", "kiln.nexus", "cdn.frostdev.io"] {
        w.b.site.set_down(host, false);
    }

    // its author withdraws it: publishing says once that it goes into the pack now
    w.version_page("lamps", &lamps2.mv, "withdrawn", w.secs() * 1000, &["lamps"]);
    w.take_back("lamps", &lamps2.mv, "withdrawn");
    let ep = crate::crucible::Endpoints::production();
    let c = crate::crucible::Crucible::new(&ep, &*w.b.site, "0.2.0-dev").with_session(Some("key".into()));
    let req = crate::crucible::publish::PublishRequest { version: "1.0.0".into(), ..Default::default() };
    let e = with_site(&w, &maker, || crate::crucible::publish::publish(&maker, &c, &dir, &req, None, &mut NoProgress)).unwrap_err();
    assert!(e.message.contains("can't be linked any more"), "{}", e.message);
    let st = studio::open(&maker, &dir).unwrap();
    assert!(mod_of(&st, "lamps").link && mod_of(&st, "lamps").linked.is_none());

    // a copy that is on no site goes into the pack, and the build says so
    put_in_profile(&maker, &pid, &[by_hand(&maker, "lamps", "3.0.0")]);
    let st = with_site(&w, &maker, || studio::links(&maker, &dir)).unwrap().studio;
    assert!(mod_of(&st, "lamps").link && mod_of(&st, "lamps").linked.is_none());
    let built = studio::build(&maker, &dir, None, &mut NoProgress).unwrap();
    assert_eq!(built.index.format, 2);
    assert!(built.notes.iter().any(|n| n.contains("goes into the pack")), "{:?}", built.notes);
}
