//! kiln.nexus in the mod updates over the site of [`super::updates_world`]: what a check says, what goes in and what
//! Undo takes back, what waits for a game, a crash at every step, and what installs itself.

use super::updates_world::*;
use super::*;
use crate::ErrorCode;
use crate::crucible::catalog::updates::Pulled;
use crate::crucible::catalog::updates::ledger::Ledger;
use crate::task::NoProgress;
use crate::updates::apply::{self, Outcome, Step, Why};
use crate::updates::auto::{self, Pass, Rule};
use crate::updates::before;
use crate::updates::{Provider, UnknownReason, UpdateState};
use serde_json::json;

/// "lamp" 1.0.0 installed from the site.
pub fn lamp(tag: &str) -> (World, String) {
    let mut w = world(tag);
    let first = w.publish(new("lamp", "1.0.0", &["lamp"]));
    w.install(&first);
    (w, first)
}

#[test]
fn an_update_is_found_installed_counted_and_undone() {
    crate::quick::deadline::run(site_update_and_undo);
}

fn site_update_and_undo() {
    let (mut w, _) = lamp("site-update");
    let s = w.status("lamp");
    assert_eq!((s.state, s.page_url.as_deref()), (UpdateState::Current, Some("https://kiln.nexus/mods/lamp")));
    assert_eq!(s.source.as_ref().map(|x| x.provider), Some(Provider::Catalog));

    let second = w.publish(new("lamp", "1.1.0", &["lamp"]));
    w.b.site.forget();
    let s = w.status("lamp");
    assert_eq!((s.state, s.candidate_version.as_deref()), (UpdateState::Available, Some("1.1.0")));
    // the check asked for the index and the one public list, nothing about this PC's mods
    assert!(w.b.site.urls().iter().all(|u| u.ends_with("/api/v1/") || u == FEED_URL), "{:?}", w.b.site.urls());

    let plan = w.plan(&["lamp"]);
    assert_eq!((plan.groups.len(), plan.blocked.len()), (1, 0), "{plan:?}");
    assert!(plan.download_bytes > 0);
    let (history, counted) = w.with_ctx(false, |ctx, site| {
        let done = apply::update(ctx, &plan, None, &mut NoProgress).unwrap();
        (updated(&done), site.take_installed())
    });
    assert_eq!(counted, [second]);
    assert_eq!(w.mods(), ["lamp 1.1.0"]);
    assert_eq!(w.status("lamp").state, UpdateState::Current);

    w.undo(history);
    assert_eq!(w.mods(), ["lamp 1.0.0"]);
}

#[test]
fn a_split_list_is_read_whole() {
    let mut w = world("site-split");
    w.split = true;
    let first = w.publish(new("lamp", "1.0.0", &["lamp"]));
    for other in ["anvil", "bell", "cask"] {
        w.publish(new(other, "1.0.0", &[other]));
    }
    w.install(&first);
    w.publish(new("lamp", "1.1.0", &["lamp"]));
    assert_eq!(w.status("lamp").state, UpdateState::Available);
    updated(&w.update(&w.plan(&["lamp"])));
    assert_eq!(w.mods(), ["lamp 1.1.0"]);
}

#[test]
fn couldn_t_check_never_reads_as_up_to_date() {
    let (mut w, _) = lamp("site-offline");
    assert_eq!(w.status("lamp").state, UpdateState::Current);

    w.offline(true);
    w.b.advance(HOUR);
    let s = w.status("lamp");
    assert_eq!((s.state, s.stale), (UpdateState::Unknown, true), "{s:?}");

    // a newer version that was seen stays, marked old
    w.offline(false);
    w.publish(new("lamp", "1.1.0", &["lamp"]));
    assert_eq!(w.status("lamp").state, UpdateState::Available);
    w.offline(true);
    w.b.advance(HOUR);
    let s = w.status("lamp");
    assert_eq!((s.state, s.stale), (UpdateState::Available, true), "{s:?}");

    // the clock a month on: the list is too old to say anything
    w.offline(false);
    w.b.advance(30 * 24 * HOUR);
    let s = w.status("lamp");
    assert!(s.stale && s.state != UpdateState::Current, "{s:?}");
    assert_eq!(w.plan(&["lamp"]).groups.len(), 0, "nothing goes in by an old list");

    // a list that does not pass is no list
    let (w2, _) = lamp("site-bad-list");
    w2.b.advance(HOUR);
    w2.b.site.put(FEED_URL, super::site::ok(fixture("feed-fail-bad-signature.json")));
    let s = w2.status("lamp");
    assert_ne!(s.state, UpdateState::Current, "{s:?}");
}

