//! Updates that install themselves: which mods may, and why the others wait.
//!
//! Every condition is one named [`Rule`], and a mod is updated only when all of them hold for it ([`waits_for`]).
//! What Kiln does not know counts against: no verdict, no record of where the installed copy came from. How long the
//! version has been out does not matter: it installs itself as soon as a check finds it (James, 2026-12-30).
//!
//! [`run`] is one pass over the profile on screen. The launcher calls it after each check it makes by itself, while
//! nothing else runs. It never complains: offline, or when something fails, nothing is updated and a later pass tries
//! again. What it did is told to the player once ([`untold`], [`told`]); why a mod waits is kept ([`waiting`]).
//!
//! A pass asks the sources only about the mods set to Automatic and what goes with them, and never Nexus Mods: nothing
//! from there installs itself.
//!
//! A pass keeps its memory in `<data>/updates/auto.json`.

use super::apply::{self, authors, Fetched, Group, Outcome, Plan, PlanMod, Ready, Switched, Wanted, Why};
use super::choice::{self, Choice, Choices};
use super::history;
use super::receipt::{self, ReceiptFile, ReceiptProvider, SourceIdentity, NEXUS_DESTINATION};
use super::status::{Compatibility, ModUpdateStatus, Provider, UpdateState};
use crate::library::LibraryRef;
use crate::manifest::ModKind;
use crate::paths::DataDirs;
use crate::task::Progress;
use crate::util::parse_rfc3339;
use crate::Result;
use serde::{Deserialize, Serialize};
use std::path::PathBuf;

/// How far ahead of the PC's clock a check may be dated: the clock was set back a little since.
pub const CLOCK_SKEW_SECS: i64 = 60 * 60;
pub const STATE_FILE: &str = "auto.json";
const FORMAT: u32 = 1;

// ------------------------------------------------------------------------------------------------ the rules

/// A condition an update needs before it installs itself, named after why the mod waits when it does not hold.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum Rule {
    /// The main switch is on; for a server's mods, that server's switch.
    SwitchedOff,
    /// The player chose Automatic for the mod.
    NotChosen,
    /// The profile is not bound to a server.
    ServerBound,
    /// The server is on this PC.
    ServerElsewhere,
    /// No modpack brings the mod.
    PackBrings,
    /// The new version is not a copy from someone's Crucible pack.
    PackCopy,
    /// It is not from Nexus Mods: nothing says there whether a file fits before it is downloaded.
    FromNexus,
    /// A game of the profile does not run.
    GameOpen,
    /// The launcher does nothing else, and no game is starting.
    Busy,
    /// A check succeeded within the last day.
    NotChecked,
    /// The version is a higher one, not the same one published again.
    SameVersion,
    /// It is a release, not a beta.
    Beta,
    /// The new version loads here.
    NotCompatible,
    /// It comes from where the installed copy came from.
    OtherSource,
    /// The same account holds that source.
    OtherOwner,
    /// It names the same authors.
    OtherAuthor,
    /// It changes no mod beside the ones checked: none is added, switched on or updated along with it.
    BringsAnother,
    /// Server and players do not need it in the same version, or the second switch is on (never for a server's mods).
    SharedWithServer,
    /// The mod's own data is small enough to copy.
    DataTooBig,
    /// Settings keeps an earlier version to go back to.
    NoWayBack,
    /// Every mod that goes together with it may install itself.
    GroupWaits,
}

/// Whether two things are the same, as far as Kiln knows.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Match {
    Same,
    Different,
    Unknown,
}

/// Whose mods are asked about.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Scope {
    /// A profile of this launcher. `server_bound`: it belongs to a server.
    Profile { server_bound: bool },
    /// A server's own mods. `local`: the server runs on this PC.
    Server { local: bool },
}

/// What only the download shows.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Download {
    /// A mod that was not checked would be added, switched on or updated along with it.
    pub brings_another: bool,
    pub author: Match,
}

