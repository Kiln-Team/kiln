//! The signed envelope of the catalog's files and the first six checks of the contract's 5.1, in its order, under its
//! reason names. Steps 7 and 8 belong to each kind of file (`feed`, `record`).

use super::keys::{Kind, Trusted};
use base64::Engine;
use serde::{Deserialize, Serialize};
use serde_json::{Map, Value};

/// The first check a signed file did not pass, under the contract's name for it.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum Check {
    BadEnvelope,
    BadAlg,
    UnknownKey,
    WrongKind,
    BadSignature,
    WrongFormat,
    BadPayload,
    OtherId,
    OtherProject,
    Revoked,
    LowerSeq,
    Stale,
    ShardMismatch,
}

impl Check {
    pub fn name(self) -> &'static str {
        match self {
            Check::BadEnvelope => "bad-envelope",
            Check::BadAlg => "bad-alg",
            Check::UnknownKey => "unknown-key",
            Check::WrongKind => "wrong-kind",
            Check::BadSignature => "bad-signature",
            Check::WrongFormat => "wrong-format",
            Check::BadPayload => "bad-payload",
            Check::OtherId => "other-id",
            Check::OtherProject => "other-project",
            Check::Revoked => "revoked",
            Check::LowerSeq => "lower-seq",
            Check::Stale => "stale",
            Check::ShardMismatch => "shard-mismatch",
        }
    }
}

/// Where a signed file was fetched: it decides which kinds and which payload word are accepted.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Address {
    Record,
    Feed,
    Shard,
}

impl Address {
    fn accepts(self, kind: Kind) -> bool {
        match self {
            Address::Record => kind == Kind::Record,
            Address::Feed => matches!(kind, Kind::Feed | Kind::FeedIndex),
            Address::Shard => kind == Kind::Feed,
        }
    }

    /// The payload's `format` word for a kind at this address ([`Address::accepts`] holds).
    fn format(self, kind: Kind) -> &'static str {
        match (self, kind) {
            (Address::Record, _) => "crucible.mod-version",
            (Address::Shard, _) => "crucible.feed-shard",
            (Address::Feed, Kind::FeedIndex) => "crucible.feed-index",
            (Address::Feed, _) => "crucible.feed",
        }
    }
}

/// A file that passed steps 1 to 6: its kind and its payload's object.
#[derive(Debug)]
pub struct Opened {
    pub kind: Kind,
    pub payload: Map<String, Value>,
}

fn text<'a>(o: &'a Map<String, Value>, name: &str) -> Result<&'a str, Check> {
    o.get(name).and_then(Value::as_str).ok_or(Check::BadEnvelope)
}

/// Checks `bytes` fetched from an address of this sort against `keys`.
pub fn open(bytes: &[u8], keys: &[Trusted], at: Address) -> Result<Opened, Check> {
    // 1
    let Ok(Value::Object(env)) = serde_json::from_slice::<Value>(bytes) else { return Err(Check::BadEnvelope) };
    if env.get("format").and_then(Value::as_u64) != Some(2) {
        return Err(Check::BadEnvelope);
    }
    let (kind, alg, key_id) = (text(&env, "kind")?, text(&env, "alg")?, text(&env, "keyId")?);
    let (payload, signature) = (text(&env, "payload")?, text(&env, "signature")?);
    // 2
    if alg != "ed25519" {
        return Err(Check::BadAlg);
    }
    // 3
    if !keys.iter().any(|k| k.key.id == key_id) {
        return Err(Check::UnknownKey);
    }
    // 4: an accepted kind at this address, and one that a key of that id may sign
    let kind = Kind::parse(kind).filter(|k| at.accepts(*k)).ok_or(Check::WrongKind)?;
    let signers: Vec<&Trusted> = keys.iter().filter(|k| k.key.id == key_id && k.kinds.contains(&kind)).collect();
    if signers.is_empty() {
        return Err(Check::WrongKind);
    }
    // 5
    let b64 = base64::engine::general_purpose::STANDARD;
    let payload = b64.decode(payload.as_bytes()).map_err(|_| Check::BadSignature)?;
    let signature = b64.decode(signature.as_bytes()).map_err(|_| Check::BadSignature)?;
    if !signers.iter().any(|k| ring::signature::UnparsedPublicKey::new(&ring::signature::ED25519, &k.key.raw).verify(&payload, &signature).is_ok()) {
        return Err(Check::BadSignature);
    }
    // 6
    let Ok(Value::Object(payload)) = serde_json::from_slice::<Value>(&payload) else { return Err(Check::BadPayload) };
    if payload.get("format").and_then(Value::as_str) != Some(at.format(kind)) {
        return Err(Check::WrongFormat);
    }
    Ok(Opened { kind, payload })
}

/// Step 7: the payload as the shape `T`; fields `T` does not know are ignored, a missing or wrongly typed one is
/// `bad-payload`.
pub fn shape<T: serde::de::DeserializeOwned>(payload: Map<String, Value>) -> Result<T, Check> {
    serde_json::from_value(Value::Object(payload)).map_err(|_| Check::BadPayload)
}

// ------------------------------------------------------------------------------------------------ field forms

/// A field a table marks "never" absent that may be null: with `deserialize_with`, serde no longer reads a missing
/// `Option` as null.
pub fn required<'de, D: serde::Deserializer<'de>, T: Deserialize<'de>>(d: D) -> Result<Option<T>, D::Error> {
    Option::deserialize(d)
}

/// `prj_`, `mv_`: the prefix and 26 characters of `a-z2-7`.
pub fn is_id(s: &str, prefix: &str) -> bool {
    s.strip_prefix(prefix).is_some_and(|r| r.len() == 26 && r.bytes().all(|b| b.is_ascii_lowercase() || (b'2'..=b'7').contains(&b)))
}

pub fn is_project_id(s: &str) -> bool {
    is_id(s, "prj_")
}

pub fn is_version_id(s: &str) -> bool {
    is_id(s, "mv_")
}

/// A project's address word (3 to 48 characters).
pub fn is_slug(s: &str) -> bool {
    let b = s.as_bytes();
    let edge = |c: &u8| c.is_ascii_lowercase() || c.is_ascii_digit();
    (3..=48).contains(&b.len()) && b.first().is_some_and(edge) && b.last().is_some_and(edge) && b.iter().all(|c| edge(c) || *c == b'-')
}

/// An identity's kind word: `^[a-z][a-z0-9-]{0,31}$`.
pub fn is_kind_word(s: &str) -> bool {
    let b = s.as_bytes();
    (1..=32).contains(&b.len()) && b[0].is_ascii_lowercase() && b.iter().all(|&c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == b'-')
}

/// Text of 1 to `max` characters on one line, as the contract gives it: no control character, line separator or
/// direction override, no space at either end.
pub fn is_plain_text(s: &str, max: usize) -> bool {
    let odd = |c: char| c.is_control() || matches!(c, '\u{2028}'..='\u{202e}' | '\u{2066}'..='\u{2069}');
    !s.is_empty() && s.trim() == s && s.chars().count() <= max && !s.contains(odd)
}

/// An identity's mod id as the catalog stores it: `^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$`.
pub fn is_catalog_mod_id(s: &str) -> bool {
    let b = s.as_bytes();
    (1..=128).contains(&b.len()) && b[0].is_ascii_alphanumeric() && b.iter().all(|&c| c.is_ascii_alphanumeric() || matches!(c, b'.' | b'_' | b'-'))
}
