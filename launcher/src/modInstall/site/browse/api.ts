// kiln.nexus's catalog in the launcher: the types and one function per command (src-tauri/src/selfupdate/browse.rs over
// kiln_mod_updates::crucible::site::{browse, marks}). The screens read the catalog only through this file; the browser
// mock answers the same names. The site's fields are the ones of its API v1 document, unknown words and fields allowed.
// Every text of an answer is somebody else's: shown as text, Markdown only through the safe renderer.
import { invoke as tauriInvoke } from "@tauri-apps/api/core";
import { isTauri, loadMock, toKilnError, type GameId, type LibraryRef, type ProfileId, type ServerAddResult, type TaskId } from "../../../api/commands";
import type { Fit, UpdateResult } from "../../api";
import type { Target } from "../install";

export type { Target } from "../install";

async function call<T>(command: string, args: Record<string, unknown> = {}): Promise<T> {
  try {
    return isTauri() ? await tauriInvoke<T>(command, args) : await (await loadMock()).mockInvoke<T>(command, args);
  } catch (e) {
    throw toKilnError(e);
  }
}

// ---------------------------------------------------------------- an answer

/** Why the site could not be read. `closed`: it does not let this launcher in, or serves no mods yet. `wait`: it asked for
 *  a pause (`retryAfter`). `bad-answer`: Kiln can't read what it sent. `update-kiln`: it needs Kiln `min`. `bad-cursor`:
 *  load the first page again. `not-found` and `gone` are about the one project, version or pack asked for. */
export type Why = "offline" | "server" | "closed" | "wait" | "bad-answer" | "update-kiln" | "bad-cursor" | "not-found" | "gone";
export interface Trouble {
  why: Why;
  /** Seconds until the site may be asked again. Until then a new try asks nothing and says the same. */
  retryAfter: number | null;
  /** With `update-kiln`: the oldest Kiln the site still serves. */
  min: string | null;
}
/** What every read answers; it rejects only for a bug or a data folder that cannot be read.
 *  - `ok`: `asOf` null: the site's word of the last minutes. Else the site could not be asked now (`trouble`) and this is
 *    what it said then (ISO time): show "as of ...".
 *  - `failed`: nothing to show. Never "nothing found".
 *  - `canceled`: a newer question of the same `lane` took its place: drop it. */
export type Answer<T> =
  | { state: "ok"; data: T; asOf: string | null; trouble: Trouble | null }
  | { state: "failed"; trouble: Trouble }
  | { state: "canceled" };

// ---------------------------------------------------------------- what the site says

export type KindId = "kiln" | "native" | "plugin" | "emf" | "xhl" | (string & {});
export type SideId = "client" | "server";
export type Channel = "release" | "beta" | "alpha" | (string & {});
export type Sort = "relevance" | "trending" | "downloads" | "popular" | "upvotes" | "updated" | "new" | "name";

/** `id` is opaque. (The site's avatars are on a host the launcher does not load from, so none is handed out.) */
export interface Person { id: string; name: string }
/** Exactly one of a project's `owner` and `team` is set. */
export interface TeamRef { slug: string; name: string; icon: string | null }
export interface ProjectRef { id: string; slug: string; title: string }
/** The mod an add-on belongs to. */
export interface MainMod extends ProjectRef { icon: string | null }
/** A mod of its own that works only with the mod whose page lists it. `version`: its latest release, or the latest beta
 *  when there is none; `size` and `api` null: the site does not say. */
export interface Addon extends MainMod {
  summary: string; adult: boolean; owner: Person | null; team: TeamRef | null;
  version: { id: string; version: string; channel: Channel; size: number | null; side: SideId | "both" | (string & {}); api: string | null };
}
/** `needs`: what a mod of this kind needs, in plain words. Both extras only where the site gives them. */
export interface KindLabel { id: KindId; label: string; needs?: string | null; kilnMin?: string | null }
export interface Compat { state: "verified" | "failed" | "stale" | (string & {}); kiln?: string | null; api?: string | null; at?: string | null; reason?: string | null }
/** The latest release, or the latest beta when there is none. */
export interface LatestShort { id: string; version: string; channel: Channel; api: string | null; builds: string[]; compat: Compat }
/** `width` and `height` are the full picture's: enough to keep its place while the thumbnail loads. */
export interface Cover { thumb: string; width: number; height: number }

/** One card. Every picture address here and below is `https://cdn.frostdev.io/im/<sha256>` (a modpack's icon: `/i/`) or
 *  null: Rust hands out no other form. */
