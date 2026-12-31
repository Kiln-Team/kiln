use super::*;
use crate::crucible::Endpoints;
use crate::net::fake::{FakeTransport, Reply};
use std::io::Write;

const CODE: &str = "KS-7H2K-9M3P";
const API: &str = "https://fixture.example/api/v1";

struct Fixture {
    ep: Endpoints, http: FakeTransport, dirs: DataDirs, path: PathBuf, png: Vec<u8>, bytes: Vec<u8>,
}
impl Drop for Fixture {
    fn drop(&mut self) { let _ = std::fs::remove_dir_all(&self.dirs.root); }
}

fn build(header: &Value) -> Vec<u8> {
    let mut bytes = b"KSCHEM\r\n\x01\0\0\0".to_vec();
    let json = header.to_string();
    bytes.extend((json.len() as u32).to_le_bytes());
    bytes.extend(json.as_bytes());
    let mut zipper = flate2::write::DeflateEncoder::new(Vec::new(), flate2::Compression::default());
    zipper.write_all(&[1u8, 255, 2, 255]).unwrap();
    let data = zipper.finish().unwrap();
    bytes.extend((data.len() as u32).to_le_bytes());
    bytes.extend(data);
    bytes
}

impl Fixture {
    fn new() -> Self {
        let mut png = Vec::new();
        let mut encoder = png::Encoder::new(&mut png, 1, 1);
        encoder.set_color(png::ColorType::Rgb);
        encoder.write_header().unwrap().write_image_data(&[75, 85, 123]).unwrap();
        let bytes = build(&json!({"format":"kiln.schematic","version":1,"size":[1,2,1],"anchor":[0,1,0],"cellSize":0.5,
            "cellOrder":"x,y,z","cellEncoding":"u16le material|fill<<8, deflate","props":[],"name":"Hut","author":"not the account",
            "shaper":{"tags":["house","unrecognized"],"thumbnailPng":STANDARD.encode(&png)}}));
        let dirs = DataDirs::at(std::env::temp_dir().join(crate::util::uuid_v4().unwrap()));
        std::fs::create_dir_all(&dirs.root).unwrap();
        let path = dirs.root.join("Hut.kschem");
        std::fs::write(&path, &bytes).unwrap();
        let ep = Endpoints { api: API.into(), ..Endpoints::production() };
        Self { dirs, ep, path, png, bytes, http: FakeTransport::new() }
    }
    fn client(&self) -> Crucible<'_> { Crucible::new(&self.ep, &self.http, "test") }
    fn me(&self, eligible: bool, banned: bool) {
        self.answer(Method::Get, "/me", json!({"account":{"id":"123","name":"Builder","eligible":eligible,"banned":banned}}));
    }
    fn answer(&self, method: Method, path: &str, data: Value) {
        self.http.reply(method, &format!("{API}{path}"), Reply::json(if method == Method::Post {201} else {200}, &data.to_string()));
    }
    fn row(&self, visibility: &str) -> Value {
        json!({"type":"blueprint","code":CODE,"name":"Hut","description":"","size":[1,2,1],"cells":2,"propCount":0,
            "bytes":self.bytes.len(),"sha256":crate::hash::sha256_hex(&self.bytes),"tags":["house"],"updated":"2026-11-25",
            "visibility":visibility,"author":{"id":"123","name":"Builder"},"downloads":10,"upvotes":1,
            "file":"https://untrusted.invalid/file","thumbnail":"https://untrusted.invalid/thumbnail"})
    }
    fn share(&self, visibility: &str, id: Option<&str>) -> Share {
        let preview = inspect(&self.path).unwrap();
        Share { path:self.path.clone(), sha256:preview.sha256, name:preview.name, description:preview.description,
            tags:preview.tags, visibility:visibility.into(), thumbnail:preview.thumbnail.unwrap(), account_id:id.map(String::from) }
    }
}

