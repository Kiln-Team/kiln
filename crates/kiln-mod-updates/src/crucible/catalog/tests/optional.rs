//! A version's optional files: read from the record, chosen in the window, kept through updates, on servers and in the
//! ledger, and what is done when the record at hand is not the one the list names.

use super::packs;
use super::server::{Staging, history, on, with_kiln};
use super::updates::pass;
use super::updates_world::*;
use super::*;
use crate::crucible::catalog::at_once::{Ask, Press};
use crate::crucible::catalog::install::{self, Found, From, Row, View};
use crate::crucible::catalog::optional::OptionalFile;
use crate::crucible::catalog::record::verify;
use crate::crucible::catalog::server::{self, ServerView};
use crate::crucible::catalog::updates::ledger::Ledger;
use crate::crucible::catalog::{Record, Want};
use crate::modpack::{pack, studio};
use crate::library;
use crate::manifest::ModKind;
use crate::server::add::AddOptions;
use crate::task::{NoProgress, Progress};
use crate::updates::apply::server::{self as servers, Host, Live};
use crate::updates::apply::{Outcome, Plan, Why};
use crate::updates::auto::Rule;
use serde_json::json;

const CHIMES: Beside = beside("Chimes", &[("chimes", "1.0.0")]);
const NIGHT: Beside = beside("Night", &[("night", "2.0.0"), ("stars", "1.0.0")]);
const PATTERNS: Beside = Beside { by_hand: true, ..beside("Patterns", &[]) };

/// "lamps" 1.0.0 on the site: two optional files and one that is a download by hand.
fn lamps(tag: &str) -> World {
    let mut w = world(tag);
    w.publish_with(new("lamps", "1.0.0", &["lamp"]), &[CHIMES, NIGHT, PATTERNS]);
    w
}

fn ids(files: &[OptionalFile], titles: &[&str]) -> Vec<String> {
    titles.iter().map(|t| files.iter().find(|f| f.title == *t).unwrap_or_else(|| panic!("no {t}: {files:?}")).id.clone()).collect()
}

/// `Title`, `+` before it: ticked; `*` after it: there now.
fn list(files: &[OptionalFile]) -> Vec<String> {
    files.iter().map(|f| format!("{}{}{}", if f.ticked { "+" } else { "" }, f.title, if f.have { "*" } else { "" })).collect()
}

impl World {
    /// The window with these files ticked, by their titles.
    fn ticked(&self, slug: &str, titles: &[&str]) -> (Box<Found>, View, Plan) {
        let found = self.found(slug, None);
        self.with_ctx(false, |ctx, site| {
            let (view, _) = install::view(ctx, site, &found, &self.pid).unwrap();
            let (view, plan) = install::view_with(ctx, site, &found, &self.pid, Some(&ids(&view.optional, titles))).unwrap();
            (found, view, plan)
        })
    }

    /// Its button, as the launcher presses it.
    fn choose(&self, slug: &str, titles: &[&str]) -> u64 {
        let (found, said, _) = self.ticked(slug, titles);
        assert_eq!(said.stopped, None);
        updated(&self.with_ctx(false, |ctx, site| {
            let plan = install::as_shown(ctx, site, &found, &self.pid, &said, false).unwrap();
            install::install(ctx, &plan, false, &mut NoProgress).unwrap()
        }))
    }

    fn record_of(&self, mv: &str) -> Record {
        self.b.client().record(&Want { id: mv, project: None, exact: true }).unwrap()
    }

    fn library(&self) -> Vec<String> {
        library::list(&self.b.dirs, None).unwrap().into_iter().map(|e| e.id).collect()
    }
}

fn names(v: &[&str]) -> Vec<String> {
    v.iter().map(|s| s.to_string()).collect()
}

#[test]
fn a_record_names_the_optional_files_and_which_of_them_kiln_installs() {
    let record = verify(&fixture("record-optional.json"), &test_keys(), OPTIONAL_RECORD, Some(OPTIONAL_PROJECT)).unwrap();
    assert_eq!(record.optional(), [1], "the PDF is a download by hand");
    assert!(record.has_by_hand() && !record.main_only && record.rev == 0);
    let file = &record.files[1];
    assert!(file.title.is_some() && file.about.is_some());
    assert_eq!(record.mods_in(1), [("eml", "emberglass_chimes"), ("eml", "emberglass_night")]);
    assert_eq!(record.mods(), [("kiln", "emberglass")], "none of them is a part of the main file");
    assert_eq!(record.optional_with(ModKind::Eml, "Emberglass_Night"), Some(1));
    assert_eq!(record.file_of(&file.sha256), Some(1));
    assert_eq!(record.file_of(&record.files[2].sha256), None);
    let later = verify(&fixture("record-optional-rev.json"), &test_keys(), OPTIONAL_RECORD, None).unwrap();
    assert_eq!((later.rev, later.files[1].title.as_deref()), (1, Some("Porch wind chimes")));

    let read = |change: &dyn Fn(&mut serde_json::Value)| verify(&signed("record-optional.json", change), &test_keys(), OPTIONAL_RECORD, None);
    // words in another form than the contract's are left out, and the file stays
    for bad in [json!("a\nb"), json!("x".repeat(81)), json!(7), json!(null)] {
        let r = read(&|r| r["files"][1]["title"] = bad.clone()).unwrap();
        assert_eq!((r.files[1].title.clone(), r.optional()), (None, vec![1]), "{bad}");
    }
    // a kind this Kiln does not know, a mod the main file has too, and a file that is no archive: by hand
    for change in [
        (&|r: &mut serde_json::Value| r["files"][1]["mods"][0]["kind"] = "saga".into()) as &dyn Fn(&mut serde_json::Value),
        &|r| { r["files"][1]["mods"][1]["kind"] = "kiln".into(); r["files"][1]["mods"][1]["mod"] = "EmberGlass".into() },
        &|r| r["files"][1]["name"] = "chimes.pdf".into(),
    ] {
        let r = read(change).unwrap();
        assert!(r.optional().is_empty() && r.has_by_hand());
    }
    for (what, change) in [
        ("rev 0", (&|r: &mut serde_json::Value| r["rev"] = 0.into()) as &dyn Fn(&mut serde_json::Value)),
        ("rev -1", &|r| r["rev"] = (-1).into()),
        ("rev null", &|r| r["rev"] = json!(null)),
        ("no mods", &|r| r["files"][1]["mods"] = json!([])),
        ("mods null", &|r| r["files"][1]["mods"] = json!(null)),
        ("mods of the main file", &|r| r["files"][0]["mods"] = r["files"][1]["mods"].clone()),
        ("a mod twice", &|r| r["files"][1]["mods"][0] = r["files"][1]["mods"][1].clone()),
    ] {
        assert_eq!(read(change).err(), Some(Check::BadPayload), "{what}");
    }
}

