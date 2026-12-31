//! A site that publishes, and a PC with a game that has Kiln in it: what the update tests are made of. The site signs
//! its records and its feed with the fixtures' test key.

use super::site::ok;
use super::*;
use crate::crucible::catalog::Want;
use crate::crucible::catalog::feed::shard_of;
use crate::crucible::catalog::updates::{How, SiteNote, Site as Nexus, record_install};
use crate::game::{self, GameInstall, GameKind, PathMode, Platform};
use crate::library::{self, LibraryRef};
use crate::manifest::ModKind;
use crate::profile::{self, ProfileMod};
use crate::task::NoProgress;
use crate::updates::apply::{self, Ctx, Outcome, Plan, Wanted};
use crate::updates::choice::{self, Choice};
use crate::updates::coordinator::{self, CheckOptions};
use crate::updates::{ModUpdateStatus, UpdateProvider};
use crate::crucible::catalog::updates::ledger::Ledger;
use crate::{bundle, install};
use serde_json::{Value, json};
use std::collections::BTreeMap;
use std::io::Write;
use std::path::{Path, PathBuf};

pub const CLOSED: fn(&GameInstall) -> crate::Result<bool> = |_| Ok(false);
pub const RUNNING: fn(&GameInstall) -> crate::Result<bool> = |_| Ok(true);

/// `prj_…` / `mv_…` of a name: the same every time.
pub fn id_of(prefix: &str, name: &str) -> String {
    let hex = crate::hash::sha256_hex(name.as_bytes());
    prefix.chars().chain(hex.chars().take(26).map(|c| (b'a' + c.to_digit(16).unwrap() as u8) as char)).collect()
}

/// A version to publish.
#[derive(Clone, Copy)]
pub struct New<'a> {
    pub project: &'a str,
    pub version: &'a str,
    /// Its Kiln mods, the main one first.
    pub mods: &'a [&'a str],
    pub api: &'a str,
    pub beta: bool,
    /// Published this long before the site's clock.
    pub age: i64,
    /// (mod, the project that carries it). A mod of another kind, without an address of its own: `<kind>/<mod>`; with
    /// a `!` after it the record says that it comes with Kiln.
    pub needs: &'a [(&'a str, Option<&'a str>)],
    /// The versions of one of `needs` it works with; any, when it is not named here.
    pub ranges: &'a [(&'a str, &'a str)],
    /// (mod, the versions of it that this one does not work with)
    pub clashes: &'a [(&'a str, &'a str)],
    /// The catalog's kind word of the last mod; the others are Kiln mods.
    pub kind: &'a str,
    /// The mods with a version of their own: with the same one, their files are the same.
    pub own: &'a [(&'a str, &'a str)],
    /// The site writes the mods' ids in capitals.
    pub capitals: bool,
    pub builds: &'a [&'a str],
    /// One Kiln plugin DLL of this name and no manifest: a file that states no id of its own. (Two names with a `|`: two.)
    pub bare: Option<&'a str>,
    /// The first mod's own manifest says what it needs too.
    pub stated: bool,
    /// The site gives its mod this id, whatever the file says.
    pub listed: Option<&'a str>,
    /// Where the download runs (`both`, `client`, `server`).
    pub side: &'a str,
    /// The versions of Kiln the first mod's own manifest asks for. The record names it like a mod it needs.
    pub kiln: Option<&'a str>,
    /// The record leaves that out (the list never has it).
    pub unsaid: bool,
    /// The file has one more folder, which Kiln cannot use and leaves out.
    pub left_out: bool,
}

impl New<'_> {
    fn range_of(&self, needed: &str) -> &str {
        self.ranges.iter().find(|(m, _)| *m == needed).map_or("*", |(_, range)| range)
    }
}

pub fn new<'a>(project: &'a str, version: &'a str, mods: &'a [&'a str]) -> New<'a> {
    New { project, version, mods, api: ">=0.2.0", beta: false, age: 48 * HOUR, needs: &[], ranges: &[], clashes: &[], kind: "kiln", own: &[], capitals: false, builds: &["any"], bare: None, stated: false, listed: None, side: "both", kiln: None, unsaid: false, left_out: false }
}

/// An optional file of a version.
#[derive(Clone, Copy)]
pub struct Beside<'a> {
    pub title: &'a str,
    /// (mod, its version)
    pub mods: &'a [(&'a str, &'a str)],
    pub side: &'a str,
    pub api: &'a str,
    /// (mod, the versions of it, the project that carries it)
    pub needs: &'a [(&'a str, &'a str, Option<&'a str>)],
    /// The mods that are really in the file.
    pub holds: Option<&'a [&'a str]>,
    /// A download by hand: the record names no mods.
    pub by_hand: bool,
}

