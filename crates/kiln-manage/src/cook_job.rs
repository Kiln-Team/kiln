// SPDX-License-Identifier: MIT
//! A mod that has something to prepare, why, and its last cook: the words the cook ([`crate::cook`]) and the screens that
//! show a start ([`crate::start_progress`], [`crate::cook_track`]) share. Built into every program, also into those
//! without the cook's tools (the feature `cooktools`): kilnctl, the runtime packer, the mod updater.

use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};

/// A mod of the game's profile that has something to cook.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct CookJob {
    pub id: String,
    /// The mod's name (its manifest's, else its id).
    pub name: String,
    /// The folder the game loads the mod from: where the cook writes `assets/cooked`. A `.kiln` package's is the folder
    /// Kiln.Host unpacks it into ([`crate::mod_package::CONTENT`]).
    pub folder: PathBuf,
    /// A `.kiln` package: the file the game's profile names (read only; unpacked into `folder` for the cook).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub package: Option<PathBuf>,
    pub identity: String,
    /// The `kiln` range its manifest asks for in `dependencies`.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub kiln: Option<String>,
    /// None: cooked for this build, nothing to do.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub reason: Option<CookReason>,
    /// Its last cook for this game, if any.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub last: Option<CookedMod>,
}

/// Why a mod is cooked before the game starts ([`crate::cook::needs_cook`]).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub enum CookReason {
    /// It was never cooked for this game: the mod was installed, or switched on for the first time.
    NotCooked,
    /// Its files changed since its last cook: the mod was updated.
    ModChanged,
    /// The game's build changed since its last cook: cooked files are made from the game's data.
    GameChanged,
    /// Its last cook failed.
    LastFailed,
    /// Its manifest asks for a newer Kiln than the one whose tools cooked it: they may not have known what it uses.
    NewerKiln,
    /// The files its last cook made are gone, or are not the bytes that cook made.
    FilesGone,
    /// The player asked ("Cook again").
    Asked,
}

impl CookReason {
    /// The reason in a sentence's place: "… because …".
    pub fn text(self) -> &'static str {
        match self {
            CookReason::NotCooked => "it was not cooked for this game yet",
            CookReason::ModChanged => "the mod changed since its last cook",
            CookReason::GameChanged => "the game was updated since its last cook",
            CookReason::LastFailed => "its last cook failed",
            CookReason::NewerKiln => "it needs a newer Kiln than the one it was cooked with",
            CookReason::FilesGone => "its cooked files are gone or were changed",
            CookReason::Asked => "you asked",
        }
    }
}

/// The last cook of one mod for one game.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct CookedMod {
    /// The mod's identity then (`hash::mod_identity`: its files without its cook outputs).
    pub identity: String,
    /// The game's build then ([`crate::cook::game_build`]).
    pub game_build: String,
    /// When (RFC 3339).
    pub at: String,
    pub ok: bool,
    /// The cook made files (its receipts in the game list some): a mod whose blocks need nothing cooked made none, and
    /// is not cooked again for having none.
    #[serde(default)]
    pub files: bool,
    /// A failed cook: the last lines the tools said.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub error: Option<String>,
    /// The Kiln whose cook tools made this cook ([`crate::cooktools::CookTools::version`]: the launcher's own copy, whatever Kiln the game
    /// has). None: a record from before 0.2.0-dev.33.28, or tools that do not say.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub kiln: Option<String>,
    /// Server starts suppress only a repeated failure of the same inputs. Keep this across writes by other cooks.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub retry_key: Option<String>,
}

/// The cook recipes of a mod folder: every `<dir>/*/cook.json` (assets, impact, audio), sorted.
pub fn recipes(dir: &Path) -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = std::fs::read_dir(dir).into_iter().flatten().flatten().map(|e| e.path().join("cook.json")).filter(|p| p.is_file()).collect();
    v.sort();
    v
}
