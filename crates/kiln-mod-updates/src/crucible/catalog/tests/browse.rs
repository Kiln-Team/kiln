//! What the launcher's pages read: every read against a good answer, one with news in it, and each way a site can fail.

use super::site::{Answer, ok, status, with_header};
use super::*;
use crate::crucible::catalog::browse::{CardPage, Got, PackQuery, Query, Trouble, VersionView, Works};
use serde_json::{Value, json};

const PACK: &str = "pck_aaaaaaaaaaaaaaaaaaaaaaaaaa";
const PACK_VERSION: &str = "pv_aaaaaaaaaaaaaaaaaaaaaaaaaa";
const ICON: &str = "https://cdn.frostdev.io/i/8c58bc3aed03d01c66b6a8d1371d494d77852bae044f2bb5d7c07fd7631cadf4";

fn pack() -> Value {
    json!({"id": PACK, "slug": "cosy", "code": "ABC", "url": "https://kiln.nexus/packs/cosy", "title": "Cosy", "summary": "Warm.",
        "icon": ICON, "tags": ["1-player", "cosy"], "owner": {"id": "1", "name": "Ember", "avatarUrl": null}, "visibility": "public",
        "upvotes": 2, "comments": 1, "installs": 30, "mods": 12, "builds": [21469873], "sides": ["client"], "serverPack": true,
        "latest": PACK_VERSION, "created": "2026-12-01T12:00:00.000Z", "updated": "2026-12-02T12:00:00.000Z", "body": "# Cosy"})
}

fn pack_version() -> Value {
    json!({"id": PACK_VERSION, "pack": PACK, "number": 1, "version": "1.0.0", "changes": "First.", "status": "published", "builds": [],
        "kiln": "0.2.0-dev.33.26", "api": "0.2.70", "size": 5000, "installs": 30, "created": "2026-12-01T12:00:00.000Z",
        "published": "2026-12-01T12:00:00.000Z", "index": {}, "checks": {}})
}

/// One read: its address, an answer to it, and the read as JSON.
struct Case {
    name: &'static str,
    path: String,
    body: Value,
    read: fn(&Client) -> Result<(Value, Option<String>, Option<Trouble>), Trouble>,
    /// A field no answer may lack.
    needed: &'static str,
}

fn flat<T: serde::Serialize>(got: Result<Got<T>, Trouble>) -> Result<(Value, Option<String>, Option<Trouble>), Trouble> {
    got.map(|g| (serde_json::to_value(&g.data).unwrap(), g.as_of, g.trouble))
}

fn cases() -> Vec<Case> {
    vec![
        Case { name: "list", path: "/mods?q=lamp&limit=20".into(), body: json("search.json"), needed: "/mods/0/title",
            read: |c| flat(c.browse(&Query { q: " lamp ".into(), ..Query::default() }.page(None, None).unwrap())) },
        Case { name: "counts", path: "/mods/facets?q=lamp".into(), body: json("facets.json"), needed: "/categories/0/count",
            read: |c| flat(c.browse_counts(&Query { q: "lamp".into(), ..Query::default() }.counts(None).unwrap())) },
        Case { name: "project", path: "/projects/steady-lanterns".into(), body: json("project.json"), needed: "/licence/name",
            read: |c| flat(c.browse_project("steady-lanterns")) },
        Case { name: "versions", path: format!("/projects/{PROJECT}/versions?limit=20"), body: json("versions.json"), needed: "/versions/0/compat",
            read: |c| flat(c.browse_versions(PROJECT, None)) },
        Case { name: "version", path: format!("/mod-versions/{RECORD}"), body: json("mod-version.json"), needed: "/changelog",
            read: |c| flat(c.browse_version(RECORD)) },
        Case { name: "packs", path: "/search?q=cosy".into(), body: json!({"packs": [pack()], "page": 1, "more": true}), needed: "/packs/0/mods",
            read: |c| flat(c.browse_packs(&PackQuery { q: "cosy".into(), ..PackQuery::default() }.page(None).unwrap())) },
        Case { name: "pack", path: "/packs/cosy".into(), body: json!({"pack": pack(), "latest": pack_version()}), needed: "/pack/title",
            read: |c| flat(c.browse_pack("cosy")) },
        Case { name: "pack versions", path: "/packs/cosy/versions".into(), body: json!({"versions": [pack_version()]}), needed: "/versions/0/status",
            read: |c| flat(c.browse_pack_versions("cosy")) },
    ]
}