pub const fn beside<'a>(title: &'a str, mods: &'a [(&'a str, &'a str)]) -> Beside<'a> {
    Beside { title, mods, side: "both", api: ">=0.2.0", needs: &[], holds: None, by_hand: false }
}

impl Beside<'_> {
    /// Its bytes: the same ones whenever its mods, their versions and what they need are the same.
    pub fn zip(&self) -> Vec<u8> {
        let own: Vec<&str> = self.mods.iter().map(|(m, _)| *m).collect();
        let needs: Vec<(&str, &str)> = self.needs.iter().map(|(m, range, _)| (*m, *range)).collect();
        zip_of(self.holds.unwrap_or(&own), "1.0.0", self.title, self.mods, &needs, self.side, false)
    }

    /// What the record says of it.
    fn listed(&self, sha: &str, size: usize) -> Value {
        let mut file = json!({"role": "optional", "name": format!("{}.zip", self.title), "sha256": sha, "size": size, "key": format!("f/{sha}.zip"),
            "title": self.title, "about": format!("{}, in one line.", self.title)});
        if self.by_hand {
            return file;
        }
        file["mods"] = self.mods.iter().map(|(m, v)| json!({"kind": "kiln", "mod": m, "version": v, "side": self.side, "api": self.api})).collect::<Vec<_>>().into();
        if !self.needs.is_empty() {
            file["deps"] = self.needs.iter().map(|(m, range, p)| json!({"type": "required", "kind": "kiln", "mod": m, "range": range,
                "project": p.map(|p| id_of("prj_", p)), "bundled": *m == "kiln"})).collect::<Vec<_>>().into();
        }
        file
    }
}

/// The zip of a version: one folder per mod, each with its manifest. `own`: the mods with another version; `depends`:
/// what the first one's manifest says it needs, each in the versions it names. `repo`: when set, every mod's manifest
/// names that GitHub repository as its update source.
fn zip_of(mods: &[&str], version: &str, salt: &str, own: &[(&str, &str)], depends: &[(&str, &str)], side: &str, left_out: bool) -> Vec<u8> {
    zip_with_updates(mods, version, salt, own, depends, side, left_out, None)
}

pub fn zip_with_updates(mods: &[&str], version: &str, salt: &str, own: &[(&str, &str)], depends: &[(&str, &str)], side: &str, left_out: bool, repo: Option<&str>) -> Vec<u8> {
    let mut out = std::io::Cursor::new(Vec::new());
    let mut w = zip::ZipWriter::new(&mut out);
    let o = zip::write::SimpleFileOptions::default();
    for (i, id) in mods.iter().enumerate() {
        let version = own.iter().find(|(m, _)| m == id).map_or(version, |(_, v)| v);
        let mut manifest = json!({"id": id, "name": id.to_uppercase(), "version": version, "apiVersion": "0.2", "side": side,
            "entryAssembly": "M.dll", "authors": ["Ember"]});
        if let Some(repo) = repo {
            manifest["updates"] = json!({"provider": "github", "repository": repo});
        }
        if i == 0 && !depends.is_empty() {
            manifest["dependencies"] = depends.iter().map(|(d, range)| (d.to_string(), json!(range))).collect::<serde_json::Map<_, _>>().into();
        }
        let code = format!("{id} {version} {salt} {}", "x".repeat(2048));
        for (name, data) in [("kiln.mod.json", serde_json::to_vec(&manifest).unwrap()), ("M.dll", code.into_bytes())] {
            w.start_file(format!("{id}/{name}"), o).unwrap();
            w.write_all(&data).unwrap();
        }
    }
    if left_out {
        w.start_file("old/kiln.mod.json", o).unwrap();
        w.write_all(b"not a manifest").unwrap();
    }
    w.finish().unwrap();
    out.into_inner()
}

/// A zip with one Kiln plugin DLL and nothing that names it.
fn bare_zip(dll: &str, version: &str) -> Vec<u8> {
    let mut out = std::io::Cursor::new(Vec::new());
    let mut w = zip::ZipWriter::new(&mut out);
    for dll in dll.split('|') {
        w.start_file(dll, zip::write::SimpleFileOptions::default()).unwrap();
        w.write_all(&crate::pe::build_test_dll(&["kiln_plugin_main"], format!("{version} {dll}").as_bytes())).unwrap();
    }
    w.finish().unwrap();
    out.into_inner()
}

