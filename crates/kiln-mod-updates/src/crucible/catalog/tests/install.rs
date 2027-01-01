//! Installing from a link: every row of the window, what goes into the profile, and that nothing does before the button.

use super::site::{Answer, status};
use super::updates_world::*;
use super::*;
use crate::crucible::catalog::ModLink;
use crate::crucible::catalog::install::{self, Found, From, Looked, Pulled, Row, View};
use crate::crucible::catalog::server::{self, ServerPlan, ServerView};
use crate::library;
use crate::server::add::{AddOptions, add_with};
use crate::server::instance::{InstanceKind, ServerInstance, ServerRunner};
use crate::manifest::{ModKind, UpdatesSpec};
use crate::modpack::pack;
use crate::task::NoProgress;
use crate::updates::apply::{self, Outcome, Plan};
use crate::updates::receipt;
use crate::updates::status::SourceOrigin;

fn link(slug: &str, mv: Option<&str>) -> ModLink {
    ModLink { slug: slug.into(), version: mv.map(str::to_string) }
}

const DAY: i64 = 24 * HOUR;

impl World {
    pub(super) fn look(&self, slug: &str, mv: Option<&str>) -> Looked {
        install::look(&self.site(), &link(slug, mv))
    }

    pub(super) fn found(&self, slug: &str, mv: Option<&str>) -> Box<Found> {
        match self.look(slug, mv) {
            Looked::Found(f) => f,
            other => panic!("not found: {other:?}"),
        }
    }

    pub(super) fn view(&self, slug: &str, mv: Option<&str>) -> (View, Plan) {
        let found = self.found(slug, mv);
        self.with_ctx(false, |ctx, site| install::view(ctx, site, &found, &self.pid).unwrap())
    }

    fn row(&self, slug: &str) -> Row {
        self.view(slug, None).0.row
    }

    /// The window's button.
    fn press(&self, slug: &str, mv: Option<&str>, confirmed: bool) -> Vec<Outcome> {
        let (_, plan) = self.view(slug, mv);
        self.with_ctx(false, |ctx, _| install::install(ctx, &plan, confirmed, &mut NoProgress).unwrap())
    }

    pub(super) fn downloads(&self) -> usize {
        self.b.site.urls().iter().filter(|u| u.starts_with("https://cdn.frostdev.io/f/")).count()
    }

    pub(super) fn withdrawn(&mut self, slug: &str, mv: &str, days_ago: i64) {
        let at = self.b.clock.load(Ordering::SeqCst) - days_ago * DAY;
        self.version_page(slug, mv, "withdrawn", at, &["lamp"]);
        self.take_back(slug, mv, "withdrawn");
    }

    fn ids(&self, kind: ModKind) -> Vec<String> {
        crate::profile::get(&self.b.dirs, &self.pid).unwrap().mods.list(kind).iter().map(|m| format!("{} {}", m.id, m.version)).collect()
    }
}

#[test]
fn a_new_mod_goes_in_on_the_button_and_undo_leaves_nothing() {
    let mut w = world("new");
    w.publish(new("lamps", "1.0.0", &["lamp"]));
    let (view, plan) = w.view("lamps", None);
    assert_eq!(view.row, Row::New);
    assert!(view.stopped.is_none() && view.also.is_empty() && view.parts.is_empty() && !view.running && !view.withdrawn, "{view:?}");
    assert!(view.download_bytes > 0);
    assert_eq!(plan.groups.len(), 1);
    assert!(w.mods().is_empty() && w.downloads() == 0, "nothing before the button");
    let history = updated(&w.press("lamps", None, false));
    assert_eq!(w.mods(), ["lamp 1.0.0"]);
    assert_eq!(w.row("lamps"), Row::Same { key: "kiln/lamp".into(), from: None });
    assert!(w.view("lamps", None).1.groups.is_empty(), "nothing to do for the same version");
    w.undo(history);
    assert!(w.mods().is_empty(), "{:?}", w.mods());
}

#[test]
fn a_mod_in_the_library_is_added_without_a_download() {
    let mut w = world("inlib");
    w.publish(new("lamps", "1.0.0", &["lamp"]));
    updated(&w.press("lamps", None, false));
    w.take_out("lamp");
    let (view, _) = w.view("lamps", None);
    assert_eq!(view.row, Row::InLibrary);
    assert_eq!(view.download_bytes, 0);
    let had = w.downloads();
    updated(&w.press("lamps", None, false));
    assert_eq!(w.mods(), ["lamp 1.0.0"]);
    assert_eq!(w.downloads(), had);
}

#[test]
fn an_older_version_is_updated_and_a_newer_one_is_used_only_on_its_button() {
    let mut w = world("older");
    let first = w.publish(new("lamps", "1.0.0", &["lamp"]));
    updated(&w.press("lamps", None, false));
    w.publish(new("lamps", "1.1.0", &["lamp"]));
    assert_eq!(w.row("lamps"), Row::Older { have: "1.0.0".into() });
    updated(&w.press("lamps", None, false));
    assert_eq!(w.mods(), ["lamp 1.1.0"]);
    let (view, plan) = w.view("lamps", Some(&first));
    assert_eq!(view.row, Row::Newer { have: "1.1.0".into() });
    assert_eq!(w.mods(), ["lamp 1.1.0"]);
    assert_eq!(plan.groups.len(), 1);
    updated(&w.press("lamps", Some(&first), true));
    assert_eq!(w.mods(), ["lamp 1.0.0"]);
}

