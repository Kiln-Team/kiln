//! Delete a pack shared from here ([`super::super::delete`]), against the fake service: the share is forgotten once the
//! site said the pack is gone and never before, for both kinds of owner, a server's pack and a Pack Studio pack.

use super::super::delete::{delete_published, delete_shared};
use super::*;
use crate::modpack::studio::{self, Visibility};

/// Why a delete was refused, as the launcher reads it.
fn why(e: &Error) -> String {
    e.detail.as_ref().and_then(|d| d["delete"].as_str()).unwrap_or("-").to_string()
}

fn record(dirs: &DataDirs) -> Value {
    crate::util::read_json(&root(dirs).join("shared.json")).unwrap().unwrap()
}

#[test]
fn a_deleted_share_is_forgotten_and_the_next_share_makes_a_new_link() {
    for session in [None, Some(KEY.to_string())] {
        let by_key = session.is_none();
        let t = tmp(if by_key { "delete-key" } else { "delete-account" });
        let fake = Fake::new();
        let ep = endpoints(&fake.signer.key);
        let (a, pid) = creator(&t);
        let c = Crucible::new(&ep, &fake, "0").with_session(session);
        let req = ShareRequest { profile: pid.clone(), ..Default::default() };
        let first = share(&a, &c, &req, None, &mut NoProgress).unwrap();
        let state = shared(&a, &pid).unwrap().unwrap().with_key(&a, &ep.api);
        assert_eq!((state.key_here, state.requires_sign_in), (by_key, !by_key));
        let mods = crate::profile::get(&a, &pid).unwrap().mods;

        assert!(delete_shared(&a, &c, &pid, &first.pack.id, Visibility::Link).unwrap().deleted);
        let path = if by_key { format!("/anonymous/packs/{}", first.pack.id) } else { format!("/packs/{}?visibility=link", first.pack.id) };
        assert_eq!(fake.s.lock().unwrap().deleted, [path]);
        assert_eq!(shared(&a, &pid).unwrap(), None);
        assert!(!ownership::path(&a, &ep.api, &pid).exists());
        assert_eq!(crate::profile::get(&a, &pid).unwrap().mods, mods, "the profile stays as it is");

        let next = share(&a, &c, &req, None, &mut NoProgress).unwrap();
        assert_ne!((&next.pack.id, &next.pack.code), (&first.pack.id, &first.pack.code));
        assert_eq!(next.version.number, 1);
        assert!(ownership::retired(&a, &ep.api, &pid).unwrap().is_empty(), "the old key is gone, not put aside");
        // the first answer got lost: gone already is deleted too
        fake.s.lock().unwrap().gone.insert(next.pack.id.clone());
        assert!(delete_shared(&a, &c, &pid, &next.pack.id, Visibility::Link).unwrap().deleted);
        assert_eq!(shared(&a, &pid).unwrap(), None);
        assert_eq!(delete_shared(&a, &c, &pid, &next.pack.id, Visibility::Link).unwrap_err().code, ErrorCode::NotFound);
    }
}

#[test]
fn a_servers_pack_is_deleted_and_leaves_the_other_shares_alone() {
    let t = tmp("delete-server");
    let fake = Fake::new();
    let ep = endpoints(&fake.signer.key);
    let (dirs, inst) = server_pack::owner_server(&t);
    let c = Crucible::new(&ep, &fake, "0");
    let pid = crate::profile::create(&dirs, "Mine", None).unwrap().id;
    add_mods(&dirs, &pid, &t.0, &["gamma"]);
    let mine = share(&dirs, &c, &ShareRequest { profile: pid.clone(), ..Default::default() }, None, &mut NoProgress).unwrap();
    let first = share_server(&dirs, &c, &inst, None, None, None, &mut NoProgress).unwrap();
    assert!(shared_server(&dirs, &inst).unwrap().unwrap().with_key(&dirs, &ep.api).key_here);

    assert!(delete_shared(&dirs, &c, &server_key(&inst.id), &first.pack.id, Visibility::Link).unwrap().deleted);
    assert_eq!(shared_server(&dirs, &inst).unwrap(), None);
    assert!(!ownership::path(&dirs, &ep.api, &server_key(&inst.id)).exists());
    let left = shared(&dirs, &pid).unwrap().unwrap().with_key(&dirs, &ep.api);
    assert_eq!((left.pack.id, left.key_here), (mine.pack.id, true));
    assert_ne!(share_server(&dirs, &c, &inst, None, None, None, &mut NoProgress).unwrap().pack.id, first.pack.id);
}