#[test]
fn a_changed_record_is_fetched_again_and_never_changes_the_main_file() {
    let mut w = world("optional-rev");
    let mv = w.publish_with(new("lamps", "1.0.0", &["lamp"]), &[]);
    let url = record_url(&mv);
    let asked = |w: &World| w.b.site.asked(&url);
    let more = |r: &mut serde_json::Value, f: Beside| {
        let zip = f.zip();
        let sha = crate::hash::sha256_hex(&zip);
        let mut file = json!({"role": "optional", "name": "chimes.zip", "sha256": sha, "size": zip.len(), "key": format!("f/{sha}.zip"), "title": "Chimes"});
        file["mods"] = json!([{"kind": "kiln", "mod": "chimes", "version": "1.0.0", "side": "both", "api": ">=0.2.0"}]);
        r["files"].as_array_mut().unwrap().push(file);
    };
    // the files were there from the start: a version's files never change, what is said of them does
    w.change_record("lamps", &mv, 1, true, |r| more(r, CHIMES));
    assert_eq!(w.record_of(&mv).optional(), [1]);
    let had = asked(&w);
    assert_eq!(w.record_of(&mv).rev, 1);
    assert_eq!(asked(&w), had, "the kept one is as new as the list says");

    w.change_record("lamps", &mv, 2, true, |r| r["files"][1]["title"] = "Wind chimes".into());
    assert_eq!(w.record_of(&mv).files[1].title.as_deref(), Some("Wind chimes"));
    assert_eq!(asked(&w), had + 1);

    // the list is ahead of what the file host still sends: the main file alone, and the site is asked again next time
    w.list_says("lamps", 3);
    let r = w.record_of(&mv);
    assert!(r.main_only && r.optional().is_empty(), "{r:?}");
    assert_eq!(r.primary(), &w.record_of(&mv).files[0]);
    assert_eq!(asked(&w), had + 3);
    // (the window goes on with the main file and offers nothing else)
    let (view, plan) = w.view("lamps", None);
    assert!(view.row == Row::New && view.optional.is_empty() && !view.by_hand && view.unknown_files && view.stopped.is_none() && plan.groups.len() == 1, "{view:?}");
    w.change_record("lamps", &mv, 3, false, |r| r["files"][1]["title"] = "Porch chimes".into());
    let r = w.record_of(&mv);
    assert_eq!((r.main_only, r.files[1].title.as_deref()), (false, Some("Porch chimes")));

    // a record that says another thing of the version itself is refused: the kept one stands for its main file
    let was = r.primary().clone();
    for change in [
        (&|r: &mut serde_json::Value| r["files"][0]["sha256"] = "ab".repeat(32).into()) as &dyn Fn(&mut serde_json::Value),
        &|r| r["files"][0]["size"] = 1.into(),
        &|r| r["version"] = "1.0.1".into(),
        &|r| r["parts"] = json!([{"kind": "kiln", "mod": "lamp", "version": "1.0.0", "side": "both", "api": ">=0.2.0"},
            {"kind": "kiln", "mod": "other", "version": "1.0.0", "side": "both", "api": ">=0.2.0"}]),
    ] {
        let before = w.records[&mv].clone();
        w.change_record("lamps", &mv, 4, true, change);
        let r = w.record_of(&mv);
        assert_eq!((r.main_only, r.primary(), r.version.as_str(), r.parts.is_none()), (true, &was, "1.0.0", true));
        w.records.insert(mv.clone(), before);
    }
}

#[test]
fn the_main_file_and_a_ticked_one_go_in_as_one_and_undo_takes_both() {
    let w = lamps("optional-new");
    let (view, plan) = w.view("lamps", None);
    assert_eq!(list(&view.optional), ["Chimes", "Night"], "none is ticked, and the one by hand is not offered");
    assert!(view.by_hand && !view.nothing && view.also.is_empty());
    assert_eq!(view.optional[0].about.as_deref(), Some("Chimes, in one line."));
    assert_eq!(view.optional[1].mods, ["kiln/night", "kiln/stars"]);
    let main = view.download_bytes;
    assert_eq!(plan.groups[0].brings.len(), 1);

    let (_, view, plan) = w.ticked("lamps", &["Night"]);
    assert_eq!(list(&view.optional), ["Chimes", "+Night"]);
    assert_eq!(view.download_bytes, main + view.optional[1].size);
    assert_eq!((plan.groups.len(), w.downloads()), (1, 0));
    let id = w.choose("lamps", &["Night"]);
    assert_eq!(w.mods(), ["lamp 1.0.0", "night 2.0.0", "stars 1.0.0"]);
    // the older launcher's list has the main file's mod alone; it would take the others for dropped parts
    let root = crate::updates::root_of(&w.b.dirs).join("crucible");
    let old = std::fs::read_to_string(root.join("installed.json")).unwrap();
    assert!(old.contains("\"lamp\"") && !old.contains("night") && !old.contains("optional"), "{old}");
    assert!(std::fs::read_to_string(root.join("optional.json")).unwrap().contains("\"night\""));

    let (view, plan) = w.view("lamps", None);
    assert!(matches!(view.row, Row::Same { .. }) && view.nothing && plan.groups.is_empty(), "{view:?}");
    assert_eq!(list(&view.optional), ["Chimes", "+Night*"]);
    w.undo(id);
    assert!(w.mods().is_empty(), "{:?}", w.mods());
    assert_eq!(list(&w.view("lamps", None).0.optional), ["Chimes", "Night"]);
}

#[test]
fn a_press_on_a_card_opens_the_window_when_there_is_something_to_pick() {
    let mut w = world("optional-card");
    w.publish_with(New { side: "client", ..new("lamps", "1.0.0", &["lamp"]) }, &[CHIMES, PATTERNS]);
    assert_eq!(w.card("lamps", None), Press::Ask(Ask::Files));
    w.choose("lamps", &[]);
    assert_eq!(w.card("lamps", None), Press::Have);
    w.publish_with(New { side: "client", ..new("lamps", "1.1.0", &["lamp"]) }, &[CHIMES]);
    assert_eq!(w.card("lamps", None), Press::Go, "an update has nothing to pick");
    w.publish_with(new("rugs", "1.0.0", &["rug"]), &[PATTERNS]);
    assert_eq!(w.card("rugs", None), Press::Go, "a download by hand is nothing to pick");
}

#[test]
fn a_file_that_needs_another_one_and_a_mod_of_another_project_brings_both() {
    let mut w = world("optional-needs");
    w.publish(new("oil", "1.0.0", &["oil"]));
    let night = Beside { needs: &[("chimes", ">=1.0.0", Some("lamps")), ("oil", "*", Some("oil"))], ..NIGHT };
    w.publish_with(new("lamps", "1.0.0", &["lamp"]), &[CHIMES, night]);
    let (_, view, plan) = w.ticked("lamps", &["Night"]);
    assert_eq!(list(&view.optional), ["+Chimes", "+Night"]);
    assert_eq!(view.optional[1].needs, ids(&view.optional, &["Chimes"]));
    assert_eq!(view.also.iter().map(|a| (a.name.as_str(), a.needed_by.as_str())).collect::<Vec<_>>(), [("oil", "Night")]);
    assert_eq!(plan.groups.len(), 1);
    let id = w.choose("lamps", &["Night"]);
    assert_eq!(w.mods(), ["chimes 1.0.0", "lamp 1.0.0", "night 2.0.0", "oil 1.0.0", "stars 1.0.0"]);
    w.undo(id);
    assert!(w.mods().is_empty());
    // without the tick nothing of it is asked for
    assert!(w.view("lamps", None).0.also.is_empty());

    // a mod of a project nobody has: it stops, and only while the file is ticked
    let far = Beside { needs: &[("moon", "*", None)], ..CHIMES };
    w.publish_with(new("torches", "1.0.0", &["torch"]), &[far]);
    let (_, view, plan) = w.ticked("torches", &["Chimes"]);
    assert!(view.stopped.is_some() && plan.groups.is_empty(), "{view:?}");
    assert!(w.view("torches", None).0.stopped.is_none());
}

