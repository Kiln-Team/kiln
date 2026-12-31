//! Delete a pack shared from here (since 1.1.2): a profile's, a server's players' pack, or one published from Pack
//! Studio. The site knows two kinds of owner, fixed when the pack was shared: the account (`DELETE /packs/<id>`), or
//! the owner key this PC keeps for a link shared without one (`DELETE /anonymous/packs/<id>`). The share is forgotten
//! here once the site said the pack is gone, and never before: on every other answer, and with no connection, all of
//! it stays as it was, to be tried again.
//!
//! An error says why in its detail (`{"delete": <reason>}`), for the launcher's own sentence: `signedOut`, `banned`
//! (with a moderator's own words as `reason`, when there are some), `notThisPc`, `notFound`, `changed` (with what is
//! shared now: `visibility`, and for another pack `pack`, `code` and `account` too), `busy`, `later`, `offline`,
//! `uploading`; `refused`: the site's sentence is the message. The owner key is in none of them.

use super::{Crucible, SHARING, SharedPack, SharedState, err, ownership, publish, shared_all, shared_save};
use crate::modpack::studio::{self, Visibility};
use crate::net::Method;
use crate::paths::DataDirs;
use crate::{Error, ErrorCode, Result};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::path::Path;
use std::sync::TryLockError;
use std::time::{Duration, Instant};

/// The pack is gone from the site.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Deleted {
    pub deleted: bool,
}

fn no(code: ErrorCode, reason: &str, message: impl Into<String>) -> Error {
    err(code, message).with_detail(json!({ "delete": reason }))
}

fn changed(now: Value) -> Error {
    let mut detail = json!({ "delete": "changed" });
    if let (Some(d), Value::Object(now)) = (detail.as_object_mut(), now) { d.extend(now) }
    err(ErrorCode::Conflict, "The shared pack was changed in the meantime.").with_detail(detail)
}

fn uploading() -> Error {
    no(ErrorCode::Busy, "uploading", "This pack is still being uploaded. Stop the upload, then delete the pack.")
}

/// A pack shared without an account (its owner key is all that says whose it is).
fn anonymous(rec: &SharedPack) -> bool {
    rec.pack.owner.as_ref().is_some_and(|o| o.id.is_empty())
}

impl SharedState {
    /// Says whether this PC holds the owner key of a link shared without an account ([`SharedState::key_here`]).
    pub fn with_key(mut self, dirs: &DataDirs, api: &str) -> SharedState {
        self.key_here = !self.requires_sign_in && ownership::load(dirs, api, &self.profile).ok().flatten().is_some_and(|o| o.pack.as_deref() == Some(self.pack.id.as_str()));
        self
    }
}

/// Deletes the pack `key` (a profile's id, or `server:<id>`) was shared as. `pack`: the one the player was asked about. A
/// share with a new link puts another one in its place as soon as it uploads: that one is never deleted for it. `seen`:
/// the visibility the player was asked with; the site refuses when it is another one now, and then the share's record says
/// the new one. A share of this PC that still uploads is waited for (the launcher stops it first).
pub fn delete_shared(dirs: &DataDirs, c: &Crucible, key: &str, pack: &str, seen: Visibility) -> Result<Deleted> {
    let until = Instant::now() + Duration::from_secs(20);
    let _lock = loop {
        match SHARING.try_lock() {
            Ok(lock) => break lock,
            Err(TryLockError::Poisoned(lock)) => break lock.into_inner(),
            Err(TryLockError::WouldBlock) if Instant::now() < until => std::thread::sleep(Duration::from_millis(50)),
            Err(TryLockError::WouldBlock) => return Err(uploading()),
        }
    };
    let mut all = shared_all(dirs);
    let rec = all.profiles.get(key).ok_or_else(|| err(ErrorCode::NotFound, "Nothing is shared here any more."))?;
    let id = rec.pack.id.clone();
    if id != pack {
        return Err(changed(json!({ "pack": id, "code": rec.pack.code, "visibility": rec.pack.visibility, "account": !anonymous(rec) })));
    }
    let owner = if anonymous(rec) {
        let held = ownership::load(dirs, &c.ep.api, key)?.filter(|o| o.pack.as_deref() == Some(id.as_str()));
        Some(held.ok_or_else(|| no(ErrorCode::Refused, "notThisPc", "This PC no longer holds the owner key for this link."))?)
    } else {
        None
    };
    let mut asked = Crucible::new(c.ep, c.transport, "");
    asked.agent.clone_from(&c.agent);
    if let Some(o) = &owner { asked.owner_key = Some(o.key.clone()) } else { asked.session.clone_from(&c.session) }
    if let Err(mut e) = ask(&asked, &id, seen) {
        if let Some(now) = changed_to(&asked, &id, &mut e)
            && let Some(r) = all.profiles.get_mut(key)
        {
            r.pack.visibility = now;
            shared_save(dirs, &all)?;
        }
        return Err(e);
    }
    // the record goes first: a key left behind by a stop in between is put aside by the next share, while a record
    // without its key would keep the profile from ever being shared again
    all.profiles.remove(key);
    shared_save(dirs, &all)?;
    if owner.is_some() {
        ownership::forget(dirs, &c.ep.api, key);
    }
    Ok(Deleted { deleted: true })
}

