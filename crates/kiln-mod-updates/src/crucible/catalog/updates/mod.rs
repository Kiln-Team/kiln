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
//! The site is never told which mods a player has: the feed is one public list, fetched whole. What is asked about one
//! mod (its record, its page's text, its file) is asked when the player looks at its update or installs it, and by an
//! automatic pass only for the mods set to Automatic.

mod check;
pub mod ledger;
pub mod marks;
mod notes;
mod steps;

pub use ledger::{How, Installed, Question};
pub use notes::{Asked, Pulled, SiteNote, Together, WithFiles};
pub use steps::record_install;
pub(in crate::crucible::catalog) use steps::{Needed, Place, Stopped, entry, file_title, fits, lists, mods_in, mods_of, of_record, record_take_over};

use super::{Client, Failure, Feed};
use crate::Result;
use crate::updates::receipt::{self, ReceiptFile};
use ledger::Ledger;
use std::cell::RefCell;
use std::rc::Rc;

/// How long one answer about the feed holds for a piece of work: a site that cannot be reached is not tried again for
/// each of its mods, and a download that takes long still ends with a fresh look.
const ASKED_GOOD_MS: i64 = 60 * 1000;

/// The site's side of one piece of work: a check, a plan, an update. It reads the feed, the ledger and the receipts
/// once.
pub struct Site<'a> {
    client: Client<'a>,
    /// Nobody reads what a version's page says: an automatic pass does not ask for it.
    unattended: bool,
    installed: RefCell<Vec<String>>,
    /// When the feed was last asked for, and how that ended.
    asked: RefCell<Option<(i64, std::result::Result<Rc<Feed>, Failure>)>>,
    kept: RefCell<Option<Option<Rc<Feed>>>>,
    ledger: RefCell<Option<Rc<Ledger>>>,
    receipts: RefCell<Option<Rc<ReceiptFile>>>,
}

impl<'a> Site<'a> {
    pub fn new(client: Client<'a>) -> Site<'a> {
        Site { client, unattended: false, installed: RefCell::default(), asked: RefCell::default(), kept: RefCell::default(),
            ledger: RefCell::default(), receipts: RefCell::default() }
    }

    /// For an automatic pass: nothing is asked that only a window shows.
    pub fn unattended(mut self) -> Site<'a> {
        self.unattended = true;
        self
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

    /// [`Client::check_feed`], once a minute at most.
    pub(in crate::crucible::catalog) fn checked(&self) -> std::result::Result<Rc<Feed>, Failure> {
        let now = self.client.now();
        if let Some((at, answer)) = self.asked.borrow().as_ref()
            && (0..ASKED_GOOD_MS).contains(&now.saturating_sub(*at))
        {
            return answer.clone();
        }
        let answer = self.client.check_feed().map(Rc::new);
        if let Ok(feed) = &answer {
            self.kept.replace(Some(Some(feed.clone())));
        }
        self.asked.replace(Some((self.client.now(), answer.clone())));
        answer
    }

    /// The last feed that passed, of any age and without a request.
    fn kept(&self) -> Option<Rc<Feed>> {
        self.kept.borrow_mut().get_or_insert_with(|| self.client.kept_feed().map(Rc::new)).clone()
    }

    /// The last feed that passed, while it counts as a check ([`Client::last_check`]).
    fn last(&self) -> std::result::Result<Rc<Feed>, Failure> {
        self.kept().filter(|f| self.client.is_good(f)).ok_or(Failure::NOT_CHECKED)
    }

    pub(in crate::crucible::catalog) fn ledger(&self) -> Rc<Ledger> {
        self.ledger.borrow_mut().get_or_insert_with(|| Rc::new(Ledger::read(self.client.dirs))).clone()
    }

    pub(in crate::crucible::catalog) fn receipts(&self) -> Result<Rc<ReceiptFile>> {
        if let Some(known) = self.receipts.borrow().as_ref() {
            return Ok(known.clone());
        }
        let read = Rc::new(receipt::load(self.client.dirs)?);
        self.receipts.replace(Some(read.clone()));
        Ok(read)
    }

    /// After a download or a check wrote to them.
    pub(in crate::crucible::catalog) fn read_again(&self) {
        self.ledger.replace(None);
        self.receipts.replace(None);
    }
}
