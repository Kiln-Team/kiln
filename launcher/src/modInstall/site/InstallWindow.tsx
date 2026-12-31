// The window of "Install with Kiln" for one mod of kiln.nexus, in the desktop looks and on the Deck. It opens at once,
// asks what the site says of the link and what that means for where it goes, and writes only at its main button.
import { useQueryClient } from "@tanstack/react-query";
import { ChevronDown } from "lucide-react";
import { Fragment, useCallback, useEffect, useMemo, useRef, useState, type ReactNode, type RefObject } from "react";
import { useNavigate } from "react-router-dom";
import * as commands from "../../api/commands";
import { qk, useActiveProfile, useGame, useGameStatus, useProfiles } from "../../api/hooks";
import { SETTLE_MS } from "../../deck/settle";
import { HoldButton } from "../../deck/ui";
import { useT } from "../../i18n";
import { safeExternalUrl } from "../../pages/mods/details";
import { useServers } from "../../pages/servers/serverApi";
import { addToServer } from "../../pages/servers/serverModsFlows";
import { checkModUpdates } from "../../shell/modUpdates";
import { Badge, Button, Spinner, Toggle, errorText, fmtBytes, runTask, toast } from "../../ui";
import { serverProfile, type Failed, type UpdateResult } from "../api";
import { askPage, manage, refresh, sayResult, sayUpdated, sayWaiting } from "../flows";
import { Frame, useOnDeck } from "../Frame";
import { sayStaged } from "../onServer";
import { failedSentence, isQuestion, plainNotes, serverError, serverSays } from "../words";
import { verifyDestination } from "./browse/detail";
import * as api from "./install";
import { FOR_KILN_MS, INSTALL_EVENT, newestOf, useInstallStore, type Look, type Target, type View } from "./install";
import { OptionalFiles } from "./OptionalFiles";
import { stayAfterAdd, stayOn } from "./stay";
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
    if (!waiting || version === null || version === waiting.had) return;
    if (Date.now() - waiting.at < FOR_KILN_MS) useInstallStore.getState().open(waiting.link, waiting.target, waiting.older, waiting.fixed ?? undefined);
    else useInstallStore.setState({ forKiln: null });
  }, [waiting, version]);
}

/** The check facts Kiln has words for; another one shows the site's English words. */
const FACTS = ["network", "process", "registry", "native-code", "scripts", "files-outside", "programs"];
/** `>=0.9.0` -> `0.9.0`, and a build's `+...` is nothing to read. */
const plainVersion = (v: string) => v.replace(/^[<>=^~\s]+/, "").split("+")[0];
/** The Kiln a range asks for at least: `>=1.0.0-beta.1 <2` -> `1.0.0-beta.1`. */
const least = (range: string) => plainVersion(range.match(/(?:>=?|[=^~]|^)\s*v?\d[^\s,|]*/)?.[0] ?? range).replace(/^v/, "");
/** The mod asks for a newer Kiln by its own range, which only the downloaded file says. */
const needsKiln = (e: unknown) => typeof (commands.toKilnError(e).detail as { needsKiln?: unknown } | null | undefined)?.needsKiln === "string";
/** A new version that only a newer Kiln runs, and where that Kiln can be had. */
const kilnOf = (o: Failed): NeededKiln | undefined => (o.api || needsKiln(o.error) ? { from: o.kiln ?? null } : undefined);
type NeededKiln = { from: "game" | "launcher" | null };
interface Server { name: string; kind: string; runner?: string; dir: string | null }
/** A server only its own panel changes. */
const panel = (s: Server) => s.runner === "control";
/** A server on another computer. */
const away = (s: Server) => s.kind !== "local" || ["remote", "rented", "control"].includes(s.runner ?? "");
/** Servers a mod can go to from here: this PC's, and those on other computers that Kiln reaches. */
const takes = (s: Server) => !panel(s) && (away(s) || !!s.dir);
/** The site's or the profile's answer is not the one the window showed: it asks for both again. */
const STALE = ["changed", "revoked", "new-owner", "new-source"];
const reasonOf = (e: unknown) => (e as { detail?: { reason?: unknown } | null } | null)?.detail?.reason;

const openPage = (url: string) => {
  const safe = safeExternalUrl(url);
  if (safe) void commands.appOpenUrl(safe).catch((e) => toast.error(e));
};

/** Whether a press on one of the window's buttons is meant for it: a link can open the window under the mouse, a newer
 *  one can take its place, and an answer brings other buttons, all while the player presses something else. So the
 *  buttons wake up a moment after `what` they follow from changed, and a press that began before that does nothing. A
 *  held Enter counts once. (The Deck has this for all its dialogs: ../../deck/settle.ts.) */
