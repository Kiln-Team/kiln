//! What a shipped build trusts.

use super::*;
use crate::crucible::catalog::keys::{CATALOG_KEY, KEYS, Kind, production, trusted};
use crate::crucible::catalog::record::verify;

#[test]
fn the_test_keys_are_not_among_the_shipped_ones() {
    for (b64, _) in KEYS {
        assert!(![TEST_KEY, UNTRUSTED_KEY].contains(b64), "a test key in KEYS");
    }
    for k in production() {
        assert!(![TEST_KEY_ID, UNTRUSTED_KEY_ID].contains(&k.key.id.as_str()), "a test key in KEYS");
    }
    // the two ids really are the fixtures' keys
    assert_eq!(PublicKey::from_base64(TEST_KEY).unwrap().id, TEST_KEY_ID);
    assert_eq!(PublicKey::from_base64(UNTRUSTED_KEY).unwrap().id, UNTRUSTED_KEY_ID);
}

#[test]
fn the_catalog_key_is_empty_or_a_key_and_the_pack_key_signs_no_catalog_file() {
    assert!(CATALOG_KEY.is_empty() || PublicKey::from_base64(CATALOG_KEY).is_ok(), "CATALOG_KEY is not a public key");
    assert_ne!(CATALOG_KEY, crate::crucible::KEYS[0], "the catalog's key is its own");
    for (b64, kinds) in KEYS {
        let pack = *b64 == crate::crucible::KEYS[0];
        for kind in *kinds {
            assert_eq!(matches!(kind, Kind::Pack | Kind::Blueprint), pack, "{kind:?}");
        }
    }
    assert_eq!(production().len(), if CATALOG_KEY.is_empty() { 1 } else { 2 });
}

#[test]
fn a_record_signed_by_the_pack_key_is_wrong_kind_not_accepted() {
    // the pack key's id on a record: the signature is never looked at
    let mut env = json("record.json");
    env["keyId"] = PublicKey::from_base64(crate::crucible::KEYS[0]).unwrap().id.into();
    assert_eq!(verify(env.to_string().as_bytes(), &production(), RECORD, None), Err(Check::WrongKind));
    assert_eq!(trusted(&[("", &[Kind::Record]), ("not base64", &[Kind::Feed])]).len(), 0);
}

#[test]
fn every_kind_has_its_word() {
    for kind in [Kind::Pack, Kind::Blueprint, Kind::Record, Kind::Feed, Kind::FeedIndex] {
        assert_eq!(Kind::parse(kind.word()), Some(kind));
    }
}
