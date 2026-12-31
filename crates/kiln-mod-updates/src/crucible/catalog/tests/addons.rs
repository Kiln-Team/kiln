//! A mod that needs a newer version of another one the profile or the server has ("heights" needs "riders" 2.0.0 or
//! newer): both go in as one, or it stops with its sentence before anything is downloaded.

use super::server::{Staging, history, on};
use super::updates::pass;
use super::updates_world::*;
use crate::crucible::catalog::at_once::{Ask, Press};
use crate::crucible::catalog::install::{self, Also, Row, View};
use crate::manifest::ModKind;
use crate::modpack::pack;
use crate::server::add::AddOptions;
use crate::task::NoProgress;
use crate::updates::apply::server::{self as servers, Live};
use crate::updates::apply::{Outcome, Plan, Source, Why};
use crate::updates::auto::Rule;
use crate::updates::choice::{self, Choice};

/// The add-on, which works with `range` of "riders".
fn heights<'a>(version: &'a str, range: &'a [(&'a str, &'a str)]) -> New<'a> {
    New { needs: &[("riders", Some("riders"))], ranges: range, stated: true, ..new("heights", version, &["heights"]) }
}

const NEW_RIDERS: &[(&str, &str)] = &[("riders", ">=2.0.0")];

/// "riders" 1.0.0 in the profile, 2.0.0 on the site, and the add-on that needs it.
fn too_old(tag: &str) -> World {
    let mut w = world(tag);
    let old = w.publish(new("riders", "1.0.0", &["riders"]));
    w.install(&old);
    w.publish(new("riders", "2.0.0", &["riders"]));
    w.publish(heights("1.0.0", NEW_RIDERS));
    w
}

fn also(name: &str, have: Option<&str>, version: &str, needed_by: &str) -> Also {
    Also { name: name.into(), version: version.into(), needed_by: needed_by.into(), have: have.map(str::to_string), part: false }
}

impl World {
    /// What stops the add-on: said in the window, with nothing downloaded and nothing to press.
    fn stopped(&self, slug: &str) -> (String, Option<String>) {
        let before = (self.mods(), self.downloads());
        let (view, plan) = self.view(slug, None);
        let stopped = view.stopped.clone().unwrap_or_else(|| panic!("not stopped: {view:?}"));
        assert!(plan.groups.is_empty() && view.also.is_empty(), "{plan:?}");
        assert_eq!((self.mods(), self.downloads()), before);
        (stopped.message, stopped.page_url)
    }

    fn go(&self, plan: &Plan) -> u64 {
        updated(&self.with_ctx(false, |ctx, _| install::install(ctx, plan, false, &mut NoProgress).unwrap()))
    }
}

fn changes(view: &View) -> Vec<String> {
    view.also.iter().map(|a| format!("{} {} -> {} ({})", a.name, a.have.as_deref().unwrap_or("none"), a.version, a.needed_by)).collect()
}

#[test]
fn an_old_main_mod_is_updated_with_its_addon_and_undo_brings_it_back() {
    let w = too_old("addon");
    let had = w.downloads();
    let (view, plan) = w.view("heights", None);
    assert_eq!((view.row.clone(), view.stopped.clone()), (Row::New, None));
    assert_eq!(view.also, [also("RIDERS", Some("1.0.0"), "2.0.0", "HEIGHTS")]);
    assert_eq!(plan.groups.len(), 1);
    assert_eq!(view.download_bytes, plan.groups[0].mods[0].size.unwrap() + plan.groups[0].brings[0].source.size().unwrap());
    assert_eq!(w.downloads(), had, "looking downloads nothing");
    // the card's button does not do that unseen
    assert!(matches!(w.card("heights", None), Press::Ask(Ask::Also)), "{:?}", w.card("heights", None));

    let id = w.go(&plan);
    assert_eq!(w.mods(), ["heights 1.0.0", "riders 2.0.0"]);
    w.undo(id);
    assert_eq!(w.mods(), ["riders 1.0.0"]);
    // and it can be had again: both are in the Library now
    let (view, plan) = w.view("heights", None);
    assert_eq!((view.row, view.download_bytes), (Row::InLibrary, 0));
    w.go(&plan);
    assert_eq!(w.mods(), ["heights 1.0.0", "riders 2.0.0"]);
}

