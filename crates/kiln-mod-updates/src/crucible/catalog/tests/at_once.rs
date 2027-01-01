//! A press on a card: what goes in at once, and every reason to open the install window first.

use super::install::changed;
use super::server::{Staging, with_kiln};
use super::updates_world::*;
use super::*;
use crate::crucible::catalog::at_once::{self, Ask, Press};
use crate::crucible::catalog::install::{self, Row};
use crate::manifest::ModKind;
use crate::profile::{self, BoundServer};
use crate::server::add::AddOptions;
use crate::task::NoProgress;
use crate::updates::apply::Outcome;
use crate::updates::apply::server::{Host, Live};
use serde_json::json;

impl World {
    pub(super) fn card(&self, slug: &str, mv: Option<&str>) -> Press {
        let found = self.found(slug, mv);
        let (view, plan) = self.view(slug, mv);
        at_once::press(&found, &view, &plan)
    }

    fn card_on(&self, host: &dyn Host, slug: &str) -> Press {
        let (found, view, plan) = self.said(host, slug);
        at_once::press_server(&found, &view, &plan)
    }

    /// The task of a press that goes in at once.
    fn goes(&self, slug: &str) -> crate::Result<Vec<Outcome>> {
        let found = self.found(slug, None);
        self.with_ctx(false, |ctx, site| {
            let plan = at_once::plan(ctx, site, &found, &self.pid)?;
            install::install(ctx, &plan, false, &mut NoProgress)
        })
    }

    fn adult(&self, slug: &str) {
        let body = json!({"id": id_of("prj_", slug), "slug": slug, "title": slug, "summary": "", "icon": null, "owner": {"name": "Ember"}, "team": null, "adult": true});
        self.b.site.put(&format!("{NEXUS}/projects/{slug}"), super::site::ok(body.to_string()));
        self.b.advance(2 * MINUTE);
    }
}