impl Case {
    fn put(&self, b: &Bench, a: Answer) {
        for base in [NEXUS, FROSTDEV] {
            b.site.put(&format!("{base}{}", self.path), a.clone());
        }
    }

    fn good(&self) -> Answer {
        with_header(200, "ETag", "\"one\"", self.body.to_string())
    }
}

fn bench(tag: &str) -> Bench {
    let b = Bench::new(&format!("browse-{tag}"));
    b.open_site();
    b
}

/// The object at `at` with this field added, at its front door and in its first entry.
fn with_news(mut v: Value) -> Value {
    fn add(v: &mut Value) {
        match v {
            Value::Object(o) => {
                o.values_mut().for_each(add);
                if !o.contains_key("discord") && !o.contains_key("source") {
                    o.insert("aFieldOfLater".into(), json!({"x": [null]}));
                }
            }
            Value::Array(a) => a.iter_mut().for_each(add),
            _ => {}
        }
    }
    add(&mut v);
    v
}

fn without(mut v: Value, at: &str) -> Value {
    let (parent, field) = at.rsplit_once('/').unwrap();
    assert!(v.pointer_mut(parent).unwrap().as_object_mut().unwrap().remove(field).is_some(), "{at}");
    v
}

#[test]
fn every_read_takes_a_good_answer_with_news_in_it_and_no_other() {
    for c in cases() {
        let b = bench("good");
        c.put(&b, c.good());
        let (good, as_of, trouble) = (c.read)(&b.client()).unwrap_or_else(|t| panic!("{}: {t:?}", c.name));
        assert_eq!((as_of, trouble), (None, None), "{}", c.name);

        let b = bench("news");
        c.put(&b, ok(with_news(c.body.clone()).to_string()));
        assert_eq!((c.read)(&b.client()).unwrap().0, good, "{}: fields Kiln does not know", c.name);

        let bad = [
            ("cut off", ok(&c.body.to_string().as_bytes()[..60])),
            ("no JSON", ok("<html>sign in</html>")),
            ("a list", ok("[]")),
            ("a field missing", ok(without(c.body.clone(), c.needed).to_string())),
            ("too big", ok(vec![b' '; 1024 * 1024 + 1])),
            ("another status", status(302)),
        ];
        for (tag, answer) in bad {
            let b = bench("bad");
            c.put(&b, answer);
            let t = (c.read)(&b.client()).unwrap_err();
            assert_eq!(t.why, "bad-answer", "{}: {tag}", c.name);
            assert!(!b.cache("browse").exists() || std::fs::read_dir(b.cache("browse")).unwrap().next().is_none(), "{}: {tag} was kept", c.name);
        }
    }
}

#[test]
fn every_read_says_why_the_site_gave_nothing() {
    let wait = with_header(429, "Retry-After", "90", "{}");
    let all: [(&str, Answer, &str); 8] = [
        ("401", status(401), "closed"), ("403", status(403), "closed"), ("404", status(404), "not-found"), ("410", status(410), "gone"),
        ("429", wait, "wait"), ("500", status(500), "server"), ("slow", Answer::Slow, "offline"),
        ("broke off", Answer::Cut { body: b"{\"mods\":[".to_vec(), after: 5 }, "offline"),
    ];
    for c in cases() {
        for (tag, answer, why) in &all {
            let b = bench("fails");
            c.put(&b, answer.clone());
            let t = (c.read)(&b.client()).unwrap_err();
            assert_eq!(t.why, *why, "{}: {tag}", c.name);
            assert_eq!(t.retry_after.is_some(), *why == "wait", "{}: {tag}", c.name);
            if *why == "wait" {
                assert!((85..=90).contains(&t.retry_after.unwrap()), "{t:?}");
            }
        }
        let b = bench("closed");
        for base in [NEXUS, FROSTDEV] {
            b.site.put(&format!("{base}/"), status(403));
        }
        assert_eq!((c.read)(&b.client()).unwrap_err().why, "closed", "{}", c.name);
        assert!(b.site.urls().iter().all(|u| u.ends_with("/api/v1/")), "a closed site is asked nothing else");
    }
}

