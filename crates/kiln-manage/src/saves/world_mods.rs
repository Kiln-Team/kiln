// SPDX-License-Identifier: MIT
//! The switched-off mods a world needs, for the question before Play (since 1.1.2).
//!
//! Two things have to agree before a mod is named. Kiln's record of exactly this save (`missing-gamedata` of
//! `kiln.gamedata`, Kiln.Content's GameDataMissing.Placed.cs) says which mod each placeable thing came from: every one
//! that was in the game then, placed or not. The world file says what stands in the world: each `entity_chunk*` block
//! begins with the templates its things are made from (docs/re/spawn.md). A mod with nothing standing in the world is
//! never named, and a world without a record (saved without Kiln since, or by an old one) is never spoken of.
//!
//! Read only. The world file is opened beyond its header only when the record names a switched-off mod, so whoever has
//! none switched off, or none that places things, pays for a few small reads.

use super::voxel_envelope::{Walk, open_plain, read_block, read_directory, read_u32_le, world_name};
use crate::Result;
use crate::game::GameInstall;
use crate::library::LibraryRef;
use crate::manifest::ModKind;
use crate::paths::DataDirs;
use crate::profile::Profile;
use crate::steam::SteamRoot;
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet};
use std::io::{Read, Seek, SeekFrom};
use std::path::Path;

/// A record holds the definitions of a world's things: some hundred kB with many mods.
const MAX_RECORD_BYTES: u64 = 64 * 1024 * 1024;

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct WorldNeeds {
    /// The world's own id, the same in every copy of its save.
    pub world: String,
    /// Its name as the game shows it; None: it can't be read.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub name: Option<String>,
    /// `world0.ksd`.
    pub file: String,
    /// Switched off in the profile, in the Library, and with things of theirs in this world. Never empty.
    pub mods: Vec<NeededMod>,
    /// The other switched-off mods these need to load, as `kiln/<id>` or `native/<id>`: switched on without them they would
    /// stay out of the game, and their things with them.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub also: Vec<String>,
}

/// A .NET mod: Kiln records no other kind by its id.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct NeededMod {
    pub id: String,
    pub name: String,
}

struct Save {
    world: String,
    revision: u32,
    time: u32,
}

/// A GUID as the game stores it (Windows layout), as Kiln writes it.
fn guid_text(b: &[u8; 16]) -> String {
    let hex = |part: &[u8]| part.iter().map(|x| format!("{x:02x}")).collect::<String>();
    format!("{:08x}-{:04x}-{:04x}-{}-{}", u32::from_le_bytes([b[0], b[1], b[2], b[3]]), u16::from_le_bytes([b[4], b[5]]),
            u16::from_le_bytes([b[6], b[7]]), hex(&b[8..10]), hex(&b[10..]))
}

fn header(input: &mut impl Read) -> Option<Save> {
    let mut b = [0; 36];
    input.read_exact(&mut b).ok()?;
    let world = guid_text(b[12..28].try_into().ok()?);
    (&b[..4] == b"SV2C").then_some(Save { world, revision: read_u32_le(&b, 28)?, time: read_u32_le(&b, 32)? })
}

fn json(path: &Path) -> Option<serde_json::Value> {
    let (file, md) = open_plain(path)?;
    (md.len() <= MAX_RECORD_BYTES).then(|| serde_json::from_reader(std::io::BufReader::new(file)).ok()).flatten()
}

/// The things of mods Kiln noted for exactly this save: template -> the mod's id. The same files in the same order as
/// kiln-core reads them (native/core/src/save_backup.cpp, manifest_of and record_in).
fn recorded(worlds: &Path, save: &Save) -> Option<BTreeMap<String, String>> {
    let dir = worlds.join(&save.world);
    let manifest = [format!("{:010}-{}.json", save.revision, save.time), format!("{:010}.pending.json", save.revision),
                    format!("{:010}-0.json", save.revision)]
        .iter().find_map(|name| json(&dir.join("manifests").join(name)))?;
    let sha = manifest["bundles"]["world/kiln.gamedata"]["sha256"].as_str()?;
    if sha.len() != 64 || !sha.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b)) {
        return None;
    }
    let record = json(&dir.join("blobs").join(&sha[..2]).join(format!("{sha}.json")))?;
    let placed = record["keys"]["missing-gamedata"]["Placed"].as_object()?;
    Some(placed.iter().filter_map(|(guid, seen)| Some((guid.to_ascii_lowercase(), seen["Mod"].as_str()?.to_string()))).collect())
}

