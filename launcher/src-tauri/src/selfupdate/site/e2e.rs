//! The launcher's mod catalog against the real kiln.nexus service on this machine: `launcher/scripts/site-e2e.mjs`
//! starts it and runs each test here in its own process with an empty data folder. The tests call the commands the
//! windows call; where a command needs a window handle, the function its task runs. The game and the server are folders
//! with stand-in files: nothing is started. `note ...` lines are what the run shows.

use super::{Connections, LATER_MS};
use crate::{browse, mod_install, mod_updates};
use kiln_launcher_lib::commands::updates;
use kiln_manage::bundle;
use kiln_manage::game::{self, GameInstall, GameKind, PathMode, Platform};
use kiln_manage::install;
use kiln_manage::library::LibraryRef;
use kiln_manage::paths::DataDirs;
use kiln_manage::profile::{self, ProfileMod};
use kiln_manage::server::instance::{self, InstanceKind, ServerInstance, ServerRunner};
use kiln_manage::task::NoProgress;
use kiln_mod_updates::apply::Plan;
use serde_json::{json, Value};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::Ordering;
use std::time::Duration;

const MINUTE: i64 = 60 * 1000;
const HOUR: i64 = 60 * MINUTE;

// ---- the site (the script's control server) ---------------------------------------------------------------------------

fn try_ctl(action: &str, body: Value) -> Result<Value, String> {
    let at = std::env::var("KILN_E2E_CONTROL").expect("run by launcher/scripts/site-e2e.mjs");
    let body = body.to_string();
    let mut c = std::net::TcpStream::connect(&at).expect("control server");
    c.set_read_timeout(Some(Duration::from_secs(if action == "page" { 300 } else { 90 }))).unwrap();
    // HTTP/1.0: the answer comes whole and the connection closes
    write!(c, "POST /{action} HTTP/1.0\r\nContent-Length: {}\r\n\r\n{body}", body.len()).unwrap();
    let mut answer = String::new();
    c.read_to_string(&mut answer).expect("control answer");
    let (head, text) = answer.split_once("\r\n\r\n").expect("an HTTP answer");
    let value: Value = serde_json::from_str(text).unwrap_or(Value::Null);
    if head.split_whitespace().nth(1) == Some("200") { Ok(value) } else { Err(value["error"].as_str().unwrap_or(text).to_string()) }
}

fn ctl(action: &str, body: Value) -> Value {
    try_ctl(action, body).unwrap_or_else(|e| panic!("{action}: {e}"))
}

#[derive(Debug, Clone)]
struct Published {
    mv: String,
    sha: String,
    /// The same bytes on this machine.
    file: PathBuf,
}

fn publish_spec(spec: Value) -> Published {
    published(ctl("publish", spec))
}
fn published(v: Value) -> Published {
    let text = |k: &str| v[k].as_str().unwrap_or_default().to_string();
    Published { mv: text("version"), sha: text("sha256"), file: PathBuf::from(text("file")) }
}

/// One Kiln mod `id` in the project `id`.
fn publish(id: &str, version: &str) -> Published {
    publish_spec(json!({ "slug": id, "version": version, "mods": [{ "id": id }] }))
}

/// What the launcher asked the site since `since`, and where the next look starts.
fn requests(since: u64) -> (Vec<Value>, u64) {
    let v = ctl("requests", json!({ "since": since }));
    (v["requests"].as_array().cloned().unwrap_or_default(), v["next"].as_u64().unwrap_or(0))
}
fn mark() -> u64 {
    requests(u64::MAX / 2).1
}
fn counted(since: u64) -> Vec<String> {
    requests(since).0.iter().filter(|r| r["method"] == "POST" && r["path"].as_str().is_some_and(|p| p.ends_with("/installed")))
        .map(|r| r["path"].as_str().unwrap().to_string()).collect()
}
/// The count is sent by a thread of its own.
fn wait_counted(since: u64, n: usize) -> Vec<String> {
    for _ in 0..40 {
        if counted(since).len() >= n { break; }
        std::thread::sleep(Duration::from_millis(100));
    }
    std::thread::sleep(Duration::from_millis(400));
    counted(since)
}

/// Time passes for what the launcher remembers of its requests to the site, which is all dated anew: the list is read
/// at most every ten minutes, and a wait the site asked for runs out. (Moving the site client's clock instead would put
/// its checks in the future of the rest of the launcher, which then says "couldn't check".)
fn later(ms: i64) {
    let kept = kiln_manage::updates::root_of(&kiln_launcher_lib::state::dirs().expect("data folder")).join("crucible");
    age(&kept.join("feed-state.json"), ms, &["checked", "asked"]);
    age(&kept.join("state.json"), ms, &["until", "fetched"]);
}
fn age(file: &Path, ms: i64, fields: &[&str]) {
    let Ok(bytes) = std::fs::read(file) else { return };
    let mut kept: Value = serde_json::from_slice(&bytes).unwrap();
    older(&mut kept, ms, fields);
    std::fs::write(file, serde_json::to_vec(&kept).unwrap()).unwrap();
}
fn older(v: &mut Value, ms: i64, fields: &[&str]) {
    match v {
        Value::Object(o) => o.iter_mut().for_each(|(name, v)| match v.as_i64() {
            Some(at) if at > 0 && fields.contains(&name.as_str()) => *v = (at - ms).max(1).into(),
            _ => older(v, ms, fields),
        }),
        Value::Array(a) => a.iter_mut().for_each(|v| older(v, ms, fields)),
        _ => {}
    }
}
/// The site client's clock ahead of the PC's: the only way to a list that is too old, as its own date is signed.
fn clock_ahead(ms: i64) {
    LATER_MS.fetch_add(ms, Ordering::SeqCst);
}
fn now() -> i64 {
    kiln_manage::util::now_unix()
}

fn note(text: impl std::fmt::Display) {
    eprintln!("note {text}");
}
fn wait<T>(f: impl std::future::Future<Output = T>) -> T {
    tauri::async_runtime::block_on(f)
}

// ---- this PC ------------------------------------------------------------------------------------------------------------

struct Home {
    d: DataDirs,
    game: GameInstall,
    pid: String,
}

fn put(root: &Path, rel: &str, data: &[u8]) {
    let p = root.join(rel);
    std::fs::create_dir_all(p.parent().unwrap()).unwrap();
    std::fs::write(p, data).unwrap();
}

/// A Kiln with this launcher's own mod API (a plain DLL mod asks for exactly that).
fn runtime(root: &Path) -> PathBuf {
    let s = root.join("stage");
    let about = r#"{
  "format": 1, "kiln": "1.0.0", "abi": 2, "api": "API", "dotnet": "10.0.14",
  "components": {
    "core": { "sides": ["server", "client"], "default": true, "description": "proxy, core, host" },
    "sigdb-client": { "sides": ["client"], "default": true, "requires": ["core"] }
  },
  "builds": { "client": [ { "sha256": "ce6fdba63e27744943b695921383a29133285d359e07671f6ca33a47e2147618", "steamBuild": "26404966" } ] },
  "config": ["kiln/kiln.json"]
}"#.replace("\"API\"", &format!("\"{}\"", kiln_manage::profile::KILN_API));
    put(&s, "kiln-runtime.json", about.as_bytes());
    put(&s, "core/dinput8.dll", &kiln_manage::pe::build_test_dll(&["DirectInput8Create", "GetdfDIJoystick", "KilnProxyInfo"], b"KilnProxy/2 1.0.0+a\0"));
    put(&s, "core/kiln/kiln-core.dll", b"core");
    put(&s, "core/kiln/kiln.json", b"{\n  \"policy\": \"verified-only\"\n}\n");
    put(&s, "core/kiln/host/Kiln.Host.dll", b"host");
    put(&s, "sigdb-client/kiln/sigdb/client.json", b"{\"symbols\":{}}");
    bundle::create(&s, &root.join("out"), &bundle::CreateOptions { source_date_epoch: 1_793_793_600, git: "aaaaaaa".into() }).unwrap()
}

/// A game folder with Kiln in it and one profile, active.
fn home() -> Home {
    let at = std::env::var("KILN_DATA_DIR").expect("run by launcher/scripts/site-e2e.mjs: never the player's data");
    // a test run keeps to a scratch folder of its own (folder.rs); this one takes the script's, and only the script's
    assert!(PathBuf::from(&at).starts_with(std::env::temp_dir()) && at.contains("kiln-site-e2e-"), "not the script's folder: {at}");
    let program = crate::launcher();
    // The library is a dependency here. Just like a real start, it holds commands until the snapshot gate opens.
    let folder = kiln_launcher_lib::folder::current();
    let root = &folder.located().expect("site test folder").dirs.root;
    assert_eq!(root, &PathBuf::from(&at));
    let channel = if program.version.contains('-') { "dev" } else { "stable" };
    kiln_launcher_lib::snapshot::startup::start(root, program.version, channel, program.beta()).expect("launcher startup");
    let d = kiln_launcher_lib::state::dirs().expect("data folder");
    assert_eq!(&d.root, root);
    if let Some(game) = game::known(&d).unwrap().into_iter().next() {
        let pid = profile::list(&d).unwrap().into_iter().next().expect("the first run's profile").id;
        return Home { d, game, pid };
    }
    let root = PathBuf::from(format!("{at}-pc"));
    let folder = root.join("game");
    put(&folder, "enshrouded.exe", b"MZ");
    let mut game = GameInstall {
        id: "g-site".into(), kind: GameKind::Client, path: folder, exe: "enshrouded.exe".into(), app_id: kiln_manage::CLIENT_APP_ID,
        library: None, platform: Platform::Proton, prefix: None, build_id: Some("26404966".into()), exe_sha256: None,
        steam_flavor: None, path_mode: PathMode::Copy, source: "manual".into(),
    };
    let zip = runtime(&root);
    bundle::import(&d, &zip).unwrap();
    install::install(&d, &game, &zip, &install::InstallOptions::default(), &mut NoProgress).unwrap();
    game.id = install::read_receipt(&game.path).unwrap().unwrap().install_id;
    game::write_record(&d, &game, None).unwrap();
    let pid = profile::create(&d, "Main", None).unwrap().id;
    profile::activate(&d, &pid, &game).unwrap();
    Home { d, game, pid }
}

impl Home {
    fn gid(&self) -> Option<String> {
        Some(self.game.id.clone())
    }

    fn profile(&self) -> profile::Profile {
        profile::get(&self.d, &self.pid).unwrap()
    }

    /// The profile's Kiln mods as `id version`, `(off)` when switched off.
    fn mods(&self) -> Vec<String> {
        let mut v: Vec<String> = self.profile().mods.kiln.iter().map(|m| format!("{} {}{}", m.id, m.version, if m.enabled { "" } else { " (off)" })).collect();
        v.sort();
        v
    }

    fn all_mods(&self) -> Value {
        serde_json::to_value(self.profile().mods).unwrap()
    }

    fn look(&self, link: &str) -> Value {
        serde_json::to_value(wait(mod_install::mod_install_look(link.to_string())).unwrap()).unwrap()
    }

    /// The window over a link: the look, then what it means for the profile.
    fn window(&self, link: &str) -> (u64, Value) {
        let look = self.look(link);
        assert_eq!(look["state"], "found", "{link}: {look}");
        let token = look["token"].as_u64().unwrap();
        let target = mod_install::Target::Profile { id: self.pid.clone() };
        (token, wait(mod_install::mod_install_view(token, target, self.gid(), None)).unwrap())
    }

    /// The window's button: the task it starts.
    fn press(&self, token: u64, confirmed: bool) -> kiln_manage::Result<Value> {
        let plan = mod_install::profile_plan(token, self.pid.clone(), confirmed)?;
        mod_updates::with_ctx(&self.d, self.gid().as_deref(), &mod_updates::running_or_starting,
            |ctx| mod_updates::bring(ctx, &plan(ctx)?, None, None, &mut NoProgress))
    }

    /// "Install with Kiln" for `slug`, from the link to the mod in the profile.
    fn install(&self, slug: &str) -> Value {
        let (token, view) = self.window(&format!("kiln://crucible/mod/{slug}"));
        let done = self.press(token, false).unwrap_or_else(|e| panic!("install {slug}: {e:?}\nview {view}"));
        assert_updated(&done, &view);
        done
    }

