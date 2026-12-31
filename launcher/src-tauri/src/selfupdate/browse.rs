//! kiln.nexus's catalog in the launcher (kiln_mod_updates::crucible::site::{browse, updates::marks, at_once}): what the
//! pages show, what the player's profile or server has of it, and an install at one press. Direct builds only, like the
//! rest of mod updates. The page's side is src/modInstall/site/browse/api.ts.
//!
//! - Reads: each question is one request, however many pages ask it, and a newer question of its lane ends the wait for
//!   the older one ([`Flights`]). Nothing is asked before a page asks.
//! - Marks: from this PC alone.
//! - A press looks, views and plans as the install window does (mod_install.rs). What needs an answer opens that window;
//!   the rest goes in as a task of its own, which goes on when the page closes.

use super::mod_install::{self, Target};
use super::mod_updates::{bring, for_preview, kiln_for, running_or_starting, with_ctx};
use super::site::{Connections, chosen_with, count};
use kiln_launcher_lib::commands::TaskId;
use kiln_launcher_lib::commands::app::{Sink, launcher_log, spawn_task_to, to_value};
use kiln_launcher_lib::state::{blocking, dirs};
use kiln_manage::paths::DataDirs;
use kiln_manage::server::{add, instance};
use kiln_manage::task::Progress;
use kiln_manage::{Error, ErrorCode};
use kiln_mod_updates::apply::Ctx;
use kiln_mod_updates::apply::server::Live;
use kiln_mod_updates::choice::{self, Choice};
use kiln_mod_updates::crucible::site::at_once::{self, Ask, Press};
use kiln_mod_updates::crucible::site::browse::{PackQuery, Query, Question, Read, Trouble, Works};
use kiln_mod_updates::crucible::site::flights::{Flights, Landed};
use kiln_mod_updates::crucible::site::install::{self, Found, Looked};
use kiln_mod_updates::crucible::site::updates::Site;
use kiln_mod_updates::crucible::site::updates::marks::{self, At, Marks, ModPage, PackMark};
use kiln_mod_updates::crucible::site::{Client, Failure, ModLink, SITE_API, Unavailable, server};
use serde::Serialize;
use serde_json::{Value, json};
use std::collections::BTreeMap;
use std::sync::{LazyLock, Mutex};
use std::time::{Duration, Instant};
use tauri::AppHandle;

/// The commands of this file (their names on the page's side: src/modInstall/site/browse/api.ts).
pub(crate) const COMMANDS: &[&str] = &[
    "mod_browse_open",
    "mod_browse_feedback",
    "mod_browse_lists",
    "mod_browse_search",
    "mod_browse_facets",
    "mod_browse_project",
    "mod_browse_versions",
    "mod_browse_version",
    "mod_browse_changelogs",
    "mod_browse_packs",
    "mod_browse_pack",
    "mod_browse_pack_versions",
    "mod_browse_check",
    "mod_browse_marks",
    "mod_browse_pack_marks",
    "mod_browse_pages",
    "mod_browse_install",
    "mod_browse_going",
];

/// Dispatches a Tauri invoke for one of [`COMMANDS`].
pub(crate) fn invoke(invoke: tauri::ipc::Invoke<tauri::Wry>) -> bool {
    fn call(handler: impl FnOnce(tauri::ipc::Invoke<tauri::Wry>) -> bool, invoke: tauri::ipc::Invoke<tauri::Wry>) -> bool {
        handler(invoke)
    }
    call(tauri::generate_handler![
        mod_browse_open,
        mod_browse_feedback,
        mod_browse_lists,
        mod_browse_search,
        mod_browse_facets,
        mod_browse_project,
        mod_browse_versions,
        mod_browse_version,
        mod_browse_changelogs,
        mod_browse_packs,
        mod_browse_pack,
        mod_browse_pack_versions,
        mod_browse_check,
        mod_browse_marks,
        mod_browse_pack_marks,
        mod_browse_pages,
        mod_browse_install,
        mod_browse_going,
    ], invoke)
}