#[test]
fn a_file_is_added_and_taken_away_later_without_the_main_one() {
    let w = lamps("optional-later");
    w.choose("lamps", &[]);
    assert_eq!(w.mods(), ["lamp 1.0.0"]);
    let had = w.downloads();
    let (_, view, _) = w.ticked("lamps", &["Night"]);
    assert!(matches!(view.row, Row::Same { .. }) && !view.nothing, "{view:?}");
    assert_eq!(view.download_bytes, view.optional[1].size);
    let added = w.choose("lamps", &["Night"]);
    assert_eq!(w.mods(), ["lamp 1.0.0", "night 2.0.0", "stars 1.0.0"]);
    assert_eq!(w.downloads(), had + 1, "the main file is not loaded again");

    let (_, view, plan) = w.ticked("lamps", &[]);
    assert_eq!(list(&view.optional), ["Chimes", "Night*"]);
    assert!(view.leaves.is_empty() && !view.nothing, "the list says it: {view:?}");
    assert_eq!(plan.groups[0].leaves.len(), 2);
    let removed = w.choose("lamps", &[]);
    assert_eq!(w.mods(), ["lamp 1.0.0"]);
    w.undo(removed);
    assert_eq!(w.mods(), ["lamp 1.0.0", "night 2.0.0", "stars 1.0.0"]);
    assert_eq!(list(&w.view("lamps", None).0.optional), ["Chimes", "+Night*"]);
    w.undo(added);
    assert_eq!(w.mods(), ["lamp 1.0.0"]);
    // both at once, from the Library this time
    w.choose("lamps", &["Night"]);
    w.choose("lamps", &["Chimes"]);
    assert_eq!(w.mods(), ["chimes 1.0.0", "lamp 1.0.0"]);

    // a mod of it that the player removes is no longer chosen: an update does not bring it back
    w.take_out("chimes");
    assert_eq!(list(&w.view("lamps", None).0.optional), ["Chimes", "Night"]);
}

/// 1.0.0 with both files in the profile; 1.1.0 has a newer "Night", no "Chimes", and a new "Dawn".
fn moved_on(tag: &str) -> World {
    let mut w = lamps(tag);
    w.choose("lamps", &["Chimes", "Night"]);
    w.publish_with(new("lamps", "1.1.0", &["lamp"]), &[beside("Night", &[("night", "2.1.0"), ("stars", "1.0.0")]), beside("Dawn", &[("dawn", "1.0.0")])]);
    w
}

#[test]
fn an_update_takes_along_what_was_chosen_and_drops_what_the_version_no_longer_has() {
    let before = ["chimes 1.0.0", "lamp 1.0.0", "night 2.0.0", "stars 1.0.0"];
    let after = ["lamp 1.1.0", "night 2.1.0", "stars 1.0.0"];
    let w = moved_on("optional-update");
    // asked for through the optional mod it is the same update
    let plan = w.plan(&["night"]);
    assert_eq!((plan.groups.len(), plan.groups[0].mods.len(), plan.groups[0].leaves.len()), (1, 3, 1), "{plan:?}");
    // the update window's own plan names both
    let plan = w.plan(&["lamp"]);
    let g = &plan.groups[0];
    let mut mods = g.mods.iter().map(|m| format!("{} {}", m.id, m.version)).collect::<Vec<_>>();
    mods.sort();
    assert_eq!((plan.groups.len(), mods), (1, names(&after)), "{plan:?}");
    assert_eq!(g.leaves.iter().map(|l| l.id.as_str()).collect::<Vec<_>>(), ["chimes"]);
    assert!(g.brings.is_empty(), "a new file is not installed by itself: {g:?}");
    let id = updated(&w.update(&plan));
    assert_eq!(w.mods(), after);
    let (view, _) = w.view("lamps", None);
    assert_eq!((list(&view.optional), view.nothing), (names(&["+Night*", "Dawn"]), true));
    w.undo(id);
    assert_eq!(w.mods(), before);

    // and so in the install window, where the new one can be ticked at once
    let (view, _) = w.view("lamps", None);
    assert_eq!(view.row, Row::Older { have: "1.0.0".into() });
    assert_eq!(list(&view.optional), ["+Night*", "Dawn"]);
    assert_eq!(view.leaves, ["CHIMES"]);
    let id = w.choose("lamps", &["Dawn"]);
    assert_eq!(w.mods(), ["dawn 1.0.0", "lamp 1.1.0"]);
    w.undo(id);
    assert_eq!(w.mods(), before);
}

#[test]
fn an_unattended_update_keeps_the_choice_and_waits_when_a_mod_would_leave() {
    let mut w = lamps("optional-auto");
    w.choose("lamps", &[]);
    w.automatic("lamp");
    // (one that comes later is under the same choice)
    w.choose("lamps", &["Night"]);
    let night = beside("Night", &[("night", "2.1.0"), ("stars", "1.0.0")]);
    w.publish_with(New { age: 60, ..new("lamps", "1.1.0", &["lamp"]) }, &[night, CHIMES]);
    let report = pass(&w);
    assert_eq!((report.updated.len(), report.waiting.len()), (1, 0), "{report:?}");
    assert_eq!(w.mods(), ["lamp 1.1.0", "night 2.1.0", "stars 1.0.0"]);

    // the next version no longer has it: a mod that leaves is for the player to see first
    w.publish_with(New { age: 60, ..new("lamps", "1.2.0", &["lamp"]) }, &[CHIMES]);
    let report = pass(&w);
    assert!(report.updated.is_empty(), "{report:?}");
    assert_eq!(report.waiting[0].rules, [Rule::BringsAnother]);
    assert_eq!(w.mods(), ["lamp 1.1.0", "night 2.1.0", "stars 1.0.0"]);
}

#[test]
fn a_file_with_other_mods_than_the_record_names_stops_the_whole_group() {
    let mut w = world("optional-wrong");
    let wrong = Beside { holds: Some(&["night", "moon"]), ..NIGHT };
    w.publish_with(new("lamps", "1.0.0", &["lamp"]), &[CHIMES, wrong]);
    let (_, _, plan) = w.ticked("lamps", &["Chimes", "Night"]);
    let done = w.with_ctx(false, |ctx, _| install::install(ctx, &plan, false, &mut NoProgress).unwrap());
    let [Outcome::Failed(f)] = done.as_slice() else { panic!("{done:?}") };
    assert!(f.error.message.contains("doesn't hold exactly the mods the site says"), "{:?}", f.error);
    assert!(w.mods().is_empty());
    assert!(!w.library().iter().any(|id| id == "night" || id == "moon"), "{:?}", w.library());
    // the others are fine
    w.choose("lamps", &["Chimes"]);
    assert_eq!(w.mods(), ["chimes 1.0.0", "lamp 1.0.0"]);
}

