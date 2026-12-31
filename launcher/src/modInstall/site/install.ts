// "Install with Kiln" for one mod of kiln.nexus: the commands of src-tauri/src/commands/mod_install.rs, and which link the
// window shows. A link only opens the window.
import { invoke as tauriInvoke } from "@tauri-apps/api/core";
import { create } from "zustand";
import type { Destination } from "./browse/detail";
import { isTauri, loadMock, toKilnError, type GameId, type LibraryRef, type TaskId } from "../../api/commands";

export const INSTALL_EVENT = "kiln://mod-install";

export interface Fact { id: string; label: string; names: string[] }
export interface About {
  token: number; mods: string[]; title: string; maker: string | null; summary: string; version: string; beta: boolean; size: number; adult: boolean;
  page: string; picture: boolean; facts: Fact[]; checks: { ok: boolean; complete: boolean; noCode: boolean } | null;
  changes: string | null; withdrawn: boolean;
  /** The site offers another version that is fine. */
  other: boolean;
}
export type Look =
  | ({ state: "found" } & About)
  | { state: "pulled"; why: "on-hold" | "taken-down" | "withdrawn"; title: string | null; page: string; other: boolean }
  | { state: "notFound"; page: string }
  | { state: "unchecked"; reason: string; page: string };

export type RowName = "new" | "in-library" | "same" | "older" | "newer" | "elsewhere" | "pack" | "needs-kiln" | "older-kiln" | "no-kiln";
/** An optional file of the version that Kiln can install. Its title (or its file's name) and its line are its author's. */
export interface OptionalFile {
  /** What it is ticked by. */
  id: string; title: string; about: string | null; size: number;
  /** `<kind>/<id>` of its mods. */
  mods: string[];
  /** It is there now; it is there after the button. */
  have: boolean; ticked: boolean;
  /** The files (`id`) it does not work without. */
  needs: string[];
  /** Copies from elsewhere it takes the place of. */
  instead: { name: string; version: string; from: "github" | "nexus" | "file" }[];
  /** Why it can't go there. */
  cannot: { row: RowName } | null;
}
export interface View {
  row: RowName;
  key?: string; have?: string; from?: "github" | "nexus" | "file"; pack?: string; keys?: string[];
  /** `needs-kiln`: the mod API the version needs, or the versions of Kiln it asks for; the Kiln in the game, and where a
   *  newer one can be had. `older-kiln`: the mod names older ones alone; `has` as well. */
  api?: string; needsKiln?: string; has?: string; kiln?: "game" | "launcher" | null;
  /** `elsewhere`: the player's copy has the higher version. */
  newer?: boolean;
  /** What goes in with it. `have`: a mod of the target that is too old for it, updated in the same step. `part`: it comes
   *  with `neededBy` instead of being needed by it. */
  also: { name: string; version: string; neededBy: string; have?: string; part?: boolean }[];
  /** `have`: the version of the copy a part takes the place of. */
  parts: { name: string; version: string; side: "server" | "client" | "both"; have?: string | null }[];
  /** Mods the new version no longer holds: they leave the profile, or come off the server. */
  leaves?: string[];
  /** Servers: it goes the update's way (settings kept, a way back), as a profile's does; not through the add flow. */
  update?: boolean;
  /** Servers: why none of it can go there now, as the server's updates say it. */
  trouble?: { kind: string; message: string; said?: string | null; name?: string } | null;
  /** `again`: it could not be found out just now. */
  stopped: { message: string; pageUrl: string | null; again?: boolean } | null;
  /** Kiln can't tell whether it fits the Kiln in the game. */
  unknownFit?: boolean;
  newOwner: boolean;
  withdrawn: boolean;
  downloadBytes: number;
  running: boolean;
  serverBound?: boolean;
  keepsNone?: boolean;
  /** Servers: only the game runs this download; and the mods whoever joins may need too. */
  gameOnly?: boolean;
  players?: string[];
  optional?: OptionalFile[];
  /** The version has files that are downloads by hand, on its page. */
  byHand?: boolean;
  /** What the site says of its optional files could not be had just now. */
  unknownFiles?: boolean;
  /** The button would change nothing. */
  nothing?: boolean;
}

/** The ticks after a press on the file `id`: one that comes takes along those it needs, and one that goes those that need
 *  it. */
export function pressTick(files: readonly OptionalFile[], on: readonly string[], id: string): string[] {
  const goes = on.includes(id);
  const needs = (f: OptionalFile, other: string) => f.needs.includes(other);
  const moves = new Set([id]);
  for (let before = 0; before < moves.size;) {
    before = moves.size;
    for (const f of files)
      if (files.some((g) => moves.has(g.id) && (goes ? needs(f, g.id) : needs(g, f.id)))) moves.add(f.id);
  }
  return files.map((f) => f.id).filter((x) => (moves.has(x) ? !goes : on.includes(x)));
}