/// Everything the rules look at, for one mod. Times are unix seconds.
#[derive(Debug, Clone, Copy)]
pub struct Facts {
    pub scope: Scope,
    /// The main switch, or the server's.
    pub switched_on: bool,
    pub choice: Choice,
    pub pack_brings: bool,
    pub pack_copy: bool,
    pub from_nexus: bool,
    pub game_open: bool,
    pub busy: bool,
    /// When the last successful check answered. None: never, or a later try failed.
    pub checked_at: Option<i64>,
    pub new_upload: bool,
    pub beta: bool,
    pub fit: Compatibility,
    pub source: Match,
    pub owner: Match,
    pub shared_with_server: bool,
    /// The second switch.
    pub shared_too: bool,
    pub data_too_big: bool,
    pub keeps_none: bool,
    /// The PC's clock.
    pub now: i64,
    /// Another mod of the group waits.
    pub group_waits: bool,
    /// None before the download: the rules about it hold until then.
    pub download: Option<Download>,
}

impl Rule {
    /// Every rule, in the order a player is told them: what they decided, what is in the way now, then what is the
    /// matter with the new version.
    pub const ALL: [Rule; 21] = [
        Rule::SwitchedOff,
        Rule::NotChosen,
        Rule::ServerBound,
        Rule::ServerElsewhere,
        Rule::PackBrings,
        Rule::PackCopy,
        Rule::FromNexus,
        Rule::GameOpen,
        Rule::Busy,
        Rule::NotChecked,
        Rule::SameVersion,
        Rule::Beta,
        Rule::NotCompatible,
        Rule::OtherSource,
        Rule::OtherOwner,
        Rule::OtherAuthor,
        Rule::BringsAnother,
        Rule::SharedWithServer,
        Rule::DataTooBig,
        Rule::NoWayBack,
        Rule::GroupWaits,
    ];

    /// Whether the condition holds, so this rule does not stop the update.
    pub fn holds(self, f: &Facts) -> bool {
        match self {
            Rule::SwitchedOff => f.switched_on,
            Rule::NotChosen => f.choice == Choice::Automatic,
            Rule::ServerBound => f.scope != Scope::Profile { server_bound: true },
            Rule::ServerElsewhere => f.scope != Scope::Server { local: false },
            Rule::PackBrings => !f.pack_brings,
            Rule::PackCopy => !f.pack_copy,
            Rule::FromNexus => !f.from_nexus,
            Rule::GameOpen => !f.game_open,
            Rule::Busy => !f.busy,
            Rule::NotChecked => f.checked_at.is_some_and(|at| at <= f.now + CLOCK_SKEW_SECS && f.now - at <= super::STALE_AFTER_SECS),
            Rule::SameVersion => !f.new_upload,
            Rule::Beta => !f.beta,
            Rule::NotCompatible => f.fit == Compatibility::Compatible,
            Rule::OtherSource => f.source == Match::Same,
            Rule::OtherOwner => f.owner == Match::Same,
            Rule::OtherAuthor => f.download.is_none_or(|d| d.author == Match::Same),
            Rule::BringsAnother => f.download.is_none_or(|d| !d.brings_another),
            Rule::SharedWithServer => !f.shared_with_server || (f.shared_too && matches!(f.scope, Scope::Profile { .. })),
            Rule::DataTooBig => !f.data_too_big,
            Rule::NoWayBack => !f.keeps_none,
            Rule::GroupWaits => !f.group_waits,
        }
    }
}

/// The rules that do not hold, the most telling first. Empty: the update may install itself.
pub fn waits_for(f: &Facts) -> Vec<Rule> {
    Rule::ALL.into_iter().filter(|r| !r.holds(f)).collect()
}

// ------------------------------------------------------------------------------------------------ where a mod is from

/// Where an installed copy came from, as far as Kiln knows: what it saw when the bytes arrived, else what that
/// version's own manifest says.
pub(crate) fn came_from(dirs: &DataDirs, receipts: &ReceiptFile, r: &LibraryRef) -> Option<SourceIdentity> {
    let seen = receipts.receipt(r).and_then(|x| match x.provider {
        ReceiptProvider::Github => Some(SourceIdentity { provider: Provider::Github, destination: x.destination.to_ascii_lowercase() }),
        ReceiptProvider::Nexus => Some(SourceIdentity {
            provider: Provider::Nexus,
            destination: format!("{NEXUS_DESTINATION}/{}/{}", x.mod_id, x.file_chain_id.as_deref().unwrap_or_default()),
        }),
        ReceiptProvider::Local => None,
    });
    seen.or_else(|| {
        let folder = crate::library::path_of(dirs, r).ok()?;
        super::coordinator::authored(r.kind, &folder).map(|spec| SourceIdentity::of(&spec))
    })
}

