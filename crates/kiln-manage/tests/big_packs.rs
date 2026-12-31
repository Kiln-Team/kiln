//! Packs that hold a mod over 512 MiB: saved, checked, installed, updated and put on a server; and a save that is
//! cancelled or has no room on the disk leaves the earlier pack alone and nothing of its own behind.
#![cfg(feature = "zip")]

use kiln_manage::library;
use kiln_manage::modpack::ModpackSource;
use kiln_manage::modpack::pack::{self, BuildRequest, InstallRequest, UpdateRequest};
use kiln_manage::paths::DataDirs;
use kiln_manage::profile::{self, ProfileMod};
use kiln_manage::task::{NoProgress, Progress};
use kiln_manage::{ErrorCode, hash};
use std::collections::BTreeMap;
use std::io::Write;
use std::path::{Path, PathBuf};

struct Tmp(PathBuf);
impl Drop for Tmp {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}
fn tmp(tag: &str) -> Tmp {
    let p = std::env::temp_dir().join(format!("km-big-packs-{tag}-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&p);
    std::fs::create_dir_all(&p).unwrap();
    Tmp(p.canonicalize().unwrap())
}

/// A `.kiln` package with one stored asset of `mib` MiB.
fn package(out: &Path, version: &str, mib: usize) {
    let mut z = zip::ZipWriter::new(std::io::BufWriter::new(std::fs::File::create(out).unwrap()));
    let stored = zip::write::SimpleFileOptions::default().compression_method(zip::CompressionMethod::Stored);
    z.start_file("kiln.mod.json", stored).unwrap();
    z.write_all(format!(r#"{{"id":"large","name":"Large","version":"{version}","apiVersion":"0.2","entryAssembly":"M.dll","side":"both"}}"#).as_bytes()).unwrap();
    z.start_file("M.dll", stored).unwrap();
    z.write_all(b"MZ-placeholder").unwrap();
    z.start_file("assets/data.bin", stored).unwrap();
    let block = vec![version.len() as u8 + mib as u8; 1 << 20];
    for _ in 0..mib {
        z.write_all(&block).unwrap();
    }
    z.finish().unwrap();
}

/// A profile whose one mod is `large`, `mib` MiB.
fn creator(dirs: &DataDirs, t: &Path, version: &str, mib: usize) -> profile::Profile {
    let file = t.join(format!("large-{version}.kiln"));
    package(&file, version, mib);
    let known = profile::list(dirs).unwrap().into_iter().find(|p| p.name == "Big run").map(|p| profile::get(dirs, &p.id).unwrap());
    let mut p = known.unwrap_or_else(|| profile::create(dirs, "Big run", None).unwrap());
    let r = library::import(dirs, &[file], &mut NoProgress).unwrap();
    assert!(r.skipped.is_empty(), "{:?}", r.skipped);
    let m = &r.imported[0];
    p.mods.kiln = vec![ProfileMod { id: m.id.clone(), version: m.version.clone(), hash: m.hash.clone(), enabled: true }];
    profile::save(dirs, &p).unwrap()
}

fn request(p: &profile::Profile, version: &str) -> BuildRequest {
    BuildRequest { profile: p.id.clone(), version: version.into(), ..Default::default() }
}

fn source(b: &pack::BuiltPack) -> ModpackSource {
    ModpackSource::Path { path: b.file.clone(), sha256: Some(b.sha256.clone()) }
}

/// The sha256 of the one `.kiln` under `dir`.
fn kiln_in(dir: &Path) -> String {
    let mut found = Vec::new();
    let mut todo = vec![dir.to_path_buf()];
    while let Some(d) = todo.pop() {
        for e in std::fs::read_dir(d).unwrap().flatten() {
            let p = e.path();
            if p.is_dir() { todo.push(p) } else if p.extension().is_some_and(|x| x == "kiln") { found.push(p) }
        }
    }
    assert_eq!(found.len(), 1, "{found:?}");
    hash::sha256_file(&found[0]).unwrap().0
}

fn names(dir: &Path) -> Vec<String> {
    let mut v: Vec<String> = std::fs::read_dir(dir).unwrap().flatten().map(|e| e.file_name().to_string_lossy().into_owned()).collect();
    v.sort();
    v
}

#[test]
fn a_pack_with_a_mod_over_512_mib_goes_all_the_way() {
    let t = tmp("whole");
    let (a, b) = (DataDirs { root: t.0.join("a") }, DataDirs { root: t.0.join("b") });
    let out = t.0.join("out");
    let p = creator(&a, &t.0, "1.0.0", 520);
    let v1 = pack::build(&a, &request(&p, "1.0.0"), &out, &mut NoProgress).unwrap();
    let api = ">=0.2.0";
    assert!(v1.size > 520 << 20);
    assert_eq!(v1.index.kiln.as_deref(), Some(">=0.2.0-dev.33.43"));
    assert_eq!(v1.index.api.as_deref(), Some(api));
    assert_eq!(pack::verify(&v1.file, Some(&v1.sha256)).unwrap(), v1.index);
    assert_eq!(names(&out), [v1.file.file_name().unwrap().to_str().unwrap()]);

    let req = InstallRequest { source: source(&v1), consent: true, allow_http: false, name: None, optional: BTreeMap::new(), activate: None };
    let got = pack::install(&b, None, &req, &mut NoProgress).unwrap();
    assert_eq!(got.imported.len(), 1);
    assert_eq!(kiln_in(&library::path_of(&b, &got.imported[0]).unwrap()), hash::sha256_file(&t.0.join("large-1.0.0.kiln")).unwrap().0);

    let p = creator(&a, &t.0, "1.1.0", 530);
    let v2 = pack::build(&a, &request(&p, "1.1.0"), &out, &mut NoProgress).unwrap();
    assert_eq!(v2.index.kiln.as_deref(), Some(">=0.2.0-dev.33.43"));
    assert_eq!(v2.index.api.as_deref(), Some(api));
    let up = UpdateRequest { profile: got.profile.id.clone(), source: source(&v2), consent: true, allow_http: false, optional: BTreeMap::new(),
        resolve: BTreeMap::new(), all: None, drop: vec![] };
    let r = pack::update(&b, &up, &mut NoProgress).unwrap();
    assert_eq!(r.profile.mods.kiln[0].version, "1.1.0");

    let server = t.0.join("server");
    std::fs::create_dir_all(server.join("kiln/mods")).unwrap();
    std::fs::write(server.join("enshrouded_server.json"), br#"{ "name": "Isles", "queryPort": 15637 }"#).unwrap();
    let inst = kiln_manage::server::instance::steam_instance("big-pack-test", &server, None);
    let sreq: pack::ServerInstallRequest = serde_json::from_value(serde_json::json!({ "source": source(&v2), "consent": true })).unwrap();
    pack::install_server(&b, &inst, &sreq, &mut NoProgress).unwrap();
    assert_eq!(kiln_in(&server.join("kiln/mods")), hash::sha256_file(&t.0.join("large-1.1.0.kiln")).unwrap().0);
}

/// Exercise the compressed-size decision without tripping any single-file or expanded-size limit.
#[test]
#[ignore = "writes a 2250 MiB pack and unpacks it again, needs 8 GiB of free scratch space"]
fn a_pack_over_two_gib_asks_for_33_43() {
    use kiln_manage::modpack::check::{self, CheckOptions, Input};
    use kiln_manage::semver::{SemVersion, VersionRange};

    let t = tmp("packed-size");
    let dirs = DataDirs::at(t.0.join("data"));
    let mut p = profile::create(&dirs, "Packed size", None).unwrap();
    // Repeating a pseudorandom MiB stays outside Deflate's 32 KiB window.
    let mut block = vec![0u8; 1 << 20];
    let mut state = 0x4a76_ee31_d609_803bu64;
    for i in 0..5 {
        let id = format!("asset{i}");
        let src = t.0.join(&id);
        std::fs::create_dir_all(src.join("assets")).unwrap();
        std::fs::write(src.join("kiln.mod.json"), format!(
            r#"{{"id":"{id}","name":"{id}","version":"1.0.0","apiVersion":"0.2","side":"both","clients":"mod"}}"#)).unwrap();
        for chunk in block.chunks_exact_mut(8) {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            chunk.copy_from_slice(&state.to_le_bytes());
        }
        let mut f = std::fs::File::create(src.join("assets/data.bin")).unwrap();
        for _ in 0..450 { f.write_all(&block).unwrap(); }
        drop(f);
        let r = library::import(&dirs, std::slice::from_ref(&src), &mut NoProgress).unwrap();
        assert_eq!(r.imported.len(), 1, "{:?}", r.skipped);
        let m = &r.imported[0];
        p.mods.kiln.push(ProfileMod { id: m.id.clone(), version: m.version.clone(), hash: m.hash.clone(), enabled: true });
        std::fs::remove_dir_all(src).unwrap();
    }
    profile::save(&dirs, &p).unwrap();
    let out = t.0.join("out");
    let mut copied = false;
    let built = pack::build(&dirs, &request(&p, "1.0.0"), &out, &mut |_: Option<f32>, msg: &str| {
        copied |= msg.starts_with("Finishing pack (");
    }).unwrap();
    assert!(copied);
    assert!(built.size > 2 << 30);
    assert_eq!(built.file.metadata().unwrap().len(), built.size);
    let ix = pack::verify(&built.file, Some(&built.sha256)).unwrap();
    assert_eq!(ix, built.index);
    assert_eq!(ix.mods.len(), 5);
    assert_eq!(ix.kiln.as_deref(), Some(">=0.2.0-dev.33.43"));
    let range = VersionRange::parse(ix.kiln.as_deref().unwrap()).unwrap();
    assert!(!range.satisfies(&SemVersion::parse("0.2.0-dev.33.42").unwrap()));
    assert!(range.satisfies(&SemVersion::parse("0.2.0-dev.33.43").unwrap()));
    let work = t.0.join("check");
    let mut opts = CheckOptions { work: Some(work.clone()), kiln: Some("0.2.0-dev.33.43".into()), ..Default::default() };
    opts.lint.no_catalog = true;
    let report = check::check(Input::Pack(&built.file), &opts).unwrap();
    assert!(report.ok && report.complete, "{:?}", report.findings);
    assert_eq!(report.mods.len(), 5);
    assert!(names(&work).is_empty());
    assert_eq!(names(&out), [built.file.file_name().unwrap().to_str().unwrap()]);
    println!("{} bytes, sha256 {}, kiln {}, {} mods, {} errors, staging clean",
        built.size, built.sha256, ix.kiln.unwrap(), report.mods.len(), report.summary.errors);
}

#[test]
fn a_broken_kiln_in_a_disabled_folder_mod_does_not_block_packing() {
    let t = tmp("broken-inner");
    let dirs = DataDirs::at(t.0.join("data"));
    let mut p = creator(&dirs, &t.0, "1.0.0", 0);
    let src = t.0.join("loose");
    std::fs::create_dir_all(src.join("assets")).unwrap();
    std::fs::write(src.join("kiln.mod.json"), r#"{"id":"loose","name":"Loose","version":"1.0.0","apiVersion":"0.2","side":"both"}"#).unwrap();
    std::fs::write(src.join("assets/broken.KILN"), b"broken").unwrap();
    let r = library::import(&dirs, &[src], &mut NoProgress).unwrap();
    let m = &r.imported[0];
    p.mods.kiln.push(ProfileMod { id: m.id.clone(), version: m.version.clone(), hash: m.hash.clone(), enabled: false });
    profile::save(&dirs, &p).unwrap();
    let built = pack::build(&dirs, &request(&p, "1.0.0"), &t.0.join("out"), &mut NoProgress).unwrap();
    let ix = pack::verify(&built.file, Some(&built.sha256)).unwrap();
    assert_eq!(ix.kiln.as_deref(), Some(">=0.2.0-dev"));
    assert!(ix.mods[0].content_hash.is_some());
    assert!(ix.mods[1].content_hash.is_none());
    assert_eq!((ix.mods[1].dep, ix.mods[1].default), (pack::Dep::Optional, Some(false)));
}

/// Stops the task once it says `at`.
struct StopAt { at: &'static str, seen: bool }
impl Progress for StopAt {
    fn report(&mut self, _: Option<f32>, message: &str) {
        self.seen |= message.starts_with(self.at);
    }
    fn canceled(&self) -> bool {
        self.seen
    }
}

#[test]
fn a_save_that_is_cancelled_or_has_no_room_keeps_the_earlier_pack() {
    let t = tmp("stopped");
    let dirs = DataDirs { root: t.0.join("data") };
    let out = t.0.join("out");
    let p = creator(&dirs, &t.0, "1.0.0", 24);
    let first = pack::build(&dirs, &request(&p, "1.0.0"), &out, &mut NoProgress).unwrap();
    assert_eq!(first.index.kiln.as_deref(), Some(">=0.2.0-dev"));
    assert_eq!(first.index.api.as_deref(), Some(">=0.2.0"));
    let before = names(&out);
    let same = || {
        assert_eq!(names(&out), before);
        assert_eq!(hash::sha256_file(&first.file).unwrap().0, first.sha256);
    };
    // the same pack name again, now with another mod in it
    let p = creator(&dirs, &t.0, "1.1.0", 32);
    for at in ["Packing (", "checking the pack"] {
        let mut stop = StopAt { at, seen: false };
        let e = pack::build(&dirs, &request(&p, "1.0.0"), &out, &mut stop).unwrap_err();
        assert!(stop.seen, "{at}");
        assert_eq!(e.code, ErrorCode::Canceled, "{at}: {e:?}");
        same();
    }
    // 64 MiB and the margin (5 % and 256 MiB) are more than that
    let p = creator(&dirs, &t.0, "1.2.0", 64);
    kiln_manage::fetch::with_free_space_for_tests(Some(300 << 20), || {
        let e = pack::build(&dirs, &request(&p, "1.0.0"), &out, &mut NoProgress).unwrap_err();
        let d = e.detail.as_ref().expect("the sizes");
        assert_eq!(d["freeBytes"], 300 << 20, "{e:?}");
        assert!(d["neededBytes"].as_u64().unwrap() > 300 << 20);
        same();
    });
    let again = pack::build(&dirs, &request(&p, "1.0.0"), &out, &mut NoProgress).unwrap();
    assert_eq!(again.file, first.file);
    assert_ne!(again.sha256, first.sha256);
    assert_eq!(names(&out), before);
}

#[test]
fn pack_review_rejects_an_index_cut_off_after_valid_json() {
    let t = tmp("cut-index");
    let dirs = DataDirs { root: t.0.join("data") };
    let p = creator(&dirs, &t.0, "1.0.0", 0);
    let first = pack::build(&dirs, &request(&p, "1.0.0"), &t.0, &mut NoProgress).unwrap();
    let mut old = zip::ZipArchive::new(std::fs::File::open(&first.file).unwrap()).unwrap();
    let bad = t.0.join("truncated.kilnpack");
    let mut z = zip::ZipWriter::new(std::fs::File::create(&bad).unwrap());
    z.start_file("kiln-modpack.json", zip::write::SimpleFileOptions::default()).unwrap();
    let mut index = serde_json::to_vec(&first.index).unwrap();
    index.resize(4 << 20, b' ');
    index.push(b'!');
    z.write_all(&index).unwrap();
    for i in 1..old.len() { z.raw_copy_file(old.by_index(i).unwrap()).unwrap(); }
    z.finish().unwrap();
    let error = pack::verify(&bad, None).unwrap_err();
    assert!(error.message.contains("4 MiB"), "{error}");
    assert!(pack::peek_format(&bad).is_err());
}

#[test]
fn pack_review_archive_leaves_an_unrelated_temp_file_alone() {
    let t = tmp("archive");
    let dirs = DataDirs { root: t.0.join("data") };
    let p = creator(&dirs, &t.0, "1.0.0", 0);
    let m = &p.mods.kiln[0];
    let r = library::LibraryRef { kind: kiln_manage::manifest::ModKind::Kiln, id: m.id.clone(), version: m.version.clone(), hash: m.hash.clone() };
    let out = t.0.join("archive.zip");
    let unrelated = kiln_manage::util::with_suffix(&out, ".tmp");
    std::fs::write(&unrelated, b"unrelated").unwrap();
    pack::mod_archive(&dirs, &r, &out).unwrap();
    assert_eq!(std::fs::read(unrelated).unwrap(), b"unrelated");
}

#[test]
fn pack_review_reclaims_only_marked_abandoned_staging() {
    let t = tmp("abandoned");
    let dirs = DataDirs { root: t.0.join("data") };
    let p = creator(&dirs, &t.0, "1.0.0", 0);
    let out = t.0.join("out");
    let stale = out.join(".kiln-pack-0123456789abcdef0123456789abcdef");
    let other = out.join(".kiln-pack-fedcba9876543210fedcba9876543210");
    for path in [&stale, &other] {
        std::fs::create_dir_all(path).unwrap();
        std::fs::write(path.join("partial"), b"waiting").unwrap();
    }
    let marker = kiln_manage::util::with_suffix(&stale, ".kiln-scratch");
    std::fs::write(&marker, stale.file_name().unwrap().as_encoded_bytes()).unwrap();
    let live = std::fs::File::options().read(true).write(true).open(&marker).unwrap();
    live.lock().unwrap();
    pack::build(&dirs, &request(&p, "1.0.0"), &out, &mut NoProgress).unwrap();
    assert!(stale.join("partial").exists());
    drop(live);
    pack::build(&dirs, &request(&p, "1.0.0"), &out, &mut NoProgress).unwrap();
    assert!(!stale.exists() && !marker.exists());
    assert!(other.join("partial").exists());
}

#[test]
fn pack_review_rejects_duplicate_parts_before_raw_copy() {
    let t = tmp("duplicate-part");
    let dirs = DataDirs { root: t.0.join("creator") };
    let p = creator(&dirs, &t.0, "1.0.0", 0);
    let mut ix = pack::build(&dirs, &request(&p, "1.0.0"), &t.0.join("out"), &mut NoProgress).unwrap().index;
    let path = t.0.join("part.zip");
    let m = &p.mods.kiln[0];
    let r = library::LibraryRef { kind: kiln_manage::manifest::ModKind::Kiln, id: m.id.clone(), version: m.version.clone(), hash: m.hash.clone() };
    let mut part = pack::mod_archive(&dirs, &r, &path).unwrap();
    let mut bytes = std::fs::read(&path).unwrap();
    let end = bytes.len() - 22;
    let start = u32::from_le_bytes(bytes[end+16..end+20].try_into().unwrap()) as usize;
    let mut eocd = bytes.split_off(end);
    let count = u16::from_le_bytes(eocd[10..12].try_into().unwrap()) * 2;
    bytes.extend_from_within(start..);
    eocd[8..10].copy_from_slice(&count.to_le_bytes());
    eocd[10..12].copy_from_slice(&count.to_le_bytes());
    eocd[12..16].copy_from_slice(&((bytes.len() - start) as u32).to_le_bytes());
    bytes.extend(eocd);
    std::fs::write(&path, &bytes).unwrap();
    part.sha256 = hash::sha256_hex(&bytes);
    part.size = bytes.len() as u64;
    let archives = BTreeMap::from([(part.sha256.clone(), path)]);
    ix.mods[0].file = Some(part);
    // The standalone checker also rebuilds stored packs by raw copy.
    use kiln_manage::modpack::check::{self, Input};
    let index = t.0.join("index.json");
    std::fs::write(&index, serde_json::to_vec(&ix).unwrap()).unwrap();
    std::fs::write(t.0.join(hash::sha256_hex(&bytes)), &bytes).unwrap();
    let report = check::check(Input::Stored { index: &index, files: &t.0 }, &Default::default()).unwrap();
    assert!(report.findings.iter().any(|f| f.message.contains("duplicate")), "{:?}", report.findings);
    let out = t.0.join("restored.kilnpack");
    std::fs::write(&out, b"previous").unwrap();
    let dest = DataDirs { root: t.0.join("reader") };
    let result = pack::assemble(&dest, &ix, &archives, &BTreeMap::new(), &out);
    let error = result.unwrap_err();
    assert!(error.message.contains("duplicate"), "{error}");
    assert_eq!(std::fs::read(out).unwrap(), b"previous");
}

#[test]
fn layer_preview_requires_a_complete_entry_and_bounds_loose_files() {
    use kiln_manage::modpack::layers;
    let t = tmp("layer-size");
    let path = t.0.join("layer.zip");
    let mut w = zip::ZipWriter::new(std::fs::File::create(&path).unwrap());
    w.start_file("layer/content/a.json", zip::write::SimpleFileOptions::default()).unwrap();
    w.write_all(b"{}").unwrap();
    drop(w.finish().unwrap());
    assert_eq!(pack::layer_files_in(&path).unwrap().len(), 1);
    let mut bytes = std::fs::read(&path).unwrap();
    let central = bytes.windows(4).rposition(|w| w == b"PK\x01\x02").unwrap();
    bytes[central + 24..central + 28].copy_from_slice(&3u32.to_le_bytes());
    std::fs::write(&path, bytes).unwrap();
    assert!(pack::layer_files_in(&path).is_err());

    std::fs::create_dir(t.0.join("content")).unwrap();
    std::fs::File::create(t.0.join("content/a.json")).unwrap().set_len(layers::MAX_LOCAL_FILE as u64 + 1).unwrap();
    assert!(layers::content_files(&t.0).is_err());
}