#[test]
fn a_main_mod_that_is_off_is_switched_on_with_its_addon() {
    let w = too_old("addon-off");
    w.switch_off("riders");
    let id = w.go(&w.view("heights", None).1);
    assert_eq!(w.mods(), ["heights 1.0.0", "riders 2.0.0"]);
    w.undo(id);
    assert_eq!(w.mods(), ["riders 1.0.0 off"]);
}

#[test]
fn a_copy_in_the_library_that_fits_comes_first() {
    let mut w = too_old("addon-library");
    let other = w.second_profile();
    let pid = std::mem::replace(&mut w.pid, other);
    updated(&w.update(&w.plan(&["riders"])));
    w.pid = pid;
    assert_eq!(w.mods(), ["riders 1.0.0"]);
    w.publish(new("riders", "2.1.0", &["riders"]));
    let (view, plan) = w.view("heights", None);
    assert_eq!(changes(&view), ["RIDERS 1.0.0 -> 2.0.0 (HEIGHTS)"]);
    assert_eq!(view.download_bytes, plan.groups[0].brings[0].source.size().unwrap(), "only the add-on");
    w.go(&plan);
    assert_eq!(w.mods(), ["heights 1.0.0", "riders 2.0.0"]);

    // one nobody knows the origin of, too
    let mut w = world("addon-library-file");
    w.from_file(&["riders"], "2.0.0", "mine");
    w.from_file(&["riders"], "1.0.0", "mine");
    w.publish(heights("1.0.0", NEW_RIDERS));
    let (view, plan) = w.view("heights", None);
    assert_eq!(changes(&view), ["RIDERS 1.0.0 -> 2.0.0 (HEIGHTS)"]);
    assert!(matches!(plan.groups[0].mods[0].source, Source::Library { .. }), "{plan:?}");
    w.go(&plan);
    assert_eq!(w.mods(), ["heights 1.0.0", "riders 2.0.0"]);
}

#[test]
fn what_the_new_version_brings_takes_away_and_needs_goes_with_it() {
    let mut w = world("addon-chain");
    let saddle = w.publish(new("saddle", "1.0.0", &["saddle"]));
    let old = w.publish(new("riders", "1.0.0", &["riders", "horse", "cart"]));
    w.install(&saddle);
    w.install(&old);
    w.publish(new("saddle", "3.0.0", &["saddle"]));
    w.publish(New { needs: &[("saddle", Some("saddle"))], ranges: &[("saddle", ">=2.0.0")], stated: true,
        ..new("riders", "2.0.0", &["riders", "horse", "boat"]) });
    w.publish(heights("1.0.0", NEW_RIDERS));
    let (view, plan) = w.view("heights", None);
    let part = |have: Option<&str>, name: &str| Also { part: true, ..also(name, have, "2.0.0", "RIDERS") };
    assert_eq!(view.also, [also("RIDERS", Some("1.0.0"), "2.0.0", "HEIGHTS"), part(Some("1.0.0"), "HORSE"),
        also("SADDLE", Some("1.0.0"), "3.0.0", "RIDERS"), part(None, "boat")]);
    assert_eq!(view.leaves, ["CART"]);
    assert_eq!(plan.groups.len(), 1);
    let id = w.go(&plan);
    assert_eq!(w.mods(), ["boat 2.0.0", "heights 1.0.0", "horse 2.0.0", "riders 2.0.0", "saddle 3.0.0"]);
    w.undo(id);
    assert_eq!(w.mods(), ["cart 1.0.0", "horse 1.0.0", "riders 1.0.0", "saddle 1.0.0"]);
}