/// The source the check asked.
pub(crate) fn checked_source(s: &ModUpdateStatus) -> Option<SourceIdentity> {
    s.source.as_ref().map(|i| SourceIdentity {
        provider: i.provider,
        destination: if i.provider == Provider::Github { i.destination.to_ascii_lowercase() } else { i.destination.clone() },
    })
}

pub(crate) fn same<T: PartialEq>(a: Option<T>, b: Option<T>) -> Match {
    match (a, b) {
        (Some(a), Some(b)) if a == b => Match::Same,
        (Some(_), Some(_)) => Match::Different,
        _ => Match::Unknown,
    }
}

/// The account that holds a source: a GitHub repository's owner, a Nexus Mods page.
pub(crate) fn owner_of(s: &SourceIdentity) -> (Provider, &str) {
    let mut parts = s.destination.split('/');
    let owner = if s.provider == Provider::Nexus { parts.nth(1) } else { parts.next() };
    (s.provider, owner.unwrap_or_default())
}

/// What the site itself says of a version of one of its projects stands for the comparisons other sources need: whose
/// the project is and where the copy came from.
#[cfg(feature = "catalog")]
pub(crate) fn of_site(f: &mut Facts, m: &PlanMod) {
    let apply::Source::Catalog { beta, same_source, owner_changed, .. } = &m.source else { return };
    f.beta = *beta;
    let matched = |known: Option<bool>| match known {
        Some(true) => Match::Same,
        Some(false) => Match::Different,
        None => Match::Unknown,
    };
    f.source = matched(*same_source);
    f.owner = matched(owner_changed.map(|changed| !changed));
}

// ------------------------------------------------------------------------------------------------ what a pass keeps

/// A mod the player set to Automatic that did not install itself.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Waiting {
    pub profile: String,
    pub kind: ModKind,
    pub id: String,
    pub name: String,
    pub version: Option<String>,
    /// The rules that did not hold, the most telling first. Empty: [`Waiting::blocked`] says why.
    #[serde(deserialize_with = "known_rules")]
    pub rules: Vec<Rule>,
    /// The plan has no Update button for it either.
    pub blocked: Option<Why>,
    /// With [`Rule::GroupWaits`]: the name of the mod that holds the group back.
    pub with: Option<String>,
}

/// The rules this Kiln knows. One that is gone (the wait of a day and what guarded it) or that a newer Kiln wrote must
/// not make the file around it unreadable: a server's holds its whole list of updates.
fn known_rules<'de, D: serde::Deserializer<'de>>(d: D) -> std::result::Result<Vec<Rule>, D::Error> {
    let names = Vec::<serde_json::Value>::deserialize(d)?;
    Ok(names.into_iter().filter_map(|n| serde_json::from_value(n).ok()).collect())
}

impl Waiting {
    /// Whether there is still a reason: one kept by an earlier Kiln may have had none but rules that are gone.
    pub(crate) fn has_reason(&self) -> bool {
        !self.rules.is_empty() || self.blocked.is_some()
    }
}

#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase", default)]
struct State {
    format: u32,
    /// History entries made by a pass that the player has not been told about.
    untold: Vec<u64>,
    waiting: Vec<Waiting>,
}

fn state_path(dirs: &DataDirs) -> PathBuf {
    super::root_of(dirs).join(STATE_FILE)
}

/// The memory, empty when there is none or it cannot be read. None: a newer Kiln wrote it.
fn read_state(dirs: &DataDirs) -> Option<State> {
    let value = crate::util::read_json::<serde_json::Value>(&state_path(dirs)).ok().flatten().unwrap_or_default();
    if value.get("format").and_then(serde_json::Value::as_u64).is_some_and(|f| f > u64::from(FORMAT)) {
        return None;
    }
    Some(serde_json::from_value(value).unwrap_or_default())
}