export interface ModCard {
  id: string; slug: string; title: string; summary: string;
  icon: string | null; cover: Cover | null;
  owner: Person | null; team: TeamRef | null;
  kinds: KindLabel[]; sides: SideId[]; categories: string[];
  adult: boolean; downloads: number; upvotes: number; comments: number;
  published: string | null; updated: string; latest: LatestShort | null;
  /** Null or missing: it is no add-on, or the site does not say. */
  addonOf?: MainMod | null;
}

/** `works`: what "Works with my Kiln" was asked with, the target's own Kiln. Null: it was not asked for, or that Kiln
 *  cannot be told, and then the list is of every mod: say so. */
export interface Works { kiln: string; api: string }
export interface ModPage { mods: ModCard[]; next: string | null; works: Works | null }

/** The filters. An empty list or a missing field is no filter. */
export interface ModQuery {
  q?: string;
  kind?: KindId[];
  side?: SideId | null;
  category?: string[];
  /** A game build's id, from `lists().builds`. */
  build?: string | null;
  /** "Works with my Kiln": Rust sends the target's mod API, when it knows it. */
  works?: boolean;
  /** Also mods whose latest version failed a later check (`compat.state` "stale"). */
  stale?: boolean;
  hideAdult?: boolean;
  /** Missing: relevance with words, else downloads. */
  sort?: Sort | null;
}
export interface FacetCount { id: string; count: number }
/** Each list counts every filter but its own. */
export interface Facets { kinds: FacetCount[]; sides: FacetCount[]; categories: FacetCount[]; builds: FacetCount[]; works: Works | null }

export interface Category { id: string; label: string; parent: string | null }
/** Newest first. */
export interface GameBuild { id: string; side: SideId | (string & {}); steam: number; label: string; released: string | null; kilnSupport: "verified" | "unverified" | "unsupported" | (string & {}) }
export interface Lists { kinds: KindLabel[]; categories: Category[]; builds: GameBuild[] }

export interface Picture {
  id: string; url: string; thumb: string; width: number; height: number; caption: string | null;
  /** Optional cleaned WebM. url and thumb always remain stills. */
  video?: string; durationMs?: number;
}
export interface VersionShort {
  id: string; version: string; channel: Channel; published: string | null;
  /** The mod API it needs. */
  api: string | null;
  builds: string[]; side: SideId | "both" | (string & {}); compat: Compat;
}
/** `links`: https addresses Rust checked; opened on a click in the system browser. */
export interface Project extends ModCard {
  body: string;
  banner: { url: string; width: number; height: number } | null;
  images: Picture[];
  links: Partial<Record<"source" | "issues" | "wiki" | "discord" | "donate" | "homepage", string | null>>;
  licence: { spdx: string | null; name: string; url: string | null };
  members: { user: Person; role: string; credit: string | null }[];
  latestRelease: VersionShort | null; latestBeta: VersionShort | null;
  created: string;
  /** Its page on kiln.nexus: "Open on kiln.nexus", and where Report is. */
  page: string;
  /** Its add-ons, at most 50. Missing: a site that does not know them. */
  addons?: Addon[];
}

/** A line of the Versions tab, for the target asked about. */
export interface VersionLine extends VersionShort {
  downloads: number; size: number;
  /** Whether it fits the target's Kiln ("unknown": Kiln can't tell). */
  fit: Fit;
}
export interface VersionPage { versions: VersionLine[]; next: string | null }

export interface Dependency {
  type: "required" | "optional" | "incompatible" | (string & {});
  kind: KindId; mod: string; range: string; name: string;
  /** Opens in Browse. */
  project: ProjectRef | null;
  /** A download outside the site: a manual step. Neither: it left the catalog. */
  external: { name: string; url: string } | null;
  note: string | null;
}
export interface FileLine {
  role: "primary" | "optional" | (string & {}); name: string; size: number;
  /** An optional file's, in its author's words. */
  title?: string | null; about?: string | null;
  /** An optional file: Kiln can install it, in the install window. Else it is a download by hand. */
  installs?: boolean;
}
export interface ModVersion extends VersionShort {
  project: ProjectRef; state: string;
  /** Markdown. */
  changelog: string;
  files: FileLine[];
  parts: { kind: KindId; mod: string; name: string; version: string; side: string }[];
  deps: Dependency[]; downloads: number;
  checks: { ok: boolean; complete: boolean; noCode: boolean; summary: { passed: number; failed: number; unknown: number } };
  review: { state: string; scannedAt: string | null; reviewedAt: string | null; facts: { id: string; label: string; names: string[] }[] };
}

