//! What a card says of the target: each state, on a profile and on a server, without a request.

use super::server::{Staging, with_kiln};
use super::updates_world::*;
use super::*;
use crate::crucible::catalog::browse::VersionShort;
use crate::crucible::catalog::install::From;
use crate::crucible::catalog::updates::Pulled;
use crate::crucible::catalog::updates::marks::{self, At, Has, Mark, Marks};
use crate::library::LibraryRef;
use crate::manifest::ModKind;
use crate::server::add::AddOptions;
use crate::updates::apply::Outcome;
use crate::updates::apply::server::{Host, Live};
use crate::updates::choice::{self, Choice};
use crate::updates::status::Compatibility;
use serde_json::json;

impl World {
    /// The profile holds a modpack that brings this mod.
    pub(super) fn in_pack(&self, r: &LibraryRef) {
        let instance = self.b.dirs.profile(&self.pid).join("pack");
        std::fs::create_dir_all(instance.join("base")).unwrap();
        let put = |rel: &str, v: serde_json::Value| std::fs::write(instance.join(rel), v.to_string()).unwrap();
        put("instance.json", json!({"format": 1, "pack": "cosy", "name": "Cosy Pack", "version": "1.0.0", "sha256": "a".repeat(64),
            "installed": "2026-12-01T00:00:00Z"}));
        put("base/kiln-modpack.json", json!({"format": 2, "kind": "pack", "id": "cosy", "name": "Cosy Pack", "version": "1.0.0",
            "mods": [{"kind": "kiln", "id": r.id, "version": r.version, "path": format!("mods/kiln/{}", r.id), "hash": r.hash}],
            "order": {}, "dropins": [], "overrides": []}));
    }

    /// A check of the site's list alone.
    fn list(&self) {
        self.b.client().check_feed().unwrap();
    }

    fn marks_at(&self, at: &At, slugs: &[&str]) -> Marks {
        let ids: Vec<String> = slugs.iter().map(|s| id_of("prj_", s)).collect();
        self.b.site.forget();
        let m = self.with_ctx(false, |ctx, site| marks::marks(ctx, site, at, &ids, &|api| (api == ">=0.9.0").then_some("launcher")).unwrap());
        assert!(self.b.site.urls().is_empty(), "marks ask nobody: {:?}", self.b.site.urls());
        m
    }

    fn mark_at(&self, at: &At, slug: &str) -> Mark {
        self.marks_at(at, &[slug]).marks.remove(&id_of("prj_", slug)).unwrap()
    }

    fn mark(&self, slug: &str) -> Mark {
        self.mark_at(&At::Profile(&self.pid), slug)
    }
}

fn version(m: &Mark) -> (Has, Option<&str>, bool) {
    (m.have, m.version.as_deref(), m.update)
}