/// GET when reading permission, POST only when the player explicitly submits the form.
#[tauri::command]
pub async fn mod_browse_feedback(project: String, report: Option<kiln_launcher_lib::commands::crucible::ModBug>) -> Result<Value, Error> {
    blocking(move || kiln_launcher_lib::commands::crucible::mod_feedback(SITE_API, &project, report)).await
}

/// The kind of the task of an install from a card.
const TASK: &str = "mod_browse_install";
/// The bytes of such a download as they come.
const BYTES: &str = "kiln://mod-browse-bytes";
/// The most projects one page asks marks for.
const MAX_MARKS: usize = 200;

// ---------------------------------------------------------------------------------------------- reads

static READS: LazyLock<Flights<Result<Value, Error>>> = LazyLock::new(Flights::default);

fn failed(trouble: Trouble) -> Value {
    json!({ "state": "failed", "trouble": trouble })
}

fn closed() -> Trouble {
    Failure::Unavailable(Unavailable::NoCatalog).into()
}

fn answered<T: Serialize>(read: Read<T>) -> Result<Value, Error> {
    Ok(match read {
        Ok(got) => json!({ "state": "ok", "data": to_value(got.data)?, "asOf": got.as_of, "trouble": got.trouble }),
        Err(trouble) => failed(trouble),
    })
}

/// One question to the site. `key` tells it from every other.
async fn ask(lane: Option<&'static str>, key: String, work: impl FnOnce(&Site) -> Result<Value, Error> + Send + 'static) -> Result<Value, Error> {
    blocking(move || {
        let dirs = dirs()?;
        let landed = READS.ask(lane, &key, move || match Connections::new(false) {
            Some(connections) => work(&connections.site(&dirs)),
            None => Ok(failed(closed())),
        });
        match landed {
            Landed::Answer(answer) => answer,
            Landed::Canceled => Ok(json!({ "state": "canceled" })),
            Landed::Lost => Err(Error::new(ErrorCode::Internal, "The catalog's request ended without an answer (a bug; see launcher.log).")),
        }
    })
    .await
}

async fn read<T: Serialize>(lane: Option<&'static str>, key: String, work: impl FnOnce(&Client) -> Read<T> + Send + 'static) -> Result<Value, Error> {
    ask(lane, key, move |site| answered(work(site.client()))).await
}

/// Calls `f` with the target as the marks read it.
fn at<T>(target: &Target, f: impl FnOnce(&At) -> Result<T, Error>) -> Result<T, Error> {
    match target {
        Target::Profile { id } => f(&At::Profile(id)),
        Target::Server { id } => f(&At::Server(&Live::new(instance::get(id)?))),
    }
}

/// The target's own Kiln, for "Works with my Kiln". None: it was not asked for, or it cannot be told.
async fn works(wanted: bool, target: Option<Target>, game_id: Option<String>) -> Result<Option<Works>, Error> {
    let Some(target) = target.filter(|_| wanted) else { return Ok(None) };
    blocking(move || with_ctx(&dirs()?, game_id.as_deref(), &for_preview, |ctx| Ok(at(&target, |at| Ok(marks::kiln_of(ctx, at))).ok().flatten()))).await
}

#[tauri::command]
pub async fn mod_browse_open() -> Result<Value, Error> {
    ask(None, "open".into(), |site| Ok(match site.client().browse_open() {
        Ok(packs) => json!({ "state": "ok", "data": { "packs": packs }, "asOf": null, "trouble": null }),
        Err(trouble) => failed(trouble),
    }))
    .await
}

#[tauri::command]
pub async fn mod_browse_lists() -> Result<Value, Error> {
    read(None, "lists".into(), |c| c.browse_lists()).await
}

#[tauri::command]
pub async fn mod_browse_search(query: Query, target: Option<Target>, game_id: Option<String>, cursor: Option<String>) -> Result<Value, Error> {
    let kiln = works(query.works && cursor.is_none(), target, game_id).await?;
    let asked = query.page(kiln, cursor.as_deref())?;
    read(Some("search"), key("search", &asked), move |c| c.browse(&asked)).await
}