#[test]
fn a_needed_mod_that_has_to_stay_stops_it() {
    let w = too_old("addon-stays");
    choice::set_mod(&w.b.dirs, ModKind::Kiln, "riders", Choice::Stay).unwrap();
    let (message, _) = w.stopped("heights");
    assert_eq!(message, "HEIGHTS needs RIDERS 2.0.0 or newer, but RIDERS stays on 1.0.0: you chose to stay on it. Change that in its menu first.");

    let mut w = world("addon-pack");
    let old = w.publish(new("riders", "1.0.0", &["riders"]));
    w.in_pack(&w.install(&old)[0]);
    w.publish(new("riders", "2.0.0", &["riders"]));
    w.publish(heights("1.0.0", NEW_RIDERS));
    let (message, _) = w.stopped("heights");
    assert_eq!(message, "HEIGHTS needs RIDERS 2.0.0 or newer, but RIDERS stays on 1.0.0: it comes from Cosy Pack. Change that in its menu first.");
    pack::set_managed(&w.b.dirs, &w.pid, ModKind::Kiln, "riders", true).unwrap();
    assert!(w.view("heights", None).0.stopped.is_none());
}

#[test]
fn a_copy_from_elsewhere_or_of_another_owner_stops_it() {
    let mut w = world("addon-elsewhere");
    w.from_file(&["riders"], "1.0.0", "mine");
    w.publish(new("riders", "2.0.0", &["riders"]));
    w.publish(heights("1.0.0", NEW_RIDERS));
    let (message, page) = w.stopped("heights");
    assert_eq!(message, "HEIGHTS needs RIDERS 2.0.0 or newer, and the 1.0.0 you have isn't from kiln.nexus. Update it where you got it, then try again.");
    assert_eq!(page.as_deref(), Some("https://kiln.nexus/mods/riders"));

    let mut w = too_old("addon-owner");
    w.belongs_to("riders", "bbbbbbbbbbbb");
    let (message, page) = w.stopped("heights");
    assert_eq!(message, "HEIGHTS needs RIDERS 2.0.0 or newer, and RIDERS comes from someone else now. Update RIDERS by itself first, if you trust them.");
    assert_eq!(page.as_deref(), Some("https://kiln.nexus/mods/riders"));
}

#[test]
fn a_newest_version_that_does_not_fit_stops_it() {
    let mut w = too_old("addon-newest");
    w.publish(heights("1.1.0", &[("riders", ">=3.0.0")]));
    let (message, page) = w.stopped("heights");
    assert_eq!(message, "HEIGHTS needs RIDERS 3.0.0 or newer. You have 1.0.0, and the newest on kiln.nexus is 2.0.0.");
    assert_eq!(page.as_deref(), Some("https://kiln.nexus/mods/riders"));
    // nothing is ever made older
    w.publish(heights("1.2.0", &[("riders", "<1.0.0")]));
    assert!(w.stopped("heights").0.starts_with("HEIGHTS needs RIDERS <1.0.0. You have 1.0.0"));
    // on hold: nothing is offered
    w.publish(heights("1.3.0", NEW_RIDERS));
    w.hold("riders");
    assert_eq!(w.stopped("heights").0, "HEIGHTS needs RIDERS 2.0.0 or newer, and kiln.nexus offers no version that fits. You have 1.0.0.");
}

#[test]
fn a_needed_version_for_a_newer_kiln_stops_it() {
    let mut w = too_old("addon-kiln");
    w.publish(New { api: ">=0.9.0", ..new("riders", "2.1.0", &["riders"]) });
    let (message, _) = w.stopped("heights");
    assert!(message.starts_with("RIDERS 2.1.0 needs a newer Kiln"), "{message}");
}

