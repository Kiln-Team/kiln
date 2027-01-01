//! The window of "Install with Kiln" for one mod of kiln.nexus (kiln_mod_updates::crucible::site::{install, server}). Direct
//! builds only, like the rest of mod updates. A link only opens the window: it arrives as Crucible's links do
//! (commands/crucible.rs: `link_entry`, the inbox, `to_window`), waits here, and `kiln://mod-install` says how many wait.
//!
//! The window then asks in this order, and nothing is written before the last: `mod_install_look` (what the site says of
//! the link), `mod_install_view` (what that means for one profile or one server), `mod_install_start` (the engine's own
//! install; for a server the download only, which the server's add flow then takes). The start looks at everything once
//! more: what would not happen as the window said it is refused with the reason `changed`, and the window shows it anew.

use super::install_progress::InstallProgress;
use kiln_launcher_lib::commands::TaskId;
use kiln_launcher_lib::commands::app::{Sink, launcher_log, spawn_task_with_id, to_value};
use super::mod_updates::{for_preview, install_linked, running_or_starting, say_kiln, with_ctx};
use super::site::{Connections, chosen_with};
use kiln_launcher_lib::state::{blocking, dirs};
use kiln_manage::Error;
use kiln_manage::crucible::links;
use kiln_mod_updates::choice::{self, Choice};
use kiln_mod_updates::crucible::site::install::{self, Found, Looked, Pulled};
use kiln_mod_updates::crucible::site::updates::Site;
use kiln_mod_updates::crucible::site::{ModLink, server};
use kiln_manage::paths::DataDirs;
use kiln_manage::server::instance;
use kiln_manage::task::Progress;
use kiln_mod_updates::apply::{Ctx, Plan};
use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::collections::BTreeMap;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use tauri::{AppHandle, Emitter};

/// `{count}` links wait (`mod_install_links`).
pub const EVENT: &str = "kiln://mod-install";

static LINKS: Mutex<Vec<String>> = Mutex::new(Vec::new());
/// The inbox is left alone: a link put back into it is the next launcher's ([`mod_install_restart`]).
static PAUSED: AtomicBool = AtomicBool::new(false);
/// What the open window was told, by its token. Records and plans never come back from the page.
static OPEN: Mutex<BTreeMap<u64, Open>> = Mutex::new(BTreeMap::new());
static NEXT: AtomicU64 = AtomicU64::new(1);
/// Looks kept at once, the newest: a second link asks while the first is still shown.
const KEPT: usize = 8;

struct Open {
    found: Arc<Found>,
    /// What the window said, by profile and by server.
    profiles: BTreeMap<String, install::View>,
    servers: BTreeMap<String, server::ServerView>,
    /// The site's versions a server's add flow was given.
    given: BTreeMap<String, Vec<String>>,
}

pub(super) fn paused() -> bool {
    PAUSED.load(Ordering::SeqCst)
}

/// Keeps the newest 20 links for the window and says so.
pub(super) fn hold(app: &AppHandle, links: Vec<String>) {
    let count = keep(links);
    let _ = app.emit(EVENT, serde_json::json!({ "count": count }));
}

fn keep(links: Vec<String>) -> usize {
    let mut pending = LINKS.lock().unwrap();
    pending.extend(links);
    let excess = pending.len().saturating_sub(20);
    pending.drain(..excess);
    pending.len()
}

fn take_links() -> Vec<String> {
    std::mem::take(&mut *LINKS.lock().unwrap())
}

/// Links that arrived since the last call (drained), in the order they came.
#[tauri::command]
pub async fn mod_install_links() -> Result<Vec<String>, Error> {
    Ok(take_links())
}

#[derive(Debug, Serialize)]
#[serde(rename_all = "camelCase", rename_all_fields = "camelCase", tag = "state")]
pub enum Look {
    Found {
        token: u64,
        #[serde(flatten)]
        about: install::About,
    },
    Pulled { why: Pulled, title: Option<String>, page: String, other: bool },
    NotFound { page: String },
    Unchecked { reason: String, page: String },
}

/// `token`: from before the site was asked, so the link that came last is the last to go, whichever answer is first.
fn remember(token: u64, found: Box<Found>) {
    let mut open = OPEN.lock().unwrap();
    open.insert(token, Open { found: found.into(), profiles: BTreeMap::new(), servers: BTreeMap::new(), given: BTreeMap::new() });
    while open.len() > KEPT {
        open.pop_first();
    }
}