fn update_state<T>(dirs: &DataDirs, f: impl FnOnce(&mut State) -> T) -> Result<T> {
    let _lock = super::lock(dirs)?;
    let newer = read_state(dirs).is_none();
    let mut state = read_state(dirs).unwrap_or_default();
    let out = f(&mut state);
    if !newer {
        state.format = FORMAT;
        crate::util::write_json_atomic(&state_path(dirs), &state)?;
    }
    Ok(out)
}

/// Why the profile's mods that are set to Automatic have not updated, as of the last pass.
pub fn waiting(dirs: &DataDirs, profile: &str) -> Vec<Waiting> {
    read_state(dirs).unwrap_or_default().waiting.into_iter().filter(|w| w.profile == profile && w.has_reason()).collect()
}

fn of_these(entries: Vec<history::Entry>, ids: &[u64]) -> Vec<history::Entry> {
    entries.into_iter().filter(|e| ids.contains(&e.id) && !e.undone).collect()
}

/// The updates that installed themselves and the player has not been told about, the newest first.
pub fn untold(dirs: &DataDirs) -> Result<Vec<history::Entry>> {
    let ids = read_state(dirs).unwrap_or_default().untold;
    if ids.is_empty() {
        return Ok(Vec::new());
    }
    Ok(of_these(history::list(dirs)?, &ids))
}

/// The player has been told about these.
pub fn told(dirs: &DataDirs, ids: &[u64]) -> Result<()> {
    update_state(dirs, |s| s.untold.retain(|id| !ids.contains(id)))
}

// ------------------------------------------------------------------------------------------------ one pass

/// The calls a pass makes into [`apply`], so a test can stand in for them.
pub trait Updates {
    fn plan(&self, profile: &str, wanted: &[Wanted], progress: &mut dyn Progress) -> Result<Plan>;
    fn fetch(&self, plan: &Plan, groups: &[String], progress: &mut dyn Progress) -> Result<Fetched>;
    /// [`Outcome::Waiting`]: a game runs. Nothing that installs itself waits in the queue.
    fn switch(&self, ready: &Ready) -> Result<Outcome>;
}

struct Live<'a>(&'a apply::Ctx<'a>);

impl Updates for Live<'_> {
    fn plan(&self, profile: &str, wanted: &[Wanted], progress: &mut dyn Progress) -> Result<Plan> {
        apply::plan(self.0, profile, wanted, progress)
    }
    fn fetch(&self, plan: &Plan, groups: &[String], progress: &mut dyn Progress) -> Result<Fetched> {
        apply::fetch(self.0, plan, Some(groups), progress)
    }
    fn switch(&self, ready: &Ready) -> Result<Outcome> {
        apply::switch_or_leave(self.0, ready)
    }
}

/// What a pass is about.
pub struct Pass<'a> {
    /// The profile on screen.
    pub profile: &'a str,
    /// The launcher's own word: a task other than this one runs, or a game is starting or running. Asked before the
    /// plan and again before every switch.
    pub busy: &'a dyn Fn() -> bool,
    /// The PC's clock, unix seconds.
    pub now: i64,
}

#[derive(Debug, Default, PartialEq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Report {
    pub updated: Vec<Switched>,
    pub waiting: Vec<Waiting>,
}

/// One pass: updates what the player set to Automatic and every rule allows. `statuses`: the check's answers
/// (`CheckReport::mods`). Run it as a task that can be canceled: Play must not wait for it.
pub fn run(ctx: &apply::Ctx, statuses: &[ModUpdateStatus], pass: &Pass, progress: &mut dyn Progress) -> Report {
    run_with(&Live(ctx), ctx.dirs, statuses, pass, progress)
}

/// [`run`] over other hands.
pub fn run_with(updates: &dyn Updates, dirs: &DataDirs, statuses: &[ModUpdateStatus], pass: &Pass, progress: &mut dyn Progress) -> Report {
    let mut report = Report::default();
    if let Err(e) = one_pass(updates, dirs, statuses, pass, progress, &mut report) {
        crate::logs::launcher_note("updates", &format!("automatic updates stopped: {}", e.message));
    }
    report
}

struct Judge<'a> {
    dirs: &'a DataDirs,
    statuses: &'a [ModUpdateStatus],
    pass: &'a Pass<'a>,
    plan: &'a Plan,
    choices: Choices,
    receipts: ReceiptFile,
}

