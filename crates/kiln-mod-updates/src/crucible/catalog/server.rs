//! Installing one mod from its link onto a server: what the site's mod means for that server ([`view`]). Where the
//! server has an older version, and on a server on another computer, the button's plan is the update's own
//! ([`crate::updates::apply::server`]): settings are kept, there is a way back, and parts the new version dropped are
//! taken off. The same where the server has a mod the new one needs in a version it does not work with. Else (a server on this PC that has none of it, or a copy the update leaves alone) the download goes into
//! the Library ([`fetch`]) and the server's own add flow puts it on, with its own questions (`server::add`). Nothing
//! here writes into a server's folder.

use super::install::{Also, At, Copies, FilePart, Found, From, Have, Row, Stopped, changed, changes, confirmed, downloads, fit, has_core, is_beside, key,
    leaves as goes, stays_on, stops, waits, wrong_kiln};
use super::optional::{OptionalFile, Picks, mods_for};
use super::updates::{Needed, Place, Site, lists, mods_in, mods_of, of_record};
use crate::game::{GameInstall, GameKind, PathMode, Platform};
use crate::library::LibraryRef;
use crate::manifest::{ModKind, RunSide, Side};
use crate::server::instance::{ServerInstance, ServerRunner};
use crate::task::Progress;
use crate::updates::apply::server::{self as updates, Host, Live, Reach};
use crate::updates::apply::{Ctx, Plan, Runtime, SiteSteps, Source, installed_kiln, name_of, needs_kiln, newer, newer_kiln, shown};
use crate::updates::status::Compatibility;
use crate::{Error, ErrorCode, Result};
use serde::Serialize;
use serde_json::Value;

/// What the window says about one server.
#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ServerView {
    #[serde(flatten)]
    pub row: Row,
    pub also: Vec<Also>,
    pub parts: Vec<FilePart>,
    /// Mods the server has that the new version no longer holds.
    pub leaves: Vec<String>,
    /// Only the game runs this download: a server takes none of it.
    pub game_only: bool,
    /// Mods of the download, and those that change with it, that run in the game too: whoever joins may need them.
    pub players: Vec<String>,
    pub stopped: Option<Stopped>,
    pub new_owner: bool,
    pub withdrawn: bool,
    pub download_bytes: u64,
    /// Kiln can't tell whether it fits the Kiln on the server.
    pub unknown_fit: bool,
    /// The server runs.
    pub running: bool,
    /// It goes the update's way, not the server's add flow.
    pub update: bool,
    /// Why the server cannot take it now, as its updates say it (`{kind, message, said}`), for the window's own words.
    pub trouble: Option<Value>,
    /// The version's optional files with a mod a server runs.
    pub optional: Vec<OptionalFile>,
    /// It has files that are downloads by hand, on its page.
    pub by_hand: bool,
    pub unknown_files: bool,
    /// The button would change nothing.
    pub nothing: bool,
    /// The ticks this was made for.
    #[serde(skip)]
    ticks: Option<Vec<String>>,
}

/// What the button does for one server.
#[derive(Debug, Clone)]
pub struct ServerPlan {
    pub server: String,
    /// The update's plan, when it goes that way.
    pub update: Option<Plan>,
    /// The mods the server's add flow gets, the link's own first.
    mods: Vec<(ModKind, String)>,
    /// From the site: a mod's name and its version there.
    site: Vec<(String, Source)>,
    /// Needed mods the Library has.
    library: Vec<LibraryRef>,
    /// The server with its Kiln, for what only a downloaded file says: the Kiln it asks for.
    kiln: Option<Runtime>,
}

impl ServerPlan {
    pub fn is_empty(&self) -> bool {
        self.mods.is_empty() && self.update.is_none()
    }

    /// The site's versions the add flow is given, each once: what to count once the server has them. (The update's way
    /// counts its own.)
    pub fn versions(&self) -> Vec<String> {
        let mut out: Vec<String> = self.site.iter().filter_map(|(_, s)| match s {
            Source::Catalog { version_id, .. } => Some(version_id.clone()),
            _ => None,
        }).collect();
        out.sort();
        out.dedup();
        out
    }
}

