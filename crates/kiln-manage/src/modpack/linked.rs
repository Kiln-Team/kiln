//! Mods a pack links to instead of carrying their files ([`PackMod::source`]). An install takes each of them from the
//! Library, and only when the Library has exactly that one (kind, id, version, hash). A build that knows where else to
//! get one gives a [`LinkedSource`] for the length of one piece of work ([`with_linked`]); without one, what the Library
//! lacks is what the player adds by hand.
//!
//! The order is always the same: [`bring`] looks at every mod the install uses before it downloads one, then downloads
//! only what the Library lacks, and only then does the caller write anything. Right before the profile or the server
//! changes, [`check_again`] asks once more.

use super::pack::{Dep, MAX_EXPANDED, ModSource, PackIndex, PackMod, library_has_mod};
use crate::library::LibraryRef;
use crate::manifest::ModKind;
use crate::paths::DataDirs;
use crate::task::Progress;
use crate::{Error, ErrorCode, Result};
use serde::{Deserialize, Serialize};
use std::cell::RefCell;
use std::collections::BTreeSet;
use std::rc::Rc;

/// The pack's own files and the files it links to (each once) are at most this together, as if it carried them.
pub const MAX_TOGETHER: u64 = crate::mod_size::PACK;

/// One linked mod as an install uses it.
#[derive(Debug, Clone, Copy)]
pub struct Need<'a> {
    pub m: &'a PackMod,
    /// The profile (or server) has this very copy already: what is said of a version that is in applies to it, not what
    /// is said of one that goes in new.
    pub had: bool,
}

/// Where linked mods come from. `pack` is the pack's name, for messages.
pub trait LinkedSource {
    /// Looks all of them up; nothing is downloaded. -> each that can't be had, by kind and id, with why as a word
    /// ([`plain`]). An error: nothing could be found out, so nothing is installed. `canceled` is asked between two
    /// look-ups (`ErrorCode::Canceled` then).
    fn look(&self, pack: &str, needs: &[Need], canceled: &dyn Fn() -> bool) -> Result<Vec<(ModKind, String, String)>>;
    /// Of linked mods the Library already has: those the site takes back from a new install, by kind and id, with why
    /// as a word. By the last list that passed; nothing is known without one.
    fn taken_back(&self, _needs: &[Need]) -> Vec<(ModKind, String, String)> {
        Vec::new()
    }
    /// Puts them all into the Library, each checked against what the pack says of it (after [`LinkedSource::look`] found
    /// all of them). Nothing of a file that is not as said stays. What the files hold unpacks to at most `room` bytes
    /// together, else nothing that came stays ([`unpacks_to_too_much`]).
    fn fetch(&self, dirs: &DataDirs, pack: &str, needs: &[Need], room: u64, progress: &mut dyn Progress) -> Result<()>;
    /// Asked right before the profile or the server changes, of the linked mods that go into it: an error keeps them
    /// all out.
    fn check_again(&self, pack: &str, needs: &[Need]) -> Result<()>;
    /// These went in.
    fn installed(&self, mods: &[&PackMod]);
    /// Before these Library entries go on a server: an error keeps one out that was taken down since it came from a
    /// pack's link.
    fn check_entries(&self, refs: &[LibraryRef]) -> Result<()>;
    /// Pack Studio: whether a new pack may link to mods at all. An error: it couldn't be asked.
    fn may_link(&self) -> Result<bool> {
        Ok(false)
    }
    /// Pack Studio: for each of these Library copies, the version it is where it came from, when a new pack may link to
    /// it. An error: it couldn't be found out, so nothing is changed.
    fn find(&self, refs: &[LibraryRef]) -> Result<Vec<Option<ModSource>>> {
        Ok(vec![None; refs.len()])
    }
    /// Pack Studio: which of these copies are of a mod whose author asks modpacks to leave it out, one answer per copy
    /// (false: nobody said so).
    fn left_out(&self, refs: &[LibraryRef]) -> Result<Vec<bool>> {
        Ok(vec![false; refs.len()])
    }
    /// Their pages and makers, for a window: nothing is decided by it, and what can't be read is left out.
    fn about(&self, _needs: &[Need]) -> Vec<LinkedPage> {
        Vec::new()
    }
}

