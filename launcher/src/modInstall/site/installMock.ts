// The window of a mod's link in the browser mock (../mock.ts registers it). A test seeds `window.__kilnInstallSeed.links`:
// `start` are the links that wait when the launcher opens, `cases` what each link answers; `__kilnInstallMock.link(l)`
// is one that arrives later. A link without a case is a new mod.
import type { LibraryRef, ModKind, Profile } from "../../api/commands";
import type { HistoryEntry } from "../api";
import { above, linkCase, overReal } from "./browse/mock";
import type { About, View } from "./install";

export interface LinkCase {
  /** Over the found mod; with `state`, the whole answer of the look instead. */
  look?: Record<string, unknown>;
  /** Over the row of a new mod, for every target; `views` by `kind/id` of the target. */
  view?: Partial<View>;
  views?: Record<string, Partial<View>>;
  /** What the install adds. */
  mod?: { kind: ModKind; id: string; version: string };
  /** The mods of the profile it updates with it (`view.also` with `have` says them). */
  updates?: { kind: ModKind; id: string; version: string }[];
  /** The mod's picture, instead of one that works. */
  picture?: string;
  /** The install ends this way instead. `changed`: the window's answer is out of date, and `then` is what the site says
   *  from now on. `authors`: other authors, unless the player said yes. `needs-kiln`: the downloaded file asks for a newer
   *  Kiln, which `kiln` has. */
  result?: "waiting" | "failed" | "changed" | "authors" | "needs-kiln";
  kiln?: "game" | "launcher" | null;
  then?: LinkCase;
  lookMs?: number;
  installMs?: number;
  /** No network: the first so many asks of that step fail. */
  fail?: { view?: number; start?: number };
}
export interface LinkSeed { start?: string[]; cases?: Record<string, LinkCase> }

export interface LinkMockDeps {
  startTask: (kind: string, title: string, steps: readonly string[], finish: () => unknown, stepMs?: number) => string;
  addDownload: (kind: ModKind, id: string, version: string) => string;
  profile: (id: string) => Profile;
  save: (profile: Profile) => void;
  stay: (key: string) => void;
  /** Writes the install down, so Undo works. -> its number. */
  record: (profile: string, added: LibraryRef[], name: string, changes?: HistoryEntry["changes"]) => number;
  /** Onto a server the update's way (../mockServer.ts). */
  serverInstall: (server: string, mod: { kind: ModKind; id: string; name: string; to: LibraryRef }) => unknown;
}

const PIXEL = "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhWpMIQAAAABJRU5ErkJggg==";

