//! Installing one mod from its link onto a server on this PC: what the site's mod means for that server ([`view`]), and
//! the download into the Library ([`fetch`]). Putting it on the server is the server's own add flow, with its own
//! questions (`server::add`): nothing here writes into a server's folder.

use super::install::{Also, Copies, FilePart, Found, From, Row, Stopped, key};
use super::updates::{Site, mods_of, of_record};
use crate::game::{GameInstall, GameKind, PathMode, Platform};
use crate::library::LibraryRef;
use crate::manifest::{ModKind, Side};
use crate::profile::{Profile, ProfileMod, ProfileMods};
use crate::server::ServerMod;
use crate::server::instance::ServerInstance;
use crate::task::Progress;
use crate::updates::apply::{Ctx, SiteSteps, Source, installed_kiln, newer, shown};
use crate::updates::github_select::{self, Declared};
use crate::updates::status::Compatibility;
use crate::{Error, ErrorCode, Result};
use serde::Serialize;

/// What the window says about one server.
#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ServerView {
    #[serde(flatten)]
    pub row: Row,
    pub also: Vec<Also>,
    pub parts: Vec<FilePart>,
    /// Only the game runs this download: a server takes none of it.
    pub game_only: bool,
    /// Mods of the download that run in the game too: whoever joins may need them.
    pub players: Vec<String>,
    pub stopped: Option<Stopped>,
    pub new_owner: bool,
    pub withdrawn: bool,
    pub download_bytes: u64,
    /// The server runs.
    pub running: bool,
}

/// What [`fetch`] brings into the Library.
#[derive(Debug, Clone)]
pub struct ServerPlan {
    pub server: String,
    /// The mods the server gets, the link's own first.
    mods: Vec<(ModKind, String)>,
    /// From the site: a mod's name and its version there.
    site: Vec<(String, Source)>,
    /// Already in the Library.
    library: Vec<LibraryRef>,
}

impl ServerPlan {
    pub fn is_empty(&self) -> bool {
        self.mods.is_empty()
    }