#[test]
fn a_copy_from_elsewhere_is_replaced_and_a_packs_stays_the_packs() {
    let mut w = world("elsewhere");
    let lamp = w.from_file(&["lamp"], "0.9.0", "mine");
    w.publish(new("lamps", "1.0.0", &["lamp"]));
    let theirs = Row::Elsewhere { have: "0.9.0".into(), from: From::File, newer: false };
    assert_eq!(w.row("lamps"), theirs);
    // without the yes to that, the engine itself says no
    let (view, plan) = w.view("lamps", None);
    let done = w.with_ctx(false, |ctx, _| install::install(ctx, &plan, false, &mut NoProgress).unwrap());
    assert!(matches!(done.as_slice(), [Outcome::Failed(_)]), "{done:?}");
    assert_eq!(w.start(&w.found("lamps", None), &view, false).unwrap_err().detail.unwrap()["reason"], "changed");
    assert_eq!(w.mods(), ["lamp 0.9.0"]);

    let instance = w.b.dirs.profile(&w.pid).join("pack");
    let put = |rel: &str, v: serde_json::Value| {
        let p = instance.join(rel);
        std::fs::create_dir_all(p.parent().unwrap()).unwrap();
        std::fs::write(p, v.to_string()).unwrap();
    };
    put("instance.json", serde_json::json!({"format": 1, "pack": "cosy", "name": "Cosy Pack", "version": "1.0.0", "sha256": "a".repeat(64),
        "installed": "2026-12-01T00:00:00Z"}));
    put("base/kiln-modpack.json", serde_json::json!({"format": 2, "kind": "pack", "id": "cosy", "name": "Cosy Pack", "version": "1.0.0",
        "mods": [{"kind": "kiln", "id": "lamp", "version": "0.9.0", "path": "mods/kiln/lamp", "hash": lamp[0].hash}],
        "order": {}, "dropins": [], "overrides": []}));
    let (view, plan) = w.view("lamps", None);
    assert_eq!(view.row, Row::Pack { pack: "Cosy Pack".into(), keys: vec!["kiln/lamp".into()] });
    assert!(plan.groups.is_empty());

    pack::set_managed(&w.b.dirs, &w.pid, ModKind::Kiln, "lamp", true).unwrap();
    assert_eq!(w.row("lamps"), theirs);
    updated(&w.press("lamps", None, true));
    assert_eq!(w.mods(), ["lamp 1.0.0"]);
}

/// A version for older Kilns alone, by mod API or by its `kiln` range: nobody is told to update Kiln. (`beds`: the game's
/// Kiln is before it, and the one this launcher brings is past it.)
#[test]
fn a_version_for_an_older_kiln_is_said_to_be_that() {
    let mut w = world("older-kiln");
    w.publish(New { api: "0.1.x", ..new("lamps", "1.0.0", &["lamp"]) });
    w.publish(New { kiln: Some("<0.1"), ..new("bells", "1.0.0", &["bell"]) });
    w.publish(New { api: "~0.2.70", ..new("beds", "1.0.0", &["bed"]) });
    for slug in ["lamps", "bells", "beds"] {
        let (view, plan) = w.view(slug, None);
        assert!(view.row == Row::OlderKiln { has: crate::version().into() } && plan.groups.is_empty(), "{slug}: {view:?}");
    }
    // a record that doesn't say it: the window does once the file is here
    w.publish(New { kiln: Some("<0.1"), unsaid: true, ..new("rugs", "1.0.0", &["rug"]) });
    assert_eq!(w.row("rugs"), Row::New);
    let done = w.press("rugs", None, false);
    assert!(matches!(done.as_slice(), [Outcome::Failed(f)] if f.error.code == crate::ErrorCode::Refused && f.api.is_none()), "{done:?}");
    assert!(matches!(w.row("rugs"), Row::OlderKiln { .. }));
}

#[test]
fn no_kiln_and_a_newer_kiln_stop_it() {
    let mut w = world("kiln");
    w.publish(New { api: ">=0.9.0", ..new("lamps", "1.0.0", &["lamp"]) });
    let (view, plan) = w.view("lamps", None);
    let Row::NeedsKiln { api, needs_kiln: None, has } = &view.row else { panic!("{:?}", view.row) };
    assert!(api.as_deref() == Some(">=0.9.0") && has.starts_with("0.2.0-dev"), "{api:?} {has}");
    assert!(plan.groups.is_empty());
    // a Kiln that somebody built: it is there, and rules nothing out
    std::fs::write(w.game.path.join("kiln/kiln-core.dll"), b"another build").unwrap();
    let (view, _) = w.view("lamps", None);
    assert!(view.row == Row::New && view.unknown_fit, "{view:?}");
    std::fs::remove_file(w.game.path.join("kiln/kiln-core.dll")).unwrap();
    assert_eq!(w.row("lamps"), Row::NoKiln);
    assert!(w.mods().is_empty());
}

/// The record says the mod API a version needs, never the Kiln its own file asks for: the button says it once the file is
/// here, and the window from then on, before another download.
#[test]
fn a_mod_whose_own_file_asks_for_a_newer_kiln_stays_out() {
    let mut w = world("kiln-range");
    w.publish(New { kiln: Some(">=1.0.0-beta.1"), unsaid: true, ..new("lamps", "1.0.0", &["lamp"]) });
    assert_eq!(w.row("lamps"), Row::New);
    let done = w.press("lamps", None, false);
    let [Outcome::Failed(f)] = done.as_slice() else { panic!("{done:?}") };
    assert_eq!((f.error.code, f.error.message.as_str(), f.api.as_deref()),
        (crate::ErrorCode::Unsupported, "LAMPS 1.0.0 needs a newer Kiln (Kiln >=1.0.0-beta.1). Update Kiln first.", None));
    assert_eq!(f.error.detail, Some(serde_json::json!({"needsKiln": ">=1.0.0-beta.1"})));
    assert!(w.mods().is_empty());

    let (view, plan) = w.view("lamps", None);
    let Row::NeedsKiln { api: None, needs_kiln: Some(range), has } = &view.row else { panic!("{:?}", view.row) };
    assert!(range == ">=1.0.0-beta.1" && has.starts_with("0.2.0-dev"), "{range} {has}");
    assert!(plan.groups.is_empty(), "{plan:?}");
    assert_eq!(serde_json::to_value(&view.row).unwrap(), serde_json::json!({"row": "needs-kiln", "needsKiln": range, "has": has}));

    // the next version runs here again
    w.publish(New { kiln: Some(">=0.2"), ..new("lamps", "1.1.0", &["lamp"]) });
    assert_eq!(w.row("lamps"), Row::New);
    updated(&w.press("lamps", None, false));
    assert_eq!(w.mods(), ["lamp 1.1.0"]);
}