export function linkMock(seed: LinkSeed = {}, emit: (name: string, payload: unknown) => void, deps: LinkMockDeps) {
  let pending = [...(seed.start ?? [])];
  const looked = new Map<number, { link: string; case: LinkCase; about: About }>();
  let tokens = 0;
  const of = (token: unknown) => looked.get(token as number) ?? (() => { throw { code: "not_found", message: "That window's answer is gone. Click the link again." }; })();
  const moved = new Set<string>();
  const caseOf = (link: string): LinkCase => { const c = seed.cases?.[link] ?? linkCase(link) ?? {}; return moved.has(link) ? c.then ?? {} : c; };
  const lost = new Map<string, number>();
  const offline = (link: string, step: "view" | "start") => {
    const n = lost.get(`${step} ${link}`) ?? 0;
    if (n >= (caseOf(link).fail?.[step] ?? 0)) return;
    lost.set(`${step} ${link}`, n + 1);
    throw { code: "network", message: "kiln.nexus can't be reached." };
  };

  const arrive = (link: string) => {
    pending.push(link);
    emit("kiln://mod-install", { count: pending.length });
  };

  const viewOf = (c: LinkCase, target: { kind: string; id: string }): View => ({
    row: "new", also: [], parts: [], leaves: [], stopped: null, newOwner: false, withdrawn: false, downloadBytes: 1_200_000, unknownFit: false, running: false,
    ...(target.kind === "server" ? { gameOnly: false, players: [] } : { serverBound: false, keepsNone: false }),
    ...c.view, ...c.views?.[`${target.kind}/${target.id}`],
  });
  /** A mod of Browse's list, over what the profile has of it. */
  const over = (link: string, c: LinkCase, target: { kind: string; id: string }, v: View): View => {
    const has = !seed.cases?.[link] && c.mod && target.kind === "profile" ? deps.profile(target.id).mods[c.mod.kind]?.find((x) => x.id === c.mod!.id)?.version : undefined;
    return !has || v.row !== "new" ? v : { ...v, have: has, row: has === c.mod!.version ? "same" : above(has, c.mod!.version) ? "newer" : "older" };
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
        looked.set(token, { link, case: c, about });
        return { state: "found", ...about };
      };
      return c.lookMs ? new Promise((done) => setTimeout(() => done(answer()), c.lookMs)) : answer();
    },
    mod_install_picture: (a) => of(a.token).case.picture ?? PIXEL,
    mod_install_view: (a) => {
      const l = of(a.token);
      offline(l.link, "view");
      const target = a.target as { kind: string; id: string };
      return over(l.link, l.case, target, viewOf(l.case, target));
    },
    mod_install_start: (a) => {
      const { link, case: c, about } = of(a.token);
      offline(link, "start");
      const target = a.target as { kind: "profile" | "server"; id: string };
      const mod = c.mod ?? { kind: "kiln" as const, id: "night-lamp", version: about.version };
      const ref = (): LibraryRef => ({ ...mod, hash: deps.addDownload(mod.kind, mod.id, mod.version) });
      const failed = (error: Record<string, unknown>) =>
        ({ outcomes: [{ state: "failed", group: `${mod.kind}/${mod.id}`, names: [about.title], mods: [`${mod.kind}/${mod.id}`], error }], asks: [] });
      return deps.startTask("mod_install", `Installing ${about.title}`, ["Downloading", "Checking the download"], () => {
        if (c.result === "changed") {
          moved.add(link);
          throw { code: "conflict", message: "Something changed while this window was open, so nothing was installed.", detail: { reason: "changed" } };
        }
        const v = viewOf(c, target);
        if (v.row === "same" && v.from) {
          if (a.stay) deps.stay(mod.kind + "/" + mod.id);
          return { linked: true };
        }
        const newerKiln = { code: "unsupported", message: "Night Lamp 1.0.0 needs a newer Kiln (Kiln >=1.1.0). Update Kiln first.", detail: { needsKiln: ">=1.1.0" } };
        if (target.kind === "server") {
          if (c.result === "needs-kiln") throw newerKiln;
          if (!viewOf(c, target).update) return { refs: [ref()] };
          return deps.serverInstall(target.id, { kind: mod.kind, id: mod.id, name: about.title, to: ref() });
        }
        if (c.result === "failed") return failed({ code: "refused", message: "The file doesn't hold what kiln.nexus says. Nothing was installed." });
        if (c.result === "needs-kiln") {
          const r = failed(newerKiln);
          return { ...r, outcomes: r.outcomes.map((o) => ({ ...o, api: null, kiln: c.kiln ?? null })) };
        }
        if (c.result === "authors" && !a.confirmed)
          return failed({ code: "conflict", message: "other authors", detail: { reason: "authors", name: about.title, candidate: ["Ash"], installed: ["Ember"] } });
        const r = ref();
        const p = deps.profile(target.id);
        const to = { ...r, version: mod.version };
        const ready = { profile: p.id, created: p.created, group: `${mod.kind}/${mod.id}`, notes: [],
          mods: [{ kind: mod.kind, id: mod.id, name: about.title, from: null, to, switchOn: true }] };
        if (c.result === "waiting" || viewOf(c, target).running) return { outcomes: [{ state: "waiting", ...ready }], asks: [] };
        const list = p.mods[mod.kind] ?? [];
        const next = { ...p.mods, [mod.kind]: [...list.filter((m) => m.id !== mod.id), { id: mod.id, version: mod.version, hash: r.hash, enabled: true }] };
        const changes = (c.updates ?? []).flatMap((u) => {
          const was = next[u.kind]?.find((m) => m.id === u.id);
          if (!was) return [];
          const now = { ...u, hash: deps.addDownload(u.kind, u.id, u.version) };
          next[u.kind] = next[u.kind]!.map((m) => (m === was ? { ...m, version: now.version, hash: now.hash } : m));
          return [{ kind: u.kind, id: u.id, from: { kind: u.kind, id: u.id, version: was.version, hash: was.hash }, to: now }];
        });
        deps.save({ ...p, mods: next });
        if (a.stay) deps.stay(mod.kind + "/" + mod.id);
        return { outcomes: [{ state: "updated", ...ready, history: deps.record(p.id, [r], about.title, changes), notActivated: [] }], asks: [] };
      }, c.installMs ?? 120);
    },
    mod_install_added: () => null,
    mod_install_close: (a) => { looked.delete(a.token as number); return null; },
    mod_install_restart: () => null,
  };
  const { mod_install_look, mod_install_picture, mod_install_view, mod_install_start, mod_install_close } = handlers;
  return { handlers: { ...handlers, ...overReal({ mod_install_look, mod_install_picture, mod_install_view, mod_install_start, mod_install_close }) }, arrive };
}
