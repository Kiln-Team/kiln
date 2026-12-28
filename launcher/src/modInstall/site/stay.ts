// "Stay on this version", asked for with an older version that a page picked: set once that version is in.
import type { QueryClient } from "@tanstack/react-query";
import { serverMods, type LibraryRef, type ModKind } from "../../api/commands";
import { toast } from "../../ui";
import { setChoice } from "../flows";
import { siteT } from "./words";

/** Server installs can need a hand-off to another page before the mod is available. */
export async function stayOn(qc: QueryClient, mod: { kind: ModKind; id: string } | null | undefined, name: string, version: string) {
  if (mod) await setChoice(qc, { what: "mod", kind: mod.kind, id: mod.id, choice: "stay" });
  else toast.info(siteT("browse.older.later", { name, version }), undefined, { ms: 0 });
}

/** The server can accept just part of a group. A dependency alone must never pin the old copy. */
export async function stayAfterAdd(qc: QueryClient, server: string, ref: LibraryRef, name: string, version: string) {
  const installed = await serverMods(server).catch(() => []);
  const found = installed.some(({ source }) => source && source.kind === ref.kind && source.id === ref.id
    && source.version === ref.version && source.hash === ref.hash);
  await stayOn(qc, found ? ref : null, name, version);
}
