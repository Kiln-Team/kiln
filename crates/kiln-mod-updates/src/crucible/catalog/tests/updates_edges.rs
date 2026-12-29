//! kiln.nexus in the mod updates, where it is easy to do the wrong thing: who a yes was given to, copies the player
//! brought, versions taken back at a bad moment, downloads that change what they hold, and what the site is asked.

use super::updates::*;
use super::updates_world::*;
use super::*;
use crate::ErrorCode;
use crate::crucible::catalog::updates::Pulled;
use crate::crucible::catalog::updates::ledger::Ledger;
use crate::manifest::ModKind;
use crate::task::NoProgress;
use crate::updates::apply::{self, Outcome, Plan, SiteSteps, Why};
use crate::updates::auto::Rule;
use crate::updates::choice::{self, Choice};
use crate::updates::{UnknownReason, UpdateState, before};

fn failed(done: &[Outcome]) -> &crate::Error {
    match done {
        [Outcome::Failed(f)] => &f.error,
        o => panic!("not one failure: {o:?}"),
    }
}

fn reason(e: &crate::Error) -> Option<&str> {
    e.detail.as_ref()?["reason"].as_str()
}

fn brings(plan: &Plan) -> Vec<String> {
    plan.groups.iter().flat_map(|g| &g.brings).map(|a| format!("{} {}", a.id, a.version)).collect()
}

/// The one reason all of a plan's mods stay.
fn stays(plan: &Plan) -> (Why, &str) {
    assert!(plan.groups.is_empty() && !plan.blocked.is_empty(), "{plan:?}");
    (plan.blocked[0].why, &plan.blocked[0].message)
}

// ------------------------------------------------------------------------------------------------ taken back

#[test]
fn a_pulled_version_in_the_library_is_not_offered_to_another_profile() {
    let (mut w, _) = lamp("edge-pulled-library");
    let other = w.second_profile();
    let second = w.publish(new("lamp", "1.1.0", &["lamp"]));
    updated(&w.update(&w.plan(&["lamp"])));
    assert_eq!(w.offers_in(&other).offered.len(), 1);
    w.hold("lamp");
    w.harmful("lamp", &second);
    let offers = w.offers_in(&other);
    assert!(offers.offered.is_empty(), "{offers:?}");
    assert!(w.plan_for(&other, &["lamp"]).groups.is_empty());

    // and with the earlier version offered again, the profile that has it has nothing to do
    let mut w = {
        let (mut w, first) = lamp("edge-pulled-back");
        let release = w.projects["lamp"].release.clone();
        let second = w.publish(new("lamp", "1.1.0", &["lamp"]));
        updated(&w.update(&w.plan(&["lamp"])));
        w.projects.get_mut("lamp").unwrap().release = release;
        w.take_back("lamp", &second, "removed");
        assert_ne!(first, second);
        w
    };
    w.check();
    let note = w.notes().remove(0);
    assert_eq!((note.pulled, note.go_back.map(|r| r.version)), (Some(Pulled::Removed), Some("1.0.0".into())));
    assert!(w.plan(&["lamp"]).groups.is_empty(), "never a downgrade by Update");
    // a good newer one: that is what the warning leads with
    w.publish(new("lamp", "1.2.0", &["lamp"]));
    let note = w.notes_now().remove(0);
    assert_eq!((note.pulled, note.gone), (Some(Pulled::Removed), false), "{note:?}");
    assert_eq!(w.offers_in(&w.pid).offered[0].version, "1.2.0");
}

#[test]
fn a_withdrawn_version_with_a_newer_one_is_not_called_gone() {
    let (mut w, first) = lamp("edge-withdrawn");
    w.publish(new("lamp", "1.1.0", &["lamp"]));
    w.take_back("lamp", &first, "withdrawn");
    assert_eq!(w.notes_now(), []);
    assert_eq!(w.offers_in(&w.pid).offered.len(), 1);
}

#[test]
fn a_version_pulled_between_the_download_and_the_switch_stays_out() {
    let (mut w, _) = lamp("edge-between");
    let second = w.publish(new("lamp", "1.1.0", &["lamp"]));
    let plan = w.plan(&["lamp"]);
    let ready = w.with_ctx(false, |ctx, _| apply::fetch(ctx, &plan, None, &mut NoProgress).unwrap()).ready.remove(0);
    w.harmful("lamp", &second);
    let done = w.with_ctx(false, |ctx, _| apply::switch(ctx, &ready).unwrap());
    let e = failed(std::slice::from_ref(&done)).clone();
    assert!(e.code == ErrorCode::Refused && e.message.contains("may be harmful"), "{e:?}");
    assert_eq!(w.mods(), ["lamp 1.0.0"]);
}

