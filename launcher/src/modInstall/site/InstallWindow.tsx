// The window of "Install with Kiln" for one mod of kiln.nexus, in the desktop looks and on the Deck. It opens at once,
// asks what the site says of the link and what that means for where it goes, and writes only at its main button.
import { useQueryClient } from "@tanstack/react-query";
import { Check, ChevronDown, X } from "lucide-react";
import { Fragment, useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState, type ReactNode, type RefObject } from "react";
import { useNavigate } from "react-router-dom";
import * as commands from "../../api/commands";
import { qk, useActiveProfile, useGame, useGameStatus, useProfiles } from "../../api/hooks";
import { SETTLE_MS, unsettle } from "../../deck/settle";
import { HoldButton } from "../../deck/ui";
import { useT } from "../../i18n";
import { safeExternalUrl } from "../../pages/mods/details";
import { useServers } from "../../pages/servers/serverApi";
import { addToServer } from "../../pages/servers/serverModsFlows";
import { addAsk, askEmpty, askOf, withReplaced } from "../../pages/servers/serverModsModel";
import { checkModUpdates } from "../../shell/modUpdates";
import { Badge, Button, Spinner, Toggle, errorText, fmtBytes, runTask, toast, waitTask } from "../../ui";
import { serverProfile, type Failed, type Ready, type Switched, type UpdateResult } from "../api";
import { askPage, cancelWaiting, goBack, manage, notesOf, openWindow, refresh, sayResult, sayUpdated, sayWaiting, type Target as FlowTarget } from "../flows";
import { Frame, useOnDeck } from "../Frame";
import { handOver, sayStaged, takeBack } from "../onServer";
import { failedSentence, isQuestion, plainNotes, serverError, serverSays } from "../words";
import { verifyDestination } from "./browse/detail";
import { InstallActivity } from "./InstallActivity";
import * as api from "./install";
import { FOR_KILN_MS, INSTALL_EVENT, newestOf, useInstallStore, type Look, type Target, type View } from "./install";
import { classifyView, filesForAll, filesThatCome, filesThatGo, labelPlaces, orderInstallTargets, placeKey, replaces, sameTarget, viewStillMatches, type LabeledPlace } from "./installMulti";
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
interface Server { id: string; name: string; kind: string; runner?: string; dir: string | null; port?: number; remote?: { host?: string } | null }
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

/** Per-place view request. `ids`: the ticked optional files; null: as they are there. A copy that is only linked keeps
 *  the ones it has. */
const fetchPlaceView = async (token: number, target: Target, gameId: string | null, ids: string[] | null) => {
  const got = await api.view(token, target, gameId, ids);
  return ids && replaces(got) ? api.view(token, target, gameId) : got;
};
/** Per-place install request: it installs what the last view of the place said, with its optional files. */
const startPlaceInstall = (token: number, target: Target, confirmed: boolean, gameId: string | null, stay = false) =>
  api.start(token, target, confirmed, gameId, stay);

type DeferredServer =
  | { kind: "addFlow"; token: number; serverId: string; name: string; refs: commands.LibraryRef[]; own: commands.LibraryRef[]; running: boolean }
  | { kind: "handOver"; serverId: string; name: string };

interface PlaceOutcome {
  place: LabeledPlace;
  shownView?: View;
  state: "done" | "waiting" | "already" | "asks" | "failed" | "changed" | "skipped";
  reason?: string;
  /** Not installed because the player canceled. */
  canceled?: boolean;
  yes?: boolean;
  at?: FlowTarget;
  done?: Switched[];
  waiting?: Ready[];
  live?: UpdateResult["live"];
  keepsNone?: boolean;
  undone?: boolean;
  linked?: boolean;
  serverAdd?: DeferredServer;
  updateAsk?: { at: FlowTarget; result: UpdateResult; keepsNone: boolean };
}

