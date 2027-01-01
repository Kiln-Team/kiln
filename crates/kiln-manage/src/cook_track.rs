// SPDX-License-Identifier: MIT
//! How far preparing the mods is, for the screens that show a start (the start screen, the task list, the server's
//! Overview): what is done before the first mod (reading and checking the mods' files, the tools), and for each mod that
//! is being prepared how far it is, from the lines its tools print (`modelcook: model 3 of 14`). A number here never
//! goes back and errs to be behind: a mod counts as far as what its recipes say there is to make, never further.

use crate::cook::{CookJob, CookReason};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};

/// What a start is busy with before and while its mods are prepared.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub enum Doing {
    /// Waiting for another work of the launcher (another cook, the game's lock).
    Waiting,
    /// Writing the game's mod list again, when it changed since its activation.
    List,
    /// Reading and checking the mods' files: `checked` of `checks`.
    #[default]
    Checking,
    /// Getting the tools that prepare mods ready.
    Tools,
    /// Mods are being prepared.
    Preparing,
    /// Updates that waited for the game go in before preparing (Play's first step).
    Updating,
}

/// What a tool's counter counts.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub enum Unit {
    Model,
    Clip,
}

/// How far a tool says it is (`model 3 of 14`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Count {
    pub unit: Unit,
    pub n: u32,
    pub of: u32,
}

/// A mod being prepared.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct CookingMod {
    pub name: String,
    /// What `n` of `of` counts; none: the tool has said no number (yet).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub unit: Option<Unit>,
    pub n: u32,
    pub of: u32,
    /// When it began, ms after the start began.
    pub ms: u64,
}

/// What the start says about preparing mods while its `cook` step runs.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct CookNow {
    pub doing: Doing,
    /// Mods whose files were checked, of `checks` ([`Doing::Checking`]).
    pub checked: u32,
    pub checks: u32,
    pub done: u32,
    pub total: u32,
    pub failed: u32,
    /// The mods being prepared, in the order they began.
    pub mods: Vec<CookingMod>,
    /// Some mod is prepared for the first time (or again from nothing after a change, not a retry): it takes long.
    pub first_time: bool,
}

/// `modelcook: model 3 of 14`, `modelcook: region hair: model 1 of 2`, `animcook: clip 120 of 449`: the counter's name,
/// what it counts, `n` and `of`.
pub fn counted(line: &str) -> Option<(&str, Unit, u32, u32)> {
    let line = line.trim_end();
    let (rest, of) = line.rsplit_once(" of ")?;
    let (rest, n) = rest.rsplit_once(' ')?;
    let (name, unit) = match rest.rsplit_once(' ')? {
        (name, "model") => (name, Unit::Model),
        (name, "clip") => (name, Unit::Clip),
        _ => return None,
    };
    let number = |s: &str| (!s.is_empty() && s.bytes().all(|b| b.is_ascii_digit())).then(|| s.parse::<u32>().ok()).flatten();
    let (n, of) = (number(n)?, number(of)?);
    (name.ends_with(':') && n >= 1 && n <= of).then_some((name, unit, n, of))
}

/// The work a mod's recipes and looks hold, in the units the tools count (a model, a clip): what its counters are
/// measured against. Reading only: a file that cannot be read counts nothing.
fn expected_items(folder: &Path) -> u64 {
    let read = |p: &Path| -> Option<serde_json::Value> {
        if std::fs::metadata(p).ok()?.len() > 4 * 1024 * 1024 {
            return None;
        }
        let bytes = crate::quick::read_in_memory(p).ok()?;
        crate::jsonc::parse(std::str::from_utf8(&bytes).ok()?.trim_start_matches('\u{feff}')).ok()
    };
    let mut items = 0u64;
    for recipe in crate::cook::recipes(folder) {
        let Some(doc) = read(&recipe) else { continue };
        for step in doc["steps"].as_array().into_iter().flatten() {
            items = items.saturating_add(match step["op"].as_str() {
                Some("model" | "worn") => 1,
                // (a region patches every model of its slot, which only the game says: a high guess keeps the bar behind)
                Some("region") => 16,
                Some("clips") => step["clips"].as_object().map_or(0, |c| c.len() as u64),
                _ => 0,
            });
        }
    }
    // the looks of the blocks are made only when no model recipe of the mod's own does them (cook::cook_steps)
    let own = read(&folder.join("assets/cook.json")).is_some_and(|d| d["tool"].as_str().unwrap_or("modelcook") == "modelcook");
    if !own {
        for entry in std::fs::read_dir(folder.join("blocks")).into_iter().flatten().flatten().take(2_000) {
            let path = entry.path();
            if path.extension().is_some_and(|x| x == "json") && let Some(doc) = read(&path) {
                let looks = doc.as_object().into_iter().flatten().filter_map(|(_, section)| section.as_object()).flatten()
                    .filter(|(_, block)| block.get("look").is_some_and(serde_json::Value::is_object)).count();
                items = items.saturating_add(looks as u64);
            }
        }
    }
    items
}