/// Without a connection the last answer to exactly that question is shown with its age; the site's own "no" is not.
#[test]
fn an_older_answer_has_its_age_and_a_no_beats_it() {
    for c in cases() {
        let b = bench("older");
        c.put(&b, c.good());
        let (good, ..) = (c.read)(&b.client()).unwrap();
        let url = format!("{NEXUS}{}", c.path);
        // the same page a moment later: no request
        assert_eq!((c.read)(&b.client()).unwrap().0, good);
        assert_eq!(b.site.asked(&url), 1, "{}", c.name);

        // later it asks whether that is still so
        b.advance(6 * MINUTE);
        c.put(&b, status(304));
        assert_eq!((c.read)(&b.client()).unwrap(), (good.clone(), None, None), "{}", c.name);
        let asked = b.site.seen().into_iter().rfind(|s| s.url == url).unwrap();
        assert_eq!(asked.header("If-None-Match"), Some("\"one\""), "{}", c.name);

        // out of reach, and two ways to answer badly
        b.advance(6 * MINUTE);
        for (answer, why) in [(status(500), "server"), (ok("no"), "bad-answer"), (Answer::Slow, "offline")] {
            c.put(&b, answer);
            let (data, as_of, trouble) = (c.read)(&b.client()).unwrap();
            assert_eq!((data, as_of.as_deref(), trouble.unwrap().why), (good.clone(), Some("2026-12-19T12:06:00Z"), why), "{}", c.name);
        }

        c.put(&b, status(404));
        assert_eq!((c.read)(&b.client()).unwrap_err().why, "not-found", "{}", c.name);
        c.put(&b, Answer::Down);
        assert_eq!((c.read)(&b.client()).unwrap_err().why, "offline", "{}: what the site took down does not come back", c.name);
    }
}

#[test]
fn a_question_has_its_words_and_nothing_of_the_player() {
    let q: Query = serde_json::from_value(json!({"q": "Lanterns  & \u{fc}ber?", "kind": ["xhl", "kiln", "kiln"], "side": "client", "category": ["qol"],
        "build": "client-21469873", "works": true, "stale": true, "hideAdult": true, "sort": "updated"})).unwrap();
    let kiln = Works { kiln: "0.2.0-dev.33.26".into(), api: "0.2.70".into() };
    let asked = q.page(Some(kiln.clone()), None).unwrap();
    assert_eq!(asked.key(), "/mods?q=Lanterns%20%26%20%C3%BCber%3F&kind=kiln%2Cxhl&category=qol&side=client&build=client-21469873&api=0.2.70&compat=all&adult=hide&sort=updated&limit=20");
    assert_eq!(q.counts(Some(kiln.clone())).unwrap().key(), "/mods/facets?q=Lanterns%20%26%20%C3%BCber%3F&kind=kiln%2Cxhl&category=qol&side=client&build=client-21469873&api=0.2.70&compat=all&adult=hide");
    // a Kiln nobody can tell: the list of every mod, and it says so
    for unknown in [None, Some(Works { kiln: "mine".into(), api: "mine".into() })] {
        let asked = q.page(unknown, None).unwrap();
        assert!(!asked.key().contains("api=") && asked.kiln().is_none(), "{}", asked.key());
    }
    let b = bench("words");
    b.site.put(&format!("{NEXUS}{}", asked.key()), ok(fixture("search.json")));
    assert_eq!(b.client().browse(&asked).unwrap().data.works, Some(kiln));
    for s in b.site.seen() {
        let mut names: Vec<String> = s.headers.iter().map(|(n, _)| n.to_ascii_lowercase()).collect();
        names.sort();
        assert_eq!(names, ["accept", "user-agent"], "{}", s.url);
        assert_eq!(s.body_len, 0);
    }

    let wrong = [json!({"kind": ["a&b=c"]}), json!({"category": ["../me"]}), json!({"side": "both"}), json!({"sort": "random"}), json!({"build": "x y"}),
        json!({"kind": ["a", "b", "c", "d", "e", "f", "g", "h", "i"]})];
    for w in wrong {
        assert!(serde_json::from_value::<Query>(w.clone()).unwrap().page(None, None).is_err(), "{w}");
    }
    assert!(PackQuery { size: Some("all".into()), ..PackQuery::default() }.page(None).is_err());
    let size = PackQuery { size: Some("30+".into()), server: true, tags: vec!["1-player".into()], ..PackQuery::default() };
    assert_eq!(size.page(Some("3")).unwrap().key(), "/search?tags=1-player&server=1&mods=30%2B&page=3");
}