#[derive(Default, Clone)]
pub struct Listed {
    /// Empty: the site gives none.
    pub owner: String,
    /// Its author asks modpacks to leave it out.
    pub no_packs: bool,
    pub adult: bool,
    pub ids: Vec<String>,
    /// The mods of its optional files.
    pub opt: Vec<String>,
    /// The catalog's kind word of an id that is not a Kiln mod.
    pub kinds: BTreeMap<String, String>,
    pub release: Option<Value>,
    pub beta: Option<Value>,
    pub versions: Vec<String>,
}

fn put(root: &Path, rel: &str, data: &[u8]) {
    let p = root.join(rel);
    std::fs::create_dir_all(p.parent().unwrap()).unwrap();
    std::fs::write(p, data).unwrap();
}

/// A runtime bundle whose mod API is 0.2.20.
fn runtime(root: &Path) -> PathBuf {
    let s = root.join("stage");
    put(&s, "kiln-runtime.json", br#"{
  "format": 1, "kiln": "0.2.0-dev", "abi": 2, "api": "0.2.20", "dotnet": "10.0.14",
  "components": {
    "core": { "sides": ["server", "client"], "default": true, "description": "proxy, core, host" },
    "sigdb-client": { "sides": ["client"], "default": true, "requires": ["core"] }
  },
  "builds": { "client": [ { "sha256": "ce6fdba63e27744943b695921383a29133285d359e07671f6ca33a47e2147618", "steamBuild": "26404966" } ] },
  "config": ["kiln/kiln.json"]
}"#);
    put(&s, "core/dinput8.dll", &crate::pe::build_test_dll(&["DirectInput8Create", "GetdfDIJoystick", "KilnProxyInfo"], b"KilnProxy/2 0.2.0-dev+a\0"));
    put(&s, "core/kiln/kiln-core.dll", b"core");
    put(&s, "core/kiln/kiln.json", b"{\n  \"policy\": \"verified-only\"\n}\n");
    put(&s, "core/kiln/host/Kiln.Host.dll", b"host");
    put(&s, "sigdb-client/kiln/sigdb/client.json", b"{\"symbols\":{}}");
    bundle::create(&s, &root.join("out"), &bundle::CreateOptions { source_date_epoch: 1_793_793_600, git: "aaaaaaa".into() }).unwrap()
}

pub struct World {
    pub b: Bench,
    pub game: GameInstall,
    pub pid: String,
    pub projects: BTreeMap<String, Listed>,
    pub revoked: Vec<Value>,
    /// The sha256 of each version's file.
    pub files: BTreeMap<String, String>,
    pub split: bool,
    /// The records as they were last published.
    pub records: BTreeMap<String, Value>,
    /// The optional files of the version that is published next, as the record has them.
    beside: Vec<Value>,
    seq: u64,
}

pub fn world(tag: &str) -> World {
    let b = Bench::new(tag);
    // near this PC's clock, as a player's is: the planner measures a check's age by that one. A little behind, so the
    // minutes the tests let pass stay in the past.
    b.clock.store((crate::util::now_unix() - 6 * 3600) * 1000, Ordering::SeqCst);
    b.open_site();
    let root = b.dirs.root.parent().unwrap().to_path_buf();
    let folder = root.join("game");
    put(&folder, "enshrouded.exe", b"MZ");
    let mut game = GameInstall {
        id: "g-site".into(), kind: GameKind::Client, path: folder, exe: "enshrouded.exe".into(), app_id: crate::CLIENT_APP_ID,
        library: None, platform: Platform::Proton, prefix: None, build_id: Some("26404966".into()), exe_sha256: None,
        steam_flavor: None, path_mode: PathMode::Copy, source: "manual".into(),
    };
    let zip = runtime(&root);
    bundle::import(&b.dirs, &zip).unwrap();
    install::install(&b.dirs, &game, &zip, &install::InstallOptions::default(), &mut NoProgress).unwrap();
    game.id = install::read_receipt(&game.path).unwrap().unwrap().install_id;
    game::write_record(&b.dirs, &game, None).unwrap();
    let pid = profile::create(&b.dirs, "Main", None).unwrap().id;
    profile::activate(&b.dirs, &pid, &game).unwrap();
    World { b, game, pid, projects: BTreeMap::new(), revoked: Vec::new(), files: BTreeMap::new(), split: false, records: BTreeMap::new(), beside: Vec::new(), seq: 4000 }
}

