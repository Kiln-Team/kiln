// The window of a mod's link in the browser mock (../mock.ts registers it). A test seeds `window.__kilnInstallSeed.links`:
// `start` are the links that wait when the launcher opens, `cases` what each link answers; `__kilnInstallMock.link(l)`
// is one that arrives later. A link without a case is a new mod.
import type { LibraryRef, ModKind, Profile } from "../../api/commands";
import type { HistoryEntry, Ready } from "../api";
import { BYTES_EVENT } from "./browse/api";
import { above, linkCase, overReal } from "./browse/mock";
import type { About, OptionalFile, View } from "./install";

/** An optional file of the version: its mods have the version's number. `also`: what it needs from elsewhere. */
export interface FileCase extends Partial<Omit<OptionalFile, "have" | "ticked">> { id: string; title: string; mods: string[]; also?: View["also"] }

export interface MockTransfer {
  /** Total bytes of the download (defaults to view.downloadBytes / about.size). */
  bytes?: number;
  /** Bytes already on disk before resuming ("Continues at ..."). */
  resumed?: number;
  /** Number of download progress chunks to emit (default 5). */
  chunks?: number;
  /** Milliseconds between emitted chunks (default 250). */
  chunkMs?: number;
  /** Pause sending bytes after this 1-based chunk index to exercise the 10 s silence message. */
  stallAfterChunk?: number;
  /** How long the silence lasts (ms). */
  stallMs?: number;
  /** Optional durations for other stages (ms). */
  waitingMs?: number;
  checkMs?: number;
  unpackMs?: number;
  placeMs?: number;
  /** Optional multi-mod sequence ("1 of 2", "2 of 2"). */
  items?: { name: string; bytes: number }[];
}

export interface LinkCase {
  /** Over the found mod; with `state`, the whole answer of the look instead. */
  look?: Record<string, unknown>;
  /** Over the row of a new mod, for every target; `views` by `kind/id` of the target. */
  view?: Partial<View>;
  views?: Record<string, Partial<View>>;
  /** Its optional files that Kiln installs (`view.byHand`: there are others). With them the row is the one of what the
   *  profile has, and the mods of a file are there or not as in the profile. */
  files?: FileCase[];
  /** What the install adds. */
  mod?: { kind: ModKind; id: string; version: string };
  /** Extra needed mods installed alongside the main mod (`view.also` without `have` names them). */
  alsoAdds?: { kind: ModKind; id: string; version: string }[];
  /** The mods of the profile it updates with it (`view.also` with `have` says them). */
  updates?: { kind: ModKind; id: string; version: string }[];
  /** The mod's picture, instead of one that works. */
  picture?: string;
  /** The install ends this way instead. `changed`: the window's answer is out of date, and `then` is what the site says
   *  from now on. `authors`: other authors, unless the player said yes. `needs-kiln`: the downloaded file asks for a newer
   *  Kiln, which `kiln` has. */
  result?: "waiting" | "failed" | "changed" | "authors" | "needs-kiln";
  /** Per-target result override, keyed by `kind/id`. */
  results?: Record<string, "waiting" | "failed" | "changed" | "authors" | "needs-kiln">;
  /** Per-target view patch applied after the first target succeeds (simulates a place changing mid-run). */
  changeAfter?: Record<string, Partial<View>>;
  kiln?: "game" | "launcher" | null;
  then?: LinkCase;
  lookMs?: number;
  installMs?: number;
  /** No network: the first so many asks of that step fail. */
  fail?: { view?: number; start?: number };
  /** Per-target failure count (`kind/id` -> `{ view?, start? }`), useful for testing Try again on one place. */
  failByTarget?: Record<string, { view?: number; start?: number }>;
  /** How long `mod_install_view` takes: per target, keyed by `kind/id`, or the first looks one after the other. */
  viewMs?: Record<string, number> | number[];
  /** Scripted transfer timeline for testing live progress (step, amount, speed, resume, stall, multi-mod). */
  transfer?: MockTransfer;
}
export interface LinkSeed { start?: string[]; cases?: Record<string, LinkCase> }