/// The next page is of the same question, also when the target's Kiln changed since.
#[test]
fn pages_follow_each_other_and_an_old_page_link_says_so() {
    let b = bench("pages");
    let q = Query { works: true, ..Query::default() };
    let kiln = Works { kiln: "0.2.0-dev.33.26".into(), api: "0.2.70".into() };
    let first = q.page(Some(kiln.clone()), None).unwrap();
    b.site.put(&format!("{NEXUS}{}", first.key()), ok(fixture("search.json")));
    let one: CardPage = b.client().browse(&first).unwrap().data;
    assert_eq!(one.mods.len(), 12);
    let next = one.next.unwrap();
    let second = q.page(Some(Works { kiln: "1.0.0".into(), api: "1.0.0".into() }), Some(&next)).unwrap();
    let theirs = json("search.json")["next"].as_str().unwrap().to_string();
    assert_eq!(second.key(), format!("/mods?api=0.2.70&limit=20&cursor={theirs}"));
    let url = format!("{NEXUS}{}", second.key());
    b.site.put(&url, ok(fixture("search-page2.json")));
    let two = b.client().browse(&second).unwrap().data;
    assert_eq!((two.mods.len(), two.next, two.works), (5, None, Some(kiln)));

    b.advance(2 * MINUTE);
    let old = Answer::Respond { status: 400, headers: vec![], body: json!({"error": "bad-cursor", "message": "x"}).to_string().into_bytes() };
    b.site.put(&url, old);
    assert_eq!(b.client().browse(&second).unwrap_err().why, "bad-cursor");
    let other = Answer::Respond { status: 400, headers: vec![], body: json!({"error": "bad-request", "message": "x"}).to_string().into_bytes() };
    b.site.put(&url, other);
    assert_eq!(b.client().browse(&second).unwrap_err().why, "bad-answer");

    for c in ["", "x", "||", "a|b|c", &format!("||{}", "c".repeat(2049))] {
        assert!(q.page(None, Some(c)).is_err(), "{}", c.len());
    }
    for c in ["1", "51", "x", "-2"] {
        assert!(PackQuery::default().page(Some(c)).is_err(), "{c}");
    }
    assert_eq!(b.client().browse_versions(PROJECT, Some("")).unwrap_err().why, "bad-cursor");
}

#[test]
fn an_empty_list_is_an_answer() {
    let b = bench("empty");
    let asked = Query::default().page(None, None).unwrap();
    b.site.put(&format!("{NEXUS}{}", asked.key()), ok(fixture("search-empty.json")));
    let got = b.client().browse(&asked).unwrap().data;
    assert!(got.mods.is_empty() && got.next.is_none());
}