/// One mod's progress.
#[derive(Debug, Clone, Default, PartialEq)]
struct Tracker {
    folder: PathBuf,
    /// [`expected_items`], read at the first line (a package is unpacked by then).
    expected: Option<u64>,
    /// Items of the counters before the running one.
    finished: u64,
    counter: Option<(String, u32, u32)>,
    fraction: f64,
    /// The last recipe or counter line: told again (a Play that joins), it changes nothing.
    last: String,
}

impl Tracker {
    /// -> the counter, when the line is one.
    fn line(&mut self, line: &str) -> Option<(Unit, u32, u32)> {
        let said = counted(line);
        let recipe = line.starts_with("kiln: cooking ");
        if said.is_none() && !recipe {
            return None;
        }
        if self.last == line {
            return said.map(|(_, unit, n, of)| (unit, n, of));
        }
        self.last = line.to_owned();
        let expected = *self.expected.get_or_insert_with(|| expected_items(&self.folder));
        // another counter: the one before it ran to its end
        if let Some((name, n, of)) = &self.counter
            && (recipe || said.is_some_and(|(other, _, m, _)| other != name || m < *n))
        {
            self.finished = self.finished.saturating_add(u64::from(*of));
            self.counter = None;
        }
        if let Some((name, _, n, of)) = said {
            self.counter = Some((name.to_owned(), n, of));
        }
        let (done, current) = match &self.counter {
            Some((_, n, of)) => (self.finished + u64::from(n - 1), u64::from(*of)),
            None => (self.finished, 0),
        };
        let total = expected.max(self.finished + current);
        if total > 0 {
            self.fraction = self.fraction.max((done as f64 / total as f64).min(0.97));
        }
        said.map(|(_, unit, n, of)| (unit, n, of))
    }
}

/// [`CookNow`] and what its numbers are counted from.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Board {
    now: CookNow,
    /// The mods of `now.mods`, by key, in the same order.
    trackers: Vec<(String, Tracker)>,
    best: f64,
}

impl Board {
    pub fn now(&self) -> &CookNow {
        &self.now
    }

    /// 0..1: the mods done and how far the running ones are, over all of them. Never goes back.
    pub fn fraction(&self) -> f64 {
        self.best
    }

    pub fn doing(&mut self, doing: Doing) {
        self.now.doing = doing;
    }

    pub fn checking(&mut self, checked: usize, checks: usize) {
        // a mod that is being prepared is not interrupted by another look at the files
        if self.now.mods.is_empty() {
            self.now.doing = Doing::Checking;
            self.now.checks = checks as u32;
            self.now.checked = checked.min(checks) as u32;
        }
    }

