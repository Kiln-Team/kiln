// What keeps an installed Kiln from starting, said beside "Kiln Runtime" (Play, the Deck's Home) with the words Kiln
// Doctor uses for the same finding (kiln_manage::doctor check_kiln_files, pages/doctor/words.ts): another dinput8.dll in
// the place of Kiln's, or none at all. The row said "Ready" there, because Kiln's install record is in the game.
import type { InstallState, ProxyKind } from "../api/commands";
import { t } from "../i18n";
import { shroudforgeInPlace } from "./shroudforge";

export type InTheWay = "foreign" | "sfBeside" | "sfOld" | "missing";

/** null: Kiln's own dinput8.dll is there, ShroudForge's starts Kiln, or Kiln is not installed. */
export function inTheWay(st: Pick<InstallState, "receipt" | "proxy" | "missingFiles" | "shroudforgeStartsKiln"> | null | undefined): InTheWay | null {
  if (!st?.receipt || st.shroudforgeStartsKiln) return null;
  const sf = shroudforgeInPlace(st);
  if (sf) return sf === "beside" ? "sfBeside" : "sfOld";
  if (st.proxy && st.proxy.kind !== "kiln" && st.proxy.kind !== "none") return "foreign";
  return st.missingFiles?.some((f) => f.toLowerCase() === "dinput8.dll") ? "missing" : null;
}

/** Doctor's title and text for it, in the player's language. */
export function inTheWayWords(st: InstallState | null | undefined): { title: string; text: string } | null {
  const why = inTheWay(st);
  if (!why) return null;
  const args = { version: st!.receipt!.runtime.version, files: (st!.missingFiles ?? []).slice(0, 6).join(", "), proxy: proxyName(st!.proxy?.kind ?? "unknown") ?? t("play.proxy.unknown") };
  return { title: t(`doctor.finding.kiln-files.${why}.title`, args), text: t(`doctor.finding.kiln-files.${why}.text`, args) };
}

/** The proxy DLL's owner in words: product names as they are, the launcher's own words translated. */
export function proxyName(kind: ProxyKind): string | undefined {
  switch (kind) {
    case "kiln": return t("play.proxy.kiln");
    case "none": return t("play.proxy.none");
    case "emf": return t("play.proxy.emf");
    case "unknown": return t("play.proxy.unknown");
    case "notdll": return t("play.proxy.notdll");
    case "chainloader": return t("play.proxy.chainloader");
    case "nativefolders": return t("play.proxy.nativefolders");
    default: return PROXY_PRODUCT[kind];
  }
}
const PROXY_PRODUCT: Partial<Record<ProxyKind, string>> = {
  shroudforge: "ShroudForge",
  eml: "EML", flame: "Flame (Creative Mode)", shroudlink: "shroudlink", modloaderproxy: "ModLoader Proxy",
  ultimateasiloader: "Ultimate ASI Loader", aldrich: "Aldrich Mod Menu",
  set: "Shrouded Engine Tweaks", enshwick: "Enshwick", greeneye: "Greeneye Loader", shroudtopia: "Shroudtopia",
  ember: "Ember", dllmod: "Enshrouded ModLoader", livemap: "Live Map", sharedxp: "Shared XP", reshade: "ReShade", optiscaler: "OptiScaler",
  embervaletoolkit: "Embervale Toolkit",
};