#[test]
fn a_held_or_withdrawn_version_stays_and_is_not_offered() {
    let (mut w, _) = lamp("site-held");
    w.hold("lamp");
    let s = w.status("lamp");
    assert_eq!((s.state, s.reason), (UpdateState::Unknown, Some(UnknownReason::ReleaseRemoved)), "{s:?}");
    let note = &w.notes()[0];
    assert_eq!((note.id.as_str(), note.gone, note.pulled, note.go_back.as_ref()), ("lamp", true, None, None));
    // not a check that failed: nothing to try again
    assert_eq!(w.plan(&["lamp"]).blocked[0].why, Why::NotNewer);

    let (mut w, first) = lamp("site-withdrawn");
    w.take_back("lamp", &first, "withdrawn");
    w.check();
    let note = &w.notes()[0];
    assert_eq!((note.gone, note.pulled), (true, None), "{note:?}");
    assert_eq!(w.mods(), ["lamp 1.0.0"]);
}

#[test]
fn a_pulled_version_warns_offers_the_earlier_one_and_is_never_removed() {
    // (`quarantined` that names no file is a takedown, not a file that may do harm)
    for (why, file, says) in [("quarantined", true, Pulled::Harmful), ("quarantined", false, Pulled::Removed), ("removed", false, Pulled::Removed),
        ("something-new", false, Pulled::Removed)]
    {
        let (mut w, _) = lamp(&format!("site-pulled-{why}-{file}"));
        let second = w.publish(new("lamp", "1.1.0", &["lamp"]));
        updated(&w.update(&w.plan(&["lamp"])));
        w.hold("lamp");
        if file { w.harmful("lamp", &second) } else { w.take_back("lamp", &second, why) }
        w.check();
        let note = w.notes().remove(0);
        assert_eq!(note.pulled, Some(says), "{why}: {note:?}");
        assert_eq!(note.go_back.as_ref().map(|r| r.version.as_str()), Some("1.0.0"), "{why}");
        assert_eq!(note.page_url.as_deref(), Some("https://kiln.nexus/mods/lamp"));
        assert_eq!(w.mods(), ["lamp 1.1.0"], "nothing is removed");

        // the warning stays while the site can't be reached, however long
        w.offline(true);
        w.b.advance(10 * 24 * HOUR);
        w.check();
        assert_eq!(w.notes()[0].pulled, Some(says), "{why}");
        w.check_offline();
        assert_eq!(w.notes()[0].pulled, Some(says), "{why}");
    }
}

/// The very bytes the site has, from somewhere else.
#[test]
fn a_harmful_file_warns_wherever_it_came_from_and_a_takedown_only_who_has_it_from_the_site() {
    let mut w = world("site-pulled-file");
    let first = w.publish(new("lamp", "1.0.0", &["lamp"]));
    w.from_file(&["lamp"], "1.0.0", "lamp");
    w.check();
    assert_eq!(w.notes(), []);
    // the true author's own file may be what was taken down
    w.take_back("lamp", &first, "removed");
    w.check();
    assert_eq!(w.notes(), []);

    let mut w = world("site-pulled-linked");
    let first = w.publish(new("lamp", "1.0.0", &["lamp"]));
    w.from_file(&["lamp"], "1.0.0", "lamp");
    w.check();
    assert!(w.answer("lamp", true));
    w.take_back("lamp", &first, "removed");
    w.check();
    assert_eq!(w.notes().remove(0).pulled, Some(Pulled::Removed), "the player said it is that project");

    let mut w = world("site-harmful-file");
    let first = w.publish(new("lamp", "1.0.0", &["lamp"]));
    w.from_file(&["lamp"], "1.0.0", "lamp");
    w.harmful("lamp", &first);
    w.check();
    let note = w.notes().remove(0);
    assert_eq!((note.pulled, note.go_back.as_ref(), note.gone), (Some(Pulled::Harmful), None, false), "{note:?}");
    assert_eq!(w.mods(), ["lamp 1.0.0"], "nothing is removed");
    // the same warning for a mod without anything of the site in the Library, offline
    w.offline(true);
    w.b.advance(20 * 24 * HOUR);
    assert_eq!(w.notes().remove(0).pulled, Some(Pulled::Harmful));
}