impl Judge<'_> {
    fn chosen(&self, kind: ModKind, id: &str) -> bool {
        self.choices.of(kind, id) == Choice::Automatic
    }

    /// What the player chose, as it is now: a download takes a while.
    fn look_again(&mut self) {
        self.choices = choice::load(self.dirs).choices;
    }

    fn facts(&self, m: &PlanMod) -> Facts {
        let status = self.statuses.iter().find(|s| s.library_ref.kind == m.kind && s.library_ref.id == m.id);
        let new = status.and_then(checked_source);
        let old = came_from(self.dirs, &self.receipts, &m.from);
        #[allow(unused_mut)] // only the site's facts change them
        let mut facts = Facts {
            scope: Scope::Profile { server_bound: self.plan.server_bound
                || crate::profile::get(self.dirs, self.pass.profile).is_ok_and(|p| p.server.is_some()) },
            switched_on: self.choices.automatic,
            choice: self.choices.of(m.kind, &m.id),
            pack_brings: false, // the plan puts such a mod in `blocked`
            pack_copy: matches!(m.source, apply::Source::Crucible { .. }) || new.as_ref().is_some_and(|s| s.provider == Provider::Crucible),
            from_nexus: matches!(m.source, apply::Source::Nexus { .. }) || new.as_ref().is_some_and(|s| s.provider == Provider::Nexus),
            game_open: self.plan.running.is_some(),
            busy: (self.pass.busy)(),
            checked_at: status.filter(|s| !s.stale).and_then(|s| s.checked_at.as_deref()).and_then(parse_rfc3339),
            new_upload: status.is_some_and(|s| s.state == UpdateState::NewUpload),
            beta: false,
            fit: m.fit,
            source: same(old.as_ref(), new.as_ref()),
            owner: same(old.as_ref().map(owner_of), new.as_ref().map(owner_of)),
            shared_with_server: m.shared_with_server,
            shared_too: self.choices.shared_too,
            data_too_big: m.data_too_big,
            keeps_none: self.plan.keeps_none,
            now: self.pass.now,
            group_waits: false,
            download: None,
        };
        #[cfg(feature = "catalog")]
        of_site(&mut facts, m);
        facts
    }

    /// The facts once the download is there.
    fn downloaded(&self, m: &PlanMod, to: &LibraryRef, brings_another: bool) -> Facts {
        let mut f = self.facts(m);
        f.from_nexus |= came_from(self.dirs, &self.receipts, to).is_some_and(|s| s.provider == Provider::Nexus);
        f.shared_with_server |= apply::shared_with_server(self.dirs, to);
        f.download = Some(Download { brings_another, author: same(authors(self.dirs, &m.from), authors(self.dirs, to)) });
        f
    }

    /// Every rule for a downloaded group, whose mods may be of several planned ones by now.
    fn judge(&self, ready: &Ready) -> Vec<(&PlanMod, Vec<Rule>)> {
        let planned: Vec<_> = ready.mods.iter()
            .filter_map(|r| self.plan.groups.iter().flat_map(|g| &g.mods).find(|m| m.kind == r.kind && m.id == r.id).map(|m| (m, r))).collect();
        let brings_another = planned.len() < ready.mods.len() || planned.iter().any(|(_, r)| r.switch_on) || !ready.leaving.is_empty();
        planned.into_iter().map(|(m, r)| (m, waits_for(&self.downloaded(m, &r.to, brings_another)))).collect()
    }

    fn wait(&self, m: &PlanMod, rules: Vec<Rule>, with: Option<String>) -> Waiting {
        Waiting {
            profile: self.pass.profile.to_string(),
            kind: m.kind,
            id: m.id.clone(),
            name: m.name.clone(),
            version: Some(m.version.clone()),
            rules,
            blocked: None,
            with,
        }
    }

    /// A group that only takes mods out (an optional file the new version no longer has) waits for the player, as one does
    /// that takes them out with an update.
    fn only_leaves(&self, g: &Group, report: &mut Report) -> bool {
        report.waiting.extend(g.leaves.iter().filter(|l| g.mods.is_empty() && self.chosen(l.kind, &l.id)).map(|l| Waiting {
            profile: self.pass.profile.to_string(), kind: l.kind, id: l.id.clone(), name: l.name.clone(), version: None,
            rules: vec![Rule::BringsAnother], blocked: None, with: None,
        }));
        g.mods.is_empty()
    }

    /// The group's mods the player set to Automatic wait, when any mod of it has a rule against it. -> whether.
    fn hold(&self, judged: &[(&PlanMod, Vec<Rule>)], report: &mut Report) -> bool {
        let Some(blocker) = judged.iter().find(|(_, rules)| !rules.is_empty()).map(|(m, _)| m.name.clone()) else { return false };
        for (m, rules) in judged.iter().filter(|(m, _)| self.chosen(m.kind, &m.id)) {
            report.waiting.push(if rules.is_empty() {
                self.wait(m, vec![Rule::GroupWaits], Some(blocker.clone()))
            } else {
                self.wait(m, rules.clone(), None)
            });
        }
        true
    }
}