#[test]
fn a_needed_mod_comes_from_the_library_unless_its_version_was_pulled() {
    let (mut w, _) = lamp("edge-needs-library");
    let old = w.publish(new("lib", "2.0.0", &["lib"]));
    w.install(&old);
    w.take_out("lib");
    w.publish(New { needs: &[("lib", Some("lib"))], ..new("lamp", "1.1.0", &["lamp"]) });
    let plan = w.plan(&["lamp"]);
    // the plan says what comes along, also when there is nothing to download for it
    assert_eq!(brings(&plan), ["lib 2.0.0"]);
    assert!(matches!(plan.groups[0].brings[0].source, apply::Source::Library { .. }), "{plan:?}");

    w.publish(new("lib", "2.1.0", &["lib"]));
    w.harmful("lib", &old);
    let plan = w.plan(&["lamp"]);
    assert_eq!(brings(&plan), ["lib 2.1.0"]);
    updated(&w.update(&plan));
    assert_eq!(w.mods(), ["lamp 1.1.0", "lib 2.1.0"]);
}

#[test]
fn a_mod_that_does_not_work_beside_another_is_not_put_beside_it() {
    let (mut w, _) = lamp("edge-clash");
    w.from_file(&["bell"], "1.0.0", "mine");
    w.publish(New { clashes: &[("bell", "<2.0.0")], ..new("lamp", "1.1.0", &["lamp"]) });
    let plan = w.plan(&["lamp"]);
    let (why, message) = stays(&plan);
    assert!(why == Why::Unavailable && message.contains("doesn't work together with BELL 1.0.0"), "{message}");
    w.switch_off("bell");
    updated(&w.update(&w.plan(&["lamp"])));
}

// ------------------------------------------------------------------------------------------------ whose it is

#[test]
fn a_yes_is_for_one_owner_and_given_where_the_owner_is_known() {
    let (mut w, _) = lamp("edge-owner");
    w.publish(new("lamp", "1.1.0", &["lamp"]));
    w.belongs_to("lamp", "bbbbbbbbbbbb");
    // a yes from before the plan knows whose it is counts for nothing
    let mut wanted = w.wanted(&["lamp"]);
    wanted[0].confirmed = true;
    let mut plan = w.with_ctx(false, |ctx, _| apply::plan(ctx, &w.pid, &wanted, &mut NoProgress).unwrap());
    assert!(!plan.groups[0].mods[0].confirmed);
    // said yes, and it changes hands once more before the download
    plan.groups[0].mods[0].confirmed = true;
    w.belongs_to("lamp", "cccccccccccc");
    let done = w.update(&plan);
    assert_eq!((failed(&done).code, reason(failed(&done))), (ErrorCode::Conflict, Some("new-owner")));
    // or while it waits for the game
    let mut plan = w.plan(&["lamp"]);
    plan.groups[0].mods[0].confirmed = true;
    w.update_later(&plan);
    w.belongs_to("lamp", "dddddddddddd");
    let done = w.apply_queued();
    assert!(failed(&done).message.contains("someone else"), "{done:?}");
    assert_eq!((w.mods(), apply::queued(&w.b.dirs).unwrap().len()), (vec!["lamp 1.0.0".to_string()], 0));

    let mut plan = w.plan(&["lamp"]);
    plan.groups[0].mods[0].confirmed = true;
    updated(&w.update(&plan));
    // the yes is kept for that owner, and asked again for the next
    w.publish(new("lamp", "1.2.0", &["lamp"]));
    assert_eq!(w.notes_now(), []);
    updated(&w.update(&w.plan(&["lamp"])));
    w.publish(new("lamp", "1.3.0", &["lamp"]));
    w.belongs_to("lamp", "aaaaaaaaaaaa");
    assert!(w.notes_now()[0].owner_changed);
    assert_eq!(reason(failed(&w.update(&w.plan(&["lamp"])))), Some("new-owner"));
}