#[test]
fn a_new_owner_is_told_and_nothing_installs_itself() {
    let (mut w, _) = lamp("site-owner");
    w.automatic("lamp");
    w.publish(new("lamp", "1.1.0", &["lamp"]));
    w.belongs_to("lamp", "bbbbbbbbbbbb");
    w.check();
    assert!(w.notes()[0].owner_changed);
    let report = pass(&w);
    assert!(report.updated.is_empty(), "{report:?}");
    assert_eq!(report.waiting[0].rules, [Rule::OtherOwner], "{report:?}");
    assert_eq!(w.mods(), ["lamp 1.0.0"]);
    // by hand it goes in only with a yes, and nothing is downloaded before that
    let mut plan = w.plan(&["lamp"]);
    let refused = w.update(&plan);
    let [Outcome::Failed(f)] = &refused[..] else { panic!("{refused:?}") };
    assert_eq!((f.error.code, f.error.detail.as_ref().unwrap()["reason"].as_str()), (ErrorCode::Conflict, Some("new-owner")), "{f:?}");
    assert_eq!(w.mods(), ["lamp 1.0.0"]);
    let held = crate::library::list(&w.b.dirs, None).unwrap().into_iter().filter(|e| e.id == "lamp").flat_map(|e| e.versions).count();
    assert_eq!(held, 1);
    // nor after the file is in the Library: what counts is whose the copy in the profile is
    plan.groups[0].mods[0].confirmed = true;
    w.with_ctx(false, |ctx, _| apply::fetch(ctx, &plan, None, &mut NoProgress).unwrap());
    let report = pass(&w);
    assert!(report.updated.is_empty(), "{report:?}");
    assert_eq!(report.waiting[0].rules, [Rule::OtherOwner], "{report:?}");
    assert_eq!(w.mods(), ["lamp 1.0.0"]);

    let mut plan = w.plan(&["lamp"]);
    plan.groups[0].mods[0].confirmed = true;
    updated(&w.update(&plan));
    assert_eq!(w.mods(), ["lamp 1.1.0"]);
}

/// One automatic pass at the site's time.
pub fn pass(w: &World) -> auto::Report {
    let statuses = w.check();
    let pass = Pass { profile: &w.pid, busy: &|| false, now: w.secs() };
    w.with_site(w.site().unattended(), false, |ctx, _| auto::run(ctx, &statuses, &pass, &mut NoProgress))
}

#[test]
fn a_release_installs_itself_as_soon_as_a_check_finds_it() {
    crate::quick::deadline::run(automatic_site_update);
}

fn automatic_site_update() {
    let (mut w, _) = lamp("site-auto");
    w.automatic("lamp");

    w.publish(New { age: 60, ..new("lamp", "1.1.0", &["lamp"]) });
    let report = pass(&w);
    assert_eq!(report.updated.len(), 1, "{report:?}");
    assert_eq!(w.mods(), ["lamp 1.1.0"]);
    // this computer's clock is half a day behind the site's: the version came out tomorrow
    w.publish(New { age: -12 * HOUR, ..new("lamp", "1.2.0", &["lamp"]) });
    let report = pass(&w);
    assert_eq!(report.updated.len(), 1, "{report:?}");
    assert_eq!(w.mods(), ["lamp 1.2.0"]);
}

#[test]
fn a_beta_never_installs_itself() {
    let (mut w, _) = lamp("site-beta");
    w.automatic("lamp");
    // the project has no release any more, only a beta
    w.projects.get_mut("lamp").unwrap().release = None;
    w.publish(New { beta: true, ..new("lamp", "1.1.0", &["lamp"]) });
    let report = pass(&w);
    assert!(report.updated.is_empty(), "{report:?}");
    assert_eq!(report.waiting[0].rules, [Rule::Beta]);
}

