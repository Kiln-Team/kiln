//! Kiln Shaper files on Crucible. The gallery and code reader run without credentials, so an owner's
//! hidden items cannot be displayed or downloaded via the public interface. No catalog or profile state.
mod file;
#[cfg(test)]
mod tests;

pub use file::{Preview, inspect, thumbnail};
use super::{Crucible, ownership, refusal};
use crate::net::{Method, Request};
use crate::paths::DataDirs;
use crate::{Error, ErrorCode, Result};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::path::{Path, PathBuf};
use base64::{Engine, engine::general_purpose::STANDARD};

const TAGS: &[&str] = &["house", "castle", "tower", "village", "garden", "bridge", "dungeon", "decoration", "terrain", "other"];

fn malformed() -> Error {
    Error::new(ErrorCode::Schema, "Crucible sent an invalid Blueprint.")
}

fn canonical(raw: &str) -> Result<String> {
    if raw.len() <= 40 && raw.is_ascii() {
        let s = raw.replace([' ', '\t', '\r', '\n', '-'], "").to_ascii_uppercase();
        if s.len() == 10 && s.starts_with("KS") && s[2..].bytes().all(|b| b"23456789ABCDEFGHJKMNPQRSTVWXYZ".contains(&b)) {
            return Ok(format!("KS-{}-{}", &s[2..6], &s[6..]));
        }
    }
    Err(Error::invalid("Use a Blueprint code like KS-7H2K-9M3P."))
}

#[derive(Debug, Deserialize, Serialize)]
pub struct Author { pub id: String, pub name: String }

/// Project only what is displayed. Never follow a URL from a row for pictures, links or downloads.
#[derive(Debug, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Blueprint {
    #[serde(rename = "type")] kind: String,
    pub code: String, pub name: String, pub description: String, pub author: Author, pub tags: Vec<String>,
    pub size: [u32; 3], pub cells: u32, pub prop_count: usize, pub bytes: usize, pub sha256: String,
    pub visibility: String, pub downloads: u64, pub upvotes: u64, pub updated: String,
    #[serde(default)] state: Option<String>,
    #[serde(default)] under_review: bool,
    #[serde(skip_deserializing)] pub local_owner: bool,
}

impl Blueprint {
    fn visible(&self) -> bool {
        self.kind == "blueprint" && canonical(&self.code).as_ref() == Ok(&self.code) && !self.under_review
            && matches!(self.visibility.as_str(), "link" | "public")
            && self.state.as_ref().is_none_or(|s| s == &self.visibility)
            && (22..=file::FILE).contains(&self.bytes) && self.sha256.len() == 64 && self.sha256.bytes().all(|b| b.is_ascii_hexdigit())
            && (1..=4_194_304).contains(&self.cells) && self.size.into_iter().try_fold(1u32, u32::checked_mul) == Some(self.cells)
            && self.prop_count <= 4096
    }
}

#[derive(Debug, Serialize)]
pub struct Page { pub blueprints: Vec<Blueprint>, pub more: bool, pub page: u8 }
#[derive(Deserialize)]
struct Rows { blueprints: Vec<Value>, more: bool, page: u8 }

pub fn list(c: &Crucible, words: &str, tag: &str, sort: &str, page: u8) -> Result<Page> {
    if words.encode_utf16().count() > 200 || !(1..=50).contains(&page) || (!tag.is_empty() && !TAGS.contains(&tag))
        || !matches!(sort, "" | "top" | "new" | "downloads")
    {
        return Err(Error::invalid("Invalid Blueprint search."));
    }
    let mut path = format!("/blueprints?page={page}");
    if !words.is_empty() { path.push_str(&format!("&q={}", crate::install_link::encode(words))); }
    if !tag.is_empty() { path.push_str(&format!("&tags={tag}")); }
    if !sort.is_empty() { path.push_str(&format!("&sort={sort}")); }
    let rows: Rows = c.get(&path, false)?;
    if rows.page != page || rows.blueprints.len() > 24 { return Err(malformed()); }
    // One row this launcher cannot read leaves the others on the page.
    let blueprints = rows.blueprints.into_iter().filter_map(|row| serde_json::from_value::<Blueprint>(row).ok())
        .filter(|row| row.visibility == "public" && row.visible()).collect();
    Ok(Page { blueprints, more: rows.more && page < 50, page })
}