/// One mod the server has.
pub(super) struct Has {
    pub kind: ModKind,
    pub id: String,
    pub version: String,
    pub enabled: bool,
    /// The Library's copy it is, as far as known.
    pub source: Option<LibraryRef>,
    /// Somebody put it there (not known for a server over SSH).
    by_hand: bool,
}

impl Has {
    pub fn copy(&self) -> Have {
        let r = self.source.clone().unwrap_or_else(|| LibraryRef { kind: self.kind, id: self.id.clone(), version: self.version.clone(), hash: String::new() });
        Have { kind: self.kind, r, enabled: self.enabled }
    }

    fn is(&self, kind: ModKind, id: &str) -> bool {
        self.kind == kind && self.id.eq_ignore_ascii_case(id)
    }
}

/// The server's folder on this PC, or what its Kiln.Admin says of it.
pub(super) fn mods_on(ctx: &Ctx, host: &dyn Host) -> Result<Vec<Has>> {
    let instance = host.instance();
    if instance.local_dir().is_ok() {
        return Ok(crate::server::control::mods(instance)?.into_iter().map(|m| Has {
            kind: m.kind.unwrap_or(ModKind::Kiln), version: m.version.clone().unwrap_or_default(), enabled: m.enabled,
            by_hand: m.source.is_none(), source: m.source, id: m.id,
        }).collect());
    }
    let profile = updates::there(ctx.dirs, host)?.profile;
    Ok(ModKind::ALL.iter().flat_map(|kind| profile.mods.list(*kind).iter().map(|m| Has {
        kind: *kind, id: m.id.clone(), version: m.version.clone(), enabled: m.enabled, by_hand: false,
        source: (!m.hash.is_empty()).then(|| LibraryRef { kind: *kind, id: m.id.clone(), version: m.version.clone(), hash: m.hash.clone() }),
    })).collect())
}

/// Why the server cannot take updates as it is, as its mod page is told.
fn said_of(e: &Error) -> Value {
    let of = |key: &str| e.detail.as_ref().map(|d| d[key].clone()).unwrap_or(Value::Null);
    serde_json::json!({ "kind": of("server"), "message": e.message, "said": of("said") })
}

/// A server that doesn't answer, or that Kiln has not read, is shown as that; nothing goes anywhere.
fn silent(found: &Found, instance: &ServerInstance, why: Error) -> (ServerView, ServerPlan) {
    let view = ServerView {
        row: Row::New,
        also: Vec::new(),
        parts: found.parts(|_, _| None),
        leaves: Vec::new(),
        game_only: false,
        players: Vec::new(),
        trouble: Some(said_of(&why)),
        stopped: Some(Stopped { message: why.message, page_url: None, again: true }),
        new_owner: false,
        withdrawn: found.record.withdrawn,
        download_bytes: 0,
        unknown_fit: false,
        running: false,
        update: true,
        optional: Vec::new(),
        by_hand: found.record.has_by_hand(),
        unknown_files: found.record.main_only,
        nothing: true,
        ticks: None,
    };
    (view, ServerPlan { server: instance.id.clone(), update: None, mods: Vec::new(), site: Vec::new(), library: Vec::new(), kiln: None })
}

/// The server with the Kiln on it. None: it has no Kiln. A Kiln that cannot be named (`Runtime::kiln`) rules nothing out.
pub(super) fn kiln_on(ctx: &Ctx, host: &dyn Host) -> Result<Option<Vec<Runtime>>> {
    let instance = host.instance();
    if instance.runner != ServerRunner::Rented && instance.local_dir().is_ok() {
        let dir = instance.local_dir()?;
        if !has_core(dir) {
            return Ok(None);
        }
        let game = GameInstall {
            id: instance.id.clone(), kind: GameKind::Server, path: dir.to_path_buf(), exe: crate::game::SERVER_EXE.into(),
            app_id: crate::SERVER_APP_ID, library: None, platform: if cfg!(windows) { Platform::Windows } else { Platform::Wine },
            prefix: None, build_id: None, exe_sha256: None, steam_flavor: None, path_mode: PathMode::Native, source: "manual".into(),
        };
        let kiln = installed_kiln(ctx.dirs, &game);
        return Ok(Some(vec![Runtime { game, side: RunSide::Server, kiln }]));
    }
    let games: Vec<Runtime> = updates::there(ctx.dirs, host)?.games;
    // (a rented server's copy here says its version; a server over SSH answered, so it has Kiln)
    let has_none = instance.runner == ServerRunner::Rented && games.iter().all(|g| g.kiln.is_none());
    Ok((!has_none).then_some(games))
}