thread_local! {
    static SOURCE: RefCell<Option<Rc<dyn LinkedSource>>> = const { RefCell::new(None) };
}

/// Runs `f` (one piece of work on this thread) with `source`; what was there before is back afterwards.
pub fn with_linked<T>(source: Option<Rc<dyn LinkedSource>>, f: impl FnOnce() -> T) -> T {
    struct Reset(Option<Option<Rc<dyn LinkedSource>>>);
    impl Drop for Reset {
        fn drop(&mut self) {
            if let Some(before) = self.0.take() {
                SOURCE.with(|x| *x.borrow_mut() = before);
            }
        }
    }
    let _reset = Reset(Some(SOURCE.with(|x| std::mem::replace(&mut *x.borrow_mut(), source))));
    f()
}

pub(crate) fn current() -> Option<Rc<dyn LinkedSource>> {
    SOURCE.with(|x| x.borrow().clone())
}

/// A linked mod that can't be had, as the player is told.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct CantHave {
    pub kind: ModKind,
    pub id: String,
    pub name: String,
    pub version: String,
    /// Why, as a word ([`plain`]), when a source was asked; empty without one.
    #[serde(default)]
    pub why: String,
    /// The pack marks it optional: the player may go on without it.
    pub optional: bool,
    /// Other versions of it the Library has.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub have: Vec<String>,
    /// The Library has this very version number, with other contents.
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub same: bool,
}

impl CantHave {
    /// Of a pack's entry, for a source that says why itself.
    pub fn of(m: &PackMod, why: &str) -> CantHave {
        CantHave { kind: m.kind, id: m.id.clone(), name: name_of(m), version: said(&m.version), why: why.to_string(),
            optional: m.dep == Dep::Optional, have: Vec::new(), same: false }
    }
}

/// Why something that waited did not go in: the engine's sentence, and the parts a window says in its own words.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Held {
    pub message: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub detail: Option<serde_json::Value>,
}

/// A linked mod's page and who makes it, for a window.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct LinkedPage {
    pub kind: ModKind,
    pub id: String,
    pub maker: Option<String>,
    pub page: String,
}

/// A source's word for why a mod can't be had, as a part of an English sentence (the launcher has its own words for
/// each).
#[cfg(feature = "catalog")]
pub fn plain(why: &str) -> &str {
    match why {
        "taken-down" => "it was taken down",
        "harmful" => "it may be harmful",
        "withdrawn" => "its author withdrew it",
        "on-hold" => "it is on hold",
        "gone" => "it isn't there any more",
        "other-file" => "its file isn't the one the pack names",
        other => other,
    }
}

/// A build without the site has no source that gives such a word, and carries none of its sentences.
#[cfg(not(feature = "catalog"))]
pub fn plain(why: &str) -> &str {
    why
}

/// What a pack or a page says, for a message or a window: one line, not too long, without marks that change the words
/// around it. Whoever made the pack chose it.
pub(crate) fn said(text: &str) -> String {
    crate::util::one_line(text, 80)
}

pub(crate) fn name_of(m: &PackMod) -> String {
    m.name.as_deref().map(said).filter(|n| !n.is_empty()).unwrap_or_else(|| said(&m.id))
}

/// The versions of this mod the Library has beside the wanted one.
fn others_in_library(dirs: &DataDirs, m: &PackMod) -> Vec<String> {
    let mut out: Vec<String> = crate::library::list(dirs, Some(m.kind)).unwrap_or_default().into_iter()
        .filter(|e| e.id == m.id)
        .flat_map(|e| e.versions.into_iter().map(|v| v.version))
        .filter(|v| v != &m.version)
        .collect();
    out.sort();
    out.dedup();
    out
}

/// Whether the Library has this version number of the mod with other contents than the pack's.
fn same_number_in_library(dirs: &DataDirs, m: &PackMod) -> bool {
    !library_has_mod(dirs, m)
        && crate::library::list(dirs, Some(m.kind)).unwrap_or_default().into_iter()
            .filter(|e| e.id == m.id)
            .any(|e| e.versions.iter().any(|v| v.version == m.version))
}

fn cant(dirs: &DataDirs, m: &PackMod, why: String) -> CantHave {
    CantHave { kind: m.kind, id: m.id.clone(), name: name_of(m), version: said(&m.version), why, optional: m.dep == Dep::Optional,
        have: others_in_library(dirs, m), same: same_number_in_library(dirs, m) }
}