impl World {
    /// The site's clock, unix seconds.
    pub fn secs(&self) -> i64 {
        self.b.clock.load(Ordering::SeqCst) / 1000
    }

    /// Signs the list as it is now and serves it; the client asks again, ten minutes have passed.
    pub fn serve(&mut self) {
        self.b.advance(11 * MINUTE);
        self.seq += 1;
        let generated = self.b.clock.load(Ordering::SeqCst);
        // as the site does: a project whose every version was taken back is not in the list
        let gone = |mv: &String| self.revoked.iter().any(|r| r["mv"] == mv.as_str());
        let there = self.projects.iter().filter(|(_, l)| l.versions.is_empty() || !l.versions.iter().all(gone));
        let entries: Vec<(String, Value)> = there.map(|(name, l)| {
            let p = id_of("prj_", name);
            let ids: Vec<Value> = l.ids.iter().map(|m| json!([l.kinds.get(m).map_or("kiln", String::as_str), m])).collect();
            let mut listed = json!({"p": p, "o": l.owner, "ids": ids, "release": l.release, "beta": l.beta});
            if !l.opt.is_empty() {
                listed["opt"] = l.opt.iter().map(|m| json!(["kiln", m])).collect::<Vec<_>>().into();
            }
            if l.no_packs {
                listed["packs"] = "none".into();
            }
            if l.adult {
                listed["adult"] = true.into();
            }
            (p.clone(), listed)
        }).collect();
        let signed = |kind: &str, v: Value| sign(kind, v.to_string().as_bytes()).to_string().into_bytes();
        let head = if self.split {
            let mut shards: BTreeMap<String, (Vec<Value>, Vec<Value>)> = BTreeMap::new();
            for (p, v) in &entries {
                shards.entry(shard_of(p)).or_default().0.push(v.clone());
            }
            for r in &self.revoked {
                shards.entry(shard_of(r["p"].as_str().unwrap())).or_default().1.push(r.clone());
            }
            let mut listed = Vec::new();
            for (n, (projects, revoked)) in shards {
                let bytes = signed("signed-feed", json!({"format": "crucible.feed-shard", "seq": self.seq, "generated": generated,
                    "shard": n, "projects": projects, "revoked": revoked}));
                listed.push(json!({"n": n, "sha256": crate::hash::sha256_hex(&bytes), "size": bytes.len()}));
                self.b.site.put(&shard_url(&n), ok(bytes));
            }
            signed("signed-feed-index", json!({"format": "crucible.feed-index", "seq": self.seq, "generated": generated, "shards": listed}))
        } else {
            let projects: Vec<Value> = entries.into_iter().map(|(_, v)| v).collect();
            signed("signed-feed", json!({"format": "crucible.feed", "seq": self.seq, "generated": generated,
                "projects": projects, "revoked": self.revoked}))
        };
        self.b.site.put(FEED_URL, super::site::with_header(200, "ETag", &format!("\"f{}\"", self.seq), head));
    }

    /// Publishes a version: its file, its record and the list that offers it. -> the version's id.
    pub fn publish(&mut self, v: New) -> String {
        let needs: Vec<(&str, &str)> = v.needs.iter().filter(|_| v.stated).map(|(m, _)| (*m, v.range_of(m))).chain(v.kiln.map(|range| ("kiln", range))).collect();
        let zip = match v.bare {
            Some(dll) => bare_zip(dll, v.version),
            None => zip_of(v.mods, v.version, v.project, v.own, &needs, v.side, v.left_out),
        };
        let sha = crate::hash::sha256_hex(&zip);
        let size = zip.len() as u64;
        self.b.site.put(&format!("https://cdn.frostdev.io/f/{sha}.zip"), ok(zip));
        self.publish_file(v, sha, size)
    }

    /// [`World::publish`] with these optional files.
    pub fn publish_with(&mut self, v: New, files: &[Beside]) -> String {
        self.put_beside(files);
        self.publish(v)
    }

    /// The next version has these optional files.
    pub fn put_beside(&mut self, files: &[Beside]) {
        for f in files {
            let zip = f.zip();
            let sha = crate::hash::sha256_hex(&zip);
            self.beside.push(f.listed(&sha, zip.len()));
            self.b.site.put(&format!("https://cdn.frostdev.io/f/{sha}.zip"), ok(zip));
        }
    }