/// A page loads pictures from the site's file host alone, by a hash; a link opens in the browser and is https.
#[test]
fn pictures_and_links_from_elsewhere_are_left_out() {
    let b = bench("pictures");
    let hash = "a".repeat(64);
    let mut p = json("project.json");
    p["icon"] = "https://example.org/x.png".into();
    p["cover"] = json!({"thumb": format!("http://cdn.frostdev.io/im/{hash}"), "width": 1, "height": 1});
    p["banner"] = json!({"url": format!("https://cdn.frostdev.io/f/{hash}"), "width": 1, "height": 1});
    p["images"] = json!([{"id": "a", "url": format!("https://cdn.frostdev.io/im/{hash}"), "thumb": format!("https://cdn.frostdev.io/im/{hash}?x"), "width": 1, "height": 1},
        {"id": "b", "url": format!("https://cdn.frostdev.io/im/{hash}"), "thumb": format!("https://cdn.frostdev.io/im/{hash}"), "width": 1, "height": 1}]);
    p["links"] = json!({"source": "https://example.org/a#b", "issues": "javascript:alert(1)", "wiki": "http://example.org", "discord": "https://me@example.org",
        "donate": null, "homepage": "https://example.org/\u{202e}", "later": "https://example.org"});
    p["title"] = "A\n\u{202e}title".into();
    b.site.put(&format!("{NEXUS}/projects/{PROJECT}"), ok(p.to_string()));
    let page = b.client().browse_project(PROJECT).unwrap().data;
    assert!(page.card.icon.is_none() && page.card.cover.is_none() && page.banner.is_none());
    assert_eq!(page.images.iter().map(|i| i.id.as_str()).collect::<Vec<_>>(), ["b"]);
    assert_eq!(page.links.keys().collect::<Vec<_>>(), ["source"]);
    assert!(!page.card.title.contains(['\n', '\u{202e}']), "{:?}", page.card.title);
    assert_eq!(page.page, "https://kiln.nexus/mods/steady-lanterns");
}

/// An add-on's page names its main mod, and that one's page its add-ons. What of them cannot be read is not there; the
/// page is.
#[test]
fn a_page_has_its_add_ons_and_its_main_mod_as_far_as_they_can_be_read() {
    let read = |p: &Value| {
        let b = bench("add-ons");
        let slug = p["slug"].as_str().unwrap();
        b.site.put(&format!("{NEXUS}/projects/{slug}"), ok(p.to_string()));
        b.client().browse_project(slug).unwrap_or_else(|t| panic!("{t:?}")).data
    };
    let (main, addon) = (json("project-addons.json"), json("project-addon.json"));
    let page = read(&addon);
    let of = page.card.addon_of.clone().unwrap();
    assert_eq!((of.id.as_str(), of.slug.as_str(), of.title.as_str(), of.icon.is_some()), (main["id"].as_str().unwrap(), "wildfold", "Wildfold", true));
    assert!(page.addons.is_empty());

    let page = read(&main);
    assert_eq!((page.card.addon_of.clone(), page.addons.len()), (None, 1));
    let shown = serde_json::to_value(&page.addons[0]).unwrap();
    for field in ["id", "slug", "title", "icon", "summary", "adult", "team", "version"] {
        assert_eq!(shown[field], main["addons"][0][field], "{field}");
    }
    assert_eq!(shown["owner"], json!({"id": "10000000000000003", "name": "Mossgate"}));

    // a site that does not know of add-ons yet
    let old = read(&without(without(main.clone(), "/addons"), "/addonOf"));
    assert_eq!((old.card.addon_of, old.addons), (None, Vec::new()));

    // a team's, with nothing known of its size and mod API; a picture from elsewhere is none, and a title is one line
    let mut p = main.clone();
    let one = &mut p["addons"][0];
    (one["owner"], one["team"]) = (Value::Null, json!({"slug": "wilds", "name": "The Wilds", "icon": null}));
    (one["version"]["size"], one["version"]["api"]) = (Value::Null, Value::Null);
    (one["icon"], one["title"]) = ("https://example.org/x.png".into(), "Saddles\n\u{202e}!".into());
    let page = read(&p);
    let one = &page.addons[0];
    assert_eq!((one.team.as_ref().map(|t| t.name.as_str()), one.version.size, one.version.api.as_deref(), one.about.icon.as_deref()), (Some("The Wilds"), None, None, None));
    assert!(one.owner.is_none() && !one.about.title.contains(['\n', '\u{202e}']), "{:?}", one.about.title);

    // what is no add-on is left out, the others stay; no more than the site may send
    let good = main["addons"][0].clone();
    let with = |field: &str, v: Value| { let mut x = good.clone(); x[field] = v; x };
    let mut p = main.clone();
    p["addonOf"] = json!({"id": "../me", "slug": "wildfold", "title": "Wildfold", "icon": null});
    p["addons"] = json!([with("slug", "../me".into()), with("version", Value::Null), with("version", json!({"id": "mv_short", "version": "1", "channel": "release", "side": "both"})),
        with("adult", "no".into()), 7, good]);
    let page = read(&p);
    assert_eq!((page.card.addon_of, page.addons.len()), (None, 1));
    p["addons"] = Value::Array(vec![good; 60]);
    assert_eq!(read(&p).addons.len(), 50);
    p["addons"] = json!({"later": true});
    assert!(read(&p).addons.is_empty());
}

