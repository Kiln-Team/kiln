// Pure helpers for multi-place installs in InstallWindow.tsx: place keys, duplicate-name disambiguation,
// view classification, order of places, and checking whether a fresh view still matches what the player saw.
import type { OptionalFile, Target, View } from "./install";

export const placeKey = (t: Target): string => `${t.kind}/${t.id}`;
export const sameTarget = (a: Target, b: Target): boolean => a.kind === b.kind && a.id === b.id;

export interface PlaceChoice {
  t: Target;
  name: string;
  active?: boolean;
  modCount?: number;
  host?: string | null;
  port?: number;
}

export interface LabeledPlace extends PlaceChoice {
  key: string;
  /** Short extra detail shown only when two places share the same name. */
  hint: string | null;
  /** Full name for lists, summaries, and toasts. */
  label: string;
}

/** Gives places that share a name a second piece of information so they can be told apart. */
export function labelPlaces(
  places: PlaceChoice[],
  words: { inUse: string; mods: (count: number) => string; server: string },
): LabeledPlace[] {
  const byName = new Map<string, PlaceChoice[]>();
  for (const p of places) {
    const norm = p.name.trim().toLowerCase();
    const list = byName.get(norm);
    if (list) list.push(p);
    else byName.set(norm, [p]);
  }
  const initial = places.map((p) => {
    const group = byName.get(p.name.trim().toLowerCase())!;
    if (group.length < 2) return { ...p, key: placeKey(p.t), hint: null as string | null };
    let hint: string;
    if (p.t.kind === "profile") {
      hint = p.active ? words.inUse : words.mods(p.modCount ?? 0);
    } else {
      const hasOtherServer = group.some((o) => o !== p && o.t.kind === "server");
      hint = !hasOtherServer ? words.server : (p.host || (p.port ? `:${p.port}` : p.t.id));
    }
    return { ...p, key: placeKey(p.t), hint };
  });
  // If two places in the same name group still have the exact same hint, append their id.
  return initial.map((p) => {
    let hint = p.hint;
    if (hint !== null) {
      const norm = p.name.trim().toLowerCase();
      const collides = initial.some((o) => o !== p && o.name.trim().toLowerCase() === norm && o.hint === hint);
      if (collides) hint = `${hint} · ${p.t.id}`;
    }
    return { ...p, hint, label: hint ? `${p.name} (${hint})` : p.name };
  });
}

export type MultiPlaceKind = "install" | "same" | "skip";

/** The copy there is byte for byte this version's file, from another place: the press only links it, and its optional
 *  files are for after that. */
export const replaces = (v: View): boolean => v.row === "same" && !!v.from;

/** What the button would take there: other optional files than the ones that are there now. */
export const filesThatCome = (v: View): OptionalFile[] => (v.optional ?? []).filter((f) => f.ticked && !f.have);
export const filesThatGo = (v: View): OptionalFile[] => (v.optional ?? []).filter((f) => f.have && !f.ticked);

/** Classifies a resolved View for the common multi-place button. Call only after api.view has answered. */
export function classifyView(v: View): MultiPlaceKind {
  if (v.stopped || v.gameOnly) return "skip";
  // "same" with `from` links the existing file to kiln.nexus without a download; without `from` only other optional files
  // are left to do.
  if (v.row === "same") return v.from || v.nothing === false ? "install" : "same";
  // a copy of the player's own that is newer is decided on its own, as a newer one from kiln.nexus is
  if (v.row === "elsewhere" && v.newer) return "skip";
  if (v.row === "new" || v.row === "in-library" || v.row === "older" || v.row === "elsewhere") return "install";
  return "skip";
}

/** The one list of optional files for the places the common button installs in, whatever stops one of them just now.
 *  `ticked`: in one of them at least. `differ`: the files that not every place that can have them has. */