/// A mod of the group that comes along only because another one needs it, and that the plan does not update by itself (the
/// player went back from that version, say): it is not updated for the other one either.
pub(crate) fn kept_back<'p>(plan: &'p Plan, group: &'p Group) -> Option<&'p PlanMod> {
    group.mods.iter().find(|m| plan.blocked.iter().any(|b| b.kind == m.kind && b.id == m.id && b.why != Why::NotNewer))
}

/// The statuses a pass plans, `chosen` being the mods set to Automatic: each of those with a newer version or with one the
/// Library already has (a pass that was interrupted after its download), and the newer versions that go with one of
/// them, so the plan sees what belongs together. Planning asks a mod's source about it, so the others are left out, and
/// so is Nexus Mods, from where nothing installs itself (the mod's row says that without a pass).
pub(crate) fn asked(dirs: &DataDirs, statuses: &[ModUpdateStatus], chosen: impl Fn(&ModUpdateStatus) -> bool) -> Vec<Wanted> {
    statuses.iter()
        .filter(|s| s.source.as_ref().is_none_or(|x| x.provider != Provider::Nexus))
        .filter(|s| match s.state {
            UpdateState::Available | UpdateState::NewUpload => chosen(s) || goes_with(dirs, s, statuses.iter().filter(|c| chosen(c))),
            UpdateState::Current => chosen(s),
            _ => false,
        })
        .map(|s| Wanted { status: s.clone(), confirmed: false })
        .collect()
}

/// `s` needs one of `chosen`, or one of them needs it. A version of the site's that needs a chosen mod newer would keep that
/// one from updating itself, as one group with it: it counts only when the copy that is here does not work with the new one.
fn goes_with<'a>(dirs: &DataDirs, s: &ModUpdateStatus, mut chosen: impl Iterator<Item = &'a ModUpdateStatus>) -> bool {
    let needs = |a: &LibraryRef, b: &LibraryRef| {
        apply::needs(dirs, a).into_iter().find(|(id, _)| a.kind == b.kind && *id == b.id).map(|(_, range)| range)
    };
    let of_site = s.source.as_ref().is_some_and(|x| x.provider == Provider::Catalog);
    chosen.any(|c| needs(&c.library_ref, &s.library_ref).is_some() || needs(&s.library_ref, &c.library_ref)
        .is_some_and(|range| !of_site || !c.candidate_version.as_deref().is_some_and(|new| apply::satisfies(new, &range))))
}