/// The site's checker reports the Kiln a mod asks for like a mod it needs, and the record names it so.
#[test]
fn the_kiln_a_record_names_is_no_mod_to_get_and_a_newer_one_is_said_before_the_download() {
    let mut w = world("kiln-need");
    w.publish(New { kiln: Some(">=0.2"), ..new("lamps", "1.0.0", &["lamp"]) });
    let (view, _) = w.view("lamps", None);
    assert!(view.row == Row::New && view.stopped.is_none() && view.also.is_empty(), "{view:?}");
    updated(&w.press("lamps", None, false));
    assert_eq!(w.mods(), ["lamp 1.0.0"]);

    w.publish(New { kiln: Some(">=1.0.0-beta.1"), ..new("lights", "1.0.0", &["light"]) });
    let (view, plan) = w.view("lights", None);
    assert!(matches!(&view.row, Row::NeedsKiln { api: None, needs_kiln: Some(range), .. } if range == ">=1.0.0-beta.1"), "{view:?}");
    assert!(plan.groups.is_empty(), "{plan:?}");

    // what else is no mod to get, and one that is
    w.publish(New { needs: &[("kiln/hello", None), ("emf/lua", None), ("xhl/xhl-core", None), ("emf/later!", None)], ..new("torches", "1.0.0", &["torch"]) });
    let (view, plan) = w.view("torches", None);
    assert!(view.row == Row::New && view.stopped.is_none() && view.also.is_empty() && plan.groups.len() == 1, "{view:?}");
    w.publish(New { needs: &[("emf/minimap", None)], ..new("candles", "1.0.0", &["candle"]) });
    let (view, _) = w.view("candles", None);
    assert_eq!(view.stopped.unwrap().message, "CANDLES needs minimap, which Kiln can't get from kiln.nexus. Add it yourself first.");
}

#[test]
fn what_was_taken_back_or_put_on_hold_says_so() {
    let cases: [(&str, Pulled); 3] = [("removed", Pulled::TakenDown), ("hidden", Pulled::OnHold), ("quarantined", Pulled::TakenDown)];
    for (why, pulled) in cases {
        let mut w = world(&format!("pulled-{why}"));
        let first = w.publish(new("lamps", "1.0.0", &["lamp"]));
        w.take_back("lamps", &first, why);
        for named in [None, Some(first.as_str())] {
            match w.look("lamps", named) {
                Looked::Pulled { why, other: false, .. } => assert_eq!(why, pulled),
                other => panic!("{why}: {other:?}"),
            }
        }
        // the newest version is fine: the window can show it
        w.publish(new("lamps", "1.1.0", &["lamp"]));
        match w.look("lamps", Some(&first)) {
            Looked::Pulled { why, other: true, .. } => assert_eq!(why, pulled),
            other => panic!("{other:?}"),
        }
        assert_eq!(w.row("lamps"), Row::New);
    }
}

#[test]
fn a_withdrawn_version_is_had_for_thirty_days_by_its_name_only() {
    let mut w = world("withdrawn");
    let first = w.publish(new("lamps", "1.0.0", &["lamp"]));
    let second = w.publish(new("lamps", "1.1.0", &["lamp"]));
    w.withdrawn("lamps", &first, 1);
    let (view, _) = w.view("lamps", Some(&first));
    assert!(view.withdrawn && view.row == Row::New, "{view:?}");
    updated(&w.press("lamps", Some(&first), true));
    assert_eq!(w.mods(), ["lamp 1.0.0"]);
    // the last one too: the list has the mod no more, so nothing says whose it is now
    w.withdrawn("lamps", &second, 1);
    for version in [None, Some(&*first), Some(&*second)] {
        let look = w.look("lamps", version);
        assert!(matches!(look, Looked::Pulled { why: Pulled::Withdrawn, other: false, .. }), "{version:?}: {look:?}");
    }

    let mut w = world("withdrawn-long");
    let first = w.publish(new("lamps", "1.0.0", &["lamp"]));
    w.publish(new("lamps", "1.1.0", &["lamp"]));
    w.withdrawn("lamps", &first, 31);
    assert!(matches!(w.look("lamps", Some(&first)), Looked::Pulled { why: Pulled::Withdrawn, .. }), "{:?}", w.look("lamps", Some(&first)));
}

#[test]
fn an_unknown_mod_and_somebody_elses_version_are_not_found() {
    let mut w = world("unknown");
    w.publish(new("lamps", "1.0.0", &["lamp"]));
    let other = w.publish(new("chairs", "1.0.0", &["chair"]));
    assert!(matches!(w.look("tables", None), Looked::NotFound { .. }));
    assert!(matches!(w.look("lamps", Some(&other)), Looked::NotFound { .. }), "{:?}", w.look("lamps", Some(&other)));
    let none = id_of("mv_", "nothing");
    assert!(matches!(w.look("lamps", Some(&none)), Looked::NotFound { .. }));
}

#[test]
fn a_site_that_cannot_be_asked_installs_nothing() {
    let page = format!("{NEXUS}/projects/lamps");
    let cases: [(&str, Option<Answer>, &str); 4] =
        [("offline", None, "offline"), ("closed", Some(status(401)), "closed"), ("slow", Some(Answer::Slow), "offline"),
            ("broken", Some(super::site::ok("not json")), "bad-answer")];
    for (tag, answer, reason) in cases {
        let mut w = world(&format!("unchecked-{tag}"));
        w.publish(new("lamps", "1.0.0", &["lamp"]));
        match answer {
            Some(a) => {
                w.b.site.put(&page, a);
                // (a slow host is left for the next one, which has no such mod of its own here)
                w.b.site.set_down("frostdev.io", true);
            }
            None => w.offline(true),
        }
        match w.look("lamps", None) {
            Looked::Unchecked { reason: got, .. } => assert_eq!(got, reason, "{tag}"),
            other => panic!("{tag}: {other:?}"),
        }
        assert!(w.mods().is_empty() && w.downloads() == 0);
    }
}

#[test]
fn a_download_that_is_not_the_listed_file_changes_nothing() {
    let mut w = world("broken");
    let mv = w.publish(new("lamps", "1.0.0", &["lamp"]));
    let url = format!("https://cdn.frostdev.io/f/{}.zip", w.files[&mv]);
    w.b.site.put(&url, super::site::ok("not the file"));
    let done = w.press("lamps", None, false);
    assert!(matches!(done.as_slice(), [Outcome::Failed(_)]), "{done:?}");
    assert!(w.mods().is_empty());
    w.offline(true);
    let done = w.press_offline("lamps");
    assert!(done, "nothing to press without the site");
}

