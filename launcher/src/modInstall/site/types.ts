// What kiln.nexus adds to the answers of mod_updates_* (kiln_manage::crucible::site::updates::{SiteNote, Question}).
import type { LibraryRef, ModKind } from "../../api/commands";
import type { PlanMod } from "../api";

/** What the list says of one mod of the profile. */
export interface SiteNote {
  kind: ModKind; id: string; name: string; version: string;
  /** The site took this version back. */
  pulled: boolean;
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

/** "Is your mod this project?", asked once. `versionId`: the site lists this very file. */
export interface Question { libraryRef: LibraryRef; name: string; project: string; versionId: string | null; version: string | null }

export interface SiteSaid { notes: SiteNote[]; questions: Question[] }

/** Only the player's yes lets it in: the project has another owner, or the copy did not come from it. */
export const needsYes = (m: PlanMod): boolean => !m.confirmed && m.source.provider === "catalog" && (m.source.ownerChanged === true || m.source.sameSource === false);
