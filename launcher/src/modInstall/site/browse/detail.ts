// The active game's profile and the place picked for Browse can be different, even with the same id.
import { useMemo } from "react";
import { serverGet, studioGet, type StudioSummary } from "../../../api/commands";
import type { Mark, Project } from "./api";
import { takesMods, useBrowse, useMarks, type Place, type Places } from "./state";
import { siteT } from "../words";

export function currentProfile({ gameId, profiles, active }: Places) {
  return gameId && active ? profiles.find((p) => p.target.kind === "profile" && p.target.id === active) ?? null : null;
}

export function isCurrent(place: Place | null, current: string | null) {
  return !!current && place?.target.kind === "profile" && place.target.id === current;
}

/** A mod installed from a file or another site is present even if kiln.nexus doesn't manage that copy. */
export function hasCopy(mark?: Mark): mark is Mark & { have: "installed" | "elsewhere" } {
  return mark?.have === "installed" || mark?.have === "elsewhere";
}

export function copyDetails(st: typeof siteT, where: string, mark: Mark) {
  const source = mark.have === "elsewhere" && (mark.from === "github" ? "GitHub" : mark.from === "nexus" ? "Nexus Mods" : st("browse.action.localFile"));
  return [where, mark.version, source, !mark.on && st("browse.action.disabled")].filter(Boolean).join(" · ");
}

/** The add-ons its page shows, and what the place has of them. Adult ones follow the switch of the list. */
export function useAddons(mod: Project, places: Places) {
  const hide = useBrowse((s) => s.filters.hideAdult);
  const list = useMemo(() => (mod.addons ?? []).filter((a) => !a.adult || !hide), [mod.addons, hide]);
  const ids = useMemo(() => (list.length ? [list.map((a) => a.id)] : []), [list]);
  return { list, marks: useMarks(ids, places.now?.target ?? null, places.gameId) };
}

/** Reuse the page's mark when it is already asking about the active profile. */
export function useCurrentCopy(project: string, places: Places, selected?: Mark) {
  const current = currentProfile(places);
  const here = isCurrent(places.now, current?.target.id ?? null);
  const ids = useMemo(() => [[project]], [project]);
  const active = useMarks(ids, here ? null : current?.target ?? null, places.gameId);
  return { current, here, mine: here ? selected : active.of(project) };
}

export interface Destination extends Place {
  /** The Studio source, distinct from the profile it uses. Absent for a server. */
  pack?: { id: string; version: string; profile: string };
}

/** Only local Studio sources with their backing profile. Installed modpacks and test copies are not sources. */
export function packDestinations(list: StudioSummary[], profiles: { id: string; name: string }[]): Destination[] {
  const byId = new Map(profiles.map((p) => [p.id, p]));
  return list.flatMap((p) => {
    const profile = byId.get(p.profile);
    return profile ? [{ target: { kind: "profile" as const, id: profile.id }, name: p.name, pack: { id: p.id, version: p.version, profile: profile.name } }] : [];
  });
}

/** Adding never replaces a present (even disabled) copy silently. A newer offer has its own explicit Update.
 *  A copy from elsewhere goes to the installer's replacement question. */
export function destinationAction(mark: Mark | undefined, exactVersion?: string) {
  if (!mark || mark.waiting) return null;
  if (mark.have !== "installed") return "add";
  return !exactVersion && mark.update ? "update" : null;
}

/** Recheck the mapping just before each write, including after an install-window question. The engine
 *  verifies the target itself during planning and again at task start. */
export async function verifyDestination({ target, pack, name }: Destination) {
  if (pack) {
    const studio = await studioGet(pack.id);
    if (target.kind === "profile" && studio.source.id === pack.id && studio.source.name === name && studio.source.profile === target.id && studio.profileName != null) return;
  } else if (target.kind === "server") {
    const server = await serverGet(target.id);
    if (server.id === target.id && server.name === name && takesMods(server)) return;
  }
  throw new Error(siteT("install.changed"));
}