#[test]
fn a_mod_from_elsewhere_is_asked_about_once_and_a_name_alone_never_installs_itself() {
    let mut w = world("site-match");
    w.publish(new("lamp", "1.0.0", &["lamp"]));
    w.publish(new("bell", "1.0.0", &["bell"]));
    // two projects hold "cask": no question, no guess
    w.publish(new("cask", "1.0.0", &["cask"]));
    w.publish(new("cask-two", "1.0.0", &["cask"]));
    w.from_file(&["lamp"], "1.0.0", "lamp"); // the site's bytes
    w.from_file(&["bell"], "0.9.0", "mine"); // only the name
    w.from_file(&["cask"], "1.0.0", "mine");
    w.from_file(&["kettle"], "1.0.0", "mine"); // the site does not know it
    w.projects.get_mut("bell").unwrap().adult = true;
    w.serve();
    let statuses = w.check();
    assert!(statuses.iter().all(|s| s.source.as_ref().is_none_or(|x| x.provider != Provider::Catalog)), "nothing before an answer: {statuses:?}");
    let labels: Vec<_> = w.site().questions().into_iter().map(|q| (q.question.library_ref.id, q.question.adult)).collect();
    assert_eq!(labels.iter().filter(|(_, adult)| *adult).map(|(id, _)| id.as_str()).collect::<Vec<_>>(), ["bell"], "{labels:?}");
    assert_eq!(w.questions(), [("BELL".to_string(), false), ("LAMP".to_string(), true)]);

    assert!(w.answer("lamp", true));
    assert!(w.answer("bell", true));
    assert!(!w.answer("cask", true), "nothing was asked");
    let statuses = w.check();
    assert_eq!(w.status_in(&statuses, "lamp").state, UpdateState::Current);
    let bell = w.status_in(&statuses, "bell");
    assert_eq!((bell.state, bell.candidate_version.as_deref()), (UpdateState::Available, Some("1.0.0")), "{bell:?}");
    assert_eq!(w.questions(), []);

    // matched by name only: it has the Update button, and never installs itself
    w.automatic("bell");
    let report = pass(&w);
    assert!(report.updated.is_empty(), "{report:?}");
    assert!(report.waiting[0].rules.contains(&Rule::OtherSource), "{report:?}");
    updated(&w.update(&w.plan(&["bell"])));
    assert!(w.mods().contains(&"bell 1.0.0".to_string()), "{:?}", w.mods());
}

#[test]
fn a_no_is_kept() {
    let mut w = world("site-match-no");
    w.publish(new("lamp", "1.0.0", &["lamp"]));
    w.from_file(&["lamp"], "0.9.0", "mine");
    w.check();
    assert!(w.answer("lamp", false));
    let s = w.status("lamp");
    assert!(s.source.as_ref().is_none_or(|x| x.provider != Provider::Catalog), "{s:?}");
    assert_eq!(w.questions(), []);
    assert_eq!(Ledger::read(&w.b.dirs).entries, []);
}

#[test]
fn two_profiles_are_updated_one_at_a_time() {
    let (mut w, _) = lamp("site-profiles");
    let other = w.second_profile();
    w.publish(new("lamp", "1.1.0", &["lamp"]));
    updated(&w.update(&w.plan(&["lamp"])));
    assert_eq!((w.mods(), w.mods_of(&other)), (vec!["lamp 1.1.0".to_string()], vec!["lamp 1.0.0".to_string()]));
    // the other profile's copy has the update still, and gets it from the Library
    w.b.site.forget();
    updated(&w.update(&w.plan_for(&other, &["lamp"])));
    assert_eq!(w.mods_of(&other), ["lamp 1.1.0"]);
}

pub const FOUR: &[&str] = &["wild", "bear", "herds", "trails"];
pub const NEXT: &[&str] = &["wild", "bear", "herds", "packs"];

/// The four mods of "wild" 1.0.0 installed, "herds" switched off, and 1.1.0 published with one part less and one more.
pub fn wild(tag: &str) -> World {
    let mut w = world(tag);
    let first = w.publish(new("wild", "1.0.0", FOUR));
    w.install(&first);
    w.switch_off("herds");
    w.publish(new("wild", "1.1.0", NEXT));
    w
}

pub const BEFORE: [&str; 4] = ["bear 1.0.0", "herds 1.0.0 off", "trails 1.0.0", "wild 1.0.0"];
pub const AFTER: [&str; 4] = ["bear 1.1.0", "herds 1.1.0 off", "packs 1.1.0", "wild 1.1.0"];

#[test]
fn a_download_of_several_mods_goes_in_as_one_and_undo_puts_it_all_back() {
    let w = wild("site-parts");
    assert_eq!(w.mods(), BEFORE);
    // asking for one of them takes the download
    let plan = w.plan(&["wild"]);
    assert_eq!(plan.groups.len(), 1, "{plan:?}");
    let group = &plan.groups[0];
    let mut mods: Vec<&str> = group.mods.iter().map(|m| m.id.as_str()).collect();
    mods.sort();
    assert_eq!(mods, ["bear", "herds", "wild"]);
    assert_eq!(group.brings.iter().map(|a| a.id.as_str()).collect::<Vec<_>>(), ["packs"]);
    assert_eq!(group.leaves.iter().map(|l| l.id.as_str()).collect::<Vec<_>>(), ["trails"]);

    let history = updated(&w.update(&plan));
    assert_eq!(w.mods(), AFTER);
    let preview = before::preview(&w.b.dirs, history).unwrap();
    assert_eq!((preview.possible, preview.returns.as_slice()), (true, ["TRAILS".to_string()].as_slice()), "{preview:?}");
    w.undo(history);
    assert_eq!(w.mods(), BEFORE);
}