    fn put_record(&self, mv: &str) {
        self.b.site.put(&record_url(mv), ok(sign("signed-mod-version", self.records[mv].to_string().as_bytes()).to_string().into_bytes()));
    }

    /// What the record says is another thing now, as `rev`; `list`: the list says so too.
    pub fn change_record(&mut self, project: &str, mv: &str, rev: u64, list: bool, change: impl FnOnce(&mut Value)) {
        let record = self.records.get_mut(mv).unwrap();
        change(record);
        record["rev"] = rev.into();
        self.put_record(mv);
        if list {
            self.list_says(project, rev);
        }
    }

    /// The list's `rev` of the version the project offers.
    pub fn list_says(&mut self, project: &str, rev: u64) {
        self.projects.get_mut(project).unwrap().release.as_mut().unwrap()["rev"] = rev.into();
        self.serve();
    }

    pub(super) fn publish_file(&mut self, v: New, sha: String, size: u64) -> String {
        let mv = id_of("mv_", &format!("{} {}", v.project, v.version));
        let project = id_of("prj_", v.project);
        let named = |m: &str| if v.capitals { m.to_uppercase() } else { v.listed.unwrap_or(m).to_string() };
        let own = |m: &str| v.own.iter().find(|(x, _)| *x == m).map_or(v.version, |(_, own)| own);
        let deps: Vec<Value> = v.needs.iter().map(|(m, p)| match p {
            Some(p) => json!({"type": "required", "kind": "kiln", "mod": m, "range": v.range_of(m), "project": id_of("prj_", p)}),
            None if m.contains('/') => {
                let (kind, m) = m.split_once('/').unwrap();
                let mut dep = json!({"type": "required", "kind": kind, "mod": m.trim_end_matches('!'), "range": "*", "project": null});
                if m.ends_with('!') {
                    dep["bundled"] = true.into();
                }
                dep
            }
            None => json!({"type": "required", "kind": "kiln", "mod": m, "range": v.range_of(m), "project": null,
                "name": m.to_uppercase(), "url": format!("https://example.org/{m}")}),
        }).chain(v.kiln.filter(|_| !v.unsaid).map(|range| json!({"type": "required", "kind": "kiln", "mod": "kiln", "range": range, "project": null})))
        .chain(v.clashes.iter().map(|(m, range)| json!({"type": "incompatible", "kind": "kiln", "mod": m, "range": range, "project": null,
            "name": m.to_uppercase(), "url": null}))).collect();
        let at = self.b.clock.load(Ordering::SeqCst);
        let kind = |i: usize| if i + 1 == v.mods.len() { v.kind } else { "kiln" };
        let mut record = json!({"format": "crucible.mod-version", "id": mv, "project": project, "slug": v.project, "kind": kind(0),
            "mod": named(v.mods[0]), "version": v.version, "channel": if v.beta { "beta" } else { "release" },
            "files": [{"role": "primary", "name": format!("{}-{}.zip", v.project, v.version), "sha256": sha, "size": size,
                "key": format!("f/{sha}.zip")}],
            "deps": deps, "api": v.api, "builds": v.builds, "side": v.side, "published": at - v.age});
        if v.mods.len() > 1 {
            record["parts"] = v.mods.iter().enumerate().map(|(i, m)| json!({"kind": kind(i), "mod": named(m), "version": own(m), "side": v.side, "api": v.api}))
                .collect::<Vec<_>>().into();
        }
        let beside = std::mem::take(&mut self.beside);
        record["files"].as_array_mut().unwrap().extend(beside.iter().cloned());
        self.records.insert(mv.clone(), record);
        self.put_record(&mv);
        let mut shas = vec![json!(sha)];
        shas.extend(beside.iter().map(|f| f["sha256"].clone()));
        let entry = json!({"mv": mv, "v": v.version, "api": v.api, "b": v.builds, "sha": shas});
        self.files.insert(mv.clone(), sha);
        let listed = self.projects.entry(v.project.to_string()).or_insert_with(|| Listed { owner: "aaaaaaaaaaaa".into(), ..Listed::default() });
        for (i, m) in v.mods.iter().enumerate() {
            if !listed.ids.iter().any(|x| x.eq_ignore_ascii_case(m)) {
                listed.ids.push(named(m));
                listed.kinds.insert(named(m), kind(i).to_string());
            }
        }
        for m in beside.iter().filter_map(|f| f["mods"].as_array()).flatten().map(|m| m["mod"].as_str().unwrap()) {
            if !listed.opt.iter().any(|x| x == m) {
                listed.opt.push(m.to_string());
            }
        }
        listed.versions.push(mv.clone());
        if v.beta {
            listed.beta = Some(entry);
        } else {
            listed.release = Some(entry);
        }
        self.page(v.project, &v.project.to_uppercase());
        self.version_page(v.project, &mv, "published", at - v.age, v.mods);
        self.serve();
        mv
    }