fn one_pass(updates: &dyn Updates, dirs: &DataDirs, statuses: &[ModUpdateStatus], pass: &Pass, progress: &mut dyn Progress,
            report: &mut Report) -> Result<()> {
    let choices = choice::load(dirs).choices;
    let chosen = |s: &ModUpdateStatus| choices.of(s.library_ref.kind, &s.library_ref.id) == Choice::Automatic;
    if !choices.automatic {
        return keep_waiting(dirs, pass.profile, &[]);
    }
    let wanted = asked(dirs, statuses, chosen);
    if !wanted.iter().any(|w| chosen(&w.status)) {
        return keep_waiting(dirs, pass.profile, &[]);
    }
    if (pass.busy)() {
        return Ok(());
    }
    let plan = updates.plan(pass.profile, &wanted, progress)?;
    let mut judge = Judge {
        dirs,
        statuses,
        pass,
        plan: &plan,
        receipts: receipt::load(dirs)?,
        choices: choices.clone(),
    };

    for b in plan.blocked.iter().filter(|b| b.why != Why::NotNewer && judge.chosen(b.kind, &b.id)) {
        report.waiting.push(Waiting {
            profile: pass.profile.to_string(),
            kind: b.kind,
            id: b.id.clone(),
            name: b.name.clone(),
            version: b.version.clone(),
            rules: (b.why == Why::Pinned).then_some(Rule::PackBrings).into_iter().collect(),
            blocked: Some(b.why),
            with: None,
        });
    }
    let mut eligible = Vec::new();
    for g in &plan.groups {
        if judge.only_leaves(g, report) {
            continue;
        }
        if let Some(kept) = kept_back(&plan, g) {
            // (why it stays is said above)
            report.waiting.extend(g.mods.iter().filter(|m| !std::ptr::eq(*m, kept) && judge.chosen(m.kind, &m.id))
                .map(|m| judge.wait(m, vec![Rule::GroupWaits], Some(kept.name.clone()))));
            continue;
        }
        let mut judged: Vec<_> = g.mods.iter().map(|m| (m, waits_for(&judge.facts(m)))).collect();
        // the plan says already that mods come or go with it: nothing is downloaded to find that out
        if !g.brings.is_empty() || !g.leaves.is_empty() {
            judged.iter_mut().filter(|(_, rules)| !rules.contains(&Rule::BringsAnother)).for_each(|(_, rules)| rules.push(Rule::BringsAnother));
        }
        // a group no rule is against is one the player chose as a whole (Rule::NotChosen)
        if !judge.hold(&judged, report) {
            eligible.push(g.id.clone());
        }
    }
    if eligible.is_empty() || progress.canceled() {
        return keep_waiting(dirs, pass.profile, &report.waiting);
    }

    let fetched = updates.fetch(&plan, &eligible, progress)?;
    for failed in &fetched.failed {
        let asks = failed.error.detail.as_ref().and_then(|d| match d["reason"].as_str()? {
            "authors" => Some(Rule::OtherAuthor),
            // it changed hands between the plan and the download
            "new-owner" => Some(Rule::OtherOwner),
            _ => None,
        });
        if let Some((g, rule)) = plan.groups.iter().find(|g| g.id == failed.group).zip(asks) {
            report.waiting.extend(g.mods.iter().filter(|m| judge.chosen(m.kind, &m.id)).map(|m| judge.wait(m, vec![rule], None)));
        } else {
            crate::logs::launcher_note("updates", &format!("automatic update of {}: {}", failed.names.join(", "), failed.error.message));
        }
    }
    judge.receipts = receipt::load(dirs)?;
    for ready in &fetched.ready {
        judge.look_again();
        let judged = judge.judge(ready);
        if judged.is_empty() || judge.hold(&judged, report) {
            continue;
        }
        if progress.canceled() {
            break;
        }
        match updates.switch(ready)? {
            // 0: the profile had it already
            Outcome::Updated(s) if s.history == 0 => {}
            Outcome::Updated(s) => {
                update_state(dirs, |state| state.untold.push(s.history))?;
                report.updated.push(s);
            }
            // the game started in between
            Outcome::Waiting(_) => report.waiting.extend(judged.iter().map(|(m, _)| judge.wait(m, vec![Rule::GameOpen], None))),
            Outcome::Failed(f) => {
                crate::logs::launcher_note("updates", &format!("automatic update of {}: {}", f.names.join(", "), f.error.message));
            }
        }
    }
    keep_waiting(dirs, pass.profile, &report.waiting)
}

fn keep_waiting(dirs: &DataDirs, profile: &str, waiting: &[Waiting]) -> Result<()> {
    // nothing kept and nothing to keep: no file is written
    if waiting.is_empty() && self::waiting(dirs, profile).is_empty() {
        return Ok(());
    }
    update_state(dirs, |s| {
        s.waiting.retain(|w| w.profile != profile);
        s.waiting.extend_from_slice(waiting);
    })
}

#[cfg(test)]
#[path = "auto_tests.rs"]
mod tests;
