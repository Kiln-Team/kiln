//! A pack's linked mods taken from the site ([`crate::crucible::catalog::packs`]), against the fake site: looked up by
//! the version the pack names, checked against the record and the pack, refused as a version taken back is.

use super::site::ok;
use super::updates_world::{World, new, world};
use super::*;
use crate::crucible::catalog::Want;
use crate::crucible::catalog::packs::{Connect, PackSource};
use crate::crucible::catalog::updates::ledger::Ledger;
use crate::crucible::catalog::updates::{How, Site as Nexus};
use crate::library::{self, LibraryRef};
use crate::modpack::ModpackSource;
use crate::modpack::linked;
use crate::modpack::pack::{self, InstallRequest, PackIndex};
use crate::task::NoProgress;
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
    project: &'static str,
    mods: Vec<LibraryRef>,
    sha256: String,
    size: u64,
}

/// Publishes `project` `version` holding `mods`; its file as a maker's Library took it.
fn publish(w: &mut World, project: &'static str, version: &str, mods: &'static [&'static str]) -> Published {
    let mv = w.publish(new(project, version, mods));
    let client = w.b.client();
    let record = client.record(&Want { id: &mv, project: None, exact: true }).unwrap();
    let file = client.download(&record, 0, &mut NoProgress).unwrap();
    let maker = DataDirs::at(w.b.dirs.root.parent().unwrap().join(format!("maker-{project}-{version}")));
    let done = library::import(&maker, &[file], &mut NoProgress).unwrap();
    let mods = mods.iter().map(|m| done.imported.iter().find(|r| r.id == *m).unwrap().clone()).collect();
    Published { mv, project, mods, sha256: record.primary().sha256.clone(), size: record.primary().size }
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
fn player(w: &World, name: &str) -> DataDirs {
    DataDirs::at(w.b.dirs.root.parent().unwrap().join(format!("player-{name}")))
}

fn source(w: &World, dirs: &DataDirs) -> Rc<PackSource> {
    PackSource::new(dirs, Fake { site: w.b.site.clone(), clock: w.b.clock.clone() })
}

fn install(s: &Rc<PackSource>, dirs: &DataDirs, file: &std::path::Path) -> crate::Result<pack::InstallResult> {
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
    assert_eq!(e.message, "This pack gets 3 mods from kiln.nexus: go online to install it.");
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
    linked::LinkedSource::look(&*s, "Evening", &needs).unwrap();
    linked::LinkedSource::fetch(&*s, &dirs, "Evening", &needs, &mut NoProgress).unwrap();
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
    let s = source(&w, &fresh);
    let seen = linked::with_linked(Some(s), || pack::inspect(&fresh, &file, None)).unwrap().linked.unwrap();
    assert_eq!(seen.cant.iter().map(|c| (c.id.as_str(), c.why.as_str())).collect::<Vec<_>>(), [("lamps", "withdrawn")]);
    assert_eq!(seen.download, kit.size);

    // taken down: refused for both, and kept off a server
    w.take_back("kit", &kit.mv, "removed");
    let e = linked::LinkedSource::check_again(&*s, "Evening", &had).unwrap_err();
    assert!(e.message.contains("AXE") && e.message.contains("it was taken down"), "{}", e.message);
    let e = linked::LinkedSource::check_entries(&*s, &kit.mods).unwrap_err();
    assert_eq!(e.code, ErrorCode::Refused);
    let fresh = player(&w, "removed");
    let e = install(&source(&w, &fresh), &fresh, &file).unwrap_err();
    assert!(e.message.contains("AXE 2.0.0: it was taken down") && e.message.contains("LAMPS 1.9.0: its author withdrew it"), "all at once: {}", e.message);
    assert!(empty(&fresh));
    assert_eq!(profile::list(&fresh).unwrap().len(), 0);
}
