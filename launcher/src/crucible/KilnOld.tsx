// A pack version that asks for a newer Kiln than this launcher brings (kiln_manage::modpack::pack::kiln_fit): the preview, the
// update screen and what lists an update say it in the same words.
import { useNavigate } from "react-router-dom";
import { toKilnError, type CrucibleUpdate, type PackKilnFit } from "../api/commands";
import { compareKilnVersions } from "../api/statusFeed";
import { useUpdate } from "../api/update";
import { t, useT } from "../i18n";
import { Banner, Button } from "../ui";

/** The Kiln version a pack needs, as a player reads it: "0.2.0-dev.31" for ">=0.2.0-dev.31" (the line says "or newer"). */
export const neededKiln = (m: { kiln: PackKilnFit }) => (m.kiln.needs ?? "").replace(/^[\s>=~^v]+/, "");

/** "Needs Kiln 0.2.0-dev.31 or newer."; null: this Kiln will do (or the version could not be read). */
export const kilnOld = (kiln: PackKilnFit | null | undefined): string | null =>
  kiln && !kiln.ok ? t("crucible.preview.kilnOld", { version: neededKiln({ kiln }) }) : null;

/** An installed pack's newer version that this Kiln (`has`, AppInfo.kiln) cannot use; null: it can (or the version could
 *  not be read). */
export const newerNeedsKiln = (u: CrucibleUpdate, has: string | undefined): string | null =>
  u.kiln && !u.kiln.ok ? t("crucible.banner.needsKiln", { version: u.to.version, needs: neededKiln({ kiln: u.kiln }), has: has ?? "" }) : null;

/** "Update Kiln" beside that sentence: only when the launcher has found an update on the player's own channel that is new
 *  enough. Another channel is never suggested. */
export function UpdateKilnFor({ kiln }: { kiln: PackKilnFit | null | undefined }) {
  const t = useT();
  const nav = useNavigate();
  const s = useUpdate();
  const offered = s?.ready?.version ?? s?.available?.version;
  if (!kiln || kiln.ok || !offered || compareKilnVersions(offered, neededKiln({ kiln })) < 0) return null;
  return <Button size="s" onClick={() => nav("/settings#updates")} data-testid="crucible-update-kiln">{t("crucible.preview.updateKiln")}</Button>;
}

/** [`kilnOld`]'s sentence for a pack the backend refused for its Kiln (the error's detail names the versions); null: another
 *  error. */
export function kilnOldIn(e: unknown): string | null {
  const fit = (toKilnError(e).detail as { kiln?: { needs?: string | null; ok?: boolean | null } } | null | undefined)?.kiln;
  return fit?.ok === false ? kilnOld({ needs: fit.needs ?? null, ok: false }) : null;
}

/** The notice with its button. The range is held against the Kiln this launcher brings, so only a newer launcher helps:
 *  the button opens its updates. */
export function KilnOldBanner({ kiln, onLeave }: { kiln: PackKilnFit | null | undefined; onLeave: () => void }) {
  const t = useT();
  const nav = useNavigate();
  const text = kilnOld(kiln);
  return text && (
    <div data-testid="crucible-kiln-old">
      <Banner tone="err" title={t("crucible.preview.kilnOldTitle")} actions={<Button size="s" onClick={() => { onLeave(); nav("/settings#updates"); }}>{t("crucible.preview.updateKiln")}</Button>}>{text}</Banner>
    </div>
  );
}
