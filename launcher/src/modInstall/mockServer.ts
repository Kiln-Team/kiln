// Mock answers for a server's mod updates (profile "@server.<id>"): laid over ./mock.ts's, which answer for profiles.
// The server's mods are the mock's (server_mods on this PC, the rented host's). A running server takes an update at its
// next restart, a stopped one now, a rented one through its page. A test drives it with `__kilnInstallMock.server`:
// `.restart(id, notLoaded?, quiet?)`, `.problem(kind | null)`, `.settingsDiffer(on)`, `.added(on)`, `.dropped(mod
// id, by)`, `.takenDown(on)`; who else needs a mod is its row's `clients`.
import type { KilnError, ModKind, ServerMod } from "../api/commands";
import { serverOf, type Blocked, type Change, type Choices, type HistoryEntry, type JoinAsk, type Plan, type PlanMod, type Ready, type ReadyMod, type Reach,
  type Rows, type ServerEntry, type ServerProblem } from "./api";
import type { SiteSaid } from "./site/types";

type Handler = (args: Record<string, unknown>) => unknown;

/** A server's mod as ./mock.ts's verdict reads a profile's. */
export interface Copy { kind: ModKind; id: string; version: string; hash: string; enabled: boolean; key: string; onServer?: boolean }
export interface ServerMockDeps {
  handlers: Record<string, Handler>;
  choices: Choices;
  verdict: (m: Copy) => { version: string; pageUrl: string | null } | Blocked | null;
  nameOf: (kind: ModKind, id: string) => string;
  /** The plan over these copies (./mock.ts). */
  planOf: (profile: string, all: Copy[], keys: string[] | null, confirmed: string[]) => Plan;
  startTask: (kind: string, title: string, steps: readonly string[], finish: () => unknown, stepMs?: number) => string;
  rentedMods: (server: string) => Record<string, unknown>[] | null;
  /** Into the Library, as a download lands; gives its hash. */
  addDownload: (kind: ModKind, id: string, version: string) => string;
  /** What a mod's site says of these copies (./site/mock.ts). */
  said: (copies: Copy[]) => SiteSaid;
}

const clone = <T>(x: T): T => JSON.parse(JSON.stringify(x)) as T;
/** What the server itself says, in English. */
const SAID = "mock: the server's own words";
const fail = (code: KilnError["code"], message: string, server?: ServerProblem): never => {
  throw { code, message, ...(server ? { detail: { server, said: SAID } } : {}) } satisfies KilnError;
};