#[test]
fn a_copy_from_elsewhere_is_left_alone_until_the_player_ticks_its_file() {
    let mut w = lamps("optional-elsewhere");
    w.from_file(&["night"], "1.5.0", "theirs");
    let (view, plan) = w.view("lamps", None);
    assert_eq!((view.row.clone(), list(&view.optional)), (Row::New, names(&["Chimes", "Night"])));
    assert_eq!(view.optional[1].instead.iter().map(|i| (i.name.as_str(), i.version.as_str(), i.from)).collect::<Vec<_>>(), [("NIGHT", "1.5.0", From::File)]);
    assert!(plan.groups[0].mods.is_empty(), "{plan:?}");
    w.choose("lamps", &[]);
    assert_eq!(w.mods(), ["lamp 1.0.0", "night 1.5.0"]);
    // an update of the main file does not touch it
    w.publish_with(new("lamps", "1.1.0", &["lamp"]), &[CHIMES, NIGHT]);
    updated(&w.update(&w.plan(&["lamp"])));
    assert_eq!(w.mods(), ["lamp 1.1.0", "night 1.5.0"]);
    // a tick is the yes: the window says whose copy it takes the place of
    let id = w.choose("lamps", &["Night"]);
    assert_eq!(w.mods(), ["lamp 1.1.0", "night 2.0.0", "stars 1.0.0"]);
    w.undo(id);
    assert_eq!(w.mods(), ["lamp 1.1.0", "night 1.5.0"]);
}

/// A file the player downloaded and added themselves.
fn by_hand(w: &World, file: &Beside) {
    let path = w.b.dirs.root.parent().unwrap().join(format!("{}.zip", file.title));
    std::fs::write(&path, file.zip()).unwrap();
    let r = library::import(&w.b.dirs, &[path], &mut NoProgress).unwrap();
    let mut p = crate::profile::get(&w.b.dirs, &w.pid).unwrap();
    for r in &r.imported {
        p.mods.kiln.push(crate::profile::ProfileMod { id: r.id.clone(), version: r.version.clone(), hash: r.hash.clone(), enabled: true });
    }
    crate::profile::save(&w.b.dirs, &p).unwrap();
}

#[test]
fn the_very_file_added_by_hand_counts_as_chosen_and_is_not_added_twice() {
    for yes in [false, true] {
        let mut w = lamps("optional-by-hand");
        by_hand(&w, &NIGHT);
        let (view, plan) = w.view("lamps", None);
        assert_eq!(list(&view.optional), ["Chimes", "+Night*"]);
        assert_eq!((plan.groups[0].brings.len(), plan.groups[0].leaves.len()), (1, 0), "the main file alone: {plan:?}");
        w.choose("lamps", &["Night"]);
        assert_eq!(w.mods(), ["lamp 1.0.0", "night 2.0.0", "stars 1.0.0"]);
        assert_eq!(w.downloads(), 1);

        // whose it is, is asked as for any file the site knows. Until the player says yes an update leaves it as it is
        w.check();
        assert_eq!(w.questions(), [("NIGHT STARS".to_string(), true)]);
        assert!(w.answer("night", yes));
        w.publish_with(new("lamps", "1.1.0", &["lamp"]), &[beside("Night", &[("night", "2.1.0"), ("stars", "1.0.0")])]);
        let plan = w.plan(&["lamp"]);
        assert_eq!((plan.groups[0].leaves.len(), plan.groups[0].mods.len()), (0, if yes { 3 } else { 1 }), "{plan:?}");
        updated(&w.update(&plan));
        assert_eq!(w.mods(), if yes { ["lamp 1.1.0", "night 2.1.0", "stars 1.0.0"] } else { ["lamp 1.1.0", "night 2.0.0", "stars 1.0.0"] });
        // and a version without the file takes only the site's own away
        w.publish_with(new("lamps", "1.2.0", &["lamp"]), &[]);
        updated(&w.update(&w.plan(&["lamp"])));
        assert_eq!(w.mods().len(), if yes { 1 } else { 3 });
    }
}

/// "lamps" 1.0.0, its main file and Night, both added from elsewhere and byte for byte what the site has.
fn from_elsewhere(tag: &str) -> World {
    let mut w = world(tag);
    let zip = zip_with_updates(&["lamp"], "1.0.0", "elsewhere", &[], &[], "both", false, Some("ember/lamp"));
    w.put_beside(&[CHIMES, NIGHT]);
    w.publish_bytes(new("lamps", "1.0.0", &["lamp"]), zip.clone());
    w.import_bytes("lamp-elsewhere", &zip);
    by_hand(&w, &NIGHT);
    w
}

/// The profile's mods, in the order of their names.
fn refs(w: &World) -> Vec<library::LibraryRef> {
    let mut mods = crate::profile::get(&w.b.dirs, &w.pid).unwrap().mods.kiln;
    mods.sort_by(|a, b| a.id.cmp(&b.id));
    mods.into_iter().map(|m| library::LibraryRef { kind: ModKind::Kiln, id: m.id, version: m.version, hash: m.hash }).collect()
}

#[test]
fn replace_links_the_main_file_and_the_optional_ones_that_are_the_same() {
    let mut w = from_elsewhere("optional-take-over");
    let (view, _) = w.view("lamps", None);
    assert!(matches!(view.row, Row::Same { from: Some(_), .. }) && view.nothing, "{view:?}");
    assert_eq!(list(&view.optional), ["Chimes", "+Night*"]);
    assert_eq!(w.card("lamps", None), Press::TakeOver);
    let found = w.found("lamps", None);
    assert_eq!(w.with_ctx(false, |ctx, site| install::take_over(ctx, site, &found, &w.pid).unwrap()), 3);
    assert_eq!((w.downloads(), w.mods()), (0, names(&["lamp 1.0.0", "night 2.0.0", "stars 1.0.0"])));
    let ledger = Ledger::read(&w.b.dirs);
    let optional: Vec<(String, bool)> = refs(&w).into_iter().map(|r| (r.id.clone(), ledger.is_optional(&r))).collect();
    assert_eq!(optional, [("lamp".to_string(), false), ("night".to_string(), true), ("stars".to_string(), true)]);

    // from now on they are the project's: the window has nothing to replace, and an update takes all of them along
    let (view, _) = w.view("lamps", None);
    assert_eq!((view.row, list(&view.optional)), (Row::Same { key: "kiln/lamp".into(), from: None }, names(&["Chimes", "+Night*"])));
    w.publish_with(new("lamps", "1.1.0", &["lamp"]), &[beside("Night", &[("night", "2.1.0"), ("stars", "1.0.0")])]);
    updated(&w.update(&w.plan(&["lamp"])));
    assert_eq!(w.mods(), ["lamp 1.1.0", "night 2.1.0", "stars 1.0.0"]);
}