/// The add-on and "riders", both 1.0.0, and a 2.0.0 of each: the add-on's needs the other's.
fn both_old(tag: &str) -> World {
    let mut w = world(tag);
    let old = w.publish(new("riders", "1.0.0", &["riders"]));
    w.install(&old);
    let addon = w.publish(heights("1.0.0", &[]));
    w.install(&addon);
    w.publish(new("riders", "2.0.0", &["riders"]));
    w.publish(heights("2.0.0", NEW_RIDERS));
    w
}

#[test]
fn an_addons_update_brings_its_main_mods() {
    let w = both_old("addon-update");
    let plan = w.plan(&["heights"]);
    let mods: Vec<_> = plan.groups[0].mods.iter().map(|m| (m.id.as_str(), m.from.version.as_str(), m.version.as_str(), m.needed_by.as_deref())).collect();
    assert_eq!((plan.groups.len(), mods), (1, vec![("heights", "1.0.0", "2.0.0", None), ("riders", "1.0.0", "2.0.0", Some("HEIGHTS"))]));
    let id = updated(&w.update(&plan));
    assert_eq!(w.mods(), ["heights 2.0.0", "riders 2.0.0"]);
    w.undo(id);
    assert_eq!(w.mods(), ["heights 1.0.0", "riders 1.0.0"]);

    // the add-on's page does the same
    assert_eq!(changes(&w.view("heights", None).0), ["RIDERS 1.0.0 -> 2.0.0 (HEIGHTS)"]);
}

#[test]
fn an_addons_update_needs_its_main_mod_only_while_it_is_on_and_never_against_a_choice() {
    let w = both_old("addon-update-stays");
    // asked for together they are one group, each once
    let plan = w.plan(&["heights", "riders"]);
    assert_eq!((plan.groups.len(), plan.groups[0].mods.len()), (1, 2), "{plan:?}");

    choice::set_mod(&w.b.dirs, ModKind::Kiln, "riders", Choice::Stay).unwrap();
    let plan = w.plan(&["heights"]);
    assert!(plan.groups.is_empty(), "{plan:?}");
    assert_eq!((plan.blocked[0].id.as_str(), plan.blocked[0].why), ("heights", Why::Unavailable));
    assert!(plan.blocked[0].message.contains("RIDERS stays on 1.0.0: you chose to stay on it"), "{plan:?}");
    // an add-on that is off loads nothing, so it needs nothing newer
    w.switch_off("heights");
    updated(&w.update(&w.plan(&["heights"])));
    assert_eq!(w.mods(), ["heights 2.0.0 off", "riders 1.0.0"]);
}

/// Two updates the plan has as two groups, whose new versions need each other: one group, and nothing is in it twice.
#[test]
fn a_main_mod_another_group_updates_is_taken_from_there() {
    let mut w = world("addon-groups");
    let riders = w.publish(new("riders", "1.0.0", &["riders"]));
    let addon = w.publish(new("heights", "1.0.0", &["heights"]));
    w.install(&riders);
    w.install(&addon);
    w.publish(new("riders", "2.0.0", &["riders"]));
    w.publish(heights("2.0.0", NEW_RIDERS));
    for asked in [["riders", "heights"], ["heights", "riders"]] {
        let plan = w.plan(&asked);
        assert_eq!((plan.groups.len(), plan.blocked.len()), (1, 0), "{plan:?}");
        assert_eq!(plan.groups[0].mods.len(), 2, "{plan:?}");
    }
    updated(&w.update(&w.plan(&["riders", "heights"])));
    assert_eq!(w.mods(), ["heights 2.0.0", "riders 2.0.0"]);
}