#[test]
fn cleaned_clips_keep_the_still_and_only_the_catalog_video_host() {
    let b = bench("clips");
    let mut p = json("project.json");
    let url = format!("https://cdn.frostdev.io/im/{}", "a".repeat(64));
    let movie = format!("https://cdn.frostdev.io/im/{}", "b".repeat(64));
    let items = [&movie, &format!("{movie}?x"), &movie.replace("/im/", "/i/"), &movie.replace("cdn.frostdev.io", "other.test"), &movie];
    p["images"] = items.iter().enumerate().map(|(i, src)| json!({
        "id": i.to_string(), "url": url, "thumb": url, "width": 96, "height": 64,
        "video": src, "durationMs": if i == 4 { 15_001 } else { 600 }
    })).collect::<Vec<_>>().into();
    b.site.put(&format!("{NEXUS}/projects/{PROJECT}"), ok(p.to_string()));
    let page = b.client().browse_project(PROJECT).unwrap().data;
    assert_eq!(page.images.len(), 5);
    assert_eq!(page.images[0].video.as_ref(), Some(&movie));
    assert_eq!(serde_json::to_value(&page.images[0]).unwrap()["durationMs"], 600);
    assert!(page.images[1..].iter().all(|x| x.url == url && x.video.is_none() && x.duration_ms.is_none()));
}

#[test]
fn an_answer_about_something_else_is_none() {
    let b = bench("other");
    let other = "mv_aaaaaaaaaaaaaaaaaaaaaaaaaa";
    b.site.put(&format!("{NEXUS}/mod-versions/{other}"), ok(fixture("mod-version.json")));
    b.site.put(&format!("{NEXUS}/projects/other-mod"), ok(fixture("project.json")));
    assert_eq!(b.client().browse_version(other).unwrap_err().why, "bad-answer");
    assert_eq!(b.client().browse_project("other-mod").unwrap_err().why, "bad-answer");
    b.site.forget();
    for id in ["../me", "mv_short", ""] {
        assert_eq!(b.client().browse_version(id).unwrap_err().why, "not-found");
        assert_eq!(b.client().browse_pack(id).unwrap_err().why, "not-found");
        assert_eq!(b.client().browse_project(&format!("{id}/")).unwrap_err().why, "not-found");
    }
    assert!(b.site.urls().is_empty());
}

/// The other host gets no tag of kiln.nexus's, and what each of them said takes the place of what was kept.
#[test]
fn a_kept_answer_of_one_host_is_no_answer_of_the_other() {
    let b = bench("two-hosts");
    let path = format!("/projects/{PROJECT}");
    let (first, second) = (format!("{NEXUS}{path}"), format!("{FROSTDEV}{path}"));
    let page = |title: &str, tag: &str| {
        let mut p = json("project.json");
        p["title"] = title.into();
        with_header(200, "ETag", tag, p.to_string())
    };
    let title = || b.client().browse_project(PROJECT).map(|got| (got.data.card.title, got.as_of)).unwrap();
    let tag_sent = |url: &str| b.site.seen().into_iter().rfind(|s| s.url == url).unwrap().header("If-None-Match").map(str::to_string);
    b.site.put(&first, page("One", "\"n\""));
    b.site.put(&second, page("Two", "\"f\""));
    assert_eq!(title(), ("One".to_string(), None));
    b.advance(2 * MINUTE);
    b.site.set_down("kiln.nexus", true);
    assert_eq!((title(), tag_sent(&second)), (("Two".to_string(), None), None));
    b.advance(2 * MINUTE);
    b.site.put(&second, status(304));
    assert_eq!((title(), tag_sent(&second).as_deref()), (("Two".to_string(), None), Some("\"f\"")));
    b.advance(6 * MINUTE);
    b.site.set_down("kiln.nexus", false);
    b.site.forget();
    assert_eq!((title(), tag_sent(&first)), (("One".to_string(), None), None));
    assert_eq!(b.site.asked(&second), 0);
}

