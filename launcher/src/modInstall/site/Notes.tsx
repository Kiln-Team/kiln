// kiln.nexus in the mod list: what it says of a mod (a version it took down, one it no longer offers, one not checked
// with this Kiln, a new owner), and the way to the mods it asks about. A version it took down leads with Update when a
// good newer one is there, then Go back and Remove: Kiln removes nothing by itself. All from what mod_updates_rows
// answers, so it stays while offline.
import { useQueryClient } from "@tanstack/react-query";
import { useEffect, useRef, type ReactNode } from "react";
import * as commands from "../../api/commands";
import { DeckButton } from "../../deck/ui";
import { useT } from "../../i18n";
import { safeExternalUrl } from "../../pages/mods/details";
import { Button, toast } from "../../ui";
import { keyOf } from "../api";
import { askSite, goBack, openWindow, useModInstallStore, type SiteAsk } from "../flows";
import type { ModInstall, RowMod } from "../useModInstall";
import type { Question, SiteNote } from "./types";
import { useSiteT } from "./words";
import "./style.css";

/** What kiln.nexus says of the version this row has (an answer from before a switch is about another one). */
export const noteOf = (mi: ModInstall, mod: RowMod): SiteNote | undefined =>
  mod.kind && mod.entry ? mi.data.site?.notes.find((n) => n.kind === mod.kind && n.id === mod.id && n.version === mod.entry!.version) : undefined;

/** The one thing a row has room for. */
export const noteWord = (n: SiteNote) => (n.pulled === "harmful" ? "row.harmful" : n.pulled ? "row.pulled" : n.ownerChanged ? "row.newOwner" : n.gone ? "row.gone" : "row.outdated");

/** A server on another computer over SSH: nothing here takes a mod off it, and only an update's own way back puts an
 *  older version on it. */
const outOfReach = (mi: ModInstall) => !!mi.data.server && !mi.data.server.canAuto && mi.data.server.reach !== "rented";

/** The version was taken down and there is a newer one to take: its Update comes first. */
export const leadsToUpdate = (mi: ModInstall, mod: RowMod) => !!noteOf(mi, mod)?.pulled && mi.offered(mod);

/** Back to the version the note names: by the update's own Undo when an update brought this one, which puts the mod's
 *  data back too; else the list takes that version from the Library. */
function useWayBack(mi: ModInstall, mod: RowMod, note: SiteNote) {
  const qc = useQueryClient();
  const to = note.goBack;
  if (!to) return null;
  const back = mi.back(mod);
  const own = back && back.version === to.version && back.hash === to.hash ? back : null;
  // (over SSH the update's own way back is the only one)
  if (!own && outOfReach(mi)) return null;
  return {
    version: to.version,
    run: () => (own ? void goBack(qc, mi.at, own.history, true)
      : askSite({ do: "version", kind: note.kind, id: note.id, version: to.version, hash: to.hash })),
  };
}

const openPage = (url: string) => {
  const safe = safeExternalUrl(url);
  if (safe) void commands.appOpenUrl(safe).catch((e) => toast.error(e));
};

/** A row's line. While the row has an Update, that is the way out, and the page has the others. */
export function SiteRowNote({ mi, mod, note }: { mi: ModInstall; mod: RowMod; note: SiteNote }) {
  const t = useT();
  const site = useSiteT();
  const back = useWayBack(mi, mod, note);
  return (
    <span className={"k-mi-note k-site-row" + (note.pulled || note.ownerChanged ? " warn" : "")} data-testid="site-row">
      <span title={site(noteWord(note))}>{site(noteWord(note))}</span>
      {note.pulled && !leadsToUpdate(mi, mod) && (
        <>
          {!outOfReach(mi) && <button type="button" className="k-link" data-testid="site-remove" onClick={() => askSite({ do: "remove", kind: note.kind, id: note.id })}>{t("common.remove")}</button>}
          {back && <button type="button" className="k-link" data-testid="site-goback" onClick={back.run}>{t("modInstall.goBack", { version: back.version })}</button>}
        </>
      )}
    </span>
  );
}

