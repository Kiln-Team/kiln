//! Direct Browse only. Secrets, upload bytes, file integrity and the save operation stay in native code.
use kiln_launcher_lib::commands::crucible::with_service;
use kiln_launcher_lib::state::{blocking, dirs};
use kiln_manage::crucible::blueprints::{self, Account, Blueprint, Page, Preview, Share};
use kiln_manage::Error;
use std::path::PathBuf;

pub(crate) const COMMANDS: &[&str] = &[
    "blueprint_list", "blueprint_detail", "blueprint_image", "blueprint_save", "blueprint_account",
    "blueprint_inspect", "blueprint_thumbnail", "blueprint_share", "blueprint_unshare",
];

pub(crate) fn invoke(invoke: tauri::ipc::Invoke<tauri::Wry>) -> bool {
    fn call(handler: impl FnOnce(tauri::ipc::Invoke<tauri::Wry>) -> bool, invoke: tauri::ipc::Invoke<tauri::Wry>) -> bool {
        handler(invoke)
    }
    call(tauri::generate_handler![
        blueprint_list, blueprint_detail, blueprint_image, blueprint_save, blueprint_account,
        blueprint_inspect, blueprint_thumbnail, blueprint_share, blueprint_unshare,
    ], invoke)
}

#[tauri::command]
async fn blueprint_list(words: String, tag: String, sort: String, page: u8) -> Result<Page, Error> {
    blocking(move || with_service(false, |c| blueprints::list(c, &words, &tag, &sort, page))).await
}

#[tauri::command]
async fn blueprint_detail(code: String) -> Result<Blueprint, Error> {
    blocking(move || with_service(false, |c| blueprints::detail(c, &dirs()?, &code))).await
}

#[tauri::command]
async fn blueprint_image(code: String) -> Result<String, Error> {
    blocking(move || with_service(false, |c| blueprints::image(c, &code))).await
}

#[tauri::command]
async fn blueprint_save(code: String, sha256: String, path: PathBuf) -> Result<(), Error> {
    blocking(move || with_service(false, |c| blueprints::save(c, &code, &sha256, &path))).await
}

#[tauri::command]
async fn blueprint_account() -> Result<Option<Account>, Error> {
    blocking(|| with_service(true, blueprints::account)).await
}

#[tauri::command]
async fn blueprint_inspect(path: PathBuf) -> Result<Preview, Error> {
    blocking(move || blueprints::inspect(&path)).await
}

#[tauri::command]
async fn blueprint_thumbnail(path: PathBuf) -> Result<String, Error> {
    blocking(move || blueprints::thumbnail(&path)).await
}

#[tauri::command]
async fn blueprint_share(request: Share) -> Result<Blueprint, Error> {
    blocking(move || with_service(true, |c| blueprints::share(c, &dirs()?, request))).await
}

#[tauri::command]
async fn blueprint_unshare(code: String) -> Result<(), Error> {
    blocking(move || with_service(false, |c| blueprints::unshare(c, &dirs()?, &code))).await
}

#[cfg(test)]
#[test]
fn blueprint_commands_match_direct_page() {
    let api = include_str!("../../../src/modInstall/site/browse/blueprints/api.ts");
    let mut named: Vec<_> = api.split('"').filter(|s| s.starts_with("blueprint_")).collect();
    named.sort_unstable();
    let mut registered = COMMANDS.to_vec();
    registered.sort_unstable();
    assert_eq!(named, registered);
}