impl World {
    /// Whether the site cannot be asked at all now.
    fn press_offline(&self, slug: &str) -> bool {
        // past what is kept of the answers
        self.b.advance(20 * MINUTE);
        matches!(self.look(slug, None), Looked::Unchecked { .. }) && self.mods().is_empty()
    }
}

#[test]
fn a_file_with_four_mods_comes_as_one_and_goes_as_one() {
    let mut w = world("four");
    w.publish(new("bundle", "1.0.0", &["core", "lamp", "chair", "table"]));
    let (view, plan) = w.view("bundle", None);
    assert_eq!(view.parts.iter().map(|p| p.name.as_str()).collect::<Vec<_>>(), ["The core", "The lamp", "The chair", "The table"]);
    assert_eq!(plan.groups.len(), 1);
    let history = updated(&w.press("bundle", None, false));
    assert_eq!(w.mods(), ["chair 1.0.0", "core 1.0.0", "lamp 1.0.0", "table 1.0.0"]);
    w.undo(history);
    assert!(w.mods().is_empty());
}

#[test]
fn needed_mods_come_along_and_a_missing_one_stops_it() {
    let mut w = world("needs");
    let helper = w.publish(new("helpers", "1.0.0", &["helper"]));
    w.publish(New { needs: &[("helper", Some("helpers"))], ..new("lamps", "1.0.0", &["lamp"]) });
    let (view, _) = w.view("lamps", None);
    assert_eq!(view.also.iter().map(|a| (a.version.as_str(), a.needed_by.as_str())).collect::<Vec<_>>(), [("1.0.0", "LAMPS")]);
    updated(&w.press("lamps", None, false));
    assert_eq!(w.mods(), ["helper 1.0.0", "lamp 1.0.0"]);

    // one that is nowhere, on hold, or taken down
    for (tag, why) in [("nowhere", ""), ("hold", "hidden"), ("down", "removed")] {
        let mut w = world(&format!("needs-{tag}"));
        let had = w.publish(new("helpers", "1.0.0", &["helper"]));
        let project = (!why.is_empty()).then_some("helpers");
        let needs = [("helper", project)];
        w.publish(New { needs: &needs, ..new("lamps", "1.0.0", &["lamp"]) });
        if !why.is_empty() {
            w.take_back("helpers", &had, why);
        }
        let (view, plan) = w.view("lamps", None);
        let stopped = view.stopped.expect(tag);
        assert!(stopped.message.to_lowercase().contains("helper"), "{tag}: {}", stopped.message);
        assert!(plan.groups.is_empty(), "{tag}");
        assert!(w.mods().is_empty());
    }
    let _ = helper;
}

#[test]
fn while_the_game_runs_it_waits_and_can_be_canceled() {
    let mut w = world("running");
    w.publish(new("lamps", "1.0.0", &["lamp"]));
    let found = w.found("lamps", None);
    let done = w.with_ctx(true, |ctx, site| {
        let (view, plan) = install::view(ctx, site, &found, &w.pid).unwrap();
        assert!(view.running);
        install::install(ctx, &plan, false, &mut NoProgress).unwrap()
    });
    let [Outcome::Waiting(ready)] = done.as_slice() else { panic!("{done:?}") };
    assert!(w.mods().is_empty());
    assert!(apply::cancel(&w.b.dirs, &ready.profile, &ready.group).unwrap());
    assert!(w.apply_queued().is_empty());
    assert!(w.mods().is_empty());
}

#[test]
fn a_waiting_downgrade_pins_only_its_own_download_after_the_switch() {
    use crate::choice::{self, Choice};
    let mut w = world("waiting-stay");
    w.publish(new("oil", "1.0.0", &["oil"]));
    let old = w.publish(New { needs: &[("oil", Some("oil"))], ..new("lamps", "1.0.0", &["lamp"]) });
    let latest = w.publish(new("lamps", "2.0.0", &["lamp"]));
    w.install(&latest);
    let (_, plan) = w.view("lamps", Some(&old));
    let ready = w.with_ctx(true, |ctx, _| {
        let mut fetched = apply::fetch(ctx, &install::confirmed(&plan), None, &mut NoProgress).unwrap();
        let mut group = fetched.ready.pop().expect("downloaded");
        group.from_site.iter_mut().find(|v| v.version_id == old).unwrap().stay = true;
        group
    });
    let queue = || w.with_ctx(true, |ctx, _| assert!(matches!(apply::switch(ctx, &ready).unwrap(), Outcome::Waiting(_))));
    let pin = |id| choice::load(&w.b.dirs).choices.of(ModKind::Kiln, id);
    queue();
    assert!(apply::cancel(&w.b.dirs, &ready.profile, &ready.group).unwrap());
    assert!(w.apply_queued().is_empty());
    assert_eq!(pin("lamp"), Choice::Ask);
    queue();
    assert_eq!(w.mods(), ["lamp 2.0.0"]);
    assert_eq!(pin("lamp"), Choice::Ask);
    updated(&w.apply_queued());
    assert_eq!(w.mods(), ["lamp 1.0.0", "oil 1.0.0"]);
    assert_eq!(pin("lamp"), Choice::Stay);
    assert_eq!(pin("oil"), Choice::Ask);
}

#[test]
fn long_and_turned_names_are_shown_as_text() {
    let mut w = world("names");
    w.publish(new("lamps", "1.0.0", &["lamp"]));
    w.page("lamps", &format!("\u{202e}{}", "x".repeat(500)));
    w.b.advance(20 * MINUTE);
    let (_, plan) = w.view("lamps", None);
    let name = &plan.groups[0].brings[0].name;
    assert!(name.chars().count() <= 101 && !name.contains('\u{202e}'), "{name}");
    w.page("lamps", "فانوس");
    w.b.advance(20 * MINUTE);
    assert_eq!(w.view("lamps", None).1.groups[0].brings[0].name, "فانوس");
}