#[test]
fn replace_on_a_server_links_the_same_optional_files_too() {
    let w = from_elsewhere("optional-take-over-server");
    let to = with_kiln(&w);
    crate::server::add::add_with(&w.b.dirs, &to, &refs(&w), AddOptions::default(), &mut NoProgress).unwrap();
    let host = Live::new(to);
    let (found, view, _) = w.said(&host, "lamps");
    assert!(matches!(view.row, Row::Same { from: Some(_), .. }) && view.nothing && !view.update, "{view:?}");
    assert_eq!(list(&view.optional), ["Chimes", "+Night*"]);
    assert_eq!(w.with_ctx(false, |ctx, site| server::take_over_as_shown_on(ctx, site, &found, &host, &view, true).unwrap()), 3);
    let (_, view, _) = w.said(&host, "lamps");
    assert_eq!((view.row, list(&view.optional), w.downloads()), (Row::Same { key: "kiln/lamp".into(), from: None }, names(&["Chimes", "+Night*"]), 0));
}

#[test]
fn the_mod_list_knows_which_mods_have_optional_files_and_where_their_window_is() {
    let mut w = lamps("optional-entry");
    w.publish(new("torches", "1.0.0", &["torch"]));
    let said = |w: &World| w.site().with_files(&w.pid).unwrap().into_iter().map(|x| (x.mods.join(" "), x.link)).collect::<Vec<_>>();
    w.choose("torches", &[]);
    assert!(said(&w).is_empty());
    w.choose("lamps", &[]);
    assert_eq!(said(&w), [("kiln/lamp".to_string(), "kiln://crucible/mod/lamps".to_string())]);
    w.choose("lamps", &["Night"]);
    assert_eq!(said(&w)[0].0, "kiln/lamp kiln/night kiln/stars");
    // with a newer one on the site it is still the window of the version that is there
    w.publish_with(new("lamps", "1.1.0", &["lamp"]), &[NIGHT]);
    w.check();
    assert_eq!(said(&w)[0].1, format!("kiln://crucible/mod/lamps/{}", id_of("mv_", "lamps 1.0.0")));
    let (view, _) = w.view("lamps", Some(&id_of("mv_", "lamps 1.0.0")));
    assert!(matches!(view.row, Row::Same { .. }), "{view:?}");
    assert_eq!(list(&view.optional), ["Chimes", "+Night*"]);
    // one whose version there has none, and the newest has
    w.publish_with(new("torches", "1.1.0", &["torch"]), &[beside("Sparks", &[("spark", "1.0.0")])]);
    w.check();
    assert_eq!(said(&w).len(), 1);
}

#[test]
fn an_update_waits_when_nobody_can_say_what_became_of_a_chosen_file() {
    let mut w = moved_on("optional-stale");
    w.list_says("lamps", 5);
    let (view, plan) = w.view("lamps", None);
    let stopped = view.stopped.unwrap_or_else(|| panic!("goes on without the files: {plan:?}"));
    assert!(stopped.again && stopped.message.contains("optional files"), "{stopped:?}");
    assert!(plan.groups.is_empty() && view.optional.is_empty());
    let plan = w.plan(&["lamp"]);
    assert!(plan.groups.is_empty() && plan.blocked.iter().all(|b| b.why == Why::NotChecked), "{plan:?}");
    // the record is as the list says: it goes on
    let mv = id_of("mv_", "lamps 1.1.0");
    w.change_record("lamps", &mv, 5, false, |_| {});
    assert_eq!(w.plan(&["lamp"]).groups[0].mods.len(), 3);
}

#[test]
fn a_file_for_another_kiln_says_so_and_only_its_tick_stops() {
    let mut w = world("optional-kiln");
    let far = Beside { api: ">=0.9.0", ..CHIMES };
    let old = Beside { api: "0.1.x", ..beside("Old", &[("dusk", "1.0.0")]) };
    let own = Beside { needs: &[("kiln", ">=9.0.0", None)], ..NIGHT };
    w.publish_with(new("lamps", "1.0.0", &["lamp"]), &[far, old, own]);
    let (view, plan) = w.view("lamps", None);
    assert!(view.row == Row::New && view.stopped.is_none() && plan.groups.len() == 1, "{view:?}");
    assert!(matches!(view.optional[0].cannot, Some(Row::NeedsKiln { .. })), "{view:?}");
    assert!(matches!(view.optional[1].cannot, Some(Row::OlderKiln { .. })), "{view:?}");
    assert!(matches!(view.optional[2].cannot, Some(Row::NeedsKiln { .. })), "{view:?}");
    for title in ["Chimes", "Old", "Night"] {
        let (_, view, plan) = w.ticked("lamps", &[title]);
        assert!(view.stopped.is_some_and(|s| s.message.starts_with(title)) && plan.groups.is_empty());
    }
    w.choose("lamps", &[]);
}

#[test]
fn the_notes_and_the_marks_of_a_profile_take_them_for_the_projects_own() {
    let mut w = lamps("optional-marks");
    w.choose("lamps", &["Night"]);
    assert!(w.notes_now().iter().all(|n| n.pulled.is_none() && !n.gone), "{:?}", w.notes());
    assert!(w.questions().is_empty());
    // the card's button has nothing to do, and an update there is the usual one
    assert!(matches!(w.card("lamps", None), Press::Have), "{:?}", w.card("lamps", None));
    w.publish_with(new("lamps", "1.1.0", &["lamp"]), &[NIGHT]);
    assert_eq!((w.status("night").candidate_version, w.status("lamp").candidate_version), (Some("1.1.0".to_string()), Some("1.1.0".to_string())));
    // one version is pulled: the mods of its optional files came with it
    let mv = id_of("mv_", "lamps 1.0.0");
    w.harmful("lamps", &mv);
    let mut pulled: Vec<String> = w.notes_now().into_iter().filter(|n| n.pulled.is_some()).map(|n| n.id).collect();
    pulled.sort();
    assert_eq!(pulled, ["lamp", "night", "stars"]);
    assert_eq!(w.mods().len(), 3);
}

/// The window for a server, with these files ticked.
fn at(w: &World, host: &dyn Host, titles: &[&str]) -> (Box<Found>, ServerView) {
    let found = w.found("lamps", None);
    w.with_ctx(false, |ctx, site| {
        let (view, _) = server::view_on(ctx, site, &found, host).unwrap();
        let view = server::view_on_with(ctx, site, &found, host, Some(&ids(&view.optional, titles))).unwrap().0;
        (found, view)
    })
}

