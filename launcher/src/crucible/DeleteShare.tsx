// "Delete the shared pack" (since 1.0.5), wherever the launcher shows the link and code of a pack shared from here: a
// profile's (Share.tsx, DeckCrucible.tsx), a server's (ServerPlayersPack.tsx) and one published from Pack Studio
// (PublishTab.tsx). Asks first, says why when Crucible did not do it, and stays open then to be tried again. The engine
// (kiln_manage::crucible::delete) forgets the share only once the pack is gone. A share that still uploads is stopped
// first.
import { useQueryClient } from "@tanstack/react-query";
import { useState } from "react";
import * as api from "../api/commands";
import type { CrucibleShared, CrucibleStatus, SharedPlace, StudioVisibility } from "../api/commands";
import { DeckSignIn } from "../community/SignIn";
import { useCommunityUi } from "../community/state";
import { DeckButton, Dialog } from "../deck/ui";
import { t, useT } from "../i18n";
import { Button, Modal, toast, waitTask } from "../ui";
import { errorText } from "../ui/format";
import { crk, useCrucibleStatus } from "./state";

/** The pack to delete, as the window that shows it knows it. */
export interface DeleteShare {
  what: SharedPlace;
  /** Its id: this one is deleted, never another that took its place meanwhile. */
  pack: string;
  code: string; visibility: StudioVisibility;
  /** It belongs to a Discord account (else to this PC). */
  account: boolean;
  /** The task that uploads it now. */
  upload?: string | null;
}

/** Only who shared a pack can delete it: this PC with the link's owner key, or the account it belongs to (signed out: its
 *  sign-in is asked for; signed in as someone else: never). */
export const canDelete = (s: CrucibleShared | null | undefined, status: CrucibleStatus | undefined): s is CrucibleShared =>
  !!s && (s.requiresSignIn ? !status?.account || !s.pack.owner || status.account.id === s.pack.owner.id : !!s.keyHere);

/** An error's detail: the reason, a moderator's own words, and what is shared there now. */
const detailOf = (e: unknown) => (api.toKilnError(e).detail ?? {}) as
  { delete?: string; reason?: string | null; pack?: string; code?: string | null; visibility?: StudioVisibility; account?: boolean };

/** Why it was not deleted, and what to do. */
export function deleteProblem(e: unknown, account: boolean): string {
  const k = api.toKilnError(e);
  switch (detailOf(e).delete) {
    case "signedOut": return t("crucible.delete.signIn");
    case "banned": return t("crucible.delete.banned");
    case "refused": return k.message;
    case "notThisPc": return t("crucible.delete.notThisPc");
    case "notFound": return account ? t("crucible.delete.notYours") : t("crucible.delete.notFound");
    case "changed": return t("crucible.delete.changed");
    case "busy": return t("crucible.delete.busy");
    case "later": return t("crucible.delete.later");
    case "offline": return t("crucible.delete.offline");
    case "uploading": return t("crucible.delete.stillUploading");
    default: return errorText(k);
  }
}

/** The question. `onDeleted`: the pack is gone and the share forgotten (the window shows it so). */
export function DeleteShareDialog({ share: first, deck, onClose, onDeleted }: { share: DeleteShare; deck?: boolean; onClose: () => void; onDeleted: () => void }) {
  const t = useT();
  const qc = useQueryClient();
  const status = useCrucibleStatus();
  // what the question says, and what is deleted: it follows what the last try found
  const [share, setShare] = useState(first);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState<unknown>(null);
  const [signIn, setSignIn] = useState(false);
  const { delete: why, reason } = error ? detailOf(error) : {};
  const mustSignIn = share.account && (status.data?.signedIn === false || why === "signedOut");
  const go = async () => {
    setBusy(true);
    setError(null);
    try {
      if (share.upload) {
        await api.taskCancel(share.upload).catch(() => {});
        await waitTask(share.upload).catch(() => {});
        setShare((s) => ({ ...s, upload: null }));
      }
      await api.crucibleUnshare(share.what, share.pack, share.visibility);
      void qc.invalidateQueries({ queryKey: ["crucible_open"] });
      toast.ok(t("crucible.delete.done"), t("crucible.delete.doneText"));
      onDeleted();
    } catch (e) {
      const { pack, code, visibility, account } = detailOf(e);
      setShare((s) => ({ ...s, ...(pack && { pack, code: code ?? "", account: account ?? s.account }), ...(visibility && { visibility }) }));
      setError(e);
      setBusy(false);
    }
  };
  // signed in (again): the question stands as it was, and Delete asks with the new session
  const signedIn = () => { setSignIn(false); setError(null); void qc.invalidateQueries({ queryKey: crk.status }); };
  const said = error ? deleteProblem(error, share.account) : mustSignIn ? t("crucible.delete.signIn") : null;
  const body = (
    <div className="k-stack" style={{ gap: 12 }} data-testid="share-delete">
      <ul style={{ margin: 0, paddingInlineStart: 20, display: "grid", gap: 6 }}>
        {share.upload && <li data-testid="share-delete-uploading">{t("crucible.delete.uploading")}</li>}
        <li>{t("crucible.delete.link", { code: share.code })}</li>
        {share.visibility === "public" && <>
          <li data-testid="share-delete-public">{t("crucible.delete.public")}</li>
          <li data-testid="share-delete-public-files">{t("crucible.delete.publicFiles")}</li>
        </>}
        <li>{t("crucible.delete.installed")}</li>
        <li>{"profile" in share.what ? t("crucible.delete.keepsProfile") : "server" in share.what ? t("crucible.delete.keepsServer") : t("crucible.delete.keepsStudio")}</li>
        <li>{t("crucible.delete.undo")}</li>
      </ul>
      {said && <p role="alert" style={{ margin: 0 }} className={error ? "k-tone-err" : undefined} data-testid="share-delete-said">{said}</p>}
      {reason && <p style={{ margin: 0, overflowWrap: "anywhere" }} data-testid="share-delete-reason">{reason}</p>}
    </div>
  );
  const title = t("crucible.delete.title");
  const dead = why === "notThisPc" || why === "banned";
  if (deck) {
    return (
      <>
        <Dialog name="share-delete" title={title} wide onClose={() => { if (!busy) onClose(); }} backLabel={t("common.cancel")} buttons={<>
          <DeckButton id="share-delete-no" autoFocus disabled={busy} onClick={onClose}>{t("common.cancel")}</DeckButton>
          {mustSignIn ? <DeckButton primary id="share-delete-signin" onClick={() => setSignIn(true)}>{t("crucible.share.signIn")}</DeckButton>
            : !dead && <DeckButton danger id="share-delete-go" disabled={busy} onClick={() => void go()}>{busy ? t("crucible.delete.deleting") : t("common.delete")}</DeckButton>}
        </>}>
          {body}
        </Dialog>
        {signIn && <DeckSignIn onClose={() => setSignIn(false)} onDone={signedIn} />}
      </>
    );
  }
  return (
    <Modal open onClose={onClose} locked={busy} width={520} title={title} footer={<>
      <Button variant="ghost" onClick={onClose} disabled={busy}>{t("common.cancel")}</Button>
      {mustSignIn ? <Button variant="primary" onClick={() => useCommunityUi.getState().openSignIn(false, signedIn)} data-testid="share-delete-signin">{t("crucible.share.signIn")}</Button>
        : !dead && <Button variant="danger" loading={busy} onClick={() => void go()} data-testid="share-delete-go">{t("common.delete")}</Button>}
    </>}>
      {body}
    </Modal>
  );
}