/** One entry of the Changelog tab. `changelog`: Markdown; empty: its author wrote nothing; null: it could not be read now. */
export interface Changes { id: string; version: string; channel: Channel; published: string | null; changelog: string | null }
export interface ChangesPage { entries: Changes[]; next: string | null }

export type PackSort = "top" | "new" | "updated" | "installs";
export interface PackQuery { q?: string; tags?: string[]; side?: SideId | null; server?: boolean; size?: "lt10" | "10-30" | "30+" | null; sort?: PackSort | null }
export interface PackCard {
  id: string; slug: string; title: string; summary: string;
  /** A picture of the CDN, or null (`crucible/code.ts` coverFor draws one from the id). */
  icon: string | null;
  tags: string[]; owner: Person | null;
  upvotes: number; comments: number; installs: number; mods: number; builds: number[];
  /** Has a server side too. */
  serverPack: boolean;
  /** Its newest version's id: what `crucibleOpen` takes for the pack window (mods, credits, install). */
  latest: string | null;
  created: string; updated: string; page: string;
}
export interface PackPage { packs: PackCard[]; next: string | null }
export interface PackVersion { id: string; number: number; version: string; changes: string | null; size: number; installs: number; kiln: string | null; api: string | null; published: string | null; status: string }
/** `body`: Markdown. */
export interface Pack extends PackCard { body: string; newest: PackVersion | null }

// ---------------------------------------------------------------- marks

/** What a target has of one project, from this PC alone. */
export interface Mark {
  /** `library`: Kiln has it, this target does not (no download when `versionId` is the offer's). `elsewhere`: the target has this mod from another place
   *  (`from`); Install opens the window, which asks before it replaces it. */
  have: "none" | "library" | "installed" | "elsewhere";
  /** The version the target has (`library`: the newest the Library has). */
  version: string | null; versionId: string | null;
  /** False: it is there and switched off. */
  on: boolean;
  /** `<kind>/<id>` of its mods in the target: what `askPage`, `mod_updates_set` and the Mods list take. */
  keys: string[];
  from: "github" | "nexus" | "file" | null;
  /** What the site offers now, by its last list that passed the check. Null: nothing (on hold, withdrawn, or newer than the
   *  list), or `checked` is false. */
  offer: { version: string; versionId: string; beta: boolean } | null;
  /** `offer` is newer than what is there, and neither the player's "Stay", nor a modpack, nor an Undo of that very version
   *  keeps it back. It may still need a newer Kiln (`kiln`). */
  update: boolean;
  /** Whether `offer` fits the target's Kiln. */
  fit: Fit;
  /** `offer` needs a newer Kiln: `needs` is the mod API it asks for, `from` where such a Kiln can be had. */
  kiln: { needs: string; from: "game" | "launcher" | null } | null;
  /** The player chose "Stay on this version". */
  stays: boolean;
  /** The modpack that brings it. */
  pack: string | null;
  /** Downloaded; goes in when the game closes. */
  waiting: boolean;
  /** The site took the version that is there down. */
  pulled: "harmful" | "removed" | null;
  /** False: "Couldn't check": no list of the last day, so nothing is known of an update. */
  checked: boolean;
}
export interface Marks {
  target: Target;
  /** The target's Kiln; null: it has none, or it cannot be told. */
  kiln: Works | null;
  /** When the site's list was last checked (ISO); null: never. */
  checkedAt: string | null;
  /** Why the target itself could not be read (a server on another computer that does not answer); every mark is then
   *  `have: "none"` (or `"library"`) and `checked: false`. */
  silent: string | null;
  /** By project id: one for every id asked about. */
  marks: Record<string, Mark>;
}
/** The profiles on this PC that hold a modpack, by the pack's id (a pack nobody has is missing). */
export type PackMarks = Record<string, { profile: ProfileId; name: string; version: string; versionId: string | null }[]>;

/** Where the target's mods have their page, by `<kind>/<id>`: only the ones known to be the site's. No request. `slug`
 *  null: not known; `project()` takes the id as well. `versionId`: the version that is there, where known. */
export type ModPages = Record<string, { project: string; slug: string | null; versionId: string | null }>;

/** The one button of a card. `add`: in the Library. `elsewhere`: a card says Installed, and a press asks to replace
 *  that copy. `unchecked`: "Couldn't check"; a press may still call `install`, which asks the site itself. */