/// What a press on a card downloaded for a server, for [`mod_install_added`] once the server's add flow has put it on
/// (`added`: it is on already, and counted). -> its token.
pub(super) fn remember_given(found: Box<Found>, server: &str, versions: Vec<String>, added: bool) -> u64 {
    let token = NEXT.fetch_add(1, Ordering::SeqCst);
    if !added {
        remember(token, found);
        if let Some(open) = OPEN.lock().unwrap().get_mut(&token) {
            open.given.insert(server.to_string(), versions);
        }
    }
    token
}

fn gone() -> Error {
    Error::new(kiln_manage::ErrorCode::NotFound, "That window's answer is gone. Click the link again.")
}

fn found_of(token: u64) -> Result<Arc<Found>, Error> {
    of(token, |o| Some(o.found.clone()))
}

fn of<T>(token: u64, what: impl FnOnce(&Open) -> Option<T>) -> Result<T, Error> {
    OPEN.lock().unwrap().get(&token).and_then(what).ok_or_else(gone)
}

/// What the site says of the link. Reads only.
#[tauri::command]
pub async fn mod_install_look(link: String) -> Result<Look, Error> {
    blocking(move || {
        let link = ModLink::parse(&link).ok_or_else(|| Error::invalid("That is not a link to a mod."))?;
        let dirs = dirs()?;
        let page = format!("https://kiln.nexus/mods/{}", link.slug);
        let Some(connections) = Connections::new(false) else {
            return Ok(Look::Unchecked { reason: "closed".into(), page });
        };
        let token = NEXT.fetch_add(1, Ordering::SeqCst);
        Ok(match install::look(&connections.site(&dirs), &link) {
            Looked::Found(found) => {
                let about = found.about();
                remember(token, found);
                Look::Found { token, about }
            }
            Looked::Pulled { why, title, page, other } => Look::Pulled { why, title, page, other },
            Looked::NotFound { page } => Look::NotFound { page },
            Looked::Unchecked { reason, page } => Look::Unchecked { reason: reason.into(), page },
        })
    })
    .await
}

/// The mod's picture as a `data:` address; None: it has none, or it cannot be had.
#[tauri::command]
pub async fn mod_install_picture(token: u64) -> Result<Option<String>, Error> {
    blocking(move || {
        let found = found_of(token)?;
        let dirs = dirs()?;
        Ok(Connections::new(false).and_then(|c| install::picture(&c.site(&dirs), &found)))
    })
    .await
}

/// Where the mod goes.
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase", tag = "kind")]
pub enum Target {
    Profile { id: String },
    Server { id: String },
}

impl Target {
    /// Tells it from every other.
    pub(crate) fn key(&self) -> String {
        match self {
            Target::Profile { id } => format!("profile {id}"),
            Target::Server { id } => format!("server {id}"),
        }
    }
}

/// A part of the site's answer the window cannot be built without.
fn site_of<'a>(connections: &'a Option<Connections>, dirs: &'a kiln_manage::paths::DataDirs) -> Result<Site<'a>, Error> {
    connections.as_ref().map(|c| c.site(dirs)).ok_or_else(|| Error::new(kiln_manage::ErrorCode::Unsupported, "kiln.nexus is not open."))
}

/// What the window says about `target`, kept for its button. Reads only. `optional`: the optional files that are ticked
/// (`id`), those that are there already too; None: as they are there now.
#[tauri::command]
pub async fn mod_install_view(token: u64, target: Target, game_id: Option<String>, optional: Option<Vec<String>>) -> Result<Value, Error> {
    blocking(move || {
        let found = found_of(token)?;
        let dirs = dirs()?;
        let connections = Connections::new(false);
        let site = site_of(&connections, &dirs)?;
        with_ctx(&dirs, game_id.as_deref(), &for_preview, |ctx| {
            let mut view = match &target {
                Target::Profile { id } => {
                    let (view, _) = install::view_with(ctx, &site, &found, id, optional.as_deref())?;
                    if let Some(open) = OPEN.lock().unwrap().get_mut(&token) {
                        open.profiles.insert(id.clone(), view.clone());
                    }
                    to_value(view)?
                }
                Target::Server { id } => {
                    let (view, _) = server::view_with(ctx, &site, &found, &instance::get(id)?, optional.as_deref())?;
                    if let Some(open) = OPEN.lock().unwrap().get_mut(&token) {
                        open.servers.insert(id.clone(), view.clone());
                    }
                    to_value(view)?
                }
            };
            // where the Kiln it needs can be had: "game", "launcher", or nowhere yet
            say_kiln(&mut view);
            Ok(view)
        })
    })
    .await
}