#[test]
fn the_filters_words_come_in_one_go_and_are_as_old_as_the_oldest() {
    let b = bench("lists");
    for (path, name) in [("kinds", "kinds.json"), ("categories", "categories.json"), ("game-builds", "game-builds.json")] {
        b.site.put(&format!("{NEXUS}/{path}"), ok(fixture(name)));
        b.site.put(&format!("{FROSTDEV}/{path}"), status(503));
    }
    let got = b.client().browse_lists().unwrap();
    assert_eq!((got.data.kinds.len(), got.data.categories.len(), got.data.builds.len(), got.as_of), (5, 8, 3, None));
    b.advance(2 * HOUR);
    b.site.put(&format!("{NEXUS}/categories"), status(500));
    let got = b.client().browse_lists().unwrap();
    assert_eq!((got.data.categories.len(), got.as_of.as_deref(), got.trouble.unwrap().why), (8, Some("2026-12-19T12:00:00Z"), "server"));
}

#[test]
fn a_versions_page_lists_its_optional_files() {
    let v: VersionView = serde_json::from_value(json("mod-version-optional.json")).unwrap();
    let files: Vec<_> = v.files.iter().map(|f| (f.role.as_str(), f.title.as_deref(), f.about.is_some(), f.installs)).collect();
    assert_eq!(files, [("primary", None, false, false), ("optional", Some("Wind chimes"), true, true), ("optional", Some("Window patterns"), true, false)]);
}

#[test]
fn what_changed_comes_a_few_versions_at_a_time() {
    let b = bench("changes");
    b.site.put(&format!("{NEXUS}/projects/{PROJECT}/versions?limit=5"), ok(fixture("versions.json")));
    b.site.put(&format!("{NEXUS}/mod-versions/{RECORD}"), ok(fixture("mod-version.json")));
    let got = b.client().browse_changes(PROJECT, None).unwrap().data;
    assert_eq!(got.entries.len(), 4);
    assert!(got.entries[0].changelog.as_ref().unwrap().contains("dive"));
    assert!(got.entries[1].changelog.is_none(), "one that cannot be read costs its own text");
}

#[test]
fn a_site_without_modpacks_is_asked_for_none() {
    let b = Bench::new("browse-no-packs");
    let mut ix = json("index.json");
    ix["features"] = json!(["mods", "feed"]);
    for base in [NEXUS, FROSTDEV] {
        b.site.put(&format!("{base}/"), ok(ix.to_string()));
    }
    assert_eq!(b.client().browse_open(), Ok(false));
    assert_eq!(b.client().browse_packs(&PackQuery::default().page(None).unwrap()).unwrap_err().why, "closed");
    assert!(b.site.urls().iter().all(|u| u.ends_with("/api/v1/")));
    let b = bench("open");
    assert_eq!(b.client().browse_open(), Ok(true));
}

#[test]
fn a_kiln_too_old_for_the_site_is_told_which_it_needs() {
    let b = bench("old-kiln");
    let old = b.client().with_version_for_tests("0.2.0-dev.33.1");
    let t = old.browse_project(PROJECT).unwrap_err();
    assert_eq!((t.why, t.min.as_deref()), ("update-kiln", Some("0.2.0-dev.33.18")));
}

/// What is kept has an end: the oldest answers go first.
#[test]
fn the_kept_answers_stay_within_their_bound() {
    let b = bench("bound");
    let c = b.client();
    for n in 0..310 {
        let asked = Query { q: format!("w{n}"), ..Query::default() }.page(None, None).unwrap();
        b.site.put(&format!("{NEXUS}{}", asked.key()), ok(fixture("search-empty.json")));
        c.browse(&asked).unwrap();
    }
    let kept = std::fs::read_dir(b.cache("browse")).unwrap().count();
    assert!((200..=300).contains(&kept), "{kept}");
}