/// A mod of the game alone, so no server and its players have to agree on it.
fn own<'a>(project: &'a str, version: &'a str, mods: &'a [&'a str]) -> New<'a> {
    New { side: "client", ..new(project, version, mods) }
}

#[test]
fn a_new_one_the_librarys_and_an_update_go_in_at_once() {
    let mut w = world("card-go");
    w.publish(own("lamps", "1.0.0", &["lamp"]));
    assert_eq!(w.card("lamps", None), Press::Go);
    updated(&w.goes("lamps").unwrap());
    assert_eq!((w.mods(), w.card("lamps", None)), (vec!["lamp 1.0.0".to_string()], Press::Have));
    assert!(changed(w.goes("lamps")), "a second press finds it there");

    w.take_out("lamp");
    let had = w.downloads();
    assert_eq!(w.view("lamps", None).0.row, Row::InLibrary);
    assert_eq!(w.card("lamps", None), Press::Go);
    updated(&w.goes("lamps").unwrap());
    assert_eq!(w.downloads(), had, "it was here already");

    w.publish(own("lamps", "1.1.0", &["lamp"]));
    assert_eq!(w.card("lamps", None), Press::Go);
    updated(&w.goes("lamps").unwrap());
    assert_eq!(w.mods(), ["lamp 1.1.0"]);

    // a download of several mods is new as a whole
    w.publish(own("sets", "1.0.0", &["chair", "table"]));
    assert_eq!(w.card("sets", None), Press::Go);
    updated(&w.goes("sets").unwrap());
    assert_eq!(w.mods(), ["chair 1.0.0", "lamp 1.1.0", "table 1.0.0"]);
}

#[test]
fn everything_that_needs_an_answer_opens_the_window() {
    let mut w = world("card-ask");
    // another mod comes along
    w.publish(own("oil", "1.0.0", &["oil"]));
    w.publish(New { needs: &[("oil", Some("oil"))], ..own("torches", "1.0.0", &["torch"]) });
    assert_eq!(w.card("torches", None), Press::Ask(Ask::Also));
    // one that it needs cannot be had
    w.publish(New { needs: &[("ghost", None)], ..own("candles", "1.0.0", &["candle"]) });
    assert_eq!(w.card("candles", None), Press::Ask(Ask::Stopped));
    // a newer Kiln, or an older one
    w.publish(New { api: ">=0.9.0", ..own("later", "1.0.0", &["later"]) });
    w.publish(New { api: "0.1.x", ..own("before", "1.0.0", &["before"]) });
    assert_eq!((w.card("later", None), w.card("before", None)), (Press::Ask(Ask::Kiln), Press::Ask(Ask::Kiln)));
    // from another place
    w.from_file(&["bell"], "0.9.0", "mine");
    w.publish(own("bells", "1.0.0", &["bell"]));
    assert_eq!(w.card("bells", None), Press::Ask(Ask::Elsewhere));
    assert!(changed(w.goes("bells")) && w.mods() == ["bell 0.9.0"]);
    // the Adult label
    w.publish(own("nights", "1.0.0", &["night"]));
    w.adult("nights");
    assert_eq!(w.card("nights", None), Press::Ask(Ask::Adult));
    // a version its author withdrew, had by its name alone
    let old = w.publish(own("rugs", "1.0.0", &["rug"]));
    w.publish(own("rugs", "1.1.0", &["rug"]));
    let at = w.b.clock.load(Ordering::SeqCst) - 24 * HOUR;
    w.version_page("rugs", &old, "withdrawn", at, &["rug"]);
    w.take_back("rugs", &old, "withdrawn");
    assert_eq!(w.card("rugs", Some(&old)), Press::Ask(Ask::Withdrawn));

    // the profile of a server
    w.publish(own("lamps", "1.0.0", &["lamp"]));
    assert_eq!(w.card("lamps", None), Press::Go);
    let mut p = profile::get(&w.b.dirs, &w.pid).unwrap();
    p.server = Some(BoundServer { id: "s".into(), name: None, address: None, modpack: None });
    profile::save(&w.b.dirs, &p).unwrap();
    assert_eq!(w.card("lamps", None), Press::Ask(Ask::ServerBound));
    let mut p = profile::get(&w.b.dirs, &w.pid).unwrap();
    p.server = None;
    profile::save(&w.b.dirs, &p).unwrap();

    // a Kiln that somebody built, then none
    std::fs::write(w.game.path.join("kiln/kiln-core.dll"), b"another build").unwrap();
    assert_eq!(w.card("lamps", None), Press::Ask(Ask::UnknownFit));
    std::fs::remove_file(w.game.path.join("kiln/kiln-core.dll")).unwrap();
    assert_eq!(w.card("lamps", None), Press::Ask(Ask::Kiln));
}

#[test]
fn an_update_asks_what_the_update_button_asks() {
    let mut w = world("card-update");
    let first = w.publish(own("lamps", "1.0.0", &["lamp"]));
    w.install(&first);
    let second = w.publish(own("lamps", "1.1.0", &["lamp"]));
    assert_eq!(w.card("lamps", None), Press::Go);

    w.adult("lamps");
    assert_eq!(w.card("lamps", None), Press::Ask(Ask::Adult));
    w.page("lamps", "Lamps");
    w.b.advance(2 * MINUTE);
    w.belongs_to("lamps", "bbbbbbbbbbbb");
    assert_eq!(w.card("lamps", None), Press::Ask(Ask::NewOwner));
    w.belongs_to("lamps", "aaaaaaaaaaaa");

    // its data is too big to copy (the file is sparse), or no version is kept
    let data = w.game.path.join("kiln/data/lamp");
    std::fs::create_dir_all(&data).unwrap();
    std::fs::File::create(data.join("big.bin")).unwrap().set_len(crate::updates::before::DATA_COPY_LIMIT + 1).unwrap();
    assert_eq!(w.card("lamps", None), Press::Ask(Ask::NoWayBack));
    std::fs::remove_dir_all(&data).unwrap();
    std::fs::write(w.b.dirs.settings(), r#"{"keepVersions": 0}"#).unwrap();
    assert_eq!(w.card("lamps", None), Press::Ask(Ask::NoWayBack));
    std::fs::remove_file(w.b.dirs.settings()).unwrap();

    updated(&w.goes("lamps").unwrap());
    assert_eq!(w.card("lamps", Some(&first)), Press::Ask(Ask::Newer));
    assert_eq!(w.card("lamps", Some(&second)), Press::Have);

    // a part comes, a part goes, and several change
    w.publish(own("lamps", "1.2.0", &["lamp", "wick"]));
    assert_eq!(w.card("lamps", None), Press::Ask(Ask::Parts));
    let sets = w.publish(own("sets", "1.0.0", &["chair", "table"]));
    w.install(&sets);
    w.publish(own("sets", "1.1.0", &["chair"]));
    assert_eq!(w.card("sets", None), Press::Ask(Ask::Parts));
    // a server and its players have the same version
    let both = w.publish(new("beds", "1.0.0", &["bed"]));
    w.install(&both);
    w.publish(new("beds", "1.1.0", &["bed"]));
    assert_eq!(w.card("beds", None), Press::Ask(Ask::Players));
}

#[test]
fn a_mod_of_a_modpack_is_the_packs() {
    let mut w = world("card-pack");
    let first = w.publish(own("lamps", "1.0.0", &["lamp"]));
    let refs = w.install(&first);
    w.publish(own("lamps", "1.1.0", &["lamp"]));
    w.in_pack(&refs[0]);
    assert_eq!(w.card("lamps", None), Press::Ask(Ask::Pack));
    crate::modpack::pack::set_managed(&w.b.dirs, &w.pid, ModKind::Kiln, "lamp", true).unwrap();
    assert_eq!(w.card("lamps", None), Press::Go);
}

#[test]
fn on_a_server_only_what_the_server_alone_runs_goes_on_at_once() {
    let mut w = world("card-server");
    let to = with_kiln(&w);
    let host = Live::new(to.clone());
    let alone = |project: &'static str, version: &'static str| New { side: "server", ..new(project, version, if project == "bells" { &["bell"] } else { &["gong"] }) };
    w.publish(alone("bells", "1.0.0"));
    w.publish(new("lamps", "1.0.0", &["lamp"]));
    w.publish(own("maps", "1.0.0", &["map"]));
    assert_eq!(w.card_on(&host, "bells"), Press::Go);
    assert_eq!(w.card_on(&host, "lamps"), Press::Ask(Ask::Players));
    assert_eq!(w.card_on(&host, "maps"), Press::Ask(Ask::GameOnly));
    w.publish(New { needs: &[("bell", Some("bells"))], ..alone("gongs", "1.0.0") });
    assert_eq!(w.card_on(&host, "gongs"), Press::Ask(Ask::Also));
    w.adult("bells");
    assert_eq!(w.card_on(&host, "bells"), Press::Ask(Ask::Adult));
    w.page("bells", "Bells");
    w.b.advance(2 * MINUTE);

    w.onto(&to, "bells", AddOptions::default()).unwrap();
    assert_eq!(w.card_on(&host, "bells"), Press::Have);
    w.publish(alone("bells", "1.1.0"));
    assert_eq!(w.card_on(&host, "bells"), Press::Go);
    w.adult("bells");
    assert_eq!(w.card_on(&host, "bells"), Press::Ask(Ask::Adult));
    w.page("bells", "Bells");
    w.b.advance(2 * MINUTE);
    w.belongs_to("bells", "bbbbbbbbbbbb");
    assert_eq!(w.card_on(&host, "bells"), Press::Ask(Ask::NewOwner));

    // one that runs takes it at its next start; one that does not answer opens the window, which says so
    w.belongs_to("bells", "aaaaaaaaaaaa");
    let far = Staging::elsewhere(&w, &to);
    assert_eq!(w.card_on(&far, "bells"), Press::Go);
    far.silent.set(true);
    assert_eq!(w.card_on(&far, "bells"), Press::Ask(Ask::Stopped));
    let found = w.found("bells", None);
    assert!(w.with_ctx(false, |ctx, site| at_once::plan_on(ctx, site, &found, &far)).is_err());

    std::fs::remove_file(to.dir.as_ref().unwrap().join("kiln/kiln-core.dll")).unwrap();
    w.publish(alone("gongs", "1.1.0"));
    assert_eq!(w.card_on(&host, "gongs"), Press::Ask(Ask::Kiln));
}

/// Two cards pressed one after the other whose mods both need a third: both had their plan before either was in.
#[test]
fn two_installs_that_share_a_needed_mod_both_go_in() {
    let mut w = world("card-two");
    w.publish(own("oil", "1.0.0", &["oil"]));
    w.publish(New { needs: &[("oil", Some("oil"))], ..own("lamps", "1.0.0", &["lamp"]) });
    w.publish(New { needs: &[("oil", Some("oil"))], ..own("torches", "1.0.0", &["torch"]) });
    let both: Vec<_> = ["lamps", "torches"].into_iter().map(|s| (w.found(s, None), w.view(s, None))).collect();
    assert!(both.iter().all(|(_, (v, p))| v.also.len() == 1 && p.groups.len() == 1));
    // the player said yes in both windows; each one's task makes its plan again
    let done: Vec<_> = both.iter().map(|(found, (said, _))| w.with_ctx(false, |ctx, site| {
        let plan = install::as_shown(ctx, site, found, &w.pid, said, false)?;
        install::install(ctx, &plan, false, &mut NoProgress)
    })).collect();
    updated(done[0].as_ref().unwrap());
    // the second one brings one mod less than its window said: that is asked again, and then goes in at once
    assert!(changed(done.into_iter().nth(1).unwrap()));
    assert_eq!(w.card("torches", None), Press::Go);
    updated(&w.goes("torches").unwrap());
    assert_eq!(w.mods(), ["lamp 1.0.0", "oil 1.0.0", "torch 1.0.0"]);
    assert_eq!(w.downloads(), 3, "the shared one came once");
}

/// Truly at the same time, from two threads: each group is whole.
#[test]
fn two_installs_at_the_same_time_both_go_in() {
    let mut w = world("card-same-time");
    let names = ["lamps", "torches", "bells", "rugs"];
    let mods: [&[&str]; 4] = [&["lamp", "wick"], &["torch"], &["bell"], &["rug"]];
    for (slug, mods) in names.iter().zip(mods) {
        w.publish(own(slug, "1.0.0", mods));
    }
    let (dirs, game, pid, site, clock) = (&w.b.dirs, &w.game, &w.pid, &w.b.site, &w.b.clock);
    std::thread::scope(|s| {
        for slug in names {
            s.spawn(move || {
                let client = Client::new(dirs, &**site, &**site, &**site).with_keys_for_tests(test_keys())
                    .with_clock_for_tests({ let clock = clock.clone(); move || clock.load(Ordering::SeqCst) }).with_version_for_tests("0.2.0-dev.33.26");
                let nexus = crate::crucible::catalog::updates::Site::new(client);
                let ctx = crate::updates::apply::Ctx { dirs, game: Some(game), github: &**site, nexus: None, crucible: None, running: &CLOSED, site: Some(&nexus) };
                let link = crate::crucible::catalog::ModLink { slug: slug.into(), version: None };
                let install::Looked::Found(found) = install::look(&nexus, &link) else { panic!("{slug}") };
                let plan = at_once::plan(&ctx, &nexus, &found, pid).unwrap();
                updated(&install::install(&ctx, &plan, false, &mut NoProgress).unwrap());
            });
        }
    });
    assert_eq!(w.mods(), ["bell 1.0.0", "lamp 1.0.0", "rug 1.0.0", "torch 1.0.0", "wick 1.0.0"]);
}

/// James's bug: copy imported from a file whose manifest names GitHub (no GitHub receipt, source origin "manifest"),
/// byte for byte the file kiln.nexus offers. Pressing Replace takes it over without downloading, marks it installed,
/// and stops GitHub from offering updates. Also checks GitHub receipt, Nexus receipt, plain file, multi-mod download,
/// manual source, modpack pin, switched-off mod, and non-identical versions.
#[test]
fn same_file_from_manifest_github_does_not_end_in_silent_have() {
    use crate::crucible::catalog::updates::How;
    use crate::crucible::catalog::updates::ledger::Ledger;
    use crate::manifest::UpdatesSpec;
    use crate::updates::coordinator::{self, CheckItem, CheckOptions, UpdateProvider};
    use crate::updates::receipt;
    use crate::updates::status::{ModUpdateStatus, Provider, SourceOrigin, UpdateState};
    use std::sync::Mutex;

    struct FakeProvider(Provider, Mutex<Vec<String>>);
    impl UpdateProvider for FakeProvider {
        fn provider(&self) -> Provider {
            self.0
        }
        fn check(&self, items: &[CheckItem], _: &CheckOptions, _: &mut dyn crate::task::Progress) -> crate::Result<Vec<ModUpdateStatus>> {
            self.1.lock().unwrap().extend(items.iter().map(|i| i.target.library_ref.id.clone()));
            Ok(items.iter().map(|i| {
                let mut s = i.status(false).with_state(UpdateState::Available);
                s.candidate_version = Some("9.9.9".into());
                s
            }).collect())
        }
    }

    let spec = UpdatesSpec::Github { repository: "ember/lamp".into(), tag_pattern: "v{version}".into(), asset: None, channel: Default::default() };

    // 1. Main case (James's PC): imported from file, manifest names GitHub, source origin "manifest", same bytes
    let mut w = world("card-manifest-gh-same");
    let zip = zip_with_updates(&["lamp"], "1.15.1", "gh-same", &[], &[], "client", false, Some("ember/lamp"));
    let (mv, _) = w.publish_bytes(own("lamps", "1.15.1", &["lamp"]), zip.clone());
    let refs = w.import_bytes("lamp-gh-same", &zip);
    w.switch_off("lamp");
    // first check records source origin "manifest" and asks GitHub
    let gh = FakeProvider(Provider::Github, Mutex::default());
    let opts = CheckOptions { offline: false, refresh: true, automatic: false, now: w.secs(), api_version: "0.2.20".into() };
    let before = {
        let site = w.site();
        coordinator::check(&w.b.dirs, &[&gh as &dyn UpdateProvider, &site], &opts, &mut NoProgress).unwrap()
    };
    assert_eq!(gh.1.lock().unwrap().as_slice(), ["lamp"], "before takeover GitHub is asked");
    assert_eq!(before.mods[0].source.as_ref().unwrap().provider, Provider::Github);
    assert_eq!(receipt::load(&w.b.dirs).unwrap().source(ModKind::Kiln, "lamp").unwrap().origin, SourceOrigin::Manifest);
    assert_eq!(receipt::load(&w.b.dirs).unwrap().receipt(&refs[0]).unwrap().provider, receipt::ReceiptProvider::Local, "no GitHub receipt");

    assert_eq!(w.card("lamps", None), Press::TakeOver);
    let dl_before = w.downloads();
    let found = w.found("lamps", None);
    let linked = w.with_ctx(false, |ctx, site| install::take_over(ctx, site, &found, &w.pid).unwrap());
    assert_eq!(linked, 1);
    assert_eq!(w.downloads(), dl_before, "no download");
    assert_eq!(w.mods(), ["lamp 1.15.1 off"], "switched-off mod stays switched off");
    let entry = Ledger::read(&w.b.dirs).of(&refs[0]).unwrap().clone();
    assert_eq!((entry.how, entry.version_id.as_str(), entry.slug.as_deref()), (How::Hash, mv.as_str(), Some("lamps")));
    assert_eq!(w.card("lamps", None), Press::Have, "after takeover it is already this project's");

    // after a restart (fresh Site) and next update check: GitHub is NOT asked and kiln.nexus claims it
    gh.1.lock().unwrap().clear();
    let after = {
        let fresh_site = w.site();
        coordinator::check(&w.b.dirs, &[&gh as &dyn UpdateProvider, &fresh_site], &opts, &mut NoProgress).unwrap()
    };
    assert!(gh.1.lock().unwrap().is_empty(), "GitHub must no longer be asked: {:?}", gh.1.lock().unwrap());
    assert_eq!((after.mods[0].source.as_ref().unwrap().provider, after.mods[0].state), (Provider::Catalog, UpdateState::Current));

    // later version on kiln.nexus is offered from kiln.nexus, not GitHub
    w.publish(own("lamps", "1.16.0", &["lamp"]));
    let next = {
        let fresh_site = w.site();
        coordinator::check(&w.b.dirs, &[&gh as &dyn UpdateProvider, &fresh_site], &opts, &mut NoProgress).unwrap()
    };
    assert!(gh.1.lock().unwrap().is_empty());
    assert_eq!((next.mods[0].source.as_ref().unwrap().provider, next.mods[0].state, next.mods[0].candidate_version.as_deref()),
        (Provider::Catalog, UpdateState::Available, Some("1.16.0")));

    // 2. Multi-mod download: every mod of the archive that is the same file becomes the project's
    let mut w = world("card-multi-same");
    let mzip = zip_with_updates(&["lamp", "wick"], "1.0.0", "bundle", &[], &[], "client", false, Some("ember/bundle"));
    w.publish_bytes(own("bundle", "1.0.0", &["lamp", "wick"]), mzip.clone());
    let mrefs = w.import_bytes("bundle-gh", &mzip);
    receipt::update(&w.b.dirs, |f| {
        f.accept(ModKind::Kiln, "lamp", &spec, SourceOrigin::Manifest, w.secs());
        f.accept(ModKind::Kiln, "wick", &spec, SourceOrigin::Manifest, w.secs());
        (true, ())
    }).unwrap();
    assert_eq!(w.card("bundle", None), Press::TakeOver);
    let found = w.found("bundle", None);
    assert_eq!(w.with_ctx(false, |ctx, site| install::take_over(ctx, site, &found, &w.pid).unwrap()), 2);
    let ledger = Ledger::read(&w.b.dirs);
    assert!(mrefs.iter().all(|r| ledger.of(r).is_some_and(|c| c.how == How::Hash)));
    assert_eq!(w.card("bundle", None), Press::Have);

    // 3. Older, newer, and same-version-different-bytes copies with manifest GitHub source open the question window
    for (tag, have_ver, salt) in [("older", "1.14.0", "gh-old"), ("newer", "1.16.0", "gh-new"), ("same-num-diff-bytes", "1.15.1", "gh-other")] {
        let mut w = world(&format!("card-manifest-gh-{tag}"));
        let site_zip = zip_with_updates(&["lamp"], "1.15.1", "site", &[], &[], "client", false, Some("ember/lamp"));
        let local_zip = zip_with_updates(&["lamp"], have_ver, salt, &[], &[], "client", false, Some("ember/lamp"));
        w.publish_bytes(own("lamps", "1.15.1", &["lamp"]), site_zip);
        w.import_bytes(&format!("lamp-{tag}"), &local_zip);
        receipt::update(&w.b.dirs, |f| { f.accept(ModKind::Kiln, "lamp", &spec, SourceOrigin::Manifest, w.secs()); (true, ()) }).unwrap();
        assert_eq!(w.card("lamps", None), Press::Ask(Ask::Elsewhere), "{tag} must ask first");
        // confirming Replace in the install window installs it cleanly (never silent)
        let (_, plan) = w.view("lamps", None);
        let done = w.with_ctx(false, |ctx, _| install::install(ctx, &plan, true, &mut NoProgress).unwrap());
        assert!(matches!(done.as_slice(), [Outcome::Updated(_)]), "{tag}: {done:?}");
        assert_eq!(w.mods(), ["lamp 1.15.1"]);
        assert_eq!(w.card("lamps", None), Press::Have, "{tag}: installed after confirmation");
    }

    // 4. Manual source (receipts.manual) with same bytes keeps today's way (question first)
    let mut w = world("card-manual-same");
    w.publish_bytes(own("lamps", "1.15.1", &["lamp"]), zip.clone());
    w.import_bytes("lamp-manual", &zip);
    receipt::set_manual_source(&w.b.dirs, ModKind::Kiln, "lamp", &spec, true, w.secs()).unwrap();
    assert_eq!(w.card("lamps", None), Press::Ask(Ask::Elsewhere), "manual source with same bytes must still ask first");
    let found = w.found("lamps", None);
    assert_eq!(w.with_ctx(false, |ctx, site| install::take_over(ctx, site, &found, &w.pid).unwrap()), 0);

    // 5. Modpack-pinned mod with same bytes keeps today's way (question first)
    let mut w = world("card-pack-same");
    w.publish_bytes(own("lamps", "1.15.1", &["lamp"]), zip.clone());
    let refs = w.import_bytes("lamp-pack", &zip);
    w.in_pack(&refs[0]);
    assert_eq!(w.card("lamps", None), Press::Ask(Ask::Pack), "modpack mod with same bytes must still ask first");
    let found = w.found("lamps", None);
    assert_eq!(w.with_ctx(false, |ctx, site| install::take_over(ctx, site, &found, &w.pid).unwrap()), 0);
}