/// What stands in the world: the templates of its placed things. A part that can't be read adds nothing.
fn standing(input: &mut (impl Read + Seek), size: u64) -> Option<BTreeSet<String>> {
    const PART: &[u8] = b"entity_chunk";
    let (dir_off, directory) = read_directory(input, size)?;
    let mut out = BTreeSet::new();
    for (i, entry) in directory.chunks_exact(20).enumerate() {
        let word = |at| u64::from(read_u32_le(entry, at).unwrap_or(0));
        let (name_off, off, len) = (dir_off + (i * 20) as u64 + word(0), word(8), word(12));
        let mut name = [0; PART.len()];
        if word(4) < PART.len() as u64 || off < 48 || off + len > size || input.seek(SeekFrom::Start(name_off)).is_err()
            || input.read_exact(&mut name).is_err() || name != PART || input.seek(SeekFrom::Start(off)).is_err()
        {
            continue;
        }
        out.extend(read_block(input.by_ref().take(len), 3, |_, body| {
            let mut count = [0; 2];
            body.read_exact(&mut count).ok()?;
            let mut table = vec![0; usize::from(u16::from_le_bytes(count)) * 16];
            body.read_exact(&mut table).ok()?;
            Some(table.chunks_exact(16).map(|g| guid_text(g.try_into().unwrap())).collect::<Vec<_>>())
        }).unwrap_or_default());
    }
    Some(out)
}

/// The switched-off mods of `profile` that the mods `ids` need to load, and what those need ([`WorldNeeds::also`]).
fn needed_too(dirs: &DataDirs, profile: &Profile, ids: &BTreeSet<&String>) -> Vec<String> {
    let all = || [ModKind::Kiln, ModKind::Native].into_iter().flat_map(|kind| profile.mods.list(kind).iter().map(move |m| (kind, m)));
    let mut out: Vec<String> = Vec::new();
    let mut open: Vec<_> = all().filter(|(kind, m)| *kind == ModKind::Kiln && ids.contains(&m.id)).collect();
    while let Some((kind, m)) = open.pop() {
        let r = LibraryRef { kind, id: m.id.clone(), version: m.version.clone(), hash: m.hash.clone() };
        let Ok(folder) = crate::library::path_of(dirs, &r) else { continue };
        for id in crate::profile::required_ids(kind, &folder) {
            if ids.contains(&id) || all().any(|(_, m)| m.enabled && m.id == id) {
                continue;
            }
            for (kind, m) in all().filter(|(_, m)| m.id == id) {
                let key = format!("{}/{id}", kind.as_str());
                if !out.contains(&key) {
                    out.push(key);
                    open.push((kind, m));
                }
            }
        }
    }
    out
}

