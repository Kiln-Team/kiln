use super::*;
use crate::manifest::{Clients, Side};
use crate::mod_package;

fn workspace() -> (TempDir, DataDirs) {
    let root = TempDir::new(&std::env::temp_dir(), "kiln-studio-data-test").unwrap();
    let dirs = DataDirs::at(root.path().join("data"));
    (root, dirs)
}

fn example() -> Draft {
    Draft {
        details: Details {
            id: "camp-gear".into(), name: "Équipement".into(), version: "1.2.3-beta.2".into(),
            author: "François".into(), description: "Supplies for camp".into(), license: "MIT".into(),
        },
        files: BTreeMap::from([
            ("content/items.json".into(), "{\n // stack sizes\n \"format\":1, \"items\":{\"*\":{\"maxStackSize\":999}}\n}".into()),
            ("content/changes.json".into(), r#"{"format":1,"registry":{"alter":[{"registry":"balance","select":{"id":"game:balance"},"field":"levelCap","op":60}]}}"#.into()),
        ]),
    }
}

#[test]
fn standalone_round_trip_through_library_reader() {
    let (root, dirs) = workspace();
    let other = studio::root(&dirs).join("another-pack");
    fs::create_dir_all(&other).unwrap();
    fs::write(other.join("notes"), b"mine").unwrap();
    let first = save(&dirs, None, Draft { files: BTreeMap::new(), ..example() }).unwrap();
    assert!(list(&dirs).unwrap().iter().any(|d| d.key == first.base.key));
    assert!(export(&dirs, &first.base, root.path(), None).is_err());
    let saved = save(&dirs, Some(&first.base), example()).unwrap();
    let reopened = open(&dirs, &first.base.key).unwrap();
    assert_eq!(reopened.base.revision, saved.base.revision);
    assert_eq!(reopened.draft.files, example().files);
    assert!(reopened.lint.ok, "{}", reopened.lint.to_text());
    assert_eq!(reopened.lint.checked.len(), 3);
    let Export::Saved { file } = export(&dirs, &reopened.base, root.path(), None).unwrap() else { panic!() };
    assert_eq!(file, root.path().join("camp-gear-1.2.3-beta.2.kiln"));
    let m = mod_package::manifest(&file).unwrap();
    let d = reopened.draft.details;
    assert_eq!((m.id, m.name, m.version), (d.id, d.name, d.version));
    assert_eq!(m.authors, vec![d.author]);
    assert_eq!((m.description, m.license), (d.description, Some(d.license)));
    assert_eq!((m.side, m.clients), (Side::Both, Clients::Mod));
    assert!(m.entry_assembly.is_empty());
    let api = crate::semver::ApiRequirement::parse(&m.api_version).unwrap();
    let runtime = crate::semver::SemVersion::try_parse(crate::profile::KILN_API).unwrap();
    assert!(api.admits(&runtime, crate::semver::last_zero_api().as_ref()));
    let files: BTreeMap<_, _> = mod_package::content_files(&file, &["json"], 8, 4096).unwrap().into_iter()
        .map(|(name, bytes)| (name, String::from_utf8(bytes).unwrap())).collect();
    assert_eq!(files, reopened.draft.files);
    assert_eq!(zip::ZipArchive::new(fs::File::open(&file).unwrap()).unwrap().len(), 3);
    assert_eq!(fs::read(other.join("notes")).unwrap(), b"mine");
    assert!(!dirs.profiles().exists() && !dirs.library().exists());
    assert!(studio::list(&dirs).unwrap().is_empty());
}

#[test]
fn invalid_content_can_be_reopened_but_never_exported() {
    let (root, dirs) = workspace();
    for text in [
        "{", r#"{"format":1,}"#, r#"{"format":2}"#, r#"{"typo":{"*":{"maxStackSize":5}}}"#, r#"{"items":[]}"#,
        r#"{"items":{"*":{"maxStackSize":1,"maxStackSize":2}}}"#,
        r#"{"registry":{"alter":[{"registry":"balance","select":"*","field":"imaginaryField","op":1}]}}"#,
        r#"{"registry":{"alter":"not edits"}}"#,
    ] {
        let mut draft = example();
        draft.files.insert("content/broken.json".into(), text.into());
        let saved = save(&dirs, None, draft).unwrap();
        let reopened = open(&dirs, &saved.base.key).unwrap();
        assert_eq!(reopened.draft.files["content/broken.json"], text);
        assert!(!reopened.lint.ok, "{text}: {}", reopened.lint.to_text());
        assert!(export(&dirs, &saved.base, root.path(), None).is_err(), "{text}");
    }
    let mut empty = example();
    empty.files = BTreeMap::from([("content/empty.json".into(), r#"{"format":1,"items":{},"registry":{"add":[]}}"#.into())]);
    let project = save(&dirs, None, empty).unwrap();
    assert!(export(&dirs, &project.base, root.path(), None).is_err());
    assert!(!root.path().join("camp-gear-1.2.3-beta.2.kiln").exists());
}

#[test]
fn rejects_bad_drafts_and_keeps_other_projects_accessible() {
    let mut draft = example();
    let (_root, dirs) = workspace();
    for id in ["../unsafe", "CON", "con.txt", "native.test", "kiln", "ends.", "bad\n"] {
        draft.details.id = id.into();
        assert!(save(&dirs, None, draft.clone()).is_err(), "{id}");
    }
    for version in ["../unsafe", " 1.2.3", "1.0.0\n", "1.*", "zero"] {
        draft = example();
        draft.details.version = version.into();
        assert!(save(&dirs, None, draft.clone()).is_err(), "{version}");
    }
    for path in ["kiln.mod.json", "content/../x.json", "content/test.dll", "content/aux.json", "content/ITEMS.json", "content/unused.jsonc"] {
        draft = example();
        draft.files.insert(path.into(), "{}".into());
        assert!(save(&dirs, None, draft.clone()).is_err(), "{path}");
    }
    draft = example();
    draft.details.author.clear();
    assert!(save(&dirs, None, draft).is_err());
    assert!(open(&dirs, "../other").is_err());
    let ok = save(&dirs, None, example()).unwrap();
    let broken = "f".repeat(32);
    fs::write(path(&dirs, &broken).unwrap(), b"{").unwrap();
    assert!(open(&dirs, &broken).is_err());
    let rows = list(&dirs).unwrap();
    assert!(rows.iter().any(|x| x.key == broken && x.error.is_some()));
    assert!(rows.iter().any(|x| x.key == ok.base.key && x.details.is_some()));
}

#[test]
fn cancel_overwrite_and_stale_confirmations_preserve_original() {
    let (root, dirs) = workspace();
    let first = save(&dirs, None, example()).unwrap();
    let out = root.path();
    let file = out.join("camp-gear-1.2.3-beta.2.kiln");
    fs::write(&file, b"before").unwrap();
    let Export::Exists { fingerprint: initial, .. } = export(&dirs, &first.base, out, None).unwrap() else { panic!() };
    // Dismiss the overwrite prompt. Nothing has been staged in the destination.
    assert_eq!(fs::read(&file).unwrap(), b"before");
    assert_eq!(fs::read_dir(out).unwrap().count(), 2);
    fs::write(&file, b"another save").unwrap();
    assert!(export(&dirs, &first.base, out, Some(&initial)).is_err());
    let mut updated = example();
    updated.details.name = "Updated".into();
    let next = save(&dirs, Some(&first.base), updated).unwrap();
    assert!(save(&dirs, Some(&first.base), example()).is_err());
    assert!(export(&dirs, &first.base, out, None).is_err());
    assert!(export(&dirs, &next.base, Path::new("."), None).is_err());
    assert!(export(&dirs, &next.base, &out.join("missing"), None).is_err());
    assert_eq!(fs::read(&file).unwrap(), b"another save");
    let Export::Exists { fingerprint, .. } = export(&dirs, &next.base, out, None).unwrap() else { panic!() };
    assert!(matches!(export(&dirs, &next.base, out, Some(&fingerprint)), Ok(Export::Saved { .. })));
    assert_eq!(mod_package::manifest(&file).unwrap().name, "Updated");
}

#[test]
fn private_data_can_be_saved_and_repaired_but_never_exported() {
    let (root, dirs) = workspace();
    let hook = "https://discord.com/api/webhooks/1/example";
    let mut base = None;
    for text in [format!(r#"{{"format":1,"comment":"{hook}"}}"#), format!("{{\n // {hook}\n \"format\":1\n}}")] {
        let mut draft = example();
        draft.files.insert("content/notes.json".into(), text);
        let saved = save(&dirs, base.as_ref(), draft).unwrap();
        assert_eq!(open(&dirs, &saved.base.key).unwrap().base.revision, saved.base.revision);
        let error = export(&dirs, &saved.base, root.path(), None).unwrap_err();
        assert_eq!(error.code, ErrorCode::Refused, "{}", error.message);
        assert!(error.message.contains("content/notes.json"), "{}", error.message);
        assert!(!root.path().join("camp-gear-1.2.3-beta.2.kiln").exists());
        base = Some(saved.base);
    }
    let repaired = save(&dirs, base.as_ref(), example()).unwrap();
    assert!(matches!(export(&dirs, &repaired.base, root.path(), None), Ok(Export::Saved { .. })));
}

#[test]
fn a_deleted_draft_goes_to_the_backups_even_when_it_cannot_be_read() {
    let (_root, dirs) = workspace();
    let kept = save(&dirs, None, example()).unwrap().base.key;
    let gone = save(&dirs, None, example()).unwrap().base.key;
    let broken = "f".repeat(32);
    fs::write(path(&dirs, &broken).unwrap(), b"{").unwrap();
    let bytes = fs::read(path(&dirs, &gone).unwrap()).unwrap();
    delete(&dirs, &gone).unwrap();
    delete(&dirs, &broken).unwrap();
    assert_eq!(list(&dirs).unwrap().into_iter().map(|r| r.key).collect::<Vec<_>>(), [kept]);
    let backups: BTreeMap<_, _> = fs::read_dir(dirs.backups().join("studio/datapacks")).unwrap()
        .map(|e| e.unwrap()).map(|e| (e.file_name().into_string().unwrap()[..32].to_string(), fs::read(e.path()).unwrap())).collect();
    assert_eq!(backups, BTreeMap::from([(gone.clone(), bytes), (broken, b"{".to_vec())]));
    for key in [gone.as_str(), "../other", ""] {
        assert!(delete(&dirs, key).is_err(), "{key}");
    }
}