#[test]
fn a_main_mod_that_is_not_automatic_keeps_its_addon_from_updating_itself() {
    let mut w = world("addon-auto");
    let riders = w.publish(new("riders", "1.0.0", &["riders"]));
    let addon = w.publish(new("heights", "1.0.0", &["heights"]));
    w.install(&riders);
    w.install(&addon);
    let new_riders = w.publish(new("riders", "2.0.0", &["riders"]));
    w.publish(heights("2.0.0", NEW_RIDERS));
    w.automatic("heights");
    let had = w.downloads();
    let report = pass(&w);
    assert!(report.updated.is_empty(), "{report:?}");
    assert_eq!((report.waiting[0].id.as_str(), &report.waiting[0].rules[..], report.waiting[0].with.as_deref()), ("heights", &[Rule::GroupWaits][..], Some("RIDERS")));
    assert_eq!((w.mods(), w.downloads()), (vec!["heights 1.0.0".to_string(), "riders 1.0.0".into()], had));

    // one the player went back from is not put in again for the other's sake
    w.automatic("riders");
    let id = updated(&w.update(&w.plan(&["riders"])));
    w.undo(id);
    let report = pass(&w);
    assert!(report.updated.is_empty(), "{report:?}");
    assert!(report.waiting.iter().any(|x| x.id == "heights" && x.with.as_deref() == Some("RIDERS")), "{report:?}");
    assert_eq!(w.mods(), ["heights 1.0.0", "riders 1.0.0"]);

    // with both on Automatic, the two go in as one
    w.take_back("riders", &new_riders, "withdrawn");
    w.publish(new("riders", "2.1.0", &["riders"]));
    let report = pass(&w);
    assert_eq!(report.updated.len(), 1, "{report:?}");
    assert_eq!(w.mods(), ["heights 2.0.0", "riders 2.1.0"]);
}

/// Only the add-on needs the other one: the main mod does not wait for it.
#[test]
fn a_main_mod_on_automatic_updates_itself_beside_an_addon_that_is_not() {
    let w = both_old("addon-auto-main");
    w.automatic("riders");
    let report = pass(&w);
    assert_eq!((report.updated.len(), &report.waiting[..]), (1, &[][..]), "{report:?}");
    assert_eq!(w.mods(), ["heights 1.0.0", "riders 2.0.0"]);

    // the copy of the add-on that is here would stop loading beside the new one: those two only go together
    let mut w = world("addon-auto-main-old");
    let riders = w.publish(new("riders", "1.0.0", &["riders"]));
    let addon = w.publish(heights("1.0.0", &[("riders", "<2.0.0")]));
    w.install(&riders);
    w.install(&addon);
    w.publish(new("riders", "2.0.0", &["riders"]));
    w.publish(heights("2.0.0", NEW_RIDERS));
    w.automatic("riders");
    let had = w.downloads();
    let report = pass(&w);
    assert!(report.updated.is_empty(), "{report:?}");
    assert_eq!((report.waiting[0].id.as_str(), &report.waiting[0].rules[..], report.waiting[0].with.as_deref()), ("riders", &[Rule::GroupWaits][..], Some("HEIGHTS")));
    assert_eq!((w.mods(), w.downloads()), (vec!["heights 1.0.0".to_string(), "riders 1.0.0".into()], had));
}

/// A second add-on of "riders".
fn trails<'a>(version: &'a str, range: &'a [(&'a str, &'a str)]) -> New<'a> {
    New { project: "trails", mods: &["trails"], ..heights(version, range) }
}

#[test]
fn two_addons_that_need_the_same_new_main_mod_are_one_group() {
    let mut w = both_old("addon-two");
    let old = w.publish(trails("1.0.0", &[]));
    w.install(&old);
    w.publish(trails("2.0.0", NEW_RIDERS));
    // the player went back from the new "riders", so the plan does not have it by itself
    w.undo(updated(&w.update(&w.plan(&["riders"]))));
    let plan = w.plan(&["riders", "heights", "trails"]);
    assert_eq!(plan.blocked.iter().map(|b| (b.id.as_str(), b.why)).collect::<Vec<_>>(), [("riders", Why::Undone)]);
    let mut mods: Vec<&str> = plan.groups.iter().flat_map(|g| &g.mods).map(|m| m.id.as_str()).collect();
    mods.sort();
    assert_eq!((plan.groups.len(), mods), (1, vec!["heights", "riders", "trails"]), "each once");
    let id = updated(&w.update(&plan));
    assert_eq!(w.mods(), ["heights 2.0.0", "riders 2.0.0", "trails 2.0.0"]);
    w.undo(id);
    assert_eq!(w.mods(), ["heights 1.0.0", "riders 1.0.0", "trails 1.0.0"]);
}