/// What the window says about `instance`, and what its button does. Reads only.
pub fn view(ctx: &Ctx, site: &Site, found: &Found, instance: &ServerInstance) -> Result<(ServerView, ServerPlan)> {
    view_with(ctx, site, found, instance, None)
}

/// [`view`] with the optional files the player ticked, as [`super::install::view_with`] takes them.
pub fn view_with(ctx: &Ctx, site: &Site, found: &Found, instance: &ServerInstance, ticks: Option<&[String]>) -> Result<(ServerView, ServerPlan)> {
    view_on_with(ctx, site, found, &Live::new(instance.clone()), ticks)
}

/// [`view`] over the server as `host` reaches it.
pub fn view_on(ctx: &Ctx, site: &Site, found: &Found, host: &dyn Host) -> Result<(ServerView, ServerPlan)> {
    view_on_with(ctx, site, found, host, None)
}

/// [`view_with`] over the server as `host` reaches it.
pub fn view_on_with(ctx: &Ctx, site: &Site, found: &Found, host: &dyn Host, ticks: Option<&[String]>) -> Result<(ServerView, ServerPlan)> {
    let instance = host.instance();
    let record = &found.record;
    let project = found.project.id.as_str();
    // only a server on this PC has an add flow of its own
    let on_this_pc = instance.local_dir().is_ok() && !matches!(instance.runner, ServerRunner::Rented | ServerRunner::Control);
    // (a rented server is seen through the copy its page made of it: without one, nothing is known of it)
    if instance.runner == ServerRunner::Rented && instance.local_dir().is_ok_and(|copy| !copy.is_dir()) {
        let why = Error::not_found("Kiln has not read this server yet. Open its page once, then try again.");
        return Ok(silent(found, instance, why.with_detail(serde_json::json!({ "server": "unread" }))));
    }
    let have = match mods_on(ctx, host) {
        Ok(have) => have,
        Err(e) if !on_this_pc => return Ok(silent(found, instance, updates::reach(host).err().unwrap_or(e))),
        Err(e) => return Err(e),
    };
    let ledger = site.ledger();
    let receipts = site.receipts()?;
    let copies = Copies { ledger: &ledger, receipts: &receipts, project, record };
    if mods_of(record).is_empty() {
        return Err(Error::new(ErrorCode::Unsupported, "This is a kind of mod this Kiln doesn't know. Update Kiln first."));
    }
    let side_of = |kind: ModKind, id: &str| of_record(record, kind, id).map_or(Side::Both, |of| of.side);
    let runs = |side: Side| side != Side::Client;
    let copies_there: Vec<Have> = have.iter().map(Has::copy).collect();
    let picks = Picks::of(&copies, &copies_there, &runs, ticks);
    // what the row speaks of: the main file's mods, or the optional files' when the main one is for the game alone
    let own = Some(mods_for(record, 0, &runs)).filter(|own| !own.is_empty())
        .unwrap_or_else(|| picks.have.iter().flat_map(|n| mods_for(record, *n, &runs)).collect());
    let mods: Vec<(ModKind, String)> = mods_for(record, 0, &runs).into_iter().chain(picks.mods(record, &runs)).collect();
    let all: Vec<(ModKind, String)> = mods_of(record).into_iter().chain(picks.picked.iter().flat_map(|n| mods_in(record, *n))).collect();
    let game_only = mods_for(record, 0, &runs).is_empty() && picks.offered.is_empty();
    let present: Vec<&Has> = mods.iter().filter_map(|(k, id)| have.iter().find(|m| m.is(*k, id))).collect();
    // copies of this project's earlier versions that the new one no longer has for a server, and of optional files without
    // a tick
    let dropped: Vec<&Has> = have.iter().zip(&copies_there)
        .filter(|(m, h)| !game_only && !mods.iter().any(|(k, id)| m.is(*k, id)) && goes(&copies, h))
        .map(|(m, _)| m).collect();
    // (an optional file's copy with the same bytes stays, wherever it came from)
    let is_this = |m: &Has| m.source.as_ref().is_some_and(|r| !m.by_hand && copies.is_this(site, r)
        || is_beside(record, &m.copy()) && copies.is_version(r));
    let can_take_over = |m: &Has| !m.by_hand && m.source.as_ref().is_some_and(|r| copies.take_over(site, r));
    let version = |m: &Has| m.source.as_ref().map_or_else(|| shown(&m.version), |r| copies.version(r));
    let copies_here = site.held(record, 0);
    let held = copies_here.is_some();

    let is_own = |m: &Has| own.iter().any(|(k, id)| m.is(*k, id));
    let changing: Vec<&Has> = present.iter().copied().filter(|m| !is_this(m) && !can_take_over(m)).chain(dropped.iter().copied()).collect();
    let own_changing: Vec<&Has> = changing.iter().copied()
        .filter(|m| is_own(m) || { let h = m.copy(); !ledger.is_optional(&h.r) && !is_beside(record, &h) }).collect();
    // (by hand: nothing says it is this project's)
    let other = own_changing.iter().find(|m| m.source.as_ref().is_none_or(|r| copies.elsewhere(site, r)));
    let own_present: Vec<&Has> = present.iter().copied().filter(|m| is_own(m)).collect();
    let mut row = if let Some(other) = other {
        let have = shown(&other.version);
        let to = of_record(record, other.kind, &other.id).map_or_else(|| record.version.clone(), |of| of.version);
        let from = other.source.as_ref().map_or(From::File, |r| copies.came_from(r));
        Row::Elsewhere { newer: newer(&have, &to), have, from }
    } else if let Some(old) = own_changing.first() {
        let older = old.source.as_ref().is_some_and(|r| copies.is_older(r, found.newest()));
        if older { Row::Newer { have: version(old) } } else { Row::Older { have: version(old) } }
    } else if let Some(first) = own_present.first().filter(|_| own_present.len() == own.len()) {
        let from = own_present.iter().find(|m| can_take_over(m)).and_then(|m| m.source.as_ref()).map(|r| copies.came_from(r));
        Row::Same { key: key(first.kind, &first.id), from }
    } else if !game_only && held {
        Row::InLibrary
    } else {
        Row::New
    };
    let mut kiln = None;
    let mut games = Vec::new();
    if matches!(row, Row::Same { .. }) {
        // (for what the list says of its optional files)
        if !picks.offered.is_empty() {
            games = kiln_on(ctx, host)?.unwrap_or_default();
        }
    } else if !game_only {
        match kiln_on(ctx, host)? {
            None => row = Row::NoKiln,
            Some(on) => {
                if let Some(no) = wrong_kiln(ctx.dirs, &on, found, &own, None, copies_here.as_deref()) {
                    row = no;
                }
                kiln = on.first().cloned();
                games = on;
            }
        }
    }
    // (with all of it there and no other ticks nothing is asked of the server)
    let same = matches!(row, Row::Same { .. }) && present.iter().all(|m| is_this(m) || can_take_over(m)) && dropped.is_empty() && present.len() == mods.len();
    let settled = game_only || same || matches!(row, Row::NeedsKiln { .. } | Row::OlderKiln { .. } | Row::NoKiln);
    // the update's way: an older version there (never over a copy put there by hand), a needed mod that has to change
    // (below), and everything on a server that has no add flow
    let mut update = !settled && (!on_this_pc || (matches!(row, Row::Older { .. } | Row::Elsewhere { newer: false, .. })
        && !changing.iter().any(|m| m.by_hand))
        // (with the version there, its optional files come and go as with an update)
        || matches!(row, Row::Same { .. }) || !dropped.is_empty());

    let mut plan = ServerPlan { server: instance.id.clone(), update: None, mods: Vec::new(), site: Vec::new(), library: Vec::new(), kiln };
    let mut also = Vec::new();
    let mut leaves = Vec::new();
    let mut players: Vec<String> = mods.iter().filter(|(k, id)| side_of(*k, id) == Side::Both && !(matches!(row, Row::Same { .. }) && lists(&own, *k, id))).map(|(k, id)| found.name(*k, id)).collect();
    let mut stopped = None;
    let mut trouble = None;
    let mut new_owner = false;
    let mut sizes: Vec<(String, String, u64)> = Vec::new();
    let there = if settled { None } else { Some(updates::there(ctx.dirs, host)?) };
    let unknown_fit = there.as_ref().is_some_and(|there| {
        mods.iter().filter_map(|(kind, id)| Some((*kind, of_record(record, *kind, id)?)))
            .any(|(kind, of)| fit(&there.games, found, kind, &of.api, of.side) == Compatibility::Unknown)
    });
    let cannot = |n: usize| {
        wrong_kiln(ctx.dirs, &games, found, &mods_for(record, n, &runs), Some(n), site.held(record, n).as_deref())
    };
    let optional = picks.list(site, &copies, &copies_there, cannot);
    let here: Vec<Have> = present.iter().map(|m| m.copy()).collect();
    let mut needed = Ok(Needed::default());
    if let Some(there) = there.as_ref().filter(|_| !update) {
        let place = Place { ctx, profile: &as_profile(instance, &have), games: &there.games, others: &[] };
        // (the files that put something there: a main one that only the game runs asks nothing of a server)
        let files = mods.iter().filter(|(k, id)| !present.iter().any(|m| m.is(*k, id) && is_this(m)))
            .filter_map(|(k, id)| of_record(record, *k, id)).map(|of| of.file).collect();
        needed = site.needed(&place, record, &files, &found.title(), stays_on(&here), &all);
        // a mod there that has to be another version for it: the update's way changes both, and there is a way back
        update = needed.as_ref().is_ok_and(|n| !n.mods.is_empty());
    }
    if let Some(there) = there.filter(|_| update) {
        let gone: Vec<Have> = dropped.iter().map(|m| m.copy()).collect();
        let at = At { profile: &there.profile, games: &there.games, copies: &copies, present: &here, dropped: &gone, picks: &picks };
        let mut c = changes(ctx, site, found, &at, &mods, &all)?;
        for m in &mut c.group.mods {
            // (what is on the server is left where it is, and may be needed by those who join)
            m.data_too_big = false;
            m.shared_with_server |= there.players.contains(&(m.kind, m.id.clone()));
        }
        // (whoever joins needs the new version of those that change with it too)
        players.extend(c.group.mods.iter().filter(|m| m.shared_with_server && !lists(&all, m.kind, &m.id)).map(|m| m.name.clone()));
        (also, new_owner, stopped) = (c.also, c.new_owner, c.stopped);
        leaves = c.group.leaves.iter().filter(|l| !l.chosen).map(|l| l.name.clone()).collect();
        stopped = stops(found, &picks, &optional, copies_there.iter().any(|h| waits(&copies, h))).or(stopped);
        if stopped.is_none()
            && let Some((why, said)) = cannot_now(host, &there.by_hand, &c.group, &found.title())?
        {
            (stopped, trouble) = (Some(why), said);
        }
        sizes.extend(c.group.mods.iter().filter_map(|m| downloads(&m.source)));
        sizes.extend(c.group.brings.iter().filter_map(|a| downloads(&a.source)));
        sizes.retain(|(version, sha256, _)| !site.holds(version, sha256));
        let empty = c.group.mods.is_empty() && c.group.brings.is_empty() && c.group.leaves.is_empty();
        if stopped.is_none() && !empty {
            sizes.sort();
            sizes.dedup();
            plan.update = Some(Plan {
                profile: there.profile.id, groups: vec![c.group], blocked: Vec::new(), running: None, server_bound: false,
                keeps_none: false, download_bytes: sizes.iter().map(|(_, _, size)| size).sum(),
            });
        }
    } else if !settled {
        for (kind, id) in &mods {
            let Some(of) = of_record(record, *kind, id) else { continue };
            let on_server = present.iter().find(|m| m.is(*kind, id));
            if on_server.is_some_and(|m| is_this(m) || can_take_over(m)) {
                continue;
            }
            new_owner |= on_server.and_then(|m| m.source.as_ref())
                .and_then(|r| ledger.owner_of(r, project))
                .zip(found.owner())
                .is_some_and(|(had, now)| had != now);
            plan.mods.push((*kind, id.clone()));
            let source = found.source(of.file, of.version.clone(), None, None);
            sizes.extend(downloads(&source).filter(|(version, sha256, _)| !site.holds(version, sha256)));
            plan.site.push((found.name(*kind, id), source));
        }
        match needed {
            Ok(needed) => {
                for a in needed.brings {
                    also.push(Also { name: a.name.clone(), version: a.version.clone(), needed_by: a.needed_by.clone().unwrap_or_default(), have: None, part: false });
                    plan.mods.push((a.kind, a.id.clone()));
                    match &a.source {
                        Source::Library { hash } => {
                            plan.library.push(LibraryRef { kind: a.kind, id: a.id.clone(), version: a.version.clone(), hash: hash.clone() });
                        }
                        source => {
                            sizes.extend(downloads(source));
                            plan.site.push((a.name.clone(), source.clone()));
                        }
                    }
                }
            }
            Err(why) => {
                stopped = Some(Stopped::of(why));
                plan.mods.clear();
                plan.site.clear();
                plan.library.clear();
            }
        }
        if let Some(why) = stops(found, &picks, &optional, copies_there.iter().any(|h| waits(&copies, h))) {
            stopped = Some(why);
            (plan.mods, plan.site, plan.library) = (Vec::new(), Vec::new(), Vec::new());
        }
    }
    sizes.sort();
    sizes.dedup();

    let parts = found.parts(|kind, id| changing.iter().find(|m| m.kind == kind && m.id.eq_ignore_ascii_case(id)).map(|m| version(m)));
    let running = host.running();
    let view = ServerView {
        row,
        also,
        parts,
        leaves,
        game_only,
        players,
        stopped,
        new_owner,
        withdrawn: record.withdrawn,
        download_bytes: sizes.iter().map(|(_, _, size)| size).sum(),
        unknown_fit,
        running,
        update,
        trouble,
        optional,
        by_hand: record.has_by_hand(),
        unknown_files: record.main_only,
        nothing: plan.is_empty(),
        ticks: ticks.map(<[String]>::to_vec),
    };
    Ok((view, plan))
}