/// The names and versions, for one sentence: "Lamps 1.9.0 (your Library has 1.8.0), Bear 2.0.0".
fn listed(mods: &[CantHave]) -> String {
    mods.iter()
        .map(|m| {
            let mut s = format!("{} {}", m.name, m.version);
            if m.same {
                s.push_str(&format!(" (your Library has a {} with other contents)", m.version));
            } else if !m.have.is_empty() {
                s.push_str(&format!(" (your Library has {})", m.have.join(", ")));
            }
            if !m.why.is_empty() {
                s.push_str(&format!(": {}", plain(&m.why)));
            }
            s
        })
        .collect::<Vec<_>>()
        .join(", ")
}

fn detail(reason: &str, mods: &[CantHave]) -> serde_json::Value {
    serde_json::json!({ "reason": reason, "mods": mods, "optionalOnly": mods.iter().all(|m| m.optional) })
}

/// Why an optional one stays off a server, as a sentence of its own.
pub(crate) fn why_not_here(m: &CantHave) -> String {
    match plain(&m.why) {
        "" => "The pack doesn't carry it, and your Library doesn't have this version.".to_string(),
        why => format!("It can't be had: {why}."),
    }
}

/// The Library lacks these and nothing here can get them.
fn not_carried(mods: Vec<CantHave>) -> Error {
    let n = mods.len();
    let them = if n == 1 { "it" } else { "them" };
    Error::new(ErrorCode::NotFound, format!("This pack doesn't carry {n} of its mods: {}. Add {them} to your Library, then install it again.", listed(&mods)))
        .with_detail(detail("linked-missing", &mods))
}

/// These can't be had at all, so nothing is installed.
fn unavailable(pack: &str, mods: Vec<CantHave>) -> Error {
    Error::new(ErrorCode::Refused, format!("{} needs mods that can't be had: {}. Nothing was changed.", said(pack), listed(&mods)))
        .with_detail(detail("linked-unavailable", &mods))
}

/// Those of `needs` the Library lacks, each mod once.
pub fn lacking<'a>(dirs: &DataDirs, needs: &[Need<'a>]) -> Vec<Need<'a>> {
    let mut seen = BTreeSet::new();
    needs.iter().filter(|n| n.m.source.is_some() && seen.insert((n.m.kind, n.m.id.clone())) && !library_has_mod(dirs, n.m)).copied().collect()
}

/// What an install, update or repair downloaded for linked mods: the files of those of `ix` among `imported`.
pub fn bytes_of(ix: &PackIndex, imported: &[LibraryRef]) -> u64 {
    bytes(ix.mods.iter().filter(|m| imported.contains(&m.library_ref())))
}

/// What the files of these mods weigh, each version once.
pub fn bytes<'a>(mods: impl Iterator<Item = &'a PackMod>) -> u64 {
    let mut seen = BTreeSet::new();
    mods.filter_map(|m| m.source.as_ref()).filter(|s| seen.insert(s.version.clone())).map(|s| s.size).fold(0u64, u64::saturating_add)
}

/// The pack's own files, by what its index says of them (0 for a pack built here, which names none).
fn carried_bytes(ix: &PackIndex) -> u64 {
    ix.mods.iter().filter_map(|m| m.file.as_ref()).chain(ix.layer.iter().filter_map(|l| l.file.as_ref())).map(|f| f.size).fold(0u64, u64::saturating_add)
}

/// Gets the linked mods of `needs` that the Library lacks into it, all of them or (an error) none that a profile would
/// see: every one is looked up before the first download, and one that can't be had stops everything, all of them named
/// at once. Nothing missing: nothing is asked of anybody (so it works offline).
pub(crate) fn bring(dirs: &DataDirs, ix: &PackIndex, needs: &[Need], progress: &mut dyn Progress) -> Result<Vec<LibraryRef>> {
    if progress.canceled() { return Err(Error::new(ErrorCode::Canceled, "Canceled.")); }
    let missing = lacking(dirs, needs);
    if missing.is_empty() {
        return Ok(Vec::new());
    }
    get(dirs, ix, needs, &missing, progress).map_err(tagged)?;
    Ok(missing.iter().map(|n| n.m.library_ref()).collect())
}