#[test]
fn a_huge_picture_is_no_picture() {
    let w = world("picture");
    let body = [&b"\x89PNG\r\n\x1a\n"[..], &vec![0; 50 << 20]].concat();
    let url = format!("https://cdn.frostdev.io/im/{}", crate::hash::sha256_hex(&body));
    w.b.site.put(&url, super::site::ok(body));
    assert!(w.b.client().picture(&url).is_err());
    assert!(w.b.client().picture("https://example.org/a.png").is_err());
}

#[test]
fn a_file_that_states_no_id_goes_in_and_updates_under_the_sites() {
    let mut w = world("unnamed");
    let plugin = |version: &'static str, bare: &'static str| New { kind: "plugin", bare: Some(bare), ..new("lamps", version, &["lamp-plugin"]) };
    w.publish(plugin("1.0.0", "OldName.dll"));
    let history = updated(&w.press("lamps", None, false));
    assert_eq!(w.ids(ModKind::Plugin).len(), 1);
    assert!(w.ids(ModKind::Plugin)[0].starts_with("lamp-plugin "), "{:?}", w.ids(ModKind::Plugin));
    assert!(history > 0);
    // the update engine's way, with a file of yet another name
    w.publish(plugin("1.1.0", "OtherName.dll"));
    let plan = w.plan(&["lamp-plugin"]);
    assert_eq!(plan.groups.len(), 1, "{plan:?}");
    updated(&w.update(&plan));
    assert_eq!(w.ids(ModKind::Plugin).len(), 1);
    assert!(w.ids(ModKind::Plugin)[0].starts_with("lamp-plugin "), "{:?}", w.ids(ModKind::Plugin));
}

#[test]
fn the_sites_id_never_makes_a_file_with_two_mods_one() {
    let mut w = world("two-unnamed");
    w.publish(New { kind: "plugin", bare: Some("First.dll|Second.dll"), ..new("lamps", "1.0.0", &["lamp-plugin"]) });
    let done = w.press("lamps", None, false);
    assert!(matches!(done.as_slice(), [Outcome::Failed(_)]), "{done:?}");
    assert!(w.ids(ModKind::Plugin).is_empty());
    assert!(library::list(&w.b.dirs, None).unwrap().is_empty(), "nothing of it stays in the Library");
}

#[test]
fn a_file_says_its_own_id_whatever_the_site_says() {
    let mut w = world("own-id");
    w.publish(New { listed: Some("torch"), ..new("lamps", "1.0.0", &["lamp"]) });
    let done = w.press("lamps", None, false);
    assert!(matches!(done.as_slice(), [Outcome::Failed(_)]), "{done:?}");
    assert!(w.mods().is_empty() && library::list(&w.b.dirs, None).unwrap().is_empty());
}

impl World {
    /// The window's button as the launcher presses it: the window `said` this a while ago.
    fn start(&self, found: &Found, said: &View, yes: bool) -> crate::Result<Vec<Outcome>> {
        self.with_ctx(false, |ctx, site| {
            let plan = install::as_shown(ctx, site, found, &self.pid, said, yes)?;
            install::install(ctx, &plan, false, &mut NoProgress)
        })
    }

    /// Every file of the PC but what the client keeps of the site's answers, with its content.
    fn files_now(&self) -> std::collections::BTreeMap<String, String> {
        fn walk(dir: &std::path::Path, out: &mut std::collections::BTreeMap<String, String>) {
            for e in std::fs::read_dir(dir).unwrap() {
                let p = e.unwrap().path();
                match std::fs::read(&p) {
                    Ok(b) => { out.insert(p.display().to_string(), crate::hash::sha256_hex(&b)); }
                    Err(_) => { out.insert(p.display().to_string(), String::new()); walk(&p, out); }
                }
            }
        }
        let mut out = std::collections::BTreeMap::new();
        walk(self.b.dirs.root.parent().unwrap(), &mut out);
        let kept = self.b.cache("state.json").parent().unwrap().display().to_string();
        out.retain(|p, _| !p.starts_with(&kept) && !kept.starts_with(p));
        out
    }
}

pub(super) fn changed(e: crate::Result<Vec<Outcome>>) -> bool {
    e.is_err_and(|e| e.detail.is_some_and(|d| d["reason"] == "changed"))
}

#[test]
fn looking_writes_nothing_and_asks_only_the_site() {
    let mut w = world("reads");
    w.publish(new("oil", "1.0.0", &["oil"]));
    w.publish(New { needs: &[("oil", Some("oil"))], ..new("lamps", "1.0.0", &["lamp"]) });
    let to = w.server();
    let before = w.files_now();
    w.b.site.forget();
    let found = w.found("lamps", None);
    w.with_ctx(false, |ctx, site| {
        install::picture(site, &found);
        install::view(ctx, site, &found, &w.pid).unwrap();
        server::view(ctx, site, &found, &to).unwrap();
    });
    assert_eq!(w.files_now(), before);
    let hosts = ["https://frostdev.io/", "https://kiln.nexus/", "https://cdn.frostdev.io/"];
    assert!(w.b.site.urls().iter().all(|u| hosts.iter().any(|h| u.starts_with(h))), "{:?}", w.b.site.urls());
    assert_eq!(w.downloads(), 0);
}

#[test]
fn what_is_not_as_the_window_said_is_asked_again() {
    // the mod came in by other means
    let mut w = world("changed-in");
    w.publish(new("lamps", "1.0.0", &["lamp"]));
    let (found, (said, _)) = (w.found("lamps", None), w.view("lamps", None));
    w.from_file(&["lamp"], "0.9.0", "mine");
    assert!(changed(w.start(&found, &said, false)));
    assert_eq!(w.mods(), ["lamp 0.9.0"]);

    // another version of a mod it needs
    let mut w = world("changed-needs");
    w.publish(new("oil", "1.0.0", &["oil"]));
    w.publish(New { needs: &[("oil", Some("oil"))], ..new("lamps", "1.0.0", &["lamp"]) });
    let (found, (said, _)) = (w.found("lamps", None), w.view("lamps", None));
    w.publish(new("oil", "1.1.0", &["oil"]));
    assert!(changed(w.start(&found, &said, false)));
    assert!(w.mods().is_empty());

    // a new owner, and a version taken down: the look itself is too old
    for (tag, reason) in [("owner", Some("new-owner")), ("down", Some("revoked"))] {
        let mut w = world(&format!("changed-{tag}"));
        let mv = w.publish(new("lamps", "1.0.0", &["lamp"]));
        let (found, (said, _)) = (w.found("lamps", None), w.view("lamps", None));
        if tag == "owner" { w.belongs_to("lamps", "bbbbbbbbbbbb") } else { w.take_back("lamps", &mv, "removed") }
        match w.start(&found, &said, false).unwrap().as_slice() {
            [Outcome::Failed(f)] => assert_eq!(f.error.detail.as_ref().and_then(|d| d["reason"].as_str()), reason, "{f:?}"),
            other => panic!("{tag}: {other:?}"),
        }
        assert!(w.mods().is_empty());
    }

    // nothing changed: it goes in
    let mut w = world("changed-not");
    w.publish(new("lamps", "1.0.0", &["lamp"]));
    let (found, (said, _)) = (w.found("lamps", None), w.view("lamps", None));
    updated(&w.start(&found, &said, false).unwrap());
    // and a second press finds it there
    assert!(changed(w.start(&found, &said, false)));
    assert_eq!(w.mods(), ["lamp 1.0.0"]);
}