/// Why the update's way cannot take `group` to the server as it is now, in the words of a stopped window, and as the
/// server's updates say it where they have words for it.
fn cannot_now(host: &dyn Host, by_hand: &[(ModKind, String)], group: &crate::updates::apply::Group, name: &str)
              -> Result<Option<(Stopped, Option<Value>)>> {
    let touched = group.mods.iter().map(|m| (m.kind, &m.id, &m.name)).chain(group.leaves.iter().map(|l| (l.kind, &l.id, &l.name)));
    if let Some((_, _, hand)) = touched.into_iter().find(|(kind, id, _)| by_hand.iter().any(|(k, i)| k == kind && i == *id)) {
        let message = format!("{hand} was put on this server by hand. Update it from the server's mod list, which asks first.");
        let said = serde_json::json!({ "kind": "byHand", "name": hand });
        return Ok(Some((Stopped { message, page_url: None, again: false }, Some(said))));
    }
    match updates::reach(host) {
        Err(e) => Ok(Some((Stopped { message: e.message.clone(), page_url: None, again: true }, Some(said_of(&e))))),
        Ok(Reach::Staged) => {
            let kinds = group.mods.iter().map(|m| m.kind).chain(group.brings.iter().map(|a| a.kind)).chain(group.leaves.iter().map(|l| l.kind));
            let other = kinds.into_iter().any(|k| k != ModKind::Kiln);
            // (a server on another computer is never known to be stopped, so nothing to say "stop it" about)
            if other && host.instance().local_dir().is_err() {
                let message = format!("Kiln can't add {name} to a server on another computer from here. That server's Mods page says how.");
                let said = serde_json::json!({ "kind": "ownPage", "name": name });
                return Ok(Some((Stopped { message, page_url: None, again: false }, Some(said))));
            }
            if other || (!group.leaves.is_empty() && !host.admin()?.has("update_remove")) {
                let message = format!("{name} can only change while the server is stopped. Stop it, then try again.");
                let said = serde_json::json!({ "kind": updates::trouble::NEEDS_STOP, "message": message, "said": null });
                return Ok(Some((Stopped { message, page_url: None, again: true }, Some(said))));
            }
            Ok(None)
        }
        Ok(_) => Ok(None),
    }
}