export interface LinkMockDeps {
  startTask: (kind: string, title: string, steps: readonly string[], finish: () => unknown, stepMs?: number) => string;
  addDownload: (kind: ModKind, id: string, version: string) => string;
  profile: (id: string) => Profile;
  save: (profile: Profile) => void;
  stay: (key: string) => void;
  /** Writes the install down, so Undo works. -> its number. */
  record: (profile: string, added: LibraryRef[], name: string, changes?: HistoryEntry["changes"], removed?: Gone[]) => number;
  /** Onto a server the update's way (../mockServer.ts). */
  serverInstall: (server: string, mods: { kind: ModKind; id: string; name: string; to: LibraryRef }[], leaving: Gone[]) => unknown;
  /** The version a server has of a mod. */
  serverHas: (server: string, key: string) => LibraryRef | null;
}
/** A mod of an optional file that is taken away. */
type Gone = NonNullable<Ready["leaving"]>[number];
type At = { kind: string; id: string };
const partsOf = (key: string): [ModKind, string] => [key.slice(0, key.indexOf("/")) as ModKind, key.slice(key.indexOf("/") + 1)];

const PIXEL = "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhWpMIQAAAABJRU5ErkJggg==";

/** Matches Rust's `install::as_shown` / `server::as_shown_on`: everything except `running` and `downloadBytes` must match. */
function sameAsShown(said: View, now: View): boolean {
  const strip = (v: View) => ({ ...v, running: false, downloadBytes: 0 });
  return JSON.stringify(strip(said)) === JSON.stringify(strip(now));
}