export type Target = { kind: "profile"; id: string } | { kind: "server"; id: string };

async function call<T>(command: string, args: Record<string, unknown> = {}): Promise<T> {
  try {
    return isTauri() ? await tauriInvoke<T>(command, args) : await (await loadMock()).mockInvoke<T>(command, args);
  } catch (e) {
    throw toKilnError(e);
  }
}

export const links = () => call<string[]>("mod_install_links");
export const look = (link: string) => call<Look>("mod_install_look", { link });
export const picture = (token: number) => call<string | null>("mod_install_picture", { token });
/** `optional`: the ticked files; null: as they are there now. */
export const view = (token: number, target: Target, gameId: GameId | null, optional: string[] | null = null) =>
  call<View>("mod_install_view", { token, target, gameId, optional });
/** Task result: an update's `{outcomes, asks}` for a profile, `{refs}` for a server. */
export const start = (token: number, target: Target, confirmed: boolean, gameId: GameId | null, stay = false) =>
  call<TaskId>("mod_install_start", { token, target, confirmed, gameId, stay });
export const added = (token: number, server: string) => call<null>("mod_install_added", { token, server });
export const close = (token: number) => call<null>("mod_install_close", { token });
/** The link waits in the inbox and the launcher restarts into its update. Resolves only if that failed. */
export const restart = (link: string) => call<null>("mod_install_restart", { link });
export type Fetched = { refs: LibraryRef[] };

/** `kiln://crucible/mod/<slug>[/<mv_>]` without its version. */
export const newestOf = (link: string): string => link.replace(/^(kiln:(\/\/)?crucible\/mod\/[^/?#]+).*$/i, "$1");

/** The same link again this soon after it opened the window only brings the launcher forward. */
export const AGAIN_MS = 5000;
/** How long a link waits for a Kiln in the game: later nobody remembers it (as the inbox, crucible/links.rs). */
export const FOR_KILN_MS = 3600_000;

/** An older version a page picked: the window offers "Stay on this version" with it. `stay`: what the player said on the
 *  page already; `newest`: what the next update brings otherwise. */
export interface Older { stay: boolean; newest: string }

interface Store {
  /** The open window's link. */
  link: string | null;
  /** Where the page that opened it puts mods: the window starts with it. Null: it picks the profile in use. */
  at: Target | null;
  /** A specific Studio pack or server was chosen before this question. Never fall back to a different profile. */
  fixed: Destination | null;
  older: Older | null;
  /** Counts the windows: each starts with its own state. */
  seq: number;
  /** The open window installs: a newer link waits for its turn. */
  busy: boolean;
  queue: string[];
  heard: Record<string, number>;
  /** A link that waits for a Kiln in the game: opened again once the game's Kiln is not `had` any more. */
  forKiln: { link: string; had: string | null; at: number; target: Target | null; older: Older | null; fixed: Destination | null } | null;
  arrive: (link: string, now?: number) => void;
  /** Opens a link the launcher itself asks for (the newest version, Try again, a page's Install): no rule of arrival
   *  applies. `at`: where it goes; missing: as before. */
  open: (link: string, at?: Target | null, older?: Older | null, fixed?: Destination) => void;
  done: () => void;
  setBusy: (busy: boolean) => void;
  waitForKiln: (link: string, had: string | null, target: Target | null, older: Older | null) => void;
}

export const useInstallStore = create<Store>((set, get) => ({
  link: null,
  at: null,
  fixed: null,
  older: null,
  seq: 0,
  busy: false,
  queue: [],
  heard: {},
  forKiln: null,
  arrive: (link, now = Date.now()) => {
    const s = get();
    const before = s.heard[link];
    if (link === s.link || (before !== undefined && now - before < AGAIN_MS)) return;
    const heard = { ...s.heard, [link]: now };
    if (s.link && s.busy) set({ heard, queue: [...s.queue.filter((l) => l !== link), link] });
    // the window asks nothing and shows the newer one
    else set({ heard, link, at: null, fixed: null, older: null, seq: s.seq + 1, forKiln: null, busy: false });
  },
  open: (link, at, older = null, fixed) => set((s) => ({ link, at: at === undefined ? s.at : at, fixed: at === undefined ? s.fixed : fixed ?? null, older, seq: s.seq + 1, forKiln: null, busy: false })),
  done: () => set((s) => ({ link: s.queue[0] ?? null, at: null, fixed: null, older: null, queue: s.queue.slice(1), seq: s.seq + 1, busy: false })),
  setBusy: (busy) => set({ busy }),
  waitForKiln: (link, had, target, older) => set((s) => ({ forKiln: { link, had, at: Date.now(), target, older, fixed: s.fixed }, fixed: null, link: s.queue[0] ?? null, at: s.queue.length ? null : s.at, older: null, queue: s.queue.slice(1), seq: s.seq + 1, busy: false })),
}));