#[test]
fn a_part_that_the_import_leaves_out_does_not_stop_the_update() {
    let (mut w, _) = lamp("site-left-out");
    w.publish(New { left_out: true, ..new("lamp", "1.1.0", &["lamp"]) });
    updated(&w.update(&w.plan(&["lamp"])));
    assert_eq!(w.mods(), ["lamp 1.1.0"]);
}

#[test]
fn a_crash_at_any_step_leaves_the_old_mods_or_the_new_ones() {
    for step in Step::ALL {
        let w = wild(&format!("site-crash-{step:?}").to_lowercase());
        let plan = w.plan(&["wild"]);
        let ready = w.with_ctx(false, |ctx, _| {
            let mut fetched = apply::fetch(ctx, &plan, None, &mut NoProgress).unwrap();
            assert!(fetched.failed.is_empty(), "{:?}", fetched.failed);
            fetched.ready.remove(0)
        });
        w.with_ctx(false, |ctx, _| {
            apply::stop_for_tests(Some(step));
            let cut = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| apply::switch(ctx, &ready)));
            apply::stop_for_tests(None);
            assert!(cut.is_err(), "{step:?} was not reached");
            apply::recover(ctx).unwrap();
        });
        let now = w.mods();
        assert!(now == BEFORE || now == AFTER, "{step:?}: {now:?}");
        // and it can be done, or is done
        if now == BEFORE {
            updated(&w.update(&w.plan(&["wild"])));
        }
        assert_eq!(w.mods(), AFTER, "{step:?}");
    }
}

#[test]
fn a_version_pulled_while_it_waits_for_the_game_does_not_go_in() {
    let (mut w, _) = lamp("site-waiting");
    let second = w.publish(new("lamp", "1.1.0", &["lamp"]));
    let plan = w.plan(&["lamp"]);
    w.update_later(&plan);
    w.take_back("lamp", &second, "removed");
    let done = w.apply_queued();
    let [Outcome::Failed(f)] = done.as_slice() else { panic!("{done:?}") };
    assert!(f.error.message.contains("no longer offers"), "{}", f.error.message);
    assert_eq!(w.mods(), ["lamp 1.0.0"]);
    assert_eq!(apply::queued(&w.b.dirs).unwrap(), []);
}

#[test]
fn a_waiting_update_goes_in_when_the_game_closes_even_offline() {
    crate::quick::deadline::run(queued_site_update);
}

fn queued_site_update() {
    let (mut w, _) = lamp("site-waiting-offline");
    w.publish(new("lamp", "1.1.0", &["lamp"]));
    let plan = w.plan(&["lamp"]);
    w.update_later(&plan);
    // for weeks: the last list that passed counts
    w.offline(true);
    w.b.advance(20 * 24 * HOUR);
    updated(&w.apply_queued());
    assert_eq!(w.mods(), ["lamp 1.1.0"]);
}

#[test]
fn needed_mods_come_along_and_a_missing_one_is_named() {
    let (mut w, _) = lamp("site-needs");
    w.publish(new("lib", "2.0.0", &["lib"]));
    w.publish(New { needs: &[("lib", Some("lib"))], ..new("lamp", "1.1.0", &["lamp"]) });
    let plan = w.plan(&["lamp"]);
    assert_eq!(plan.groups[0].brings.iter().map(|a| (a.id.as_str(), a.version.as_str())).collect::<Vec<_>>(), [("lib", "2.0.0")], "{plan:?}");
    let history = updated(&w.update(&plan));
    assert_eq!(w.mods(), ["lamp 1.1.0", "lib 2.0.0"]);
    w.undo(history);
    assert_eq!(w.mods(), ["lamp 1.0.0"]);

    w.publish(New { needs: &[("tallow", None)], ..new("lamp", "1.2.0", &["lamp"]) });
    let plan = w.plan(&["lamp"]);
    assert!(plan.groups.is_empty(), "{plan:?}");
    let [blocked] = plan.blocked.as_slice() else { panic!("{plan:?}") };
    assert_eq!(blocked.why, Why::Unavailable);
    assert!(blocked.message.contains("TALLOW") && blocked.message.contains("can't get from kiln.nexus"), "{}", blocked.message);
    assert_eq!(blocked.page_url.as_deref(), Some("https://example.org/tallow"));
}