#[derive(Deserialize)]
struct One { blueprint: Blueprint }

fn lookup(c: &Crucible, code: &str) -> Result<Blueprint> {
    let code = canonical(code)?;
    let One { blueprint } = c.get(&format!("/blueprints/{code}"), false)?;
    if !blueprint.visible() || blueprint.code != code { return Err(malformed()); }
    Ok(blueprint)
}

fn owner_id(code: &str) -> String { format!("blueprint:{code}") }

pub fn detail(c: &Crucible, dirs: &DataDirs, code: &str) -> Result<Blueprint> {
    let mut row = lookup(c, code)?;
    if row.author.id.is_empty() {
        row.local_owner = ownership::load(dirs, &c.ep.api, &owner_id(&row.code))?.is_some();
    }
    Ok(row)
}

fn bytes(c: &Crucible, code: &str, part: &str, max: usize) -> Result<Vec<u8>> {
    let url = format!("{}/blueprints/{}/{part}", c.ep.api, canonical(code)?);
    let res = c.api_client()?.send(Request::get(url).max_response(max as u64))?;
    if res.status != 200 { return Err(refusal(res.status, &res.body)); }
    Ok(res.body)
}

pub fn image(c: &Crucible, code: &str) -> Result<String> {
    let image = bytes(c, code, "thumbnail", file::PNG)?;
    file::check_png(&image)?;
    Ok(STANDARD.encode(image))
}

/// Always go through the checked, counted file endpoint. Compare with both the preview and fresh API facts.
/// The Save dialog owns the choice to replace a file. Create a temporary sibling only after every check.
pub fn save(c: &Crucible, code: &str, expected: &str, path: &Path) -> Result<()> {
    if !file::extension(path, "kschem") || path.symlink_metadata().is_ok_and(|meta| !meta.is_file()) {
        return Err(Error::invalid("Choose a .kschem destination.").with_detail(json!({"blueprint": "destination"})));
    }
    let row = lookup(c, code)?;
    let mismatch = || Error::new(ErrorCode::HashMismatch, "The Blueprint does not match its preview. Nothing was saved.");
    if expected != row.sha256 { return Err(mismatch()); }
    let bytes = bytes(c, &row.code, "file", file::FILE)?;
    let facts = file::check(&bytes).map_err(|_| mismatch())?;
    if facts.sha256 != row.sha256 || facts.bytes != row.bytes || facts.size != row.size || facts.prop_count != row.prop_count {
        return Err(mismatch());
    }
    crate::util::write_atomic_exclusive(path, &bytes)
}

#[derive(Debug, Serialize, Deserialize)]
pub struct Account { pub id: String, pub name: String, pub eligible: bool, pub banned: bool }

fn ended() -> Error { Error::new(ErrorCode::AuthFailed, "Sign in to Crucible again.") }

