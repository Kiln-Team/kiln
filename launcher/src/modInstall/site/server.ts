// What only kiln.nexus's updates have to say on a server: one that was taken down before the server started with it, which
// Kiln takes back, and a mod that a new version no longer holds.
import type { TFunction } from "../../i18n";
import { toast } from "../../ui";
import type { AutoReport, ServerEntry } from "../api";
import { siteT } from "./words";

/** An update that was taken down: it still waits (the server did not answer), or Kiln took it back. */
export const pulledWords = (e: Pick<ServerEntry, "state" | "pulled">) => (e.pulled ? siteT(e.state === "waiting" ? "server.pulled" : "server.recalled") : null);

/** Of mods an entry takes off the server: an update those its new version no longer has, a way back those the update had
 *  added. */
export const offWords = (t: TFunction, e: Pick<ServerEntry, "backOf">, names: string) =>
  (e.backOf === null ? siteT("install.leavesServer", { names }) : t("modInstall.undo.leaves", { names }));

/** After a check nobody started: what it took back, per server. (`deck`: its bar draws only a title.) */
export function sayRecalled(recalled: NonNullable<AutoReport["recalled"]>, deck: boolean) {
  for (const s of recalled) {
    const said = `${s.mods.join(", ")} · ${siteT("server.recalled")}`;
    if (deck) toast.info(`${s.name}: ${said}`, undefined, { ms: 8000 });
    else toast.info(s.name, said, { ms: 0 });
  }
}