#[test]
fn every_refusal_keeps_the_share_and_never_tells_the_key() {
    let account: &[(u16, &str, &str)] = &[(0, "", "offline"), (401, "signed-out", "signedOut"), (403, "banned", "banned"), (403, "not-eligible", "refused"), (404, "not-found", "notFound"),
        (429, "slow-down", "busy"), (503, "unavailable", "later"), (200, "", "later")];
    let key: &[(u16, &str, &str)] = &[(0, "", "offline"), (403, "refused", "notThisPc"), (403, "maintenance", "refused"), (404, "not-found", "notFound"), (429, "rate-limited", "busy"),
        (503, "unavailable", "later"), (200, "", "later")];
    for (session, answers) in [(None, key), (Some(KEY.to_string()), account)] {
        let t = tmp(if session.is_none() { "delete-refused-key" } else { "delete-refused-account" });
        let fake = Fake::new();
        let ep = endpoints(&fake.signer.key);
        let (a, pid) = creator(&t);
        let c = Crucible::new(&ep, &fake, "0").with_session(session);
        let pack = share(&a, &c, &ShareRequest { profile: pid.clone(), ..Default::default() }, None, &mut NoProgress).unwrap().pack.id;
        let before = record(&a);
        let held = ownership::load(&a, &ep.api, &pid).unwrap().map(|o| o.key);
        for (status, error, reason) in answers {
            fake.s.lock().unwrap().deletes.push_back((*status, error));
            let e = delete_shared(&a, &c, &pid, &pack, Visibility::Link).unwrap_err();
            assert_eq!(why(&e), *reason, "{status} {error}");
            assert_eq!(record(&a), before, "{status} {error}");
            assert_eq!(ownership::load(&a, &ep.api, &pid).unwrap().map(|o| o.key), held, "{status} {error}");
            // a ban has the launcher's own sentence, with a moderator's words under it; a refusal it does not know says the site's
            match *reason {
                "banned" => assert_eq!(e.detail.as_ref().unwrap()["reason"], "A moderator's words."),
                "refused" => assert_eq!(e.message, "Said by the service."),
                _ => {}
            }
            let told = format!("{e:?}{e}") + &serde_json::to_string(&e).unwrap() + &serde_json::to_string(&shared(&a, &pid).unwrap()).unwrap();
            assert!(held.as_ref().is_none_or(|k| !told.contains(k)));
        }
        // and then it can be tried again
        assert!(delete_shared(&a, &c, &pid, &pack, Visibility::Link).unwrap().deleted);
    }
}

#[test]
fn only_who_shared_it_is_asked_for() {
    let t = tmp("delete-not-mine");
    let fake = Fake::new();
    let ep = endpoints(&fake.signer.key);
    let (a, pid) = creator(&t);
    let out = Crucible::new(&ep, &fake, "0");
    let mine = share(&a, &out, &ShareRequest { profile: pid.clone(), ..Default::default() }, None, &mut NoProgress).unwrap().pack.id;
    // the key of this link is not on this PC: nothing is sent, also when signed in
    std::fs::remove_file(ownership::path(&a, &ep.api, &pid)).unwrap();
    assert!(!shared(&a, &pid).unwrap().unwrap().with_key(&a, &ep.api).key_here);
    let signed_in = Crucible::new(&ep, &fake, "0").with_session(Some(KEY.into()));
    assert_eq!(why(&delete_shared(&a, &signed_in, &pid, &mine, Visibility::Link).unwrap_err()), "notThisPc");
    // an account's pack, signed out
    let other = crate::profile::create(&a, "Other", None).unwrap().id;
    add_mods(&a, &other, &t.0, &["gamma"]);
    let theirs = share(&a, &signed_in, &ShareRequest { profile: other.clone(), ..Default::default() }, None, &mut NoProgress).unwrap().pack.id;
    assert_eq!(why(&delete_shared(&a, &out, &other, &theirs, Visibility::Link).unwrap_err()), "signedOut");
    assert!(fake.s.lock().unwrap().deleted.is_empty());
}

#[test]
fn a_pack_made_public_meanwhile_is_asked_about_again() {
    let t = tmp("delete-changed");
    let fake = Fake::new();
    let ep = endpoints(&fake.signer.key);
    let (a, pid) = creator(&t);
    let c = Crucible::new(&ep, &fake, "0").with_session(Some(KEY.into()));
    let r = share(&a, &c, &ShareRequest { profile: pid.clone(), ..Default::default() }, None, &mut NoProgress).unwrap();
    fake.s.lock().unwrap().public.insert(r.pack.id.clone());
    let e = delete_shared(&a, &c, &pid, &r.pack.id, Visibility::Link).unwrap_err();
    assert_eq!((why(&e).as_str(), e.detail.unwrap()["visibility"].as_str()), ("changed", Some("public")));
    assert_eq!(shared(&a, &pid).unwrap().unwrap().pack.visibility, "public", "the question names it as it is now");
    assert!(delete_shared(&a, &c, &pid, &r.pack.id, Visibility::Public).unwrap().deleted);
}