#[test]
fn a_profiles_mod_from_nothing_to_updated_and_back() {
    let mut w = world("marks-life");
    let first = w.publish(new("lamps", "1.0.0", &["lamp"]));
    w.list();
    let m = w.mark("lamps");
    assert_eq!(version(&m), (Has::None, None, false));
    assert!(m.checked && m.fit == Compatibility::Compatible && m.kiln.is_none() && !m.waiting && !m.stays);
    assert_eq!(m.offer.as_ref().map(|o| (o.version.as_str(), o.version_id.as_str(), o.beta)), Some(("1.0.0", first.as_str(), false)));

    w.install(&first);
    let m = w.mark("lamps");
    assert_eq!(version(&m), (Has::Installed, Some("1.0.0"), false));
    assert_eq!((m.version_id.as_deref(), m.keys.as_slice(), m.on), (Some(first.as_str()), &["kiln/lamp".to_string()][..], true));
    w.switch_off("lamp");
    assert!(!w.mark("lamps").on);

    // a newer one is out: only the next check knows
    let second = w.publish(new("lamps", "1.1.0", &["lamp"]));
    assert_eq!(version(&w.mark("lamps")), (Has::Installed, Some("1.0.0"), false));
    w.list();
    let m = w.mark("lamps");
    assert_eq!(version(&m), (Has::Installed, Some("1.0.0"), true));
    assert_eq!(m.offer.unwrap().version_id, second);

    // the player's own "stay on this version", and back
    choice::set_mod(&w.b.dirs, ModKind::Kiln, "lamp", Choice::Stay).unwrap();
    let m = w.mark("lamps");
    assert!(m.stays && !m.update);
    choice::set_mod(&w.b.dirs, ModKind::Kiln, "lamp", Choice::Ask).unwrap();

    // downloaded while the game runs
    w.update_later(&w.plan(&["lamp"]));
    let m = w.mark("lamps");
    assert!(m.waiting && m.version.as_deref() == Some("1.0.0"));
    w.apply_queued();
    let m = w.mark("lamps");
    assert_eq!((version(&m), m.waiting), ((Has::Installed, Some("1.1.0"), false), false));

    // what the player went back from is not offered again; the next version is
    let third = w.publish(new("lamps", "1.2.0", &["lamp"]));
    let history = updated(&w.update(&w.plan(&["lamp"])));
    w.undo(history);
    assert_eq!(version(&w.mark("lamps")), (Has::Installed, Some("1.1.0"), false));
    w.publish(new("lamps", "1.3.0", &["lamp"]));
    w.list();
    assert_eq!(version(&w.mark("lamps")), (Has::Installed, Some("1.1.0"), true));

    // out of the profile: the Library has it, and says which
    w.take_out("lamp");
    let m = w.mark("lamps");
    assert_eq!((m.have, m.version.as_deref(), m.version_id.as_deref()), (Has::Library, Some("1.2.0"), Some(third.as_str())));
}

#[test]
fn copies_from_elsewhere_a_packs_and_pulled_ones_say_so() {
    let mut w = world("marks-kinds");
    w.from_file(&["bell"], "0.9.0", "mine");
    w.publish(new("bells", "1.0.0", &["bell"]));
    let lamps = w.publish(new("lamps", "1.0.0", &["lamp"]));
    let lamp = w.install(&lamps).remove(0);
    let rugs = w.publish(new("rugs", "1.0.0", &["rug"]));
    w.install(&rugs);
    w.publish(new("lamps", "1.1.0", &["lamp"]));
    w.list();
    let m = w.mark("bells");
    assert_eq!((version(&m), m.from), ((Has::Elsewhere, Some("0.9.0"), false), Some(From::File)));

    assert!(w.mark("lamps").update);
    w.in_pack(&lamp);
    let m = w.mark("lamps");
    assert_eq!((version(&m), m.pack.as_deref()), ((Has::Installed, Some("1.0.0"), false), Some("Cosy Pack")));

    w.hold("rugs");
    w.harmful("rugs", &rugs);
    w.list();
    let m = w.mark("rugs");
    assert_eq!((m.pulled, m.offer), (Some(Pulled::Harmful), None));
}

