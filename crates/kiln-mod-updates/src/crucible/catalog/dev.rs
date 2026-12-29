//! The mod site on this machine (development and the end-to-end test): `KILN_CRUCIBLE_DEV`'s parts `catalog=<base64
//! public key>` and `catalog-api=http://localhost:<port>/api/v1`, beside the parts of [`crate::crucible::dev`]. The
//! service tells its sites apart by the host name, so the mod site answers as `localhost` where packs answer as
//! `127.0.0.1`. The launcher reads this only where it reads the rest of the variable (debug builds and `crucible-dev`).

use super::keys::{CATALOG_KINDS, Kind, Trusted};
use crate::crucible::sign::PublicKey;
use crate::crucible::dev::{self, Local, LocalTransport};
use crate::{Error, Result};

const API_HOST: &str = "mods.crucible.test";

/// Where a [`super::Client`] asks instead of the real hosts, and whom it believes there.
#[derive(Debug, Clone)]
pub struct Elsewhere {
    pub(super) api: String,
    /// The file host's name, and the address pictures start with.
    pub(super) cdn_host: String,
    pub(super) pictures: String,
    /// (from, to) origins: the service's own addresses turned into the made-up https hosts the transport knows.
    pub(super) rewrites: Vec<(String, String)>,
    pub(super) keys: Vec<Trusted>,
}

/// None: the spec names no mod site. Loopback only, as the rest of the spec.
pub fn from_spec(spec: &str) -> Result<Option<(Elsewhere, LocalTransport)>> {
    let part = |name: &str| spec.split([' ', ';']).filter_map(|p| p.split_once('=')).find(|(k, _)| *k == name).map(|(_, v)| v.to_string());
    let (Some(key), Some(api)) = (part("catalog"), part("catalog-api")) else { return Ok(None) };
    let (ep, transport) = dev::from_spec(spec)?;
    let bad = || Error::invalid("KILN_CRUCIBLE_DEV: catalog-api is http://localhost:<port>/api/v1");
    let rest = api.strip_prefix("http://").ok_or_else(bad)?;
    let (auth, path) = rest.split_at(rest.find('/').unwrap_or(rest.len()));
    let port: u16 = auth.strip_prefix("localhost:").and_then(|p| p.parse().ok()).ok_or_else(bad)?;
    let transport = transport.and(Local { host: API_HOST.into(), addr: ([127, 0, 0, 1], port).into(), host_header: auth.into() })?;
    let catalog = Trusted { key: PublicKey::from_base64(&key)?, kinds: CATALOG_KINDS.to_vec() };
    // as in a shipped build: each key signs its own kinds, and a catalog file under the pack key is refused
    let packs = ep.keys.iter().map(|k| Trusted { key: k.clone(), kinds: vec![Kind::Pack, Kind::Blueprint] });
    let mut rewrites = ep.rewrites.clone();
    rewrites.push((format!("http://{auth}"), format!("https://{API_HOST}")));
    let elsewhere = Elsewhere {
        api: format!("https://{API_HOST}{}", path.trim_end_matches('/')),
        cdn_host: crate::net::policy::parse_url(&ep.cdn)?.host,
        pictures: format!("{}/im/", ep.cdn),
        rewrites,
        keys: packs.chain([catalog]).collect(),
    };
    Ok(Some((elsewhere, transport)))
}
