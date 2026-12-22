// kiln.nexus in the mod list: what it says of a mod (a version it took back, one it no longer offers, one not checked
// with this Kiln, a new owner), with Remove and Go back for a pulled one, and the way to the mods it asks about.
// Kiln removes nothing by itself. All from what mod_updates_rows answers, so it stays while offline.
import { useQueryClient } from "@tanstack/react-query";
import { useEffect, useRef } from "react";
import * as commands from "../../api/commands";
import { DeckButton } from "../../deck/ui";
import { useT } from "../../i18n";
import { safeExternalUrl } from "../../pages/mods/details";
import { Button, toast } from "../../ui";
import { keyOf } from "../api";
import { askSite, goBack, openWindow, useModInstallStore, type SiteAsk } from "../flows";
import type { ModInstall, RowMod } from "../useModInstall";
import type { SiteNote } from "./types";
import { useSiteT } from "./words";
import "./style.css";

/** What kiln.nexus says of the version this row has (an answer from before a switch is about another one). */
export const noteOf = (mi: ModInstall, mod: RowMod): SiteNote | undefined =>
  mod.kind && mod.entry ? mi.data.site?.notes.find((n) => n.kind === mod.kind && n.id === mod.id && n.version === mod.entry!.version) : undefined;

/** The one thing a row has room for. */
export const noteWord = (n: SiteNote) => (n.pulled ? "row.pulled" : n.ownerChanged ? "row.newOwner" : n.gone ? "row.gone" : "row.outdated");

/** Back to the version the note names: by the update's own Undo when an update brought this one, which puts the mod's
 *  data back too; else the list takes that version from the Library. */
function useWayBack(mi: ModInstall, mod: RowMod, note: SiteNote) {
  const qc = useQueryClient();
  const to = note.goBack;
  if (!to) return null;
  const back = mi.back(mod);
  return {
    version: to.version,
    run: () => (back && back.version === to.version && back.hash === to.hash ? void goBack(qc, mi.at, back.history, true)
      : askSite({ do: "version", kind: note.kind, id: note.id, version: to.version, hash: to.hash })),
  };
}

const openPage = (url: string) => {
  const safe = safeExternalUrl(url);
  if (safe) void commands.appOpenUrl(safe).catch((e) => toast.error(e));
};

/** A row's line. */
export function SiteRowNote({ mi, mod, note }: { mi: ModInstall; mod: RowMod; note: SiteNote }) {
  const t = useT();
  const site = useSiteT();
  const back = useWayBack(mi, mod, note);
  return (
    <span className={"k-mi-note k-site-row" + (note.pulled || note.ownerChanged ? " warn" : "")} data-testid="site-row">
      <span title={site(noteWord(note))}>{site(noteWord(note))}</span>
      {note.pulled && (
        <>
          <button type="button" className="k-link" data-testid="site-remove" onClick={() => askSite({ do: "remove", kind: note.kind, id: note.id })}>{t("common.remove")}</button>
          {back && <button type="button" className="k-link" data-testid="site-goback" onClick={back.run}>{t("modInstall.goBack", { version: back.version })}</button>}
        </>
      )}
    </span>
  );
}

/** Every sentence there is to say about the mod. */
function useSentences(mi: ModInstall, note: SiteNote): string[] {
  const site = useSiteT();
  const who = { name: note.name, version: note.version };
  const out: string[] = [];
  if (note.pulled) out.push(site(note.goBack ? "note.pulled" : "note.pulledNoBack", who));
  if (note.gone) out.push(site("note.gone", who));
  if (note.ownerChanged) out.push(site("note.newOwner", who));
  if (note.outdated) out.push(site("note.outdated", who));
  if (note.pulled && note.with.length) {
    const names = note.with.map((key) => mi.data.site?.notes.find((n) => keyOf(n) === key)?.name ?? key.slice(key.indexOf("/") + 1));
    out.push(site("note.with", { names: names.join(", ") }));
  }
  return out;
}

/** The details panel's part. */
export function SiteDetails({ mi, mod, note }: { mi: ModInstall; mod: RowMod; note: SiteNote }) {
  const t = useT();
  const back = useWayBack(mi, mod, note);
  const sentences = useSentences(mi, note);
  const page = note.pageUrl && safeExternalUrl(note.pageUrl) ? note.pageUrl : null;
  return (
    <div className={"k-site-note" + (note.pulled || note.ownerChanged ? " warn" : "")} data-testid="site-note">
      {sentences.map((s) => <p key={s}>{s}</p>)}
      {(note.pulled || page) && (
        <div className="k-mi-actions">
          {note.pulled && <Button size="s" variant="danger" data-testid="site-note-remove" onClick={() => askSite({ do: "remove", kind: note.kind, id: note.id })}>{t("common.remove")}</Button>}
          {note.pulled && back && <Button size="s" data-testid="site-note-goback" onClick={back.run}>{t("modInstall.goBack", { version: back.version })}</Button>}
          {page && <button type="button" className="k-link" onClick={() => openPage(page)}>{t("modInstall.openPage")}</button>}
        </div>
      )}
    </div>
  );
}

/** The same on a Deck mod's page. */
export function SiteDeckNote({ mi, mod, note }: { mi: ModInstall; mod: RowMod; note: SiteNote }) {
  const t = useT();
  const back = useWayBack(mi, mod, note);
  const sentences = useSentences(mi, note);
  return (
    <div className="k-mi-page-line k-site-deck" data-testid="deck-site-note">
      {sentences.map((s) => <p key={s} className="deck-note">{s}</p>)}
      {note.pulled && back && <DeckButton id="site-goback" autoFocus onClick={back.run}>{t("modInstall.goBack", { version: back.version })}</DeckButton>}
      {note.pulled && <DeckButton id="site-remove" onClick={() => askSite({ do: "remove", kind: note.kind, id: note.id })}>{t("common.remove")}</DeckButton>}
    </div>
  );
}

/** Above the list, while there is a mod that may be the site's and the player was not asked yet. */
export function SiteStrip({ mi }: { mi: ModInstall }) {
  const site = useSiteT();
  const questions = mi.data.site?.questions ?? [];
  if (!questions.length) return null;
  return (
    <div className="k-mi-strip">
      <span role="status" data-testid="site-questions">{site("match.strip", { count: questions.length })}</span>
      <button type="button" className="k-link" data-testid="site-look" onClick={() => openWindow({ kind: "match", at: mi.at, questions })}>{site("match.open")}</button>
    </div>
  );
}

/** The same among the Deck's Mods buttons. */
export function SiteDeckButton({ mi }: { mi: ModInstall }) {
  const t = useT();
  const site = useSiteT();
  const questions = mi.data.site?.questions ?? [];
  if (!questions.length) return null;
  return (
    <DeckButton id="mods-site-match" a={t("common.open")} onClick={() => openWindow({ kind: "match", at: mi.at, questions })}>{site("match.deck", { count: questions.length })}</DeckButton>
  );
}

/** The mods screen carries out what a warning's button asked for. */
export function useAskedSite(act: (asked: SiteAsk) => void) {
  const asked = useModInstallStore((s) => s.asked);
  const latest = useRef(act);
  latest.current = act;
  useEffect(() => {
    if (!asked) return;
    useModInstallStore.setState({ asked: null });
    latest.current(asked);
  }, [asked]);
}
