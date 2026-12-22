// The window of "Install with Kiln" for one mod of kiln.nexus, in the desktop looks and on the Deck. It opens at once,
// asks what the site says of the link and what that means for where it goes, and writes only at its main button.
import { useQueryClient } from "@tanstack/react-query";
import { useCallback, useEffect, useRef, useState, type ReactNode } from "react";
import { useNavigate } from "react-router-dom";
import * as commands from "../../api/commands";
import { useActiveProfile, useGame, useGameStatus, useProfiles } from "../../api/hooks";
import { useLayers } from "../../deck/layers";
import { HoldButton } from "../../deck/ui";
import { useT } from "../../i18n";
import { safeExternalUrl } from "../../pages/mods/details";
import { useServers } from "../../pages/servers/serverApi";
import { addToServer } from "../../pages/servers/serverModsFlows";
import { Badge, Button, Spinner, errorText, fmtBytes, runTask, toast, undoAction } from "../../ui";
import type { UpdateResult } from "../api";
import { askPage, goBack, manage, refresh, sayResult, sayWaiting } from "../flows";
import { Frame, useOnDeck } from "../Frame";
import { plainNotes } from "../words";
import * as api from "./install";
import { INSTALL_EVENT, newestOf, useInstallStore, type Look, type Target, type View } from "./install";
import { useSiteT } from "./words";
import "./style.css";

/** Mounted with the update windows (../Host.tsx). */
export function InstallHost() {
  const link = useInstallStore((s) => s.link);
  const seq = useInstallStore((s) => s.seq);
  useArrivals();
  useKilnWait();
  return link ? <InstallWindow key={seq} link={link} seq={seq} /> : null;
}

/** Links that wait in the launcher: those of its start, and every one that arrives. */
function useArrivals() {
  useEffect(() => {
    let live = true;
    let off: (() => void) | undefined;
    // asking takes them: what was asked for goes into the store even when this effect is over (it is one for the launcher)
    const take = () => void api.links().then((got) => got.forEach((l) => useInstallStore.getState().arrive(l))).catch(() => {});
    // the listener first: what arrives while this window loads is asked for below
    commands.onKilnEvent(INSTALL_EVENT, take).then((f) => (live ? (off = f) : f())).catch(() => {}).then(take);
    return () => { live = false; off?.(); };
  }, []);
}

/** A link that waits for Kiln in the game: its window comes back once the game's Kiln changed. */
function useKilnWait() {
  const waiting = useInstallStore((s) => s.forKiln);
  const { game } = useGame();
  const runtime = useGameStatus(game?.id).data?.runtime;
  const version = runtime?.installed ? (runtime.receipt?.runtime.version ?? "") : null;
  useEffect(() => {
    if (waiting && version !== null && version !== waiting.had) useInstallStore.getState().open(waiting.link);
  }, [waiting, version]);
}

/** The check facts Kiln has words for; another one shows the site's English words. */
const FACTS = ["network", "process", "registry", "native-code", "scripts", "files-outside", "programs"];
/** `>=0.9.0` -> `0.9.0`, and a build's `+...` is nothing to read. */
const plainVersion = (v: string) => v.replace(/^[<>=^~\s]+/, "").split("+")[0];
/** Servers whose folder is on this PC: the ones the add flow writes into. */
const takes = (s: { kind: string; runner?: string; dir: string | null }) =>
  s.kind === "local" && !!s.dir && !["remote", "rented", "control"].includes(s.runner ?? "");

const openPage = (url: string) => {
  const safe = safeExternalUrl(url);
  if (safe) void commands.appOpenUrl(safe).catch((e) => toast.error(e));
};