#[test]
fn a_mod_linked_by_its_name_is_asked_about_when_its_project_changes_hands() {
    let mut w = world("edge-owner-name");
    w.publish(new("bell", "1.0.0", &["bell"]));
    w.from_file(&["bell"], "0.9.0", "mine");
    w.check();
    assert!(w.answer("bell", true));
    w.belongs_to("bell", "bbbbbbbbbbbb");
    assert!(w.notes_now()[0].owner_changed);
    assert_eq!(reason(failed(&w.update(&w.plan(&["bell"])))), Some("new-owner"));
}

#[test]
fn a_project_without_an_owner_mark_never_installs_itself_and_breaks_nothing() {
    let (mut w, _) = lamp("edge-no-owner");
    w.automatic("lamp");
    w.publish(new("lamp", "1.1.0", &["lamp"]));
    w.belongs_to("lamp", "");
    let report = pass(&w);
    assert_eq!((report.updated.len(), report.waiting[0].rules.as_slice()), (0, [Rule::OtherOwner].as_slice()), "{report:?}");
    assert_eq!(w.notes(), []);
    updated(&w.update(&w.plan(&["lamp"])));
}

#[test]
fn another_project_with_the_same_file_or_the_same_name_is_no_match() {
    let mut w = world("edge-match");
    // somebody else's upload of the file of "lamp", as their own mod
    w.publish(new("lamp", "1.0.0", &["lamp"]));
    let thief = w.publish(new("thief", "3.0.0", &["glow"]));
    let sha = w.projects["lamp"].release.as_ref().unwrap()["sha"].clone();
    w.projects.get_mut("lamp").unwrap().release = None;
    w.projects.get_mut("thief").unwrap().release.as_mut().unwrap()["sha"] = sha;
    w.serve();
    w.from_file(&["lamp"], "1.0.0", "lamp");
    w.check();
    // (the project that holds the name is asked about, by the name alone)
    assert_eq!(w.questions(), [("LAMP".to_string(), false)]);
    assert!(w.site().questions()[0].question.project != id_of("prj_", "thief"), "{thief}");
}

#[test]
fn a_project_that_no_longer_has_the_mod_offers_nothing_for_it() {
    let (mut w, _) = lamp("edge-moved");
    w.publish(new("lamp", "1.1.0", &["lamp"]));
    // staff gave the mod's name to another project
    w.projects.get_mut("lamp").unwrap().ids = vec!["other".into()];
    w.serve();
    let s = w.status("lamp");
    assert_eq!((s.state, s.reason), (UpdateState::Unknown, Some(UnknownReason::ReleaseRemoved)), "{s:?}");
    assert!(w.notes()[0].gone);
}

// ------------------------------------------------------------------------------------------------ the player's own copies

#[test]
fn a_copy_the_player_brought_is_never_made_older_or_replaced_unasked() {
    let w = wild("edge-own");
    // the new version brings "packs" 1.1.0; the player has a newer one of their own
    w.from_file(&["packs"], "5.0.0", "mine");
    let plan = w.plan(&["wild"]);
    assert_eq!(brings(&plan), [] as [&str; 0]);
    assert!(plan.groups[0].mods.iter().all(|m| m.id != "packs"), "{plan:?}");
    updated(&w.update(&plan));
    assert!(w.mods().contains(&"packs 5.0.0".to_string()), "{:?}", w.mods());

    // a mod known by its name only is compared by its own number, not the download's
    let mut w = world("edge-own-part");
    w.publish(New { own: &[("bear", "0.3.0")], ..new("wild", "2.0.0", &["wild", "bear"]) });
    w.from_file(&["bear"], "0.4.0", "mine");
    w.check();
    assert!(w.answer("bear", true));
    let plan = w.plan(&["bear"]);
    assert_eq!(stays(&plan).0, Why::NotNewer, "{plan:?}");
}

#[test]
fn the_mods_of_one_file_are_one_question_and_one_answer() {
    let mut w = world("edge-questions");
    w.publish(new("wild", "1.0.0", FOUR));
    w.from_file(FOUR, "1.0.0", "wild");
    w.check();
    assert_eq!(w.questions(), [("BEAR HERDS TRAILS WILD".to_string(), true)]);
    assert_eq!(w.site().questions()[0].mods.len(), 4, "the check after the answer is about all of them");
    // offline, and with a part of the list missing, what was asked stays asked
    w.offline(true);
    w.b.advance(HOUR);
    w.check();
    assert_eq!(w.questions().len(), 1);
    w.offline(false);
    assert!(w.answer("herds", true));
    assert_eq!(w.questions(), []);
    assert_eq!(Ledger::read(&w.b.dirs).entries.len(), 4);
    // from now on they are the site's
    w.publish(new("wild", "1.1.0", FOUR));
    updated(&w.update(&w.plan(&["bear"])));
    assert_eq!(w.mods(), ["bear 1.1.0", "herds 1.1.0", "trails 1.1.0", "wild 1.1.0"]);
}