/** Every sentence there is to say about the mod: for a version that was taken down why, then what to do. */
function useSentences(mi: ModInstall, mod: RowMod, note: SiteNote, back: { version: string } | null): string[] {
  const t = useT();
  const site = useSiteT();
  const who = { name: note.name, version: note.version };
  const out: string[] = [];
  if (note.pulled) {
    const state = mi.state(mod);
    const say = [site(note.pulled === "harmful" ? "note.harmful" : "note.pulled", who)];
    if (leadsToUpdate(mi, mod)) say.push(site("note.update", { to: mi.data.offered.find((o) => keyOf(o) === keyOf(note))?.version ?? "" }));
    else {
      if (state?.is === "blocked" && state.blocked.why === "stays") say.push(site("note.stays", { to: state.blocked.version ?? "", ask: t("modInstall.choice.ask") }));
      const far = outOfReach(mi);
      if (far) say.push(back ? site("note.backOnly", { to: back.version }) : site("note.far"));
      else if (note.goBack) say.push(site("note.back", { to: note.goBack.version }));
      else if (note.pulled === "harmful") say.push(site("note.remove"));
      // (`note.far` says already who has to take it off)
      if (!far || back) say.push(site("note.itself"));
    }
    out.push(say.join(" "));
  } else if (note.gone) out.push(site("note.gone", who));
  if (note.ownerChanged) out.push(site("note.newOwner", who));
  if (note.outdated) out.push(site("note.outdated", who));
  if (note.pulled && note.with.length) {
    const names = note.with.map((key) => mi.data.site?.notes.find((n) => keyOf(n) === key)?.name ?? key.slice(key.indexOf("/") + 1));
    out.push(site("note.with", { names: names.join(", ") }));
  }
  return out;
}

/** The details panel's part. `update`: the mod's Update, which leads when the version was taken down. */
export function SiteDetails({ mi, mod, note, update }: { mi: ModInstall; mod: RowMod; note: SiteNote; update: ReactNode }) {
  const t = useT();
  const back = useWayBack(mi, mod, note);
  const sentences = useSentences(mi, mod, note, back);
  const page = note.pageUrl && safeExternalUrl(note.pageUrl) ? note.pageUrl : null;
  return (
    <div className={"k-site-note" + (note.pulled || note.ownerChanged ? " warn" : "")} data-testid="site-note">
      {sentences.map((s) => <p key={s}>{s}</p>)}
      {(note.pulled || page) && (
        <div className="k-mi-actions">
          {update}
          {note.pulled && back && <Button size="s" data-testid="site-note-goback" onClick={back.run}>{t("modInstall.goBack", { version: back.version })}</Button>}
          {note.pulled && !outOfReach(mi) && <Button size="s" variant="danger" data-testid="site-note-remove" onClick={() => askSite({ do: "remove", kind: note.kind, id: note.id })}>{t("common.remove")}</Button>}
          {page && <button type="button" className="k-link" onClick={() => openPage(page)}>{t("modInstall.openPage")}</button>}
        </div>
      )}
    </div>
  );
}

/** The same on a Deck mod's page. The focus starts on the first way out. */
export function SiteDeckNote({ mi, mod, note, update }: { mi: ModInstall; mod: RowMod; note: SiteNote; update: ReactNode }) {
  const t = useT();
  const back = useWayBack(mi, mod, note);
  const sentences = useSentences(mi, mod, note, back);
  return (
    <div className={"k-mi-page-line k-site-deck" + (note.pulled ? " warn" : "")} data-testid="deck-site-note">
      {sentences.map((s) => <p key={s} className="deck-note">{s}</p>)}
      {update}
      {note.pulled && back && <DeckButton id="site-goback" autoFocus={!update} onClick={back.run}>{t("modInstall.goBack", { version: back.version })}</DeckButton>}
      {note.pulled && <DeckButton id="site-remove" onClick={() => askSite({ do: "remove", kind: note.kind, id: note.id })}>{t("common.remove")}</DeckButton>}
    </div>
  );
}

/** Under the three choices: the mod came in a download with others, so the choice is theirs too. */
export function SiteTogether({ mi, mod, className }: { mi: ModInstall; mod: RowMod; className: string }) {
  const site = useSiteT();
  const key = mod.kind ? keyOf({ kind: mod.kind, id: mod.id }) : "";
  const all = mi.data.site?.downloads.find((d) => d.mods.includes(key));
  return all ? <p className={className} data-testid="site-together">{site(all.mods.length === 2 ? "choice.both" : "choice.together", { count: all.mods.length, name: all.name })}</p> : null;
}

/** How many mods the questions are about: one of them can be about a whole download. */
const asked = (questions: Question[]) => questions.reduce((n, q) => n + q.names.length, 0);

/** Above the list, while there is a mod that may be the site's and the player was not asked yet. */
export function SiteStrip({ mi }: { mi: ModInstall }) {
  const site = useSiteT();
  const questions = mi.data.site?.questions ?? [];
  if (!questions.length) return null;
  return (
    <div className="k-mi-strip">
      <span role="status" data-testid="site-questions">{site("match.strip", { count: asked(questions) })}</span>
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
    <DeckButton id="mods-site-match" a={t("common.open")} onClick={() => openWindow({ kind: "match", at: mi.at, questions })}>{site("match.deck", { count: asked(questions) })}</DeckButton>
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