#[test]
fn a_kind_this_kiln_does_not_know_needs_a_newer_kiln() {
    let (mut w, _) = lamp("site-kind");
    // the mod itself, or one part of several
    for (version, mods) in [("1.1.0", &["lamp"][..]), ("1.2.0", &["lamp", "glow"][..])] {
        w.publish(New { kind: "hologram", ..new("lamp", version, mods) });
        let plan = w.plan(&["lamp"]);
        assert!(plan.groups.is_empty(), "{version}: {plan:?}");
        let [blocked] = plan.blocked.as_slice() else { panic!("{version}: {plan:?}") };
        assert_eq!(blocked.why, Why::NeedsNewerKiln, "{version}: {blocked:?}");
        assert_eq!(w.mods(), ["lamp 1.0.0"]);
    }
}

/// The list says the mod API a version needs, never the Kiln its own file asks for: that fails the group once the file is
/// here, and from then on the row and the plan say it.
#[test]
fn an_update_whose_own_file_asks_for_a_newer_kiln_stays_out() {
    let (mut w, _) = lamp("site-kiln-range");
    w.publish(New { kiln: Some(">=1.0.0-beta.1"), unsaid: true, ..new("lamp", "1.1.0", &["lamp"]) });
    assert_eq!(w.offers_in(&w.pid).offered.len(), 1);
    let plan = w.plan(&["lamp"]);
    assert_eq!((plan.groups.len(), plan.blocked.len()), (1, 0), "{plan:?}");
    let done = w.update(&plan);
    let [Outcome::Failed(f)] = done.as_slice() else { panic!("{done:?}") };
    let words = "LAMP 1.1.0 needs a newer Kiln (Kiln >=1.0.0-beta.1). Update Kiln first.";
    assert_eq!((f.error.code, f.error.message.as_str()), (ErrorCode::Unsupported, words));
    assert_eq!(f.error.detail, Some(json!({"needsKiln": ">=1.0.0-beta.1"})));
    assert_eq!(w.mods(), ["lamp 1.0.0"]);

    let offers = w.offers_in(&w.pid);
    let plan = w.plan(&["lamp"]);
    assert!(offers.offered.is_empty() && plan.groups.is_empty(), "{offers:?} {plan:?}");
    for blocked in [&offers.blocked, &plan.blocked] {
        let [b] = blocked.as_slice() else { panic!("{blocked:?}") };
        assert_eq!((b.why, b.api.as_deref(), b.needs_kiln.as_deref(), b.message.as_str()), (Why::NeedsNewerKiln, None, Some(">=1.0.0-beta.1"), words));
    }
    // the next version runs here again
    w.publish(New { kiln: Some(">=0.2"), ..new("lamp", "1.2.0", &["lamp"]) });
    updated(&w.update(&w.plan(&["lamp"])));
    assert_eq!(w.mods(), ["lamp 1.2.0"]);

    // a record that names it: the plan says it, and nothing is downloaded
    w.publish(New { kiln: Some(">=1.0.0-beta.1"), ..new("lamp", "1.3.0", &["lamp"]) });
    let plan = w.plan(&["lamp"]);
    let [b] = plan.blocked.as_slice() else { panic!("{plan:?}") };
    assert_eq!((plan.groups.len(), b.why, b.needs_kiln.as_deref(), b.message.as_str()),
        (0, Why::NeedsNewerKiln, Some(">=1.0.0-beta.1"), "LAMP 1.3.0 needs a newer Kiln (Kiln >=1.0.0-beta.1). Update Kiln first."));
    assert!(w.offers_in(&w.pid).offered.is_empty(), "and from then on the row");

    // or an older one: nobody is told to update Kiln
    w.publish(New { kiln: Some("<0.1"), ..new("lamp", "1.4.0", &["lamp"]) });
    let plan = w.plan(&["lamp"]);
    let [b] = plan.blocked.as_slice() else { panic!("{plan:?}") };
    assert_eq!((plan.groups.len(), b.why, b.needs_kiln.as_deref(), b.message.as_str()),
        (0, Why::Unavailable, None, "LAMP 1.4.0 is made for an older Kiln (Kiln <0.1) and doesn't load on this one. It stays as it is."));
}