/// The server as the needed-mods walk reads a profile.
fn as_profile(instance: &ServerInstance, have: &[Has]) -> crate::profile::Profile {
    let mut mods = crate::profile::ProfileMods::default();
    for m in have {
        // (one put there by hand is no copy of the Library's)
        let hash = m.source.as_ref().map(|r| r.hash.clone()).unwrap_or_default();
        mods.list_mut(m.kind).push(crate::profile::ProfileMod { id: m.id.clone(), version: m.version.clone(), hash, enabled: m.enabled });
    }
    crate::profile::Profile {
        format: 1, id: updates::profile_id(&instance.id), name: instance.name.clone(), created: String::new(), updated: String::new(),
        generation: 0, notes: String::new(), mods, dropins: Vec::new(), dropins_engines: false, data_dir: Default::default(), server: None,
        late: Vec::new(), mod_sets: Vec::new(), isolated_saves: false, companion_opt_outs: Vec::new(),
    }
}

/// Right after the button: what it does now, if that is what the window `said` (as [`super::install::as_shown`]).
pub fn as_shown(ctx: &Ctx, site: &Site, found: &Found, instance: &ServerInstance, said: &ServerView, yes: bool) -> Result<ServerPlan> {
    as_shown_on(ctx, site, found, &Live::new(instance.clone()), said, yes)
}

