//! Installing from a link: every row of the window, what goes into the profile, and that nothing does before the button.

use super::site::{Answer, status};
use super::updates_world::*;
use super::*;
use crate::crucible::catalog::ModLink;
use crate::crucible::catalog::install::{self, Found, From, Looked, Pulled, Row, View};
use crate::crucible::catalog::server::{self, ServerPlan, ServerView};
use crate::server::add::{AddOptions, add_with};
use crate::server::instance::{InstanceKind, ServerInstance, ServerRunner};
use crate::manifest::ModKind;
use crate::modpack::pack;
use crate::task::NoProgress;
use crate::updates::apply::{self, Outcome, Plan};

fn link(slug: &str, mv: Option<&str>) -> ModLink {
    ModLink { slug: slug.into(), version: mv.map(str::to_string) }
}

const DAY: i64 = 24 * HOUR;

impl World {
    fn look(&self, slug: &str, mv: Option<&str>) -> Looked {
        install::look(&self.site(), &link(slug, mv))
    }

    fn found(&self, slug: &str, mv: Option<&str>) -> Box<Found> {
        match self.look(slug, mv) {
            Looked::Found(f) => f,
            other => panic!("not found: {other:?}"),
        }
    }

    fn view(&self, slug: &str, mv: Option<&str>) -> (View, Plan) {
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

    fn downloads(&self) -> usize {
        self.b.site.urls().iter().filter(|u| u.starts_with("https://cdn.frostdev.io/f/")).count()
    }

    fn withdrawn(&mut self, slug: &str, mv: &str, days_ago: i64) {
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
    assert_eq!(w.row("lamps"), Row::Same { key: "kiln/lamp".into() });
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
    assert_eq!(w.row("lamps"), Row::Elsewhere { have: "0.9.0".into(), from: From::File });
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
    assert_eq!(w.row("lamps"), Row::Elsewhere { have: "0.9.0".into(), from: From::File });
    updated(&w.press("lamps", None, true));
    assert_eq!(w.mods(), ["lamp 1.0.0"]);
}

#[test]
fn no_kiln_and_a_newer_kiln_stop_it() {
    let mut w = world("kiln");
    w.publish(New { api: ">=0.9.0", ..new("lamps", "1.0.0", &["lamp"]) });
    let (view, plan) = w.view("lamps", None);
    let Row::NeedsKiln { api, has } = &view.row else { panic!("{:?}", view.row) };
    assert!(api == ">=0.9.0" && has.starts_with("0.2.0-dev"), "{api} {has}");
    assert!(plan.groups.is_empty());
    std::fs::remove_file(w.game.path.join("kiln/kiln-core.dll")).unwrap();
    assert_eq!(w.row("lamps"), Row::NoKiln);
    assert!(w.mods().is_empty());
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
    w.withdrawn("lamps", &first, 1);
    assert!(matches!(w.look("lamps", None), Looked::Pulled { why: Pulled::Withdrawn, other: false, .. }), "{:?}", w.look("lamps", None));
    let (view, _) = w.view("lamps", Some(&first));
    assert!(view.withdrawn && view.row == Row::New, "{view:?}");
    updated(&w.press("lamps", Some(&first), true));
    assert_eq!(w.mods(), ["lamp 1.0.0"]);

    let mut w = world("withdrawn-long");
    let first = w.publish(new("lamps", "1.0.0", &["lamp"]));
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
    let page = format!("{FROSTDEV}/projects/lamps");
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
                w.b.site.set_down("kiln.nexus", true);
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

impl World {
    /// A server on this PC, with a Kiln that says no version (so nothing is ruled out).
    fn server(&self) -> ServerInstance {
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

    fn on_server(&self, to: &ServerInstance, slug: &str) -> (ServerView, ServerPlan) {
        let found = self.found(slug, None);
        self.with_ctx(false, |ctx, site| server::view(ctx, site, &found, to).unwrap())
    }

    /// The window's button, then the server's own add flow.
    fn onto(&self, to: &ServerInstance, slug: &str, options: AddOptions) -> crate::Result<()> {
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
    assert_eq!(view.players, ["The lamp"]);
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

    w.publish(new("lamps", "1.1.0", &["lamp"]));
    assert_eq!(w.on_server(&to, "lamps").0.row, Row::Older { have: "1.0.0".into() });
    w.onto(&to, "lamps", AddOptions::default()).unwrap();
    assert!(matches!(w.on_server(&to, "lamps").0.row, Row::Same { .. }));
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
    assert_eq!(view.row, Row::Elsewhere { have: "0.5.0".into(), from: From::File });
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