/// A missing or expired server session must never silently turn a named share into an anonymous one.
pub fn account(c: &Crucible) -> Result<Option<Account>> {
    if !c.signed_in() { return Ok(None); }
    #[derive(Deserialize)]
    struct Me { account: Option<Account> }
    let me: Me = c.get("/me", true)?;
    me.account.map(Some).ok_or_else(ended)
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
pub struct Share {
    pub path: PathBuf, pub sha256: String, pub thumbnail: String,
    pub name: String, pub description: String, pub tags: Vec<String>, pub visibility: String,
    pub account_id: Option<String>,
}

pub fn share(c: &Crucible, dirs: &DataDirs, data: Share) -> Result<Blueprint> {
    if data.name.trim().is_empty() || data.name.encode_utf16().count() > 100 || data.name.chars().any(char::is_control)
        || data.description.encode_utf16().count() > 2000 || data.description.chars().any(|ch| ch.is_control() && !matches!(ch, '\n' | '\r'))
        || data.tags.len() > 8 || data.tags.iter().any(|tag| !TAGS.contains(&tag.as_str()))
        || !matches!(data.visibility.as_str(), "link" | "public")
    {
        return Err(Error::invalid("Check the Blueprint's name, description, tags and visibility."));
    }
    file::check_encoded(&data.thumbnail)?;
    let original = file::original(&data.path, &data.sha256)?;
    let mut body = json!({"name": data.name.trim(), "description": data.description, "tags": data.tags, "thumbnail": data.thumbnail, "file": original});
    let me = account(c)?;
    if data.account_id.as_deref() != me.as_ref().map(|a| a.id.as_str()) { return Err(ended()); }
    if me.as_ref().is_some_and(|a| a.banned) {
        return Err(Error::new(ErrorCode::Refused, "Sharing is blocked for this account.").with_detail(json!({"blueprint": "banned"})));
    }
    if data.visibility == "public" && !me.as_ref().is_some_and(|a| a.eligible) {
        return Err(Error::new(ErrorCode::Refused, "This account cannot list publicly.").with_detail(json!({"blueprint": "gate"})));
    }
    let mut pending = None;
    let mut scoped = Crucible::new(c.ep, c.transport, "");
    let (client, route) = if me.is_some() {
        body["visibility"] = json!(data.visibility);
        (c, "/blueprints")
    } else {
        // Reserve private storage before sending. Each link gets a different key, tied to this API.
        let id = owner_id(&crate::hash::hex(&crate::util::random_bytes::<16>()?));
        let owner = ownership::Owner { pack: None, key: crate::hash::hex(&crate::util::random_bytes::<32>()?) };
        ownership::save(dirs, &c.ep.api, &id, &owner)?;
        scoped.agent.clone_from(&c.agent);
        scoped.owner_key = Some(owner.key);
        pending = Some(ownership::path(dirs, &c.ep.api, &id));
        (&scoped, "/anonymous/blueprints")
    };
    let result = client.call(Method::Post, route, Some(&body), true);
    if result.is_err() && let Some(path) = &pending { let _ = std::fs::remove_file(path); }
    let One { mut blueprint } = serde_json::from_value(result?)?;
    if !blueprint.visible() || blueprint.visibility != data.visibility || blueprint.sha256 != data.sha256
        || blueprint.author.id != data.account_id.unwrap_or_default()
    {
        return Err(malformed());
    }
    if let Some(path) = pending {
        let to = ownership::path(dirs, &c.ep.api, &owner_id(&blueprint.code));
        std::fs::rename(path, to).map_err(|e| Error::from(e).with_detail(json!({"blueprint": "owner", "code": blueprint.code})))?;
        blueprint.local_owner = true;
    }
    Ok(blueprint)
}

/// Delete an anonymous share made on this device, or one of the signed-in account's own (Crucible checks whose it is),
/// after confirmation. Never retry as a different owner.
pub fn unshare(c: &Crucible, dirs: &DataDirs, raw: &str) -> Result<()> {
    let code = canonical(raw)?;
    let id = owner_id(&code);
    let owner = ownership::load(dirs, &c.ep.api, &id)?;
    let (route, auth) = match (&owner, &c.session) {
        (Some(owner), _) => ("/anonymous/blueprints", format!("CrucibleOwner {}", owner.key)),
        (None, Some(session)) => ("/blueprints", format!("Bearer {session}")),
        (None, None) => return Err(Error::not_found("No owner key on this device.")),
    };
    let req = Request::new(Method::Delete, format!("{}{route}/{code}", c.ep.api)).header("Authorization", &auth).max_response(64 << 10);
    let res = c.api_client()?.allow_delete().send(req)?;
    if res.status != 200 { return Err(refusal(res.status, &res.body)); }
    let answer: Value = serde_json::from_slice(&res.body)?;
    if answer["deleted"] != true { return Err(malformed()); }
    if owner.is_some() { let _ = std::fs::remove_file(ownership::path(dirs, &c.ep.api, &id)); }
    Ok(())
}