export function linkMock(seed: LinkSeed = {}, emit: (name: string, payload: unknown) => void, deps: LinkMockDeps) {
  let pending = [...(seed.start ?? [])];
  /** `viewed`: the last answer for each place, and the ticks it was given for: the button installs those. */
  interface Looked { link: string; case: LinkCase; about: About; viewed: Map<string, { view: View; ticks: string[] | null }>; afterFirst: boolean }
  const looked = new Map<number, Looked>();
  let tokens = 0;
  const of = (token: unknown) => looked.get(token as number) ?? (() => { throw { code: "not_found", message: "That window's answer is gone. Click the link again." }; })();
  const moved = new Set<string>();
  const caseOf = (link: string): LinkCase => { const c = seed.cases?.[link] ?? linkCase(link) ?? {}; return moved.has(link) ? c.then ?? {} : c; };
  const lost = new Map<string, number>();
  /** Mods (and needed mods) already downloaded into the Library in this session (`kind/id@version`). */
  const inLibrary = new Set<string>();
  /** Count of actual downloads (not served from the Library), per mod key, for test assertions. */
  const downloadCounts: Record<string, number> = {};
  const modKey = (m: { kind: ModKind; id: string; version: string }) => `${m.kind}/${m.id}@${m.version}`;

  const offline = (link: string, step: "view" | "start", targetKey?: string) => {
    const c = caseOf(link);
    if (targetKey && c.failByTarget?.[targetKey]?.[step]) {
      const k = `${step} ${link} ${targetKey}`;
      const n = lost.get(k) ?? 0;
      if (n < (c.failByTarget[targetKey][step] ?? 0)) {
        lost.set(k, n + 1);
        throw { code: "network", message: "kiln.nexus can't be reached." };
      }
    }
    const n = lost.get(`${step} ${link}`) ?? 0;
    if (n >= (c.fail?.[step] ?? 0)) return;
    lost.set(`${step} ${link}`, n + 1);
    throw { code: "network", message: "kiln.nexus can't be reached." };
  };

  const arrive = (link: string) => {
    pending.push(link);
    emit("kiln://mod-install", { count: pending.length });
  };

  const modOf = (c: LinkCase, about: About) => c.mod ?? { kind: "kiln" as const, id: "night-lamp", version: about.version };

  const viewOf = (c: LinkCase, about: About, target: At, afterFirst: boolean): View => {
    const key = `${target.kind}/${target.id}`;
    const base: View = {
      row: "new", also: [], parts: [], leaves: [], stopped: null, newOwner: false, withdrawn: false, downloadBytes: 1_200_000, unknownFit: false, running: false,
      ...(target.kind === "server" ? { gameOnly: false, players: [] } : { serverBound: false, keepsNone: false }),
      ...c.view, ...c.views?.[key], ...(afterFirst ? c.changeAfter?.[key] : undefined),
    };
    const m = modOf(c, about);
    const allInLib = inLibrary.has(modKey(m)) && (c.alsoAdds ?? []).every((a) => inLibrary.has(modKey(a)));
    if (base.row === "new" && inLibrary.has(modKey(m))) {
      return { ...base, row: "in-library", downloadBytes: allInLib ? 0 : base.downloadBytes };
    }
    return allInLib ? { ...base, downloadBytes: 0 } : base;
  };
  /** What `target` has of a mod. */
  const there = (target: At, key: string): LibraryRef | null => {
    if (target.kind === "server") return deps.serverHas(target.id, key);
    const [kind, id] = partsOf(key);
    const has = deps.profile(target.id).mods[kind]?.find((m) => m.id === id);
    return has ? { kind, id, version: has.version, hash: has.hash } : null;
  };
  /** A mod of Browse's list, or one with optional files, over what the profile has of it. */
  const over = (link: string, c: LinkCase, about: About, target: At, v: View): View => {
    if (c.files && seed.cases?.[link]) {
      const m = modOf(c, about);
      const has = there(target, `${m.kind}/${m.id}`)?.version;
      return !has || !["new", "in-library"].includes(v.row) ? v : { ...v, have: has, row: has === m.version ? "same" : "older" };
    }
    const has = !seed.cases?.[link] && c.mod && target.kind === "profile" ? deps.profile(target.id).mods[c.mod.kind]?.find((x) => x.id === c.mod!.id)?.version : undefined;
    return !has || v.row !== "new" ? v : { ...v, have: has, row: has === c.mod!.version ? "same" : above(has, c.mod!.version) ? "newer" : "older" };
  };
  /** The files that are there, and those that are after the button. */
  const picked = (c: LinkCase, about: About, target: At, ticks: string[] | null) => {
    const have = (c.files ?? []).filter((f) => f.mods.every((m) => there(target, m)?.version === modOf(c, about).version));
    const on = ticks ? (c.files ?? []).filter((f) => ticks.includes(f.id)) : have;
    return { have, on, comes: on.filter((f) => !have.includes(f)), goes: have.filter((f) => !on.includes(f)) };
  };
  const withFiles = (c: LinkCase, about: About, target: At, ticks: string[] | null, v: View): View => {
    if (!c.files) return v;
    const { have, on, comes, goes } = picked(c, about, target, ticks);
    const same = v.row === "same";
    const load = comes.filter((f) => !f.mods.every((m) => inLibrary.has(`${m}@${modOf(c, about).version}`)));
    return {
      ...v, nothing: same && !comes.length && !goes.length, also: same ? comes.flatMap((f) => f.also ?? []) : [...v.also, ...comes.flatMap((f) => f.also ?? [])],
      downloadBytes: (same ? 0 : v.downloadBytes) + load.reduce((n, f) => n + (f.size ?? 240_000), 0),
      optional: c.files.map(({ also: _, ...f }) => ({ about: null, size: 240_000, needs: [], instead: [], cannot: null, ...f, have: have.some((x) => x.id === f.id), ticked: on.some((x) => x.id === f.id) })),
    };
  };
  /** What the window is told of `target` now. */
  const answerOf = (l: Looked, target: At, ticks: string[] | null): View =>
    withFiles(l.case, l.about, target, ticks, over(l.link, l.case, l.about, target, viewOf(l.case, l.about, target, l.afterFirst)));

  const fetchIntoLibrary = (m: { kind: ModKind; id: string; version: string }): LibraryRef => {
    const k = modKey(m);
    if (!inLibrary.has(k)) {
      inLibrary.add(k);
      downloadCounts[k] = (downloadCounts[k] ?? 0) + 1;
    }
    return { ...m, hash: deps.addDownload(m.kind, m.id, m.version) };
  };

  const handlers: Record<string, (a: Record<string, unknown>) => unknown> = {
    mod_install_links: () => { const got = pending; pending = []; return got; },
    mod_install_look: (a) => {
      const link = a.link as string;
      const c = caseOf(link);
      const answer = () => {
        if (c.look?.state) return c.look;
        const token = ++tokens;
        const about: About = {
          token, mods: [c.mod ? c.mod.kind + "/" + c.mod.id : "kiln/night-lamp"], title: "Night Lamp", maker: "Ember", summary: "A lamp that stays on at night.", version: "1.0.0", beta: false, size: 1_200_000, adult: false,
          page: "https://kiln.nexus/mods/night-lamp", picture: true, facts: [], checks: { ok: true, complete: true, noCode: false }, changes: null,
          withdrawn: false, other: false, ...(c.look as Partial<About>),
        };
        looked.set(token, { link, case: c, about, viewed: new Map(), afterFirst: false });
        return { state: "found", ...about };
      };
      return c.lookMs ? new Promise((done) => setTimeout(() => done(answer()), c.lookMs)) : answer();
    },
    mod_install_picture: (a) => of(a.token).case.picture ?? PIXEL,
    mod_install_view: (a) => {
      const l = of(a.token);
      const target = a.target as { kind: string; id: string };
      const key = `${target.kind}/${target.id}`;
      offline(l.link, "view", key);
      const ticks = (a.optional as string[] | null | undefined) ?? null;
      const compute = () => {
        const view = answerOf(l, target, ticks);
        l.viewed.set(key, { view, ticks });
        return view;
      };
      const ms = Array.isArray(l.case.viewMs) ? l.case.viewMs.shift() : l.case.viewMs?.[key];
      return ms ? new Promise((done) => setTimeout(() => done(compute()), ms)) : compute();
    },
    mod_install_start: (a) => {
      const entry = of(a.token);
      const { link, case: c, about } = entry;
      const target = a.target as { kind: "profile" | "server"; id: string };
      const key = `${target.kind}/${target.id}`;
      offline(link, "start", key);
      const mod = modOf(c, about);
      const res = c.results?.[key] ?? c.result;
      const failed = (error: Record<string, unknown>) =>
        ({ outcomes: [{ state: "failed", group: `${mod.kind}/${mod.id}`, names: [about.title], mods: [`${mod.kind}/${mod.id}`], error }], asks: [] });
      const said = entry.viewed.get(key);
      const ticks = said?.ticks ?? null;
      const previewNow = answerOf(entry, target, ticks);
      const files = picked(c, about, target, ticks);
      /** The main mod is there: only its optional files change. */
      const main = !(c.files && previewNow.row === "same");
      const nameOf = (f: FileCase, mod: string) => (f.mods.length === 1 ? f.title : partsOf(mod)[1]);
      const tr = c.transfer;
      const isLink = previewNow.row === "same" && !!previewNow.from;
      const isLibraryOnly = !isLink && !tr?.bytes && !tr?.items?.length && (previewNow.row === "in-library" || previewNow.downloadBytes === 0);
      const taskKind = isLink ? "mod_install_link" : target.kind === "server" && !previewNow.update ? "mod_install_fetch" : "mod_install";

      // Compute timeline of `kiln://mod-browse-bytes` emissions and total duration so `startTask` finishes right after.
      const timeline: { at: number; payload: Record<string, unknown> }[] = [];
      let totalMs = c.installMs ?? 120;
      if (isLink) {
        const placeMs = tr?.placeMs ?? (c.installMs ?? 120);
        timeline.push({ at: 0, payload: { done: 0, total: 0, stage: "link" } });
        totalMs = Math.max(80, placeMs);
      } else if (isLibraryOnly) {
        const placeMs = tr?.placeMs ?? (c.installMs ?? 120);
        timeline.push({ at: 0, payload: { done: 0, total: 0, stage: "switch" } });
        totalMs = Math.max(80, placeMs);
      } else if (tr) {
        let cursor = 0;
        if (tr.waitingMs) {
          timeline.push({ at: cursor, payload: { done: 0, total: 0, stage: "waiting" } });
          cursor += tr.waitingMs;
        }
        const own = [...(main ? [{ name: about.title, bytes: about.size }] : []), ...files.comes.map((f) => ({ name: f.title, bytes: f.size ?? 240_000 }))];
        const items = tr.items?.length ? tr.items : files.comes.length ? own : [{ name: about.title, bytes: tr.bytes ?? (previewNow.downloadBytes || about.size || 1_200_000) }];
        const multiItems = items.length > 1;
        for (let idx = 0; idx < items.length; idx++) {
          const item = items[idx];
          const resumed = idx === 0 ? (tr.resumed ?? 0) : 0;
          const itemMeta = multiItems ? { item: idx + 1, items: items.length, itemName: item.name } : {};
          if (tr.checkMs || resumed > 0) {
            timeline.push({ at: cursor, payload: { done: resumed, total: item.bytes, stage: "check", ...itemMeta } });
            cursor += tr.checkMs ?? 200;
          }
          const chunks = Math.max(1, tr.chunks ?? 5);
          const chunkMs = tr.chunkMs ?? 250;
          const rem = Math.max(0, item.bytes - resumed);
          timeline.push({ at: cursor, payload: { done: resumed, total: item.bytes, ...(resumed > 0 ? { resumed } : {}), stage: "download", ...itemMeta } });
          for (let k = 1; k <= chunks; k++) {
            cursor += chunkMs;
            const done = k === chunks ? item.bytes : resumed + Math.round((rem * k) / chunks);
            timeline.push({ at: cursor, payload: { done, total: item.bytes, ...(resumed > 0 ? { resumed } : {}), stage: "download", ...itemMeta } });
            if (tr.stallAfterChunk === k && tr.stallMs) {
              cursor += tr.stallMs;
            }
          }
          if (tr.unpackMs) {
            timeline.push({ at: cursor, payload: { done: item.bytes, total: item.bytes, stage: "import", ...itemMeta } });
            cursor += tr.unpackMs;
          }
        }
        if (tr.placeMs) {
          timeline.push({ at: cursor, payload: { done: 0, total: 0, stage: "switch" } });
          cursor += tr.placeMs;
        }
        totalMs = Math.max(100, cursor + 40);
      } else {
        const bytes = previewNow.downloadBytes || about.size || 1_200_000;
        const stepMs = c.installMs ?? 120;
        const chunks = stepMs >= 400 ? 4 : 2;
        const span = Math.max(40, Math.round(stepMs * 0.65));
        timeline.push({ at: 0, payload: { done: 0, total: bytes, stage: "download" } });
        for (let k = 1; k <= chunks; k++) {
          timeline.push({ at: Math.round((span * k) / chunks), payload: { done: Math.round((bytes * k) / chunks), total: bytes, stage: "download" } });
        }
        timeline.push({ at: Math.round(stepMs * 0.78), payload: { done: bytes, total: bytes, stage: "import" } });
        timeline.push({ at: Math.round(stepMs * 0.9), payload: { done: bytes, total: bytes, stage: "switch" } });
        totalMs = stepMs;
      }

      const steps = isLink ? ["Linking to kiln.nexus"] : isLibraryOnly ? ["Putting it in"] : ["Downloading", "Unpacking"];
      const stepMs = Math.max(40, Math.round(totalMs / steps.length));
      let finishedTask = false;
      const timers: ReturnType<typeof setTimeout>[] = [];
      const taskTitle = isLink ? `Linking ${about.title}` : `${taskKind === "mod_install_fetch" ? "Downloading" : "Installing"} ${about.title}`;
      const task = deps.startTask(taskKind, taskTitle, steps, () => {
        finishedTask = true;
        for (const tm of timers) clearTimeout(tm);
        if (res === "changed") {
          moved.add(link);
          throw { code: "conflict", message: "Something changed while this window was open, so nothing was installed.", detail: { reason: "changed" } };
        }
        // Reproduce Rust's `as_shown` / `as_shown_on`: if the view changed since `mod_install_view` (including
        // `new` -> `in-library` after an earlier target downloaded it), reject with `conflict` (`reason: "changed"`).
        const now = answerOf(entry, target, ticks);
        // (a copy that is only linked is linked as it is: it takes no ticks)
        if (now.nothing && !now.from || now.from && now.row === "same" && ticks || said && !sameAsShown(said.view, now)) {
          throw { code: "conflict", message: "Something changed while this window was open, so nothing was installed.", detail: { reason: "changed" } };
        }
        if (now.row === "same" && now.from) {
          if (a.stay) deps.stay(mod.kind + "/" + mod.id);
          entry.afterFirst = true;
          return { linked: true };
        }
        const newerKiln = { code: "unsupported", message: "Night Lamp 1.0.0 needs a newer Kiln (Kiln >=1.1.0). Update Kiln first.", detail: { needsKiln: ">=1.1.0" } };
        const fetchFiles = () => files.comes.flatMap((f) => f.mods.map((key) => { const [kind, id] = partsOf(key); return { ref: fetchIntoLibrary({ kind, id, version: mod.version }), name: nameOf(f, key) }; }));
        const gone = files.goes.flatMap((f) => f.mods.map((key): Gone => { const from = there(target, key)!; return { kind: from.kind, id: from.id, name: nameOf(f, key), from, enabled: true, chosen: true }; }));
        if (target.kind === "server") {
          if (res === "needs-kiln") throw newerKiln;
          if (res === "failed") return failed({ code: "refused", message: "The file doesn't hold what kiln.nexus says. Nothing was installed." });
          const r = main ? [fetchIntoLibrary(mod)] : [];
          const beside = fetchFiles();
          const extras = (c.alsoAdds ?? []).map(fetchIntoLibrary);
          entry.afterFirst = true;
          if (!now.update) return { refs: [...r, ...beside.map((m) => m.ref), ...extras] };
          return deps.serverInstall(target.id, [...r.map((to) => ({ kind: mod.kind, id: mod.id, name: about.title, to })), ...beside.map((m) => ({ kind: m.ref.kind, id: m.ref.id, name: m.name, to: m.ref }))], gone);
        }
        if (res === "failed") return failed({ code: "refused", message: "The file doesn't hold what kiln.nexus says. Nothing was installed." });
        if (res === "needs-kiln") {
          const r = failed(newerKiln);
          return { ...r, outcomes: r.outcomes.map((o) => ({ ...o, api: null, kiln: c.kiln ?? null })) };
        }
        if (res === "authors" && !a.confirmed)
          return failed({ code: "conflict", message: "other authors", detail: { reason: "authors", name: about.title, candidate: ["Ash"], installed: ["Ember"] } });
        const r = main ? [fetchIntoLibrary(mod)] : [];
        const beside = fetchFiles();
        const extras = (c.alsoAdds ?? []).map(fetchIntoLibrary);
        entry.afterFirst = true;
        const p = deps.profile(target.id);
        const ready = { profile: p.id, created: p.created, group: `${mod.kind}/${mod.id}`, notes: [],
          mods: [...r.map((to) => ({ kind: mod.kind, id: mod.id, name: about.title, from: null, to, switchOn: true })),
            ...beside.map((m) => ({ kind: m.ref.kind, id: m.ref.id, name: m.name, from: null, to: m.ref, switchOn: true }))] };
        if (res === "waiting" || now.running) return { outcomes: [{ state: "waiting", ...ready }], asks: [] };
        const next: Profile["mods"] = { ...p.mods };
        const addToList = (refItem: LibraryRef) => {
          const list = next[refItem.kind] ?? [];
          next[refItem.kind] = [...list.filter((m) => m.id !== refItem.id), { id: refItem.id, version: refItem.version, hash: refItem.hash, enabled: true }];
        };
        for (const g of gone) next[g.kind] = (next[g.kind] ?? []).filter((m) => m.id !== g.id);
        const added = [...r, ...beside.map((m) => m.ref), ...extras];
        for (const x of added) addToList(x);
        const changes = (c.updates ?? []).flatMap((u) => {
          const was = next[u.kind]?.find((m) => m.id === u.id);
          if (!was) return [];
          const nowRef = fetchIntoLibrary(u);
          next[u.kind] = next[u.kind]!.map((m) => (m === was ? { ...m, version: nowRef.version, hash: nowRef.hash } : m));
          return [{ kind: u.kind, id: u.id, from: { kind: u.kind, id: u.id, version: was.version, hash: was.hash }, to: nowRef }];
        });
        deps.save({ ...p, mods: next });
        if (a.stay) deps.stay(mod.kind + "/" + mod.id);
        return { outcomes: [{ state: "updated", ...ready, history: deps.record(p.id, added, main ? about.title : "", changes, gone), notActivated: [] }], asks: [] };
      }, stepMs);

      for (const ev of timeline) {
        const fire = () => {
          if (finishedTask) return;
          emit(BYTES_EVENT, { task, project: "", target, ...ev.payload });
        };
        if (ev.at === 0) fire();
        else timers.push(setTimeout(fire, ev.at));
      }
      return task;
    },
    mod_install_added: () => null,
    mod_install_close: (a) => { looked.delete(a.token as number); return null; },
    mod_install_restart: () => null,
  };
  const { mod_install_look, mod_install_picture, mod_install_view, mod_install_start, mod_install_close } = handlers;
  return { handlers: { ...handlers, ...overReal({ mod_install_look, mod_install_picture, mod_install_view, mod_install_start, mod_install_close }) }, arrive, downloads: () => ({ ...downloadCounts }) };
}