/// [`as_shown`] over the server as `host` reaches it.
pub fn as_shown_on(ctx: &Ctx, site: &Site, found: &Found, host: &dyn Host, said: &ServerView, yes: bool) -> Result<ServerPlan> {
    let (now, mut plan) = view_on_with(ctx, site, found, host, said.ticks.as_deref())?;
    let asks = now.new_owner || now.withdrawn || matches!(now.row, Row::Newer { .. } | Row::Elsewhere { .. });
    let same = ServerView { running: said.running, download_bytes: said.download_bytes, ..now } == *said;
    if !same || plan.is_empty() || (asks && !yes) {
        return Err(changed());
    }
    if yes {
        plan.update = plan.update.map(|p| confirmed(&p));
    }
    Ok(plan)
}

/// Brings what [`view`] planned for the add flow into the Library (the engine's own download, checks and records). -> the
/// entries to give the server's add flow. Err for a mod that asks for a newer Kiln than the server has: the flow does not
/// look at that, and the server would not load it.
pub fn fetch(ctx: &Ctx, site: &Site, plan: &ServerPlan, progress: &mut dyn Progress) -> Result<Vec<LibraryRef>> {
    let mut entries = plan.library.clone();
    // (one file of the site can hold several of the mods)
    let mut files: Vec<(&str, &Source)> = Vec::new();
    for (name, source) in &plan.site {
        let Source::Catalog { version_id, sha256, .. } = source else { continue };
        if !files.iter().any(|(_, had)| matches!(had, Source::Catalog { version_id: v, sha256: s, .. } if v == version_id && s == sha256)) {
            files.push((name, source));
        }
    }
    let total = files.len() as u32;
    for (i, (name, source)) in files.into_iter().enumerate() {
        if total > 1 {
            progress.item(i as u32 + 1, total, name);
        }
        entries.extend(site.fetch(ctx, name, source, progress)?);
    }
    let refs = plan.mods.iter().map(|(kind, id)| {
        entries.iter().find(|r| r.kind == *kind && r.id.eq_ignore_ascii_case(id)).cloned()
            .ok_or_else(|| Error::new(ErrorCode::Refused, "The file doesn't hold what kiln.nexus says. Nothing was installed."))
    }).collect::<Result<Vec<_>>>()?;
    if let Some(on) = &plan.kiln {
        for r in &refs {
            if let Some(range) = needs_kiln(ctx.dirs, r, std::slice::from_ref(on)) {
                return Err(newer_kiln(&name_of(ctx.dirs, r), &r.version, None, Some(&range), true));
            }
        }
    }
    Ok(refs)
}

