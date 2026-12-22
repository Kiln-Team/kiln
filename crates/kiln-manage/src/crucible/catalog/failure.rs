//! What can go wrong with the catalog. A check that did not succeed is never "up to date": every failure here says
//! that nothing was learned or nothing may be installed.

use super::envelope::Check;
use crate::{Error, ErrorCode};
use serde::{Deserialize, Serialize};

/// Why the catalog could not be asked, or its answer not read: the player's "Couldn't check".
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case", tag = "why", content = "with")]
pub enum Unavailable {
    /// No answer: a lost connection, or slower than 10 seconds.
    Offline,
    /// A 5xx.
    Server(u16),
    /// 401, 403, or 404 before any host served the catalog: not open to this launcher.
    Closed(u16),
    /// The host asked for a wait; seconds left.
    Wait(u64),
    /// No host offers mods.
    NoCatalog,
    /// An answer Kiln cannot read: too large, wrong types, an address it does not allow, a status it does not expect.
    BadAnswer,
    /// Not asked: no check passed in the last day, or the last one did not fetch the part of a split feed this is in.
    NotChecked,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case", tag = "failure", content = "detail")]
pub enum Failure {
    /// A signed file did not pass a check: its reason.
    Untrusted(Check),
    Unavailable(Unavailable),
    /// A host that serves the catalog has no such project or version.
    NotFound,
    /// Taken down, or withdrawn past its grace period.
    Gone,
    /// This Kiln is older than the site still serves.
    UpdateKiln { min: String },
    /// The player canceled.
    Canceled,
    /// The disk, in words.
    Disk(String),
}

impl Failure {
    pub(super) const OFFLINE: Failure = Failure::Unavailable(Unavailable::Offline);
    pub(super) const BAD_ANSWER: Failure = Failure::Unavailable(Unavailable::BadAnswer);
    pub(super) const NO_CATALOG: Failure = Failure::Unavailable(Unavailable::NoCatalog);
    pub(super) const NOT_CHECKED: Failure = Failure::Unavailable(Unavailable::NotChecked);

    pub(super) fn disk(e: Error) -> Failure {
        if e.code == ErrorCode::Canceled { Failure::Canceled } else { Failure::Disk(e.message) }
    }

    /// The contract's reason name for a signed file that did not pass, else a word of its own.
    pub fn reason(&self) -> &'static str {
        match self {
            Failure::Untrusted(c) => c.name(),
            Failure::Unavailable(u) => match u {
                Unavailable::Offline => "offline",
                Unavailable::Server(_) => "server",
                Unavailable::Closed(_) => "closed",
                Unavailable::Wait(_) => "wait",
                Unavailable::NoCatalog => "no-catalog",
                Unavailable::BadAnswer => "bad-answer",
                Unavailable::NotChecked => "not-checked",
            },
            Failure::NotFound => "not-found",
            Failure::Gone => "gone",
            Failure::UpdateKiln { .. } => "update-kiln",
            Failure::Canceled => "canceled",
            Failure::Disk(_) => "disk",
        }
    }
}

impl From<Failure> for Error {
    fn from(f: Failure) -> Error {
        let (code, message) = match &f {
            Failure::Untrusted(Check::Revoked) => (ErrorCode::Refused, "This version was taken back on kiln.nexus. Nothing was installed.".to_string()),
            Failure::Untrusted(Check::Stale) => (ErrorCode::Network,
                "Couldn't check kiln.nexus: its list of mods is too old, or this PC's date is wrong.".to_string()),
            Failure::Untrusted(_) => (ErrorCode::HashMismatch,
                "Kiln couldn't check this: what kiln.nexus sent didn't pass the check. Nothing was installed.".to_string()),
            Failure::Unavailable(Unavailable::Wait(_)) => (ErrorCode::Busy, "Couldn't check kiln.nexus just now. Try again in a while.".to_string()),
            Failure::Unavailable(_) => (ErrorCode::Network, "Couldn't check kiln.nexus. Try again in a while.".to_string()),
            Failure::NotFound => (ErrorCode::NotFound, "Kiln can't find it on kiln.nexus. The link may be old.".to_string()),
            Failure::Gone => (ErrorCode::Refused, "This is no longer offered on kiln.nexus.".to_string()),
            Failure::UpdateKiln { min } => (ErrorCode::Unsupported, format!("kiln.nexus needs Kiln {min} or newer. Update Kiln first.")),
            Failure::Canceled => (ErrorCode::Canceled, "Canceled.".to_string()),
            Failure::Disk(m) => (ErrorCode::Io, m.clone()),
        };
        Error::new(code, message).with_detail(serde_json::json!({ "reason": f.reason() }))
    }
}