function useMeant(box: RefObject<HTMLElement | null>, what: unknown[]) {
  // eslint-disable-next-line react-hooks/exhaustive-deps
  const now = useMemo(() => ({}), what);
  const [seen, setSeen] = useState<object | null>(null);
  const opened = useRef(performance.now());
  const ready = seen === now;
  const awake = useRef(ready);
  awake.current = ready;
  /** The press under way, if one is: when it began, and whether the buttons were awake then. */
  const began = useRef<{ at: number; awake: boolean } | null>(null);
  useEffect(() => {
    const timer = setTimeout(() => setSeen(now), SETTLE_MS);
    return () => clearTimeout(timer);
  }, [now]);
  useEffect(() => {
    const press = () => { began.current = { at: performance.now(), awake: awake.current }; };
    const key = (e: KeyboardEvent) => {
      if (e.key !== "Enter" && e.key !== " ") return;
      if (!e.repeat) press();
      else if (box.current?.closest('[role="dialog"]')?.contains(e.target as Node)) { e.preventDefault(); e.stopPropagation(); }
    };
    // (after the button's own handler: a press counts for one click)
    const over = () => { began.current = null; };
    window.addEventListener("pointerdown", press, true);
    window.addEventListener("keydown", key, true);
    window.addEventListener("click", over);
    return () => {
      window.removeEventListener("pointerdown", press, true);
      window.removeEventListener("keydown", key, true);
      window.removeEventListener("click", over);
    };
  }, [box]);
  return {
    ready,
    // (a screen reader's press has no beginning)
    meant: () => ready && (began.current?.awake ?? true),
    /** The window has been there for a moment: for Escape and B, and with `press` for the button Close. */
    closes: (press = false) => ((press ? began.current?.at : null) ?? performance.now()) - opened.current > SETTLE_MS,
  };
}