#[test]
fn two_addons_on_a_server_take_their_main_mod_once() {
    // "saddle" is not there at all, "riders" is too old
    for (tag, needs) in [("addon-server-two", "riders"), ("addon-server-two-new", "saddle")] {
        let mut w = world(tag);
        let to = w.server();
        let folder = to.dir.clone().unwrap();
        for slug in ["riders", "heights", "trails"] {
            w.publish(new(slug, "1.0.0", &[slug]));
            w.onto(&to, slug, AddOptions::default()).unwrap();
        }
        w.publish(new(needs, "2.0.0", &[needs]));
        let ranges = [(needs, ">=2.0.0")];
        let deps = [(needs, Some(needs))];
        for slug in ["heights", "trails"] {
            w.publish(New { needs: &deps, ranges: &ranges, stated: true, ..new(slug, "2.0.0", &[slug]) });
        }
        let host = Live::new(to.clone());
        let wanted = w.wanted(&["heights", "trails"]);
        let done: Vec<Outcome> = w.with_ctx(false, |ctx, _| {
            let plan = servers::plan(ctx, &host, &wanted, &mut NoProgress).unwrap();
            let fetched = servers::fetch(ctx, &host, &plan, None, &mut NoProgress).unwrap();
            fetched.ready.iter().map(|r| servers::put(ctx, &host, r, false, false, &mut NoProgress).unwrap()).collect()
        });
        let id = history(&done);
        let old = ["heights 1.0.0", "riders 1.0.0", "trails 1.0.0"];
        let now = on(&folder);
        assert!(now.contains(&format!("{needs} 2.0.0")) && now.contains(&"heights 2.0.0".into()) && now.contains(&"trails 2.0.0".into()), "{now:?}");
        w.with_ctx(false, |ctx, _| servers::take_back(ctx, &host, id, &mut NoProgress).map(drop).unwrap());
        assert_eq!(on(&folder), old);
    }
}

#[test]
fn a_main_mod_that_is_off_on_a_server_is_off_again_after_the_way_back() {
    let mut w = world("addon-server-off");
    let to = w.server();
    let folder = to.dir.clone().unwrap();
    w.publish(new("riders", "1.0.0", &["riders"]));
    w.onto(&to, "riders", AddOptions::default()).unwrap();
    let off = folder.join("kiln/mods/riders/.disabled");
    std::fs::write(&off, b"").unwrap();
    w.publish(new("riders", "2.0.0", &["riders"]));
    w.publish(heights("1.0.0", NEW_RIDERS));
    let host = Live::new(to.clone());
    let (found, view, _) = w.said(&host, "heights");
    let id = history(&w.onto_update(&host, &found, &view, false).unwrap());
    assert_eq!((on(&folder), off.exists()), (vec!["heights 1.0.0".to_string(), "riders 2.0.0".into()], false));
    w.with_ctx(false, |ctx, _| servers::take_back(ctx, &host, id, &mut NoProgress).map(drop).unwrap());
    assert_eq!((on(&folder), off.exists()), (vec!["riders 1.0.0".to_string()], true));
}

