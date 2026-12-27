//! Which keys sign which kinds of file (the contract's 5.1, steps 3 and 4).

use crate::crucible::sign::PublicKey;

/// What a signed file says it is: the envelope's `kind`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    Pack,
    Blueprint,
    Record,
    Feed,
    FeedIndex,
}

impl Kind {
    pub fn word(self) -> &'static str {
        match self {
            Kind::Pack => "signed-pack",
            Kind::Blueprint => "signed-blueprint",
            Kind::Record => "signed-mod-version",
            Kind::Feed => "signed-feed",
            Kind::FeedIndex => "signed-feed-index",
        }
    }

    pub fn parse(word: &str) -> Option<Kind> {
        [Kind::Pack, Kind::Blueprint, Kind::Record, Kind::Feed, Kind::FeedIndex].into_iter().find(|k| k.word() == word)
    }
}

/// The catalog's own public key (raw Ed25519, base64; key id 117c26f6ffa19f09). The server made it on December 23, 2026
/// and holds the other half. Were this empty, every record and feed would be refused ("couldn't check").
pub const CATALOG_KEY: &str = "IBuCrERHPsP1dkODrmyQis9vfUq+97BtyrMftTJqzNo=";

/// The kinds the catalog's key signs, and no other key.
pub const CATALOG_KINDS: &[Kind] = &[Kind::Record, Kind::Feed, Kind::FeedIndex];

/// Each key signs only its kinds. The pack key is listed with its own, so a catalog file it signed is refused as
/// `wrong-kind` and never accepted: there is no falling back to it.
pub const KEYS: &[(&str, &[Kind])] = &[(crate::crucible::KEYS[0], &[Kind::Pack, Kind::Blueprint]), (CATALOG_KEY, CATALOG_KINDS)];

/// A key the client trusts, for these kinds only.
#[derive(Debug, Clone)]
pub struct Trusted {
    pub key: PublicKey,
    pub kinds: Vec<Kind>,
}

/// The entries of `list` that hold a key (an empty or unreadable one is none).
pub fn trusted(list: &[(&str, &[Kind])]) -> Vec<Trusted> {
    list.iter().filter_map(|(b64, kinds)| Some(Trusted { key: PublicKey::from_base64(b64).ok()?, kinds: kinds.to_vec() })).collect()
}

/// What a shipped build trusts.
pub fn production() -> Vec<Trusted> {
    trusted(KEYS)
}