#[test]
fn public_share_then_search_and_save_only_the_checked_original() {
    let f = Fixture::new();
    let c = f.client().with_session(Some("session".into()));
    let public = f.row("public");
    f.me(true, false);
    f.answer(Method::Post, "/blueprints", json!({"blueprint":public}));
    let posted = share(&c, &f.dirs, f.share("public", Some("123"))).unwrap();
    let post = &f.http.sent()[1];
    assert_eq!(post.header("Authorization"), Some("Bearer session"));
    assert_eq!(serde_json::from_slice::<Value>(&post.body).unwrap(), json!({"name":"Hut","description":"","tags":["house"],
        "visibility":"public","file":STANDARD.encode(&f.bytes),"thumbnail":STANDARD.encode(&f.png)}));
    let mut hidden = f.row("public");
    hidden["underReview"] = json!(true);
    f.answer(Method::Get, "/blueprints?page=2&q=hut%20%26%20garden&tags=house&sort=new",
        json!({"page":2,"more":true,"blueprints":[{"type":"blueprint","code":5}, public, f.row("link"), hidden, f.row("removed")]}));
    let page = list(&c, "hut & garden", "house", "new", 2).unwrap();
    assert!(page.more);
    assert_eq!(page.blueprints.len(), 1);
    assert_eq!(page.blueprints[0].code, posted.code);
    let dest = f.dirs.root.join("copy.kschem");
    f.answer(Method::Get, &format!("/blueprints/{CODE}"), json!({"blueprint":public}));
    f.http.reply(Method::Get, &format!("{API}/blueprints/{CODE}/thumbnail"), Reply::bytes(200, &f.png));
    f.http.reply(Method::Get, &format!("{API}/blueprints/{CODE}/file"), Reply::bytes(200, &f.bytes));
    assert_eq!(image(&c, CODE).unwrap(), STANDARD.encode(&f.png));
    save(&c, CODE, &posted.sha256, &dest).unwrap();
    assert_eq!(std::fs::read(dest).unwrap(), f.bytes);
    assert!(f.http.sent()[2..].iter().all(|r| r.header("Authorization").is_none()));
    assert!(f.http.unexpected().is_empty());
}

#[test]
fn anonymous_is_only_by_code_and_only_the_local_owner_can_delete_it() {
    let f = Fixture::new();
    let c = f.client();
    let mut link = f.row("link");
    link["author"] = json!({"id":"","name":"Anonymous"});
    assert!(share(&c, &f.dirs, f.share("public", None)).is_err());
    assert!(unshare(&c, &f.dirs, CODE).is_err());
    assert!(f.http.sent().is_empty());
    f.answer(Method::Post, "/anonymous/blueprints", json!({"blueprint":link}));
    let result = share(&c, &f.dirs, f.share("link", None)).unwrap();
    let post = &f.http.sent()[0];
    let key = post.header("Authorization").unwrap().strip_prefix("CrucibleOwner ").unwrap();
    assert_eq!(key.len(), 64);
    assert!(!serde_json::to_string(&result).unwrap().contains(key));
    assert!(serde_json::from_slice::<Value>(&post.body).unwrap().get("visibility").is_none());
    f.answer(Method::Get, "/blueprints?page=1", json!({"page":1,"more":false,"blueprints":[link]}));
    assert!(list(&c, "", "", "", 1).unwrap().blueprints.is_empty());
    f.answer(Method::Get, &format!("/blueprints/{CODE}"), json!({"blueprint":link}));
    assert!(detail(&c, &f.dirs, "ks 7h2k9m3p").unwrap().local_owner);
    f.answer(Method::Delete, &format!("/anonymous/blueprints/{CODE}"), json!({"deleted":true}));
    unshare(&c, &f.dirs, CODE).unwrap();
    assert_eq!(f.http.sent()[3].header("Authorization"), post.header("Authorization"));
    assert!(unshare(&c, &f.dirs, CODE).is_err());
}