fn take_over_now(ctx: &Ctx, site: &Site, found: &Found, host: &dyn Host) -> Result<usize> {
    let have = mods_on(ctx, host)?;
    let ledger = site.ledger();
    let receipts = site.receipts()?;
    let copies = Copies { ledger: &ledger, receipts: &receipts, project: &found.project.id, record: &found.record };
    let all = mods_of(&found.record);
    let side_of = |kind: ModKind, id: &str| of_record(&found.record, kind, id).map_or(Side::Both, |of| of.side);
    let mods: Vec<(ModKind, String)> = all.iter().filter(|(k, id)| side_of(*k, id) != Side::Client).cloned().collect();
    let mut refs: Vec<LibraryRef> = mods.iter()
        .filter_map(|(k, id)| have.iter().find(|m| m.is(*k, id)))
        .filter(|m| !m.by_hand)
        .filter_map(|m| m.source.as_ref())
        .filter(|r| copies.take_over(site, r))
        .cloned()
        .collect();
    if refs.is_empty() {
        return Ok(0);
    }
    super::install::add_archive_siblings(ctx.dirs, site, found, &copies, &mut refs);
    super::updates::record_take_over(ctx.dirs, &refs, &found.record, found.owner())?;
    site.read_again();
    Ok(refs.len())
}