/// Whether an install stopped because of a linked mod (not the pack's own files, the disk or the player).
pub fn is_about(e: &Error) -> bool {
    e.detail.as_ref().and_then(|d| d.get("reason")).and_then(|r| r.as_str()).is_some_and(|r| r.starts_with("linked-"))
}

/// The mods of an error that stopped only because of optional ones: without them it can go on. Empty: it can't.
pub fn only_optional(e: &Error) -> Vec<CantHave> {
    let d = e.detail.as_ref().filter(|d| is_about(e) && d.get("optionalOnly").and_then(|v| v.as_bool()) == Some(true));
    d.and_then(|d| d.get("mods")).and_then(|m| serde_json::from_value(m.clone()).ok()).unwrap_or_default()
}

/// An error of getting or checking a linked mod, marked as one ([`is_about`]).
fn tagged(e: Error) -> Error {
    if is_about(&e) || matches!(e.code, ErrorCode::Canceled | ErrorCode::Io) {
        return e;
    }
    e.with_detail(serde_json::json!({ "reason": "linked-failed" }))
}

/// [`bring`] of what the Library lacks.
fn get(dirs: &DataDirs, ix: &PackIndex, needs: &[Need], missing: &[Need], progress: &mut dyn Progress) -> Result<()> {
    if carried_bytes(ix).saturating_add(bytes(needs.iter().map(|n| n.m))) > MAX_TOGETHER {
        return Err(Error::new(ErrorCode::Refused, format!("This pack and the mods it links to are larger than Kiln allows ({} GiB).", MAX_TOGETHER >> 30)));
    }
    let Some(source) = current() else { return Err(not_carried(missing.iter().map(|n| cant(dirs, n.m, String::new())).collect())) };
    let gone = source.look(&ix.name, missing, &|| progress.canceled())?;
    if !gone.is_empty() {
        let mods = gone.into_iter()
            .filter_map(|(kind, id, why)| missing.iter().find(|n| n.m.kind == kind && n.m.id == id).map(|n| cant(dirs, n.m, why)))
            .collect();
        return Err(unavailable(&ix.name, mods));
    }
    // what of them the Library has already counts too, so a second try is measured as the first
    let mut seen = BTreeSet::new();
    let have = needs.iter().filter(|n| n.m.source.is_some() && !missing.iter().any(|x| x.m.kind == n.m.kind && x.m.id == n.m.id))
        .map(|n| n.m.library_ref()).filter(|r| seen.insert((r.kind, r.id.clone())))
        .map(|r| unpacked(dirs, &r)).fold(0u64, u64::saturating_add);
    let Some(room) = MAX_EXPANDED.checked_sub(have).filter(|r| *r > 0) else { return Err(unpacks_to_too_much()) };
    progress.stage("download");
    source.fetch(dirs, &ix.name, missing, room, progress)?;
    if let Some(n) = missing.iter().find(|n| !library_has_mod(dirs, n.m)) {
        return Err(Error::new(ErrorCode::Refused, format!("{}: the file of {} {} doesn't hold what the pack names. Nothing was installed.",
            said(&ix.name), name_of(n.m), said(&n.m.version))));
    }
    Ok(())
}

/// What the linked mods unpack to, together, is more than a pack may unpack to.
pub(crate) fn unpacks_to_too_much() -> Error {
    Error::new(ErrorCode::Refused, format!("The mods this pack links to unpack to more than Kiln allows ({} GiB). Nothing was installed.", MAX_EXPANDED >> 30))
}

/// What a Library entry takes on the disk (0 for one that isn't there).
pub(crate) fn unpacked(dirs: &DataDirs, r: &LibraryRef) -> u64 {
    crate::library::path_of(dirs, r).map(|at| size_of(&at)).unwrap_or(0)
}

fn size_of(at: &std::path::Path) -> u64 {
    match std::fs::symlink_metadata(at) {
        Ok(m) if m.is_dir() => std::fs::read_dir(at).map(|d| d.flatten().map(|e| size_of(&e.path())).sum()).unwrap_or(0),
        Ok(m) => m.len(),
        Err(_) => 0,
    }
}

