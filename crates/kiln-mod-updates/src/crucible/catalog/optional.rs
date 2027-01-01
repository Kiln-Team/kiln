//! The optional files of a version beside what a profile or a server has: which are offered there, which are there
//! already, and what the window's ticks mean. A file is there while one of its mods is: nothing else is written down
//! about the player's choice, so a mod that is taken out by hand is simply no longer chosen.

use super::install::{Copies, From, Have, Row};
use super::updates::{Site, file_title, fits, mods_in, of_record};
use super::{Record, mod_kind};
use crate::manifest::{ModKind, Side};
use crate::updates::apply::{name_of, shown};
use serde::Serialize;
use std::collections::BTreeSet;

/// One optional file as the window lists it. Its title and its line are its author's words.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct OptionalFile {
    /// What the window ticks it by.
    pub id: String,
    pub title: String,
    pub about: Option<String>,
    pub size: u64,
    /// `<kind>/<id>` of its mods.
    pub mods: Vec<String>,
    /// It is there now.
    pub have: bool,
    /// It is there after the button.
    pub ticked: bool,
    /// The files (`id`) it needs a mod of: ticking it ticks them.
    pub needs: Vec<String>,
    /// Copies from elsewhere its mods take the place of when it is ticked.
    pub instead: Vec<Instead>,
    /// Why it does not go in: [`Row::NeedsKiln`] or [`Row::OlderKiln`].
    pub cannot: Option<Row>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Instead {
    pub name: String,
    pub version: String,
    pub from: From,
}

/// The optional files of one version for one place.
pub(super) struct Picks {
    /// The ones offered there, by their place in the record.
    pub offered: Vec<usize>,
    /// The ones that are there.
    pub have: BTreeSet<usize>,
    /// The ones that will be.
    pub picked: BTreeSet<usize>,
}

/// The files the optional file `n` needs a mod of. (A copy from elsewhere that it works with is as good as theirs.)
fn needs(copies: &Copies, there: &[Have], n: usize) -> impl Iterator<Item = usize> {
    let record = copies.record;
    let theirs = |kind: ModKind, id: &str, range: &str| there.iter()
        .any(|h| h.kind == kind && h.r.id.eq_ignore_ascii_case(id) && !copies.is_own(&h.r) && fits(range, &h.r.version));
    record.files[n].deps.iter().flatten().filter(|d| d.kind_of == "required" && d.project.as_deref() == Some(record.project.as_str()))
        .filter_map(move |d| {
            let kind = mod_kind(&d.kind)?;
            record.optional_with(kind, &d.mod_id).filter(|of| *of != n && !theirs(kind, &d.mod_id, &d.range))
        })
}

/// The mods of file `n` that run at `runs`.
pub(super) fn mods_for(record: &Record, n: usize, runs: &dyn Fn(Side) -> bool) -> Vec<(ModKind, String)> {
    mods_in(record, n).into_iter().filter(|(k, id)| of_record(record, *k, id).is_some_and(|of| runs(of.side))).collect()
}

impl Picks {
    /// `there`: every mod of the place; `runs`: whether a mod of this side goes there; `ticks`: the files the window has
    /// ticked, by their id. None: what is there stays, and nothing is added.
    pub fn of(copies: &Copies, there: &[Have], runs: &dyn Fn(Side) -> bool, ticks: Option<&[String]>) -> Picks {
        let record = copies.record;
        let offered: Vec<usize> = record.optional().into_iter().filter(|n| !mods_for(record, *n, runs).is_empty()).collect();
        let copies_of = |n: usize| {
            let mods = mods_for(record, n, runs);
            there.iter().filter(move |h| super::updates::lists(&mods, h.kind, &h.r.id))
        };
        let have: BTreeSet<usize> = offered.iter().copied().filter(|n| copies_of(*n).any(|h| copies.is_own(&h.r))).collect();
        let mut picked: BTreeSet<usize> = match ticks {
            None => have.clone(),
            Some(ids) => offered.iter().copied().filter(|n| ids.contains(&record.files[*n].sha256)).collect(),
        };
        // one that stays as it is asks for nothing: what it needs was there, or was taken out on purpose
        let stays = |n: usize| have.contains(&n) && copies_of(n).filter(|h| copies.is_own(&h.r)).all(|h| copies.is_version(&h.r));
        let mut queue: Vec<usize> = picked.iter().copied().filter(|n| !stays(*n)).collect();
        while let Some(n) = queue.pop() {
            for other in needs(copies, there, n).filter(|other| offered.contains(other)) {
                if picked.insert(other) {
                    queue.push(other);
                }
            }
        }
        Picks { offered, have, picked }
    }

    /// The mods of the picked files that go there.
    pub fn mods(&self, record: &Record, runs: &dyn Fn(Side) -> bool) -> Vec<(ModKind, String)> {
        self.picked.iter().flat_map(|n| mods_for(record, *n, runs)).collect()
    }

    /// The list for the window. `cannot`: why a file does not go in.
    pub fn list(&self, site: &Site, copies: &Copies, there: &[Have], cannot: impl Fn(usize) -> Option<Row>) -> Vec<OptionalFile> {
        let record = copies.record;
        self.offered.iter().map(|&n| {
            let (file, mods) = (&record.files[n], mods_in(record, n));
            let instead = there.iter().filter(|h| !self.have.contains(&n) && super::updates::lists(&mods, h.kind, &h.r.id))
                .map(|h| Instead { name: name_of(site.client().dirs, &h.r), version: shown(&h.r.version), from: copies.came_from(&h.r) }).collect();
            let mut needs: Vec<String> = needs(copies, there, n).map(|of| record.files[of].sha256.clone()).collect();
            needs.sort();
            needs.dedup();
            OptionalFile {
                id: file.sha256.clone(),
                title: file_title(record, n),
                about: file.about.as_deref().map(shown),
                size: file.size,
                mods: mods.iter().map(|(k, id)| super::install::key(*k, id)).collect(),
                have: self.have.contains(&n),
                ticked: self.picked.contains(&n),
                needs,
                instead,
                cannot: cannot(n),
            }
        }).collect()
    }
}