#[test]
fn a_copy_in_the_library_is_not_added_once_its_version_was_pulled() {
    let mut w = world("inlib-pulled");
    let mv = w.publish(new("lamps", "1.0.0", &["lamp"]));
    updated(&w.press("lamps", None, false));
    w.take_out("lamp");
    let found = w.found("lamps", None);
    let ((said, _), had) = (w.view("lamps", None), w.downloads());
    assert_eq!(said.row, Row::InLibrary);
    // while the window is open
    w.take_back("lamps", &mv, "removed");
    let done = w.start(&found, &said, false).unwrap();
    assert!(matches!(done.as_slice(), [Outcome::Failed(_)]), "{done:?}");
    assert!(w.mods().is_empty());
    assert_eq!(w.downloads(), had);

    // while it waits for the game to close
    let mut w = world("inlib-waits");
    let mv = w.publish(new("lamps", "1.0.0", &["lamp"]));
    updated(&w.press("lamps", None, false));
    w.take_out("lamp");
    let (_, plan) = w.view("lamps", None);
    w.with_ctx(true, |ctx, _| {
        let mut fetched = apply::fetch(ctx, &plan, None, &mut NoProgress).unwrap();
        let mut ready = fetched.ready.pop().unwrap();
        ready.from_site[0].stay = true;
        assert!(matches!(apply::switch(ctx, &ready).unwrap(), Outcome::Waiting(_)));
    });
    w.take_back("lamps", &mv, "removed");
    assert!(matches!(w.apply_queued().as_slice(), [Outcome::Failed(_)]));
    assert_eq!(crate::choice::load(&w.b.dirs).choices.of(ModKind::Kiln, "lamp"), crate::choice::Choice::Ask);
    assert!(w.mods().is_empty());
}

#[test]
fn undo_takes_every_mod_that_came_along_and_leaves_what_is_used() {
    let mut w = world("undo-chain");
    // (the lamp and its oil both need the core)
    w.publish(new("core", "1.0.0", &["core"]));
    w.publish(New { needs: &[("core", Some("core"))], stated: true, ..new("oil", "1.0.0", &["oil"]) });
    w.publish(New { needs: &[("oil", Some("oil")), ("core", Some("core"))], stated: true, ..new("lamps", "1.0.0", &["lamp"]) });
    let profile = |w: &World| std::fs::read_dir(w.b.dirs.profile(&w.pid)).unwrap().map(|e| e.unwrap().file_name()).collect::<std::collections::BTreeSet<_>>();
    // (files: the empty folder that the profile's mods are laid out in stays)
    let game = |w: &World| w.files_now().into_iter().filter(|(p, hash)| !hash.is_empty() && p.starts_with(&w.game.path.display().to_string())).map(|(p, _)| p).collect::<Vec<_>>();
    let before = (profile(&w), game(&w));
    let history = updated(&w.press("lamps", None, false));
    assert_eq!(w.mods(), ["core 1.0.0", "lamp 1.0.0", "oil 1.0.0"]);
    w.undo(history);
    assert!(w.mods().is_empty(), "{:?}", w.mods());
    assert_eq!((profile(&w), game(&w)), before, "no settings folder and no file of them stays");

    // a mod that came later uses the core
    let history = updated(&w.press("lamps", None, false));
    w.from_file_that_needs(&["stove"], "1.0.0", "mine", &["core"]);
    w.undo(history);
    assert_eq!(w.mods(), ["core 1.0.0", "stove 1.0.0"]);
}

#[test]
fn a_needed_mod_from_the_library_brings_what_it_needs_itself() {
    let mut w = world("needs-library");
    w.publish(new("core", "1.0.0", &["core"]));
    w.publish(New { needs: &[("core", Some("core"))], stated: true, ..new("oil", "1.0.0", &["oil"]) });
    w.publish(New { needs: &[("oil", Some("oil"))], stated: true, ..new("lamps", "1.0.0", &["lamp"]) });
    w.undo(updated(&w.press("lamps", None, false)));
    assert!(w.mods().is_empty());
    let (view, _) = w.view("lamps", None);
    assert_eq!((view.row, view.also.iter().map(|a| a.needed_by.as_str()).collect::<Vec<_>>()), (Row::InLibrary, vec!["LAMPS", "oil"]));
    updated(&w.press("lamps", None, false));
    assert_eq!(w.mods(), ["core 1.0.0", "lamp 1.0.0", "oil 1.0.0"]);
}

#[test]
fn a_first_install_says_nothing_of_new_parts() {
    let mut w = world("notes");
    w.publish(new("bundle", "1.0.0", &["lamp", "chair"]));
    match w.press("bundle", None, false).as_slice() {
        [Outcome::Updated(s)] => assert!(s.notes.is_empty(), "{:?}", s.notes),
        other => panic!("{other:?}"),
    }
}