#[test]
fn a_mod_for_another_kiln_and_an_old_list_say_so() {
    let mut w = world("marks-kiln");
    // before any check nothing is said of the offer
    let m = w.mark("lamps");
    assert!(!m.checked && m.offer.is_none() && m.fit == Compatibility::Unknown);

    w.publish(New { api: ">=0.9.0", ..new("lamps", "1.0.0", &["lamp"]) });
    w.publish(New { api: "0.1.x", ..new("rugs", "1.0.0", &["rug"]) });
    w.publish(New { beta: true, ..new("bells", "1.0.0-beta.1", &["bell"]) });
    w.list();
    let all = w.marks_at(&At::Profile(&w.pid), &["lamps", "rugs", "bells"]);
    assert_eq!(all.kiln.as_ref().map(|k| k.api.as_str()), Some("0.2.20"));
    assert!(all.checked_at.is_some() && all.silent.is_none());
    let of = |slug: &str| &all.marks[&id_of("prj_", slug)];
    let needs = of("lamps").kiln.as_ref().unwrap();
    assert_eq!((of("lamps").fit, needs.needs.as_str(), needs.from), (Compatibility::Incompatible, ">=0.9.0", Some("launcher")));
    assert_eq!((of("rugs").fit, of("rugs").kiln.is_none()), (Compatibility::Incompatible, true));
    assert!(of("bells").offer.as_ref().unwrap().beta);

    let v = |api: &str| -> VersionShort {
        serde_json::from_value(json!({"id": id_of("mv_", api), "version": "1.0.0", "channel": "release", "published": null, "api": api, "builds": ["any"],
            "side": "both", "compat": {"state": "unknown"}})).unwrap()
    };
    let (old, new) = (v(">=0.2.0"), v(">=0.9.0"));
    let fits = w.with_ctx(false, |ctx, site| marks::fits(ctx, site, Some(&At::Profile(&w.pid)), &id_of("prj_", "lamps"), &[&old, &new]));
    assert_eq!(fits, [Compatibility::Compatible, Compatibility::Incompatible]);
    assert_eq!(w.with_ctx(false, |ctx, site| marks::fits(ctx, site, None, "x", &[&old])), [Compatibility::Unknown]);

    // two days on, the list is no word on what is new
    w.b.advance(48 * HOUR);
    assert!(!w.mark("lamps").checked);

    // a Kiln nobody can tell
    std::fs::write(w.game.path.join("kiln/kiln-core.dll"), b"another build").unwrap();
    let all = w.marks_at(&At::Profile(&w.pid), &["lamps"]);
    assert_eq!((all.kiln, all.marks[&id_of("prj_", "lamps")].fit), (None, Compatibility::Unknown));
}

#[test]
fn a_servers_mods_and_one_that_does_not_answer() {
    let mut w = world("marks-server");
    let to = with_kiln(&w);
    let first = w.publish(new("lamps", "1.0.0", &["lamp"]));
    w.publish(new("bells", "1.0.0", &["bell"]));
    w.list();
    let here = Live::new(to.clone());
    assert_eq!(version(&w.mark_at(&At::Server(&here), "lamps")), (Has::None, None, false));
    w.onto(&to, "lamps", AddOptions::default()).unwrap();
    let m = w.mark_at(&At::Server(&here), "lamps");
    assert_eq!((version(&m), m.version_id.as_deref()), ((Has::Installed, Some("1.0.0"), false), Some(first.as_str())));
    assert_eq!(m.fit, Compatibility::Compatible);
    // the profile has none of it, but the Library does
    assert_eq!(w.mark("lamps").have, Has::Library);

    // one somebody put there by hand
    let folder = to.dir.as_ref().unwrap().join("kiln/mods/bell");
    std::fs::create_dir_all(&folder).unwrap();
    std::fs::write(folder.join("kiln.mod.json"), json!({"id": "bell", "name": "Bell", "version": "0.5.0", "apiVersion": "0.2", "side": "both",
        "entryAssembly": "M.dll", "authors": ["Me"]}).to_string()).unwrap();
    std::fs::write(folder.join("M.dll"), b"mine").unwrap();
    let m = w.mark_at(&At::Server(&here), "bells");
    assert_eq!((version(&m), m.from), ((Has::Elsewhere, Some("0.5.0"), false), Some(From::File)));
    std::fs::remove_dir_all(&folder).unwrap();

    // a server on another computer: an update waits for its next start
    w.publish(new("lamps", "1.1.0", &["lamp"]));
    w.list();
    let far = Staging::elsewhere(&w, &to);
    let m = w.mark_at(&At::Server(&far), "lamps");
    assert_eq!(version(&m), (Has::Installed, Some("1.0.0"), true));
    let (found, view, _) = w.said(&far, "lamps");
    assert!(matches!(w.onto_update(&far, &found, &view, false).unwrap().as_slice(), [Outcome::Updated(_)]));
    assert!(w.mark_at(&At::Server(&far), "lamps").waiting);
    far.restart();
    let m = w.mark_at(&At::Server(&far), "lamps");
    assert_eq!((version(&m).1, m.update), (Some("1.1.0"), false));

    far.silent.set(true);
    let all = w.marks_at(&At::Server(&far), &["lamps"]);
    let m = &all.marks[&id_of("prj_", "lamps")];
    assert_eq!(all.silent.as_deref(), Some("The server can't be reached."));
    assert!(m.have != Has::Installed && !m.checked && all.kiln.is_none(), "{m:?}");
}