/** What there is to say about a place it went into, such as a mod that could not be switched on in the game. */
const notesIn = (o: PlaceOutcome) => (o.done ?? []).map(notesOf).filter(Boolean).join(" ");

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
  const servers = useMemo(() => allServers?.filter(takes), [allServers]);
  const paneled = useMemo(() => allServers?.filter(panel) ?? [], [allServers]);
  const active = useActiveProfile(gameId);
  const activeId = active.data?.profileId ?? null;
  const [look, setLook] = useState<Look | null>(null);
  const [picture, setPicture] = useState<string | null>(null);
  const [fixed] = useState(() => useInstallStore.getState().fixed);
  const [picked, setPicked] = useState<Target[]>(() => {
    const startAt = useInstallStore.getState().at;
    return startAt ? [startAt] : [];
  });
  /** True once the initial pick was set (so toggling off the last chip stays empty instead of re-picking). */
  const initialized = useRef(!!useInstallStore.getState().at || !!useInstallStore.getState().fixed);
  const [older] = useState(() => useInstallStore.getState().older);
  const [stay, setStay] = useState(!!older?.stay);
  /** The optional files the player ticked, from the first change on; none yet: every place keeps the ones it has. `of`:
   *  the version they are files of. `at`: the places that were picked then: another one that is picked alone later starts
   *  with its own. */
  const [picks, setPicks] = useState<{ ids: string[]; of: string; at: string[] } | null>(null);
  /** Per-place view answers keyed by `"kind/id"`, with the ticks they are for; answers for unpicked places are discarded. */
  const [views, setViews] = useState<Record<string, { token: number; ids: string[] | null; view: View }>>({});
  const [viewErrors, setViewErrors] = useState<Record<string, { token: number; text: string }>>({});
  /** `yes`: the player may say yes to it all the same (who made the mod is in question). `kiln`: a newer Kiln comes
   *  first, which only the downloaded mod said. */
  const [failure, setFailure] = useState<{ text: string; yes?: boolean; kiln?: NeededKiln } | null>(null);
  /** Said above a window that shows everything anew. */
  const [changed, setChanged] = useState(false);
  const [working, setWorking] = useState<false | "install" | "kiln" | "saving">(false);
  /** Running install task id shown by `<InstallActivity/>`. */
  const [activeTaskId, setActiveTaskId] = useState<commands.TaskId | null>(null);
  /** Live multi-place install status while working, and summary once done. */
  const [activePlace, setActivePlace] = useState<string | null>(null);
  const [liveStatus, setLiveStatus] = useState<Record<string, PlaceOutcome["state"] | "working">>({});
  const [summary, setSummary] = useState<PlaceOutcome[] | null>(null);
  const [summaryBusy, setSummaryBusy] = useState<string | null>(null);
  /** Counts the looks at the target. */
  const [again, setAgain] = useState(0);
  /** One press: a second one before the window changes installs nothing. */
  const pressed = useRef(false);
  const box = useRef<HTMLDivElement>(null);

  /** The look under way, the token of the one shown, and pending deferred server add-flows holding a token. */
  const looks = useRef(0);
  const held = useRef<number | null>(null);
  const tokenHolders = useRef<Map<number, number>>(new Map());
  const handledAsks = useRef<Set<string>>(new Set());
  const toastedAsks = useRef<Map<string, number>>(new Map());
  const pickedKeysRef = useRef<Set<string>>(new Set());
  const requestedViews = useRef<Map<string, { stamp: string; ids: string[] | null }>>(new Map());
  /** The button installs what the last answer for its place said, so two ticks in a row are asked one after the other. */
  const turns = useRef<Map<string, Promise<unknown>>>(new Map());
  const viewSeq = useRef<Record<string, number>>({});

  const drop = useCallback(() => {
    const tok = held.current;
    held.current = null;
    if (tok !== null && !(tokenHolders.current.get(tok) ?? 0)) {
      void api.close(tok).catch(() => {});
    }
  }, []);
  const retainToken = (tok: number) => {
    tokenHolders.current.set(tok, (tokenHolders.current.get(tok) ?? 0) + 1);
  };
  const releaseToken = (tok: number) => {
    const next = (tokenHolders.current.get(tok) ?? 1) - 1;
    if (next <= 0) {
      tokenHolders.current.delete(tok);
      if (held.current !== tok) void api.close(tok).catch(() => {});
    } else {
      tokenHolders.current.set(tok, next);
    }
  };

  const load = useCallback(async () => {
    const mine = ++looks.current;
    drop();
    requestedViews.current.clear();
    setLook(null);
    setViews({});
    setViewErrors({});
    setFailure(null);
    setSummary(null);
    setLiveStatus({});
    setActivePlace(null);
    setActiveTaskId(null);
    const got = await api.look(link).catch((): Look => ({ state: "unchecked", reason: "error", page: "" }));
    const of = got.state === "found" ? got.token : null;
    if (mine === looks.current) { held.current = of; setLook(got); }
    else if (of !== null) void api.close(of).catch(() => {});
  }, [link, drop]);
  useEffect(() => {
    void load();
    // (an install that goes on in the background still needs its answer)
    return () => { looks.current++; if (!pressed.current) drop(); };
  }, [load, drop]);

  const about = look?.state === "found" ? look : null;
  const token = about?.token ?? null;

  // two lists: a profile may be named like a server ("Server: <name>" of one you joined), and duplicates are disambiguated
  const allPlaces = useMemo(() => {
    const raw = [
      ...(profiles ?? []).map((p) => ({
        t: { kind: "profile", id: p.id } as Target,
        name: p.name,
        active: p.id === activeId,
        modCount: Object.values(p.counts ?? {}).reduce((a, b) => a + b, 0),
      })),
      ...(servers ?? []).map((x) => ({
        t: { kind: "server", id: x.id } as Target,
        name: x.name,
        host: x.remote?.host ?? null,
        port: x.port,
      })),
    ];
    return labelPlaces(raw, {
      inUse: s("browse.place.inUse"),
      mods: (count) => s("browse.packs.mods", { count }),
      server: s("browse.side.server"),
    });
  }, [profiles, servers, activeId, s]);

  const mine = useMemo(() => allPlaces.filter((p) => p.t.kind === "profile"), [allPlaces]);
  const hosted = useMemo(() => allPlaces.filter((p) => p.t.kind === "server"), [allPlaces]);
  const placeMap = useMemo(() => new Map(allPlaces.map((p) => [p.key, p])), [allPlaces]);

  const placeOf = useCallback((to: Target): LabeledPlace => {
    const k = placeKey(to);
    return placeMap.get(k) ?? { t: to, key: k, name: to.id, hint: null, label: to.id };
  }, [placeMap]);

  const multi = !fixed && picked.length > 1;
  const target: Target | null = fixed ? fixed.target : picked.length === 1 ? picked[0] : null;
  const singleKey = target ? placeKey(target) : null;
  // (never the answer for another place than the one that is picked)
  const view = singleKey && views[singleKey]?.token === token ? views[singleKey].view : null;
  const version = about ? `${about.version} ${about.size}` : "";
  const ids = picks && picks.of === version && (multi || (singleKey && picks.at.includes(singleKey))) ? picks.ids : null;
  const singleViewError = singleKey && viewErrors[singleKey]?.token === token ? viewErrors[singleKey].text : null;
  const singleFailure = useMemo(() => failure ?? (singleViewError ? { text: singleViewError } : null), [failure, singleViewError]);

  const orderedPicked = useMemo(() => {
    if (fixed) return [placeOf(fixed.target)];
    const listed = allPlaces.filter((p) => picked.some((x) => sameTarget(x, p.t)));
    const listedKeys = new Set(listed.map((p) => p.key));
    const extras = picked.filter((t) => !listedKeys.has(placeKey(t))).map(placeOf);
    return [...listed, ...extras];
  }, [fixed, allPlaces, picked, placeOf]);

  /** The answer for a place is for other ticks than the ones on screen: the next one is on its way. */
  const late = (key: string) => views[key]?.token === token && views[key].ids !== ids;
  const behind = orderedPicked.some((p) => late(p.key));
  /** The version is there and other optional files are ticked than it has. */
  const edits = view?.row === "same" && view.nothing === false;
  const answers = useMemo(() => orderedPicked.flatMap((p) => (views[p.key]?.token === token ? [views[p.key].view] : [])), [orderedPicked, views, token]);
  /** The optional files the window lists. Without a Kiln they run with there is nothing to pick. */
  const listed = useMemo(() => (multi ? filesForAll(answers)
    : { files: !view || view.gameOnly || replaces(view) || ["no-kiln", "needs-kiln", "older-kiln"].includes(view.row) ? [] : view.optional ?? [], differ: [] }),
  [multi, answers, view]);
  const files = listed.files;
  const differ = ids ? [] : listed.differ;
  const ticks = ids ?? files.filter((f) => f.ticked).map((f) => f.id);
  const byHand = answers.some((v) => v.byHand);
  const press = (id: string) => {
    setChanged(false);
    setFailure(null);
    // (one that only some places have comes to all of them)
    setPicks({ ids: api.pressTick(files, differ.includes(id) ? ticks.filter((x) => x !== id) : ticks, id), of: version, at: orderedPicked.map((p) => p.key) });
  };
  // a place that was not picked with them, alone now: it starts with the files it has
  useEffect(() => { if (singleKey && picks && !picks.at.includes(singleKey)) setPicks(null); }, [singleKey, picks]);

  const multiStamp = useMemo(() => {
    if (!multi || token === null) return "";
    return orderedPicked.map((p) => {
      const v = views[p.key]?.token === token ? `${views[p.key].view.row} ${classifyView(views[p.key].view)}` : "";
      const e = viewErrors[p.key]?.token === token ? viewErrors[p.key].text : "";
      return `${p.key}:${v}:${e}`;
    }).join("|");
  }, [multi, token, orderedPicked, views, viewErrors]);

  const { ready, meant, closes } = useMeant(box, [look, view, singleFailure, multiStamp]);
  // Re-arm the Deck settle guard synchronously at commit time so async content arriving unprompted (look, single-place
  // view, failure) is already settled before the next paint or input, never when the player toggles chips into multi-select.
  useLayoutEffect(() => { if (deck && look) unsettle(); }, [deck, look]);
  // (nor for the answer to a tick)
  const answered = !!view;
  useLayoutEffect(() => { if (deck && answered) unsettle(); }, [deck, answered]);
  useLayoutEffect(() => { if (deck && singleFailure) unsettle(); }, [deck, singleFailure]);

  useEffect(() => {
    if (token === null || !about?.picture) return;
    let live = true;
    void api.picture(token).then((p) => { if (live) setPicture(p); }).catch(() => {});
    return () => { live = false; };
  }, [token, about?.picture]);

  // the profile in use is picked at the start, else the first there is; again when a picked one is deleted meanwhile
  useEffect(() => {
    if (fixed || working || summary || !profiles || loading || (gameId && active.isPending)) return;
    const there = (x: Target) => (x.kind === "profile" ? profiles : servers)?.some((y) => y.id === x.id) ?? true;
    const defaultPick = (): Target | null => {
      const myProfile = [active.data?.profileId, profiles[0]?.id].find((id) => profiles.some((p) => p.id === id));
      return myProfile ? { kind: "profile", id: myProfile } : servers?.[0] ? { kind: "server", id: servers[0].id } : null;
    };
    if (!initialized.current) {
      // (with no profile at all, once the servers are listed)
      const next = defaultPick();
      if (!next) return;
      initialized.current = true;
      setPicked([next]);
      return;
    }
    const kept = picked.filter(there);
    if (kept.length === picked.length) return;
    if (kept.length > 0) {
      setPicked(kept);
      setChanged(true);
    } else {
      const next = defaultPick();
      setPicked(next ? [next] : []);
      setChanged(true);
      setStay(false);
    }
  }, [fixed, working, summary, picked, profiles, servers, active.data, active.isPending, gameId, loading]);

  // Keep per-place views in sync with picked places; discard any late answer for a place no longer picked.
  const activeTargets = useMemo(() => (fixed ? [fixed.target] : picked), [fixed, picked]);
  pickedKeysRef.current = new Set(activeTargets.map(placeKey));

  useEffect(() => {
    if (token === null) return;
    const wantedKeys = new Set(activeTargets.map(placeKey));
    for (const k of [...requestedViews.current.keys()]) {
      if (!wantedKeys.has(k)) {
        requestedViews.current.delete(k);
        viewSeq.current[k] = (viewSeq.current[k] ?? 0) + 1;
      }
    }
    setViews((prev) => {
      let dirty = false;
      const next: typeof prev = {};
      for (const [k, v] of Object.entries(prev)) {
        if (wantedKeys.has(k) && v.token === token) next[k] = v;
        else dirty = true;
      }
      return dirty ? next : prev;
    });
    setViewErrors((prev) => {
      let dirty = false;
      const next: typeof prev = {};
      for (const [k, v] of Object.entries(prev)) {
        if (wantedKeys.has(k) && v.token === token) next[k] = v;
        else dirty = true;
      }
      return dirty ? next : prev;
    });
    const stamp = `${token}:${gameId ?? ""}:${again}`;
    for (const to of activeTargets) {
      const k = placeKey(to);
      const asked = requestedViews.current.get(k);
      if (asked?.stamp === stamp && asked.ids === ids) continue;
      requestedViews.current.set(k, { stamp, ids });
      const req = (viewSeq.current[k] = (viewSeq.current[k] ?? 0) + 1);
      // (for other ticks alone what it said stays on screen until the next answer)
      if (asked?.stamp !== stamp) setViews((prev) => { if (!(k in prev)) return prev; const n = { ...prev }; delete n[k]; return n; });
      setViewErrors((prev) => { if (!(k in prev)) return prev; const n = { ...prev }; delete n[k]; return n; });
      const turn = (turns.current.get(k) ?? Promise.resolve()).then(() => (viewSeq.current[k] === req ? fetchPlaceView(token, to, gameId, ids) : null));
      turns.current.set(k, turn.catch(() => {}));
      turn
        .then((got) => {
          if (!got || held.current !== token || viewSeq.current[k] !== req || !pickedKeysRef.current.has(k)) return;
          setViews((prev) => ({ ...prev, [k]: { token, ids, view: got } }));
          setViewErrors((prev) => { if (!(k in prev)) return prev; const n = { ...prev }; delete n[k]; return n; });
        })
        .catch((e) => {
          if (held.current !== token || viewSeq.current[k] !== req || !pickedKeysRef.current.has(k)) return;
          setViewErrors((prev) => ({ ...prev, [k]: { token, text: errorText(e) } }));
          setViews((prev) => { if (!(k in prev)) return prev; const n = { ...prev }; delete n[k]; return n; });
        });
    }
  }, [token, activeTargets, gameId, again, ids]);

  /** This window is still the one on screen (not closed, nor replaced by a newer link). */
  const here = () => useInstallStore.getState().seq === seq;
  const leave = () => { if (here()) useInstallStore.getState().done(); };
  /** What the window showed is not so any more: it says that and shows everything anew. */
  const anew = () => { setChanged(true); return load(); };

  const rest = () => {
    pressed.current = false;
    setWorking(false);
    setActivePlace(null);
    if (here()) useInstallStore.getState().setBusy(false);
    else drop();
  };

  /** Starts a per-place install task, binding its id to `<InstallActivity/>` until it settles. */
  const runInstallTask = async <R,>(start: () => Promise<commands.TaskId>): Promise<R> => {
    const id = await start();
    setActiveTaskId(id);
    try {
      return await waitTask<R>(id);
    } finally {
      setActiveTaskId((cur) => (cur === id ? null : cur));
    }
  };

  /** Single-place install: identical to today's behavior. */
  const install = async (confirmed: boolean) => {
    if (token === null || !target || !view || behind || !about || pressed.current) return;
    pressed.current = true;
    setWorking("install");
    setFailure(null);
    setChanged(false);
    useInstallStore.getState().setBusy(true);
    try {
      if (fixed) await verifyDestination(fixed);
      if (replaces(view)) {
        await runInstallTask(() => startPlaceInstall(token, target, confirmed, gameId, !!older && stay));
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
        const result = await runInstallTask<UpdateResult>(() => startPlaceInstall(token, target, confirmed, gameId, !!older && stay && !server));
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
        const { refs } = await runInstallTask<api.Fetched>(() => startPlaceInstall(token, target, confirmed, gameId, false));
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

  /** Runs a deferred server add flow or rented hand-over from a summary button or toast. */
  const openDeferred = (entry: PlaceOutcome, otherAsks: PlaceOutcome[] = []) => {
    const key = entry.place.key;
    if (handledAsks.current.has(key)) return;
    handledAsks.current.add(key);
    const said = toastedAsks.current.get(key);
    if (said !== undefined) toast.dismiss(said);
    for (const other of otherAsks) {
      if (other.place.key !== key) offerAskToast(other);
    }
    if (here()) leave();
    if (entry.serverAdd?.kind === "addFlow") {
      const { token: tok, serverId, name, refs, own, running: wasRunning } = entry.serverAdd;
      void (async () => {
        try {
          navigate(`/servers/${encodeURIComponent(serverId)}/mods`);
          const running = await commands.serverStatus(serverId).then((x) => x.state === "running", () => wasRunning);
          if (await addToServer({ id: serverId, name, qc, running }, refs, null, undefined, own)) {
            await api.added(tok, serverId).catch(() => {});
            await refresh(qc, serverProfile(serverId)).catch(() => {});
            if (older && stay && about) await stayAfterAdd(qc, serverId, refs[0], about.title, about.version);
          }
        } finally {
          releaseToken(tok);
        }
      })();
    } else if (entry.serverAdd?.kind === "handOver") {
      navigate(`/servers/${encodeURIComponent(entry.serverAdd.serverId)}/mods`);
    } else if (entry.updateAsk) {
      const { at, result, keepsNone } = entry.updateAsk;
      setTimeout(() => sayResult(qc, at, result, keepsNone), 0);
    }
  };

  const offerAskToast = (entry: PlaceOutcome) => {
    const key = entry.place.key;
    if (!about || handledAsks.current.has(key) || toastedAsks.current.has(key)) return;
    toastedAsks.current.set(key, toast.info(s("browse.done.asks", { name: about.title, server: entry.place.label }), undefined, {
      ms: 0,
      actions: [{ label: s("browse.done.look"), onClick: () => openDeferred(entry) }],
    }));
  };
  // The window goes, closed or because a newer link takes its place: a place that still asks is offered as a message.
  const asksLeft = useRef<() => void>(() => {});
  asksLeft.current = () => { for (const o of summary ?? []) if (o.state === "asks") offerAskToast(o); };
  useEffect(() => () => asksLeft.current(), []);

  /** How places ended whose window was closed meanwhile, as messages. */
  const tellAway = (list: PlaceOutcome[]) => {
    if (!about) return;
    const done = list.filter((o) => o.state === "done");
    const failed = list.filter((o) => o.state === "failed" || o.state === "changed");
    const notes = done.flatMap((o) => { const said = notesIn(o); return said ? [`${o.place.label}: ${said}`] : []; });
    for (const o of list) if (o.state === "waiting" && o.waiting?.length) sayWaiting(qc, o.waiting);
    if (failed.length && !done.length && failed.every((o) => o.canceled)) toast.info(about.title, t("modInstall.window.canceled"));
    else if (failed.length) {
      toast.info(s("install.multi.partialToast", { name: about.title, done: done.length, failed: failed.length }),
        [...failed.map((o) => `${o.place.label}: ${o.reason ?? ""}`), ...notes].join(" "), { ms: 0 });
    } else if (done.length) {
      toast.ok(s("install.multi.doneToast", { name: about.title, count: done.length }),
        notes.length ? notes.join(" ") : done.map((o) => o.place.label).join(", "), notes.length ? { ms: 0 } : {});
    }
    for (const o of list) if (o.state === "asks") offerAskToast(o);
  };

  /** Runs one place inside a multi-place install (or Retry of one failed place). */
  const runOnePlace = async (tok: number, place: LabeledPlace, shownView: View, askFresh: boolean, forceConfirmed: boolean): Promise<PlaceOutcome> => {
    if (!about) return { place, shownView, state: "failed", reason: s("install.failed") };
    const broke = (e: unknown): PlaceOutcome =>
      STALE.includes(reasonOf(e) as string) ? { place, shownView, state: "changed", reason: s("install.multi.changed") }
        : commands.toKilnError(e).code === "canceled" ? { place, shownView, state: "failed", canceled: true, reason: t("modInstall.window.canceled") }
          : { place, shownView, state: "failed", reason: needsKiln(e) ? t("modInstall.fail.needsKiln") : errorText(serverError(t, e)) };
    let activeView = shownView;
    if (askFresh) {
      try {
        const fresh = await fetchPlaceView(tok, place.t, gameId, ids);
        if (!viewStillMatches(shownView, fresh)) {
          return { place, shownView, state: "changed", reason: s("install.multi.changed") };
        }
        activeView = fresh;
      } catch (e) { return broke(e); }
    }
    const confirmed = forceConfirmed || activeView.withdrawn || activeView.newOwner || activeView.row === "elsewhere" || replaces(activeView);
    try {
      if (replaces(activeView)) {
        await runInstallTask(() => startPlaceInstall(tok, place.t, confirmed, gameId, !!older && stay));
        const profile = place.t.kind === "server" ? serverProfile(place.t.id) : place.t.id;
        await refresh(qc, profile).catch(() => {});
        void checkModUpdates(qc, { offline: true }).catch(() => {});
        return { place, shownView, state: "done", linked: true };
      }
      if (place.t.kind === "profile" || activeView.update) {
        const serverId = place.t.kind === "server" ? place.t.id : null;
        const at: FlowTarget = { gameId: gameId ?? "", profile: serverId ? serverProfile(serverId) : place.t.id, flush: async () => true };
        const result = await runInstallTask<UpdateResult>(() => startPlaceInstall(tok, place.t, confirmed, gameId, !!older && stay && !serverId));
        await refresh(qc, at.profile).catch(() => {});
        const failed = result.outcomes.flatMap((o) => (o.state === "failed" ? [o] : []));
        if (failed.length && !result.asks.length) {
          if (failed.some((o) => STALE.includes(reasonOf(o.error) as string))) {
            return { place, shownView, state: "changed", reason: s("install.multi.changed") };
          }
          const text = failed.map((o) => { const said = failedSentence(t, o); return [said.text, said.detail].filter(Boolean).join(" "); }).join(" ");
          const kiln = failed.map(kilnOf).find((k) => k);
          return {
            place, shownView, state: "failed",
            reason: kiln && !kiln.from && !serverId ? `${text} ${t("modInstall.noKilnYet")}` : text,
            yes: failed.every(isQuestion),
          };
        }
        const handed = !!serverId && !!result.handOver?.length;
        if (handed) {
          handOver(serverId!, result.handOver!);
          if (serverId && older && stay && !failed.length) await stayOn(qc, null, about.title, about.version);
          return { place, shownView, state: "asks", serverAdd: { kind: "handOver", serverId: serverId!, name: place.label } };
        }
        if (result.asks.length) {
          if (serverId && older && stay && !failed.length) await stayOn(qc, null, about.title, about.version);
          return { place, shownView, state: "asks", updateAsk: { at, result, keepsNone: !!activeView.keepsNone } };
        }
        const done = result.outcomes.flatMap((o) => (o.state === "updated" ? [o] : []));
        const waiting = result.outcomes.filter((o): o is Extract<typeof o, { state: "waiting" }> => o.state === "waiting");
        if (serverId && older && stay) {
          const own = new Set(about.mods.map((key) => key.toLowerCase()));
          const mod = done.flatMap((o) => o.mods).find((m) => own.has((m.kind + "/" + m.id).toLowerCase()));
          await stayOn(qc, mod, about.title, about.version);
        }
        if (waiting.length && !done.length) {
          return { place, shownView, state: "waiting", at, waiting };
        }
        return { place, shownView, state: "done", at, done, live: result.live, keepsNone: !!activeView.keepsNone };
      } else {
        const { refs } = await runInstallTask<api.Fetched>(() => startPlaceInstall(tok, place.t, confirmed, gameId, false));
        await refresh(qc).catch(() => {});
        const own = activeView.row === "elsewhere" ? refs.slice(0, refs.length - activeView.also.length) : [];
        const running = await commands.serverStatus(place.t.id).then((x) => x.state === "running", () => activeView.running);
        let items: commands.ServerAddItem[];
        try {
          const [checked, nowMods] = await Promise.all([
            commands.serverModsCheck(place.t.id, refs),
            commands.serverMods(place.t.id),
          ]);
          items = withReplaced(checked, nowMods);
        } catch (e) { return broke(e); }
        const refused = items.filter((i) => i.action === "refused");
        const go = items.filter((i) => i.action === "new" || i.action === "update");
        if (!refused.length && !go.length) {
          return { place, shownView, state: "already" };
        }
        const ask = addAsk(go, own);
        const needsStop = running && go.some((i) => i.live === "stop");
        if (!refused.length && askEmpty(ask) && !needsStop) {
          const entries = go.map((i) => i.entry);
          const options: commands.ServerAddOptions | undefined = askEmpty(addAsk(go)) ? undefined : { replaceByHand: true, changesCharacters: false };
          try {
            const put = await runInstallTask<commands.ServerAddResult>(() => commands.serverModsAdd(place.t.id, entries, options));
            await api.added(tok, place.t.id).catch(() => {});
            await refresh(qc, serverProfile(place.t.id)).catch(() => {});
            if (older && stay) await stayAfterAdd(qc, place.t.id, refs[0], about.title, about.version);
            // (as the server's page says it: what goes live in the running server waits for no restart)
            const hot = put.live && go.every((i) => i.live === "hot" || i.live === null);
            const restart = running && !hot && go.some((i) => i.live === "restart" || i.live === "hot");
            return { place, shownView, state: "done", live: restart ? "staged" : "direct" };
          } catch (e) {
            if (!askOf(e)) return broke(e);
          }
        }
        retainToken(tok);
        return {
          place, shownView, state: "asks",
          serverAdd: { kind: "addFlow", token: tok, serverId: place.t.id, name: place.label, refs, own, running },
        };
      }
    } catch (e) { return broke(e); }
  };

  /** Multi-place install: sequential, one download, fresh view before every place after the first. */
  const installMulti = async (forceConfirmed: boolean) => {
    if (token === null || !about || behind || pressed.current) return;
    const toRun: { place: LabeledPlace; t: Target; view: View }[] = [];
    const preset: PlaceOutcome[] = [];
    for (const p of orderedPicked) {
      const v = views[p.key]?.token === token ? views[p.key].view : null;
      const err = viewErrors[p.key]?.token === token ? viewErrors[p.key].text : null;
      if (!v) {
        if (err) preset.push({ place: p, state: "skipped", reason: err });
        continue;
      }
      const kind = classifyView(v);
      if (kind === "same") preset.push({ place: p, shownView: v, state: "already" });
      else if (kind === "skip") preset.push({ place: p, shownView: v, state: "skipped", reason: skipReason(v, p.t.kind === "server") });
      else toRun.push({ place: p, t: p.t, view: v });
    }
    if (!toRun.length) return;

    pressed.current = true;
    setWorking("install");
    setFailure(null);
    setChanged(false);
    setLiveStatus({});
    useInstallStore.getState().setBusy(true);
    const ordered = orderInstallTargets(toRun);
    const outcomes = new Map<string, PlaceOutcome>(preset.map((o) => [o.place.key, o]));

    try {
      for (let i = 0; i < ordered.length; i++) {
        const item = ordered[i];
        setActivePlace(item.place.key);
        setLiveStatus((prev) => ({ ...prev, [item.place.key]: "working" }));
        const outcome = await runOnePlace(token, item.place, item.view, i > 0, forceConfirmed);
        outcomes.set(item.place.key, outcome);
        setLiveStatus((prev) => ({ ...prev, [item.place.key]: outcome.state }));
        if (outcome.canceled) {
          // (canceled is canceled: it does not start over for the next place)
          for (const left of ordered.slice(i + 1)) outcomes.set(left.place.key, { ...outcome, place: left.place, shownView: left.view });
          break;
        }
      }
      const finalList = orderedPicked.map((p) => outcomes.get(p.key)).filter((x): x is PlaceOutcome => !!x);
      if (!here()) tellAway(finalList);
      else {
        setSummary(finalList);
        const asking = finalList.filter((o) => o.state === "asks");
        if (asking.length > 1) asking.forEach(offerAskToast);
      }
    } finally {
      rest();
    }
  };

  /** Retries one failed place inside the summary. */
  const retryPlace = async (entry: PlaceOutcome, confirmQuestion = false) => {
    if (token === null || !entry.shownView || summaryBusy || pressed.current) return;
    pressed.current = true;
    setSummaryBusy(entry.place.key);
    setWorking("install");
    useInstallStore.getState().setBusy(true);
    try {
      const next = await runOnePlace(token, entry.place, entry.shownView, true, confirmQuestion);
      if (here()) setSummary((prev) => prev ? prev.map((o) => (o.place.key === entry.place.key ? next : o)) : prev);
      else tellAway([next]);
    } finally {
      setSummaryBusy(null);
      rest();
    }
  };

  /** Re-opens the single-place window for a place whose state changed mid-run. */
  const lookAgainPlace = (entry: PlaceOutcome) => {
    if (summaryBusy) return;
    // Offer any pending asking servers as toasts before leaving the summary.
    for (const o of (summary ?? []).filter((x) => x.state === "asks")) offerAskToast(o);
    setSummary(null);
    setPicked([entry.place.t]);
    setPicks((was) => was && { ...was, at: [entry.place.key] });
    initialized.current = true;
    void anew();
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
    useInstallStore.getState().waitForKiln(link, view?.row === "needs-kiln" || singleFailure?.kiln ? had : null, target, older && { ...older, stay });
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
  const stoppedOf = (v: View) => {
    const tr = v.trouble;
    return !v.stopped ? null
      : tr?.kind === "byHand" ? { text: t("modInstall.server.why.byHand", { name: tr.name ?? "" }), detail: null }
        : tr?.kind === "ownPage" ? { text: s("install.farServer", { name: tr.name ?? "" }), detail: null }
          : tr?.kind === "unread" ? { text: s("install.unread"), detail: null }
          : (tr && serverSays(t, tr)) || { text: v.stopped.message, detail: null };
  };
  const stopped = view ? stoppedOf(view) : null;

  /** What the row says for any place's view. */
  const saysFor = (v: View, isServer: boolean): string | null => {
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
        const words = v.needsKiln ? s(isServer ? "install.row.kilnServer" : "install.row.kiln", { need: least(v.needsKiln), has })
          : s(isServer ? "install.row.newerKilnServer" : "install.row.newerKiln", { has });
        return words + (!v.kiln && !isServer ? ` ${t("modInstall.noKilnYet")}` : "");
      }
      case "older-kiln": return s("install.row.olderKiln", { has: plainVersion(v.has ?? "") });
      case "no-kiln": return s(isServer ? "install.row.noKilnServer" : "install.row.noKiln");
      default: return null;
    }
  };
  const says = (v: View) => saysFor(v, onServer);

  const skipReason = (v: View, isServer: boolean): string => {
    if (v.gameOnly) return s("install.gameOnly");
    const st = stoppedOf(v);
    if (st) return [st.text, st.detail].filter(Boolean).join(" ");
    if (v.row === "elsewhere" && v.newer) return s("install.row.newer", { have: v.have ?? "" });
    return saysFor(v, isServer) ?? "";
  };

  /** Short per-place line when several places are picked. */
  const shortLineOf = (v: View, isServer: boolean): string => {
    if (classifyView(v) === "skip") return skipReason(v, isServer);
    if (classifyView(v) === "same") return s("install.multi.already");
    const main = v.row === "new" ? s("install.multi.new")
      : v.row === "in-library" ? s("install.multi.inLibrary")
      : saysFor(v, isServer) ?? "";
    const extras: string[] = [];
    if (v.row === "elsewhere" && v.have && !v.parts.length) extras.push(`${v.have} → ${about!.version}`);
    if (v.running && !isServer) extras.push(s("install.running"));
    if (v.running && v.update) extras.push(s("install.serverStaged"));
    if (v.unknownFit) {
      extras.push(t(isServer ? "modInstall.server.unknownFit" : "modInstall.ask.unknownFit", { name: about!.title, version: about!.version }));
    }
    // (what goes in with the mod is the list's to say; what changes in a place that has it, or leaves it, is not)
    const titles = (list: api.OptionalFile[]) => list.map((f) => f.title).join(", ");
    if (v.row === "same" && filesThatCome(v).length) extras.push(`${s("install.also")} ${titles(filesThatCome(v))}`);
    if (filesThatGo(v).length) extras.push(s("install.optional.goes", { names: titles(filesThatGo(v)) }));
    if (ids && replaces(v) && files.length) extras.push(s("install.optional.stay"));
    if ((v.leaves?.length ?? 0) > 0) extras.push(s(isServer ? "install.leavesServer" : "install.leaves", { names: v.leaves!.join(", ") }));
    if (isServer && (v.players?.length ?? 0) > 0) extras.push(s("install.players", { names: v.players!.join(", ") }));
    if (v.serverBound) extras.push(t("modInstall.ask.serverProfile"));
    if (v.keepsNone) extras.push(t("modInstall.ask.keepsNone"));
    return [main, ...extras].filter(Boolean).join(" · ");
  };

  // Multi-place aggregates (computed once views are available)
  const multiLoaded = useMemo(() => {
    if (!multi || token === null) return { loading: false, installable: [] as { place: LabeledPlace; view: View }[], retryable: false };
    let isLoading = false;
    let retryable = false;
    const installable: { place: LabeledPlace; view: View }[] = [];
    for (const p of orderedPicked) {
      const v = views[p.key]?.token === token ? views[p.key].view : null;
      const err = viewErrors[p.key]?.token === token ? viewErrors[p.key].text : null;
      if (!v && !err) { isLoading = true; continue; }
      if (err || v?.stopped?.again || v?.unknownFiles) retryable = true;
      if (v && classifyView(v) === "install") installable.push({ place: p, view: v });
    }
    return { loading: isLoading, installable, retryable };
  }, [multi, token, orderedPicked, views, viewErrors]);

  // while it installs they stay where they are, off: a second click there must not land on another button
  const button = (id: string, label: string, run: () => void, opts: { primary?: boolean; held?: boolean; disabled?: boolean } = {}) =>
    opts.held && deck
      ? <HoldButton key={id} id={`mi-${id}`} disabled={!!working || behind || opts.disabled} onConfirm={run}>{label}</HoldButton>
      : <Button key={id} variant={opts.primary ? "primary" : undefined} data-testid={`mi-${id}`} disabled={!!working || behind || opts.disabled || (!deck && !ready)}
          onClick={() => { if (deck || meant()) run(); }}>{label}</Button>;
  const kilnFirst = (from: "game" | "launcher") =>
    button("kiln", s("install.updateKiln"), from === "game" ? getKiln : () => void updateLauncher(), { primary: true });
  const retry = () => button("retry", t("modInstall.tryAgain"), () => { setChanged(false); void load(); }, { primary: true });
  const newest = () => button("newest", s("install.newest"), () => useInstallStore.getState().open(newestOf(link)));
  /** The "same" row's button. (From another place, byte for byte the same: the press links it, and its optional files are
   *  for after that.) */
  const sameAction = () => {
    if (view?.from) return [button("go", s("install.replace"), () => void install(true), { primary: true, held: true })];
    // (opened for its optional files: they are what is asked for again)
    if (view?.unknownFiles) return [retry()];
    if (!edits) return [button("show", s("install.show"), showIt, { primary: true })];
    const asks = view.newOwner || view.withdrawn;
    return [button("go", t("common.save"), () => void install(asks), { primary: true, held: asks })];
  };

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
    if (summary) return [];
    // Zero places picked: button off, hint says to pick at least one place
    if (!fixed && picked.length === 0) {
      return mine.length + hosted.length > 0
        ? [<Button key="go" variant="primary" data-testid="mi-go" disabled>{s("install.install")}</Button>]
        : [];
    }
    // Multi-place mode
    if (multi) {
      const { loading: anyLoading, installable, retryable } = multiLoaded;
      if (anyLoading) {
        return [<Button key="go" variant="primary" data-testid="mi-go" disabled>{s("install.install")}</Button>];
      }
      if (!installable.length) return retryable ? [retry()] : [];
      const anyWithdrawn = installable.some((x) => x.view.withdrawn);
      const anyNewOwner = installable.some((x) => x.view.newOwner);
      if (anyWithdrawn) {
        return [
          ...(about!.other ? [newest()] : []),
          button("anyway", s("install.multi.anywayIn", { count: installable.length }), () => void installMulti(true), { held: true }),
        ];
      }
      return [
        button("go", s("install.multi.installIn", { count: installable.length }), () => void installMulti(anyNewOwner), { primary: true, held: anyNewOwner }),
      ];
    }
    // Single-place mode: exact same buttons as today
    if (singleFailure?.yes) return [button("anyway", s("install.anyway"), () => void install(true), { held: true }), retry()];
    if (singleFailure?.kiln?.from && !onServer) return [kilnFirst(singleFailure.kiln.from)];
    if (singleFailure || view?.stopped?.again) return [retry()];
    if (!view || view.stopped || view.gameOnly) return [];
    const asks = view.newOwner;
    const go = (label: string, confirmed: boolean) => button("go", label, () => void install(confirmed), { primary: true, held: confirmed });
    switch (view.row) {
      case "same": return sameAction();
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
  const goes = multi
    ? !multiLoaded.loading && multiLoaded.installable.length > 0
    : !!view && !view.stopped && !view.gameOnly && (!["same", "pack", "no-kiln", "needs-kiln", "older-kiln"].includes(view.row) || replaces(view));

  // Deduplicated mod-level parts and dependencies shown once in multi-place mode
  const multiOnce = useMemo(() => {
    if (!multi) return { withdrawn: false, newOwner: false, parts: [] as View["parts"], also: [] as View["also"] };
    const ins = multiLoaded.installable;
    const withdrawn = ins.some((x) => x.view.withdrawn);
    const newOwner = ins.some((x) => x.view.newOwner);
    const parts = ins.find((x) => x.view.parts.length > 0)?.view.parts ?? [];
    const seen = new Set<string>();
    const also: View["also"] = [];
    for (const x of ins) {
      for (const a of x.view.also) {
        const k = `${a.name}|${a.version}|${a.have ?? ""}|${a.neededBy}|${Boolean(a.part)}`;
        if (!seen.has(k)) { seen.add(k); also.push(a); }
      }
    }
    return { withdrawn, newOwner, parts, also };
  }, [multi, multiLoaded.installable]);

  const toggle = (to: Target) => {
    if (working || summary) return;
    initialized.current = true;
    setChanged(false);
    setFailure(null);
    setPicked((prev) => (prev.some((x) => sameTarget(x, to)) ? prev.filter((x) => !sameTarget(x, to)) : [...prev, to]));
  };

  // the site's own texts stand together in a box, the launcher's words outside it: a mod cannot be called what Kiln says
  const name = about?.title ?? (look?.state === "pulled" ? look.title : null);
  const choice = (p: LabeledPlace) => {
    const on = picked.some((x) => sameTarget(x, p.t));
    return (
      <button key={p.key} type="button" aria-pressed={on} dir="auto" disabled={!!working}
        className={"k-mi-target" + (on ? " on" : "")} data-testid={`mi-into-${p.t.kind}-${p.t.id}`} onClick={() => toggle(p.t)}>
        {on && <Check className="k-mi-target-check" size={14} aria-hidden />}
        <span className="k-mi-target-name">{p.name}</span>
        {p.hint && <span className="k-mi-target-hint">· {p.hint}</span>}
      </button>
    );
  };

  const summaryFailed = summary?.filter((o) => !o.canceled && (o.state === "failed" || o.state === "changed")) ?? [];
  const summaryDone = summary?.filter((o) => o.state === "done" || o.state === "waiting") ?? [];
  const summaryAlready = summary?.filter((o) => o.state === "already") ?? [];
  const summaryAsks = summary?.filter((o) => o.state === "asks") ?? [];
  const summarySkipped = summary?.filter((o) => o.canceled || o.state === "skipped") ?? [];

  // (the Deck's hint for B says the same word)
  const leaves = working === "install" ? t("modInstall.window.background")
    : summary ? t("common.done")
    : view || multi || working ? t("common.cancel")
    : t("common.close");

  const footer = summary ? (
    <Button variant={working ? "ghost" : "primary"} data-testid="mi-close" data-deck-autofocus={summaryFailed.length ? undefined : ""} onClick={() => { if (closes(true)) leave(); }}>{leaves}</Button>
  ) : (
    <>
      <Button variant="ghost" data-testid="mi-close" onClick={() => { if (closes(true)) leave(); }}>{leaves}</Button>
      {actions()}
    </>
  );

  /** Under a place of the summary that did not go in: once more, with how far it is while it runs. */
  const onceMore = (o: PlaceOutcome, first: boolean) => {
    const mine = summaryBusy === o.place.key;
    const at = `${o.place.t.kind}-${o.place.t.id}`;
    return (
      <>
        <div className="k-mi-actions">
          {o.yes && (deck
            ? <HoldButton id={`mi-anyway-${at}`} disabled={summaryBusy !== null} onConfirm={() => void retryPlace(o, true)}>{s("install.anyway")}</HoldButton>
            : <Button size="s" data-testid={`mi-anyway-${at}`} disabled={summaryBusy !== null} onClick={() => void retryPlace(o, true)}>{s("install.anyway")}</Button>)}
          <Button size="s" data-testid={`mi-retry-${at}`} data-deck-autofocus={first ? "" : undefined} loading={mine}
            disabled={summaryBusy !== null && !mine} onClick={() => void retryPlace(o)}>
            {t("modInstall.tryAgain")}
          </Button>
        </div>
        {mine && <InstallActivity taskId={activeTaskId} placeName={o.place.label} />}
      </>
    );
  };

  const activePlaceLabel = activePlace ? (placeMap.get(activePlace)?.label ?? activePlace) : null;
  const singlePlaceLabel = !multi && target ? (fixed?.name ?? placeMap.get(placeKey(target))?.label ?? null) : null;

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
            {summary ? (
              <div className="k-mi-summary" data-testid="mi-summary">
                {summaryDone.length > 0 && (
                  <section data-testid="mi-summary-done">
                    <h3 className="k-mi-head ok">{s("install.multi.done", { count: summaryDone.length })}</h3>
                    <ul className="k-mi-list">
                      {summaryDone.map((o) => {
                        const last = (o.done ?? []).filter((x) => x.history > 0);
                        const staged = o.live === "staged";
                        const canUndo = !o.undone && !!o.at && !o.keepsNone && last.length > 0;
                        return (
                          <li key={o.place.key} className="k-mi-item row" data-testid={`mi-result-${o.place.t.kind}-${o.place.t.id}`}>
                            <div>
                              <p><strong><bdi>{o.place.label}</bdi></strong></p>
                              <p className="k-hint">
                                {o.undone ? s("install.multi.undone")
                                  : o.linked ? s("install.linked", { name: about.title })
                                  : o.state === "waiting" ? t("modInstall.waiting")
                                  : staged ? s("install.serverStaged")
                                  : o.shownView?.row === "same" ? s("install.optional.done", { name: about.title })
                                  : s("install.multi.installed")}
                              </p>
                              {!o.undone && notesIn(o) && <p className="k-mi-note" dir="auto">{notesIn(o)}</p>}
                            </div>
                            {o.state === "done" && canUndo && last.length === 1 && (
                              <Button size="s" data-testid={`mi-undo-${o.place.t.kind}-${o.place.t.id}`}
                                loading={summaryBusy === `undo:${o.place.key}`} disabled={summaryBusy !== null}
                                onClick={() => void (async () => {
                                  setSummaryBusy(`undo:${o.place.key}`);
                                  try {
                                    const ok = staged ? await takeBack(qc, o.at!, last[0].history) : await goBack(qc, o.at!, last[0].history);
                                    if (ok) setSummary((prev) => prev ? prev.map((x) => (x.place.key === o.place.key ? { ...x, undone: true } : x)) : prev);
                                  } finally { setSummaryBusy(null); }
                                })()}>
                                {staged ? t("modInstall.server.takeBack") : t("common.undo")}
                              </Button>
                            )}
                            {o.state === "done" && canUndo && last.length > 1 && (
                              <Button size="s" disabled={summaryBusy !== null} onClick={() => openWindow({ kind: "history", at: o.at! })}>
                                {t("modInstall.history.open")}
                              </Button>
                            )}
                            {o.state === "waiting" && !o.undone && o.waiting?.[0] && (
                              <Button size="s" loading={summaryBusy === `cancel:${o.place.key}`} disabled={summaryBusy !== null}
                                onClick={() => void (async () => {
                                  setSummaryBusy(`cancel:${o.place.key}`);
                                  try {
                                    await cancelWaiting(qc, o.waiting![0].profile, o.waiting![0].group);
                                    setSummary((prev) => prev ? prev.map((x) => (x.place.key === o.place.key ? { ...x, undone: true } : x)) : prev);
                                  } finally { setSummaryBusy(null); }
                                })()}>
                                {t("common.cancel")}
                              </Button>
                            )}
                          </li>
                        );
                      })}
                    </ul>
                  </section>
                )}
                {summaryAlready.length > 0 && (
                  <section data-testid="mi-summary-already">
                    <h3 className="k-mi-head">{s("install.multi.alreadyHead")}</h3>
                    <ul className="k-mi-list">
                      {summaryAlready.map((o) => (
                        <li key={o.place.key} className="k-mi-item" data-testid={`mi-result-${o.place.t.kind}-${o.place.t.id}`}>
                          <p><strong><bdi>{o.place.label}</bdi></strong></p>
                          <p className="k-hint">{s("install.row.same")}</p>
                        </li>
                      ))}
                    </ul>
                  </section>
                )}
                {summaryAsks.length > 0 && (
                  <section data-testid="mi-summary-asks">
                    <h3 className="k-mi-head">{s("install.multi.asksHead")}</h3>
                    <ul className="k-mi-list">
                      {summaryAsks.map((o) => (
                        <li key={o.place.key} className="k-mi-item row" data-testid={`mi-result-${o.place.t.kind}-${o.place.t.id}`}>
                          <div>
                            <p><strong><bdi>{o.place.label}</bdi></strong></p>
                            <p className="k-hint">{s("install.multi.serverAsks")}</p>
                          </div>
                          <Button size="s" data-testid={`mi-look-${o.place.t.kind}-${o.place.t.id}`} disabled={summaryBusy !== null}
                            onClick={() => openDeferred(o, summaryAsks)}>
                            {s("browse.done.look")}
                          </Button>
                        </li>
                      ))}
                    </ul>
                  </section>
                )}
                {summaryFailed.length > 0 && (
                  <section data-testid="mi-summary-failed">
                    <h3 className="k-mi-head bad">{s("install.multi.failedHead", { count: summaryFailed.length })}</h3>
                    <ul className="k-mi-list">
                      {summaryFailed.map((o, idx) => (
                        <li key={o.place.key} className="k-mi-item" data-testid={`mi-result-${o.place.t.kind}-${o.place.t.id}`}>
                          <p><strong><bdi>{o.place.label}</bdi></strong></p>
                          {o.reason && <p className="k-mi-bad" dir="auto">{o.reason}</p>}
                          {o.state === "changed" ? (
                            <div className="k-mi-actions">
                              <Button size="s" data-testid={`mi-look-again-${o.place.t.kind}-${o.place.t.id}`}
                                data-deck-autofocus={idx === 0 ? "" : undefined} disabled={summaryBusy !== null}
                                onClick={() => lookAgainPlace(o)}>
                                {s("install.multi.lookAgain")}
                              </Button>
                            </div>
                          ) : onceMore(o, idx === 0)}
                        </li>
                      ))}
                    </ul>
                  </section>
                )}
                {summarySkipped.length > 0 && (
                  <section data-testid="mi-summary-skipped">
                    <h3 className="k-mi-head">{s("install.multi.skippedHead")}</h3>
                    <ul className="k-mi-list">
                      {summarySkipped.map((o) => (
                        <li key={o.place.key} className="k-mi-item" data-testid={`mi-result-${o.place.t.kind}-${o.place.t.id}`}>
                          <p><strong><bdi>{o.place.label}</bdi></strong></p>
                          {o.reason && <p className="k-hint" dir="auto">{o.reason}</p>}
                          {o.canceled && onceMore(o, false)}
                        </li>
                      ))}
                    </ul>
                  </section>
                )}
              </div>
            ) : (
              <>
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
                    <div className="k-mi-targets" role="group" aria-labelledby="mi-into">
                      {mine.map(choice)}
                      {hosted.length > 0 && <p className="k-mi-servers k-hint">{s("install.servers")}</p>}
                      {hosted.map(choice)}
                    </div>
                  </section>
                )}
                {!fixed && paneled.length > 0 && <p className="k-hint" data-testid="mi-away">{s("install.otherServers", { names: paneled.map((x) => x.name).join(", ") })}</p>}
                {!fixed && profiles && !mine.length && !hosted.length && <p className="k-mi-note warn">{s("install.row.noKiln")}</p>}
                {(files.length > 0 || byHand) && (
                  <OptionalFiles files={files} on={ticks} differ={differ} busy={!!working || multiLoaded.loading} onPress={press}
                    onPage={byHand ? () => openPage(about.page) : undefined} />
                )}
                {answers.some((v) => v.unknownFiles && !v.stopped) && <p className="k-hint" data-testid="mi-files-unknown">{s("install.optional.unknown")}</p>}
                <div className="k-mi-row" aria-live="polite">
                  {!fixed && initialized.current && picked.length === 0 && mine.length + hosted.length > 0 && (
                    <p className="k-hint" data-testid="mi-pick-one">{s("install.pickOne")}</p>
                  )}
                  {multi ? (
                    <>
                      <ul className="k-mi-places" data-testid="mi-places">
                        {orderedPicked.map((p) => {
                          const v = views[p.key]?.token === token ? views[p.key].view : null;
                          const err = viewErrors[p.key]?.token === token ? viewErrors[p.key].text : null;
                          const live = liveStatus[p.key];
                          const state = !v && !err ? "loading" : err ? "error" : classifyView(v!);
                          return (
                            <li key={p.key} className="k-mi-place" data-testid={`mi-place-${p.t.kind}-${p.t.id}`} data-state={state} data-row={v?.row}>
                              <div className="k-mi-place-head">
                                {(live === "working" || late(p.key)) && <Spinner />}
                                {(live === "done" || live === "waiting") && <Check className="k-mi-place-ok" size={14} aria-hidden />}
                                {(live === "failed" || live === "changed") && <X className="k-mi-place-bad" size={14} aria-hidden />}
                                <strong><bdi>{p.label}</bdi></strong>
                              </div>
                              {!v && !err && <p className="k-hint">{t("modInstall.window.planning")}</p>}
                              {err && <p className="k-mi-bad" dir="auto">{err}</p>}
                              {v && <p className={state === "skip" ? "k-mi-note warn" : "k-hint"} dir="auto">{shortLineOf(v, p.t.kind === "server")}</p>}
                            </li>
                          );
                        })}
                      </ul>
                      {multiOnce.withdrawn && <p className="k-mi-note warn">{s("install.withdrawn")}</p>}
                      {multiOnce.newOwner && <p className="k-mi-note warn">{s("install.newOwner")}</p>}
                      {multiOnce.parts.length > 0 && (
                        <section data-testid="mi-parts">
                          <p>{s("install.brings", { count: multiOnce.parts.length })}</p>
                          <ul className="k-mi-facts">
                            {multiOnce.parts.map((p, i) => (
                              <li key={i}><span dir="auto">{p.name}</span> {p.version} · {s(`install.side.${p.side}`)}</li>
                            ))}
                          </ul>
                        </section>
                      )}
                      {multiOnce.also.length > 0 && (
                        <section data-testid="mi-also">
                          {([["install.updates", multiOnce.also.filter((a) => a.have)], ["install.also", multiOnce.also.filter((a) => !a.have)]] as const).map(([head, list]) => list.length > 0 && (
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
                    </>
                  ) : (
                    <>
                      {target && !view && !singleFailure && <p className="k-mi-wait" role="status"><Spinner /> {t("modInstall.window.planning")}</p>}
                      {view && !singleFailure && (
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
                      {singleFailure && <p className="k-mi-bad" role="alert" dir="auto">{singleFailure.text}</p>}
                    </>
                  )}
                  {older && goes && !singleFailure && (
                    <div className="k-mi-stay" data-testid="mi-stay">
                      <Toggle checked={stay} disabled={!!working} onChange={setStay} label={s("browse.older.stay")} hint={stay ? s("browse.older.stayOn") : s("browse.older.stayOff", { newest: older.newest })} />
                    </div>
                  )}
                </div>
                {working === "kiln" && (
                  <p className="k-mi-wait" role="status">
                    <Spinner /> {t("modInstall.updating")}
                  </p>
                )}
                {working === "install" && (
                  <InstallActivity taskId={activeTaskId} placeName={activePlaceLabel ?? singlePlaceLabel} />
                )}
              </>
            )}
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