/// The window's button. For a profile the task installs (`{outcomes, asks}`, as an update's); for a server it downloads,
/// and its result is the Library entries for the server's add flow (`{refs}`). `confirmed`: the button answers what the
/// window asked (a copy from elsewhere is replaced, an older version is used, the project has a new owner).
#[tauri::command]
pub async fn mod_install_start(app: AppHandle, token: u64, target: Target, confirmed: bool, game_id: Option<String>, stay: Option<bool>) -> Result<TaskId, Error> {
    let found = found_of(token)?;
    let name = found.about().title;
    let project = found.project.id.clone();
    match target {
        Target::Profile { id } => {
            let said = of(token, |o| o.profiles.get(&id).cloned())?;
            let target_meta = Target::Profile { id: id.clone() };
            if matches!(said.row, install::Row::Same { from: Some(_), .. }) {
                let dirs = blocking(dirs).await?;
                let sink = Sink::from(&app);
                let progress_sink = sink.clone();
                return Ok(spawn_task_with_id(&sink, "mod_install_link", format!("Linking {name}"), move |task_id, p| {
                    let mut p = InstallProgress::new(p, progress_sink, "mod_install_link", task_id, project, Some(target_meta), 0);
                    p.stage("link");
                    let connections = Connections::new(false);
                    let site = site_of(&connections, &dirs)?;
                    with_ctx(&dirs, game_id.as_deref(), &for_preview, |ctx| {
                        install::take_over_as_shown(ctx, &site, &found, &id, &said, confirmed)?;
                        if stay == Some(true) {
                            stay_for(&dirs, &found);
                        }
                        Ok(serde_json::json!({ "linked": true }))
                    })
                }));
            }
            let total = said.download_bytes;
            install_linked(app, game_id, format!("Installing {name}"), stay_version(token, stay)?, project, target_meta, total, profile_plan(token, id, confirmed)?).await
        }
        Target::Server { id } => {
            let said = of(token, |o| o.servers.get(&id).cloned())?;
            let target_meta = Target::Server { id: id.clone() };
            if matches!(said.row, install::Row::Same { from: Some(_), .. }) {
                let dirs = blocking(dirs).await?;
                let sink = Sink::from(&app);
                let progress_sink = sink.clone();
                return Ok(spawn_task_with_id(&sink, "mod_install_link", format!("Linking {name}"), move |task_id, p| {
                    let mut p = InstallProgress::new(p, progress_sink, "mod_install_link", task_id, project, Some(target_meta), 0);
                    p.stage("link");
                    let connections = Connections::new(false);
                    let site = site_of(&connections, &dirs)?;
                    with_ctx(&dirs, game_id.as_deref(), &for_preview, |ctx| {
                        server::take_over_as_shown(ctx, &site, &found, &instance::get(&id)?, &said, confirmed)?;
                        if stay == Some(true) {
                            stay_for(&dirs, &found);
                        }
                        Ok(serde_json::json!({ "linked": true }))
                    })
                }));
            }
            let total = said.download_bytes;
            // (an older copy there, or a server on another computer: the update's own way, its task and its questions)
            if said.update {
                return install_linked(app, game_id, format!("Installing {name}"), None, project, target_meta, total, move |ctx| {
                    let connections = Connections::new(false);
                    let plan = server::as_shown(ctx, &site_of(&connections, ctx.dirs)?, &found, &instance::get(&id)?, &said, confirmed)?;
                    plan.update.ok_or_else(|| Error::new(kiln_manage::ErrorCode::Conflict, "Something changed meanwhile. Nothing was installed.")
                        .with_detail(serde_json::json!({ "reason": "changed" })))
                }).await;
            }
            let dirs = blocking(dirs).await?;
            let sink = Sink::from(&app);
            let progress_sink = sink.clone();
            Ok(spawn_task_with_id(&sink, "mod_install_fetch", format!("Downloading {name}"), move |task_id, p| {
                let mut p = InstallProgress::new(p, progress_sink, "mod_install_fetch", task_id, project, Some(target_meta), total);
                server_download(&dirs, game_id.as_deref(), token, id, confirmed, &mut p)
            }))
        }
    }
}

fn stay_for(dirs: &DataDirs, found: &Found) {
    if let Some((kind, id)) = found.mods().into_iter().next() {
        let _ = choice::set_mods(dirs, &chosen_with(dirs, kind, &id), Choice::Stay)
            .inspect_err(|e| launcher_log("updates", &format!("{id}: \"stay on this version\" was not kept: {}", e.message)));
    }
}