#[test]
fn a_server_gets_both_as_one_with_its_settings_and_a_way_back() {
    let mut w = world("addon-server");
    let to = w.server();
    let folder = to.dir.clone().unwrap();
    w.publish(new("riders", "1.0.0", &["riders"]));
    w.onto(&to, "riders", AddOptions::default()).unwrap();
    let settings = folder.join("kiln/config/riders.json");
    std::fs::create_dir_all(settings.parent().unwrap()).unwrap();
    std::fs::write(&settings, b"mine").unwrap();
    w.publish(new("riders", "2.0.0", &["riders"]));
    w.publish(heights("1.0.0", NEW_RIDERS));
    let host = Live::new(to.clone());
    let had = w.downloads();
    let (found, view, _) = w.said(&host, "heights");
    assert_eq!((view.row.clone(), view.update, view.stopped.is_none()), (Row::New, true, true), "{view:?}");
    assert_eq!(view.also, [also("RIDERS", Some("1.0.0"), "2.0.0", "HEIGHTS")]);
    assert_eq!(view.players, ["HEIGHTS", "RIDERS"], "whoever joins needs the new one of both");
    assert_eq!(w.downloads(), had, "looking downloads nothing");
    let id = history(&w.onto_update(&host, &found, &view, false).unwrap());
    assert_eq!(on(&folder), ["heights 1.0.0", "riders 2.0.0"]);
    assert_eq!(std::fs::read(&settings).unwrap(), b"mine");
    w.with_ctx(false, |ctx, _| servers::take_back(ctx, &host, id, &mut NoProgress).map(drop).unwrap());
    assert_eq!(on(&folder), ["riders 1.0.0"]);

    // a running one takes both at its next start
    let running = Staging::here(&w, &to);
    let (found, view, _) = w.said(&running, "heights");
    history(&w.onto_update(&running, &found, &view, false).unwrap());
    assert_eq!(on(&folder), ["riders 1.0.0"], "nothing changes before the start");
    running.restart();
    assert_eq!(on(&folder), ["heights 1.0.0", "riders 2.0.0"]);
}

#[test]
fn a_main_mod_put_on_a_server_by_hand_stops_it() {
    let mut w = world("addon-server-hand");
    let to = w.server();
    let folder = to.dir.clone().unwrap();
    w.publish(new("riders", "1.0.0", &["riders"]));
    w.onto(&to, "riders", AddOptions::default()).unwrap();
    std::fs::remove_file(folder.join("kiln/mods/riders/.kiln-source.json")).unwrap();
    w.publish(new("riders", "2.0.0", &["riders"]));
    w.publish(heights("1.0.0", NEW_RIDERS));
    let had = w.downloads();
    let (_, view, plan) = w.said(&Live::new(to.clone()), "heights");
    assert!(plan.is_empty() && view.also.is_empty(), "{view:?}");
    let message = view.stopped.unwrap().message;
    assert!(message.starts_with("HEIGHTS needs riders 2.0.0 or newer, and the 1.0.0 you have isn't from kiln.nexus."), "{message}");
    assert_eq!((on(&folder), w.downloads()), (vec!["riders 1.0.0".to_string()], had));
}

#[test]
fn an_update_on_a_server_brings_the_main_mods_too() {
    let mut w = world("addon-server-update");
    let to = w.server();
    let folder = to.dir.clone().unwrap();
    w.publish(new("riders", "1.0.0", &["riders"]));
    w.onto(&to, "riders", AddOptions::default()).unwrap();
    w.publish(new("heights", "1.0.0", &["heights"]));
    w.onto(&to, "heights", AddOptions::default()).unwrap();
    w.publish(new("riders", "2.0.0", &["riders"]));
    w.publish(heights("2.0.0", NEW_RIDERS));
    let host = Live::new(to.clone());
    let wanted = w.wanted(&["heights"]);
    let done: Vec<Outcome> = w.with_ctx(false, |ctx, _| {
        let plan = servers::plan(ctx, &host, &wanted, &mut NoProgress).unwrap();
        assert_eq!((plan.groups.len(), plan.groups[0].mods.len()), (1, 2), "{plan:?}");
        let fetched = servers::fetch(ctx, &host, &plan, None, &mut NoProgress).unwrap();
        fetched.ready.iter().map(|r| servers::put(ctx, &host, r, false, false, &mut NoProgress).unwrap()).collect()
    });
    history(&done);
    assert_eq!(on(&folder), ["heights 2.0.0", "riders 2.0.0"]);
}