    /// The mods due for a cook, as the plan found them.
    pub fn planned<'a>(&mut self, due: impl Iterator<Item = &'a CookJob>) {
        let (mut total, mut first) = (0u32, false);
        for job in due {
            total += 1;
            first |= job.reason.is_some_and(|r| r != CookReason::LastFailed);
        }
        self.now.total = self.now.total.max(total);
        self.now.first_time |= first;
        // the check is over: what comes before preparing (a part installed, say) is not said as "Checking 13 of 13"
        if self.now.doing == Doing::Checking {
            self.now.doing = Doing::Preparing;
        }
    }

    pub fn began(&mut self, job: &CookJob, key: &str, ms: u64) {
        self.now.doing = Doing::Preparing;
        self.now.first_time |= job.reason.is_some_and(|r| r != CookReason::LastFailed);
        if self.trackers.iter().any(|(k, _)| k == key) {
            return;
        }
        self.trackers.push((key.to_owned(), Tracker { folder: job.folder.clone(), ..Tracker::default() }));
        self.now.mods.push(CookingMod { name: job.name.clone(), unit: None, n: 0, of: 0, ms });
    }

    pub fn said(&mut self, key: &str, line: &str) {
        let Some(at) = self.trackers.iter().position(|(k, _)| k == key) else { return };
        if let Some((unit, n, of)) = self.trackers[at].1.line(line) {
            let m = &mut self.now.mods[at];
            (m.unit, m.n, m.of) = (Some(unit), n, of);
        }
        self.count();
    }

    pub fn ended(&mut self, key: &str) {
        if let Some(at) = self.trackers.iter().position(|(k, _)| k == key) {
            self.trackers.remove(at);
            self.now.mods.remove(at);
        }
    }

    /// Only the mods whose ids are in `ids` are still being prepared (what a Play that joined a background cook knows).
    pub fn running(&mut self, ids: &[String]) {
        let mut at = 0;
        while at < self.trackers.len() {
            let id = self.trackers[at].0.split_once('@').map_or(self.trackers[at].0.as_str(), |(id, _)| id);
            if ids.iter().any(|x| x == id) {
                at += 1;
            } else {
                self.trackers.remove(at);
                self.now.mods.remove(at);
            }
        }
    }

    /// The cook's own counts (they never go back either: a cook that was joined and then went on counts once).
    pub fn counts(&mut self, done: usize, total: usize, failed: usize) {
        self.now.total = self.now.total.max(total as u32);
        self.now.done = self.now.done.max(done as u32).min(self.now.total);
        self.now.failed = self.now.failed.max(failed as u32);
        self.count();
    }

    /// Nothing is being prepared any more.
    pub fn over(&mut self) {
        self.trackers.clear();
        self.now.mods.clear();
        self.now.done = self.now.total;
        self.count();
    }

    fn count(&mut self) {
        if self.now.total == 0 {
            return;
        }
        let running: f64 = self.trackers.iter().map(|(_, t)| t.fraction).sum();
        let now = ((f64::from(self.now.done) + running) / f64::from(self.now.total)).clamp(0.0, 1.0);
        self.best = self.best.max(now);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn job(folder: &Path, id: &str, reason: CookReason) -> CookJob {
        CookJob { id: id.into(), name: id.to_uppercase(), folder: folder.join(id), package: None, identity: "i".into(), kiln: None,
            reason: Some(reason), last: None }
    }

    fn recipe(folder: &Path, id: &str, text: &str) {
        let dir = folder.join(id).join("assets");
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(dir.join("cook.json"), text).unwrap();
    }

    fn tmp(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("kiln-cook-track-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        dir
    }

    const FOUR_MODELS: &str = r#"{ "format": 1, "tool": "modelcook", "out": "cooked", "steps": [
        { "op": "model" }, { "op": "model" }, { "op": "model" }, { "op": "visual" }, { "op": "worn" } ] }"#;

    #[test]
    fn counter_lines_are_read_and_others_are_not() {
        assert_eq!(counted("modelcook: model 3 of 14"), Some(("modelcook:", Unit::Model, 3, 14)));
        assert_eq!(counted("modelcook: region hair: model 1 of 2\r"), Some(("modelcook: region hair:", Unit::Model, 1, 2)));
        assert_eq!(counted("animcook: clip 120 of 449"), Some(("animcook:", Unit::Clip, 120, 449)));
        for no in ["modelcook: model 15 of 14", "modelcook: model 0 of 4", "warning: on 3 of 4 hair models the patch turns over",
            "particles 1 and 2 share an edge of 3 triangles", "kiln: cooking assets/cook.json (modelcook)", "model 1 of 2", ""] {
            assert_eq!(counted(no), None, "{no}");
        }
    }

    #[test]
    fn one_mod_moves_with_its_models_and_never_goes_back() {
        let dir = tmp("one");
        recipe(&dir, "a", FOUR_MODELS);
        let mut b = Board::default();
        let a = job(&dir, "a", CookReason::NotCooked);
        b.planned(std::iter::once(&a));
        b.began(&a, "a", 10);
        assert_eq!((b.now().total, b.fraction()), (1, 0.0));
        let mut seen = vec![b.fraction()];
        b.said("a", "kiln: cooking assets/cook.json (modelcook)");
        for n in 1..=4 {
            b.said("a", &format!("modelcook: model {n} of 4"));
            seen.push(b.fraction());
        }
        assert_eq!(seen, [0.0, 0.0, 0.25, 0.5, 0.75]);
        // a second tool of the same mod counts from 1 again: nothing goes back
        b.said("a", "animcook: clip 1 of 3");
        assert_eq!(b.fraction(), 0.75);
        assert_eq!(b.now().mods[0], CookingMod { name: "A".into(), unit: Some(Unit::Clip), n: 1, of: 3, ms: 10 });
        // a line that is no number keeps the count the screen shows
        b.said("a", "modelcook: warning: a texture is large");
        assert_eq!((b.now().mods[0].n, b.now().mods[0].of), (1, 3));
        b.ended("a");
        b.counts(1, 1, 0);
        assert_eq!(b.fraction(), 1.0);
        assert!(b.now().mods.is_empty());
    }

    #[test]
    fn many_mods_add_up_and_a_failed_or_silent_one_counts_once_it_ends() {
        let dir = tmp("many");
        recipe(&dir, "a", FOUR_MODELS);
        recipe(&dir, "b", r#"{ "format": 1, "tool": "soundcook", "out": "cooked", "steps": [ { "op": "sound" } ] }"#);
        recipe(&dir, "c", FOUR_MODELS);
        let jobs = [job(&dir, "a", CookReason::LastFailed), job(&dir, "b", CookReason::LastFailed), job(&dir, "c", CookReason::LastFailed)];
        let mut b = Board::default();
        b.planned(jobs.iter());
        assert!(!b.now().first_time, "a retry is no first time");
        for (j, key) in jobs.iter().zip(["a", "b", "c"]) {
            b.began(j, key, 0);
        }
        b.counts(0, 3, 0);
        assert_eq!((b.fraction(), b.now().mods.len()), (0.0, 3));
        b.said("a", "modelcook: model 3 of 4");
        b.said("b", "kiln: cooking audio/cook.json (soundcook)");
        assert!((b.fraction() - 0.5 / 3.0).abs() < 1e-9, "{}", b.fraction());
        // the sound recipe says no number: the mod has its name and no count
        assert_eq!(b.now().mods[1].unit, None);
        // b fails: done and failed count it, and its row goes
        b.ended("b");
        b.counts(1, 3, 1);
        assert!((b.fraction() - 1.5 / 3.0).abs() < 1e-9);
        assert_eq!((b.now().done, b.now().failed, b.now().mods.len()), (1, 1, 2));
        // counts that arrive late or lower never take anything back
        b.counts(0, 2, 0);
        assert_eq!((b.now().done, b.now().total, b.now().failed), (1, 3, 1));
        assert!((b.fraction() - 0.5).abs() < 1e-9);
        // canceled: the mods' rows go, the bar stays where it was
        b.over();
        assert_eq!(b.fraction(), 1.0);
    }

    #[test]
    fn joined_mods_start_where_they_are_and_checking_never_takes_over_a_running_cook() {
        let dir = tmp("joined");
        recipe(&dir, "a", FOUR_MODELS);
        let a = job(&dir, "a", CookReason::ModChanged);
        let mut b = Board::default();
        b.checking(2, 9);
        assert_eq!((b.now().doing, b.now().checked, b.now().checks), (Doing::Checking, 2, 9));
        b.began(&a, "a", 0);
        b.began(&a, "a", 0);
        b.said("a", "modelcook: model 4 of 4");
        assert_eq!((b.now().doing, b.now().mods.len()), (Doing::Preparing, 1));
        assert!(b.now().first_time);
        b.checking(1, 9);
        assert_eq!(b.now().doing, Doing::Preparing);
        // a background cook says no mod's end to a Play that joined: the ids still running say which rows stay
        let c = job(&dir, "c", CookReason::ModChanged);
        b.began(&c, "c@1", 0);
        b.running(&["a".to_owned(), "c".to_owned()]);
        assert_eq!(b.now().mods.len(), 2);
        b.running(&["a".to_owned()]);
        assert_eq!(b.now().mods.iter().map(|m| m.name.as_str()).collect::<Vec<_>>(), ["A"]);
        // what is told again (a Play that joins the background cook) counts once
        b.said("a", "kiln: cooking assets/cook.json (modelcook)");
        let far = b.fraction();
        b.said("a", "kiln: cooking assets/cook.json (modelcook)");
        assert_eq!(b.fraction(), far);
    }

    #[test]
    fn expected_items_counts_models_clips_and_the_blocks_looks() {
        let dir = tmp("expected");
        recipe(&dir, "a", r#"{ "tool": "animcook", "steps": [ { "op": "clips", "clips": { "x": {}, "y": {}, "z": {} } }, { "op": "skeleton" } ] }"#);
        std::fs::create_dir_all(dir.join("a/blocks")).unwrap();
        std::fs::write(dir.join("a/blocks/s.json"), r#"{ "items": { "one": { "look": { "model": "m.gltf" } }, "two": {}, "three": { "look": "fire" } } }"#).unwrap();
        assert_eq!(expected_items(&dir.join("a")), 4);
        // a model recipe of the mod's own does the looks itself
        recipe(&dir, "a", FOUR_MODELS);
        assert_eq!(expected_items(&dir.join("a")), 4);
        assert_eq!(expected_items(&dir.join("none")), 0);
    }
}