#[test]
fn a_stopped_server_takes_adds_updates_and_drops_them_too() {
    let mut w = world("optional-server");
    let to = with_kiln(&w);
    let folder = to.dir.clone().unwrap();
    let game = Beside { side: "client", ..beside("Skies", &[("sky", "1.0.0")]) };
    w.publish_with(new("lamps", "1.0.0", &["lamp"]), &[CHIMES, NIGHT, game]);
    let host = Live::new(to.clone());
    let (found, view) = at(&w, &host, &["Night"]);
    assert_eq!((view.row.clone(), list(&view.optional)), (Row::New, names(&["Chimes", "+Night"])), "one that only the game runs is not offered");
    let refs = w.with_ctx(false, |ctx, site| {
        let plan = server::as_shown(ctx, site, &found, &to, &view, false).unwrap();
        server::fetch(ctx, site, &plan, &mut NoProgress).unwrap()
    });
    crate::server::add::add_with(&w.b.dirs, &to, &refs, AddOptions::default(), &mut NoProgress).unwrap();
    assert_eq!(on(&folder), ["lamp 1.0.0", "night 2.0.0", "stars 1.0.0"]);

    let (_, view) = at(&w, &host, &["Night"]);
    assert!(matches!(view.row, Row::Same { .. }) && view.nothing, "{view:?}");
    let (found, view) = at(&w, &host, &["Chimes"]);
    assert!(view.update && !view.nothing && view.stopped.is_none(), "{view:?}");
    let id = history(&w.onto_update(&host, &found, &view, false).unwrap());
    assert_eq!(on(&folder), ["chimes 1.0.0", "lamp 1.0.0"]);
    w.with_ctx(false, |ctx, _| servers::take_back(ctx, &host, id, &mut NoProgress).map(drop).unwrap());
    assert_eq!(on(&folder), ["lamp 1.0.0", "night 2.0.0", "stars 1.0.0"]);

    w.publish_with(new("lamps", "1.1.0", &["lamp"]), &[beside("Night", &[("night", "2.1.0"), ("stars", "1.0.0")])]);
    let (found, view, _) = w.said(&host, "lamps");
    assert_eq!((view.row.clone(), list(&view.optional)), (Row::Older { have: "1.0.0".into() }, names(&["+Night*"])));
    history(&w.onto_update(&host, &found, &view, false).unwrap());
    assert_eq!(on(&folder), ["lamp 1.1.0", "night 2.1.0", "stars 1.0.0"]);
}

/// What the window is told of the download: which file of how many.
#[derive(Default)]
struct Items(Vec<String>);

impl Progress for Items {
    fn report(&mut self, _fraction: Option<f32>, _message: &str) {}
    fn item(&mut self, index: u32, total: u32, name: &str) {
        self.0.push(format!("{index} of {total}: {name}"));
    }
}

#[test]
fn the_download_says_which_file_of_how_many_it_is_in_a_profile_and_on_a_server() {
    let mut w = world("optional-items");
    let to = with_kiln(&w);
    w.publish(new("oil", "1.0.0", &["oil"]));
    w.publish_with(New { needs: &[("oil", Some("oil"))], ..new("lamps", "1.0.0", &["lamp"]) }, &[CHIMES, NIGHT]);
    let host = Live::new(to.clone());
    let fetch = |titles: &[&str]| {
        let mut said = Items::default();
        let (found, view) = at(&w, &host, titles);
        assert!(!view.update, "the server's add flow: {view:?}");
        let refs = w.with_ctx(false, |ctx, site| {
            let plan = server::as_shown(ctx, site, &found, &to, &view, false).unwrap();
            server::fetch(ctx, site, &plan, &mut said).unwrap()
        });
        (said.0, refs.len())
    };
    // (Night holds two mods and is one download)
    assert_eq!(fetch(&["Chimes", "Night"]), (names(&["1 of 4: lamps", "2 of 4: Chimes", "3 of 4: night", "4 of 4: oil"]), 5));

    // a profile counts the mods, also those the Library has by now
    let (found, view, _) = w.ticked("lamps", &["Chimes"]);
    let mut said = Items::default();
    updated(&w.with_ctx(false, |ctx, site| {
        let plan = install::as_shown(ctx, site, &found, &w.pid, &view, false).unwrap();
        install::install(ctx, &plan, false, &mut said).unwrap()
    }));
    assert_eq!(said.0, ["1 of 3: lamps", "2 of 3: Chimes", "3 of 3: oil"]);
}

#[test]
fn one_file_alone_is_not_counted() {
    let mut w = world("optional-one-item");
    let to = with_kiln(&w);
    w.publish_with(new("lamps", "1.0.0", &["lamp"]), &[CHIMES]);
    let (found, view) = at(&w, &Live::new(to.clone()), &[]);
    let mut said = Items::default();
    w.with_ctx(false, |ctx, site| {
        let plan = server::as_shown(ctx, site, &found, &to, &view, false).unwrap();
        server::fetch(ctx, site, &plan, &mut said).unwrap()
    });
    assert!(said.0.is_empty(), "{:?}", said.0);
}

#[test]
fn a_place_whose_optional_files_changed_since_the_window_looked_is_left_as_it_is() {
    let w = lamps("optional-changed");
    let changed = |e: crate::Error| e.detail.is_some_and(|d| d["reason"] == "changed");
    w.choose("lamps", &["Chimes"]);
    let (found, said, _) = w.ticked("lamps", &["Chimes", "Night"]);
    // (somebody took one of them out meanwhile)
    w.take_out("chimes");
    let press = |said: &View| w.with_ctx(false, |ctx, site| install::as_shown(ctx, site, &found, &w.pid, said, false).map(drop));
    assert!(changed(press(&said).unwrap_err()));
    assert_eq!(w.mods(), ["lamp 1.0.0"]);

    // two places with the same ticks: each keeps its own way back
    let to = with_kiln(&w);
    let host = Live::new(to.clone());
    let (on_server, view) = at(&w, &host, &["Night"]);
    let refs = w.with_ctx(false, |ctx, site| {
        let plan = server::as_shown(ctx, site, &on_server, &to, &view, false).unwrap();
        server::fetch(ctx, site, &plan, &mut NoProgress).unwrap()
    });
    crate::server::add::add_with(&w.b.dirs, &to, &refs, AddOptions::default(), &mut NoProgress).unwrap();
    let id = w.choose("lamps", &["Night"]);
    let folder = to.dir.clone().unwrap();
    assert_eq!((w.mods(), on(&folder)), (names(&["lamp 1.0.0", "night 2.0.0", "stars 1.0.0"]), names(&["lamp 1.0.0", "night 2.0.0", "stars 1.0.0"])));
    w.undo(id);
    assert_eq!((w.mods(), on(&folder).len()), (names(&["lamp 1.0.0"]), 3));
}

#[test]
fn a_running_server_takes_them_at_its_next_start() {
    let mut w = world("optional-running");
    let to = with_kiln(&w);
    w.publish_with(new("lamps", "1.0.0", &["lamp"]), &[CHIMES, NIGHT]);
    let host = Staging::elsewhere(&w, &to);
    let (found, view) = at(&w, &host, &["Night"]);
    assert!(view.running && view.update && view.stopped.is_none(), "{view:?}");
    history(&w.onto_update(&host, &found, &view, false).unwrap());
    host.restart();
    let folder = to.dir.clone().unwrap();
    assert_eq!(on(&folder), ["lamp 1.0.0", "night 2.0.0", "stars 1.0.0"]);
    // (only off, nothing on)
    let (found, view) = at(&w, &host, &[]);
    history(&w.onto_update(&host, &found, &view, false).unwrap());
    assert_eq!(on(&folder).len(), 3, "nothing changes before the start");
    host.restart();
    assert_eq!(on(&folder), ["lamp 1.0.0"]);
}

