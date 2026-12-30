// Separate from the public moderation link. The native command owns the destination and the session.
import { useQuery } from "@tanstack/react-query";
import { Bug, CircleCheck } from "lucide-react";
import { useRef, useState } from "react";
import { DeckButton, Dialog } from "../../../deck/ui";
import { DeckSignIn } from "../../../community/SignIn";
import { useCommunityUi, useShown } from "../../../community/state";
import { Button, Modal } from "../../../ui";
import { useSiteT } from "../words";
import { feedback, submitBug, type Project } from "./api";

export function ReportBug({ mod, installed, deck = false }: { mod: Project; installed: string | null; deck?: boolean }) {
  const st = useSiteT();
  const communityShown = useShown();
  const [pair, setPair] = useState(false);
  const policy = useQuery({
    queryKey: ["mod-feedback", mod.id],
    queryFn: () => feedback(mod.id),
    retry: false,
    staleTime: 0,
  });
  const [show, setShow] = useState(false);
  const [title, setTitle] = useState("");
  const [description, setDescription] = useState("");
  const [version, setVersion] = useState(installed ?? "");
  const [result, setResult] = useState<"draft" | "sending" | "sent" | "failed">("draft");
  const sending = useRef(false);
  const sent = result === "sent";
  const busy = result === "sending";
  const close = () => {
    if (sending.current) return;
    if (sent) { setTitle(""); setDescription(""); setResult("draft"); }
    setShow(false);
  };
  const onSignedIn = () => {
    void policy.refetch().then(({ data }) => { if (data?.enabled && data.signedIn) setShow(true); });
  };
  const start = () => {
    if (!version && installed) setVersion(installed);
    if (policy.data?.signedIn) setShow(true);
    else if (deck) setPair(true);
    else useCommunityUi.getState().openSignIn(false, onSignedIn);
  };
  const send = async () => {
    if (sending.current || sent || !title.trim() || !description.trim()) return;
    sending.current = true;
    setResult("sending");
    try {
      await submitBug(mod.id, { title: title.trim(), description: description.trim(), version: version.trim() || null });
      setResult("sent");
    } catch {
      setResult("failed");
      void policy.refetch();
    } finally { sending.current = false; }
  };
  if ((!policy.data?.enabled || (!communityShown && !policy.data.signedIn)) && !show && !pair) return null;
  const disabled = busy || !title.trim() || !description.trim() || policy.data?.enabled !== true;
  const cancel = sent ? st("bug.done") : st("browse.older.cancel");
  const body = sent ? <p role="status" className="k-bug-sent"><CircleCheck aria-hidden />{st("bug.sent")}</p>
    : <div className="k-bug-form">
      <strong dir="auto">{mod.title}</strong>
      <p>{st("bug.privacy")}</p>
      <label>{st("bug.title")}<input data-autofocus data-deck-autofocus={deck ? "" : undefined} required maxLength={120} value={title} disabled={busy} onChange={e => setTitle(e.target.value)} /></label>
      <label>{st("bug.version")}<input maxLength={80} value={version} disabled={busy} onChange={e => setVersion(e.target.value)} /></label>
      <label>{st("bug.description")}<textarea required maxLength={4000} rows={deck ? 3 : 5} value={description} disabled={busy} onChange={e => setDescription(e.target.value)} /></label>
      {deck && <p className="deck-note">{st("browse.deck.keyboard")}</p>}
      {result === "failed" && <p role="alert">{st("bug.failed")}</p>}
    </div>;
  if (deck) return <>
    <DeckButton id="bw-bug" onClick={start}><Bug aria-hidden />{st("bug.action")}</DeckButton>
    {pair && <DeckSignIn onClose={() => setPair(false)} onDone={onSignedIn} />}
    {show && <Dialog name="browse-bug" title={st("bug.action")} wide locked={busy} onClose={close} backLabel={cancel}
      buttons={<>
        <DeckButton id="bw-bug-done" disabled={busy} onClick={close}>{cancel}</DeckButton>
        {!sent && <DeckButton primary id="bw-bug-send" disabled={disabled} onClick={() => void send()}>{st("bug.send")}</DeckButton>}
      </>}>{body}</Dialog>}
  </>;
  return (
    <li>
      <button type="button" className="k-link" data-testid="mod-bug-open" onClick={start}><Bug aria-hidden />{st("bug.action")}</button>
      {show && <Modal open locked={busy} onClose={close} width={560} title={st("bug.action")}
        footer={<>
          <Button disabled={busy} onClick={close}>{cancel}</Button>
          {!sent && <Button variant="primary" data-testid="mod-bug-send" loading={busy} disabled={disabled}
            onClick={() => void send()}>{st("bug.send")}</Button>}
        </>}>{body}</Modal>}
    </li>
  );
}
