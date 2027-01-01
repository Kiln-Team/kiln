// The question before a step back to a Kiln without room for one of the player's worlds (since 1.1.2): which worlds, what
// that Kiln does to each, and three ways on: the newer Kiln stays (first and preselected), a backup and then back, or back
// without one. Mounted by SfiWarningDialog.tsx's hosts; the rule and the words are shell/olderKiln.ts's.
import { useEffect, useRef, useState } from "react";
import { useQueryClient } from "@tanstack/react-query";
import * as api from "../api/commands";
import { qk } from "../api/hooks";
import { DeckButton, Dialog } from "../deck/ui";
import { useT } from "../i18n";
import { sk } from "../pages/servers/serverApi";
import { backupLines, canBackUp, shortKiln, worldLines, worldTitle } from "../shell/olderKiln";
import type { StartAsk } from "../shell/sfiWarnings";
import { MIN_SAFE_KILN_VERSION, formatOvergrownWorld } from "../shell/voxelGuard";
import { Banner, Button, Modal, errorText, toast, waitTask } from "../ui";

export function OlderKilnDialog({ ask, deck }: { ask: Extract<StartAsk, { kind: "older-kiln" }>; deck?: boolean }) {
  const t = useT();
  const qc = useQueryClient();
  const [busy, setBusy] = useState(false);
  const [failed, setFailed] = useState<string | null>(null);
  const body = useRef<HTMLDivElement>(null);
  const { older, voxel } = ask;
  const version = older.version && shortKiln(older.version);
  const count = older.places.reduce((n, p) => n + p.worlds.length, 0);
  const title = version ? t("olderKiln.title", { version, count }) : t("olderKiln.titleUnknown", { count });

  // the buttons were off during the backup, so the focus is lost: back to the safe answer
  useEffect(() => {
    if (failed !== null && !busy) body.current?.closest('[role="dialog"]')?.querySelector<HTMLElement>('[data-testid="older-kiln-stay"], [data-deck-id="older-kiln-stay"]')?.focus({ preventScroll: true });
  }, [failed, busy]);

  const stay = () => { ask.stay(); ask.answer(false); };
  const backUp = async () => {
    setBusy(true);
    setFailed(null);
    try {
      for (const p of older.places) {
        if (p.gameId) {
          const files = p.worlds.flatMap((w) => w.files).concat(voxel?.worlds.map((w) => w.path) ?? []);
          await api.savesBackup(p.gameId, version && t("voxelGuard.rollback.backupNote", { version }), [...new Set(files)]);
          void qc.invalidateQueries({ queryKey: qk.backups(p.gameId) });
        } else if (p.serverId) {
          await waitTask(await api.serverBackupCreate(p.serverId));
          void qc.invalidateQueries({ queryKey: sk.backups(p.serverId) });
        }
      }
      toast.ok(t("voxelGuard.backupDoneTitle"));
      ask.answer(true);
    } catch (e) {
      setFailed(errorText(e));
    } finally {
      setBusy(false);
    }
  };

  const content = (
    <div ref={body} className={deck ? "k-stack deck-scroll" : "k-stack"} style={{ gap: 10, overflowWrap: "anywhere" }} data-testid="older-kiln" aria-busy={busy}>
      {ask.switching && version && <p style={{ margin: 0 }}>{t("olderKiln.switchGame", { version })}</p>}
      {older.places.map((p) => p.worlds.map((w) => (
        <div key={`${p.gameId ?? p.serverId ?? ""} ${w.world}`} data-testid="older-kiln-world">
          <strong>{worldTitle(w, p, t)}</strong>
          {worldLines(w, older.version, t).map((line) => <p key={line} style={{ margin: "2px 0 0" }}>{line}</p>)}
        </div>
      )))}
      {voxel && <Banner tone="err" title={t("voxelGuard.dangerTitle")}>
        {voxel.worlds.length > 0 && t("voxelGuard.rollback.lead", { version: older.version ?? "", minVersion: MIN_SAFE_KILN_VERSION })}
        {voxel.worlds.map((w) => <div key={w.path || w.file}><strong>{formatOvergrownWorld(w, t)}</strong></div>)}
        {voxel.incomplete && <div>{t("voxelGuard.incomplete", { minVersion: MIN_SAFE_KILN_VERSION })}</div>}
      </Banner>}
      {ask.switching && older.places.some((p) => p.serverId) && <p style={{ margin: 0 }}>{t("olderKiln.switchServer")}</p>}
      {canBackUp(older) && backupLines(older, t).map((line) => <p key={line} className="k-hint" style={{ margin: 0 }} data-testid="older-kiln-note">{line}</p>)}
      {failed !== null && <div role="alert" data-testid="older-kiln-failed"><Banner tone="err" title={t("voxelGuard.backupFailed")}>{failed}</Banner></div>}
    </div>
  );
  const stayLabel = older.from ? t("olderKiln.stay", { version: shortKiln(older.from) }) : t("common.cancel");
  const backUpLabel = busy ? t("voxelGuard.backingUp") : t("olderKiln.backup");

  if (deck) {
    return (
      <Dialog name="older-kiln" title={title} wide locked={busy} onClose={() => ask.answer(false)} backLabel={t("common.cancel")}
        buttons={<>
          <DeckButton id="older-kiln-stay" primary autoFocus disabled={busy} onClick={stay}>{stayLabel}</DeckButton>
          {canBackUp(older) && <DeckButton id="older-kiln-backup" disabled={busy} onClick={() => void backUp()}>{backUpLabel}</DeckButton>}
          <DeckButton id="older-kiln-back" danger disabled={busy} onClick={() => ask.answer(true)}>{t("olderKiln.back")}</DeckButton>
        </>}>
        {content}
      </Dialog>
    );
  }
  return (
    <Modal open title={title} width={620} locked={busy} onClose={() => ask.answer(false)}
      footer={<>
        <Button variant="primary" data-autofocus="" className="k-foot-wraps" disabled={busy} onClick={stay} data-testid="older-kiln-stay">{stayLabel}</Button>
        {canBackUp(older) && <Button loading={busy} onClick={() => void backUp()} data-testid="older-kiln-backup">{backUpLabel}</Button>}
        <Button variant="danger" disabled={busy} onClick={() => ask.answer(true)} data-testid="older-kiln-back">{t("olderKiln.back")}</Button>
      </>}>
      {content}
    </Modal>
  );
}