export function serverMock(deps: ServerMockDeps) {
  const { handlers, choices } = deps;
  const all = new Map<string, ServerEntry[]>();
  let next = 1;
  let problem: ServerProblem | null = null;
  let differ = false;
  let brings = false;
  let pulled = false;
  let dropped: { id: string; by: string } | null = null;
  let takenDown = false;

  const entries = (id: string) => all.get(id) ?? (all.set(id, []), all.get(id)!);
  const instance = (id: string) => handlers.server_get({ serverId: id }) as { name: string; runner?: string; dir: string | null };
  const rented = (id: string) => instance(id).runner === "rented";
  const running = (id: string) => (handlers.server_status({ serverId: id }) as { state: string }).state === "running";
  const mods = (id: string): Record<string, unknown>[] => (rented(id) ? deps.rentedMods(id) ?? [] : handlers.server_mods({ serverId: id }) as Record<string, unknown>[]);
  const copies = (id: string): Copy[] => (mods(id) as unknown as ServerMod[]).flatMap((m) => {
    const version = m.version ?? m.source?.version;
    const kind = m.kind ?? "kiln";
    return version && m.id !== "kiln-admin" ? [{ kind, id: m.id, version, hash: m.source?.hash ?? "", enabled: m.enabled, key: `${kind}/${m.id}`, onServer: true }] : [];
  });
  const reach = (id: string): Reach => (rented(id) ? "rented" : running(id) ? "staged" : "direct");
  /** Puts `to` in place of the server's copy of each mod. */
  const write = (id: string, list: { kind: ModKind; id: string; to: ReadyMod["to"] }[]) => {
    const now = mods(id);
    const rows = list.flatMap((m) => {
      const old = now.find((x) => x.id === m.id && (x.kind ?? "kiln") === m.kind);
      return old ? [{ ...old, version: m.to.version, source: m.to }] : [];
    });
    (window as unknown as { __kilnMock: { serverMods: { put: (r: unknown[]) => void } } }).__kilnMock.serverMods.put(rows);
  };
  /** The mod of the server that the new version of another no longer holds. */
  const leaving = (id: string, ready: Ready): NonNullable<Ready["leaving"]> => copies(id).filter((c) => c.id === dropped?.id && ready.mods.some((m) => m.id === dropped?.by))
    .map((c) => ({ kind: c.kind, id: c.id, name: deps.nameOf(c.kind, c.id), from: { kind: c.kind, id: c.id, version: c.version, hash: c.hash }, enabled: c.enabled }));
  /** What waits for a restart and was taken down since: taken back, except while the server is silent. */
  const recall = (id: string): ServerEntry[] => {
    const gone = takenDown ? entries(id).filter((e) => e.state === "waiting" && e.how === "staged") : [];
    for (const e of gone) Object.assign(e, problem === "silent" ? { pulled: true } : { pulled: true, state: "taken-back" });
    return problem === "silent" ? [] : gone;
  };
  const record = (id: string, how: Reach, list: ServerEntry["mods"], extra: Partial<ServerEntry> = {}): ServerEntry => {
    const entry: ServerEntry = { id: next++, at: new Date().toISOString(), how, automatic: false, state: "waiting", problems: [], notes: [], told: false,
      backup: null, backOf: null, part: false, quiet: [], mods: list, ...extra };
    entries(id).unshift(entry);
    return entry;
  };
  const moved = (m: ReadyMod): ServerEntry["mods"][number] => ({ kind: m.kind, id: m.id, name: m.name, folder: m.id, from: m.from, to: m.to, switchedOn: m.switchOn, removed: false });
  const goes = (m: NonNullable<Ready["leaving"]>[number]): ServerEntry["mods"][number] => ({ kind: m.kind, id: m.id, name: m.name, folder: m.id, from: m.from, to: m.from, switchedOn: false, removed: true, chosen: m.chosen });
  const put = (id: string, ready: Ready, automatic = false) => {
    const gone = [...leaving(id, ready), ...(ready.leaving ?? []).filter((m) => m.chosen)];
    const how = reach(id);
    // (the connection broke in the middle: the list keeps it, marked so)
    const part = problem === "part";
    const list = ready.mods.map(moved);
    if (brings) list.push({ kind: "kiln", id: "lamp-oil", name: "Lamp Oil", folder: "lamp-oil", from: null, to: { kind: "kiln", id: "lamp-oil", version: "1.0.0", hash: "2".repeat(64) }, switchedOn: false, removed: false });
    list.push(...gone.map(goes));
    const entry = record(id, how, list, { automatic, part });
    if (part) {
      return { state: "failed" as const, group: ready.group, names: ready.mods.map((m) => m.name), mods: ready.mods.map((m) => `${m.kind}/${m.id}`), api: null,
        error: { code: "admin_unavailable" as const, message: "mock", detail: { server: "part", said: SAID } } };
    }
    if (how === "direct") write(id, ready.mods);
    return { state: "updated" as const, profile: ready.profile, group: ready.group, mods: clone(ready.mods), notes: [], notActivated: [], history: entry.id };
  };
  const readyOf = (profile: string, g: Plan["groups"][number]): Ready => ({ profile, created: "", group: g.id, notes: [],
    mods: g.mods.map((m: PlanMod): ReadyMod => ({ kind: m.kind, id: m.id, name: m.name, from: m.from, to: { ...m.from, version: m.version, hash: deps.addDownload(m.kind, m.id, m.version) }, switchOn: false })) });
  const joins = (id: string, ready: Ready): JoinAsk[] => ready.mods.flatMap((m) => {
    const copy = mods(id).find((x) => x.id === m.id) as unknown as ServerMod | undefined;
    const what = copy?.effects?.changesCharacters;
    return what ? [{ id: m.id, name: m.name, what }] : [];
  });

  const rows = (id: string): Rows => {
    recall(id);
    const list = entries(id);
    // (on this PC: a folder here; not rented, not over SSH)
    const local = !rented(id) && !!instance(id).dir;
    const waiting = list.filter((e) => e.state === "waiting");
    const out: Rows = { offered: [], blocked: [], packs: [], goBack: [], queued: [], waiting: [], choices: clone(choices), trouble: null, updates: list.length, news: [] };
    for (const m of copies(id)) {
      const v = deps.verdict(m);
      if (v && !("why" in v)) {
        if (!waiting.some((e) => e.mods.some((x) => x.id === m.id && x.to.version === v.version))) {
          out.offered.push({ kind: m.kind, id: m.id, name: deps.nameOf(m.kind, m.id), from: { kind: m.kind, id: m.id, version: m.version, hash: m.hash }, ...v });
        }
      } else if (v) out.blocked.push(v);
    }
    for (const e of list.filter((x) => x.state === "done" || x.state === "half")) {
      for (const m of e.mods) {
        if (m.from && !m.removed && !out.goBack.some((b) => b.id === m.id)) {
          out.goBack.push({ kind: m.kind, id: m.id, history: e.id, version: m.from.version, hash: m.from.hash, to: m.to.version });
        }
      }
    }
    out.site = deps.said(copies(id));
    out.server = { id, reach: problem && problem !== "part" ? null : reach(id), problem: problem && problem !== "part" ? { kind: problem, message: "mock", said: SAID } : null, canAuto: local,
      auto: local && choices.servers.includes(id), pending: clone(waiting), report: clone(list.filter((e) => !e.told && (e.state === "done" || e.state === "half" || (e.pulled && e.state === "taken-back")))) };
    return out;
  };

  const check = () => { if (problem === "silent" || problem === "diskFull" || problem === "rights" || problem === "refused") fail("refused", "mock says no", problem); };
  const planFor = (profile: string, id: string, keys: string[] | null, confirmed: string[]): Plan => {
    if (problem === "silent" || problem === "tooOld") fail("unsupported", "mock says no", problem);
    const plan = deps.planOf(profile, copies(id), keys, confirmed);
    const waiting = entries(id).filter((e) => e.state === "waiting");
    plan.groups = plan.groups.filter((g) => !g.mods.every((m) => waiting.some((e) => e.mods.some((x) => x.id === m.id && x.to.version === m.version))));
    for (const m of plan.groups.flatMap((g) => g.mods)) m.sharedWithServer = (mods(id).find((x) => x.id === m.id) as unknown as ServerMod | undefined)?.clients === "mod";
    plan.running = null;
    plan.serverBound = false;
    plan.live = reach(id);
    return plan;
  };

  const update = (plan: Plan, id: string, groups: string[] | null) => {
    check();
    const how = reach(id);
    const outcomes: unknown[] = [];
    const asks: unknown[] = [];
    const handOver: Ready[] = [];
    for (const g of plan.groups.filter((x) => !groups || groups.includes(x.id))) {
      const ready = readyOf(plan.profile, g);
      if (how === "rented") { handOver.push({ ...ready, leaving: leaving(id, ready) }); continue; }
      const asked = joins(id, ready);
      if (asked.length) asks.push({ ...ready, brings: [], joins: asked });
      else outcomes.push(put(id, ready));
    }
    return { outcomes, asks, handOver, live: how };
  };

  const settingsBack = (id: string) => (!instance(id).dir ? "by-hand" : running(id) ? "stop" : "now");
  const find = (id: string, history: number) => entries(id).find((e) => e.id === history) ?? fail("not_found", "This update is not in the list any more.");
  const wentDown = (e: ServerEntry) => {
    const m = e.mods.find((x) => x.from && !x.removed)!;
    throw { code: "refused", message: "mock: the version from before was taken down", detail: { reason: "pulled", name: m.name, version: m.from!.version } } satisfies KilnError;
  };
  const back = (id: string, history: number, settings: "keep" | "before" | null): ServerEntry => {
    check();
    const e = find(id, history);
    // (what the update had added goes again)
    const reversed = () => e.mods.map((m) => (m.removed ? { ...m, from: null, to: m.from!, removed: false } : m.from ? { ...m, from: m.to, to: m.from } : { ...m, from: m.to, removed: true }));
    if (settings === null) {
      if (e.state !== "waiting") fail("conflict", "The server has started with this update already. Use Go back instead.");
      if (e.how === "direct") write(id, reversed());
      e.state = "taken-back";
      e.told = true;
      const undone = entries(id).find((x) => x.id === e.backOf);
      if (undone) undone.state = undone.problems.length ? "half" : "done";
      return clone(e);
    }
    if (takenDown) wentDown(e);
    if (settings === "before" && settingsBack(id) !== "now") fail("game_running", "mock: running", "needsStop");
    const how = reach(id);
    if (how === "direct") write(id, reversed());
    e.state = "went-back";
    e.told = true;
    return clone(record(id, how, reversed(), { backOf: history }));
  };

  const answers = (base: Record<string, Handler>): Record<string, Handler> => {
    const by = (command: string, profile: (a: Record<string, unknown>) => string, server: (a: Record<string, unknown>, id: string) => unknown): Handler => (a) => {
      const id = serverOf(profile(a));
      return id === null ? base[command](a) : server(a, id);
    };
    const of = (a: Record<string, unknown>) => a.profile as string;
    return {
      mod_updates_rows: by("mod_updates_rows", of, (_, id) => rows(id)),
      mod_updates_plan: by("mod_updates_plan", of, (a, id) => planFor(of(a), id, (a.mods as string[] | null) ?? null, (a.confirmed as string[]) ?? [])),
      mod_updates_update: by("mod_updates_update", (a) => (a.plan as Plan).profile, (a, id) =>
        deps.startTask("mod_updates_update", "Updating mods", ["Downloading", "Checking the download", "Switching"], () => update(a.plan as Plan, id, (a.groups as string[] | null) ?? null), 120)),
      mod_updates_switch: by("mod_updates_switch", (a) => (a.ready as Ready).profile, (a, id) => put(id, a.ready as Ready)),
      mod_updates_history: by("mod_updates_history", of, (a, id): HistoryEntry[] => entries(id).map((e) => ({
        id: e.id, at: e.at, profile: of(a), names: e.mods.filter((m) => m.from && !m.removed).map((m) => m.name), added: e.mods.filter((m) => !m.from).map((m) => m.to), notes: [], undone: e.state === "taken-back" || e.state === "went-back",
        changes: e.mods.flatMap((m) => (m.from && !m.removed ? [{ kind: m.kind, id: m.id, from: m.from, to: m.to }] : [])),
        server: { state: e.state, how: e.how, problems: e.problems, automatic: e.automatic, backOf: e.backOf, backup: e.backup, part: e.part, quiet: e.quiet, pulled: !!e.pulled,
          removed: e.mods.filter((m) => m.removed).map((m) => m.name) },
        removed: e.mods.flatMap((m) => (m.removed ? [{ kind: m.kind, id: m.id, name: m.name, chosen: m.chosen }] : [])),
      }))),
      mod_updates_set: (a) => {
        const c = a.change as Change;
        if (c.what !== "server") return base.mod_updates_set(a);
        choices.servers = choices.servers.filter((s) => s !== c.id).concat(c.on ? [c.id] : []);
        return clone(choices);
      },
      mod_updates_server_told: (a) => { for (const e of entries(a.serverId as string)) if ((a.ids as number[]).includes(e.id) && e.state !== "waiting") e.told = true; return null; },
      mod_updates_server_preview: (a) => {
        const entry = find(a.serverId as string, a.history as number);
        const id = a.serverId as string;
        if (takenDown) wentDown(entry);
        return { entry: clone(entry), how: reach(id), settingsDiffer: differ, settingsBack: settingsBack(id), settingsKept: `/home/you/.local/share/kiln/updates/servers/${id}.settings/${entry.id}/before` };
      },
      mod_updates_server_check: () => { if (pulled) throw { code: "conflict", message: "mock: the site took this version down", detail: { reason: "revoked" } } satisfies KilnError; return null; },
      mod_updates_server_back: (a) => back(a.serverId as string, a.history as number, (a.settings as "keep" | "before" | null) ?? null),
      mod_updates_server_written: (a) => {
        const ready = a.ready as Ready[];
        record(a.serverId as string, "rented", ready.flatMap((r) => [...r.mods.map(moved), ...(r.leaving ?? []).map(goes)]), { state: "done", told: true, backup: a.backup as string | null });
        return null;
      },
      mod_updates_server_went_back: (a) => { find(a.serverId as string, a.history as number).state = "went-back"; return null; },
    };
  };

  const refOf = (id: string, key: string) => {
    const old = copies(id).find((x) => x.key === key);
    return old ? { kind: old.kind, id: old.id, version: old.version, hash: old.hash } : null;
  };

  return {
    answers,
    has: refOf,
    /** "Install with Kiln" over an older copy, or onto a server on another computer (./site/installMock.ts): the
     *  update's own way, so it is in the server's list of updates and can be taken back. */
    install(id: string, list: { kind: ModKind; id: string; name: string; to: ReadyMod["to"] }[], leaving: NonNullable<Ready["leaving"]> = []) {
      check();
      const profile = `@server.${id}`;
      const ready: Ready = { profile, created: "", group: `mock/${id}`, notes: [], leaving, mods: list.map((mod) => ({ ...mod, from: refOf(id, `${mod.kind}/${mod.id}`), switchOn: false })) };
      const live = reach(id);
      return live === "rented" ? { outcomes: [], asks: [], handOver: [ready], live } : { outcomes: [put(id, ready)], asks: [], handOver: [], live };
    },
    /** The automatic pass: every server with its switch on takes what is set to Automatic and no player needs too. */
    automatic(): { id: string; name: string; count: number }[] {
      return choices.servers.flatMap((id) => {
        let count = 0;
        const profile = `@server.${id}`;
        for (const g of planFor(profile, id, null, []).groups.filter((x) => x.mods.every((m) => !m.sharedWithServer && choices.mods[`${m.kind}/${m.id}`] === "automatic"))) {
          put(id, readyOf(profile, g), true);
          count += g.mods.length;
        }
        return count ? [{ id, name: instance(id).name, count }] : [];
      });
    },
    /** The daily pass's look at what waits on every server. */
    recalled: () => [...all.keys()].flatMap((id) => {
      const mods = recall(id).flatMap((e) => e.mods.filter((m) => !m.removed).map((m) => `${m.name} ${m.to.version}`));
      return mods.length ? [{ id, name: instance(id).name, mods }] : [];
    }),
    controls: {
      /** The server started again: what waited is in, except `notLoaded` (mod ids), which did not load; of `quiet` it
       *  does not say whether they did. */
      restart(id: string, notLoaded: string[] = [], quiet: string[] = []) {
        for (const e of entries(id).filter((x) => x.state === "waiting")) {
          if (e.how === "staged") write(id, e.mods.filter((m) => !m.removed && !notLoaded.includes(m.id)));
          e.part = false;
          e.quiet = e.mods.filter((m) => quiet.includes(m.id)).map((m) => m.name);
          e.problems = e.mods.filter((m) => notLoaded.includes(m.id)).map((m) => ({ name: m.name, why: "it asks for a newer Kiln" }));
          e.state = e.problems.length ? "half" : "done";
        }
      },
      problem(kind: ServerProblem | null) { problem = kind; },
      settingsDiffer(on: boolean) { differ = on; },
      /** The site takes what was downloaded down before a rented server's page writes it. */
      pulled(on: boolean) { pulled = on; },
      /** Every update also brings a mod the server does not have. */
      added(on: boolean) { brings = on; },
      /** The new version of `by` no longer holds the server's mod `id`: it goes with that update. */
      dropped(id: string, by: string) { dropped = { id, by }; },
      /** The site took down what waits for a restart, and the versions from before an update. */
      takenDown(on: boolean) { takenDown = on; },
    },
  };
}