/// A link shared without an account gets a new one with an account, and that upload is stopped: the player was asked about
/// the old pack, and the new one stands in the record already.
#[test]
fn a_pack_the_player_was_not_asked_about_is_never_deleted() {
    let t = tmp("delete-replaced");
    let fake = Fake::new();
    let ep = endpoints(&fake.signer.key);
    let (a, pid) = creator(&t);
    let req = ShareRequest { profile: pid.clone(), ..Default::default() };
    let old = share(&a, &Crucible::new(&ep, &fake, "0"), &req, None, &mut NoProgress).unwrap().pack;
    let c = Crucible::new(&ep, &fake, "0").with_session(Some(KEY.into()));
    let new = share(&a, &c, &ShareRequest { new_link: true, ..req }, None, &mut NoProgress).unwrap().pack;
    let before = record(&a);
    let e = delete_shared(&a, &c, &pid, &old.id, Visibility::Link).unwrap_err();
    assert_eq!(e.detail.unwrap(), serde_json::json!({ "delete": "changed", "pack": new.id, "code": new.code, "visibility": "link", "account": true }));
    assert!(fake.s.lock().unwrap().deleted.is_empty(), "nothing was asked of the site");
    assert_eq!(record(&a), before);
    // asked again, about the new one
    assert!(delete_shared(&a, &c, &pid, &new.id, Visibility::Link).unwrap().deleted);
}

#[test]
fn a_share_cut_off_while_uploading_is_deleted_and_a_running_one_is_waited_for() {
    let t = tmp("delete-uploading");
    let fake = Fake::new();
    let ep = endpoints(&fake.signer.key);
    let (a, pid) = creator(&t);
    let c = Crucible::new(&ep, &fake, "0");
    fake.s.lock().unwrap().completes.push_back((422, "bad-file"));
    share(&a, &c, &ShareRequest { profile: pid.clone(), ..Default::default() }, None, &mut NoProgress).unwrap_err();
    let cut = shared(&a, &pid).unwrap().unwrap();
    assert!(cut.pending);
    std::thread::scope(|s| {
        let running = SHARING.lock().unwrap_or_else(|e| e.into_inner());
        let delete = s.spawn(|| delete_shared(&a, &c, &pid, &cut.pack.id, Visibility::Link));
        std::thread::sleep(Duration::from_millis(200));
        assert!(fake.s.lock().unwrap().deleted.is_empty(), "nothing is asked while a share runs");
        drop(running);
        assert!(delete.join().unwrap().unwrap().deleted);
    });
    assert_eq!(shared(&a, &pid).unwrap(), None);
}

#[test]
fn a_studio_pack_is_deleted_and_published_again_as_a_new_pack() {
    use publish::{PublishRequest, publish};
    let t = tmp("delete-studio");
    let fake = Fake::new();
    let ep = endpoints(&fake.signer.key);
    let (a, pid) = creator(&t);
    let dir = studio::create(&a, &studio::NewPack { name: "Ember run".into(), from: Some(pid), id: None }).unwrap().dir;
    let c = Crucible::new(&ep, &fake, "0").with_session(Some(KEY.into()));
    let first = publish(&a, &c, &dir, &PublishRequest { version: "1.0.0".into(), ..Default::default() }, None, &mut NoProgress).unwrap();

    // a refusal keeps what was published; one that says the pack is public now corrects it
    fake.s.lock().unwrap().deletes.push_back((503, "unavailable"));
    assert_eq!(why(&delete_published(&c, &dir, &first.pack.id, Visibility::Link).unwrap_err()), "later");
    fake.s.lock().unwrap().public.insert(first.pack.id.clone());
    assert_eq!(why(&delete_published(&c, &dir, &first.pack.id, Visibility::Link).unwrap_err()), "changed");
    let kept = studio::read_source(&dir).unwrap();
    assert_eq!(kept.on_site().map(|p| (p.pack.as_str(), p.visibility)), Some((first.pack.id.as_str(), Visibility::Public)));

    assert!(delete_published(&c, &dir, &first.pack.id, Visibility::Public).unwrap().deleted);
    assert_eq!(fake.s.lock().unwrap().deleted.len(), 3);
    let s = studio::read_source(&dir).unwrap();
    assert!(s.on_site().is_none());
    let left = s.published.unwrap();
    assert_eq!((left.code, left.url, left.versions.len()), (None, None, 1));
    assert!(studio::version_file(&dir, "1.0.0").is_ok(), "the version kept on this PC stays for a server");
    assert_eq!(delete_published(&c, &dir, &first.pack.id, Visibility::Link).unwrap_err().code, ErrorCode::NotFound);

    let next = publish(&a, &c, &dir, &PublishRequest { version: "1.0.1".into(), ..Default::default() }, None, &mut NoProgress).unwrap();
    assert_ne!((&next.pack.id, &next.pack.code), (&first.pack.id, &first.pack.code));
    let now = studio::read_source(&dir).unwrap().published.unwrap();
    assert_eq!((now.pack, now.versions.len()), (next.pack.id, 2));
    // a window that still shows the first one deletes nothing of the new one
    assert_eq!(why(&delete_published(&c, &dir, &first.pack.id, Visibility::Link).unwrap_err()), "changed");
    assert_eq!(fake.s.lock().unwrap().deleted.len(), 3);
}