/// Right before the profile or the server changes: the linked mods that go into it are asked about once more.
pub(crate) fn check_again(pack: &str, needs: &[Need]) -> Result<()> {
    let linked: Vec<Need> = needs.iter().filter(|n| n.m.source.is_some()).copied().collect();
    match current() {
        Some(source) if !linked.is_empty() => source.check_again(pack, &linked).map_err(tagged),
        _ => Ok(()),
    }
}

/// Before these Library entries go on a server ([`LinkedSource::check_entries`]). Without a source nothing is known
/// against one: every way onto a server runs inside [`with_linked`] where there is one.
pub fn check_entries(refs: &[LibraryRef]) -> Result<()> {
    match current() {
        Some(source) => source.check_entries(refs).map_err(tagged),
        None => Ok(()),
    }
}

/// These went in (the linked ones of them).
pub(crate) fn installed<'a>(mods: impl Iterator<Item = &'a PackMod>) {
    let linked: Vec<&PackMod> = mods.filter(|m| m.source.is_some()).collect();
    if let Some(source) = current()
        && !linked.is_empty()
    {
        source.installed(&linked);
    }
}

/// What the window says of a pack's linked mods before anything is installed.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Survey {
    /// How many of the pack's mods are linked (those this side uses).
    pub count: usize,
    /// What has to be downloaded for them with the switches as they stand: each version the Library lacks and that
    /// can be had, once.
    pub download: u64,
    /// The linked mods the Library lacks.
    pub missing: usize,
    /// Those of them that can't be had, with why; without a source, all of them.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub cant: Vec<CantHave>,
    /// Nothing could be found out about the missing ones: "offline", "update-kiln" or "unchecked".
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub problem: Option<String>,
    /// Whether this build can get linked mods at all.
    pub fetches: bool,
    /// Where each of them is shown, when a source was there to say.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub pages: Vec<LinkedPage>,
}

/// [`Survey`] of the linked mods among `mods` (those this side uses; `on`: the ones switched on, whose files
/// `download` counts; `had`: the ones the profile has already, at that very copy); None when the pack links none.
/// Downloads nothing.
pub fn survey<'a>(dirs: &DataDirs, pack: &str, mods: impl Iterator<Item = &'a PackMod>, on: &dyn Fn(&PackMod) -> bool,
    had: &dyn Fn(&PackMod) -> bool) -> Option<Survey> {
    let needs: Vec<Need> = mods.filter(|m| m.source.is_some()).map(|m| Need { m, had: had(m) }).collect();
    if needs.is_empty() {
        return None;
    }
    let missing = lacking(dirs, &needs);
    let mut s = Survey { count: needs.len(), missing: missing.len(), ..Default::default() };
    let source = current();
    s.fetches = source.is_some();
    match source {
        None => s.cant = missing.iter().map(|n| cant(dirs, n.m, String::new())).collect(),
        Some(source) => {
            if !missing.is_empty() {
                match source.look(pack, &missing, &|| false) {
                    Ok(gone) => {
                        s.cant = gone.into_iter()
                            .filter_map(|(kind, id, why)| missing.iter().find(|n| n.m.kind == kind && n.m.id == id).map(|n| cant(dirs, n.m, why)))
                            .collect();
                    }
                    Err(e) => {
                        s.problem = Some(e.detail.as_ref().and_then(|d| d.get("why")).and_then(|w| w.as_str()).unwrap_or("unchecked").to_string());
                    }
                }
            }
            // (asked after the look, which may know the makers already; not asked when nothing could be read)
            if s.problem.is_none() {
                s.pages = source.about(&needs);
            }
            // a copy the Library has already, which the install would refuse all the same
            let there: Vec<Need> = needs.iter().filter(|n| !missing.iter().any(|x| x.m.kind == n.m.kind && x.m.id == n.m.id)).copied().collect();
            if !there.is_empty() {
                s.cant.extend(source.taken_back(&there).into_iter()
                    .filter_map(|(kind, id, why)| there.iter().find(|n| n.m.kind == kind && n.m.id == id).map(|n| cant(dirs, n.m, why))));
            }
        }
    }
    let got: Vec<&PackMod> = missing.iter().map(|n| n.m).filter(|m| on(m) && !s.cant.iter().any(|c| c.kind == m.kind && c.id == m.id)).collect();
    s.download = bytes(got.into_iter());
    Some(s)
}
