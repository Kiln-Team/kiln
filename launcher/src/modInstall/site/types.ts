// What kiln.nexus adds to the answers of mod_updates_* (kiln_manage::crucible::site::updates::{SiteNote, Asked, Together}).
import type { LibraryRef, ModKind } from "../../api/commands";
import type { PlanMod } from "../api";

/** What the list says of one mod of the profile. */
export interface SiteNote {
  kind: ModKind; id: string; name: string; version: string;
  /** The site took this version down: the file may be harmful, or no reason is given. */
  pulled: "harmful" | "removed" | null;
  /** The site offers nothing of this project any more. */
  gone: boolean;
  /** It failed a later check against a newer Kiln. */
  outdated: boolean;
  ownerChanged: boolean;
  /** With `pulled`: the newest earlier version in the Library that was not pulled itself. */
  goBack: LibraryRef | null;
  /** Keys of the profile's other mods that came in the same download. */
  with: string[];
  pageUrl: string | null;
}

/** "Is your mod this project?", asked once for all mods of a download (`names`, and `mods`: their keys). The answer goes
 *  in for `libraryRef` and counts for all. `file`: the site lists this very file. `adult`: the project is labelled so. */
export interface Question {
  libraryRef: LibraryRef; name: string; project: string; owner: string | null; file: { versionId: string; version: string; sha256: string } | null;
  names: string[]; mods: string[]; adult?: boolean;
}

/** The mods (keys) of the profile that came in one download, at least two: a choice about updates counts for all. */
export interface Together { name: string; mods: string[] }

/** A project whose version here has optional files: its mods (keys), and the link its window opens by. */
export interface WithFiles { mods: string[]; link: string }

export interface SiteSaid { notes: SiteNote[]; questions: Question[]; downloads: Together[]; optional?: WithFiles[] }

/** Only the player's yes lets it in: the project has another owner, or the copy did not come from it. */
export const needsYes = (m: PlanMod): boolean => !m.confirmed && m.source.provider === "catalog" && (m.source.ownerChanged === true || m.source.sameSource === false);