    /// "Check for updates", and the list's rows after it.
    fn rows(&self) -> Value {
        wait(updates::check(updates::UpdatesRequest { refresh: true, ..Default::default() })).unwrap();
        wait(mod_updates::mod_updates_rows(self.gid(), self.pid.clone())).unwrap()
    }

    /// The row's Update button.
    fn update(&self, keys: &[&str]) -> Value {
        let mods = keys.iter().map(|k| k.to_string()).collect();
        let plan = wait(mod_updates::mod_updates_plan(self.gid(), self.pid.clone(), Some(mods), Vec::new())).unwrap();
        let plan: Plan = serde_json::from_value(plan).unwrap();
        mod_updates::with_ctx(&self.d, self.gid().as_deref(), &mod_updates::running_or_starting,
            |ctx| mod_updates::bring(ctx, &plan, None, None, &mut NoProgress)).unwrap()
    }

    fn history(&self) -> Vec<Value> {
        wait(mod_updates::mod_updates_history(self.pid.clone())).unwrap().as_array().cloned().unwrap_or_default()
    }

    fn latest(&self) -> u64 {
        self.history().iter().filter_map(|e| e["id"].as_u64()).max().expect("a history entry")
    }

    fn undo(&self, entry: u64) -> Result<Value, kiln_manage::Error> {
        wait(mod_updates::mod_updates_undo(self.gid(), entry, Vec::new()))
    }

    fn by_itself(&self, at: i64) -> Value {
        wait(updates::check(updates::UpdatesRequest { refresh: true, ..Default::default() })).unwrap();
        mod_updates::by_itself(&self.d, self.gid().as_deref(), &self.pid, at, &mut NoProgress).unwrap()
    }

    /// A file that came from somewhere else: into the Library and the profile.
    fn from_elsewhere(&self, file: &Path) {
        let r = kiln_manage::library::import(&self.d, &[file.to_path_buf()], &mut NoProgress).unwrap();
        let mut p = self.profile();
        for lr in r.imported.iter().chain(&r.existing) {
            p.mods.kiln.push(ProfileMod { id: lr.id.clone(), version: lr.version.clone(), hash: lr.hash.clone(), enabled: true });
        }
        profile::save(&self.d, &p).unwrap();
    }

    fn remove(&self, id: &str) {
        let mut p = self.profile();
        p.mods.kiln.retain(|m| m.id != id);
        profile::save(&self.d, &p).unwrap();
    }
}

fn assert_updated(done: &Value, view: &Value) {
    let outcomes = done["outcomes"].as_array().cloned().unwrap_or_default();
    assert!(!outcomes.is_empty() && outcomes.iter().all(|o| o["state"] == "updated") && done["asks"].as_array().is_none_or(Vec::is_empty),
        "not installed: {done}\nview {view}");
}

/// The offered updates as `id -> version`, as the rows name them.
fn offered(rows: &Value) -> Vec<String> {
    rows["offered"].as_array().cloned().unwrap_or_default().iter().map(|o| o.to_string()).collect()
}
fn offers(rows: &Value, id: &str, version: &str) -> bool {
    offered(rows).iter().any(|o| o.contains(id) && o.contains(&format!("\"{version}\"")))
}
fn note_of<'a>(rows: &'a Value, id: &str) -> Option<&'a Value> {
    rows["site"]["notes"].as_array()?.iter().find(|n| n["id"] == id)
}

// ---- 1 ------------------------------------------------------------------------------------------------------------------

#[test]
#[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
fn s01_a_link_is_looked_up_installed_and_counted_once() {
    let h = home();
    publish("oil-lamps", "1.0.0");
    publish("quiet-one", "1.0.0");
    let since = mark();
    let (token, view) = h.window("kiln://crucible/mod/oil-lamps");
    assert!(counted(since).is_empty(), "looking counts nothing");
    assert!(h.mods().is_empty(), "looking installs nothing");
    let done = h.press(token, false).unwrap();
    assert_updated(&done, &view);
    assert_eq!(h.mods(), ["oil-lamps 1.0.0"]);
    let sent = wait_counted(since, 1);
    assert_eq!(sent.len(), 1, "counted once: {sent:?}");
    // the same link again: nothing to install, nothing counted
    let (_, again) = h.window("kiln://crucible/mod/oil-lamps");
    assert_eq!(again["row"], "same", "the same link again: {again}");
    let record = requests(since).0.iter().any(|r| r["path"].as_str().is_some_and(|p| p.contains("mv_")));
    assert!(record, "the version's record was fetched");
    assert_eq!(counted(since).len(), 1);
    // counting switched off: no request at all
    let mut settings = kiln_launcher_lib::commands::app::LauncherSettings::default();
    settings.crucible_stats = false;
    kiln_manage::util::write_json_atomic(&h.d.settings(), &settings).unwrap();
    let off = mark();
    h.install("quiet-one");
    assert_eq!(wait_counted(off, 1), Vec::<String>::new(), "counting is off");
}

// ---- 2 ------------------------------------------------------------------------------------------------------------------