// ------------------------------------------------------------------------------------------------ downloads of several mods

#[test]
fn an_update_that_would_only_take_the_mod_out_is_none() {
    let w = wild("edge-only-leaves");
    for id in ["wild", "bear", "herds"] {
        w.take_out(id);
    }
    let plan = w.plan(&["trails"]);
    let (why, message) = stays(&plan);
    assert!(why == Why::NotNewer && message.contains("no longer has TRAILS"), "{message}");
    assert_eq!(w.mods(), ["trails 1.0.0"]);
}

#[test]
fn stay_on_one_mod_keeps_its_download_also_when_it_would_leave() {
    for id in ["bear", "trails"] {
        let w = wild(&format!("edge-stay-{id}"));
        choice::set_mod(&w.b.dirs, ModKind::Kiln, id, Choice::Stay).unwrap();
        let plan = w.plan(&["wild"]);
        assert_eq!(stays(&plan).0, Why::Stays, "{id}: {plan:?}");
    }
}

#[test]
fn a_part_that_another_mod_needs_keeps_the_update_out() {
    let w = wild("edge-needed-part");
    w.from_file_that_needs(&["guide"], "1.0.0", "mine", &["trails"]);
    let done = w.update(&w.plan(&["wild"]));
    assert!(failed(&done).message.contains("GUIDE"), "{done:?}");
    assert_eq!(w.mods().len(), 5, "{:?}", w.mods());
}

/// "bear" is the very same file in every version.
fn with_a_same_part(w: &mut World, version: &str, mods: &[&str]) -> String {
    w.publish(New { own: &[("bear", "1.0.0")], ..new("wild", version, mods) })
}

#[test]
fn a_part_that_did_not_change_belongs_to_both_versions() {
    let mut w = world("edge-same-part");
    let first = with_a_same_part(&mut w, "1.0.0", &["wild", "bear"]);
    w.install(&first);
    let other = w.second_profile();
    with_a_same_part(&mut w, "1.1.0", &["wild", "bear", "packs"]);
    let history = updated(&w.update(&w.plan(&["wild"])));
    assert_eq!(w.mods(), ["bear 1.0.0", "packs 1.1.0", "wild 1.1.0"]);

    // the other profile is still on the first one, and gets the new part too
    let plan = w.plan_for(&other, &["wild"]);
    assert_eq!(brings(&plan), ["packs 1.1.0"]);

    // back, and that version is not offered again; the next one is, with its new part
    w.undo(history);
    assert_eq!(w.mods(), ["bear 1.0.0", "wild 1.0.0"]);
    assert_eq!(stays(&w.plan(&["wild"])).0, Why::Undone);
    with_a_same_part(&mut w, "1.2.0", &["wild", "bear", "packs"]);
    let plan = w.plan(&["wild"]);
    assert_eq!(brings(&plan), ["packs 1.2.0"], "{plan:?}");
    updated(&w.update(&plan));
    assert_eq!(w.mods(), ["bear 1.0.0", "packs 1.2.0", "wild 1.2.0"]);
    assert_eq!(w.mods_of(&other), ["bear 1.0.0", "wild 1.0.0"], "another profile stays as it is");

    // only the first of its versions was pulled: the file is good
    w.take_back("wild", &first, "removed");
    assert_eq!(w.notes_now(), []);
}

#[test]
fn undo_goes_back_one_update_after_the_other() {
    let mut w = wild("edge-undo-twice");
    let one = updated(&w.update(&w.plan(&["wild"])));
    w.publish(new("wild", "1.2.0", &["wild", "herds", "packs", "night"]));
    let two = updated(&w.update(&w.plan(&["wild"])));
    assert_eq!(w.mods(), ["herds 1.2.0 off", "night 1.2.0", "packs 1.2.0", "wild 1.2.0"]);
    // the earlier one is not taken back under the later one
    assert!(!before::preview(&w.b.dirs, one).unwrap().possible);
    assert!(before::undo(&w.b.dirs, Some(&w.game), &CLOSED, one, &[]).is_err());
    w.undo(two);
    assert_eq!(w.mods(), AFTER);
    w.undo(one);
    assert_eq!(w.mods(), BEFORE);
}