pub(crate) fn stay_version(token: u64, stay: Option<bool>) -> Result<Option<String>, Error> {
    if stay != Some(true) { return Ok(None); }
    Ok(Some(found_of(token)?.record.id.clone()))
}

/// What the button installs into a profile: planned inside the task, as the window said it.
pub(crate) fn profile_plan(token: u64, id: String, confirmed: bool)
    -> Result<impl FnOnce(&Ctx) -> Result<Plan, Error> + Send + 'static, Error> {
    let found = found_of(token)?;
    let said = of(token, |o| o.profiles.get(&id).cloned())?;
    Ok(move |ctx: &Ctx| {
        let connections = Connections::new(false);
        install::as_shown(ctx, &site_of(&connections, ctx.dirs)?, &found, &id, &said, confirmed)
    })
}

/// The task's work for a server with nothing older of the mod on it: the download, `{refs}` for its add flow.
pub(crate) fn server_download(dirs: &DataDirs, game_id: Option<&str>, token: u64, id: String, confirmed: bool,
                                           p: &mut dyn Progress) -> Result<Value, Error> {
    let found = found_of(token)?;
    let said = of(token, |o| o.servers.get(&id).cloned())?;
    let connections = Connections::new(false);
    let site = site_of(&connections, dirs)?;
    let (plan, refs) = with_ctx(dirs, game_id, &running_or_starting, |ctx| {
        let plan = server::as_shown(ctx, &site, &found, &instance::get(&id)?, &said, confirmed)?;
        let refs = server::fetch(ctx, &site, &plan, p)?;
        Ok((plan, refs))
    })?;
    launcher_log("links", &format!("{}: downloaded {} mod(s) for the server", plan.server, refs.len()));
    if let Some(open) = OPEN.lock().unwrap().get_mut(&token) {
        open.given.insert(id, plan.versions());
    }
    Ok(serde_json::json!({ "refs": refs }))
}

/// The server's add flow put them on: they count as installed (unless the player turned counting off).
#[tauri::command]
pub async fn mod_install_added(token: u64, server: String) -> Result<(), Error> {
    blocking(move || {
        let versions = OPEN.lock().unwrap().get_mut(&token).and_then(|o| o.given.remove(&server));
        crate::site::count(&dirs()?, versions.unwrap_or_default());
        Ok(())
    })
    .await
}

/// The window closed.
#[tauri::command]
pub async fn mod_install_close(token: u64) -> Result<(), Error> {
    OPEN.lock().unwrap().remove(&token);
    Ok(())
}

/// The link goes back into the inbox, then the launcher restarts into its update: the new one opens the window again,
/// once. Returns only on failure.
#[tauri::command]
pub async fn mod_install_restart(app: AppHandle, link: String) -> Result<(), Error> {
    let link = ModLink::parse(&link).ok_or_else(|| Error::invalid("That is not a link to a mod."))?;
    use kiln_launcher_lib::program::SelfUpdate;
    // from here this launcher reads no more of the inbox: the link is the next one's
    PAUSED.store(true, Ordering::SeqCst);
    let restarted = blocking(dirs).await
        .and_then(|d| links::queue(&d, &link.url()))
        .and_then(|file| crate::DirectUpdate.restart(&app).inspect_err(|_| {
            let _ = std::fs::remove_file(&file);
        }));
    PAUSED.store(false, Ordering::SeqCst);
    restarted
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_direct_program_registers_both_the_bridge_and_the_commands() {
        let direct = crate::launcher().mod_updates.expect("the direct program installs mods");
        let link = kiln_manage::install_link::from_bridge("https://kiln.nexus/install/?project=ember-lanterns").unwrap();
        assert_eq!(link, "kiln://crucible/mod/ember-lanterns");
        assert!(links::accepted(&link));
        assert_eq!(ModLink::parse(&link).unwrap().url(), link);
        for name in ["mod_install_links", "mod_install_start", "mod_updates_match", "mod_updates_server_check"] {
            assert!(direct.commands().contains(&name), "{name}");
        }
    }

    #[test]
    fn links_wait_for_the_window_once_and_only_the_newest_twenty() {
        assert_eq!(keep((0..25).map(|i| format!("kiln://crucible/mod/m{i}")).collect()), 20);
        let got = take_links();
        assert_eq!((got.len(), got[0].as_str()), (20, "kiln://crucible/mod/m5"));
        assert!(take_links().is_empty());
    }
}