/// (The same addresses may be asked with another Kiln of the same mod API: the answer names it.)
fn key(what: &str, asked: &Question) -> String {
    format!("{what} {} {}", asked.kiln().unwrap_or_default(), asked.key())
}

#[tauri::command]
pub async fn mod_browse_facets(query: Query, target: Option<Target>, game_id: Option<String>) -> Result<Value, Error> {
    let kiln = works(query.works, target, game_id).await?;
    let asked = query.counts(kiln)?;
    read(Some("facets"), key("facets", &asked), move |c| c.browse_counts(&asked)).await
}

#[tauri::command]
pub async fn mod_browse_project(project: String) -> Result<Value, Error> {
    read(None, format!("project {project}"), move |c| c.browse_project(&project)).await
}

/// A line of the versions, with whether it fits the target's Kiln.
#[derive(Serialize)]
struct Line {
    #[serde(flatten)]
    line: kiln_mod_updates::crucible::site::browse::VersionLine,
    fit: kiln_manage::updates::status::Compatibility,
}

#[tauri::command]
pub async fn mod_browse_versions(project: String, target: Option<Target>, game_id: Option<String>, cursor: Option<String>) -> Result<Value, Error> {
    let asked = format!("versions {project} {} {} {}", target.as_ref().map(Target::key).unwrap_or_default(), game_id.as_deref().unwrap_or_default(),
        cursor.as_deref().unwrap_or_default());
    ask(None, asked, move |site| {
        let got = match site.client().browse_versions(&project, cursor.as_deref()) {
            Ok(got) => got,
            Err(trouble) => return Ok(failed(trouble)),
        };
        let shorts: Vec<_> = got.data.versions.iter().map(|v| &v.about).collect();
        let fits = with_ctx(site.client().dirs(), game_id.as_deref(), &for_preview, |ctx| match &target {
            // (a target that cannot be read says nothing about any version)
            Some(target) => at(target, |at| Ok(marks::fits(ctx, site, Some(at), &project, &shorts))).or_else(|_| Ok(marks::fits(ctx, site, None, &project, &shorts))),
            None => Ok(marks::fits(ctx, site, None, &project, &shorts)),
        })?;
        let versions: Vec<Line> = got.data.versions.into_iter().zip(fits).map(|(line, fit)| Line { line, fit }).collect();
        Ok(json!({ "state": "ok", "data": { "versions": to_value(versions)?, "next": got.data.next }, "asOf": got.as_of, "trouble": got.trouble }))
    })
    .await
}

#[tauri::command]
pub async fn mod_browse_version(version: String) -> Result<Value, Error> {
    read(None, format!("version {version}"), move |c| c.browse_version(&version)).await
}

#[tauri::command]
pub async fn mod_browse_changelogs(project: String, cursor: Option<String>) -> Result<Value, Error> {
    read(None, format!("changes {project} {}", cursor.as_deref().unwrap_or_default()), move |c| c.browse_changes(&project, cursor.as_deref())).await
}

#[tauri::command]
pub async fn mod_browse_packs(query: PackQuery, cursor: Option<String>) -> Result<Value, Error> {
    let asked = query.page(cursor.as_deref())?;
    read(Some("packs"), key("packs", &asked), move |c| c.browse_packs(&asked)).await
}

#[tauri::command]
pub async fn mod_browse_pack(pack: String) -> Result<Value, Error> {
    read(None, format!("pack {pack}"), move |c| c.browse_pack(&pack)).await
}

#[tauri::command]
pub async fn mod_browse_pack_versions(pack: String) -> Result<Value, Error> {
    read(None, format!("pack versions {pack}"), move |c| c.browse_pack_versions(&pack)).await
}