export type CardButton = "install" | "add" | "elsewhere" | "installed" | "waiting" | "update" | "update-kiln" | "older-kiln" | "unchecked";
export function buttonOf(m: Mark | undefined): CardButton {
  if (!m) return "unchecked";
  if (m.waiting) return "waiting";
  if (m.have === "installed") return m.update ? (m.kiln ? "update-kiln" : "update") : m.checked || m.stays ? "installed" : "unchecked";
  if (!m.checked) return "unchecked";
  if (m.kiln) return "update-kiln";
  if (m.fit === "incompatible") return "older-kiln";
  return m.have === "elsewhere" ? "elsewhere" : m.have === "library" ? "add" : "install";
}

// ---------------------------------------------------------------- installing

/** Why the install window has to open first (it words the case itself; this is for a hint or a test). */
export type AskWhy = "also" | "kiln" | "elsewhere" | "newer" | "pack" | "players" | "adult" | "withdrawn" | "pulled" | "new-owner" | "parts" | "unknown-fit"
  | "server-bound" | "no-way-back" | "stopped" | "game-only" | "files";
/** What a press on Install or Update came to. Nothing was written unless it says `going` or `linked`.
 *  - `going`: the task installs it. It goes on when the page closes; a second press for the same project and target answers
 *    with the same task. Cancel: `taskCancel(task)`.
 *  - `ask`: open the install window: `useInstallStore.getState().open(link)`, with this target picked.
 *  - `linked`: the target already had this exact file from elsewhere, and its updates now come from kiln.nexus.
 *  - `have`: the target has this version already (the marks were old).
 *  - `failed`: the site could not be asked. */
export type Going =
  | { state: "going"; task: TaskId }
  | { state: "ask"; link: string; why: AskWhy }
  | { state: "linked" }
  | { state: "have" }
  | { state: "failed"; trouble: Trouble };

/** The task's result.
 *  - A profile, and a server that takes it the update's way: an update's result (`flows.ts` sayResult, sayUpdated,
 *    sayWaiting). `stays`: "Stay on this version" was set for it.
 *  - Another server on this PC: `added` is the server's answer. Null: the server's add flow has a question first; `refs`
 *    are downloaded: `addToServer(server, refs)`, then `install.added(token, server)`. */
export type InstallResult =
  | (UpdateResult & { stays: boolean })
  | { refs: LibraryRef[]; token: number; stays: boolean; added: ServerAddResult | null };

/** The task kind of an install from a card (`Task.kind`). Its `progress` is 0 to 1; `kiln://mod-browse-bytes` has the
 *  bytes while they come. */
export const INSTALL_TASK = "mod_browse_install";
export const BYTES_EVENT = "kiln://mod-browse-bytes";
/** At most ten a second. Shared across every mod install / update task kind. */
export interface Bytes {
  task: TaskId;
  project: string;
  target: Target;
  done: number;
  total: number;
  resumed?: number;
  stage?: string;
  item?: number;
  items?: number;
  itemName?: string;
}

// ---------------------------------------------------------------- the commands

/** Whether the site is there for this launcher: the page's first question. `packs`: it has modpacks. Every other read
 *  asks this by itself first. */
export const open = () => call<Answer<{ packs: boolean }>>("mod_browse_open");
/** Kinds, categories and game builds, in the order to show. */
export const lists = () => call<Answer<Lists>>("mod_browse_lists");
/** A page of the list. `cursor`: a page's `next`, with the same query and target. A newer call cancels the one before,
 *  unless it is the same question. */
export const search = (query: ModQuery, target: Target | null, gameId: GameId | null, cursor: string | null = null) =>
  call<Answer<ModPage>>("mod_browse_search", { query, target, gameId, cursor });
/** The filters' counts for the same query. */
export const facets = (query: ModQuery, target: Target | null, gameId: GameId | null) => call<Answer<Facets>>("mod_browse_facets", { query, target, gameId });
/** By id or by slug. */
export const project = (idOrSlug: string) => call<Answer<Project>>("mod_browse_project", { project: idOrSlug });
/** 20 a page, newest first. */
export const versions = (projectId: string, target: Target | null, gameId: GameId | null, cursor: string | null = null) =>
  call<Answer<VersionPage>>("mod_browse_versions", { project: projectId, target, gameId, cursor });
/** One version: its changelog, checks and needs. */
export const version = (id: string) => call<Answer<ModVersion>>("mod_browse_version", { version: id });
/** The Changelog tab: five versions a page, newest first. */
export const changelogs = (projectId: string, cursor: string | null = null) => call<Answer<ChangesPage>>("mod_browse_changelogs", { project: projectId, cursor });
export const packs = (query: PackQuery, cursor: string | null = null) => call<Answer<PackPage>>("mod_browse_packs", { query, cursor });
export const pack = (idOrSlug: string) => call<Answer<Pack>>("mod_browse_pack", { pack: idOrSlug });
export const packVersions = (idOrSlug: string) => call<Answer<PackVersion[]>>("mod_browse_pack_versions", { pack: idOrSlug });