#[test]
fn an_installed_mod_leads_to_its_page_and_a_pack_to_its_profile() {
    let mut w = world("marks-pages");
    let first = w.publish(new("lamps", "1.0.0", &["lamp", "wick"]));
    let refs = w.install(&first);
    w.from_file(&["bell"], "0.9.0", "mine");
    let pages = w.with_ctx(false, |ctx, site| marks::pages(ctx, site, &At::Profile(&w.pid)).unwrap());
    assert_eq!(pages.keys().collect::<Vec<_>>(), ["kiln/lamp", "kiln/wick"]);
    let p = &pages["kiln/lamp"];
    assert_eq!((p.project.as_str(), p.version_id.as_deref()), (id_of("prj_", "lamps").as_str(), Some(first.as_str())));

    // a pack from a file is no pack of the site's; one with its ids is
    w.in_pack(&refs[0]);
    assert!(marks::pack_marks(&w.b.dirs).unwrap().is_empty());
    let (pack, pv) = (format!("pck_{}", "a".repeat(26)), format!("pv_{}", "b".repeat(26)));
    let at = w.b.dirs.profile(&w.pid).join("pack/instance.json");
    let mut i: serde_json::Value = serde_json::from_slice(&std::fs::read(&at).unwrap()).unwrap();
    i["crucible"] = json!({"id": "x", "pack": pack, "version": pv});
    std::fs::write(&at, i.to_string()).unwrap();
    let packs = marks::pack_marks(&w.b.dirs).unwrap();
    let m = &packs[&pack][0];
    assert_eq!((m.profile.as_str(), m.name.as_str(), m.version.as_str(), m.version_id.as_deref()), (w.pid.as_str(), "Main", "1.0.0", Some(pv.as_str())));
}

/// A page of 20 cards against a Library, a profile and a list of 300 mods. (The bound is wide: it is for a machine under
/// load. The figure is printed.)
#[test]
fn a_page_of_marks_is_quick_with_300_mods() {
    let mut w = world("marks-300");
    let names: Vec<String> = (0..300).map(|n| format!("mod-{n:03}")).collect();
    for n in &names {
        let mv = w.publish(new(n, "1.0.0", &[n]));
        w.install(&mv);
    }
    w.list();
    let page: Vec<&str> = names.iter().step_by(15).map(String::as_str).collect();
    let started = std::time::Instant::now();
    let all = w.marks_at(&At::Profile(&w.pid), &page);
    let took = started.elapsed();
    println!("marks: {} of 300 in {took:?}", all.marks.len());
    assert!(all.marks.len() == 20 && all.marks.values().all(|m| m.have == Has::Installed));
    assert!(took.as_secs() < 5, "{took:?}");
}

#[test]
fn the_kiln_asked_with_is_the_targets_own() {
    let w = world("marks-works");
    let of = |at: &At| w.with_ctx(false, |ctx, _| marks::kiln_of(ctx, at));
    assert_eq!(of(&At::Profile(&w.pid)).unwrap().api, "0.2.20");
    let to = with_kiln(&w);
    let host = Live::new(to);
    let here: &dyn Host = &host;
    assert_eq!(of(&At::Server(here)).unwrap().api, "0.2.20");
    // a server whose Kiln says nothing
    let bare = Live::new(w.server());
    std::fs::write(bare.instance().dir.as_ref().unwrap().join("kiln/kiln-core.dll"), b"core").unwrap();
    std::fs::remove_file(w.game.path.join("kiln/kiln-core.dll")).unwrap();
    assert!(of(&At::Profile(&w.pid)).is_none());
}

