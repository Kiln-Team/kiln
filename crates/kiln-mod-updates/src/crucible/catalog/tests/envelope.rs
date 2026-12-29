//! The envelope's checks beyond the contract's fixtures: how its fields may be written, and what one key may sign.

use super::*;
use crate::crucible::catalog::envelope::{Address, open};
use crate::crucible::catalog::keys::Kind;
use serde_json::{Value, json as j};

fn opened(bytes: &[u8]) -> Result<Kind, Check> {
    open(bytes, &test_keys(), Address::Record).map(|o| o.kind)
}

fn record_with(change: impl FnOnce(&mut Value)) -> Result<Kind, Check> {
    let mut env = json("record.json");
    change(&mut env);
    opened(env.to_string().as_bytes())
}

#[test]
fn the_fields_of_an_envelope_are_written_one_way() {
    assert_eq!(record_with(|_| {}), Ok(Kind::Record));
    assert_eq!(record_with(|e| e["later"] = j!([1])), Ok(Kind::Record), "an unknown field");
    for format in [j!("2"), j!(2.0), j!(3), j!(-2), j!(null), j!([2])] {
        assert_eq!(record_with(|e| e["format"] = format.clone()), Err(Check::BadEnvelope), "{format}");
    }
    for field in ["kind", "alg", "keyId", "payload", "signature"] {
        assert_eq!(record_with(|e| e[field] = j!(null)), Err(Check::BadEnvelope), "{field}");
        assert_eq!(record_with(|e| drop(e.as_object_mut().unwrap().remove(field))), Err(Check::BadEnvelope), "no {field}");
    }
    for alg in ["ED25519", "ed25519 ", "none", ""] {
        assert_eq!(record_with(|e| e["alg"] = alg.into()), Err(Check::BadAlg), "{alg:?}");
    }
    for id in ["", "BD1EB9E16F2C5785", "bd1eb9e16f2c578", "bd1eb9e16f2c5785 "] {
        assert_eq!(record_with(|e| e["keyId"] = id.into()), Err(Check::UnknownKey), "{id:?}");
    }
    let whole = fixture("record.json");
    for bytes in [[whole.trim_ascii_end(), b"{}"].concat(), [b"\xef\xbb\xbf", &whole[..]].concat(), whole[..whole.len() / 2].to_vec(), b"[]".to_vec(), Vec::new()] {
        assert_eq!(opened(&bytes), Err(Check::BadEnvelope));
    }
}

/// Standard base64 with its padding, nothing else: one signed file has one spelling.
#[test]
fn base64_has_one_spelling() {
    let unpadded = |v: &mut Value| *v = v.as_str().unwrap().trim_end_matches('=').into();
    let spaced = |v: &mut Value| *v = format!("{}\n", v.as_str().unwrap()).into();
    let more = |v: &mut Value| *v = format!("{}=", v.as_str().unwrap()).into();
    let changes: [&dyn Fn(&mut Value); 3] = [&unpadded, &spaced, &more];
    for field in ["payload", "signature"] {
        assert!(json("record.json")[field].as_str().unwrap().ends_with('='), "{field} has padding to leave out");
        for change in changes {
            assert_eq!(record_with(|e| change(&mut e[field])), Err(Check::BadSignature), "{field}");
        }
    }
    // the URL alphabet; and a last character with bits that mean nothing
    let url = |s: &str| s.replace('+', "-").replace('/', "_");
    let signature = json("record.json")["signature"].as_str().unwrap().to_string();
    if url(&signature) != signature {
        assert_eq!(record_with(|e| e["signature"] = url(&signature).into()), Err(Check::BadSignature));
    }
    let last = signature.as_bytes()[85];
    let odd = char::from(if last == b'A' { b'B' } else { last + 1 });
    assert_eq!(record_with(|e| e["signature"] = format!("{}{odd}==", &signature[..85]).into()), Err(Check::BadSignature));
}

/// The payload is parsed once, and that one reading is what every later check and the caller get: with a key twice the
/// last one counts everywhere.
#[test]
fn a_key_written_twice_is_read_one_way() {
    use crate::crucible::catalog::record::verify;
    let text = payload("record.json").to_string();
    let twice = format!(r#"{},"project":"{LIBRARY}"}}"#, text.strip_suffix('}').unwrap());
    let bytes = sign("signed-mod-version", twice.as_bytes()).to_string();
    assert_eq!(verify(bytes.as_bytes(), &test_keys(), RECORD, Some(PROJECT)), Err(Check::OtherProject));
    assert_eq!(verify(bytes.as_bytes(), &test_keys(), RECORD, Some(LIBRARY)).map(|r| r.project), Ok(LIBRARY.to_string()));
    let format_twice = format!(r#"{},"format":2}}"#, text.strip_suffix('}').unwrap());
    let bytes = sign("signed-mod-version", format_twice.as_bytes()).to_string();
    assert_eq!(opened(bytes.as_bytes()), Err(Check::WrongFormat));
}

#[test]
fn a_payload_is_one_json_object_in_utf_8() {
    let mut cut = payload("record.json").to_string().into_bytes();
    cut.push(b' ');
    assert_eq!(opened(sign("signed-mod-version", &cut).to_string().as_bytes()), Ok(Kind::Record));
    cut.extend_from_slice(b"{}");
    for bytes in [&cut[..], b"", b"[]", b"\"crucible.mod-version\"", b"{\"format\":\"crucible.mod-version\",\"slug\":\"\xff\"}"] {
        assert_eq!(opened(sign("signed-mod-version", bytes).to_string().as_bytes()), Err(Check::BadPayload));
    }
    let deep = format!(r#"{{"format":"crucible.mod-version","x":{}{}}}"#, "[".repeat(5000), "]".repeat(5000));
    assert_eq!(opened(sign("signed-mod-version", deep.as_bytes()).to_string().as_bytes()), Err(Check::BadPayload));
}

#[test]
fn a_key_signs_only_its_kinds() {
    let key = test_keys().remove(0).key;
    for (kinds, record) in [(vec![Kind::Pack, Kind::Blueprint], Err(Check::WrongKind)), (vec![Kind::Feed, Kind::FeedIndex], Err(Check::WrongKind)), (vec![Kind::Record], Ok(()))] {
        let keys = [Trusted { key: key.clone(), kinds }];
        assert_eq!(open(&fixture("record.json"), &keys, Address::Record).map(drop), record);
    }
    // the same id listed twice: the kinds of each entry stay its own
    let keys = [Trusted { key: key.clone(), kinds: vec![Kind::Feed] }, Trusted { key, kinds: vec![Kind::Record] }];
    assert!(open(&fixture("record.json"), &keys, Address::Record).is_ok());
}