#[test]
fn a_part_from_elsewhere_and_a_version_published_twice_are_told_apart() {
    // the player's own copy is newer than what the link offers, in a file with two mods
    let mut w = world("parts-have");
    w.from_file(&["chair"], "2.0.0", "mine");
    w.publish(new("bundle", "1.0.0", &["lamp", "chair"]));
    let (view, _) = w.view("bundle", None);
    assert_eq!(view.row, Row::Elsewhere { have: "2.0.0".into(), from: From::File, newer: true });
    assert_eq!(view.parts.iter().map(|p| p.have.as_deref()).collect::<Vec<_>>(), [None, Some("2.0.0")]);

    // a version text that is no number: what the project offers now is the newer one
    let mut w = world("no-number");
    let first = w.publish(New { own: &[("lamp", "1.0.0")], ..new("lamps", "spring", &["lamp"]) });
    updated(&w.press("lamps", None, false));
    w.publish(New { own: &[("lamp", "1.0.1")], ..new("lamps", "autumn", &["lamp"]) });
    assert_eq!(w.row("lamps"), Row::Older { have: "spring".into() });
    updated(&w.press("lamps", None, false));
    assert_eq!(w.view("lamps", Some(&first)).0.row, Row::Newer { have: "autumn".into() });
}

#[test]
fn a_linked_mod_from_another_source_still_asks() {
    let mut w = world("linked");
    w.from_file(&["lamp"], "0.9.0", "mine");
    w.publish(new("lamps", "1.0.0", &["lamp"]));
    w.check();
    assert!(w.answer("lamp", true));
    assert_eq!(w.row("lamps"), Row::Older { have: "0.9.0".into() });
    // (what a check writes down of a mod that names its GitHub page)
    let github = UpdatesSpec::Github { repository: "ember/lamp".into(), tag_pattern: "v{version}".into(), asset: None, channel: Default::default() };
    receipt::update(&w.b.dirs, |f| { f.accept(ModKind::Kiln, "lamp", &github, SourceOrigin::Manifest, 1_800_000_000); (true, ()) }).unwrap();
    assert_eq!(w.row("lamps"), Row::Elsewhere { have: "0.9.0".into(), from: From::Github, newer: false });
}

#[test]
fn a_needed_mod_that_cannot_be_checked_can_be_tried_again() {
    let mut w = world("needs-later");
    let helper = w.publish(new("helpers", "1.0.0", &["helper"]));
    w.publish(New { needs: &[("helper", Some("helpers"))], ..new("lamps", "1.0.0", &["lamp"]) });
    w.b.site.put(&record_url(&helper), status(503));
    let stopped = w.view("lamps", None).0.stopped.unwrap();
    assert!(stopped.again && !stopped.message.contains("updates"), "{stopped:?}");
}

#[test]
fn a_name_of_nothing_is_the_address() {
    let mut w = world("blank");
    w.publish(new("lamps", "1.0.0", &["lamp"]));
    for (title, seen) in [("\u{200b}\u{feff}\u{3164}", "lamps"), ("\u{200d}\u{200d}", "lamps"), ("Night\u{200b}\n\n\u{2028}Lamp", "Night Lamp")] {
        w.page("lamps", title);
        w.b.advance(20 * MINUTE);
        assert_eq!(w.found("lamps", None).about().title, seen);
    }
}

impl World {
    /// A server on this PC, with a Kiln that says no version (so nothing is ruled out).
    pub(super) fn server(&self) -> ServerInstance {
        let dir = self.game.path.parent().unwrap().join("server");
        std::fs::create_dir_all(dir.join("kiln")).unwrap();
        std::fs::write(dir.join("kiln/kiln-core.dll"), b"core").unwrap();
        std::fs::write(dir.join(crate::game::SERVER_EXE), b"").unwrap();
        ServerInstance {
            id: "local".into(), name: "Fake server".into(), kind: InstanceKind::Local, dir: Some(dir), port: 15637, query_port: 15637,
            wine: None, policy: "any".into(), source: "launcher".into(), remote: None, runner: ServerRunner::Windows, prefix: None,
            backup_dir: None, kilnctl: None, stop_timeout_s: 90,
        }
    }

    pub(super) fn on_server(&self, to: &ServerInstance, slug: &str) -> (ServerView, ServerPlan) {
        let found = self.found(slug, None);
        self.with_ctx(false, |ctx, site| server::view(ctx, site, &found, to).unwrap())
    }

    /// The window's button, then the server's own add flow.
    pub(super) fn onto(&self, to: &ServerInstance, slug: &str, options: AddOptions) -> crate::Result<()> {
        let (_, plan) = self.on_server(to, slug);
        let refs = self.with_ctx(false, |ctx, site| server::fetch(ctx, site, &plan, &mut NoProgress).unwrap());
        add_with(&self.b.dirs, to, &refs, options, &mut NoProgress).map(drop)
    }
}

#[test]
fn a_mod_goes_onto_a_server_through_its_own_add_flow() {
    let mut w = world("server");
    let to = w.server();
    w.publish(new("oil", "1.0.0", &["oil"]));
    w.publish(New { needs: &[("oil", Some("oil"))], ..new("lamps", "1.0.0", &["lamp"]) });
    let (view, plan) = w.on_server(&to, "lamps");
    assert_eq!(view.row, Row::New);
    assert_eq!(view.players, ["LAMPS"]);
    assert_eq!(view.also.iter().map(|a| a.version.as_str()).collect::<Vec<_>>(), ["1.0.0"]);
    assert_eq!(plan.versions().len(), 2);
    assert!(!view.running && !view.game_only);
    assert_eq!(w.downloads(), 0, "looking downloads nothing");

    w.onto(&to, "lamps", AddOptions::default()).unwrap();
    let there = crate::server::control::mods(&to).unwrap();
    assert_eq!(there.len(), 2, "{there:?}");
    assert!(w.mods().is_empty(), "nothing goes into the profile");
    let (view, plan) = w.on_server(&to, "lamps");
    assert!(matches!(view.row, Row::Same { .. }), "{:?}", view.row);
    assert!(plan.is_empty());

    // an older copy goes the update's way (server.rs), not through the add flow
    w.publish(new("lamps", "1.1.0", &["lamp"]));
    let (view, plan) = w.on_server(&to, "lamps");
    assert_eq!((view.row, view.update), (Row::Older { have: "1.0.0".into() }, true));
    assert!(plan.update.is_some() && plan.versions().is_empty());
}