#[test]
#[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
fn s02_update_keeps_settings_and_undo_is_remembered() {
    let h = home();
    publish("oil-lamps", "1.0.0");
    h.install("oil-lamps");
    let settings = h.d.profile(&h.pid).join("config").join("oil-lamps.json");
    put(settings.parent().unwrap(), "oil-lamps.json", br#"{ "brightness": 7 }"#);
    publish("oil-lamps", "1.1.0");
    later(11 * MINUTE);
    let rows = h.rows();
    assert!(offers(&rows, "oil-lamps", "1.1.0"), "the row says Update: {rows}");
    let done = h.update(&["kiln/oil-lamps"]);
    assert_updated(&done, &rows);
    assert_eq!(h.mods(), ["oil-lamps 1.1.0"]);
    assert_eq!(std::fs::read_to_string(&settings).unwrap(), r#"{ "brightness": 7 }"#, "settings kept");
    h.undo(h.latest()).unwrap();
    assert_eq!(h.mods(), ["oil-lamps 1.0.0"]);
    later(11 * MINUTE);
    let rows = h.rows();
    assert!(!offers(&rows, "oil-lamps", "1.1.0"), "the undone version is not offered again: {rows}");
}

// ---- 3 ------------------------------------------------------------------------------------------------------------------

#[test]
#[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
fn s03_automatic_takes_what_just_came_out_and_skips_a_newer_kiln_and_a_new_owner() {
    let h = home();
    let newer = |version: &str, api: &str| json!({ "slug": "oil-lamps", "version": version, "api": api, "mods": [{ "id": "oil-lamps" }] });
    publish_spec(newer("1.0.0", "0.2"));
    publish("lantern", "1.0.0");
    h.install("oil-lamps");
    h.install("lantern");
    wait(mod_updates::mod_updates_set(json!({ "what": "automatic", "on": true }))).unwrap();
    // these mods are for both sides: by themselves only with the switch for mods a server needs too
    wait(mod_updates::mod_updates_set(json!({ "what": "sharedToo", "on": true }))).unwrap();
    for id in ["oil-lamps", "lantern"] {
        wait(mod_updates::mod_updates_set(json!({ "what": "mod", "kind": "kiln", "id": id, "choice": "automatic" }))).unwrap();
    }

    publish_spec(newer("1.1.0", "0.2"));
    publish("lantern", "1.1.0");
    later(11 * MINUTE);
    let report = h.by_itself(now());
    let had = ["lantern 1.1.0", "oil-lamps 1.1.0"];
    assert_eq!(h.mods(), had, "both came out just now: {report}");
    publish_spec(newer("2.0.0", "99.0"));
    later(11 * MINUTE);
    let report = h.by_itself(now());
    assert_eq!(h.mods(), had, "it needs a newer Kiln: {report}");
    let blocked = h.rows()["blocked"].clone();
    assert!(blocked.as_array().is_some_and(|b| b.iter().any(|b| b["id"] == "oil-lamps" && b["version"] == "2.0.0" && b["why"] == "needs-newer-kiln")), "the row says why: {blocked}");
    ctl("transfer", json!({ "slug": "oil-lamps" }));
    publish_spec(newer("1.2.0", "0.2"));
    later(11 * MINUTE);
    let report = h.by_itself(now());
    assert_eq!(h.mods(), had, "the project changed hands: {report}");
    let rows = h.rows();
    note(format!("after the new owner: {}", note_of(&rows, "oil-lamps").cloned().unwrap_or_default()));
    assert!(note_of(&rows, "oil-lamps").is_some_and(|n| n["ownerChanged"] == true), "the list says so: {rows}");
}

// ---- 4 ------------------------------------------------------------------------------------------------------------------

#[test]
#[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
fn s04_taken_down_as_harmful_warns_and_never_comes_back() {
    let h = home();
    publish("oil-lamps", "1.0.0");
    h.install("oil-lamps");
    let bad = publish("oil-lamps", "1.1.0");
    note("s04: installed");
    later(11 * MINUTE);
    h.rows();
    h.update(&["kiln/oil-lamps"]);
    note("s04: updated");
    assert_eq!(h.mods(), ["oil-lamps 1.1.0"]);
    // a pack that links to it, which friends get by code
    let session = pack_links::session();
    let shared = pack_links::publish_pack(&h, &pack_links::link(&h, &pack_links::pack(&h, "Evening"), true), &session, "1.0.0").unwrap_or_else(|e| panic!("publish: {e:?}"));
    // another mod of the site that only ever came as a file from elsewhere: Kiln never had it from the site
    let loose = publish("night-lamps", "1.0.0");
    h.from_elsewhere(&loose.file);
    // the same file again, in another profile
    let other = profile::create(&h.d, "Other", None).unwrap().id;
    let brought = kiln_manage::library::import(&h.d, std::slice::from_ref(&bad.file), &mut NoProgress).unwrap();
    let mut p = profile::get(&h.d, &other).unwrap();
    for lr in brought.imported.iter().chain(&brought.existing) {
        p.mods.kiln.push(ProfileMod { id: lr.id.clone(), version: lr.version.clone(), hash: lr.hash.clone(), enabled: true });
    }
    profile::save(&h.d, &p).unwrap();

    ctl("quarantine", json!({ "version": bad.mv, "sha256": bad.sha }));
    ctl("quarantine", json!({ "version": loose.mv, "sha256": loose.sha }));
    note("s04: taken down");
    later(11 * MINUTE);
    note("s04: asking for the rows");
    let rows = h.rows();
    let warning = note_of(&rows, "oil-lamps").cloned().unwrap_or_default();
    assert!(!warning["pulled"].is_null(), "a warning on the installed copy: {rows}");
    assert!(!warning["goBack"].is_null(), "go back is offered: {warning}");
    let there = wait(mod_updates::mod_updates_rows(h.gid(), other.clone())).unwrap();
    assert!(note_of(&there, "oil-lamps").is_some_and(|n| !n["pulled"].is_null()), "a warning in the other profile: {there}");
    assert!(note_of(&rows, "night-lamps").is_some_and(|n| !n["pulled"].is_null()), "a warning on the copy from elsewhere: {rows}");
    assert_eq!(h.mods(), ["night-lamps 1.0.0", "oil-lamps 1.1.0"], "nothing is removed by itself");
    h.remove("night-lamps");
    // by a pack: a friend who has nothing of it yet
    let no = pack_links::friend_tries(&h, &shared.pack.code).expect_err("the pack brought the harmful version");
    note(format!("the pack for a friend: {:?} {}", no.code, no.message));
    assert!(kiln_manage::modpack::linked::is_about(&no), "{no:?}");
    assert!(kiln_manage::library::list(&pack_links::friend(&h), None).unwrap().is_empty(), "nothing of it stays");

    // go back
    h.undo(h.latest()).unwrap();
    note("s04: gone back");
    assert_eq!(h.mods(), ["oil-lamps 1.0.0"]);
    // by link
    let look = h.look(&format!("kiln://crucible/mod/oil-lamps/{}", bad.mv));
    note("s04: looked");
    assert_eq!(look["state"], "pulled", "{look}");
    // by the list
    later(11 * MINUTE);
    let rows = h.rows();
    assert!(!offers(&rows, "oil-lamps", "1.1.0"), "not offered: {rows}");
    // by undo of going back
    let entry = h.latest();
    note("s04: offers checked");
    let preview = wait(mod_updates::mod_updates_undo_preview(entry));
    let again = h.undo(entry);
    note(format!("undo of going back: preview {:?}; undo {:?}", preview.map(|v| v.to_string()), again.as_ref().map(Value::to_string)));
    assert!(!h.mods().contains(&"oil-lamps 1.1.0".to_string()), "undo put the harmful version back: {:?}", h.mods());
    // removed, then by link again: the newest that is out
    h.remove("oil-lamps");
    let (_, view) = h.window("kiln://crucible/mod/oil-lamps");
    assert!(!view.to_string().contains("1.1.0"), "the window offers the earlier one: {view}");
}

// ---- 5 ------------------------------------------------------------------------------------------------------------------

#[test]
#[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
fn s05_withdrawn_is_not_offered_and_keeps_working() {
    let h = home();
    let first = publish("oil-lamps", "1.0.0");
    h.install("oil-lamps");
    let second = publish("oil-lamps", "1.1.0");
    ctl("withdraw", json!({ "slug": "oil-lamps", "version": second.mv }));
    later(11 * MINUTE);
    let rows = h.rows();
    assert!(!offers(&rows, "oil-lamps", "1.1.0"), "a withdrawn version is not offered: {rows}");
    let link = |mv: &str| format!("kiln://crucible/mod/oil-lamps/{mv}");
    let look = h.look(&link(&second.mv));
    assert_eq!((&look["state"], &look["withdrawn"]), (&json!("found"), &json!(true)), "its own link says so: {look}");
    ctl("withdraw", json!({ "slug": "oil-lamps", "version": first.mv }));
    later(11 * MINUTE);
    let rows = h.rows();
    let said = note_of(&rows, "oil-lamps").cloned().unwrap_or_default();
    note(format!("the installed one withdrawn: {said}"));
    assert!(said["pulled"].is_null(), "withdrawn is not harmful: {said}");
    // nothing of the mod is out any more: every link to it says why, none that it couldn't be checked
    for link in ["kiln://crucible/mod/oil-lamps".to_string(), link(&first.mv), link(&second.mv)] {
        let look = h.look(&link);
        assert_eq!((&look["state"], &look["why"]), (&json!("pulled"), &json!("withdrawn")), "{link}: {look}");
    }
    assert_eq!(h.mods(), ["oil-lamps 1.0.0"], "what is installed stays, switched on");
    let state = profile::activate(&h.d, &h.pid, &h.game);
    assert!(state.is_ok(), "and still goes into the game: {:?}", state.err());
}

// ---- 6 ------------------------------------------------------------------------------------------------------------------

#[test]
#[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
fn s06_several_mods_in_one_file_and_a_bare_dll() {
    let h = home();
    let two = |v: &str| json!({ "slug": "lamp-pack", "version": v, "mods": [{ "id": "lamp-core" }, { "id": "lamp-posts" }] });
    publish_spec(two("1.0.0"));
    h.install("lamp-pack");
    assert_eq!(h.mods(), ["lamp-core 1.0.0", "lamp-posts 1.0.0"], "together in");
    publish_spec(two("1.1.0"));
    later(11 * MINUTE);
    let rows = h.rows();
    assert!(offers(&rows, "lamp-core", "1.1.0"), "{rows}");
    let done = h.update(&["kiln/lamp-core"]);
    assert_updated(&done, &rows);
    assert_eq!(h.mods(), ["lamp-core 1.1.0", "lamp-posts 1.1.0"], "together updated");
    h.undo(h.latest()).unwrap();
    assert_eq!(h.mods(), ["lamp-core 1.0.0", "lamp-posts 1.0.0"], "together undone");

    let dll = PathBuf::from(format!("{}-pc", h.d.root.display())).join("BrightNights.dll");
    put(dll.parent().unwrap(), "BrightNights.dll", &kiln_manage::pe::build_test_dll(&[], b"1.0.0"));
    publish_spec(json!({ "slug": "bright-nights", "version": "1.0.0", "raw": { "name": "BrightNights.dll", "path": dll } }));
    later(11 * MINUTE);
    h.install("bright-nights");
    let all = h.all_mods().to_string();
    note(format!("the bare DLL in the profile: {all}"));
    assert!(all.to_lowercase().contains("brightnights"), "{all}");
    let natives = || h.profile().mods.native.iter().map(|m| format!("{} {}", m.id, m.version)).collect::<Vec<_>>();
    assert_eq!(natives(), ["brightnights 1.0.0"], "the site's version, the file states none");
    put(dll.parent().unwrap(), "BrightNights.dll", &kiln_manage::pe::build_test_dll(&[], b"1.1.0"));
    publish_spec(json!({ "slug": "bright-nights", "version": "1.1.0", "raw": { "name": "BrightNights.dll", "path": dll } }));
    later(11 * MINUTE);
    let rows = h.rows();
    note(format!("the bare DLL's update row: {:?}", offered(&rows)));
    assert!(offered(&rows).iter().any(|o| o.to_lowercase().contains("brightnights")), "{rows}");
    assert_updated(&h.update(&["native/brightnights"]), &rows);
    assert_eq!(natives(), ["brightnights 1.1.0"]);
}

// ---- 7 ------------------------------------------------------------------------------------------------------------------

#[test]
#[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
fn s07_a_needed_library_comes_along_or_is_named() {
    let h = home();
    publish("lamp-lib", "1.0.0");
    publish_spec(json!({ "slug": "fancy-lamps", "version": "1.0.0", "mods": [{ "id": "fancy-lamps",
        // (what a mod asks of Kiln stands in the record like a mod it needs: nothing to get, nothing to name)
        "deps": { "lamp-lib": ">=1.0.0", "kiln": ">=0.2.0-dev.33.27" } }] }));
    later(11 * MINUTE);
    let (token, view) = h.window("kiln://crucible/mod/fancy-lamps");
    assert_eq!(view["also"].as_array().map(|a| a.iter().map(|x| format!("{} {}", x["name"], x["version"])).collect::<Vec<_>>()),
        Some(vec!["\"lamp-lib\" \"1.0.0\"".to_string()]), "the library comes along: {view}");
    assert_updated(&h.press(token, false).unwrap(), &view);
    assert_eq!(h.mods(), ["fancy-lamps 1.0.0", "lamp-lib 1.0.0"]);

    publish_spec(json!({ "slug": "lost-lamps", "version": "1.0.0", "mods": [{ "id": "lost-lamps", "deps": { "ghost-lib": ">=1.0.0" } }] }));
    later(11 * MINUTE);
    let (token, view) = h.window("kiln://crucible/mod/lost-lamps");
    note(format!("a library the site does not have: {}", view));
    let pressed = h.press(token, false);
    note(format!("pressed: {:?}", pressed.as_ref().map(Value::to_string).map_err(|e| e.message.clone())));
    assert!(view["stopped"]["message"].as_str().is_some_and(|m| m.contains("ghost-lib")), "the sentence names the missing library: {view}");
    assert_eq!(h.mods(), ["fancy-lamps 1.0.0", "lamp-lib 1.0.0"], "and nothing goes in without it");
}

// ---- 8 ------------------------------------------------------------------------------------------------------------------

mod pack_links {
    use super::*;
    use kiln_manage::crucible::publish as site_publish;
    use kiln_manage::crucible::publish::PublishRequest;
    use kiln_manage::crucible::{self, Crucible, ShareRequest};
    use kiln_manage::modpack::studio::{self, NewPack, Studio};

    pub(super) const KEY: &str = "kiln/oil-lamps";

    /// The pack site, as the commands build it, signed in as `name`.
    pub(super) fn with_crucible<T>(session: &str, f: impl FnOnce(&Crucible) -> T) -> T {
        let (ep, t) = kiln_launcher_lib::commands::crucible::service().unwrap();
        assert!(ep.dev && ep.enabled());
        f(&Crucible::new(&ep, t.as_ref(), "1.0.0").with_session(Some(session.to_string())))
    }

    pub(super) fn session() -> String {
        ctl("session", json!({ "name": "Packer" }))["session"].as_str().unwrap().to_string()
    }

    /// Pack Studio's "Publish".
    pub(super) fn publish_pack(h: &Home, st: &Studio, session: &str, version: &str) -> kiln_manage::Result<site_publish::PublishResult> {
        with_crucible(session, |c| kiln_launcher_lib::commands::pack::with_sources(&h.d, false, || site_publish::publish(&h.d, c, &st.dir,
            &PublishRequest { version: version.into(), ..Default::default() }, Some(&h.game), &mut NoProgress)))
    }

    /// Pack Studio's "Link to it on kiln.nexus" switch.
    pub(super) fn link(h: &Home, st: &Studio, on: bool) -> Studio {
        kiln_launcher_lib::commands::pack::with_sources(&h.d, false, || studio::set_links(&h.d, &st.dir, &[KEY.to_string()], on)).unwrap()
    }

    pub(super) fn pack(h: &Home, name: &str) -> Studio {
        studio::create(&h.d, &NewPack { name: name.into(), from: Some(h.pid.clone()), id: None }).unwrap()
    }

    /// A friend's PC, with a Library of its own.
    pub(super) fn friend(h: &Home) -> DataDirs {
        DataDirs::at(PathBuf::from(format!("{}-friend", h.d.root.display())))
    }

    /// A friend, not signed in, installs by code. -> the pack's index and the profile's mods.
    pub(super) fn friend_tries(h: &Home, code: &str) -> kiln_manage::Result<(Value, Vec<String>)> {
        let friend = friend(h);
        let (ep, t) = kiln_launcher_lib::commands::crucible::service().unwrap();
        let c = Crucible::new(&ep, t.as_ref(), "1.0.0");
        kiln_launcher_lib::commands::pack::with_sources(&friend, false, || {
            let (pv, _) = crucible::preview(&friend, &c, code, None)?;
            let request = crucible::InstallRequest { target: pv.version.id.clone(), consent: true, ..Default::default() };
            let done = crucible::install(&friend, &c, None, &request, pv.pack.owner.as_ref(), true, &mut NoProgress)?;
            let mods = done.profile.mods.kiln.iter().map(|m| format!("{} {}", m.id, m.version)).collect();
            Ok((serde_json::to_value(&pv.index).unwrap(), mods))
        })
    }

    fn friend_installs(h: &Home, code: &str) -> (Value, Vec<String>) {
        friend_tries(h, code).unwrap_or_else(|e| panic!("install by code: {e:?}"))
    }

    fn refusal(e: &kiln_manage::Error) -> Value {
        e.detail.clone().map(|d| serde_json::to_value(d).unwrap()["service"].clone()).unwrap_or_default()
    }

    /// The first run of two: see `s08b`.
    #[test]
    #[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
    fn s08a_a_pack_with_links_is_published_and_installed() {
        let h = home();
        publish("oil-lamps", "1.0.0");
        h.install("oil-lamps");
        let session = session();
        let st = pack(&h, "Evening");
        let found = kiln_launcher_lib::commands::pack::with_sources(&h.d, false, || studio::links(&h.d, &st.dir)).unwrap();
        assert!(found.offered && found.can.iter().any(|k| k == KEY), "may be linked: {:?} {:?}", found.offered, found.can);
        let st = link(&h, &st, true);
        let first = publish_pack(&h, &st, &session, "1.0.0").unwrap_or_else(|e| panic!("publish: {e:?}"));
        note(format!("published {} status {}, {} files, {} bytes up", first.pack.code, first.version.status, first.files, first.uploaded));
        let since = mark();
        let (index, mods) = friend_installs(&h, &first.pack.code);
        assert_eq!(index["format"], 3, "{index}");
        assert!(index["mods"][0]["source"]["version"].as_str().is_some_and(|v| v.starts_with("mv_")) && index["mods"][0]["file"].is_null(), "linked, not carried: {index}");
        assert_eq!(mods, ["oil-lamps 1.0.0"]);
        let sent = wait_counted(since, 2);
        note(format!("the friend's install counted: {sent:?}"));
        assert!(sent.iter().any(|p| p.contains("/mod-versions/")), "the linked mod is counted: {sent:?}");

        // the Share window: the same link chosen once
        let shared = with_crucible(&session, |c| kiln_launcher_lib::commands::pack::with_sources(&h.d, false, || crucible::share(&h.d, c,
            &ShareRequest { profile: h.pid.clone(), link: Some(vec![KEY.to_string()]), ..Default::default() }, Some(&h.game), &mut NoProgress)))
            .unwrap_or_else(|e| panic!("share: {e:?}"));
        put(&h.d.root, "e2e-share.json", json!({ "session": session, "code": shared.pack.code }).to_string().as_bytes());
    }

    #[test]
    #[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
    fn s08b_after_a_restart_it_links_again_and_each_refusal_is_read() {
        let h = home();
        let was: Value = serde_json::from_slice(&std::fs::read(h.d.root.join("e2e-share.json")).expect("s08a ran first")).unwrap();
        let session = was["session"].as_str().unwrap().to_string();
        // a second share, nothing chosen: the last share's links, and no refusal first
        publish("lantern", "1.0.0");
        later(11 * MINUTE);
        h.install("lantern");
        let since = mark();
        let again = with_crucible(&session, |c| kiln_launcher_lib::commands::pack::with_sources(&h.d, false, || crucible::share(&h.d, c,
            &ShareRequest { profile: h.pid.clone(), ..Default::default() }, Some(&h.game), &mut NoProgress)))
            .unwrap_or_else(|e| panic!("second share: {e:?}"));
        assert!(requests(since).0.iter().all(|r| r["status"] != 422), "refused first: {:?}", requests(since).0);
        let (index, _) = friend_installs(&h, &again.pack.code);
        assert_eq!(index["format"], 3, "still linked: {index}");

        // pack-link: the linked version was withdrawn meanwhile
        let st = pack(&h, "Night");
        let st = link(&h, &st, true);
        let mv = st.source.links.get(KEY).and_then(|l| l.source.as_ref()).map(|s| s.version.clone()).unwrap_or_default();
        assert!(mv.starts_with("mv_"), "the linked version: {:?}", st.source.links);
        ctl("withdraw", json!({ "slug": "oil-lamps", "version": mv }));
        let e = publish_pack(&h, &st, &session, "1.0.0").expect_err("a withdrawn link");
        let said = refusal(&e);
        note(format!("pack-link: {said}"));
        assert_eq!(said["error"], "pack-link", "{e:?}");
        assert!(said["mods"].as_array().is_some_and(|m| m.iter().any(|m| m["id"] == "oil-lamps" && m["kind"] == "kiln" && m["reason"] == "withdrawn")), "{said}");

        // pack-choice: its author asks modpacks to leave it out, and the pack carries the file
        ctl("restart", json!({ "settings": { "CRUCIBLE_PACK_CHOICE": "enforce" } }));
        ctl("bundling", json!({ "slug": "lantern", "packs": "none" }));
        later(11 * MINUTE);
        let st = pack(&h, "Dawn");
        let found = kiln_launcher_lib::commands::pack::with_sources(&h.d, false, || studio::links(&h.d, &st.dir)).unwrap();
        assert!(found.leave.iter().any(|k| k == "kiln/lantern"), "the author's word reached Pack Studio: {:?}", found.leave);
        let e = publish_pack(&h, &st, &session, "1.0.0").expect_err("carried against the author's wish");
        let said = refusal(&e);
        note(format!("pack-choice: {said}"));
        assert_eq!(said["error"], "pack-choice", "{e:?}");
        assert!(said["mods"].as_array().is_some_and(|m| m.iter().any(|m| m["id"] == "lantern" && m["reason"] == "none")), "{said}");

        // links switched off on the site, with a link already chosen
        h.remove("lantern");
        publish("candle", "1.0.0");
        later(11 * MINUTE);
        h.install("candle");
        h.remove("oil-lamps");
        let st = pack(&h, "Dusk");
        let st = kiln_launcher_lib::commands::pack::with_sources(&h.d, false, || studio::set_links(&h.d, &st.dir, &["kiln/candle".to_string()], true)).unwrap();
        assert!(st.source.links.contains_key("kiln/candle"), "linked: {:?}", st.source.links);
        ctl("restart", json!({ "settings": { "CRUCIBLE_PACK_LINKS": "off" } }));
        let e = publish_pack(&h, &st, &session, "1.0.0").expect_err("links are off");
        let said = refusal(&e);
        note(format!("links off: {said}"));
        // the launcher knows this refusal by the word and these words of the message
        assert!(said["error"] == "bad-index" && said["message"].as_str().is_some_and(|m| m.contains("links to mods")), "{e:?}");
    }
}

// ---- 9 ------------------------------------------------------------------------------------------------------------------

/// A server on this PC: a folder with Kiln in it, no game started.
fn server(h: &Home, name: &str) -> ServerInstance {
    let dir = PathBuf::from(format!("{}-pc", h.d.root.display())).join(name);
    std::fs::create_dir_all(&dir).unwrap();
    std::fs::write(dir.join(kiln_manage::game::SERVER_EXE), b"").unwrap();
    let at = GameInstall {
        id: format!("g-{name}"), kind: GameKind::Server, path: dir.clone(), exe: kiln_manage::game::SERVER_EXE.into(), app_id: kiln_manage::SERVER_APP_ID,
        library: None, platform: Platform::Wine, prefix: None, build_id: None, exe_sha256: None, steam_flavor: None,
        path_mode: PathMode::Native, source: "manual".into(),
    };
    let zip = bundle::list(&h.d).unwrap().remove(0).file;
    install::install(&h.d, &at, &zip, &install::InstallOptions::default(), &mut NoProgress).unwrap();
    std::fs::create_dir_all(dir.join("kiln/mods")).unwrap();
    let to = ServerInstance {
        id: name.into(), name: "Fake server".into(), kind: InstanceKind::Local, dir: Some(dir), port: 15637, query_port: 15637,
        wine: None, policy: "any".into(), source: "launcher".into(), remote: None, runner: ServerRunner::Windows, prefix: None,
        backup_dir: None, kilnctl: None, stop_timeout_s: 90,
    };
    instance::record(&to).unwrap();
    to
}

fn on_server(to: &ServerInstance) -> Vec<String> {
    let mut v: Vec<String> = kiln_manage::server::control::mods(to).unwrap().iter()
        .map(|m| serde_json::to_value(m).unwrap()).map(|m| format!("{} {}", m["id"].as_str().unwrap_or("?"), m["version"].as_str().unwrap_or("?"))).collect();
    v.sort();
    v
}

/// The window over a link with the server chosen, its button, and the server's add flow.
fn onto(h: &Home, to: &ServerInstance, slug: &str) -> Value {
    onto_with(h, to, slug, &[])
}
/// The same with these optional files ticked.
fn onto_with(h: &Home, to: &ServerInstance, slug: &str, titles: &[&str]) -> Value {
    let look = h.look(&format!("kiln://crucible/mod/{slug}"));
    assert_eq!(look["state"], "found", "{look}");
    let token = look["token"].as_u64().unwrap();
    let window = |optional| wait(mod_install::mod_install_view(token, mod_install::Target::Server { id: to.id.clone() }, h.gid(), optional)).unwrap();
    let mut view = window(None);
    if !titles.is_empty() { view = window(ticks(&view, titles)); }
    let out = mod_install::server_download(&h.d, h.gid().as_deref(), token, to.id.clone(), false, &mut NoProgress)
        .unwrap_or_else(|e| panic!("{slug} for the server: {e:?}\n{view}"));
    let refs: Vec<LibraryRef> = serde_json::from_value(out["refs"].clone()).unwrap();
    kiln_launcher_lib::commands::pack::with_sources(&h.d, false, || kiln_manage::server::add::add_with(&h.d, to, &refs, Default::default(), &mut NoProgress)).unwrap();
    wait(mod_install::mod_install_added(token, to.id.clone())).unwrap();
    view
}

#[test]
#[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
fn s09_a_server_on_this_pc_installs_updates_and_refuses_what_was_taken_down() {
    let h = home();
    let to = server(&h, "server");
    publish("oil-lamps", "1.0.0");
    let since = mark();
    onto(&h, &to, "oil-lamps");
    assert_eq!(on_server(&to), ["oil-lamps 1.0.0"]);
    assert_eq!(wait_counted(since, 1).len(), 1, "counted once");
    assert!(h.mods().is_empty(), "nothing goes into the profile");

    let second = publish("oil-lamps", "1.1.0");
    later(11 * MINUTE);
    let name = format!("@server.{}", to.id);
    wait(updates::check(updates::UpdatesRequest { refresh: true, ..Default::default() })).unwrap();
    let rows = wait(mod_updates::mod_updates_rows(h.gid(), name.clone())).unwrap();
    assert!(offers(&rows, "oil-lamps", "1.1.0"), "the server's row says Update: {rows}");
    let plan = wait(mod_updates::mod_updates_plan(h.gid(), name.clone(), Some(vec!["kiln/oil-lamps".into()]), Vec::new())).unwrap();
    let plan: Plan = serde_json::from_value(plan).unwrap();
    let done = mod_updates::with_ctx(&h.d, h.gid().as_deref(), &mod_updates::running_or_starting,
        |ctx| mod_updates::bring(ctx, &plan, None, None, &mut NoProgress)).unwrap();
    note(format!("the server's update: {done}"));
    assert_eq!(on_server(&to), ["oil-lamps 1.1.0"]);

    // taken down: back off it, and it stays off
    ctl("quarantine", json!({ "version": second.mv, "sha256": second.sha }));
    later(11 * MINUTE);
    wait(updates::check(updates::UpdatesRequest { refresh: true, ..Default::default() })).unwrap();
    let rows = wait(mod_updates::mod_updates_rows(h.gid(), name.clone())).unwrap();
    note(format!("the server's rows after the takedown: {}", rows["site"]));
    assert!(note_of(&rows, "oil-lamps").is_some_and(|n| !n["pulled"].is_null()), "a warning on the server's copy: {rows}");
    let changes = wait(mod_updates::mod_updates_history(name.clone())).unwrap();
    let entry = changes.as_array().and_then(|l| l.iter().filter_map(|e| e["id"].as_u64()).max())
        .unwrap_or_else(|| panic!("the server's history: {changes}"));
    let back = wait(mod_updates::mod_updates_server_back(h.gid(), to.id.clone(), entry, None)).unwrap_or_else(|e| panic!("go back: {e:?}"));
    note(format!("gone back on the server: {back}"));
    assert_eq!(on_server(&to), ["oil-lamps 1.0.0"]);
    later(11 * MINUTE);
    wait(updates::check(updates::UpdatesRequest { refresh: true, ..Default::default() })).unwrap();
    let rows = wait(mod_updates::mod_updates_rows(h.gid(), name.clone())).unwrap();
    assert!(!offers(&rows, "oil-lamps", "1.1.0"), "not offered again: {rows}");
    let look = h.look(&format!("kiln://crucible/mod/oil-lamps/{}", second.mv));
    assert_eq!(look["state"], "pulled", "{look}");

    // a pack that links to a mod, onto the server
    let lantern = publish("lantern", "1.0.0");
    later(11 * MINUTE);
    h.install("lantern");
    let session = pack_links::session();
    let st = pack_links::pack(&h, "Server evening");
    let st = kiln_launcher_lib::commands::pack::with_sources(&h.d, false, || kiln_manage::modpack::studio::set_links(&h.d, &st.dir, &["kiln/lantern".to_string()], true)).unwrap();
    let published = pack_links::publish_pack(&h, &st, &session, "1.0.0").unwrap_or_else(|e| panic!("publish: {e:?}"));
    let put = |to: &_| pack_links::with_crucible(&session, |c| kiln_launcher_lib::commands::pack::with_sources(&h.d, false, || {
        kiln_manage::crucible::put_on_server(&h.d, c, to, &published.version.id, Default::default(), &mut NoProgress)
    }));
    put(&to).unwrap_or_else(|e| panic!("the pack onto the server: {e:?}"));
    assert!(on_server(&to).contains(&"lantern 1.0.0".to_string()), "{:?}", on_server(&to));

    // that mod taken down: the Library still has its file, but the pack takes it onto no other server
    ctl("quarantine", json!({ "version": lantern.mv, "sha256": lantern.sha }));
    later(11 * MINUTE);
    let other = server(&h, "other");
    let e = put(&other).map(|_| on_server(&other)).expect_err("a pack brought a harmful mod onto a server");
    note(format!("the pack with a harmful mod, onto a server: {:?} {}", e.code, e.message));
    assert!(kiln_manage::modpack::linked::is_about(&e) && e.message.contains("lantern"), "{e:?}");
    assert!(on_server(&other).is_empty(), "{:?}", on_server(&other));
}

// ---- 10 -----------------------------------------------------------------------------------------------------------------

#[test]
#[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
fn s10_a_closed_site_reads_as_could_not_check() {
    let h = home();
    publish("oil-lamps", "1.0.0");
    h.install("oil-lamps");
    h.rows();
    let before = h.all_mods();
    let quiet = |what: &str| {
        later(11 * MINUTE);
        let checked = wait(updates::check(updates::UpdatesRequest { refresh: true, ..Default::default() }));
        assert!(checked.is_ok(), "{what}: an error pops up: {:?}", checked.err());
        let rows = wait(mod_updates::mod_updates_rows(h.gid(), h.pid.clone())).unwrap();
        assert!(offered(&rows).is_empty(), "{what}: {rows}");
        assert!(note_of(&rows, "oil-lamps").is_none_or(|n| n["pulled"].is_null() && n["gone"] != true), "{what}: {rows}");
        assert_eq!(h.all_mods(), before, "{what}: nothing the player has changes");
        let by_itself = mod_updates::by_itself(&h.d, h.gid().as_deref(), &h.pid, now(), &mut NoProgress);
        assert!(by_itself.is_ok(), "{what}: {:?}", by_itself.err());
        let look = h.look("kiln://crucible/mod/oil-lamps");
        assert_eq!(look["state"], "unchecked", "{what}: {look}");
    };
    // the real gate, shut
    ctl("restart", json!({ "gate": "closed" }));
    let since = mark();
    quiet("gate shut");
    let answers: std::collections::BTreeSet<String> = requests(since).0.iter().map(|r| format!("{} {} {}", r["side"].as_str().unwrap_or(""), r["status"], r["path"].as_str().unwrap_or(""))).collect();
    note(format!("a shut site answered: {answers:?}"));
    // and each answer such a site may give, whatever today's gate chooses
    ctl("restart", json!({}));
    for status in ["401", "403", "404", "302"] {
        ctl("fault", json!({ "side": "api", "match": ".", "kind": status, "times": 200 }));
        ctl("fault", json!({ "side": "cdn", "match": ".", "kind": status, "times": 200 }));
        quiet(status);
        ctl("clear", json!({}));
    }
}

// ---- 11 -----------------------------------------------------------------------------------------------------------------

/// The last check of the site, as the list shows it: what the engine keeps of it.
fn last_check(h: &Home) -> String {
    let connections = Connections::new(false).unwrap();
    if connections.client(&h.d).last_check().is_ok() { "passed".into() } else { "not passed".into() }
}

#[test]
#[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
fn s11_slow_down_a_broken_download_an_old_list_a_wrong_key_and_a_split_list() {
    let h = home();
    publish("oil-lamps", "1.0.0");
    h.install("oil-lamps");

    // 429 with Retry-After
    publish("oil-lamps", "1.1.0");
    later(11 * MINUTE);
    ctl("fault", json!({ "side": "api", "match": ".", "kind": "429", "retryAfter": 1800, "times": 50 }));
    ctl("fault", json!({ "side": "cdn", "match": ".", "kind": "429", "retryAfter": 1800, "times": 50 }));
    let since = mark();
    let rows = h.rows();
    assert!(!offers(&rows, "oil-lamps", "1.1.0"), "{rows}");
    let first = requests(since).0.len();
    assert!(first > 0);
    ctl("clear", json!({}));
    later(11 * MINUTE);
    let since = mark();
    h.rows();
    let asked: Vec<String> = requests(since).0.iter().map(|r| format!("{} {}", r["side"].as_str().unwrap_or(""), r["path"].as_str().unwrap_or(""))).collect();
    note(format!("eleven minutes into a half-hour wait it asked: {asked:?}"));
    assert!(asked.is_empty(), "asked again before the wait was over: {asked:?}");
    later(31 * MINUTE);
    let rows = h.rows();
    assert!(offers(&rows, "oil-lamps", "1.1.0"), "after the wait: {rows}");

    // a list somebody changed on its way: the right key's name on it, and a signature that does not fit
    publish("filler", "1.0.0");
    later(11 * MINUTE);
    ctl("fault", json!({ "side": "cdn", "match": "feed\\.json", "kind": "forge", "from": "\"v\":\"1.1.0\"", "to": "\"v\":\"7.7.7\"", "times": 9 }));
    let since = mark();
    let rows = h.rows();
    let look = h.look("kiln://crucible/mod/oil-lamps");
    ctl("clear", json!({}));
    assert!(requests(since).0.iter().any(|r| r["forged"] == true), "the forged list was read: {:?}", requests(since).0);
    note(format!("a forged list: {look}; last check {}", last_check(&h)));
    assert!(!offers(&rows, "oil-lamps", "7.7.7"), "a forged list is not used: {rows}");
    assert_ne!(look["state"], "found", "{look}");

    // the server dies in the middle of a download and comes back
    publish_spec(json!({ "slug": "big-lamps", "version": "1.0.0", "mods": [{ "id": "big-lamps", "big": 3_000_000 }] }));
    later(11 * MINUTE);
    let (token, view) = h.window("kiln://crucible/mod/big-lamps");
    ctl("fault", json!({ "side": "cdn", "match": "\\.(zip|kiln)$|/m/|/f/", "kind": "cut", "after": 1_000_000 }));
    let since = mark();
    let broken = h.press(token, false);
    note(format!("the cut download: {}", broken.as_ref().map(Value::to_string).unwrap_or_else(|e| e.message.clone())));
    if !h.mods().iter().any(|m| m.starts_with("big-lamps")) {
        let (token, view) = h.window("kiln://crucible/mod/big-lamps");
        assert_updated(&h.press(token, false).unwrap_or_else(|e| panic!("after it came back: {e:?}\n{view}")), &view);
    }
    assert!(h.mods().iter().any(|m| m.starts_with("big-lamps 1.0.0")), "{:?} {view}", h.mods());
    let ranges: Vec<String> = requests(since).0.iter().filter_map(|r| r["range"].as_str().map(str::to_string)).collect();
    note(format!("resumed with: {ranges:?}"));
    assert!(!ranges.is_empty(), "the download starts where it broke off: {:?}", requests(since).0);

    // the split list
    ctl("restart", json!({ "settings": { "CRUCIBLE_FEED_SPLIT_BYTES": "1024" } }));
    for n in 0..4 {
        publish(&format!("filler-{n}"), "1.0.0");
    }
    publish("oil-lamps", "1.2.0");
    let text = ctl("list", json!({}))["text"].as_str().unwrap_or_default().to_string();
    assert!(text.contains("shards"), "the list is split: {}", &text[..text.len().min(300)]);
    later(11 * MINUTE);
    let since = mark();
    let rows = h.rows();
    assert!(offers(&rows, "oil-lamps", "1.2.0"), "the split list is read: {rows}\n{:?}", requests(since).0);

    // the wrong key
    let spec = std::env::var("KILN_CRUCIBLE_DEV").unwrap();
    let pack_key = spec.split_whitespace().find_map(|p| p.strip_prefix("key=")).unwrap().to_string();
    let wrong: Vec<String> = spec.split_whitespace()
        .map(|p| if p.starts_with("catalog=") { format!("catalog={pack_key}") } else { p.to_string() }).collect();
    publish("oil-lamps", "1.3.0");
    later(11 * MINUTE);
    // SAFETY: one test in this process, no other thread reads the environment meanwhile
    unsafe { std::env::set_var("KILN_CRUCIBLE_DEV", wrong.join(" ")) };
    let rows = h.rows();
    assert!(!offers(&rows, "oil-lamps", "1.3.0"), "a list the key does not fit is not used: {rows}");
    let look = h.look("kiln://crucible/mod/oil-lamps");
    assert_ne!(look["state"], "found", "{look}");
    note(format!("with the wrong key: {}; last check {}", look, last_check(&h)));
    unsafe { std::env::set_var("KILN_CRUCIBLE_DEV", spec) };
    later(11 * MINUTE);
    let rows = h.rows();
    assert!(offers(&rows, "oil-lamps", "1.3.0"), "with the right key it is there: {rows}");

    // a list older than 48 hours, with the mod set to update by itself
    wait(mod_updates::mod_updates_set(json!({ "what": "automatic", "on": true }))).unwrap();
    wait(mod_updates::mod_updates_set(json!({ "what": "sharedToo", "on": true }))).unwrap();
    wait(mod_updates::mod_updates_set(json!({ "what": "mod", "kind": "kiln", "id": "oil-lamps", "choice": "automatic" }))).unwrap();
    later(49 * HOUR);
    clock_ahead(49 * HOUR);
    let rows = h.rows();
    let checked = last_check(&h);
    note(format!("a list 49 hours old: offered {:?}; last check {checked}", offered(&rows)));
    assert_eq!(checked, "not passed", "a list that old is no check");
    let report = mod_updates::by_itself(&h.d, h.gid().as_deref(), &h.pid, now() + 49 * 3600, &mut NoProgress).unwrap();
    assert!(!h.mods().contains(&"oil-lamps 1.3.0".to_string()), "nothing goes in by itself on an old list: {report}");
}

// ---- 12 -----------------------------------------------------------------------------------------------------------------

#[test]
#[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
fn s12_two_starts_of_the_same_link_make_one_install() {
    let h = home();
    publish("oil-lamps", "1.0.0");
    let link = "kiln://crucible/mod/oil-lamps";
    let since = mark();
    // two windows' worth of answers, then both buttons
    let (first, view) = h.window(link);
    let (second, _) = h.window(link);
    assert_updated(&h.press(first, false).unwrap(), &view);
    let again = h.press(second, false);
    note(format!("the second button: {}", again.as_ref().map(Value::to_string).unwrap_or_else(|e| e.message.clone())));
    assert_eq!(h.mods(), ["oil-lamps 1.0.0"]);
    assert_eq!(wait_counted(since, 1).len(), 1, "one install counted");
    let entries = h.history();
    assert_eq!(entries.len(), 1, "one install in the history: {entries:?}");
}

// ---- 13 -----------------------------------------------------------------------------------------------------------------

/// The site's list says the mod API a version needs, its record also the Kiln its own file asks for; and a file that asks
/// for more than the record says is still held against its own word.
#[test]
#[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
fn s13_a_mod_that_asks_for_a_newer_kiln_stays_out() {
    let h = home();
    let newer = ">=2.0.0-beta.1";
    let spec = |slug: &str, version: &str, unsaid: bool| json!({ "slug": slug, "version": version, "unsaid": unsaid, "mods": [{ "id": slug, "deps": { "kiln": newer } }] });
    let files = |since: u64| requests(since).0.iter().filter(|r| r["side"] == "cdn" && r["path"].as_str().is_some_and(|p| p.ends_with(".zip"))).count();

    // the record says it: so does the window, and nothing is downloaded
    publish_spec(spec("late-lamps", "1.0.0", false));
    publish("oil-lamps", "1.0.0");
    later(11 * MINUTE);
    let since = mark();
    let (_, view) = h.window("kiln://crucible/mod/late-lamps");
    assert_eq!((&view["row"], &view["needsKiln"]), (&json!("needs-kiln"), &json!(newer)), "{view}");
    assert!(view["has"].as_str().is_some_and(|v| v.starts_with("1.0.0")), "with the Kiln that is there: {view}");
    assert_eq!(files(since), 0);

    // an update the same way: the button's plan says it
    h.install("oil-lamps");
    publish_spec(spec("oil-lamps", "1.1.0", false));
    later(11 * MINUTE);
    let since = mark();
    assert!(offers(&h.rows(), "oil-lamps", "1.1.0"), "the list doesn't say it");
    let done = h.update(&["kiln/oil-lamps"]);
    note(format!("an update for a newer Kiln: {done}"));
    assert_eq!((h.mods(), files(since)), (vec!["oil-lamps 1.0.0".to_string()], 0));
    let needs = |rows: &Value| rows["blocked"].as_array().is_some_and(|b| b.iter().any(|b| b["id"] == "oil-lamps" && b["needsKiln"] == newer));
    let rows = h.rows();
    assert!(needs(&rows) && !offers(&rows, "oil-lamps", "1.1.0"), "from then on the row says it: {rows}");

    // only the file says it
    publish_spec(spec("sly-lamps", "1.0.0", true));
    later(11 * MINUTE);
    let link = "kiln://crucible/mod/sly-lamps";
    let (token, view) = h.window(link);
    assert_eq!(view["row"], "new", "nothing says it before the download: {view}");
    let since = mark();
    let done = h.press(token, false).unwrap();
    assert_eq!(files(since), 1, "{:?}", requests(since).0);
    assert_eq!((&done["outcomes"][0]["state"], &done["outcomes"][0]["error"]["detail"]["needsKiln"]), (&json!("failed"), &json!(newer)), "{done}");
    assert_eq!(h.mods(), ["oil-lamps 1.0.0"]);
    let (_, view) = h.window(link);
    assert_eq!((&view["row"], &view["needsKiln"]), (&json!("needs-kiln"), &json!(newer)), "from then on the window says it: {view}");
}

// ---- 14 -----------------------------------------------------------------------------------------------------------------

/// What a read answered; it must be the site's word of now.
fn data(answer: kiln_manage::Result<Value>) -> Value {
    let v = answer.unwrap();
    assert!(v["state"] == "ok" && v["asOf"].is_null() && v["trouble"].is_null(), "{v}");
    v["data"].clone()
}

/// A card's button, and how its task ended. -> (what the press came to, the task's result, the bytes told)
fn press_card(h: &Home, project: &str, target: mod_install::Target, stay: bool) -> (Value, Value, Vec<u64>) {
    let told = std::sync::Arc::new(std::sync::Mutex::new(Vec::new()));
    let keep = told.clone();
    let sink = kiln_launcher_lib::commands::app::Sink::Fn(std::sync::Arc::new(move |event: &str, v: Value| {
        if event == "kiln://mod-browse-bytes" {
            keep.lock().unwrap().push(v["done"].as_u64().unwrap());
        }
    }));
    let going = browse::press(&sink, &h.d, project, None, stay, target, h.gid()).unwrap();
    let going = serde_json::to_value(going).unwrap();
    let Some(task) = going["task"].as_str().map(str::to_string) else { return (going, Value::Null, Vec::new()) };
    let done = (0..600).find_map(|_| {
        let t = serde_json::to_value(wait(kiln_launcher_lib::commands::app::task_get(task.clone())).unwrap()).unwrap();
        if t["finished"].is_null() { std::thread::sleep(Duration::from_millis(100)); None } else { Some(t) }
    }).expect("the task ends");
    assert!(done["error"].is_null(), "{done}");
    let bytes = told.lock().unwrap().clone();
    (going, done["result"].clone(), bytes)
}

#[test]
#[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
fn s14_the_catalog_is_searched_opened_and_installed_from() {
    let h = home();
    let start = mark();
    ctl("seeds", json!({}));
    let first = publish_spec(json!({ "slug": "oil-lamps", "title": "Oil Lamps", "version": "1.0.0", "range": ">=0.2.0", "mods": [{ "id": "oil-lamps", "big": 3_000_000 }] }));
    publish_spec(json!({ "slug": "wall-lantern", "title": "Wall Lantern", "version": "1.0.0", "range": ">=0.2.0", "mods": [{ "id": "wall-lantern" }] }));
    publish_spec(json!({ "slug": "later-lamps", "title": "Later Lamps", "version": "1.0.0", "api": "99.0", "mods": [{ "id": "later-lamps" }] }));
    let me = || mod_install::Target::Profile { id: h.pid.clone() };
    let search = |q: Value| data(wait(browse::mod_browse_search(serde_json::from_value(q).unwrap(), Some(me()), h.gid(), None)));
    let slugs = |v: &Value| { let mut s: Vec<String> = v["mods"].as_array().unwrap().iter().map(|m| m["slug"].as_str().unwrap().to_string()).collect(); s.sort(); s };

    // nothing is asked before the first page asks
    assert!(requests(start).0.is_empty(), "{:?}", requests(start).0);
    assert_eq!(data(wait(browse::mod_browse_open())), json!({ "packs": true }));
    let lists = data(wait(browse::mod_browse_lists()));
    assert!(lists["kinds"].as_array().unwrap().len() >= 3 && !lists["categories"].as_array().unwrap().is_empty() && !lists["builds"].as_array().unwrap().is_empty(), "{lists}");
    let all = search(json!({}));
    assert_eq!(slugs(&all), ["later-lamps", "oil-lamps", "wall-lantern"], "{all}");
    let found = search(json!({ "q": "lantern", "sort": "relevance" }));
    assert_eq!(slugs(&found), ["wall-lantern"], "{found}");
    assert_eq!(slugs(&search(json!({ "q": "nothing like it" }))), Vec::<String>::new());
    // "Works with my Kiln": the profile's own
    let works = search(json!({ "works": true }));
    assert_eq!((slugs(&works), &works["works"]["api"]), (vec!["oil-lamps".to_string(), "wall-lantern".into()], &json!(kiln_manage::profile::KILN_API)), "{works}");
    // (a bare "0.2" loads on Kiln 1.0 too, and the site's filter says the same)
    publish_spec(json!({ "slug": "old-lamps", "title": "Old Lamps", "version": "1.0.0", "mods": [{ "id": "old-lamps" }] }));
    let bare = search(json!({ "works": true, "q": "old" }));
    assert_eq!(slugs(&bare), ["old-lamps"], "{bare}");
    let counts = data(wait(browse::mod_browse_facets(Default::default(), Some(me()), h.gid())));
    assert_eq!(counts["kinds"].as_array().unwrap().iter().find(|k| k["id"] == "kiln").map(|k| &k["count"]), Some(&json!(4)), "{counts}");

    // the project's page
    let card = all["mods"].as_array().unwrap().iter().find(|m| m["slug"] == "oil-lamps").unwrap();
    let project = card["id"].as_str().unwrap().to_string();
    let page = data(wait(browse::mod_browse_project(project.clone())));
    assert_eq!((&page["title"], &page["page"]), (&json!("Oil Lamps"), &json!("https://kiln.nexus/mods/oil-lamps")), "{page}");
    let versions = data(wait(browse::mod_browse_versions(project.clone(), Some(me()), h.gid(), None)));
    assert_eq!((&versions["versions"][0]["id"], &versions["versions"][0]["fit"]), (&json!(first.mv), &json!("compatible")), "{versions}");
    let version = data(wait(browse::mod_browse_version(first.mv.clone())));
    assert_eq!(version["changelog"], "Version 1.0.0.", "{version}");
    let changes = data(wait(browse::mod_browse_changelogs(project.clone(), None)));
    assert_eq!(changes["entries"][0]["changelog"], "Version 1.0.0.", "{changes}");

    // the card before, one press, and the card after
    data(wait(browse::mod_browse_check()));
    let mark = |p: &str| wait(browse::mod_browse_marks(vec![p.to_string()], me(), h.gid())).unwrap()["marks"][p].clone();
    assert_eq!((&mark(&project)["have"], &mark(&project)["offer"]["version"]), (&json!("none"), &json!("1.0.0")), "{}", mark(&project));
    let since = self::mark();
    let (going, result, bytes) = press_card(&h, &project, me(), false);
    assert_eq!(going["state"], "going", "{going}");
    assert_updated(&result, &going);
    assert_eq!(h.mods(), ["oil-lamps 1.0.0"]);
    assert!(bytes.len() >= 2 && bytes.windows(2).all(|w| w[0] < w[1]) && *bytes.last().unwrap() > 2_900_000, "{bytes:?}");
    assert_eq!(wait_counted(since, 1).len(), 1, "counted once");
    assert_eq!((&mark(&project)["have"], &mark(&project)["version"]), (&json!("installed"), &json!("1.0.0")), "{}", mark(&project));
    assert_eq!(press_card(&h, &project, me(), false).0["state"], "have");
    assert!(wait(browse::mod_browse_going()).unwrap().is_empty());
    let pages = serde_json::to_value(wait(browse::mod_browse_pages(me())).unwrap()).unwrap();
    assert_eq!(pages["kiln/oil-lamps"]["project"], json!(project), "{pages}");

    // one that needs a newer Kiln opens the window
    let later_lamps = all["mods"].as_array().unwrap().iter().find(|m| m["slug"] == "later-lamps").unwrap()["id"].as_str().unwrap().to_string();
    let (ask, ..) = press_card(&h, &later_lamps, me(), false);
    assert_eq!((&ask["state"], &ask["why"], &ask["link"]), (&json!("ask"), &json!("kiln"), &json!("kiln://crucible/mod/later-lamps")), "{ask}");
    assert_eq!(h.mods(), ["oil-lamps 1.0.0"]);

    // an update: the card says it, and this mod's window opens first, for a server and its players need the same version
    publish("oil-lamps", "1.1.0");
    later(11 * MINUTE);
    data(wait(browse::mod_browse_check()));
    let m = mark(&project);
    assert_eq!((&m["update"], &m["offer"]["version"], &m["version"]), (&json!(true), &json!("1.1.0"), &json!("1.0.0")), "{m}");
    let (ask, ..) = press_card(&h, &project, me(), false);
    assert_eq!((&ask["state"], &ask["why"]), (&json!("ask"), &json!("players")), "{ask}");
    h.install("oil-lamps");
    let m = mark(&project);
    assert_eq!((&m["update"], &m["version"]), (&json!(false), &json!("1.1.0")), "{m}");

    // installed to stay on that version
    let lantern = found["mods"][0]["id"].as_str().unwrap().to_string();
    let (_, result, _) = press_card(&h, &lantern, me(), true);
    assert_eq!(result["stays"], true, "{result}");
    publish("wall-lantern", "1.1.0");
    later(11 * MINUTE);
    data(wait(browse::mod_browse_check()));
    let m = mark(&lantern);
    assert_eq!((&m["stays"], &m["update"], &m["version"]), (&json!(true), &json!(false), &json!("1.0.0")), "{m}");

    // the site goes away: what it said stays readable, with its age, and nothing goes in
    ctl("fault", json!({ "side": "api", "match": "/mods", "kind": "503", "times": 50 }));
    let again = wait(browse::mod_browse_search(serde_json::from_value(json!({ "q": "lantern", "sort": "relevance" })).unwrap(), Some(me()), h.gid(), None)).unwrap();
    assert_eq!(slugs(&again["data"]), ["wall-lantern"], "{again}");
    ctl("clear", json!({}));
    note("searched, opened, installed, marked and updated from the catalog");
}

// ---- 15 -----------------------------------------------------------------------------------------------------------------

/// A public modpack "Evening" with the profile's `oil-lamps` as a link, as Pack Studio publishes one.
fn evening_pack(h: &Home) -> kiln_manage::crucible::publish::PublishResult {
    use kiln_manage::crucible::publish::{self as site_publish, PublishRequest};
    use kiln_manage::modpack::studio::{self, Visibility};
    let session = pack_links::session();
    let st = pack_links::pack(h, "Evening");
    let st = pack_links::link(h, &st, true);
    let mut source = st.source.clone();
    source.summary = Some("Lamps for a long evening.".into());
    let st = studio::save(&h.d, &st.dir, source).unwrap();
    let request = PublishRequest { version: "1.0.0".into(), visibility: Visibility::Public, attest: true, ..Default::default() };
    let done = pack_links::with_crucible(&session, |c| kiln_launcher_lib::commands::pack::with_sources(&h.d, false,
        || site_publish::publish(&h.d, c, &st.dir, &request, Some(&h.game), &mut NoProgress))).unwrap_or_else(|e| panic!("publish: {e:?}"));
    // public once its checks are done
    let public = (0..100).any(|_| {
        let now = pack_links::with_crucible(&session, |c| site_publish::set_visibility(&h.d, c, &st.dir, Visibility::Public, true)).unwrap();
        if !now.public { std::thread::sleep(Duration::from_millis(200)); }
        now.public
    });
    assert!(public, "still not public: {:?}", done.needs);
    done
}

#[test]
#[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
fn s15_a_modpack_is_found_opened_and_marked() {
    use kiln_manage::crucible::{self, Crucible};
    let h = home();
    publish("oil-lamps", "1.0.0");
    h.install("oil-lamps");
    let done = evening_pack(&h);

    let id = done.pack.id.clone();
    let list = || wait(browse::mod_browse_packs(serde_json::from_value(json!({ "q": "evening" })).unwrap(), None)).unwrap();
    let listed = list();
    assert_eq!(listed["state"], "ok", "{listed}");
    assert_eq!(listed["data"]["packs"][0]["id"], json!(id), "{listed}");
    assert_eq!((&listed["data"]["packs"][0]["mods"], &listed["data"]["next"]), (&json!(1), &Value::Null), "{listed}");
    let slug = listed["data"]["packs"][0]["slug"].as_str().unwrap().to_string();
    let pack = data(wait(browse::mod_browse_pack(slug)));
    assert_eq!((&pack["id"], &pack["newest"]["version"]), (&json!(id), &json!("1.0.0")), "{pack}");
    let versions = data(wait(browse::mod_browse_pack_versions(id.clone())));
    assert_eq!(versions[0]["id"], pack["newest"]["id"], "{versions}");

    // installed the way packs are: the card then leads to its profile
    assert!(wait(browse::mod_browse_pack_marks()).unwrap().is_empty());
    let (ep, t) = kiln_launcher_lib::commands::crucible::service().unwrap();
    let c = Crucible::new(&ep, t.as_ref(), "1.0.0");
    kiln_launcher_lib::commands::pack::with_sources(&h.d, false, || {
        let (pv, _) = crucible::preview(&h.d, &c, &done.pack.code, None).unwrap();
        let request = crucible::InstallRequest { target: pv.version.id.clone(), consent: true, play: Some(false), ..Default::default() };
        crucible::install(&h.d, &c, None, &request, pv.pack.owner.as_ref(), true, &mut NoProgress).unwrap();
    });
    let marks = serde_json::to_value(wait(browse::mod_browse_pack_marks()).unwrap()).unwrap();
    assert_eq!((&marks[&id][0]["version"], &marks[&id][0]["versionId"]), (&json!("1.0.0"), &pack["newest"]["id"]), "{marks}");
}

// ---- 16 -----------------------------------------------------------------------------------------------------------------

#[test]
#[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
fn s16_one_press_puts_a_mod_on_a_server_and_updates_it() {
    let h = home();
    let to = server(&h, "local");
    let on = || mod_install::Target::Server { id: "local".into() };
    let alone = |version: &str| publish_spec(json!({ "slug": "night-bell", "version": version, "side": "server", "mods": [{ "id": "night-bell" }] }));
    let first = alone("1.0.0");
    publish("oil-lamps", "1.0.0");
    data(wait(browse::mod_browse_check()));
    let id = |slug: &str| data(wait(browse::mod_browse_project(slug.to_string())))["id"].as_str().unwrap().to_string();
    let (bell, lamps) = (id("night-bell"), id("oil-lamps"));
    let mark = |p: &str| wait(browse::mod_browse_marks(vec![p.to_string()], on(), h.gid())).unwrap()["marks"][p].clone();
    assert_eq!(mark(&bell)["have"], "none", "{}", mark(&bell));

    let since = self::mark();
    let (going, result, _) = press_card(&h, &bell, on(), false);
    assert_eq!(going["state"], "going", "{going}");
    assert!(!result["added"].is_null(), "{result}");
    assert_eq!(on_server(&to), ["night-bell 1.0.0"]);
    assert!(h.mods().is_empty(), "nothing goes into the profile");
    assert_eq!(wait_counted(since, 1).len(), 1, "counted once");
    let m = mark(&bell);
    assert_eq!((&m["have"], &m["versionId"]), (&json!("installed"), &json!(first.mv)), "{m}");
    assert_eq!(press_card(&h, &bell, on(), false).0["state"], "have");
    // its players need the same version of this one: the window says so first
    let (ask, ..) = press_card(&h, &lamps, on(), false);
    assert_eq!((&ask["state"], &ask["why"]), (&json!("ask"), &json!("players")), "{ask}");

    alone("1.1.0");
    later(11 * MINUTE);
    data(wait(browse::mod_browse_check()));
    assert_eq!(mark(&bell)["update"], true, "{}", mark(&bell));
    let (going, result, _) = press_card(&h, &bell, on(), false);
    assert_updated(&result, &going);
    assert_eq!(on_server(&to), ["night-bell 1.1.0"]);
    assert_eq!(mark(&bell)["update"], false, "{}", mark(&bell));
}

// ---- 17 -----------------------------------------------------------------------------------------------------------------

#[test]
#[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
fn s17_presses_at_the_same_time_and_a_canceled_one() {
    use kiln_launcher_lib::commands::app::{Sink, task_cancel, task_get};
    let h = home();
    let lamp = |slug: &str, title: &str| {
        publish_spec(json!({ "slug": slug, "title": title, "version": "1.0.0", "range": ">=0.2.0", "mods": [{ "id": slug, "big": 3_000_000 }] }));
    };
    lamp("red-lamp", "Red Lamp");
    lamp("blue-lamp", "Blue Lamp");
    let me = || mod_install::Target::Profile { id: h.pid.clone() };
    let all = data(wait(browse::mod_browse_search(Default::default(), Some(me()), h.gid(), None)));
    let id = |slug: &str| all["mods"].as_array().unwrap().iter().find(|m| m["slug"] == slug).unwrap()["id"].as_str().unwrap().to_string();
    let press = |project: &str| {
        let sink = Sink::Fn(std::sync::Arc::new(|_: &str, _: Value| {}));
        let going = serde_json::to_value(browse::press(&sink, &h.d, project, None, false, me(), h.gid()).unwrap()).unwrap();
        going["task"].as_str().unwrap_or_else(|| panic!("{going}")).to_string()
    };
    let ended = |task: &str| {
        (0..600).find_map(|_| {
            let t = serde_json::to_value(wait(task_get(task.to_string())).unwrap()).unwrap();
            if t["finished"].is_null() { std::thread::sleep(Duration::from_millis(100)); None } else { Some(t) }
        }).expect("the task ends")
    };
    let (red, blue) = (id("red-lamp"), id("blue-lamp"));

    // canceled while it runs: nothing of it is in, nothing is left running, nothing is counted
    let since = mark();
    let task = press(&red);
    wait(task_cancel(task.clone())).unwrap();
    let done = ended(&task);
    assert_eq!(done["state"], "canceled", "{done}");
    assert!(h.mods().is_empty(), "{:?}", h.mods());
    assert!(wait(browse::mod_browse_going()).unwrap().is_empty());

    // two mods at once, one of them pressed twice at the same moment: two tasks, and both mods are in
    let (one, two, other) = std::thread::scope(|s| {
        let (a, b, c) = (s.spawn(|| press(&red)), s.spawn(|| press(&red)), s.spawn(|| press(&blue)));
        (a.join().unwrap(), b.join().unwrap(), c.join().unwrap())
    });
    assert_eq!(one, two);
    assert_ne!(one, other);
    for task in [&one, &other] {
        let done = ended(task);
        assert_updated(&done["result"], &done);
    }
    let mut mods = h.mods();
    mods.sort();
    assert_eq!(mods, ["blue-lamp 1.0.0", "red-lamp 1.0.0"]);
    assert_eq!(wait_counted(since, 2).len(), 2, "each counted once, the canceled one not");
    assert!(wait(browse::mod_browse_going()).unwrap().is_empty());
}

// ---- 18 -----------------------------------------------------------------------------------------------------------------

/// One call of a page, as the window's `invoke` takes it; the page's profile stands for this PC's.
fn page_asks(h: &Home, command: &str, a: &Value, sink: &kiln_launcher_lib::commands::app::Sink) -> Result<Value, kiln_manage::Error> {
    fn arg<T: serde::de::DeserializeOwned>(a: &Value, name: &str) -> T {
        serde_json::from_value(a[name].clone()).unwrap_or_else(|e| panic!("{name}: {e} in {a}"))
    }
    fn out(v: impl serde::Serialize) -> Result<Value, kiln_manage::Error> {
        Ok(serde_json::to_value(v).unwrap())
    }
    let target = || arg::<Option<mod_install::Target>>(a, "target").map(|t| match t {
        mod_install::Target::Profile { .. } => mod_install::Target::Profile { id: h.pid.clone() },
        server => server,
    });
    match command {
        "mod_browse_open" => wait(browse::mod_browse_open()),
        "mod_browse_feedback" => wait(browse::mod_browse_feedback(arg(a, "project"), arg(a, "report"))),
        "mod_browse_lists" => wait(browse::mod_browse_lists()),
        "mod_browse_search" => wait(browse::mod_browse_search(arg(a, "query"), target(), h.gid(), arg(a, "cursor"))),
        "mod_browse_facets" => wait(browse::mod_browse_facets(arg(a, "query"), target(), h.gid())),
        "mod_browse_project" => wait(browse::mod_browse_project(arg(a, "project"))),
        "mod_browse_versions" => wait(browse::mod_browse_versions(arg(a, "project"), target(), h.gid(), arg(a, "cursor"))),
        "mod_browse_version" => wait(browse::mod_browse_version(arg(a, "version"))),
        "mod_browse_changelogs" => wait(browse::mod_browse_changelogs(arg(a, "project"), arg(a, "cursor"))),
        "mod_browse_packs" => wait(browse::mod_browse_packs(arg(a, "query"), arg(a, "cursor"))),
        "mod_browse_pack" => wait(browse::mod_browse_pack(arg(a, "pack"))),
        "mod_browse_pack_versions" => wait(browse::mod_browse_pack_versions(arg(a, "pack"))),
        "mod_browse_check" => wait(browse::mod_browse_check()),
        "mod_browse_marks" => wait(browse::mod_browse_marks(arg(a, "projects"), target().expect("a target"), h.gid())),
        "mod_browse_pack_marks" => out(wait(browse::mod_browse_pack_marks())?),
        "mod_browse_pages" => out(wait(browse::mod_browse_pages(target().expect("a target")))?),
        "mod_browse_going" => out(wait(browse::mod_browse_going())?),
        "mod_browse_install" => out(browse::press(sink, &h.d, &arg::<String>(a, "project"), arg(a, "version"), arg(a, "stay"), target().expect("a target"), h.gid())?),
        "mod_install_look" => out(wait(mod_install::mod_install_look(arg(a, "link")))?),
        "mod_install_view" => wait(mod_install::mod_install_view(arg(a, "token"), target().expect("a target"), h.gid(), arg(a, "optional"))),
        "mod_install_start" => {
            let stay = mod_install::stay_version(arg(a, "token"), arg(a, "stay"))?;
            let plan = mod_install::profile_plan(arg(a, "token"), h.pid.clone(), arg(a, "confirmed"))?;
            let (dirs, game) = (h.d.clone(), h.gid());
            out(kiln_launcher_lib::commands::app::spawn_task_to(sink, "mod_install", "Installing".into(), move |p| {
                mod_updates::with_ctx(&dirs, game.as_deref(), &mod_updates::running_or_starting, |ctx| mod_updates::bring(ctx, &plan(ctx)?, None, stay.as_deref(), p))
            }))
        }
        "crucible_open" => out(wait(kiln_launcher_lib::commands::crucible::crucible_open(None, arg(a, "target")))?),
        "mod_updates_set" => wait(mod_updates::mod_updates_set(arg(a, "change"))),
        "mod_install_picture" => out(wait(mod_install::mod_install_picture(arg(a, "token")))?),
        "mod_install_close" => out(wait(mod_install::mod_install_close(arg(a, "token")))?),
        // what the browser's side of the run asks for itself
        "run_mods" => out(h.mods()),
        "run_publish" => {
            publish_spec(a.clone());
            later(11 * MINUTE);
            Ok(Value::Null)
        }
        "run_later" => {
            // (what the pages asked for was asked that much longer ago)
            for kept in std::fs::read_dir(kiln_manage::updates::root_of(&h.d).join("crucible").join("browse")).unwrap() {
                age(&kept.unwrap().path(), arg::<i64>(a, "minutes") * MINUTE, &["checked"]);
            }
            Ok(Value::Null)
        }
        "run_fault" => Ok(ctl("fault", a.clone())),
        "run_clear" => Ok(ctl("clear", json!({}))),
        other => panic!("a page asked {other}, which this run does not answer"),
    }
}

/// The pages themselves, in a browser, over the commands and the local site: `site-e2e.mjs --page` starts
/// launcher/tests/site-browse-real.spec.ts, whose calls come in here.
#[test]
#[ignore = "needs the local site: launcher/scripts/site-e2e.mjs --page"]
fn s18_the_pages_themselves_over_the_real_commands() {
    use std::sync::{Arc, Mutex};
    let h = home();
    ctl("seeds", json!({}));
    publish("oil-lamps", "1.0.0");
    h.install("oil-lamps");
    evening_pack(&h);
    publish_spec(json!({ "slug": "wall-lantern", "title": "Wall Lantern", "version": "0.9.0", "range": ">=0.2.0", "mods": [{ "id": "wall-lantern" }] }));
    publish_spec(json!({ "slug": "wall-lantern", "title": "Wall Lantern", "version": "1.0.0", "range": ">=0.2.0", "mods": [{ "id": "wall-lantern", "big": 3_000_000 }] }));
    publish_spec(json!({ "slug": "lamp-clock", "title": "Lamp Clock", "version": "1.0.0", "range": ">=0.2.0", "side": "client", "mods": [{ "id": "lamp-clock" }] }));
    publish_spec(json!({ "slug": "later-lamps", "title": "Later Lamps", "version": "1.0.0", "api": "99.0", "mods": [{ "id": "later-lamps" }] }));
    publish_spec(json!({ "slug": "fancy-lamps", "title": "Fancy Lamps", "version": "1.0.0", "mods": [{ "id": "fancy-lamps", "deps": { "wall-lantern": ">=0.9.0" } }] }));
    later(11 * MINUTE);

    let events = Arc::new(Mutex::new(Vec::<Value>::new()));
    let keep = events.clone();
    let sink = kiln_launcher_lib::commands::app::Sink::Fn(Arc::new(move |event: &str, payload: Value| {
        keep.lock().unwrap().push(json!({ "event": event, "payload": payload }));
    }));
    let door = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
    let at = door.local_addr().unwrap().to_string();
    let h = Arc::new(h);
    std::thread::spawn(move || for c in door.incoming() {
        let (h, sink, events) = (h.clone(), sink.clone(), events.clone());
        std::thread::spawn(move || {
            let mut c = c.unwrap();
            let mut read = std::io::BufReader::new(c.try_clone().unwrap());
            let mut length = 0;
            loop {
                let mut line = String::new();
                if std::io::BufRead::read_line(&mut read, &mut line).unwrap() == 0 || line == "\r\n" { break; }
                if let Some(n) = line.to_ascii_lowercase().strip_prefix("content-length:") { length = n.trim().parse().unwrap(); }
            }
            let mut body = vec![0; length];
            read.read_exact(&mut body).unwrap();
            let ask: Value = serde_json::from_slice(&body).unwrap();
            let said = match ask["command"].as_str().unwrap() {
                "run_events" => json!({ "ok": events.lock().unwrap().iter().skip(ask["args"]["since"].as_u64().unwrap() as usize).cloned().collect::<Vec<_>>() }),
                command => match page_asks(&h, command, &ask["args"], &sink) {
                    Ok(v) => json!({ "ok": v }),
                    Err(e) => json!({ "error": e }),
                },
            }.to_string();
            write!(c, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{said}", said.len()).unwrap();
        });
    });
    let run = ctl("page", json!({ "at": at }));
    note(run["out"].as_str().unwrap_or_default().lines().filter(|l| l.contains('\u{2713}') || l.contains("passed")).map(str::trim).collect::<Vec<_>>().join(" | "));
    assert_eq!(run["code"], 0, "{}", run["out"].as_str().unwrap_or_default());
}

// ---- 19 -----------------------------------------------------------------------------------------------------------------

/// The window's optional files: `+` before one that is ticked, `*` after one that is there.
fn files_of(view: &Value) -> Vec<String> {
    view["optional"].as_array().unwrap_or_else(|| panic!("no list: {view}")).iter()
        .map(|f| format!("{}{}{}", if f["ticked"] == true { "+" } else { "" }, f["title"].as_str().unwrap(), if f["have"] == true { "*" } else { "" })).collect()
}
/// What the window sends for these ticks.
fn ticks(view: &Value, titles: &[&str]) -> Option<Vec<String>> {
    Some(titles.iter().map(|t| view["optional"].as_array().unwrap().iter().find(|f| f["title"] == *t).unwrap_or_else(|| panic!("no {t}: {view}"))["id"]
        .as_str().unwrap().to_string()).collect())
}
/// The window over `slug` with these files ticked and no other, and its button.
fn choose(h: &Home, slug: &str, titles: &[&str]) {
    let (token, view) = h.window(&format!("kiln://crucible/mod/{slug}"));
    let target = mod_install::Target::Profile { id: h.pid.clone() };
    let view = wait(mod_install::mod_install_view(token, target, h.gid(), ticks(&view, titles))).unwrap();
    let done = h.press(token, false).unwrap_or_else(|e| panic!("{slug} with {titles:?}: {e:?}\nview {view}"));
    assert_updated(&done, &view);
}

#[test]
#[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
fn s19_optional_files_are_ticked_kept_through_updates_and_put_on_a_server() {
    let h = home();
    let chimes = |v: &str| json!({ "name": format!("wind-chimes-{v}.zip"), "title": "Wind chimes", "about": "Soft bells for every porch.", "version": v,
        "mods": [{ "id": "wind-chimes", "deps": { "lamp-set": ">=1.0.0" } }] });
    let dawn = |v: &str| json!({ "name": format!("dawn-{v}.zip"), "title": "Dawn", "version": v, "mods": [{ "id": "dawn-lamps" }] });
    let set = |v: &str, optional: Vec<Value>| json!({ "slug": "lamp-set", "version": v, "mods": [{ "id": "lamp-set" }], "optional": optional });
    let night = json!({ "name": "lamp-night-1.0.0.zip", "mods": [{ "id": "night-lamps" }, { "id": "night-stars" }] });
    let spec = set("1.0.0", vec![chimes("1.0.0"), night, json!({ "name": "patterns.zip" })]);
    let first = published(ctl("publish", spec));

    // the site's own record: two files Kiln installs, one with its title and one with its name, and one by hand
    let since = mark();
    let (_, view) = h.window("kiln://crucible/mod/lamp-set");
    assert_eq!(files_of(&view), ["Wind chimes", "lamp-night-1.0.0.zip"], "{view}");
    assert_eq!((&view["byHand"], &view["unknownFiles"], &view["optional"][0]["about"]), (&json!(true), &json!(false), &json!("Soft bells for every porch.")));
    choose(&h, "lamp-set", &["Wind chimes"]);
    assert_eq!(h.mods(), ["lamp-set 1.0.0", "wind-chimes 1.0.0"], "the main file and the ticked one");
    assert_eq!((h.history().len(), wait_counted(since, 1).len()), (1, 1), "one change, counted once");

    // its author gives the other file a title: the record changes under the same version, and the launcher reads it anew
    let changed = ctl("describe", json!({ "slug": "lamp-set", "version": first.mv, "files": [{ "name": "lamp-night-1.0.0.zip", "title": "Night lights" }] }));
    note(format!("the record after the new title: {changed}"));
    later(11 * MINUTE);
    let (_, view) = h.window("kiln://crucible/mod/lamp-set");
    assert_eq!(files_of(&view), ["+Wind chimes*", "Night lights"], "{view}");
    assert_eq!(view["nothing"], true, "as it is there now: {view}");

    // an update takes the chosen file along, and no new one
    publish_spec(set("1.1.0", vec![chimes("1.1.0"), dawn("1.1.0")]));
    later(11 * MINUTE);
    let rows = h.rows();
    assert!(offers(&rows, "lamp-set", "1.1.0"), "the row says Update: {rows}");
    assert_updated(&h.update(&["kiln/lamp-set"]), &rows);
    let both = ["lamp-set 1.1.0", "wind-chimes 1.1.0"];
    assert_eq!(h.mods(), both);

    // later in the window: one more, one less, and Undo
    choose(&h, "lamp-set", &["Dawn"]);
    assert_eq!(h.mods(), ["dawn-lamps 1.1.0", "lamp-set 1.1.0"]);
    h.undo(h.latest()).unwrap();
    assert_eq!(h.mods(), both);

    // the new version no longer has it: it leaves with the update, and Undo brings it back
    publish_spec(set("1.2.0", vec![dawn("1.2.0")]));
    later(11 * MINUTE);
    let rows = h.rows();
    let done = h.update(&["kiln/lamp-set"]);
    note(format!("the update that takes it out: {done}"));
    assert_updated(&done, &rows);
    assert_eq!(h.mods(), ["lamp-set 1.2.0"]);
    h.undo(h.latest()).unwrap();
    assert_eq!(h.mods(), both);

    // on a server
    let to = server(&h, "server");
    let view = onto_with(&h, &to, "lamp-set", &["Dawn"]);
    assert_eq!(files_of(&view), ["+Dawn"], "{view}");
    assert_eq!(on_server(&to), ["dawn-lamps 1.2.0", "lamp-set 1.2.0"]);
    assert_eq!(h.mods(), both, "the profile stays as it was");
}

// ---- 20 -----------------------------------------------------------------------------------------------------------------

/// What this PC keeps of its shares: the record, and the owner key of a link shared without an account.
fn kept_shares(h: &Home) -> Vec<(PathBuf, Vec<u8>)> {
    let at = h.d.root.join("crucible");
    let keys = std::fs::read_dir(at.join("owners")).into_iter().flatten().flatten().map(|e| e.path()).filter(|p| p.is_file());
    std::iter::once(at.join("shared.json")).chain(keys).map(|p| { let bytes = std::fs::read(&p).unwrap(); (p, bytes) }).collect()
}

#[test]
#[ignore = "needs the local site: launcher/scripts/site-e2e.mjs"]
fn s20_a_shared_pack_is_deleted_by_who_shared_it_and_shared_as_a_new_one() {
    use kiln_manage::crucible::{self, delete::delete_shared, Crucible, ShareRequest};
    use kiln_manage::modpack::studio::Visibility;
    let h = home();
    publish("oil-lamps", "1.0.0");
    h.install("oil-lamps");
    let (ep, t) = kiln_launcher_lib::commands::crucible::service().unwrap();
    let share = |c: &Crucible| kiln_launcher_lib::commands::pack::with_sources(&h.d, false, || crucible::share(&h.d, c,
        &ShareRequest { profile: h.pid.clone(), ..Default::default() }, Some(&h.game), &mut NoProgress))
        .unwrap_or_else(|e| panic!("share: {e:?}"));
    let why = |e: &kiln_manage::Error| e.detail.as_ref().and_then(|d| d["delete"].as_str()).unwrap_or("-").to_string();
    // without an account (this PC's key), then signed in
    for session in [None, Some(pack_links::session())] {
        let c = Crucible::new(&ep, t.as_ref(), "1.0.0").with_session(session.clone());
        let first = share(&c);
        assert_eq!(first.pack.owner.as_ref().is_some_and(|o| o.id.is_empty()), session.is_none(), "whose it is: {:?}", first.pack.owner);
        pack_links::friend_tries(&h, &first.pack.code).unwrap_or_else(|e| panic!("the code opens: {e:?}"));
        if session.is_some() {
            // asked about as a public pack, but it is link only: nothing is deleted, and the record says how it is
            let e = delete_shared(&h.d, &c, &h.pid, &first.pack.id, Visibility::Public).expect_err("another visibility than it has");
            assert_eq!((why(&e).as_str(), e.detail.as_ref().and_then(|d| d["visibility"].as_str())), ("changed", Some("link")), "{e:?}");
            // another account is told nothing of it
            let other = ctl("session", json!({ "name": "Stranger" }))["session"].as_str().unwrap().to_string();
            let e = delete_shared(&h.d, &Crucible::new(&ep, t.as_ref(), "1.0.0").with_session(Some(other)), &h.pid, &first.pack.id, Visibility::Link).expect_err("another account");
            assert_eq!(why(&e), "notFound", "{e:?}");
            assert!(crucible::shared(&h.d, &h.pid).unwrap().is_some(), "still shared");
        }
        let kept = kept_shares(&h);
        delete_shared(&h.d, &c, &h.pid, &first.pack.id, Visibility::Link).unwrap_or_else(|e| panic!("delete: {e:?}"));
        assert!(crucible::shared(&h.d, &h.pid).unwrap().is_none(), "the share is forgotten");
        let e = pack_links::friend_tries(&h, &first.pack.code).expect_err("the code of a deleted pack");
        note(format!("the code afterwards: {:?} {}", e.code, e.message));
        // the first answer got lost: this PC still knows the share, and the site says it is gone
        for (path, bytes) in kept { std::fs::write(path, bytes).unwrap(); }
        delete_shared(&h.d, &c, &h.pid, &first.pack.id, Visibility::Link).unwrap_or_else(|e| panic!("deleted already: {e:?}"));
        assert!(crucible::shared(&h.d, &h.pid).unwrap().is_none());

        let next = share(&c);
        assert_ne!((&next.pack.id, &next.pack.code), (&first.pack.id, &first.pack.code), "a new link");
        pack_links::friend_tries(&h, &next.pack.code).unwrap_or_else(|e| panic!("the new code opens: {e:?}"));
        delete_shared(&h.d, &c, &h.pid, &next.pack.id, Visibility::Link).unwrap_or_else(|e| panic!("delete again: {e:?}"));
    }
}