/** Asks the site for its list of updates (at most once in ten minutes; nothing about this PC is sent), so that the marks
 *  know what is new. Once when Browse opens, then ask for the marks again. */
export const check = () => call<Answer<{ at: string }>>("mod_browse_check");
/** For a whole page of cards at once; no request to the site. Again after anything that changes the target. */
export const marks = (projects: string[], target: Target, gameId: GameId | null) => call<Marks>("mod_browse_marks", { projects, target, gameId });
export const packMarks = () => call<PackMarks>("mod_browse_pack_marks");
/** For the Mods page: which of the target's mods have a page in Browse. */
export const pages = (target: Target) => call<ModPages>("mod_browse_pages", { target });

/** Install, Update, or a picked version (`version`). `stay`: and "Stay on this version" once it is in. */
export const install = (projectId: string, target: Target, gameId: GameId | null, opts: { version?: string | null; stay?: boolean } = {}) =>
  call<Going>("mod_browse_install", { project: projectId, version: opts.version ?? null, stay: opts.stay ?? false, target, gameId });
/** The installs from cards that run now (a page that opens again). */
export const going = () => call<Bytes[]>("mod_browse_going");

// ---------------------------------------------------------------- query keys and addresses

/** Everything below `bk.all` is the site's; `bk.marks` is this PC's: invalidate it with `refresh()` of ../../flows.ts. */
export const bk = {
  all: ["mod_browse"] as const,
  open: ["mod_browse", "open"] as const,
  lists: ["mod_browse", "lists"] as const,
  search: (q: ModQuery, target: Target | null) => ["mod_browse", "search", q, target] as const,
  facets: (q: ModQuery, target: Target | null) => ["mod_browse", "facets", q, target] as const,
  project: (idOrSlug: string) => ["mod_browse", "project", idOrSlug] as const,
  versions: (projectId: string, target: Target | null) => ["mod_browse", "versions", projectId, target] as const,
  version: (id: string) => ["mod_browse", "version", id] as const,
  changelogs: (projectId: string) => ["mod_browse", "changelogs", projectId] as const,
  packs: (q: PackQuery) => ["mod_browse", "packs", q] as const,
  pack: (idOrSlug: string) => ["mod_browse", "pack", idOrSlug] as const,
  packVersions: (idOrSlug: string) => ["mod_browse", "pack-versions", idOrSlug] as const,
  marks: ["mod_browse_marks"] as const,
  marksOf: (target: Target, projects: string[]) => ["mod_browse_marks", target, projects] as const,
  packMarks: ["mod_browse_marks", "packs"] as const,
  pages: (target: Target) => ["mod_browse_marks", "pages", target] as const,
};

const PICTURE = /^https:\/\/cdn\.frostdev\.io\/(?:im|i)\/[0-9a-f]{64}$/;
/** A picture address the page may load: the site's own two forms (`im/`, and `i/` for a modpack's icon); in the browser mock also its `data:image/` placeholders. */
export const pictureSrc = (url: string | null | undefined): string | null =>
  url && (PICTURE.test(url) || (!isTauri() && url.startsWith("data:image/"))) ? url : null;

export function clipSrc(item: Picture): string | null {
  return item.video && /^https:\/\/cdn\.frostdev\.io\/im\/[0-9a-f]{64}$/.test(item.video)
    && Number.isInteger(item.durationMs) && item.durationMs! >= 100 && item.durationMs! <= 15000 ? item.video : null;
}

/** An address out of an author's text that a click may open: plain https with a host, no name or password in it. */
export function linkOf(url: string | null | undefined): string | null {
  // eslint-disable-next-line no-control-regex
  if (!url || url.length > 300 || /[\s\u0000-\u001f\u007f-\u009f]/.test(url) || !/^https:\/\//i.test(url)) return null;
  try {
    const u = new URL(url);
    return u.protocol === "https:" && u.hostname && !u.username && !u.password ? url : null;
  } catch { return null; }
}

/** Only an explicit submission includes a body. The read never sends credentials. */
export const feedback = (project: string) => call<{ enabled: boolean; signedIn: boolean }>("mod_browse_feedback", { project, report: null });
export const submitBug = async (project: string, report: { title: string; description: string; version: string | null }) => {
  const result = await call<{ sent: boolean }>("mod_browse_feedback", { project, report });
  if (!result.sent) throw new Error("Report unconfirmed");
};