/// The update check's own list, for the marks. The site is asked for it at most once in ten minutes.
#[tauri::command]
pub async fn mod_browse_check() -> Result<Value, Error> {
    ask(None, "check".into(), |site| match site.client().check_feed() {
        Ok(feed) => Ok(json!({ "state": "ok", "data": { "at": kiln_manage::util::rfc3339(feed.checked / 1000) }, "asOf": null, "trouble": null })),
        Err(f @ Failure::Disk(_)) => Err(f.into()),
        Err(f) => Ok(failed(f.into())),
    })
    .await
}

// ---------------------------------------------------------------------------------------------- marks

fn no_marks(projects: &[String]) -> Marks {
    Marks { kiln: None, checked_at: None, silent: None, marks: projects.iter().map(|p| (p.clone(), marks::Mark::unknown())).collect() }
}

pub(crate) fn marks_of(dirs: &DataDirs, game_id: Option<&str>, target: &Target, projects: &[String]) -> Result<Value, Error> {
    let marks = match Connections::new(true) {
        Some(connections) => {
            let site = connections.site(dirs);
            with_ctx(dirs, game_id, &for_preview, |ctx| at(target, |at| marks::marks(ctx, &site, at, projects, &kiln_for)))?
        }
        None => no_marks(projects),
    };
    let mut out = to_value(marks)?;
    out["target"] = to_value(target)?;
    Ok(out)
}

#[tauri::command]
pub async fn mod_browse_marks(mut projects: Vec<String>, target: Target, game_id: Option<String>) -> Result<Value, Error> {
    projects.truncate(MAX_MARKS);
    blocking(move || marks_of(&dirs()?, game_id.as_deref(), &target, &projects)).await
}

#[tauri::command]
pub async fn mod_browse_pack_marks() -> Result<BTreeMap<String, Vec<PackMark>>, Error> {
    blocking(|| marks::pack_marks(&dirs()?)).await
}

#[tauri::command]
pub async fn mod_browse_pages(target: Target) -> Result<BTreeMap<String, ModPage>, Error> {
    blocking(move || {
        let dirs = dirs()?;
        let Some(connections) = Connections::new(true) else { return Ok(BTreeMap::new()) };
        let site = connections.site(&dirs);
        with_ctx(&dirs, None, &for_preview, |ctx| at(&target, |at| marks::pages(ctx, &site, at)))
    })
    .await
}

// ---------------------------------------------------------------------------------------------- one press

/// What a press came to.
#[derive(Debug, Serialize)]
#[serde(rename_all = "camelCase", tag = "state")]
pub enum Going {
    Going { task: TaskId },
    Ask { link: String, why: Ask },
    /// The target already had this exact file from elsewhere, and its updates now come from kiln.nexus.
    Linked,
    Have,
    Failed { trouble: Trouble },
}

/// An install from a card that runs, and how much of its download is here.
#[derive(Debug, Clone, Serialize)]
pub struct Bytes {
    /// Empty for the moment before its task has an id.
    task: TaskId,
    project: String,
    target: Target,
    done: u64,
    total: u64,
}

/// By target and project.
static RUNNING: Mutex<BTreeMap<(String, String), Bytes>> = Mutex::new(BTreeMap::new());
/// One press at a time starts its task, so that two for the same mod are one.
static PRESS: Mutex<()> = Mutex::new(());

fn running() -> std::sync::MutexGuard<'static, BTreeMap<(String, String), Bytes>> {
    RUNNING.lock().unwrap_or_else(|e| e.into_inner())
}

fn task_of(key: &(String, String)) -> Option<TaskId> {
    running().get(key).map(|b| b.task.clone()).filter(|t| !t.is_empty())
}

/// Takes the install out of [`RUNNING`] however its task ends.
struct Runs {
    key: (String, String),
    sink: Sink,
}

impl Drop for Runs {
    fn drop(&mut self) {
        running().remove(&self.key);
    }
}

/// The task's progress, with the bytes of the download beside it.
struct Counted<'a> {
    inner: &'a mut dyn Progress,
    runs: &'a Runs,
    /// The file is here: what is reported now is its import.
    here: bool,
    told: Option<Instant>,
}