#[test]
fn a_signed_in_creator_deletes_through_the_account_and_a_device_key_goes_first() {
    let f = Fixture::new();
    let c = f.client().with_session(Some("session".into()));
    f.answer(Method::Delete, &format!("/blueprints/{CODE}"), json!({"deleted":true}));
    unshare(&c, &f.dirs, "ks 7h2k9m3p").unwrap();
    let sent = f.http.sent();
    assert_eq!((sent.len(), sent[0].method, sent[0].header("Authorization")), (1, Method::Delete, Some("Bearer session")));
    let owner = ownership::Owner { pack: None, key: "a".repeat(64) };
    ownership::save(&f.dirs, API, &owner_id(CODE), &owner).unwrap();
    f.answer(Method::Delete, &format!("/anonymous/blueprints/{CODE}"), json!({"deleted":true}));
    unshare(&c, &f.dirs, CODE).unwrap();
    assert_eq!(f.http.sent()[1].header("Authorization"), Some(format!("CrucibleOwner {}", owner.key).as_str()));
    assert!(f.http.unexpected().is_empty());
}

#[test]
fn gate_ban_expired_and_switched_account_do_not_fall_back_to_anonymous() {
    let f = Fixture::new();
    let c = f.client().with_session(Some("session".into()));
    f.me(false, false);
    assert!(share(&c, &f.dirs, f.share("public", Some("123"))).is_err());
    f.me(true, true);
    assert!(share(&c, &f.dirs, f.share("link", Some("123"))).is_err());
    f.answer(Method::Get, "/me", json!({"account":null,"ended":true}));
    assert_eq!(share(&c, &f.dirs, f.share("link", Some("123"))).unwrap_err().code, ErrorCode::AuthFailed);
    f.me(true, false);
    assert!(share(&c, &f.dirs, f.share("link", Some("456"))).is_err());
    assert!(f.http.sent().iter().all(|r| r.method == Method::Get));
    f.me(false, false);
    f.answer(Method::Post, "/blueprints", json!({"blueprint":f.row("link")}));
    assert_eq!(share(&c, &f.dirs, f.share("link", Some("123"))).unwrap().visibility, "link");
}

#[test]
fn limits_invalid_input_and_tampering_never_write() {
    let f = Fixture::new();
    let c = f.client();
    for code in ["Ks0000UUUU", "7H2K-9M3P", "KS-7H2K-9M3P", "../hidden"] { assert!(lookup(&c, code).is_err()); }
    assert!(list(&c, "", "", "", 51).is_err());
    assert!(list(&c, &"🛖".repeat(101), "", "", 1).is_err());
    assert!(list(&c, "", "house&search=x", "", 1).is_err());
    assert!(file::check_png(&f.png[..f.png.len()-1]).is_err());
    let pic = f.dirs.root.join("pic.png");
    std::fs::write(&pic, &f.png).unwrap();
    assert_eq!(thumbnail(&pic).unwrap(), STANDARD.encode(&f.png));
    assert!(inspect(&pic).is_err());
    let mut original = f.share("link", None);
    original.sha256 = "changed".into();
    assert!(share(&c, &f.dirs, original).is_err());
    let mut damaged = f.bytes.clone();
    damaged[12..16].copy_from_slice(&u32::MAX.to_le_bytes());
    assert!(file::check(&damaged).is_err());
    assert!(file::check(&f.bytes[..f.bytes.len()-1]).is_err());
    std::fs::File::create(&f.path).unwrap().set_len(file::FILE as u64 + 1).unwrap();
    assert!(inspect(&f.path).is_err());
    assert!(save(&c, CODE, "", &pic).is_err());
    assert!(f.http.sent().is_empty());
    let row = f.row("public");
    f.answer(Method::Get, &format!("/blueprints/{CODE}"), json!({"blueprint":row}));
    f.http.reply(Method::Get, &format!("{API}/blueprints/{CODE}/file"), Reply::bytes(200, &damaged));
    let dest = f.dirs.root.join("existing.kschem");
    std::fs::write(&dest, b"previous").unwrap();
    assert_eq!(save(&c, CODE, row["sha256"].as_str().unwrap(), &dest).unwrap_err().code, ErrorCode::HashMismatch);
    assert_eq!(std::fs::read(dest).unwrap(), b"previous");
}