    fn api(&self, path: &str, body: Value) {
        self.b.site.put(&format!("{NEXUS}{path}"), ok(body.to_string().into_bytes()));
    }

    /// The project's page, as the API answers it.
    pub fn page(&self, project: &str, title: &str) {
        let body = json!({"id": id_of("prj_", project), "slug": project, "title": title, "summary": "", "icon": null,
            "owner": {"name": "Ember"}, "team": null, "adult": false});
        self.api(&format!("/projects/{project}"), body);
    }

    /// The version's page, as the API answers it; `at`: since when it is in `state`, milliseconds.
    pub fn version_page(&self, project: &str, mv: &str, state: &str, at: i64, mods: &[&str]) {
        let parts: Vec<Value> = if mods.len() > 1 {
            mods.iter().map(|m| json!({"kind": "kiln", "mod": m, "name": format!("The {m}"), "version": "", "side": "both"})).collect()
        } else {
            Vec::new()
        };
        let when = crate::util::rfc3339(at / 1000);
        self.api(&format!("/mod-versions/{mv}"), json!({"id": mv, "project": {"id": id_of("prj_", project), "slug": project, "title": project},
            "version": "1.0.0", "channel": "release", "state": state, "stateAt": when, "published": when, "changelog": "Better lamps.",
            "parts": parts, "deps": [], "checks": {"ok": true, "complete": true, "summary": {"passed": 3, "failed": 0, "unknown": 0}, "noCode": false},
            "compat": {"state": "ok"}, "review": {"state": "done", "facts": []}}));
    }

    pub fn take_back(&mut self, project: &str, mv: &str, why: &str) {
        self.revoked.push(json!({"mv": mv, "p": id_of("prj_", project), "why": why}));
        self.serve();
    }

    /// The version may do harm: its file is named too.
    pub fn harmful(&mut self, project: &str, mv: &str) {
        self.revoked.push(json!({"mv": mv, "p": id_of("prj_", project), "why": "quarantined", "sha": [self.files[mv]]}));
        self.serve();
    }

    /// The project offers nothing (on hold).
    pub fn hold(&mut self, project: &str) {
        let l = self.projects.get_mut(project).unwrap();
        (l.release, l.beta) = (None, None);
        self.serve();
    }

    pub fn belongs_to(&mut self, project: &str, owner: &str) {
        self.projects.get_mut(project).unwrap().owner = owner.into();
        self.serve();
    }

    pub fn offline(&self, down: bool) {
        for host in ["cdn.frostdev.io", "frostdev.io", "kiln.nexus"] {
            self.b.site.set_down(host, down);
        }
    }

    fn add_to(&self, pid: &str, r: &LibraryRef) {
        let mut p = profile::get(&self.b.dirs, pid).unwrap();
        let list = p.mods.list_mut(r.kind);
        list.retain(|m| m.id != r.id);
        list.push(ProfileMod { id: r.id.clone(), version: r.version.clone(), hash: r.hash.clone(), enabled: true });
        profile::save(&self.b.dirs, &p).unwrap();
    }

    /// What the install window will do: the file into the Library and the profile, and where it came from written down.
    pub fn install(&self, mv: &str) -> Vec<LibraryRef> {
        let client = self.b.client();
        let record = client.record(&Want { id: mv, project: None, exact: true }).unwrap();
        let file = client.download(&record, 0, &mut NoProgress).unwrap();
        let report = library::import(&self.b.dirs, &[file], &mut NoProgress).unwrap();
        let refs: Vec<LibraryRef> = report.imported.into_iter().chain(report.existing).collect();
        assert_eq!(refs.len(), record.mods().len(), "{refs:?}");
        for r in &refs {
            self.add_to(&self.pid, r);
        }
        let owner = client.last_check().ok().and_then(|f| f.project(&record.project).ok().flatten().and_then(|p| p.o.clone()));
        record_install(&self.b.dirs, &refs, &record, owner.as_deref(), How::Install).unwrap();
        refs
    }