impl Counted<'_> {
    /// `now`: told whatever was told a moment ago.
    fn at(&mut self, fraction: f32, now: bool) {
        let mut running = running();
        let Some(bytes) = running.get_mut(&self.runs.key).filter(|b| b.total > 0) else { return };
        let done = (f64::from(fraction.clamp(0.0, 1.0)) * bytes.total as f64) as u64;
        if done <= bytes.done {
            return;
        }
        bytes.done = done;
        if now || self.told.is_none_or(|t| t.elapsed() >= Duration::from_millis(100)) {
            let bytes = bytes.clone();
            drop(running);
            self.told = Some(Instant::now());
            self.runs.sink.emit(BYTES, bytes);
        }
    }
}

impl Progress for Counted<'_> {
    fn report(&mut self, fraction: Option<f32>, message: &str) {
        self.inner.report(fraction, message);
        if let Some(fraction) = fraction.filter(|_| !self.here) {
            self.at(fraction, false);
        }
    }

    fn stage(&mut self, id: &str) {
        if id == "import" && !self.here {
            self.at(1.0, true);
            self.here = true;
        }
        self.inner.stage(id);
    }

    fn canceled(&self) -> bool {
        self.inner.canceled()
    }
}

/// Why nothing was learned, with the wait or the Kiln the site asks for.
fn why_not(client: &Client, reason: &'static str) -> Trouble {
    // (the look's own answer is a word alone; asking again answers from what the client just learned)
    client.browse_open().err().unwrap_or_else(|| Trouble::of_reason(reason))
}

// A destination can be deleted and its id reused while the site answers or a task waits to start.
#[derive(PartialEq)]
enum Destination {
    Profile(String),
    Server(instance::ServerInstance),
}

fn destination(dirs: &DataDirs, target: &Target) -> Result<Destination, Error> {
    Ok(match target {
        Target::Profile { id } => Destination::Profile(kiln_manage::profile::get(dirs, id)?.created),
        Target::Server { id } => Destination::Server(instance::get(id)?),
    })
}

fn changed_target() -> Error {
    Error::new(ErrorCode::Conflict, "The destination changed. Nothing was installed.")
}

fn press_log_line(project: &str, kind: &str, result: &Result<Going, Error>) -> String {
    let id: String = project.chars().filter(|c| !c.is_control()).take(64).collect();
    let answer = match result {
        Ok(Going::Going { .. }) => "going".to_string(),
        Ok(Going::Ask { why, .. }) => {
            let word = serde_json::to_value(why).ok().and_then(|v| v.as_str().map(str::to_string)).unwrap_or_default();
            format!("ask ({word})")
        }
        Ok(Going::Linked) => "linked".to_string(),
        Ok(Going::Have) => "have".to_string(),
        Ok(Going::Failed { trouble }) => format!("failed ({})", trouble.why),
        Err(e) => format!("error ({})", e.code.as_str()),
    };
    format!("{id} ({kind}): {answer}")
}

pub(crate) fn press(sink: &Sink, dirs: &DataDirs, project: &str, version: Option<String>, stay: bool, target: Target, game_id: Option<String>)
    -> Result<Going, Error>
{
    let kind = match &target {
        Target::Profile { .. } => "profile",
        Target::Server { .. } => "server",
    };
    let result = press_inner(sink, dirs, project, version, stay, target, game_id);
    launcher_log("browse", &press_log_line(project, kind, &result));
    result
}