#[test]
fn clean_up_leaves_what_undo_puts_back() {
    let w = wild("edge-clean-up");
    let history = updated(&w.update(&w.plan(&["wild"])));
    let unused = crate::library::unused(&w.b.dirs).unwrap();
    assert!(unused.iter().all(|r| r.id != "trails"), "{unused:?}");
    w.undo(history);
    assert_eq!(w.mods(), BEFORE);
}

#[test]
fn ids_are_compared_without_their_letter_case() {
    let mut w = world("edge-case");
    let first = w.publish(new("wild", "1.0.0", &["wild", "bear"]));
    w.install(&first);
    w.publish(New { capitals: true, ..new("wild", "1.1.0", &["wild", "bear", "packs"]) });
    updated(&w.update(&w.plan(&["wild"])));
    assert_eq!(w.mods(), ["bear 1.1.0", "packs 1.1.0", "wild 1.1.0"]);
}

#[test]
fn one_choice_counts_for_a_download_and_for_what_is_new_in_it() {
    let w = wild("edge-choice");
    let ids = |id: &str| {
        let mut v: Vec<String> = Ledger::read(&w.b.dirs).download_of(ModKind::Kiln, id).into_iter().map(|(_, m)| m).collect();
        v.sort();
        v
    };
    assert_eq!(ids("herds"), ["bear", "herds", "trails", "wild"]);
    let together = w.site().downloads(&w.pid).unwrap();
    assert_eq!((together.len(), together[0].name.as_str(), together[0].mods.len()), (1, "WILD", 4), "{together:?}");
    let all: Vec<(ModKind, String)> = ids("wild").into_iter().map(|m| (ModKind::Kiln, m)).collect();
    choice::set_mods(&w.b.dirs, &all, Choice::Automatic).unwrap();
    updated(&w.update(&w.plan(&["wild"])));
    assert_eq!(choice::load(&w.b.dirs).choices.of(ModKind::Kiln, "packs"), Choice::Automatic);
}

// ------------------------------------------------------------------------------------------------ by itself, and what is asked

#[test]
fn a_pass_asks_the_site_only_about_the_mods_set_to_automatic() {
    let (mut w, _) = lamp("edge-asks");
    let bell = w.publish(new("bell", "1.0.0", &["bell"]));
    w.install(&bell);
    let lamp = w.publish(new("lamp", "1.1.0", &["lamp"]));
    let bell = w.publish(new("bell", "1.1.0", &["bell"]));
    w.automatic("lamp");
    w.b.site.forget();
    let report = pass(&w);
    assert_eq!(report.updated.len(), 1, "{report:?}");
    let urls = w.b.site.urls();
    assert!(urls.iter().all(|u| !u.contains(&bell)), "{urls:?}");
    // its record and its file; nobody reads the page's text
    let mut about: Vec<&String> = urls.iter().filter(|u| !u.ends_with("/api/v1/") && *u != FEED_URL).collect();
    about.sort();
    assert_eq!(about, [&format!("https://cdn.frostdev.io/f/{}.zip", w.files[&lamp]), &record_url(&lamp)], "{urls:?}");
}

#[test]
fn what_brings_or_takes_a_mod_waits_before_anything_is_downloaded() {
    let w = wild("edge-auto-parts");
    for id in FOUR {
        w.automatic(id);
    }
    w.b.site.forget();
    let report = pass(&w);
    assert!(report.updated.is_empty() && !report.waiting.is_empty(), "{report:?}");
    assert!(report.waiting.iter().all(|x| x.rules == [Rule::BringsAnother]), "{report:?}");
    assert!(w.b.site.urls().iter().all(|u| !u.ends_with(".zip")), "{:?}", w.b.site.urls());
    assert_eq!(w.mods(), BEFORE);
}

#[test]
fn one_mod_of_a_download_that_is_not_automatic_keeps_the_others() {
    let mut w = world("edge-auto-mixed");
    let first = w.publish(new("wild", "1.0.0", &["wild", "bear"]));
    w.install(&first);
    w.publish(new("wild", "1.1.0", &["wild", "bear"]));
    w.automatic("wild");
    let report = pass(&w);
    assert!(report.updated.is_empty(), "{report:?}");
    assert_eq!(report.waiting[0].rules, [Rule::GroupWaits]);
    w.automatic("bear");
    assert_eq!(pass(&w).updated.len(), 1);
}