#[test]
fn a_pack_links_the_mod_and_holds_the_one_of_its_optional_file_itself() {
    let w = lamps("optional-pack");
    w.choose("lamps", &["Chimes"]);
    packs::links_on(&w, true);
    let dirs = &w.b.dirs;
    let st = studio::create(dirs, &studio::NewPack { name: "Evening".into(), from: Some(w.pid.clone()), id: None }).unwrap();
    let seen = packs::with_site(&w, dirs, || studio::links(dirs, &st.dir)).unwrap();
    assert_eq!(seen.can, ["kiln/lamp"]);
    packs::with_site(&w, dirs, || studio::set_links(dirs, &st.dir, &seen.can, true)).unwrap();
    let built = studio::build(dirs, &st.dir, None, &mut NoProgress).unwrap();
    let held: Vec<_> = built.index.mods.iter().map(|m| (m.id.as_str(), m.source.is_none())).collect();
    assert_eq!(held, [("lamp", false), ("chimes", true)]);
    if pack::kiln_takes(built.index.kiln.as_deref().unwrap(), crate::version()) {
        let friend = packs::player(&w, "friend");
        let got = packs::install(&packs::source(&w, &friend), &friend, &built.file).unwrap();
        assert_eq!(got.profile.mods.kiln.iter().map(|m| m.id.as_str()).collect::<Vec<_>>(), ["lamp", "chimes"]);
    }
}

#[test]
fn the_ledger_reads_a_list_of_optional_copies_as_it_wrote_it() {
    let w = lamps("optional-ledger");
    w.choose("lamps", &["Night", "Chimes"]);
    let l = Ledger::read(&w.b.dirs);
    assert_eq!((l.entries.len(), l.optional.len()), (1, 3));
    assert!(l.optional.iter().all(|c| l.is_optional(&c.library_ref) && l.of(&c.library_ref) == Some(c)));
    // an older launcher writes the first list anew and leaves the other alone
    Ledger::change(&w.b.dirs, |l| l.entries.clear()).unwrap();
    assert_eq!(Ledger::read(&w.b.dirs).optional, l.optional);
    // a file nobody can read is set aside: the mods stay, as ordinary ones
    let p = crate::updates::root_of(&w.b.dirs).join("crucible").join("optional.json");
    std::fs::write(&p, b"{").unwrap();
    assert!(Ledger::read(&w.b.dirs).optional.is_empty());
    assert_eq!(w.mods().len(), 4);
}

#[test]
fn nothing_leaves_while_nobody_can_say_what_the_optional_files_are() {
    let mut w = lamps("optional-unknown");
    w.choose("lamps", &["Night"]);
    w.take_out("lamp");
    w.list_says("lamps", 5);
    // the main mod comes back, and the file's mods of this very version stay where they are
    let (view, plan) = w.view("lamps", None);
    assert!(view.unknown_files && view.stopped.is_none() && view.leaves.is_empty(), "{view:?}");
    assert!(plan.groups[0].leaves.is_empty(), "{plan:?}");
    w.choose("lamps", &[]);
    assert_eq!(w.mods(), ["lamp 1.0.0", "night 2.0.0", "stars 1.0.0"]);
    let (view, plan) = w.view("lamps", None);
    assert!(matches!(view.row, Row::Same { .. }) && view.nothing && plan.groups.is_empty(), "{view:?}");
}

#[test]
fn a_mod_that_moves_between_the_main_file_and_an_optional_one_stays() {
    let mut w = world("optional-moves");
    w.publish(new("lamps", "1.0.0", &["lamp", "shade"]));
    w.choose("lamps", &[]);
    let shade = beside("Shade", &[("shade", "1.1.0")]);
    let mv = w.publish_with(new("lamps", "1.1.0", &["lamp"]), &[shade]);
    // while the record is not the one the list names, nobody can say that it went into an optional file
    w.list_says("lamps", 5);
    let (view, plan) = w.view("lamps", None);
    assert!(view.stopped.is_some_and(|s| s.again) && plan.groups.is_empty(), "{plan:?}");
    let plan = w.plan(&["lamp"]);
    assert!(plan.groups.is_empty() && plan.blocked.iter().all(|b| b.why == Why::NotChecked), "{plan:?}");
    w.change_record("lamps", &mv, 5, false, |_| {});

    let (view, _) = w.view("lamps", None);
    assert_eq!((list(&view.optional), view.leaves.len()), (names(&["+Shade*"]), 0));
    let id = updated(&w.update(&w.plan(&["lamp"])));
    assert_eq!(w.mods(), ["lamp 1.1.0", "shade 1.1.0"]);
    w.undo(id);
    assert_eq!(w.mods(), ["lamp 1.0.0", "shade 1.0.0"]);
    w.choose("lamps", &["Shade"]);
    assert_eq!(w.mods(), ["lamp 1.1.0", "shade 1.1.0"]);
    // and back into the main file
    w.publish(new("lamps", "1.2.0", &["lamp", "shade"]));
    let (view, _) = w.view("lamps", None);
    assert!(view.optional.is_empty() && view.leaves.is_empty() && view.stopped.is_none(), "{view:?}");
    let id = updated(&w.update(&w.plan(&["shade"])));
    assert_eq!(w.mods(), ["lamp 1.2.0", "shade 1.2.0"]);
    let l = Ledger::read(&w.b.dirs);
    assert_eq!(l.entries.iter().filter(|c| c.is(&id_of("mv_", "lamps 1.2.0"))).count(), 2);
    w.undo(id);
    assert_eq!(w.mods(), ["lamp 1.1.0", "shade 1.1.0"]);
    assert_eq!(list(&w.view("lamps", Some(&mv)).0.optional), ["+Shade*"]);
}

#[test]
fn a_server_keeps_its_optional_mods_while_nobody_can_say_what_they_are() {
    let mut w = world("optional-server-unknown");
    let to = with_kiln(&w);
    let folder = to.dir.clone().unwrap();
    w.publish_with(new("lamps", "1.0.0", &["lamp"]), &[CHIMES, NIGHT]);
    let host = Live::new(to.clone());
    let (found, view) = at(&w, &host, &["Night"]);
    let refs = w.with_ctx(false, |ctx, site| {
        let plan = server::as_shown(ctx, site, &found, &to, &view, false).unwrap();
        server::fetch(ctx, site, &plan, &mut NoProgress).unwrap()
    });
    crate::server::add::add_with(&w.b.dirs, &to, &refs, AddOptions::default(), &mut NoProgress).unwrap();
    w.list_says("lamps", 5);
    let (_, view, plan) = w.said(&host, "lamps");
    assert!(view.unknown_files && view.nothing && plan.is_empty() && view.leaves.is_empty(), "{view:?}");
    assert_eq!(on(&folder).len(), 3);
}

#[test]
fn a_file_that_needs_another_one_works_with_the_players_own_copy() {
    let mut w = world("optional-own-need");
    let night = Beside { needs: &[("chimes", ">=1.0.0", Some("lamps"))], ..NIGHT };
    w.publish_with(new("lamps", "1.0.0", &["lamp"]), &[CHIMES, night]);
    w.from_file(&["chimes"], "1.5.0", "theirs");
    let (_, view, _) = w.ticked("lamps", &["Night"]);
    assert_eq!(list(&view.optional), ["Chimes", "+Night"]);
    assert!(view.optional[1].needs.is_empty(), "a tick of Night ticks nothing else: {view:?}");
    w.choose("lamps", &["Night"]);
    assert_eq!(w.mods(), ["chimes 1.5.0", "lamp 1.0.0", "night 2.0.0", "stars 1.0.0"]);
    // one it does not work with: the list ticks the file, and says whose copy that takes the place of
    let mut w = world("optional-old-need");
    w.publish_with(new("lamps", "1.0.0", &["lamp"]), &[CHIMES, night]);
    w.from_file(&["chimes"], "0.5.0", "theirs");
    let (_, view, _) = w.ticked("lamps", &["Night"]);
    assert_eq!(list(&view.optional), ["+Chimes", "+Night"]);
    assert_eq!((view.optional[1].needs.clone(), view.optional[0].instead.len()), (ids(&view.optional, &["Chimes"]), 1));
}

