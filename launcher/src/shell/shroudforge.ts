// ShroudForge's dinput8.dll where Kiln's belongs (kiln#517). Its installer, its Updater or a ZIP unpacked into the game
// folder puts it there, and Kiln doesn't start then.
import type { InstallState } from "../api/commands";

/** - "beside": this ShroudForge (1.8.6 and newer) can run beside Kiln. Kiln's installer keeps it as
 *    shroudforge-loader.dll, and it goes on running its own mods.
 *  - "old": it can't. Kiln's installer moves its dinput8.dll to kiln/backups/, and Kiln runs the ShroudForge mods.
 *  - null: no ShroudForge there, or one that starts Kiln itself (Kiln's proxy lies beside it as kiln-loader.dll). */
export type ShroudforgeInPlace = "beside" | "old" | null;

export function shroudforgeInPlace(
  st: Pick<InstallState, "proxy" | "shroudforgeStartsKiln"> | null | undefined,
): ShroudforgeInPlace {
  if (st?.proxy?.kind !== "shroudforge" || st.shroudforgeStartsKiln) return null;
  return st.proxy.chainable ? "beside" : "old";
}