function InstallWindow({ link, seq }: { link: string; seq: number }) {
  const t = useT();
  const s = useSiteT();
  const qc = useQueryClient();
  const navigate = useNavigate();
  const deck = useOnDeck();
  const { game, loading } = useGame();
  const gameId = game?.id ?? null;
  const profiles = useProfiles().data;
  // (the Deck has no server page, so no server is offered there)
  const known = useServers().data;
  const allServers = deck ? undefined : known;
  const servers = allServers?.filter(takes);
  const paneled = allServers?.filter(panel) ?? [];
  const active = useActiveProfile(gameId);
  const [look, setLook] = useState<Look | null>(null);
  const [picture, setPicture] = useState<string | null>(null);
  const [target, setTarget] = useState<Target | null>(() => useInstallStore.getState().at);
  const [fixed] = useState(() => useInstallStore.getState().fixed);
  const [older] = useState(() => useInstallStore.getState().older);
  const [stay, setStay] = useState(!!older?.stay);
  /** The optional files the player ticked, for the target they were ticked for. None yet: as they are there. */
  const [picks, setPicks] = useState<{ token: number; target: Target; ids: string[] } | null>(null);
  const [viewed, setViewed] = useState<{ token: number; target: Target; gameId: string | null; again: number; ids: string[] | null; view: View } | null>(null);
  /** `yes`: the player may say yes to it all the same (who made the mod is in question). `kiln`: a newer Kiln comes
   *  first, which only the downloaded mod said. */
  const [failure, setFailure] = useState<{ text: string; yes?: boolean; kiln?: NeededKiln } | null>(null);
  /** Said above a window that shows everything anew. */
  const [changed, setChanged] = useState(false);
  const [working, setWorking] = useState<false | "install" | "kiln" | "saving">(false);
  /** Counts the looks at the target. */
  const [again, setAgain] = useState(0);
  /** One press: a second one before the window changes installs nothing. */
  const pressed = useRef(false);
  const box = useRef<HTMLDivElement>(null);
  /** The button installs what the last answer for its place said, so two ticks in a row are asked one after the other. */
  const turns = useRef(new Map<string, Promise<unknown>>());

  /** The look under way, and the token of the one that is shown. */
  const looks = useRef(0);
  const held = useRef<number | null>(null);
  const drop = () => {
    if (held.current !== null) void api.close(held.current).catch(() => {});
    held.current = null;
  };
  const load = useCallback(async () => {
    const mine = ++looks.current;
    drop();
    setLook(null);
    setFailure(null);
    const got = await api.look(link).catch((): Look => ({ state: "unchecked", reason: "error", page: "" }));
    const of = got.state === "found" ? got.token : null;
    if (mine === looks.current) { held.current = of; setLook(got); }
    else if (of !== null) void api.close(of).catch(() => {});
  }, [link]);
  useEffect(() => {
    void load();
    // (an install that goes on in the background still needs its answer)
    return () => { looks.current++; if (!pressed.current) drop(); };
  }, [load]);
  const about = look?.state === "found" ? look : null;
  const token = about?.token ?? null;
  // (never the answer for another place than the one that is picked)
  const view = viewed && viewed.token === token && viewed.target === target && viewed.gameId === gameId && viewed.again === again ? viewed.view : null;
  const ids = picks && picks.token === token && picks.target === target ? picks.ids : null;
  /** The answer is for other ticks than the ones on screen: the next one is on its way. */
  const behind = !!view && viewed!.ids !== ids;
  const ticks = ids ?? view?.optional?.filter((f) => f.ticked).map((f) => f.id) ?? [];
  const { ready, meant, closes } = useMeant(box, [look, view, failure]);

  useEffect(() => {
    if (token === null || !about?.picture) return;
    let live = true;
    void api.picture(token).then((p) => { if (live) setPicture(p); }).catch(() => {});
    return () => { live = false; };
  }, [token, about?.picture]);

  // the profile in use is picked, else the first there is; again when the picked one is deleted meanwhile
  useEffect(() => {
    if (fixed || working || !profiles || loading || (gameId && active.isPending)) return;
    const there = (x: Target) => (x.kind === "profile" ? profiles : servers)?.some((y) => y.id === x.id) ?? true;
    if (target && there(target)) return;
    const mine = [active.data?.profileId, profiles[0]?.id].find((id) => profiles.some((p) => p.id === id));
    const next: Target | null = mine ? { kind: "profile", id: mine } : servers?.[0] ? { kind: "server", id: servers[0].id } : null;
    if (next || target) setTarget(next);
    if (target) { setChanged(true); setStay(false); }
  }, [fixed, working, target, profiles, servers, active.data, active.isPending, gameId, loading]);

  useEffect(() => {
    if (token === null || !target) return;
    let live = true;
    setFailure(null);
    const place = `${target.kind}/${target.id}`;
    const look = (turns.current.get(place) ?? Promise.resolve()).then(() => (live ? api.view(token, target, gameId, ids) : null));
    turns.current.set(place, look.catch(() => {}));
    look.then((view) => { if (live && view) setViewed({ token, target, gameId, again, ids, view }); })
      .catch((e) => { if (live) setFailure({ text: errorText(e) }); });
    return () => { live = false; };
  }, [token, target, gameId, again, ids]);

  /** This window is still the one on screen (not closed, nor replaced by a newer link). */
  const here = () => useInstallStore.getState().seq === seq;
  const leave = () => { if (here()) useInstallStore.getState().done(); };
  /** What the window showed is not so any more: it says that and shows everything anew. */
  const anew = () => { setChanged(true); return load(); };

  const install = async (confirmed: boolean) => {
    if (token === null || !target || !view || behind || !about || pressed.current) return;
    pressed.current = true;
    setWorking("install");
    setFailure(null);
    setChanged(false);
    useInstallStore.getState().setBusy(true);
    try {
      if (fixed) await verifyDestination(fixed);
      if (view.row === "same" && view.from) {
        await runTask(() => api.start(token, target, confirmed, gameId, !!older && stay), { quiet: true });
        const profile = target.kind === "server" ? serverProfile(target.id) : target.id;
        await refresh(qc, profile).catch(() => {});
        void checkModUpdates(qc, { offline: true }).catch(() => {});
        toast.ok(s("install.linked", { name: about.title }));
        leave();
        return;
      }
      // a server's older copy, and a server on another computer, take it the update's way, as a profile does
      if (target.kind === "profile" || view.update) {
        const server = target.kind === "server" ? target.id : null;
        const at = { gameId: gameId ?? "", profile: server ? serverProfile(server) : target.id, flush: async () => true };
        const result = await runTask<UpdateResult>(() => api.start(token, target, confirmed, gameId, !!older && stay && !server), { quiet: true });
        await refresh(qc, at.profile).catch(() => {});
        const failed = result.outcomes.flatMap((o) => (o.state === "failed" ? [o] : []));
        if (failed.length && !result.asks.length) {
          const text = failed.map((o) => { const said = failedSentence(t, o); return [said.text, said.detail].filter(Boolean).join(" "); }).join(" ");
          if (!here()) toast.info(text, undefined, { ms: 0 });
          else if (failed.some((o) => STALE.includes(reasonOf(o.error) as string))) await anew();
          else {
            const kiln = failed.map(kilnOf).find((k) => k);
            setFailure({ text: kiln && !kiln.from && !server ? `${text} ${t("modInstall.noKilnYet")}` : text, yes: failed.every(isQuestion), kiln });
          }
          return;
        }
        // (a rented server: what was downloaded is written by its own page, which plans it first)
        const handed = !!server && !!result.handOver?.length;
        if (result.asks.length || handed) {
          // (this window goes first: the one that asks does not open over another)
          leave();
          if (handed) navigate(`/servers/${encodeURIComponent(server!)}/mods`);
          setTimeout(() => sayResult(qc, at, result, !!view.keepsNone), 0);
          if (server && older && stay && !failed.length) await stayOn(qc, null, about.title, about.version);
        } else {
          const done = result.outcomes.flatMap((o) => (o.state === "updated" ? [o] : []));
          if (result.live === "staged") sayStaged(qc, at, done);
          else sayUpdated(qc, at, done, !!view.keepsNone, fixed?.pack ? s("browse.action.inPack", { name: about.title, pack: fixed.name })
            : view.row === "older" ? undefined : s(view.row === "same" ? "install.optional.done" : "install.done", { name: about.title }));
          sayWaiting(qc, result.outcomes.filter((o): o is Extract<typeof o, { state: "waiting" }> => o.state === "waiting"));
          // Profiles keep the choice with the download, including while the game runs.
          if (server && older && stay) {
            const own = new Set(about.mods.map((key) => key.toLowerCase()));
            const mod = done.flatMap((o) => o.mods).find((m) => own.has((m.kind + "/" + m.id).toLowerCase()));
            await stayOn(qc, mod, about.title, about.version);
          }
        }
      } else {
        const server = servers?.find((x) => x.id === target.id);
        const { refs } = await runTask<api.Fetched>(() => api.start(token, target, confirmed, gameId), { quiet: true });
        await refresh(qc).catch(() => {});
        // Replace was the yes to the link's own mods (a mod they need is named under its own list, and comes last)
        const own = view.row === "elsewhere" ? refs.slice(0, refs.length - view.also.length) : [];
        // what the server's add flow asks, and what comes of it, is on the server's page alone: the player is taken there
        const add = async () => {
          if (fixed) {
            try { await verifyDestination(fixed); }
            catch (e) { void api.close(token).catch(() => {}); toast.error(e); return; }
          }
          navigate(`/servers/${encodeURIComponent(target.id)}/mods`);
          // (as it is now: it may have been started or stopped since the window looked)
          const running = await commands.serverStatus(target.id).then((x) => x.state === "running", () => view.running);
          if (await addToServer({ id: target.id, name: server?.name ?? target.id, qc, running }, refs, null, undefined, own)) {
            await api.added(token, target.id).catch(() => {});
            await refresh(qc, serverProfile(target.id)).catch(() => {});
            if (older && stay) await stayAfterAdd(qc, target.id, refs[0], about.title, about.version);
          }
          void api.close(token).catch(() => {});
        };
        held.current = null;
        if (here()) { leave(); await add(); }
        // the window was closed: nothing takes them away from where they are now
        else toast.ok(`${about.title} ${about.version}`, undefined, { ms: 0, actions: [{ label: s("install.addServer"), onClick: () => void add() }] });
      }
      leave();
    } catch (e) {
      const said = serverError(t, e);
      if (!here()) toast.error(said, s("install.failed"));
      else if (STALE.includes(reasonOf(e) as string)) await anew();
      else setFailure({ text: needsKiln(e) ? t("modInstall.fail.needsKiln") : errorText(said) });
    } finally {
      rest();
    }
  };
  const rest = () => {
    pressed.current = false;
    setWorking(false);
    if (here()) useInstallStore.getState().setBusy(false);
    else drop();
  };

  const showIt = () => {
    if (!target) return;
    leave();
    if (target.kind === "server") navigate(`/servers/${encodeURIComponent(target.id)}/mods`);
    else if (fixed?.pack) navigate(`/studio/${encodeURIComponent(fixed.pack.id)}/mods`);
    else {
      if (deck && view?.key) askPage(view.key);
      navigate(deck ? "/deck/mods" : "/mods");
    }
  };
  const manageMyself = async () => {
    if (target?.kind !== "profile" || !view?.keys || pressed.current) return;
    pressed.current = true;
    setWorking("saving");
    for (const key of view.keys) {
      const [kind, id] = [key.slice(0, key.indexOf("/")) as commands.ModKind, key.slice(key.indexOf("/") + 1)];
      await manage(qc, target.id, { kind, id }, true);
    }
    rest();
    setAgain((n) => n + 1);
  };
  /** Kiln in the game first: the link waits, and the window comes back once the game's Kiln changed. */
  const getKiln = () => {
    const had = qc.getQueryData<commands.GameStatus>(qk.gameStatus(gameId ?? ""))?.runtime.receipt?.runtime.version ?? "";
    useInstallStore.getState().waitForKiln(link, view?.row === "needs-kiln" || failure?.kiln ? had : null, target, older && { ...older, stay });
    navigate(deck ? "/deck/kiln" : "/runtime");
    toast.info(s("install.comesBack"));
  };
  /** A Kiln that only a launcher update brings: the link goes back into the inbox before the restart. */
  const updateLauncher = async () => {
    if (pressed.current) return;
    pressed.current = true;
    setWorking("kiln");
    useInstallStore.getState().setBusy(true);
    try {
      await runTask(() => commands.updateInstall(), { quiet: true });
      // (closed meanwhile: nothing restarts under the player, the launcher says itself that its update is ready)
      if (here()) await api.restart(link);
    } catch (e) {
      if (here()) setFailure({ text: errorText(e) });
      else toast.error(e);
    } finally {
      rest();
    }
  };

  const onServer = target?.kind === "server";
  // the server's updates say why in their own words where they have them
  const trouble = view?.trouble;
  const stopped = !view?.stopped ? null
    : trouble?.kind === "byHand" ? { text: t("modInstall.server.why.byHand", { name: trouble.name ?? "" }), detail: null }
      : trouble?.kind === "ownPage" ? { text: s("install.farServer", { name: trouble.name ?? "" }), detail: null }
        : trouble?.kind === "unread" ? { text: s("install.unread"), detail: null }
        : (trouble && serverSays(t, trouble)) || { text: view.stopped.message, detail: null };
  // while it installs they stay where they are, off: a second click there must not land on another button
  const button = (id: string, label: string, run: () => void, opts: { primary?: boolean; held?: boolean } = {}) =>
    opts.held && deck
      ? <HoldButton key={id} id={`mi-${id}`} disabled={!!working || behind} onConfirm={run}>{label}</HoldButton>
      : <Button key={id} variant={opts.primary ? "primary" : undefined} data-testid={`mi-${id}`} disabled={!!working || behind || (!deck && !ready)}
          onClick={() => { if (deck || meant()) run(); }}>{label}</Button>;
  const kilnFirst = (from: "game" | "launcher") =>
    button("kiln", s("install.updateKiln"), from === "game" ? getKiln : () => void updateLauncher(), { primary: true });
  const retry = () => button("retry", t("modInstall.tryAgain"), () => { setChanged(false); void load(); }, { primary: true });
  const newest = () => button("newest", s("install.newest"), () => useInstallStore.getState().open(newestOf(link)));

  /** The version is there and other optional files are ticked than it has. */
  const edits = view?.row === "same" && view.nothing === false;
  /** Without a Kiln they run with there is nothing to pick. */
  const files = !view || view.gameOnly || (view.row === "same" && view.from) || ["no-kiln", "needs-kiln", "older-kiln"].includes(view.row) ? [] : view.optional ?? [];

  /** The buttons of the row, beside Close. */
  const actions = (): ReactNode[] => {
    if (!look) return [];
    if (look.state === "pulled") return look.other ? [newest()] : [];
    if (look.state === "notFound") return [];
    if (look.state === "unchecked") {
      const page = look.page ? [button("page", t("modInstall.openPage"), () => openPage(look.page))] : [];
      if (look.reason !== "update-kiln") return [...page, retry()];
      return [...page, button("launcher", t("modInstall.updateKiln"), () => { leave(); navigate(deck ? "/deck/settings" : "/settings#updates"); }, { primary: true })];
    }
    if (failure?.yes) return [button("anyway", s("install.anyway"), () => void install(true), { held: true }), retry()];
    if (failure?.kiln?.from && !onServer) return [kilnFirst(failure.kiln.from)];
    if (failure || view?.stopped?.again) return [retry()];
    if (!view || view.stopped || view.gameOnly) return [];
    const asks = view.newOwner;
    const go = (label: string, confirmed: boolean) => button("go", label, () => void install(confirmed), { primary: true, held: confirmed });
    switch (view.row) {
      // (from another place, byte for byte the same: the press links it, and its optional files are for after that)
      case "same": if (view.from) return [go(s("install.replace"), true)];
        // (opened for its optional files: they are what is asked for again)
        if (view.unknownFiles) return [retry()];
        return [edits ? go(t("common.save"), asks) : button("show", s("install.show"), showIt, { primary: true })];
      case "pack": return [button("manage", t("modInstall.manageMyself"), () => void manageMyself()),
        button("show", s("install.openPack"), showIt, { primary: true })];
      case "no-kiln": return onServer ? [] : [button("kiln", s("install.installKiln"), getKiln, { primary: true })];
      case "needs-kiln":
        if (onServer || !view.kiln) return [];
        return [kilnFirst(view.kiln)];
      case "older-kiln": return [];
      case "newer": return [button("use", s("install.use", { version: about!.version }), () => void install(true), { held: true }),
        button("keep", s("install.keep", { version: view.have ?? "" }), leave, { primary: true })];
      default: break;
    }
    if (view.withdrawn)
      return [...(about!.other ? [newest()] : []), button("anyway", s("install.anyway"), () => void install(true), { held: true })];
    if (view.row === "elsewhere") return [go(s("install.replace"), true)];
    const label = view.row === "older" ? t("modInstall.updateButton") : view.row === "in-library" ? s(fixed?.pack ? "browse.action.pack" : onServer ? "install.addServer" : "install.addMine")
      : s("install.install");
    return [go(label, asks)];
  };

  /** Nothing stands in the way: a press on the row's button installs this version. */
  const goes = !!view && !view.stopped && !view.gameOnly && (!["same", "pack", "no-kiln", "needs-kiln", "older-kiln"].includes(view.row) || (view.row === "same" && !!view.from));

  /** What the row says. */
  const says = (v: View): string | null => {
    switch (v.row) {
      case "same": return v.from
        ? s(v.from === "github" ? "install.row.github" : v.from === "nexus" ? "install.row.nexus" : "install.row.file")
        : s("install.row.same");
      case "in-library": return s("install.row.inLibrary");
      case "older": return v.have === about!.version ? t("modInstall.newUploadOf", { version: about!.version }) : `${v.have ?? ""} → ${about!.version}`;
      case "newer": return s("install.row.newer", { have: v.have ?? "" });
      case "elsewhere": return s(v.from === "github" ? "install.row.github" : v.from === "nexus" ? "install.row.nexus" : "install.row.file");
      case "pack": return s("install.row.pack", { pack: v.pack ?? "" });
      case "needs-kiln": {
        // (the mod API has numbers of its own: they are no version of Kiln)
        const has = plainVersion(v.has ?? "");
        const words = v.needsKiln ? s(onServer ? "install.row.kilnServer" : "install.row.kiln", { need: least(v.needsKiln), has })
          : s(onServer ? "install.row.newerKilnServer" : "install.row.newerKiln", { has });
        return words + (!v.kiln && !onServer ? ` ${t("modInstall.noKilnYet")}` : "");
      }
      case "older-kiln": return s("install.row.olderKiln", { has: plainVersion(v.has ?? "") });
      case "no-kiln": return s(onServer ? "install.row.noKilnServer" : "install.row.noKiln");
      default: return null;
    }
  };

  // the site's own texts stand together in a box, the launcher's words outside it: a mod cannot be called what Kiln says
  const name = about?.title ?? (look?.state === "pulled" ? look.title : null);
  // two lists: a profile may be named like a server ("Server: <name>" of one you joined)
  const mine = (profiles ?? []).map((p) => ({ t: { kind: "profile", id: p.id } as Target, name: p.name }));
  const hosted = (servers ?? []).map((x) => ({ t: { kind: "server", id: x.id } as Target, name: x.name }));
  const choice = ({ t: to, name }: { t: Target; name: string }) => {
    const on = target?.kind === to.kind && target.id === to.id;
    return (
      <button key={`${to.kind}/${to.id}`} type="button" role="radio" aria-checked={on} dir="auto" disabled={!!working}
        className={"k-mi-target" + (on ? " on" : "")} data-testid={`mi-into-${to.kind}-${to.id}`} onClick={() => { if (!on) { setChanged(false); setStay(false); setTarget(to); } }}>
        {name}
      </button>
    );
  };
  // (the Deck's hint for B says the same word)
  const leaves = working === "install" ? t("modInstall.window.background") : view || working ? t("common.cancel") : t("common.close");
  const footer = (
    <>
      <Button variant="ghost" data-testid="mi-close" onClick={() => { if (closes(true)) leave(); }}>{leaves}</Button>
      {actions()}
    </>
  );

  return (
    <Frame onClose={() => { if (closes()) leave(); }} title={s("install.title")} width={600} footer={footer} backLabel={leaves} full>
      <div ref={box} className="k-mi k-mi-install" data-testid="install-window">
        {changed && <p className="k-mi-note warn" role="alert" data-testid="mi-changed">{s("install.changed")}</p>}
        {!about && name && <h3 className="k-mi-install-card k-mi-install-name" dir="auto">{name}</h3>}
        {!look && <p className="k-mi-wait" role="status"><Spinner /> {s("install.looking")}</p>}
        {look?.state === "notFound" && <p>{s("install.notFound")}</p>}
        {look?.state === "unchecked" && <p role="alert">{s(look.reason === "update-kiln" ? "install.tooOld" : "install.unchecked")}</p>}
        {look?.state === "pulled" && <p>{s(look.why === "on-hold" ? "install.onHold" : look.why === "withdrawn" ? "install.withdrawn" : "install.takenDown")}</p>}
        {about && (
          <>
            <div className="k-mi-install-card">
              {picture && <img className="k-mi-picture" src={picture} alt="" onError={() => setPicture(null)} />}
              <div className="k-mi-about">
                <h3 className="k-mi-install-name" dir="auto">{about.title}</h3>
                {about.maker && <p className="k-hint" dir="auto">{s("install.by", { name: about.maker })}</p>}
                <p data-testid="mi-version">{s("install.version", { version: about.version })} · {fmtBytes(about.size)}
                  {about.beta && <> <Badge>{s("install.beta")}</Badge></>}</p>
                {about.summary && <p dir="auto">{about.summary}</p>}
              </div>
            </div>
            {about.adult && <p className="k-mi-note warn" data-testid="mi-adult">{s("install.adult")}</p>}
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
            {fixed ? (
              <section>
                <h3 className="k-mi-head">{s(fixed.pack ? "browse.action.pack" : "browse.action.server")}</h3>
                <p dir="auto" data-testid={`mi-into-${fixed.target.kind}-${fixed.target.id}`}>{fixed.name}</p>
                {fixed.pack && <p className="k-hint">{s(fixed.target.id === active.data?.profileId ? "browse.action.current" : "browse.action.profile", { name: fixed.pack.profile })}</p>}
              </section>
            ) : mine.length + hosted.length > 0 && (
              <section>
                <h3 className="k-mi-head" id="mi-into">{s("install.into")}</h3>
                <div className="k-mi-targets" role="radiogroup" aria-labelledby="mi-into">
                  {mine.map(choice)}
                  {hosted.length > 0 && <p className="k-mi-servers k-hint">{s("install.servers")}</p>}
                  {hosted.map(choice)}
                </div>
              </section>
            )}
            {!fixed && paneled.length > 0 && <p className="k-hint" data-testid="mi-away">{s("install.otherServers", { names: paneled.map((x) => x.name).join(", ") })}</p>}
            {!fixed && profiles && !mine.length && !hosted.length && <p className="k-mi-note warn">{s("install.row.noKiln")}</p>}
            {view && target && token !== null && (files.length > 0 || view.byHand) && (
              <OptionalFiles files={files} on={ticks} busy={!!working} onPress={(id) => { setChanged(false); setPicks({ token, target, ids: api.pressTick(files, ticks, id) }); }}
                onPage={view.byHand ? () => openPage(about.page) : undefined} />
            )}
            {view?.unknownFiles && !view.stopped && <p className="k-hint" data-testid="mi-files-unknown">{s("install.optional.unknown")}</p>}
            <div className="k-mi-row" aria-live="polite">
              {target && !view && !failure && <p className="k-mi-wait" role="status"><Spinner /> {t("modInstall.window.planning")}</p>}
              {view && !failure && (
                <div className="k-mi-row" data-testid="mi-row" data-row={view.row}>
                  {view.gameOnly ? <p className="k-mi-note warn">{s("install.gameOnly")}</p> : says(view) && <p className="k-mi-says">{says(view)}</p>}
                  {view.row === "elsewhere" && view.have && !view.parts.length && <p dir="ltr">{view.have} → {about.version}</p>}
                  {view.row === "elsewhere" && view.newer && <p className="k-mi-note warn">{s("install.row.newer", { have: view.have ?? "" })}</p>}
                  {view.row === "older" && about.changes && <div className="k-mi-notes" dir="auto" tabIndex={0}>{plainNotes(about.changes)}</div>}
                  {view.withdrawn && <p className="k-mi-note warn">{s("install.withdrawn")}</p>}
                  {view.newOwner && <p className="k-mi-note warn">{s("install.newOwner")}</p>}
                  {view.parts.length > 0 && (
                    <section data-testid="mi-parts">
                      <p>{s("install.brings", { count: view.parts.length })}</p>
                      <ul className="k-mi-facts">
                        {view.parts.map((p, i) => (
                          <li key={i}><span dir="auto">{p.name}</span> {p.have && <>{p.have} → </>}{p.version} · {s(`install.side.${p.side}`)}</li>
                        ))}
                      </ul>
                    </section>
                  )}
                  {view.also.length > 0 && (
                    <section data-testid="mi-also">
                      {([["install.updates", view.also.filter((a) => a.have)], ["install.also", view.also.filter((a) => !a.have)]] as const).map(([head, list]) => list.length > 0 && (
                        <Fragment key={head}>
                          <p>{s(head)}</p>
                          <ul className="k-mi-facts">
                            {list.map((a, i) => (
                              <li key={i}><span dir="auto">{a.name}</span> {a.have && <>{a.have} → </>}{a.version} · {s(a.part ? "install.partOf" : "install.neededBy", { by: a.neededBy })}</li>
                            ))}
                          </ul>
                        </Fragment>
                      ))}
                    </section>
                  )}
                  {(behind || (view.downloadBytes > 0 && (view.also.length > 0 || files.length > 0))) && (
                    <p className="k-hint" data-testid="mi-size">{behind ? <Spinner /> : t("modInstall.window.size", { size: fmtBytes(view.downloadBytes) })}</p>
                  )}
                  {(view.leaves?.length ?? 0) > 0 && <p className="k-mi-note warn">{s(onServer ? "install.leavesServer" : "install.leaves", { names: view.leaves!.join(", ") })}</p>}
                  {onServer && (view.players?.length ?? 0) > 0 && <p data-testid="mi-players">{s("install.players", { names: view.players!.join(", ") })}</p>}
                  {view.unknownFit && !view.stopped && <p className="k-mi-note warn">{t(onServer ? "modInstall.server.unknownFit" : "modInstall.ask.unknownFit", { name: about.title, version: about.version })}</p>}
                  {view.running && !onServer && (edits || !["same", "pack"].includes(view.row)) && <p className="k-mi-note">{s("install.running")}</p>}
                  {view.running && view.update && !view.stopped && <p className="k-mi-note">{s("install.serverStaged")}</p>}
                  {view.serverBound && <p className="k-mi-note warn">{t("modInstall.ask.serverProfile")}</p>}
                  {view.keepsNone && <p className="k-mi-note warn">{t("modInstall.ask.keepsNone")}</p>}
                  {view.stopped && stopped && (
                    <>
                      <p className="k-mi-bad" role="alert" dir="auto">{stopped.text}</p>
                      {stopped.detail && <p className="k-hint" dir="auto">{stopped.detail}</p>}
                      {view.stopped.pageUrl && <button type="button" className="k-link" onClick={() => openPage(view.stopped!.pageUrl!)}>{t("modInstall.openPage")}</button>}
                    </>
                  )}
                </div>
              )}
              {older && goes && !failure && (
                <div className="k-mi-stay" data-testid="mi-stay">
                  <Toggle checked={stay} disabled={!!working} onChange={setStay} label={s("browse.older.stay")} hint={stay ? s("browse.older.stayOn") : s("browse.older.stayOff", { newest: older.newest })} />
                </div>
              )}
              {failure && <p className="k-mi-bad" role="alert" dir="auto">{failure.text}</p>}
              {working && working !== "saving" && <p className="k-mi-wait" role="status"><Spinner /> {working === "kiln" ? t("modInstall.updating") : s("install.working")}</p>}
            </div>
          </>
        )}
        <MoreBelow />
      </div>
    </Frame>
  );
}

/** A mod that brings much along makes the window scroll: an arrow at its lower edge says so until the end is in sight. */
function MoreBelow() {
  const end = useRef<HTMLSpanElement>(null);
  const [more, setMore] = useState(false);
  useEffect(() => {
    const seen = new IntersectionObserver((e) => setMore(!e[e.length - 1].isIntersecting));
    seen.observe(end.current!);
    return () => seen.disconnect();
  }, []);
  return (
    <>
      <span ref={end} className="k-mi-end" aria-hidden />
      <span className={"k-mi-more" + (more ? " on" : "")} aria-hidden data-testid="mi-more"><ChevronDown /></span>
    </>
  );
}