#[test]
fn an_unchanged_file_is_not_downloaded_again_with_an_update() {
    let mut w = lamps("optional-unchanged");
    w.choose("lamps", &["Night"]);
    w.publish_with(new("lamps", "1.1.0", &["lamp"]), &[CHIMES, NIGHT]);
    let had = w.downloads();
    let plan = w.plan(&["lamp"]);
    let main = w.record_of(&id_of("mv_", "lamps 1.1.0")).primary().size;
    assert_eq!((plan.download_bytes, w.view("lamps", None).0.download_bytes), (main, main), "the main file alone");
    let id = updated(&w.update(&plan));
    assert_eq!((w.mods(), w.downloads()), (names(&["lamp 1.1.0", "night 2.0.0", "stars 1.0.0"]), had + 1));
    assert_eq!(list(&w.view("lamps", None).0.optional), ["Chimes", "+Night*"]);
    w.undo(id);
    assert_eq!(w.mods(), ["lamp 1.0.0", "night 2.0.0", "stars 1.0.0"]);
}

#[test]
fn a_server_gets_what_its_own_files_need_and_nothing_of_the_games() {
    let mut w = world("optional-server-needs");
    let to = with_kiln(&w);
    w.publish(new("oil", "1.0.0", &["oil"]));
    w.publish(new("wax", "1.0.0", &["wax"]));
    let night = Beside { side: "server", needs: &[("wax", "*", Some("wax"))], ..NIGHT };
    w.publish_with(New { side: "client", needs: &[("oil", Some("oil"))], ..new("lamps", "1.0.0", &["lamp"]) }, &[night]);
    let host = Live::new(to.clone());
    let (found, view) = at(&w, &host, &["Night"]);
    assert!(view.stopped.is_none() && !view.update, "{view:?}");
    assert_eq!(view.also.iter().map(|a| a.name.as_str()).collect::<Vec<_>>(), ["wax"]);
    let refs = w.with_ctx(false, |ctx, site| {
        let plan = server::as_shown(ctx, site, &found, &to, &view, false).unwrap();
        server::fetch(ctx, site, &plan, &mut NoProgress).unwrap()
    });
    crate::server::add::add_with(&w.b.dirs, &to, &refs, AddOptions::default(), &mut NoProgress).unwrap();
    assert_eq!(on(&to.dir.clone().unwrap()), ["night 2.0.0", "stars 1.0.0", "wax 1.0.0"]);
}

#[test]
fn an_update_that_only_takes_a_file_out_goes_on_the_players_word_and_says_what_went() {
    let mut w = lamps("optional-only-out");
    w.choose("lamps", &["Chimes"]);
    // (an older launcher updates the main file alone, and leaves the other as an ordinary mod)
    let mv = w.publish_with(new("lamps", "1.1.0", &["lamp"]), &[NIGHT]);
    w.install(&mv);
    w.from_file_that_needs(&["bells"], "1.0.0", "x", &["chimes"]);
    let plan = w.plan(&["chimes"]);
    assert_eq!((plan.groups[0].mods.len(), plan.groups[0].leaves.len()), (0, 1), "{plan:?}");
    // a mod that needs it keeps it, and the failure is about it
    let done = w.update(&plan);
    let [Outcome::Failed(f)] = done.as_slice() else { panic!("{done:?}") };
    assert_eq!((f.names.clone(), f.mods.clone()), (names(&["CHIMES"]), names(&["kiln/chimes"])));
    assert!(f.error.message.contains("BELLS"), "{:?}", f.error);
    assert_eq!(w.mods(), ["bells 1.0.0", "chimes 1.0.0", "lamp 1.1.0"]);

    w.take_out("bells");
    let done = w.update(&plan);
    let [Outcome::Updated(s)] = done.as_slice() else { panic!("{done:?}") };
    assert_eq!((s.mods.len(), s.leaving.iter().map(|l| l.name.as_str()).collect::<Vec<_>>()), (0, vec!["CHIMES"]));
    assert_eq!(w.mods(), ["lamp 1.1.0"]);
    w.undo(s.history);
    assert_eq!(w.mods(), ["chimes 1.0.0", "lamp 1.1.0"]);
}

#[test]
fn a_download_that_fails_leaves_every_mod_of_the_version_as_it_was() {
    let mut w = lamps("optional-broken-off");
    w.choose("lamps", &["Night"]);
    let night = beside("Night", &[("night", "2.1.0"), ("stars", "1.0.0")]);
    w.publish_with(new("lamps", "1.1.0", &["lamp"]), &[night]);
    let url = format!("https://cdn.frostdev.io/f/{}.zip", crate::hash::sha256_hex(&night.zip()));
    w.b.site.put(&url, super::site::ok(b"half of it".to_vec()));
    let plan = w.plan(&["lamp"]);
    assert!(matches!(w.update(&plan).as_slice(), [Outcome::Failed(_)]));
    assert_eq!(w.mods(), ["lamp 1.0.0", "night 2.0.0", "stars 1.0.0"]);
    w.b.site.put(&url, super::site::ok(night.zip()));
    updated(&w.update(&plan));
    assert_eq!(w.mods(), ["lamp 1.1.0", "night 2.1.0", "stars 1.0.0"]);
}

#[test]
fn two_projects_with_the_same_mod_in_a_file_do_not_touch_each_others() {
    let mut w = lamps("optional-shared");
    w.publish_with(new("torches", "1.0.0", &["torch"]), &[beside("Torch chimes", &[("chimes", "3.0.0")])]);
    w.choose("lamps", &["Chimes"]);
    w.choose("torches", &[]);
    assert_eq!(w.mods(), ["chimes 1.0.0", "lamp 1.0.0", "torch 1.0.0"]);
    let (_, view, _) = w.ticked("torches", &["Torch chimes"]);
    assert_eq!(view.optional[0].instead[0].version, "1.0.0", "the list says whose place it takes");
    w.choose("torches", &["Torch chimes"]);
    assert_eq!(list(&w.view("lamps", None).0.optional), ["Chimes", "Night"]);
    // from here on it is the other project's: neither an update nor a tick of the first one takes it away
    w.publish_with(new("lamps", "1.1.0", &["lamp"]), &[NIGHT]);
    updated(&w.update(&w.plan(&["lamp"])));
    w.choose("lamps", &["Night"]);
    w.choose("lamps", &[]);
    assert_eq!(w.mods(), ["chimes 3.0.0", "lamp 1.1.0", "torch 1.0.0"]);
    w.choose("torches", &[]);
    assert_eq!(w.mods(), ["lamp 1.1.0", "torch 1.0.0"]);
}