fn press_inner(sink: &Sink, dirs: &DataDirs, project: &str, version: Option<String>, stay: bool, target: Target, game_id: Option<String>)
    -> Result<Going, Error>
{
    let key = (target.key(), project.to_string());
    if let Some(task) = task_of(&key) {
        return Ok(Going::Going { task });
    }
    let before = destination(dirs, &target)?;
    let Some(connections) = Connections::new(false) else { return Ok(Going::Failed { trouble: closed() }) };
    let site = connections.site(dirs);
    let slug = match site.client().project(project) {
        Ok(p) => p.slug,
        Err(f) => return Ok(Going::Failed { trouble: f.into() }),
    };
    let link = ModLink { slug, version };
    let found = match install::look(&site, &link) {
        Looked::Found(found) => found,
        Looked::Pulled { .. } => return Ok(Going::Ask { link: link.url(), why: Ask::Pulled }),
        Looked::NotFound { .. } => return Ok(Going::Failed { trouble: Failure::NotFound.into() }),
        Looked::Unchecked { reason, .. } => return Ok(Going::Failed { trouble: why_not(site.client(), reason) }),
    };
    if found.project.id != project {
        return Ok(Going::Failed { trouble: Failure::NotFound.into() });
    }
    if before != destination(dirs, &target)? {
        return Err(changed_target());
    }
    let (press, total, linked) = with_ctx(dirs, game_id.as_deref(), &for_preview, |ctx| match &target {
        Target::Profile { id } => {
            let (view, plan) = install::view(ctx, &site, &found, id)?;
            let press = at_once::press(&found, &view, &plan);
            let linked = if press == Press::TakeOver { install::take_over(ctx, &site, &found, id)? } else { 0 };
            Ok((press, view.download_bytes, linked))
        }
        Target::Server { id } => {
            let host = Live::new(instance::get(id)?);
            let (view, plan) = server::view_on(ctx, &site, &found, &host)?;
            let press = at_once::press_server(&found, &view, &plan);
            let linked = if press == Press::TakeOver { server::take_over_on(ctx, &site, &found, &host)? } else { 0 };
            Ok((press, view.download_bytes, linked))
        }
    })?;
    match press {
        Press::Have => return Ok(Going::Have),
        Press::TakeOver => {
            if linked > 0 {
                if stay {
                    let _ = stays(dirs, &found);
                }
                return Ok(Going::Linked);
            }
            return Ok(Going::Have);
        }
        Press::Ask(why) => return Ok(Going::Ask { link: link.url(), why }),
        Press::Go => {}
    }
    let _one = PRESS.lock().unwrap_or_else(|e| e.into_inner());
    if let Some(task) = task_of(&key) {
        return Ok(Going::Going { task });
    }
    running().insert(key.clone(), Bytes { task: String::new(), project: project.to_string(), target: target.clone(), done: 0, total });
    let runs = Runs { key: key.clone(), sink: sink.clone() };
    let (dirs, title) = (dirs.clone(), format!("Installing {}", found.about().title));
    let task = spawn_task_to(sink, TASK, title, move |p| {
        let mut p = Counted { inner: p, runs: &runs, here: false, told: None };
        if before != destination(&dirs, &target)? { return Err(changed_target()); }
        go(&dirs, game_id.as_deref(), found, &target, stay, &mut p)
    });
    if let Some(bytes) = running().get_mut(&key) {
        bytes.task = task.clone();
    }
    Ok(Going::Going { task })
}