/// The worlds of this game that have things in them from a mod `profile_id` has switched off.
pub fn switched_off(dirs: &DataDirs, install: &GameInstall, roots: &[SteamRoot], profile_id: &str) -> Result<Vec<WorldNeeds>> {
    let profile = crate::profile::get(dirs, profile_id)?;
    // one that is not in the Library any more can't be switched on: the Mods page says so
    let off: BTreeMap<String, String> = profile.mods.kiln.iter().filter(|m| !m.enabled).filter_map(|m| {
        let r = LibraryRef { kind: ModKind::Kiln, id: m.id.clone(), version: m.version.clone(), hash: m.hash.clone() };
        let folder = crate::library::path_of(dirs, &r).ok().filter(|p| p.is_dir())?;
        Some((m.id.clone(), crate::memory_notice::mod_display_name(dirs, &r, Some(&folder))))
    }).collect();
    let records = install.path.join(crate::paths::game::DATA).join("worlds");
    if off.is_empty() || !records.is_dir() {
        return Ok(Vec::new());
    }
    let mut out: Vec<WorldNeeds> = Vec::new();
    for path in Walk::of(&super::discover_save_dirs(install, roots, true).0).worlds() {
        let Some((mut file, md)) = open_plain(path) else { continue };
        let Some(save) = header(&mut file) else { continue };
        if out.iter().any(|w| w.world == save.world) {
            continue;
        }
        let Some(mut things) = recorded(&records, &save) else { continue };
        things.retain(|_, id| off.contains_key(id));
        if things.is_empty() || file.rewind().is_err() {
            continue;
        }
        let Some(here) = standing(&mut file, md.len()) else { continue };
        let ids: BTreeSet<&String> = things.iter().filter(|(guid, _)| here.contains(*guid)).map(|(_, id)| id).collect();
        if !ids.is_empty() {
            out.push(WorldNeeds {
                world: save.world,
                name: world_name(path),
                file: path.file_name().unwrap_or_default().to_string_lossy().into_owned(),
                also: needed_too(dirs, &profile, &ids),
                mods: ids.into_iter().map(|id| NeededMod { id: id.clone(), name: off[id].clone() }).collect(),
            });
        }
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::super::voxel_envelope::tests::{build_s2bh, build_sv2c, build_world_metadata};
    use super::*;
    use crate::game::{GameKind, PathMode, Platform};
    use crate::profile::ProfileMod;
    use std::path::PathBuf;

    const WORLD: &str = "6f1c2a3b-0000-4000-8000-00000000000a";
    const CHAIR: &str = "11111111-2222-4333-8444-555555555555";
    const LAMP: &str = "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";
    const SHA: &str = "ab00000000000000000000000000000000000000000000000000000000000000";

    fn bytes(guid: &str) -> [u8; 16] {
        let hex: Vec<u8> = guid.replace('-', "").as_bytes().chunks(2).map(|c| u8::from_str_radix(std::str::from_utf8(c).unwrap(), 16).unwrap()).collect();
        let mut b: [u8; 16] = hex.try_into().unwrap();
        b[..4].reverse();
        b[4..6].reverse();
        b[6..8].reverse();
        b
    }

    struct Fx {
        root: PathBuf,
        dirs: DataDirs,
        install: GameInstall,
        profile: String,
    }

    impl Drop for Fx {
        fn drop(&mut self) {
            let _ = std::fs::remove_dir_all(&self.root);
        }
    }

    fn put(path: PathBuf, data: impl AsRef<[u8]>) {
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        std::fs::write(path, data).unwrap();
    }

    impl Fx {
        /// A game and a profile with "More Chairs" (needs "Wood", which needs "Tools") and "Lamps" (would like "Glow"), all on.
        fn new(tag: &str) -> Self {
            let root = std::env::temp_dir().join(format!("kiln-world-mods-{tag}-{}", std::process::id()));
            let _ = std::fs::remove_dir_all(&root);
            let install = GameInstall {
                id: "fixture".into(), kind: GameKind::Client, path: root.join("game"), exe: "enshrouded.exe".into(),
                app_id: crate::CLIENT_APP_ID, library: None, platform: Platform::Proton, prefix: Some(root.join("pfx")),
                build_id: None, exe_sha256: None, steam_flavor: None, path_mode: PathMode::Native, source: "manual".into(),
            };
            std::fs::create_dir_all(&install.path).unwrap();
            let dirs = DataDirs::at(root.join("data"));
            let mut profile = crate::profile::create(&dirs, "Mine", None).unwrap();
            for (id, name, needs) in [("tester.chairs", "More Chairs", r#""tester.wood":"*""#), ("tester.lamps", "Lamps", r#""tester.glow":{"version":"*","optional":true}"#),
                                      ("tester.wood", "Wood", r#""tester.tools":"*""#), ("tester.tools", "Tools", ""), ("tester.glow", "Glow", "")] {
                let src = root.join("src").join(id);
                put(src.join("kiln.mod.json"), format!(
                    r#"{{"id":"{id}","name":"{name}","version":"1.0.0","apiVersion":"0.2","entryAssembly":"M.dll","side":"both","dependencies":{{{needs}}}}}"#));
                put(src.join("M.dll"), id);
                let r = crate::library::import(&dirs, &[src], &mut crate::task::NoProgress).unwrap().imported.remove(0);
                profile.mods.kiln.push(ProfileMod { id: r.id, version: r.version, hash: r.hash, enabled: true });
            }
            let profile = crate::profile::save(&dirs, &profile).unwrap().id;
            Self { root, dirs, install, profile }
        }

        fn switch(&self, id: &str, on: bool) {
            let mut p = crate::profile::get(&self.dirs, &self.profile).unwrap();
            p.mods.kiln.iter_mut().find(|m| m.id == id).unwrap().enabled = on;
            crate::profile::save(&self.dirs, &p).unwrap();
        }

        /// `world0.ksd` at `revision`, with one of each of `things` placed in it.
        fn world(&self, revision: u32, things: &[&str]) {
            let mut table = (things.len() as u16).to_le_bytes().to_vec();
            things.iter().for_each(|g| table.extend(bytes(g)));
            table.extend([7; 40]); // the things themselves: not read
            let mut b = build_sv2c(&[("world_metadata", build_world_metadata("Embervale", false)),
                                     ("entity_chunk00", build_s2bh(3, 24, &2u16.to_le_bytes(), false)), // cut off: adds nothing
                                     ("entity_chunk01", build_s2bh(3, 24, &table, true))]);
            b[12..28].copy_from_slice(&bytes(WORLD));
            b[28..32].copy_from_slice(&revision.to_le_bytes());
            b[32..36].copy_from_slice(&1_700_000_000u32.to_le_bytes());
            put(self.root.join(format!("steam/userdata/123/{}/remote/world0.ksd", crate::CLIENT_APP_ID)), b);
        }

        /// Kiln's record of the save `revision`: both mods' things were in the game.
        fn record(&self, revision: u32) {
            let dir = self.install.path.join("kiln/data/worlds").join(WORLD);
            put(dir.join(format!("manifests/{revision:010}-1700000000.json")),
                format!(r#"{{"bundles":{{"world/kiln.gamedata":{{"sha256":"{SHA}"}}}}}}"#));
            put(dir.join(format!("blobs/ab/{SHA}.json")), format!(
                r#"{{"keys":{{"missing-gamedata":{{"Placed":{{"{CHAIR}":{{"Name":"chair","Mod":"tester.chairs"}},"{LAMP}":{{"Name":"lamp","Mod":"tester.lamps"}},"{WORLD}":{{"Name":"native"}}}}}}}}}}"#));
        }

        fn ask(&self) -> Vec<WorldNeeds> {
            let roots = [SteamRoot { path: self.root.join("steam"), flavor: crate::steam::SteamFlavor::Native }];
            switched_off(&self.dirs, &self.install, &roots, &self.profile).unwrap()
        }
    }

    #[test]
    fn a_switched_off_mod_is_named_only_when_its_things_stand_in_the_world() {
        let f = Fx::new("named");
        f.world(7, &[LAMP, CHAIR]);
        f.record(7);
        assert_eq!(f.ask(), [], "nothing is switched off");

        f.switch("tester.chairs", false);
        let needs = f.ask();
        assert_eq!(needs, [WorldNeeds { world: WORLD.into(), name: Some("Embervale".into()), file: "world0.ksd".into(),
            mods: vec![NeededMod { id: "tester.chairs".into(), name: "More Chairs".into() }], also: vec![] }]);

        // in the game at that save, but nothing of it was ever placed: not needed
        f.world(7, &[LAMP]);
        assert_eq!(f.ask(), []);
        f.switch("tester.lamps", false);
        assert_eq!(f.ask()[0].mods, [NeededMod { id: "tester.lamps".into(), name: "Lamps".into() }]);
    }

    #[test]
    fn what_a_needed_mod_needs_itself_is_switched_on_with_it_and_nothing_else() {
        let f = Fx::new("needs");
        f.world(7, &[LAMP, CHAIR]);
        f.record(7);
        for id in ["tester.chairs", "tester.wood", "tester.tools", "tester.glow"] {
            f.switch(id, false);
        }
        assert_eq!(f.ask()[0].mods.iter().map(|m| m.id.as_str()).collect::<Vec<_>>(), ["tester.chairs"]);
        assert_eq!(f.ask()[0].also, ["kiln/tester.wood", "kiln/tester.tools"]);
        // one that is on already is left alone, with what it needs
        f.switch("tester.wood", true);
        assert!(f.ask()[0].also.is_empty());
        // one that only likes another to be there does not need it
        f.switch("tester.chairs", true);
        f.switch("tester.lamps", false);
        assert_eq!((f.ask()[0].mods[0].id.as_str(), f.ask()[0].also.len()), ("tester.lamps", 0));
    }

    #[test]
    fn a_world_kiln_knows_nothing_about_is_never_spoken_of() {
        let f = Fx::new("silent");
        f.switch("tester.chairs", false);
        f.world(8, &[CHAIR]);
        assert_eq!(f.ask(), [], "no record at all");
        // the game saved the world without Kiln since: the record is of an older save
        f.record(7);
        assert_eq!(f.ask(), []);
        f.record(8);
        assert_eq!(f.ask().len(), 1);
        // a record that can't be read
        put(f.install.path.join(format!("kiln/data/worlds/{WORLD}/blobs/ab/{SHA}.json")), "{");
        assert_eq!(f.ask(), []);
        f.record(8);
        // no longer in the Library: it can't be switched on
        std::fs::remove_dir_all(f.dirs.library()).unwrap();
        assert_eq!(f.ask(), []);
    }
}
