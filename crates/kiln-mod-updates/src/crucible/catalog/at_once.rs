//! A press on a card's button: whether the install goes in at once, or the install window has to open first because
//! something needs the player's answer. The look, the view and the plan are the window's own ([`super::install`],
//! [`super::server`]); this only decides, by the rule the Update buttons of the mod list follow.

use super::install::{self, Found, Row, View, changed};
use super::optional::OptionalFile;
use super::server::{self, ServerPlan, ServerView};
use super::updates::Site;
use crate::server::instance::ServerInstance;
use crate::updates::apply::server::{Host, Live};
use crate::updates::apply::{Ctx, Plan};
use crate::updates::status::Compatibility;
use crate::Result;
use serde::Serialize;

/// Why the window has to open first.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "kebab-case")]
pub enum Ask {
    /// Another mod comes along.
    Also,
    /// It needs another Kiln than the target has, or the target has none.
    Kiln,
    /// It replaces a copy from another place.
    Elsewhere,
    /// The target has a newer version.
    Newer,
    /// A modpack brings it.
    Pack,
    /// A server and its players need the same version.
    Players,
    Adult,
    /// Its author withdrew the version.
    Withdrawn,
    /// The version is on hold or taken down.
    Pulled,
    NewOwner,
    /// Several mods of one download change, or one of them comes or goes.
    Parts,
    /// Kiln can't tell whether it fits.
    UnknownFit,
    /// The profile belongs to a server.
    ServerBound,
    /// The mod's data is too big to copy, or no copies are kept.
    NoWayBack,
    /// Something it needs cannot be had, or the target cannot take it now.
    Stopped,
    /// A server runs none of it.
    GameOnly,
    /// It is new there and has optional files to pick from.
    Files,
}

/// What a press comes to.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Press {
    Go,
    Ask(Ask),
    /// The target has this exact file from elsewhere: linking it switches its updates to kiln.nexus without a download.
    TakeOver,
    /// The target has this very version.
    Have,
}

fn of_row(row: &Row) -> Option<Press> {
    match row {
        Row::Same { from: Some(_), .. } => Some(Press::TakeOver),
        Row::Same { from: None, .. } => Some(Press::Have),
        Row::Newer { .. } => Some(Press::Ask(Ask::Newer)),
        Row::Elsewhere { .. } => Some(Press::Ask(Ask::Elsewhere)),
        Row::Pack { .. } => Some(Press::Ask(Ask::Pack)),
        Row::NeedsKiln { .. } | Row::OlderKiln { .. } | Row::NoKiln => Some(Press::Ask(Ask::Kiln)),
        Row::New | Row::InLibrary | Row::Older { .. } => None,
    }
}

/// The first of `asks` that holds, else go.
fn first(asks: &[(bool, Ask)]) -> Press {
    asks.iter().find(|(holds, _)| *holds).map_or(Press::Go, |(_, ask)| Press::Ask(*ask))
}

/// The window has something to pick. (An update takes those that are there along, and asks nothing.)
fn offers(files: &[OptionalFile]) -> bool {
    files.iter().any(|f| f.cannot.is_none())
}

/// What only a plan with copies to replace asks: today's rule of the Update buttons.
fn of_update(plan: &Plan) -> Press {
    let mods = || plan.groups.iter().flat_map(|g| &g.mods);
    first(&[
        (plan.groups.iter().any(|g| g.mods.len() > 1 || !g.brings.is_empty() || !g.leaves.is_empty()), Ask::Parts),
        (mods().any(|m| m.shared_with_server), Ask::Players),
        (mods().any(|m| m.data_too_big) || plan.keeps_none, Ask::NoWayBack),
        (mods().any(|m| m.fit != Compatibility::Compatible), Ask::UnknownFit),
    ])
}

/// For a profile.
pub fn press(found: &Found, view: &View, plan: &Plan) -> Press {
    if let Some(press) = of_row(&view.row) {
        return press;
    }
    let new = !matches!(view.row, Row::Older { .. });
    let asks = first(&[
        (view.stopped.is_some() || plan.groups.is_empty(), Ask::Stopped),
        (view.withdrawn, Ask::Withdrawn),
        (view.new_owner, Ask::NewOwner),
        (found.project.adult, Ask::Adult),
        (!view.also.is_empty(), Ask::Also),
        (!view.leaves.is_empty(), Ask::Parts),
        (view.server_bound, Ask::ServerBound),
        (view.unknown_fit, Ask::UnknownFit),
        (new && offers(&view.optional), Ask::Files),
    ]);
    if asks == Press::Go && !new { of_update(plan) } else { asks }
}

/// For a server.
pub fn press_server(found: &Found, view: &ServerView, plan: &ServerPlan) -> Press {
    if view.game_only {
        return Press::Ask(Ask::GameOnly);
    }
    if let Some(press) = of_row(&view.row) {
        return press;
    }
    let new = !matches!(view.row, Row::Older { .. });
    let asks = first(&[
        (view.stopped.is_some() || view.trouble.is_some() || plan.is_empty(), Ask::Stopped),
        (view.withdrawn, Ask::Withdrawn),
        (view.new_owner, Ask::NewOwner),
        (found.project.adult, Ask::Adult),
        (!view.also.is_empty(), Ask::Also),
        (!view.leaves.is_empty(), Ask::Parts),
        (!view.players.is_empty(), Ask::Players),
        (view.unknown_fit, Ask::UnknownFit),
        (new && offers(&view.optional), Ask::Files),
    ]);
    match &plan.update {
        Some(update) if asks == Press::Go && !new => of_update(update),
        _ => asks,
    }
}

/// The plan of a press that goes at once, made in its task: what needs an answer by now (the target changed since the
/// press) is refused with the reason `changed`.
pub fn plan(ctx: &Ctx, site: &Site, found: &Found, profile: &str) -> Result<Plan> {
    let (view, plan) = install::view(ctx, site, found, profile)?;
    if press(found, &view, &plan) == Press::Go { Ok(plan) } else { Err(changed()) }
}

/// [`plan`] for a server.
pub fn plan_server(ctx: &Ctx, site: &Site, found: &Found, instance: &ServerInstance) -> Result<ServerPlan> {
    plan_on(ctx, site, found, &Live::new(instance.clone()))
}

/// [`plan_server`] for a server reached through `host` (tests: a server that runs without its process).
#[doc(hidden)]
pub fn plan_on(ctx: &Ctx, site: &Site, found: &Found, host: &dyn Host) -> Result<ServerPlan> {
    let (view, plan) = server::view_on(ctx, site, found, host)?;
    if press_server(found, &view, &plan) == Press::Go { Ok(plan) } else { Err(changed()) }
}