function InstallWindow({ link, seq }: { link: string; seq: number }) {
  const t = useT();
  const s = useSiteT();
  const qc = useQueryClient();
  const navigate = useNavigate();
  const deck = useOnDeck();
  // On the Deck a screen that comes up after this window (a link at the launcher's start) would get the controller: the
  // window then takes its place on top again.
  const screen = useLayers((s) => s.stack.filter((l) => !l.modal).at(-1)?.id ?? 0);
  const { game, loading } = useGame();
  const gameId = game?.id ?? null;
  const profiles = useProfiles().data;
  const servers = useServers().data?.filter(takes);
  const active = useActiveProfile(gameId);
  const [look, setLook] = useState<Look | null>(null);
  const [picture, setPicture] = useState<string | null>(null);
  const [target, setTarget] = useState<Target | null>(null);
  const [view, setView] = useState<View | null>(null);
  const [failure, setFailure] = useState<string | null>(null);
  const [working, setWorking] = useState(false);
  /** Counts the looks at the target: Try again asks again. */
  const [again, setAgain] = useState(0);
  /** One press: a second one before the window changes installs nothing. */
  const pressed = useRef(false);

  const load = useCallback(async () => {
    setLook(null);
    setFailure(null);
    try {
      setLook(await api.look(link));
    } catch {
      setLook({ state: "unchecked", reason: "error", page: "" });
    }
  }, [link]);
  useEffect(() => { void load(); }, [load]);
  const about = look?.state === "found" ? look : null;
  const token = about?.token ?? null;

  useEffect(() => {
    if (token === null || !about?.picture) return;
    let live = true;
    void api.picture(token).then((p) => { if (live) setPicture(p); }).catch(() => {});
    return () => { live = false; };
  }, [token, about?.picture]);

  // the profile in use is picked; else the first there is
  useEffect(() => {
    if (target || !profiles || loading || (gameId && active.isPending)) return;
    const id = active.data?.profileId ?? profiles[0]?.id;
    if (id) setTarget({ kind: "profile", id });
    else if (servers?.[0]) setTarget({ kind: "server", id: servers[0].id });
  }, [target, profiles, servers, active.data, active.isPending, gameId, loading]);

  useEffect(() => {
    if (token === null || !target) return;
    let live = true;
    setView(null);
    setFailure(null);
    api.view(token, target, gameId).then((v) => { if (live) setView(v); }).catch((e) => { if (live) setFailure(errorText(e)); });
    return () => { live = false; };
  }, [token, target, gameId, again]);

  /** This window is still the one on screen (not closed, nor replaced by a newer link). */
  const here = () => useInstallStore.getState().seq === seq;
  const leave = () => {
    if (token !== null && !pressed.current) void api.close(token).catch(() => {});
    if (here()) useInstallStore.getState().done();
  };

  const install = async (confirmed: boolean) => {
    if (token === null || !target || !view || !about || pressed.current) return;
    pressed.current = true;
    setWorking(true);
    setFailure(null);
    useInstallStore.getState().setBusy(true);
    try {
      if (target.kind === "profile") {
        const at = { gameId: gameId ?? "", profile: target.id, flush: async () => true };
        const result = await runTask<UpdateResult>(() => api.start(token, target, confirmed, gameId), { quiet: true });
        await refresh(qc, target.id).catch(() => {});
        const failed = result.outcomes.flatMap((o) => (o.state === "failed" ? [o.error.message] : []));
        if (failed.length && !result.asks.length) {
          if (here()) { setFailure(failed.join(" ")); return; }
          toast.info(failed.join(" "), undefined, { ms: 0 });
        } else if (result.asks.length) {
          sayResult(qc, at, result, !!view.keepsNone);
        } else {
          const done = result.outcomes.flatMap((o) => (o.state === "updated" ? [o] : []));
          const history = done.find((o) => o.history > 0)?.history;
          const notes = done.flatMap((o) => [...o.notes, ...o.notActivated]).join(" ") || undefined;
          if (done.length)
            toast.ok(s("install.done", { name: about.title }), notes,
              history && !view.keepsNone ? { actions: [undoAction(() => void goBack(qc, at, history))] } : {});
          sayWaiting(qc, result.outcomes.filter((o): o is Extract<typeof o, { state: "waiting" }> => o.state === "waiting"));
        }
      } else {
        const server = servers?.find((x) => x.id === target.id);
        const { refs } = await runTask<api.Fetched>(() => api.start(token, target, confirmed, gameId), { quiet: true });
        await refresh(qc).catch(() => {});
        if (await addToServer({ id: target.id, name: server?.name ?? target.id, qc, running: view.running }, refs))
          await api.added(token, target.id).catch(() => {});
      }
      void api.close(token).catch(() => {});
      if (here()) useInstallStore.getState().done();
    } catch (e) {
      if (here()) setFailure(errorText(e));
      else toast.error(e, s("install.failed"));
    } finally {
      pressed.current = false;
      setWorking(false);
      if (here()) useInstallStore.getState().setBusy(false);
    }
  };

  const showIt = () => {
    if (!target) return;
    leave();
    if (target.kind === "server") navigate(`/servers/${encodeURIComponent(target.id)}/mods`);
    else {
      if (deck && view?.key) askPage(view.key);
      navigate(deck ? "/deck/mods" : "/mods");
    }
  };
  const manageMyself = async () => {
    if (target?.kind !== "profile" || !view?.keys) return;
    for (const key of view.keys) {
      const [kind, id] = [key.slice(0, key.indexOf("/")) as commands.ModKind, key.slice(key.indexOf("/") + 1)];
      await manage(qc, target.id, { kind, id }, true);
    }
    setAgain((n) => n + 1);
  };
  /** Kiln in the game first: the link waits, and the window comes back once the game's Kiln changed. */
  const getKiln = () => {
    if (token !== null) void api.close(token).catch(() => {});
    useInstallStore.getState().waitForKiln(link, view?.row === "needs-kiln" ? (qc.getQueryData<commands.GameStatus>(["game_status", gameId])?.runtime.receipt?.runtime.version ?? "") : null);
    navigate(deck ? "/deck/kiln" : "/runtime");
    toast.info(s("install.comesBack"));
  };
  /** A Kiln that only a launcher update brings: the link goes back into the inbox before the restart. */
  const updateLauncher = async () => {
    if (pressed.current) return;
    pressed.current = true;
    setWorking(true);
    try {
      await runTask(() => commands.updateInstall(), { quiet: true });
      await api.restart(link);
    } catch (e) {
      setFailure(errorText(e));
    } finally {
      pressed.current = false;
      setWorking(false);
    }
  };

  const onServer = target?.kind === "server";
  // while it installs they stay where they are, off: a second click there must not land on another button
  const button = (id: string, label: string, run: () => void, opts: { primary?: boolean; held?: boolean } = {}) =>
    opts.held && deck
      ? <HoldButton key={id} id={`mi-${id}`} disabled={working} onConfirm={run}>{label}</HoldButton>
      : <Button key={id} variant={opts.primary ? "primary" : undefined} data-testid={`mi-${id}`} disabled={working} onClick={run}>{label}</Button>;
  const newest = () => button("newest", s("install.newest"), () => useInstallStore.getState().open(newestOf(link)));

  /** The buttons of the row, beside Close. */
  const actions = (): ReactNode[] => {
    if (!look) return [];
    if (look.state === "pulled") return look.other ? [newest()] : [];
    if (look.state === "notFound") return [];
    if (look.state === "unchecked")
      return [...(look.page ? [button("page", t("modInstall.openPage"), () => openPage(look.page))] : []),
        button("retry", t("modInstall.tryAgain"), () => void load(), { primary: true })];
    if (failure) return [button("retry", t("modInstall.tryAgain"), () => setAgain((n) => n + 1), { primary: true })];
    if (!view || view.stopped || view.gameOnly) return [];
    const held = view.newOwner;
    const go = (label: string, confirmed: boolean) => button("go", label, () => void install(confirmed), { primary: true, held: confirmed });
    switch (view.row) {
      case "same": return [button("show", s("install.show"), showIt, { primary: true })];
      case "pack": return [button("manage", t("modInstall.manageMyself"), () => void manageMyself()),
        button("show", s("install.openPack"), showIt, { primary: true })];
      case "no-kiln": return onServer ? [] : [button("kiln", s("install.installKiln"), getKiln, { primary: true })];
      case "needs-kiln":
        if (onServer || !view.kiln) return [];
        return [button("kiln", s("install.updateKiln"), view.kiln === "game" ? getKiln : () => void updateLauncher(), { primary: true })];
      case "newer": return [button("use", s("install.use", { version: about!.version }), () => void install(true), { held: true }),
        button("keep", s("install.keep", { version: view.have ?? "" }), leave, { primary: true })];
      default: break;
    }
    if (view.withdrawn)
      return [...(about!.other ? [newest()] : []), button("anyway", s("install.anyway"), () => void install(true), { held: true })];
    if (view.row === "elsewhere") return [go(s("install.replace"), true)];
    const label = view.row === "older" ? t("modInstall.updateButton") : view.row === "in-library" ? s(onServer ? "install.addServer" : "install.addMine")
      : s("install.install");
    return [button("go", label, () => void install(held), { primary: true, held })];
  };

  /** What the row says. */
  const says = (v: View): string | null => {
    switch (v.row) {
      case "same": return s("install.row.same");
      case "in-library": return s("install.row.inLibrary");
      case "older": return `${v.have ?? ""} → ${about!.version}`;
      case "newer": return s("install.row.newer", { have: v.have ?? "" });
      case "elsewhere": return s(v.from === "github" ? "install.row.github" : v.from === "nexus" ? "install.row.nexus" : "install.row.file");
      case "pack": return s("install.row.pack", { pack: v.pack ?? "" });
      case "needs-kiln": return s(onServer ? "install.row.kilnServer" : "install.row.kiln", { need: plainVersion(v.api ?? ""), has: plainVersion(v.has ?? "") })
        + (!v.kiln && !onServer ? ` ${t("modInstall.noKilnYet")}` : "");
      case "no-kiln": return s(onServer ? "install.row.noKilnServer" : "install.row.noKiln");
      default: return null;
    }
  };

  const title = about?.title ?? (look?.state === "pulled" ? look.title : null) ?? s("install.title");
  // two lists: a profile may be named like a server ("Server: <name>" of one you joined)
  const mine = (profiles ?? []).map((p) => ({ t: { kind: "profile", id: p.id } as Target, name: p.name }));
  const hosted = (servers ?? []).map((x) => ({ t: { kind: "server", id: x.id } as Target, name: x.name }));
  const choice = ({ t: to, name }: { t: Target; name: string }) => {
    const on = target?.kind === to.kind && target.id === to.id;
    return (
      <button key={`${to.kind}/${to.id}`} type="button" role="radio" aria-checked={on} dir="auto" disabled={working}
        className={"k-mi-target" + (on ? " on" : "")} data-testid={`mi-into-${to.kind}-${to.id}`} onClick={() => setTarget(to)}>
        {name}
      </button>
    );
  };
  const footer = (
    <>
      <Button variant="ghost" data-testid="mi-close" onClick={leave}>{working ? t("modInstall.window.background") : view ? t("common.cancel") : t("common.close")}</Button>
      {actions()}
    </>
  );

  return (
    <Frame key={screen} onClose={leave} title={title} width={600} footer={footer} full>
      <div className="k-mi k-mi-install" data-testid="install-window">
        {!look && <p className="k-mi-wait" role="status"><Spinner /> {s("install.looking")}</p>}
        {look?.state === "notFound" && <p>{s("install.notFound")}</p>}
        {look?.state === "unchecked" && <p role="alert">{s("install.unchecked")}</p>}
        {look?.state === "pulled" && <p>{s(look.why === "on-hold" ? "install.onHold" : look.why === "withdrawn" ? "install.withdrawn" : "install.takenDown")}</p>}
        {about && (
          <>
            <div className="k-mi-head-row">
              {picture && <img className="k-mi-picture" src={picture} alt="" />}
              <div className="k-mi-about">
                {about.maker && <p className="k-hint" dir="auto">{s("install.by", { name: about.maker })}</p>}
                <p data-testid="mi-version">{s("install.version", { version: about.version })} · {fmtBytes(about.size)}
                  {about.beta && <> <Badge>{s("install.beta")}</Badge></>}</p>
                {about.adult && <p className="k-mi-note warn" data-testid="mi-adult">{s("install.adult")}</p>}
              </div>
            </div>
            {about.summary && <p dir="auto">{about.summary}</p>}
            {about.checks && (
              <section data-testid="mi-checks">
                <h3 className="k-mi-head">{s("install.checks.title")}</h3>
                <ul className="k-mi-facts">
                  {about.checks.noCode && <li>{s("install.checks.noCode")}</li>}
                  {about.facts.map((f) => (
                    <li key={f.id}>{FACTS.includes(f.id) ? s(`install.fact.${f.id}`) : <span dir="auto">{f.label}</span>}
                      {f.names.length > 0 && <span className="k-hint" dir="ltr"> {f.names.join(", ")}</span>}</li>
                  ))}
                  {!about.checks.complete && <li>{s("install.checks.incomplete")}</li>}
                  {!about.checks.ok && <li>{s("install.checks.failed")}</li>}
                  {!about.facts.length && !about.checks.noCode && about.checks.complete && about.checks.ok && <li>{s("install.checks.nothing")}</li>}
                </ul>
              </section>
            )}
            {mine.length + hosted.length > 0 && (
              <section>
                <h3 className="k-mi-head" id="mi-into">{s("install.into")}</h3>
                <div className="k-mi-targets" role="radiogroup" aria-labelledby="mi-into">
                  {mine.map(choice)}
                  {hosted.length > 0 && <p className="k-mi-servers k-hint">{s("install.servers")}</p>}
                  {hosted.map(choice)}
                </div>
              </section>
            )}
            {profiles && !mine.length && !hosted.length && <p className="k-mi-note warn">{s("install.row.noKiln")}</p>}
            {target && !view && !failure && <p className="k-mi-wait" role="status"><Spinner /> {t("modInstall.window.planning")}</p>}
            {view && !failure && (
              <div className="k-mi-row" data-testid="mi-row" data-row={view.row}>
                {view.gameOnly ? <p className="k-mi-note warn">{s("install.gameOnly")}</p> : says(view) && <p className="k-mi-says">{says(view)}</p>}
                {view.row === "older" && about.changes && <div className="k-mi-notes" dir="auto" tabIndex={0}>{plainNotes(about.changes)}</div>}
                {view.withdrawn && <p className="k-mi-note warn">{s("install.withdrawn")}</p>}
                {view.newOwner && <p className="k-mi-note warn">{s("install.newOwner")}</p>}
                {view.parts.length > 0 && (
                  <section data-testid="mi-parts">
                    <p>{s("install.brings", { count: view.parts.length })}</p>
                    <ul className="k-mi-facts">
                      {view.parts.map((p) => (
                        <li key={p.name}><span dir="auto">{p.name}</span> {p.version} · {s(`install.side.${p.side}`)}</li>
                      ))}
                    </ul>
                  </section>
                )}
                {view.also.length > 0 && (
                  <section data-testid="mi-also">
                    <p>{s("install.also")}</p>
                    <ul className="k-mi-facts">
                      {view.also.map((a) => <li key={a.name}><span dir="auto">{a.name}</span> {a.version} · {s("install.neededBy", { by: a.neededBy })}</li>)}
                    </ul>
                  </section>
                )}
                {(view.leaves?.length ?? 0) > 0 && <p className="k-mi-note warn">{s("install.leaves", { names: view.leaves!.join(", ") })}</p>}
                {onServer && (view.players?.length ?? 0) > 0 && <p data-testid="mi-players">{s("install.players", { names: view.players!.join(", ") })}</p>}
                {view.running && !onServer && !["same", "pack"].includes(view.row) && <p className="k-mi-note">{s("install.running")}</p>}
                {view.serverBound && <p className="k-mi-note warn">{t("modInstall.ask.serverProfile")}</p>}
                {view.keepsNone && <p className="k-mi-note warn">{t("modInstall.ask.keepsNone")}</p>}
                {view.stopped && (
                  <>
                    <p className="k-mi-bad" role="alert" dir="auto">{view.stopped.message}</p>
                    {view.stopped.pageUrl && <button type="button" className="k-link" onClick={() => openPage(view.stopped!.pageUrl!)}>{t("modInstall.openPage")}</button>}
                  </>
                )}
              </div>
            )}
            {failure && <p className="k-mi-bad" role="alert" dir="auto">{failure}</p>}
            {working && <p className="k-mi-wait" role="status"><Spinner /> {s("install.working")}</p>}
          </>
        )}
      </div>
    </Frame>
  );
}