/// After taking over a same-file copy from manifest-GitHub, GitHub receipt, Nexus receipt, or a local file, the mark
/// turns from Elsewhere to Installed (and stays Installed after a fresh Site read and check), while a later kiln.nexus
/// version is offered as an update.
#[test]
fn marks_turn_installed_after_same_file_take_over_from_github_nexus_and_file() {
    use crate::crucible::catalog::install;
    use crate::manifest::UpdatesSpec;
    use crate::updates::receipt;
    use crate::updates::status::SourceOrigin;

    for origin in ["manifest-github", "receipt-github", "nexus", "file"] {
        let mut w = world(&format!("marks-takeover-{origin}"));
        let repo = (origin == "manifest-github").then_some("ember/lamp");
        let zip = zip_with_updates(&["lamp"], "1.0.0", origin, &[], &[], "both", false, repo);
        let (mv, sha) = w.publish_bytes(new("lamps", "1.0.0", &["lamp"]), zip.clone());
        let refs = w.import_bytes(&format!("lamp-{origin}"), &zip);
        match origin {
            "manifest-github" => {
                let spec = UpdatesSpec::Github { repository: "ember/lamp".into(), tag_pattern: "v{version}".into(), asset: None, channel: Default::default() };
                receipt::update(&w.b.dirs, |f| { f.accept(ModKind::Kiln, "lamp", &spec, SourceOrigin::Manifest, w.secs()); (true, ()) }).unwrap();
            }
            "receipt-github" => {
                receipt::capture_github(&w.b.dirs, &refs, "ember/lamp", "rel1", "v1.0.0", "a1", &sha).unwrap();
            }
            "nexus" => {
                let rec: crate::nexus::catalog::InstallRecord = serde_json::from_value(json!({
                    "modId": "310", "name": "Lamp", "fileId": "90310", "fileName": "Main",
                    "versionId": "v1", "versionGsid": "1", "version": "1.0.0", "refs": refs,
                    "installed": "2026-12-01T00:00:00Z", "source": "nxm"
                })).unwrap();
                receipt::capture_nexus(&w.b.dirs, &rec).unwrap();
            }
            "file" => {}
            _ => unreachable!(),
        }
        w.list();
        let expected_from = match origin {
            "manifest-github" | "receipt-github" => From::Github,
            "nexus" => From::Nexus,
            _ => From::File,
        };
        let before = w.mark("lamps");
        assert_eq!((before.have, before.from), (Has::Elsewhere, Some(expected_from)), "{origin}: {before:?}");

        // open matching question for file origin is cleared on take over
        if origin == "file" {
            w.check();
            assert_eq!(w.questions(), [("LAMP".to_string(), true)]);
        }

        let found = w.found("lamps", None);
        let linked = w.with_ctx(false, |ctx, site| install::take_over(ctx, site, &found, &w.pid).unwrap());
        assert_eq!(linked, 1, "{origin}");
        if origin == "file" {
            assert!(w.questions().is_empty(), "matching question cleared on takeover");
        }
        let after = w.mark("lamps");
        assert_eq!((after.have, after.version.as_deref(), after.version_id.as_deref(), after.from, after.update),
            (Has::Installed, Some("1.0.0"), Some(mv.as_str()), None, false), "{origin}: {after:?}");

        // after a later version on kiln.nexus: offered as an update
        w.publish(new("lamps", "1.1.0", &["lamp"]));
        w.list();
        let later = w.mark("lamps");
        assert_eq!((later.have, later.update, later.offer.as_ref().map(|o| o.version.as_str())),
            (Has::Installed, true, Some("1.1.0")), "{origin}: {later:?}");
    }
}