#[test]
fn a_copy_put_on_a_server_by_hand_is_replaced_only_on_a_yes() {
    let mut w = world("server-by-hand");
    let to = w.server();
    w.publish(new("lamps", "1.0.0", &["lamp"]));
    let folder = to.dir.as_ref().unwrap().join("kiln/mods/lamp");
    std::fs::create_dir_all(&folder).unwrap();
    let manifest = serde_json::json!({"id": "lamp", "name": "Lamp", "version": "0.5.0", "apiVersion": "0.2", "side": "both",
        "entryAssembly": "M.dll", "authors": ["Me"]});
    std::fs::write(folder.join("kiln.mod.json"), manifest.to_string()).unwrap();
    std::fs::write(folder.join("M.dll"), b"mine").unwrap();
    let (view, _) = w.on_server(&to, "lamps");
    assert_eq!(view.row, Row::Elsewhere { have: "0.5.0".into(), from: From::File, newer: false });
    let no = w.onto(&to, "lamps", AddOptions::default()).unwrap_err();
    assert_eq!(no.code, crate::ErrorCode::ConsentRequired, "{}", no.message);
    assert_eq!(std::fs::read(folder.join("M.dll")).unwrap(), b"mine");
    w.onto(&to, "lamps", AddOptions { replace_by_hand: true, changes_characters: false }).unwrap();
    assert_ne!(std::fs::read(folder.join("M.dll")).unwrap(), b"mine");
}

#[test]
fn a_server_without_kiln_and_a_mod_only_the_game_runs() {
    let mut w = world("server-no");
    let to = w.server();
    w.publish(New { side: "client", ..new("lamps", "1.0.0", &["lamp"]) });
    let (view, plan) = w.on_server(&to, "lamps");
    assert!(view.game_only && plan.is_empty() && view.players.is_empty());
    w.publish(new("oil", "1.0.0", &["oil"]));
    std::fs::remove_file(to.dir.as_ref().unwrap().join("kiln/kiln-core.dll")).unwrap();
    let (view, plan) = w.on_server(&to, "oil");
    assert_eq!(view.row, Row::NoKiln);
    assert!(plan.is_empty());
}

#[test]
#[ignore = "needs room for a ZIP64 mod, its download and the installed files"]
fn four_gib_plus_from_a_link() {
    use std::io::{Read, Write};
    use std::fs::File;
    let mut w = world("zip64");
    let path = w.b.dirs.root.parent().unwrap().join("large.zip");
    let mut archive = zip::ZipWriter::new(File::create(&path).unwrap());
    let options = zip::write::SimpleFileOptions::default().compression_method(zip::CompressionMethod::Stored);
    archive.start_file("lamp/kiln.mod.json", options).unwrap();
    archive.write_all(br#"{"id":"lamp","name":"LAMP","version":"1.0.0","apiVersion":"0.2","side":"both","entryAssembly":"M.dll","authors":["Ember"]}"#).unwrap();
    archive.start_file("lamp/M.dll", options).unwrap();
    archive.write_all(&[7; 2048]).unwrap();
    archive.start_file("lamp/content/large.bin", options.large_file(true)).unwrap();
    std::io::copy(&mut std::io::repeat(0).take((4u64 << 30) + 1), &mut archive).unwrap();
    drop(archive.finish().unwrap());
    let (sha, size) = crate::hash::sha256_file(&path).unwrap();
    w.publish_file(new("lamps", "1.0.0", &["lamp"]), sha, size);
    let (view, plan) = w.view("lamps", None);
    assert_eq!(view.download_bytes, size);
    let (listener, files) = super::download::storage();
    let server = std::thread::spawn(move || {
        let (mut socket, range) = super::download::request(&listener);
        assert_eq!(range, None);
        write!(socket, "HTTP/1.1 200 OK\r\nContent-Length: {size}\r\n\r\n").unwrap();
        assert_eq!(std::io::copy(&mut File::open(path).unwrap(), &mut socket).unwrap(), size);
    });
    let mut client = w.b.client();
    client.files = &files;
    let site = crate::crucible::catalog::updates::Site::new(client);
    let done = w.with_site(site, false, |ctx, _| install::install(ctx, &plan, false, &mut NoProgress).unwrap());
    server.join().unwrap();
    updated(&done);
    assert_eq!(w.mods(), ["lamp 1.0.0"]);
    assert!(matches!(w.row("lamps"), Row::Same { .. }));
    eprintln!("verified and installed {size} bytes into the profile");
}

#[test]
fn same_file_from_manifest_github_reports_source_for_install_window() {
    let mut w = world("view-manifest-gh-same");
    let zip = zip_with_updates(&["lamp"], "1.15.1", "gh-same", &[], &[], "both", false, Some("ember/lamp"));
    w.publish_bytes(new("lamps", "1.15.1", &["lamp"]), zip.clone());
    w.import_bytes("lamp-gh-same", &zip);
    let spec = UpdatesSpec::Github { repository: "ember/lamp".into(), tag_pattern: "v{version}".into(), asset: None, channel: Default::default() };
    receipt::update(&w.b.dirs, |f| { f.accept(ModKind::Kiln, "lamp", &spec, SourceOrigin::Manifest, w.secs()); (true, ()) }).unwrap();

    let found = w.found("lamps", None);
    let (view, plan) = w.view("lamps", None);
    let json = serde_json::to_value(&view.row).unwrap();
    assert_eq!(json["row"], "same", "{json}");
    assert_eq!(json["from"], "github", "install window must know this same-file copy came from GitHub: {json}");
    assert!(plan.groups.is_empty(), "no download plan for same-file takeover");
    // without confirmation, refused as changed; with confirmation, links without downloading or changing files
    let before = w.downloads();
    assert!(w.with_ctx(false, |ctx, site| install::take_over_as_shown(ctx, site, &found, &w.pid, &view, false)).is_err());
    assert_eq!(w.with_ctx(false, |ctx, site| install::take_over_as_shown(ctx, site, &found, &w.pid, &view, true)).unwrap(), 1);
    assert_eq!(w.downloads(), before);
    // second call fails as changed because the row is now plain Same (no from)
    assert!(w.with_ctx(false, |ctx, site| install::take_over_as_shown(ctx, site, &found, &w.pid, &view, true)).is_err());
    assert_eq!(w.row("lamps"), Row::Same { key: "kiln/lamp".into(), from: None });
}