    /// Publishes `zip` as version `v` on the site and returns `(version_id, sha256)`.
    pub fn publish_bytes(&mut self, v: New, zip: Vec<u8>) -> (String, String) {
        let sha = crate::hash::sha256_hex(&zip);
        let size = zip.len() as u64;
        self.b.site.put(&format!("https://cdn.frostdev.io/f/{sha}.zip"), ok(zip));
        (self.publish_file(v, sha.clone(), size), sha)
    }

    /// Imports raw archive bytes into the Library and adds every mod in it to the active profile.
    pub fn import_bytes(&self, name: &str, zip: &[u8]) -> Vec<LibraryRef> {
        let path = self.b.dirs.root.parent().unwrap().join(format!("{name}.zip"));
        std::fs::write(&path, zip).unwrap();
        let report = library::import(&self.b.dirs, &[path], &mut NoProgress).unwrap();
        let refs: Vec<LibraryRef> = report.imported.into_iter().chain(report.existing).collect();
        for r in &refs {
            self.add_to(&self.pid, r);
        }
        refs
    }

    /// A file the player brought themselves: into the Library and the profile, with nothing about the site.
    pub fn from_file(&self, mods: &[&str], version: &str, salt: &str) -> Vec<LibraryRef> {
        self.from_file_that_needs(mods, version, salt, &[])
    }

    /// `depends`: what the first mod says it needs.
    pub fn from_file_that_needs(&self, mods: &[&str], version: &str, salt: &str, depends: &[&str]) -> Vec<LibraryRef> {
        let path = self.b.dirs.root.parent().unwrap().join(format!("file-{}-{version}-{salt}.zip", mods[0]));
        std::fs::write(&path, zip_of(mods, version, salt, &[], &depends.iter().map(|d| (*d, "*")).collect::<Vec<_>>(), "both", false)).unwrap();
        let report = library::import(&self.b.dirs, &[path], &mut NoProgress).unwrap();
        let refs: Vec<LibraryRef> = report.imported.into_iter().chain(report.existing).collect();
        for r in &refs {
            self.add_to(&self.pid, r);
        }
        refs
    }

    /// A second profile with the same mods.
    pub fn second_profile(&self) -> String {
        let other = profile::create(&self.b.dirs, "Other", None).unwrap().id;
        for kind in ModKind::ALL {
            for m in profile::get(&self.b.dirs, &self.pid).unwrap().mods.list(kind).clone() {
                self.add_to(&other, &LibraryRef { kind, id: m.id, version: m.version, hash: m.hash });
            }
        }
        other
    }

    /// `id version`, ` off` for a mod switched off.
    pub fn mods_of(&self, pid: &str) -> Vec<String> {
        let mut v: Vec<String> = profile::get(&self.b.dirs, pid).unwrap().mods.kiln.iter()
            .map(|m| format!("{} {}{}", m.id, m.version, if m.enabled { "" } else { " off" })).collect();
        v.sort();
        v
    }

    pub fn mods(&self) -> Vec<String> {
        self.mods_of(&self.pid)
    }

    pub fn switch_off(&self, id: &str) {
        let mut p = profile::get(&self.b.dirs, &self.pid).unwrap();
        p.mods.kiln.iter_mut().find(|m| m.id == id).unwrap().enabled = false;
        profile::save(&self.b.dirs, &p).unwrap();
    }

    pub fn take_out(&self, id: &str) {
        let mut p = profile::get(&self.b.dirs, &self.pid).unwrap();
        p.mods.kiln.retain(|m| m.id != id);
        profile::save(&self.b.dirs, &p).unwrap();
    }

    /// The questions, as the mods' names and whether the file is the site's.
    pub fn questions(&self) -> Vec<(String, bool)> {
        let mut out: Vec<(String, bool)> = self.site().questions().into_iter()
            .map(|mut q| { q.names.sort(); (q.names.join(" "), q.question.file.is_some()) }).collect();
        out.sort();
        out
    }

    /// The player's answer. -> false: nothing was asked.
    pub fn answer(&self, id: &str, yes: bool) -> bool {
        Ledger::change(&self.b.dirs, |l| l.answer(ModKind::Kiln, id, yes)).unwrap()
    }

