//! kiln.nexus in the launcher's mod updates: which of the Library's copies are the site's, what a check says of them,
//! and the steps of an update only the site can answer ([`SiteSteps`](crate::updates::apply::SiteSteps)).
//!
//! | module | what |
//! |---|---|
//! | [`ledger`] | where each copy came from, and the player's answers |
//! | `check` | the check: what the feed says of the site's copies, and the copies that may be the site's |
//! | `steps` | plan, download, ask again before the switch |
//! | `notes` | what the mod list says of a copy: pulled, no longer offered, out of date; the matching questions |
//!
//! The site is never told which mods a player has: the feed is one public list, fetched whole.

mod check;
pub mod ledger;
mod notes;
mod steps;

pub use ledger::{How, Installed, Question};
pub use notes::SiteNote;
pub use steps::record_install;

use super::Client;
use std::cell::RefCell;

/// The site's side of one piece of work: a check, a plan, an update.
pub struct Site<'a> {
    client: Client<'a>,
    installed: RefCell<Vec<String>>,
}

impl<'a> Site<'a> {
    pub fn new(client: Client<'a>) -> Site<'a> {
        Site { client, installed: RefCell::default() }
    }

    pub fn client(&self) -> &Client<'a> {
        &self.client
    }

    /// The versions that went into a profile since the last call, each once: the caller counts them
    /// ([`Client::count_install`]).
    pub fn take_installed(&self) -> Vec<String> {
        let mut ids = self.installed.take();
        ids.sort();
        ids.dedup();
        ids
    }
}
