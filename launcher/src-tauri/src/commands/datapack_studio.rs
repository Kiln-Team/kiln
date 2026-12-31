//! Standalone Pack Studio projects. All commands work offline and independently of the active profile.
use crate::state::{blocking, dirs};
use kiln_manage::datapack::studio::{self, Base, Draft, Export, Listing, Project};
use kiln_manage::modpack::studio::PickHit;
use kiln_manage::Error;
use std::path::PathBuf;

#[tauri::command]
pub async fn datapack_drafts() -> Result<Vec<Listing>, Error> {
    blocking(|| studio::list(&dirs()?)).await
}

#[tauri::command]
pub async fn datapack_open(key: String) -> Result<Project, Error> {
    blocking(move || studio::open(&dirs()?, &key)).await
}

#[tauri::command]
pub async fn datapack_save(base: Option<Base>, draft: Draft) -> Result<Project, Error> {
    blocking(move || studio::save(&dirs()?, base.as_ref(), draft)).await
}

#[tauri::command]
pub async fn datapack_delete(key: String) -> Result<(), Error> {
    blocking(move || studio::delete(&dirs()?, &key)).await
}

#[tauri::command]
pub async fn datapack_pick(key: String, section: String, query: String, hidden: bool) -> Result<Vec<PickHit>, Error> {
    blocking(move || studio::pick(&dirs()?, &key, &section, &query, hidden)).await
}

#[tauri::command]
pub async fn datapack_export(base: Base, out_dir: PathBuf, replace: Option<String>) -> Result<Export, Error> {
    blocking(move || studio::export(&dirs()?, &base, &out_dir, replace.as_deref())).await
}