    pub fn site(&self) -> Nexus<'_> {
        Nexus::new(self.b.client())
    }

    fn check_with(&self, offline: bool) -> Vec<ModUpdateStatus> {
        let site = self.site();
        let providers: [&dyn UpdateProvider; 1] = [&site];
        let opts = CheckOptions { offline, refresh: true, automatic: false, now: self.secs(), api_version: "0.2.20".into() };
        coordinator::check(&self.b.dirs, &providers, &opts, &mut NoProgress).unwrap().mods
    }

    pub fn check(&self) -> Vec<ModUpdateStatus> {
        self.check_with(false)
    }

    /// The check of a Library page opened without a request.
    pub fn check_offline(&self) -> Vec<ModUpdateStatus> {
        self.check_with(true)
    }

    /// The status of this mod: a check speaks of the Library's newest version, whatever the profile has.
    pub fn status_in(&self, statuses: &[ModUpdateStatus], id: &str) -> ModUpdateStatus {
        statuses.iter().find(|s| s.library_ref.id == id).unwrap_or_else(|| panic!("no status for {id}: {statuses:?}")).clone()
    }

    /// Automatic updates on, and this mod set to Automatic.
    pub fn automatic(&self, id: &str) {
        choice::set_automatic(&self.b.dirs, true).unwrap();
        // the test's mods run on server and client
        choice::set_shared_too(&self.b.dirs, true).unwrap();
        choice::set_mod(&self.b.dirs, ModKind::Kiln, id, Choice::Automatic).unwrap();
    }

    pub fn status(&self, id: &str) -> ModUpdateStatus {
        self.status_in(&self.check(), id)
    }

    pub fn with_ctx<T>(&self, running: bool, f: impl FnOnce(&Ctx, &Nexus) -> T) -> T {
        self.with_site(self.site(), running, f)
    }

    pub fn with_site<T>(&self, site: Nexus, running: bool, f: impl FnOnce(&Ctx, &Nexus) -> T) -> T {
        let running: &dyn Fn(&GameInstall) -> crate::Result<bool> = if running { &RUNNING } else { &CLOSED };
        let ctx = Ctx { dirs: &self.b.dirs, game: Some(&self.game), github: &*self.b.site, nexus: None, crucible: None, running, site: Some(&site) };
        f(&ctx, &site)
    }

    pub fn wanted(&self, ids: &[&str]) -> Vec<Wanted> {
        let statuses = self.check();
        ids.iter().map(|id| Wanted { status: self.status_in(&statuses, id), confirmed: false }).collect()
    }

    pub fn plan_for(&self, pid: &str, ids: &[&str]) -> Plan {
        let wanted = self.wanted(ids);
        self.with_ctx(false, |ctx, _| apply::plan(ctx, pid, &wanted, &mut NoProgress).unwrap())
    }

    pub fn plan(&self, ids: &[&str]) -> Plan {
        self.plan_for(&self.pid, ids)
    }

    pub fn update(&self, plan: &Plan) -> Vec<Outcome> {
        self.with_ctx(false, |ctx, _| apply::update(ctx, plan, None, &mut NoProgress).unwrap())
    }

    /// The plan's download, with a game of the profile running: it waits.
    pub fn update_later(&self, plan: &Plan) {
        let done = self.with_ctx(true, |ctx, _| apply::update(ctx, plan, None, &mut NoProgress).unwrap());
        assert!(done.iter().all(|o| matches!(o, Outcome::Waiting(_))), "{done:?}");
    }

    /// The game was closed.
    pub fn apply_queued(&self) -> Vec<Outcome> {
        self.with_ctx(false, |ctx, _| apply::apply_queued(ctx, None).unwrap())
    }

    /// What the rows of a profile offer, and why the others do not.
    pub fn offers_in(&self, pid: &str) -> apply::Offers {
        let statuses = self.check();
        self.with_ctx(false, |ctx, _| apply::offers(ctx, pid, &statuses).unwrap())
    }

    pub fn undo(&self, history: u64) {
        crate::updates::before::undo(&self.b.dirs, Some(&self.game), &CLOSED, history, &[]).unwrap();
    }

    /// What the list says after a check.
    pub fn notes_now(&self) -> Vec<SiteNote> {
        self.check();
        self.notes()
    }

    pub fn notes(&self) -> Vec<SiteNote> {
        self.site().notes(&self.pid).unwrap()
    }
}

/// The history entry of the one group that went in.
pub fn updated(outcomes: &[Outcome]) -> u64 {
    match outcomes {
        [Outcome::Updated(s)] => s.history,
        o => panic!("not one update: {o:?}"),
    }
}