/// The task's work: looked at once more, then in as an update goes in, or onto the server as its Mods page adds one.
fn go(dirs: &DataDirs, game_id: Option<&str>, found: Box<Found>, target: &Target, stay: bool, p: &mut dyn Progress) -> Result<Value, Error> {
    let connections = Connections::new(false).ok_or_else(|| Error::new(ErrorCode::Unsupported, "kiln.nexus is not open."))?;
    let site = connections.site(dirs);
    let updated = |ctx: &Ctx, plan: &_, p: &mut dyn Progress| -> Result<Value, Error> {
        let profile = matches!(target, Target::Profile { .. });
        let keep = (profile && stay).then_some(found.record.id.as_str());
        let mut answer = bring(ctx, plan, None, keep, p)?;
        let is_in = answer["outcomes"].as_array().is_some_and(|all| all.iter().any(|o| o["state"] == "updated"));
        let waiting = answer["outcomes"].as_array().is_some_and(|all| all.iter().any(|o| o["state"] == "waiting"));
        answer["stays"] = (stay && if profile { waiting || is_in } else { is_in && stays(dirs, &found) }).into();
        Ok(answer)
    };
    with_ctx(dirs, game_id, &running_or_starting, |ctx| match target {
        Target::Profile { id } => updated(ctx, &at_once::plan(ctx, &site, &found, id)?, p),
        Target::Server { id } => {
            let to = instance::get(id)?;
            let plan = at_once::plan_server(ctx, &site, &found, &to)?;
            if let Some(update) = &plan.update {
                return updated(ctx, update, p);
            }
            let refs = server::fetch(ctx, &site, &plan, p)?;
            launcher_log("links", &format!("{id}: downloaded {} mod(s) for the server", refs.len()));
            let added = add_now(dirs, &to, &refs, p)?;
            if added.is_some() {
                count(dirs, plan.versions());
            }
            let kept = added.is_some() && stay && stays(dirs, &found);
            // what the server's own flow asks about first is put on by it, and counted then (mod_install_added)
            let token = mod_install::remember_given(found.clone(), id, plan.versions(), added.is_some());
            Ok(json!({ "refs": refs, "token": token, "added": added, "stays": kept }))
        }
    })
}

/// Puts the mods on the server when nothing about it needs an answer, by the rules of its Mods page
/// (src/pages/servers/serverModsFlows.ts). None: that flow has something to say or to ask first.
fn add_now(dirs: &DataDirs, to: &instance::ServerInstance, refs: &[kiln_manage::library::LibraryRef], p: &mut dyn Progress) -> Result<Option<add::ServerAddResult>, Error> {
    if instance::get(&to.id)? != *to { return Err(changed_target()); }
    let running = kiln_manage::server::run::pid(to).is_some();
    let items = add::plan_refs(dirs, to.local_dir()?, refs, running)?;
    // This path was planned only for new installs. A copy that appeared during fetch needs a fresh install plan.
    if items.iter().any(|i| i.action == add::AddAction::Update) { return Err(changed_target()); }
    if p.canceled() { return Err(Error::new(ErrorCode::Canceled, "The update was canceled.")); }
    let asks = items.iter().any(|i| i.action == add::AddAction::Refused || i.by_hand || i.live == Some(add::LiveApply::Stop))
        || items.iter().all(|i| i.action != add::AddAction::New);
    if asks {
        return Ok(None);
    }
    match kiln_launcher_lib::commands::pack::with_sources(dirs, false, || add::add_with(dirs, to, refs, Default::default(), p)) {
        Ok(added) => Ok(Some(added)),
        Err(e) if e.code == ErrorCode::ConsentRequired => Ok(None),
        Err(e) => Err(e),
    }
}

/// "Stay on this version" for the mods of the download that just went in. False: it could not be written down.
fn stays(dirs: &DataDirs, found: &Found) -> bool {
    let Some((kind, id)) = found.mods().into_iter().next() else { return false };
    choice::set_mods(dirs, &chosen_with(dirs, kind, &id), Choice::Stay)
        .inspect_err(|e| launcher_log("updates", &format!("{id}: \"stay on this version\" was not kept: {}", e.message))).is_ok()
}

#[tauri::command]
pub async fn mod_browse_install(app: AppHandle, project: String, version: Option<String>, stay: bool, target: Target, game_id: Option<String>) -> Result<Going, Error> {
    blocking(move || press(&Sink::from(&app), &dirs()?, &project, version, stay, target, game_id)).await
}