/// Links the server's copies that are byte for byte `found`'s file to this project (`How::Hash`), without downloading
/// or changing any file on this PC or on the server. Returns how many copies were linked.
pub fn take_over(ctx: &Ctx, site: &Site, found: &Found, instance: &ServerInstance) -> Result<usize> {
    take_over_on(ctx, site, found, &Live::new(instance.clone()))
}

/// [`take_over`] over the server as `host` reaches it.
pub fn take_over_on(ctx: &Ctx, site: &Site, found: &Found, host: &dyn Host) -> Result<usize> {
    let (view, _) = view_on(ctx, site, found, host)?;
    if !matches!(view.row, Row::Same { from: Some(_), .. }) {
        return Ok(0);
    }
    take_over_now(ctx, site, found, host)
}

/// Right after the install window's button for a same-file copy on a server: links it if the server still matches what
/// the window `said`. Err with reason `changed` if anything changed meanwhile.
pub fn take_over_as_shown(ctx: &Ctx, site: &Site, found: &Found, instance: &ServerInstance, said: &ServerView, yes: bool) -> Result<usize> {
    take_over_as_shown_on(ctx, site, found, &Live::new(instance.clone()), said, yes)
}

/// [`take_over_as_shown`] over the server as `host` reaches it.
pub fn take_over_as_shown_on(ctx: &Ctx, site: &Site, found: &Found, host: &dyn Host, said: &ServerView, yes: bool) -> Result<usize> {
    let (now, _) = view_on(ctx, site, found, host)?;
    let same = ServerView { running: said.running, download_bytes: said.download_bytes, ..now.clone() } == *said;
    if !same || !matches!(now.row, Row::Same { from: Some(_), .. }) || !yes {
        return Err(changed());
    }
    let n = take_over_now(ctx, site, found, host)?;
    if n == 0 {
        return Err(changed());
    }
    Ok(n)
}