    /// The site's versions in it, each once: what to count once the server has them.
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

fn kind_of(m: &ServerMod) -> ModKind {
    m.kind.unwrap_or(ModKind::Kiln)
}

/// The server as the needed-mods walk reads a profile.
fn as_profile(instance: &ServerInstance, have: &[ServerMod]) -> Profile {
    let mut mods = ProfileMods::default();
    for m in have {
        mods.list_mut(kind_of(m)).push(ProfileMod {
            id: m.id.clone(), version: m.version.clone().unwrap_or_default(), hash: String::new(), enabled: m.enabled,
        });
    }
    Profile {
        format: 1, id: format!("@server.{}", instance.id), name: instance.name.clone(), created: String::new(), updated: String::new(),
        generation: 0, notes: String::new(), mods, dropins: Vec::new(), dropins_engines: false, data_dir: Default::default(), server: None,
        late: Vec::new(), mod_sets: Vec::new(), isolated_saves: false, companion_opt_outs: Vec::new(),
    }
}

/// Why the Kiln on the server rules the version out. A server with a Kiln Kiln cannot name is not ruled out.
fn kiln_stops(ctx: &Ctx, instance: &ServerInstance, found: &Found, mods: &[(ModKind, String)]) -> Result<Option<Row>> {
    let dir = instance.local_dir()?;
    if !dir.join("kiln").join("kiln-core.dll").is_file() {
        return Ok(Some(Row::NoKiln));
    }
    let game = GameInstall {
        id: instance.id.clone(), kind: GameKind::Server, path: dir.to_path_buf(), exe: crate::game::SERVER_EXE.into(),
        app_id: crate::SERVER_APP_ID, library: None, platform: if cfg!(windows) { Platform::Windows } else { Platform::Wine },
        prefix: None, build_id: None, exe_sha256: None, steam_flavor: None, path_mode: PathMode::Native, source: "manual".into(),
    };
    let Some((version, has)) = installed_kiln(ctx.dirs, &game) else { return Ok(None) };
    for (kind, id) in mods {
        let Some(of) = of_record(&found.record, *kind, id) else { continue };
        let Some(api) = of.api.clone().or_else(|| found.record.api.clone()) else { continue };
        let declared = Declared { side: of.side, api_version: api.clone() };
        if github_select::compatibility_for_kind(Some(&declared), &has, None, *kind) == Compatibility::Incompatible {
            return Ok(Some(Row::NeedsKiln { api, has: version }));
        }
    }
    Ok(None)
}

/// What the window says about `instance`, and what its button brings into the Library before the server's add flow
/// runs. Reads only.
pub fn view(ctx: &Ctx, site: &Site, found: &Found, instance: &ServerInstance) -> Result<(ServerView, ServerPlan)> {
    let dirs = ctx.dirs;
    let record = &found.record;
    let project = found.project.id.as_str();
    let have = crate::server::control::mods(instance)?;
    let ledger = site.ledger();
    let receipts = site.receipts()?;
    let copies = Copies { dirs, ledger: &ledger, receipts: &receipts, project, record };
    let all = mods_of(record);
    if all.is_empty() {
        return Err(Error::new(ErrorCode::Unsupported, "This is a kind of mod this Kiln doesn't know. Update Kiln first."));
    }
    let side_of = |kind: ModKind, id: &str| of_record(record, kind, id).map_or(Side::Both, |of| of.side);
    let mods: Vec<(ModKind, String)> = all.iter().filter(|(k, id)| side_of(*k, id) != Side::Client).cloned().collect();
    let game_only = mods.is_empty();
    let present: Vec<&ServerMod> = mods.iter()
        .filter_map(|(k, id)| have.iter().find(|m| kind_of(m) == *k && m.id.eq_ignore_ascii_case(id)))
        .collect();
    let is_this = |m: &ServerMod| m.source.as_ref().is_some_and(|r| copies.is_this(r));
    // by hand: nothing says it is this project's
    let of_this = |m: &ServerMod| m.source.as_ref().is_some_and(|r| copies.of_this_project(r));
    let version = |m: &ServerMod| {
        m.source.as_ref().and_then(|r| ledger.of(r)).map(|c| c.version.clone()).or_else(|| m.version.clone()).unwrap_or_default()
    };
    let held: Vec<Option<LibraryRef>> = mods.iter().map(|(k, id)| copies.held(*k, id)).collect();

    let mut row = if let Some(first) = present.first() {
        if present.len() == mods.len() && present.iter().all(|m| is_this(m)) {
            Row::Same { key: key(kind_of(first), &first.id) }
        } else if let Some(other) = present.iter().find(|m| !of_this(m)) {
            let from = other.source.as_ref().map_or(From::File, |r| copies.came_from(r));
            Row::Elsewhere { have: version(other), from }
        } else if newer(&version(first), &record.version) {
            Row::Newer { have: version(first) }
        } else {
            Row::Older { have: version(first) }
        }
    } else if !game_only && held.iter().all(Option::is_some) {
        Row::InLibrary
    } else {
        Row::New
    };
    if !game_only
        && !matches!(row, Row::Same { .. })
        && let Some(no) = kiln_stops(ctx, instance, found, &mods)?
    {
        row = no;
    }
    let settled = game_only || matches!(row, Row::Same { .. } | Row::NeedsKiln { .. } | Row::NoKiln);

    let mut plan = ServerPlan { server: instance.id.clone(), mods: Vec::new(), site: Vec::new(), library: Vec::new() };
    let mut also = Vec::new();
    let mut stopped = None;
    let mut new_owner = false;
    let mut sizes: Vec<(String, u64)> = Vec::new();
    if !settled {
        for ((kind, id), held) in mods.iter().zip(&held) {
            let Some(of) = of_record(record, *kind, id) else { continue };
            let on_server = present.iter().find(|m| kind_of(m) == *kind && m.id.eq_ignore_ascii_case(id));
            if on_server.is_some_and(|m| is_this(m)) {
                continue;
            }
            new_owner |= on_server.and_then(|m| m.source.as_ref())
                .and_then(|r| ledger.owner_of(r, project))
                .zip(found.owner())
                .is_some_and(|(had, now)| had != now);
            plan.mods.push((*kind, id.clone()));
            match held {
                Some(r) => plan.library.push(r.clone()),
                None => {
                    plan.site.push((found.name(*kind, id), found.source(of.version.clone(), None, None)));
                    sizes.push((record.id.clone(), record.primary().size));
                }
            }
        }
        let profile = as_profile(instance, &have);
        match site.needed(&profile, record, &shown(&found.project.title), &all) {
            Ok(needed) => {
                for a in needed {
                    also.push(Also { name: a.name.clone(), version: a.version.clone(), needed_by: a.needed_by.clone().unwrap_or_default() });
                    plan.mods.push((a.kind, a.id.clone()));
                    match &a.source {
                        Source::Library { hash } => {
                            plan.library.push(LibraryRef { kind: a.kind, id: a.id.clone(), version: a.version.clone(), hash: hash.clone() });
                        }
                        source => {
                            if let Source::Catalog { version_id, size, .. } = source {
                                sizes.push((version_id.clone(), *size));
                            }
                            plan.site.push((a.name.clone(), source.clone()));
                        }
                    }
                }
            }
            Err((_, message, page_url)) => {
                stopped = Some(Stopped { message, page_url });
                plan.mods.clear();
                plan.site.clear();
                plan.library.clear();
            }
        }
    }
    sizes.sort();
    sizes.dedup();

    let parts: Vec<FilePart> = match &record.parts {
        Some(parts) => parts.iter().filter_map(|p| Some((super::mod_kind(&p.kind)?, p))).map(|(kind, p)| FilePart {
            name: found.name(kind, &p.mod_id),
            version: shown(if p.version.is_empty() { &record.version } else { &p.version }),
            side: p.side.clone(),
        }).collect(),
        None => Vec::new(),
    };
    let players = mods.iter().filter(|(k, id)| side_of(*k, id) == Side::Both).map(|(k, id)| found.name(*k, id)).collect();
    let view = ServerView {
        row,
        also,
        parts,
        game_only,
        players,
        stopped,
        new_owner,
        withdrawn: record.withdrawn,
        download_bytes: sizes.iter().map(|(_, size)| size).sum(),
        running: crate::server::run::pid(instance).is_some(),
    };
    Ok((view, plan))
}

/// Brings what [`view`] planned into the Library (the engine's own download, checks and records). -> the entries to give
/// the server's add flow.
pub fn fetch(ctx: &Ctx, site: &Site, plan: &ServerPlan, progress: &mut dyn Progress) -> Result<Vec<LibraryRef>> {
    let mut entries = plan.library.clone();
    let mut had: Vec<&str> = Vec::new();
    for (name, source) in &plan.site {
        let Source::Catalog { version_id, .. } = source else { continue };
        if !had.contains(&version_id.as_str()) {
            had.push(version_id);
            entries.extend(site.fetch(ctx, name, source, progress)?);
        }
    }
    plan.mods.iter().map(|(kind, id)| {
        entries.iter().find(|r| r.kind == *kind && r.id.eq_ignore_ascii_case(id)).cloned()
            .ok_or_else(|| Error::new(ErrorCode::Refused, "The file doesn't hold what kiln.nexus says. Nothing was installed."))
    }).collect()
}
