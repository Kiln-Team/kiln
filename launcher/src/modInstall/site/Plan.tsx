// What the update window says of a group from kiln.nexus: what comes along and what goes, a beta, and the question
// before a mod that changed hands goes in. On the Deck that yes is a held A, as "Use the new source" is.
import { HoldButton } from "../../deck/ui";
import { Button } from "../../ui";
import type { Failed, Group } from "../api";
import { useOnDeck } from "../Frame";
import { needsYes } from "./types";
import { useSiteT } from "./words";
import "./style.css";

export const groupNeedsYes = (g: Group) => g.mods.some(needsYes);

/** A group that did not go in for want of that yes. */
export const siteReason = (f: Failed): "new-owner" | "new-source" | null => {
  const reason = (f.error.detail as { reason?: unknown } | null | undefined)?.reason;
  return reason === "new-owner" || reason === "new-source" ? reason : null;
};

/** The yes, in the window that says what did not go in. */
export function SiteResultYes({ failed, busy, disabled, onYes }: { failed: Failed; busy: boolean; disabled: boolean; onYes: () => void }) {
  const site = useSiteT();
  const words = site(siteReason(failed) === "new-owner" ? "owner.yes" : "owner.yesSource");
  return useOnDeck() ? <HoldButton id={`site-yes-${failed.group}`} disabled={disabled} onConfirm={onYes}>{words}</HoldButton>
    : <Button size="s" data-testid="site-yes" loading={busy} disabled={disabled} onClick={onYes}>{words}</Button>;
}

/** `said`: the player already said yes in this window. */
export function SiteGroupNotes({ group, said, onYes }: { group: Group; said: boolean; onYes: () => void }) {
  const site = useSiteT();
  const onDeck = useOnDeck();
  const asked = group.mods.filter(needsYes);
  const owner = asked.some((m) => m.source.ownerChanged === true);
  const yes = site(owner ? "owner.yes" : "owner.yesSource");
  return (
    <>
      {group.mods.some((m) => m.source.provider === "catalog" && m.source.beta) && <p className="k-mi-note warn">{site("plan.beta")}</p>}
      {group.brings?.map((a) => (
        <p key={`${a.kind}/${a.id}`} className="k-mi-note" data-testid="site-brings">
          {a.neededBy ? site("plan.needs", { name: a.name, version: a.version, by: a.neededBy }) : site("plan.brings", { name: a.name, version: a.version })}
        </p>
      ))}
      {group.leaves?.map((l) => <p key={`${l.kind}/${l.id}`} className="k-mi-note warn" data-testid="site-leaves">{site("plan.leaves", { name: l.name })}</p>)}
      {asked.length > 0 && (
        <div className="k-site-owner" data-testid="site-owner">
          <p className="k-mi-note warn">
            {owner && <strong>{site("owner.title", { name: asked.map((m) => m.name).join(", ") })}. </strong>}
            {site(owner ? "owner.body" : "owner.source")}
          </p>
          {said ? <p className="k-mi-note" role="status">{site("owner.said")}</p>
            : onDeck ? <HoldButton id={`site-yes-${group.id}`} onConfirm={onYes}>{yes}</HoldButton>
              : <Button size="s" data-testid="site-yes" onClick={onYes}>{yes}</Button>}
        </div>
      )}
    </>
  );
}