/// Deletes the pack the Pack Studio source in `dir` was published as (always an account's pack). The source, its
/// profile and the versions kept on this PC stay; the next publish makes a new pack. `pack`, `seen`: as in [`delete_shared`].
pub fn delete_published(c: &Crucible, dir: &Path, pack: &str, seen: Visibility) -> Result<Deleted> {
    if publish::publishing(dir) {
        return Err(uploading());
    }
    let now = studio::read_source(dir)?.on_site().cloned().ok_or_else(|| err(ErrorCode::NotFound, "Nothing is shared here any more."))?;
    let id = now.pack;
    if id != pack {
        return Err(changed(json!({ "pack": id, "code": now.code, "visibility": now.visibility })));
    }
    if let Err(mut e) = ask(c, &id, seen) {
        if let Some(now) = changed_to(c, &id, &mut e) {
            let now = if now == "public" { Visibility::Public } else { Visibility::Link };
            studio::update_source(dir, |s| {
                if let Some(p) = &mut s.published { p.visibility = now }
                Ok(())
            })?;
        }
        return Err(e);
    }
    studio::update_source(dir, |s| {
        s.forget_published(&id);
        s.updated = crate::util::now_rfc3339();
        Ok(())
    })?;
    Ok(Deleted { deleted: true })
}

/// The call itself. Ok: the pack is gone (deleted now, or gone already: a first answer that got lost).
fn ask(c: &Crucible, id: &str, seen: Visibility) -> Result<()> {
    let by_key = c.owner_key.is_some();
    if !by_key && !c.signed_in() {
        return Err(no(ErrorCode::AuthFailed, "signedOut", "Sign in with Discord to delete this pack."));
    }
    let path = if by_key { format!("/anonymous/packs/{id}") }
        else { format!("/packs/{id}?visibility={}", if seen == Visibility::Public { "public" } else { "link" }) };
    let sent = c.request(Method::Delete, &path, None, true).and_then(|r| c.api_client()?.allow_delete().send(r));
    let resp = sent.map_err(|e| match e.code {
        ErrorCode::Network | ErrorCode::Timeout => no(ErrorCode::Network, "offline", "Kiln can't reach the site."),
        _ => e,
    })?;
    let v: Value = serde_json::from_slice(&resp.body).unwrap_or(Value::Null);
    let line = |key: &str| v[key].as_str().map(str::trim).filter(|s| !s.is_empty()).map(|s| s.chars().take(300).collect::<String>());
    match resp.status {
        200 if v["deleted"] == true => Ok(()),
        410 => Ok(()),
        401 => Err(no(ErrorCode::AuthFailed, "signedOut", "Sign in with Discord to delete this pack.")),
        403 if v["error"] == "banned" => Err(err(ErrorCode::Refused, "This account is banned on the site.").with_detail(json!({ "delete": "banned", "reason": line("reason") }))),
        403 if by_key && v["error"] == "refused" => Err(no(ErrorCode::Refused, "notThisPc", "The site does not know this PC as the one that shared this pack.")),
        403 => Err(no(ErrorCode::Refused, "refused", line("message").unwrap_or_else(|| "The site refused to delete this pack.".into()))),
        404 => Err(no(ErrorCode::NotFound, "notFound", "The site can't delete this pack now.")),
        409 => Err(changed(Value::Null)),
        429 => Err(no(ErrorCode::Busy, "busy", "The site is busy. Try again in a minute.")),
        status => Err(no(ErrorCode::Network, "later", format!("The site can't delete this pack now ({status}). Try again later."))),
    }
}

/// After `changed`: the pack's visibility as the site has it now, added to the error (the player is asked again with it).
fn changed_to(c: &Crucible, id: &str, e: &mut Error) -> Option<String> {
    if e.detail.as_ref().is_none_or(|d| d["delete"] != "changed") {
        return None;
    }
    let now = publish::pack_state(c, id).ok()?.visibility;
    e.detail = Some(json!({ "delete": "changed", "visibility": now }));
    Some(now)
}