#[tauri::command]
pub async fn mod_browse_going() -> Result<Vec<Bytes>, Error> {
    Ok(running().values().filter(|b| !b.task.is_empty()).cloned().collect())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::{Arc, mpsc::channel};

    /// The same names here, in the handler and on the page's side, and no other.
    #[test]
    fn the_page_and_this_file_name_the_same_commands() {
        let me = include_str!("browse.rs");
        let start = me.find("generate_handler![").unwrap() + "generate_handler![".len();
        let handled: Vec<&str> = me[start..start + me[start..].find("],").unwrap()].split(',').map(str::trim).filter(|s| !s.is_empty()).collect();
        assert_eq!(handled, COMMANDS);
        let page = std::fs::read_to_string(concat!(env!("CARGO_MANIFEST_DIR"), "/../../../src/modInstall/site/browse/api.ts")).unwrap();
        let mut named: Vec<&str> = page.split('"').filter(|s| s.starts_with("mod_browse_")).collect();
        named.sort();
        named.dedup();
        let mut ours = COMMANDS.to_vec();
        ours.sort();
        assert_eq!(named, ours);
        assert!(page.contains(&format!("\"{TASK}\"")) && page.contains(&format!("\"{BYTES}\"")));
        assert!(!super::super::mod_updates::COMMANDS.iter().any(|c| COMMANDS.contains(c)));
    }

    /// The bytes go up to the import, never back, and the install is forgotten however its task ends.
    #[test]
    fn the_bytes_of_a_download_are_told_until_it_is_here() {
        struct Quiet;
        impl Progress for Quiet {
            fn report(&mut self, _: Option<f32>, _: &str) {}
        }
        let (tell, told) = channel();
        let tell = Mutex::new(tell);
        let sink = Sink::Fn(Arc::new(move |event, value| tell.lock().unwrap().send((event.to_string(), value)).unwrap()));
        let target = Target::Profile { id: "bytes-test".into() };
        let key = (target.key(), "prj_x".to_string());
        running().insert(key.clone(), Bytes { task: "t".into(), project: key.1.clone(), target, done: 0, total: 1000 });
        assert_eq!(task_of(&key).as_deref(), Some("t"));
        let runs = Runs { key: key.clone(), sink };
        let mut quiet = Quiet;
        let mut p = Counted { inner: &mut quiet, runs: &runs, here: false, told: None };
        for at in [Some(0.25), None, Some(0.1), Some(0.5)] {
            p.report(at, "Downloading");
        }
        p.stage("import");
        p.stage("import");
        p.report(Some(0.2), "Reading");
        let all: Vec<(String, Value)> = std::iter::from_fn(|| told.recv_timeout(Duration::from_millis(50)).ok()).collect();
        assert!(all.iter().all(|(event, v)| event == BYTES && v["total"] == 1000 && v["task"] == "t" && v["target"]["id"] == "bytes-test"));
        assert_eq!(all.iter().map(|(_, v)| v["done"].as_u64().unwrap()).collect::<Vec<_>>(), [250, 1000], "at most ten a second, and the last one");
        drop(runs);
        assert!(task_of(&key).is_none());
    }

    #[test]
    fn what_the_page_gets_has_the_names_it_reads() {
        assert_eq!(serde_json::to_value(Going::Going { task: "t".into() }).unwrap(), json!({ "state": "going", "task": "t" }));
        assert_eq!(serde_json::to_value(Going::Ask { link: "l".into(), why: Ask::NoWayBack }).unwrap(), json!({ "state": "ask", "link": "l", "why": "no-way-back" }));
        assert_eq!(serde_json::to_value(Going::Linked).unwrap(), json!({ "state": "linked" }));
        assert_eq!(serde_json::to_value(Going::Have).unwrap(), json!({ "state": "have" }));
        assert_eq!(serde_json::to_value(Going::Failed { trouble: closed() }).unwrap(),
            json!({ "state": "failed", "trouble": { "why": "closed", "retryAfter": null, "min": null } }));
        assert_eq!(press_log_line("prj_abc", "profile", &Ok(Going::Linked)), "prj_abc (profile): linked");
        assert_eq!(press_log_line("prj_abc", "server", &Ok(Going::Ask { link: "l".into(), why: Ask::Elsewhere })), "prj_abc (server): ask (elsewhere)");
        assert_eq!(press_log_line("prj_abc", "profile", &Ok(Going::Have)), "prj_abc (profile): have");
        assert_eq!(press_log_line("prj_abc", "profile", &Ok(Going::Failed { trouble: closed() })), "prj_abc (profile): failed (closed)");
    }
}