#[test]
fn a_version_for_another_build_of_the_game_does_not_install_itself() {
    let (mut w, _) = lamp("edge-builds");
    w.automatic("lamp");
    w.publish(New { builds: &["11111111"], ..new("lamp", "1.1.0", &["lamp"]) });
    let report = pass(&w);
    assert_eq!((report.updated.len(), report.waiting[0].rules.as_slice()), (0, [Rule::NotCompatible].as_slice()), "{report:?}");
    w.publish(New { builds: &["11111111", "26404966"], ..new("lamp", "1.2.0", &["lamp"]) });
    assert_eq!(pass(&w).updated.len(), 1);
}

#[test]
fn a_site_that_cannot_be_reached_is_tried_once_for_all_that_waits() {
    let (mut w, _) = lamp("edge-tries");
    let bell = w.publish(new("bell", "1.0.0", &["bell"]));
    w.install(&bell);
    w.publish(new("lamp", "1.1.0", &["lamp"]));
    w.publish(new("bell", "1.1.0", &["bell"]));
    let plan = w.plan(&["lamp", "bell"]);
    w.update_later(&plan);
    w.offline(true);
    w.b.advance(HOUR);
    w.b.site.forget();
    let done = w.apply_queued();
    assert!(done.len() == 2 && done.iter().all(|o| matches!(o, Outcome::Updated(_))), "{done:?}");
    assert!(w.b.site.urls().len() <= 2, "{:?}", w.b.site.urls());
}

#[test]
fn offline_an_old_no_longer_offered_says_couldn_t_check() {
    let (mut w, _) = lamp("edge-stale");
    w.hold("lamp");
    assert_eq!(stays(&w.plan(&["lamp"])).0, Why::NotNewer);
    w.offline(true);
    w.b.advance(HOUR);
    assert_eq!(stays(&w.plan(&["lamp"])).0, Why::NotChecked);
}

/// Undo asked with what the site knows, as the launcher asks it.
fn preview_as_asked(w: &World, history: u64) -> before::UndoPreview {
    let site = w.site();
    before::preview_unless(&w.b.dirs, history, &|r| site.taken_back(r)).unwrap()
}

fn undo_as_asked(w: &World, history: u64) -> crate::Result<before::Undone> {
    let site = w.site();
    before::undo_unless(&w.b.dirs, Some(&w.game), &CLOSED, history, &[], &|r| site.taken_back(r))
}

#[test]
fn a_profile_never_goes_back_to_a_version_taken_down_since() {
    let mut w = world("edge-undo-taken-down");
    let first = w.publish(new("wild", "1.0.0", &["wild"]));
    w.install(&first);
    w.publish(new("wild", "1.1.0", &["wild"]));
    let history = updated(&w.update(&w.plan(&["wild"])));
    w.check();
    let preview = preview_as_asked(&w, history);
    assert!(preview.possible && preview.taken_down.is_none(), "{preview:?}");

    // taken down after the preview: the press asks again
    w.take_back("wild", &first, "removed");
    w.check();
    let e = undo_as_asked(&w, history).unwrap_err();
    assert_eq!((e.code, &e.detail.as_ref().unwrap()["reason"]), (ErrorCode::Refused, &serde_json::json!("pulled")), "{e:?}");
    assert!(e.message.contains("1.0.0") && e.message.contains("Nothing was changed"), "{}", e.message);
    assert_eq!(w.mods(), ["wild 1.1.0"], "nothing changed");

    let preview = preview_as_asked(&w, history);
    let taken = preview.taken_down.expect("named");
    assert!(!preview.possible && taken.version == "1.0.0", "{taken:?}");
    assert!(preview.why_not.unwrap().contains("taken down"));
    // a build without the site asks nothing
    assert!(before::preview(&w.b.dirs, history).unwrap().possible);
}

#[test]
fn a_version_its_author_withdrew_is_still_gone_back_to() {
    let mut w = world("edge-undo-withdrawn");
    let first = w.publish(new("wild", "1.0.0", &["wild"]));
    w.install(&first);
    w.publish(new("wild", "1.1.0", &["wild"]));
    let history = updated(&w.update(&w.plan(&["wild"])));
    w.take_back("wild", &first, "withdrawn");
    w.check();
    assert!(preview_as_asked(&w, history).possible);
    undo_as_asked(&w, history).unwrap();
    assert_eq!(w.mods(), ["wild 1.0.0"]);
}