export function filesForAll(views: View[]): { files: OptionalFile[]; differ: string[] } {
  const own = views.filter((v) => !replaces(v) && classifyView({ ...v, stopped: null }) !== "skip");
  const by = new Map<string, OptionalFile[]>();
  for (const f of own.flatMap((v) => v.optional ?? [])) by.set(f.id, [...(by.get(f.id) ?? []), f]);
  const once = <T,>(list: T[]): T[] => [...new Map(list.map((x) => [JSON.stringify(x), x])).values()];
  const files = [...by.values()].map((all) => ({
    ...all[0], have: all.every((f) => f.have), ticked: all.some((f) => f.ticked),
    needs: once(all.flatMap((f) => f.needs)), instead: once(all.flatMap((f) => f.instead)),
    cannot: all.every((f) => f.cannot) ? all[0].cannot : null,
  }));
  return { files, differ: files.filter((f) => f.ticked && !by.get(f.id)!.every((x) => x.ticked)).map((f) => f.id) };
}

/** Profiles first, then servers using the update or direct link path, then local servers that may open an add-flow question. */
export function orderInstallTargets<T extends { t: Target; view: View }>(items: T[]): T[] {
  const rank = (x: T) => (x.t.kind === "profile" ? 0 : x.view.update || (x.view.row === "same" && !!x.view.from) ? 1 : 2);
  return [...items].sort((a, b) => rank(a) - rank(b));
}

const sortedStrings = (list?: string[]) => [...(list ?? [])].sort();
const sameStrings = (a?: string[], b?: string[]) => {
  const sa = sortedStrings(a), sb = sortedStrings(b);
  return sa.length === sb.length && sa.every((x, i) => x === sb[i]);
};

const normAlso = (list: View["also"]) =>
  list.map((a) => JSON.stringify([a.name, a.version, a.neededBy, a.have ?? null, Boolean(a.part)])).sort();

const normParts = (list: View["parts"]) =>
  list.map((p) => JSON.stringify([p.name, p.version, p.side, p.have ?? null])).sort();

const normFiles = (list: View["optional"]) =>
  (list ?? []).map((f) => JSON.stringify([f.id, f.have, f.ticked, sortedStrings(f.needs), f.instead, f.cannot?.row ?? null]));

/** Whether a fresh `api.view` taken right before installing a subsequent place still matches what the player agreed to.
 *  Allowed to differ: `new` -> `in-library` (when an earlier place brought the mod into the Library), `running`, and
 *  `downloadBytes` (including when an earlier place brought needed mods into the Library). */
export function viewStillMatches(shown: View, fresh: View): boolean {
  const rowMatches = fresh.row === shown.row || (shown.row === "new" && fresh.row === "in-library");
  if (!rowMatches) return false;
  if ((shown.have ?? null) !== (fresh.have ?? null)) return false;
  if ((shown.from ?? null) !== (fresh.from ?? null)) return false;
  if ((shown.pack ?? null) !== (fresh.pack ?? null)) return false;
  if (Boolean(shown.newer) !== Boolean(fresh.newer)) return false;
  if ((shown.key ?? null) !== (fresh.key ?? null)) return false;
  if (!sameStrings(shown.keys, fresh.keys)) return false;
  if (Boolean(shown.stopped) !== Boolean(fresh.stopped)) return false;
  if (shown.stopped && fresh.stopped) {
    if (shown.stopped.message !== fresh.stopped.message || shown.stopped.pageUrl !== fresh.stopped.pageUrl || Boolean(shown.stopped.again) !== Boolean(fresh.stopped.again)) {
      return false;
    }
  }
  if (Boolean(shown.gameOnly) !== Boolean(fresh.gameOnly)) return false;
  if (Boolean(shown.update) !== Boolean(fresh.update)) return false;
  if (Boolean(shown.newOwner) !== Boolean(fresh.newOwner)) return false;
  if (Boolean(shown.withdrawn) !== Boolean(fresh.withdrawn)) return false;
  if (Boolean(shown.unknownFit) !== Boolean(fresh.unknownFit)) return false;
  if (Boolean(shown.serverBound) !== Boolean(fresh.serverBound)) return false;
  if (Boolean(shown.keepsNone) !== Boolean(fresh.keepsNone)) return false;
  if (!sameStrings(shown.leaves, fresh.leaves)) return false;
  if (!sameStrings(shown.players, fresh.players)) return false;
  if (!sameStrings(normParts(shown.parts), normParts(fresh.parts))) return false;
  if (!sameStrings(normAlso(shown.also), normAlso(fresh.also))) return false;
  if (Boolean(shown.nothing) !== Boolean(fresh.nothing)) return false;
  if (!sameStrings(normFiles(shown.optional), normFiles(fresh.optional))) return false;
  return true;
}
