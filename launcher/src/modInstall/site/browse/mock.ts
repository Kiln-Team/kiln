// The catalog in the browser mock (../../mock.ts registers it): the commands of ./api.ts over ./mockMods.ts. A test sets a
// case before the page loads as `window.__kilnBrowseSeed`, or later through `__kilnBrowseMock.set(patch)`; `.calls()`
// lists every command so far.
import type { LibraryRef, ModKind, Profile } from "../../../api/commands";
import { BYTES_EVENT, INSTALL_TASK, type Addon, type Answer, type AskWhy, type FacetCount, type Lists, type Mark, type ModCard, type ModQuery, type ModVersion, type Pack, type PackCard, type PackQuery, type Project, type Target, type Trouble, type VersionLine, type Why } from "./api";
import type { LinkCase } from "../installMock";
import { scene, sign } from "./mockArt";
import { MODS, PACKS, type MockMod, type MockPack } from "./mockMods";

export interface BrowseSeed {
  /** Every read fails with it. */
  off?: Why | null;
  /** One command fails with it (`search`, `project`, `versions`, ...). */
  fail?: Partial<Record<string, Why>>;
  retryAfter?: number | null;
  min?: string | null;
  /** The site is away, and an answer from earlier is there. */
  old?: string | null;
  /** How long a read takes. */
  ms?: number;
  /** A step of an install; an install has six. */
  installMs?: number;
  /** Real pictures by mod or pack, instead of drawn ones. */
  art?: Record<string, { icon?: string; cover?: string; banner?: string; images?: string[] }>;
  /** Visible gallery rows including optional clips, keyed by slug. */
  gallery?: Record<string, Project["images"]>;
  /** The makers' texts, by mod. */
  body?: Record<string, string>;
  /** Over what the target has: by slug for every target, or by `<kind>/<id> <slug>` of one. */
  marks?: Record<string, Partial<Mark>>;
  /** A press on Install opens the window for these, and why. */
  ask?: Record<string, AskWhy>;
  /** A press on Install answers "have" (already there, nothing to take over). */
  have?: string[];
  /** A press on Install takes over an existing same-file copy from elsewhere without downloading. */
  linked?: string[];
  /** The install of these ends in an error. */
  breaks?: string[];
  /** The game runs: the install of these waits for its end. */
  waits?: string[];
  /** Kiln can't tell what the target's Kiln is. */
  noKiln?: boolean;
  /** The target itself can't be read. */
  silent?: string | null;
  /** The whole list instead of the mock's own. */
  empty?: boolean;
  noPacks?: boolean;
  /** More add-ons, each with the mod it belongs to; null: a site that knows none and leaves both fields out. */
  addonOf?: Record<string, string> | null;
  bugReports?: "on" | "off" | "fail" | "signed-out";
  /** The site forgets every place in a list it gave before. */
  era?: number | "never" | "repeat" | "cycle";
}
export interface BrowseMockDeps {
  startTask: (kind: string, title: string, steps: readonly string[], finish: () => unknown, stepMs?: number) => string;
  addDownload: (kind: ModKind, id: string, version: string) => string;
  profile: (id: string) => Profile;
  save: (profile: Profile) => void;
  record: (profile: string, added: LibraryRef[], name: string) => number;
  /** "Stay on this version" for a mod's key. */
  stays: (key: string) => boolean;
}

const KINDS = [{ id: "kiln", label: "Kiln mod", needs: null }, { id: "native", label: "Native mod", needs: "Runs native code inside the game" }, { id: "plugin", label: "Kiln plugin", needs: "Runs native code inside the game" }, { id: "emf", label: "EMF mod", needs: "Kiln runs it through its EMF support" }, { id: "xhl", label: "XHL mod", needs: "Needs a separate download to run" }];
const CATEGORIES = [["qol", "Quality of life"], ["building", "Building"], ["combat", "Combat"], ["creatures", "Creatures"], ["companions", "Companions"], ["items", "Items and loot"], ["world", "World"], ["ui", "Interface"], ["server", "Server tools"], ["library", "Library"]].map(([id, label]) => ({ id, label, parent: null }));
const BUILDS: Lists["builds"] = [{ id: "c-26430253", side: "client", steam: 26430253, label: "December 16, 2026", released: "2026-12-16T10:00:00Z", kilnSupport: "verified" }];
const KILN = { kiln: "1.0.0-beta.1", api: "1.0.0" };
const DAY = 86_400_000;
const ago = (days: number) => new Date(Date.now() - days * DAY - 3_600_000).toISOString();
const id = (slug: string) => `prj_${slug.replace(/[^a-z0-9]/g, "")}`;
const mv = (slug: string, version: string) => `mv_${slug.replace(/[^a-z0-9]/g, "")}${version.replace(/[^a-z0-9]/gi, "")}`;
const channel = (v: string) => (v.includes("beta") || v.includes("rc") ? "beta" : v.includes("alpha") ? "alpha" : "release");
export const above = (a: string, b: string) => a.split(".").map(Number).reduce((n, x, i) => n || x - (Number(b.split(".")[i]) || 0), 0) > 0;
const apiOf = (m: MockMod) => m.api ?? "0.2.81";
/** The mod inside a download. */
const modOf = (m: MockMod): { kind: ModKind; id: string } => m.mod ?? { kind: "kiln", id: m.slug };

/** What the install window (../installMock.ts) says for a mod of this list, by its link. */
export function linkCase(link: string): LinkCase | null {
  const [, slug, vid] = /^kiln:\/\/crucible\/mod\/([^/?#]+)(?:\/([^/?#]+))?/.exec(link) ?? [];
  const m = MODS.find((x) => x.slug === slug);
  if (!m) return null;
  const version = [m.version, ...(m.more ?? [])].find((v) => mv(m.slug, v) === vid) ?? m.version;
  const late = above(apiOf(m), KILN.api) && version === m.version;
  return {
    look: { title: m.title, maker: m.by, summary: m.summary, version, beta: channel(version) !== "release", adult: !!m.adult, page: `https://kiln.nexus/mods/${m.slug}`, size: 900_000 + ((m.dl * 37) % 48_000_000) },
    view: { also: (m.needs ?? []).map((s) => ({ name: MODS.find((x) => x.slug === s)?.title ?? s, version: MODS.find((x) => x.slug === s)?.version ?? "1.0.0", neededBy: m.title })), ...(late ? { row: "needs-kiln", api: apiOf(m), has: KILN.api, kiln: "game" as const } : {}), byHand: version === m.version && !!m.byHand },
    mod: { ...modOf(m), version }, picture: scene(m.slug), ...(version === m.version && m.files ? { files: m.files } : {}),
  };
}

export function browseMock(emit: (name: string, payload: unknown) => void, deps: BrowseMockDeps) {
  let seed: BrowseSeed = (typeof window !== "undefined" && (window as unknown as { __kilnBrowseSeed?: BrowseSeed }).__kilnBrowseSeed) || {};
  const calls: { command: string; args: Record<string, unknown> }[] = [];
  /** What presses put in, by target and slug. */
  const put = new Map<string, Partial<Mark>>();
  const going = new Map<string, { task: string; project: string; target: Target }>();
  const key = (t: Target | null) => (t ? `${t.kind}/${t.id}` : "none");
  const mods = () => (seed.empty ? [] : MODS);
  const find = (x: unknown) => MODS.find((m) => m.slug === x || id(m.slug) === x) ?? null;

  const trouble = (why: Why): Trouble => ({ why, retryAfter: seed.retryAfter ?? null, min: seed.min ?? null });
  const wait = (ms: number) => new Promise((r) => setTimeout(r, ms));
  /** One read: as slow as the seed says, and with its failure. */
  const read = <T>(name: string, f: (a: Record<string, unknown>) => T | Why) => async (a: Record<string, unknown>): Promise<Answer<T>> => {
    if (seed.ms) await wait(seed.ms);
    const why = seed.off ?? seed.fail?.[name] ?? null;
    if (why && !seed.old) return { state: "failed", trouble: trouble(why) };
    const data = f(a);
    if (typeof data === "string") return { state: "failed", trouble: trouble(data as Why) };
    return { state: "ok", data, asOf: why ? seed.old! : null, trouble: why ? trouble(why) : null };
  };

  const mainOf = (m: MockMod) => (seed.addonOf === null ? null : find(seed.addonOf?.[m.slug] ?? m.addonOf));
  const card = (m: MockMod): ModCard => {
    const main = mainOf(m);
    const art = seed.art?.[m.slug];
    const v = m.version;
    return {
      id: id(m.slug), slug: m.slug, title: m.title, summary: m.summary, icon: art?.icon ?? (m.bare === "icon" || m.bare === "both" ? null : sign(m.slug)),
      cover: art?.cover ? { thumb: art.cover, width: 640, height: 360 } : m.bare === "cover" || m.bare === "both" ? null : { thumb: scene(m.slug), width: 640, height: 360 },
      owner: m.team ? null : { id: `u_${m.by}`, name: m.by }, team: m.team ? { slug: m.by.toLowerCase().replace(/\W+/g, "-"), name: m.by, icon: null } : null,
      kinds: (m.kinds ?? ["kiln"]).map((k) => KINDS.find((x) => x.id === k)!), sides: m.sides ?? ["client"], categories: m.cats, adult: !!m.adult, downloads: m.dl, upvotes: m.up, comments: Math.round(m.up / 14),
      published: ago(m.days + 200), updated: ago(m.days), latest: { id: mv(m.slug, v), version: v, channel: channel(v), api: apiOf(m), builds: ["c-26430253"], compat: { state: "verified", kiln: KILN.kiln, at: ago(1) } },
      ...(seed.addonOf === null ? {} : { addonOf: main && { id: id(main.slug), slug: main.slug, title: main.title, icon: sign(main.slug) } }),
    };
  };
  const addon = (m: MockMod): Addon => {
    const { id, slug, title, icon, summary, adult, owner, team } = card(m);
    const l = linesOf(m)[0];
    return { id, slug, title, icon, summary, adult, owner, team, version: { id: l.id, version: l.version, channel: l.channel, size: l.size, side: l.side, api: l.api } };
  };
  const fits = (m: MockMod) => !above(apiOf(m), KILN.api);
  const passes = (m: MockMod, q: ModQuery, but?: string) => {
    const words = (q.q ?? "").toLowerCase();
    return (!words || `${m.title} ${m.summary} ${m.by}`.toLowerCase().includes(words))
      && (but === "kind" || !q.kind?.length || (m.kinds ?? ["kiln"]).some((k) => q.kind!.includes(k)))
      && (but === "category" || !q.category?.length || m.cats.some((c) => q.category!.includes(c)))
      && (but === "side" || !q.side || (m.sides ?? ["client"]).includes(q.side))
      && (!q.works || seed.noKiln || fits(m)) && (!q.hideAdult || !m.adult);
  };
  const order = (q: ModQuery) => (a: MockMod, b: MockMod) => ({
    downloads: b.dl - a.dl, popular: b.dl - a.dl, upvotes: b.up - a.up, updated: a.days - b.days, new: a.days - b.days, name: a.title.localeCompare(b.title),
    trending: b.up / (b.days + 3) - a.up / (a.days + 3), relevance: Number(b.title.toLowerCase().includes((q.q ?? "").toLowerCase())) - Number(a.title.toLowerCase().includes((q.q ?? "").toLowerCase())) || b.dl - a.dl,
  })[q.sort ?? "downloads"];

  const linesOf = (m: MockMod): VersionLine[] => [m.version, ...(m.more ?? [])].map((v, i) => ({
    id: mv(m.slug, v), version: v, channel: channel(v), published: ago(m.days + i * 23), api: i ? "0.2.70" : apiOf(m), builds: ["c-26430253"], side: (m.sides ?? ["client"]).length === 2 ? "both" : (m.sides ?? ["client"])[0],
    compat: { state: "verified", kiln: KILN.kiln, at: ago(1) }, downloads: Math.round(m.dl / (i + 2)), size: 900_000 + ((m.dl * 37) % 48_000_000), fit: i === 0 && !fits(m) ? "incompatible" : "compatible",
  }));
  const body = (m: MockMod) => seed.body?.[m.slug] ?? m.body ?? `## What it does\n\n${m.summary}\n\nIt works in worlds you already have, and in ones you share. **Nothing in your save changes**: take the mod out and the world is as it was.\n\n### Highlights\n\n- Made for long evenings, not for screenshots (but it does those too)\n- Every setting is on the mod's own page in *Kiln*\n- Speaks eleven languages\n\n### Settings\n\n1. Open the menu in the game.\n2. Choose **Mods**, then this one.\n3. Move the sliders until it feels right.\n\n> Tip: hold \`Shift\` for small steps.\n\nQuestions and ideas go to [the project's page](https://example.com/${m.slug}).\n`;
  const project = (m: MockMod): Project => {
    const art = seed.art?.[m.slug];
    const lines = linesOf(m);
    const release = lines.find((l) => l.channel === "release") ?? null;
    const beta = lines.find((l) => l.channel !== "release") ?? null;
    const pictures = art?.images ?? Array.from({ length: m.pictures ?? 0 }, (_, i) => scene(`${m.slug} ${i}`, 1280, 720));
    return {
      ...card(m), body: body(m), banner: art?.banner ? { url: art.banner, width: 1600, height: 400 } : null,
      images: seed.gallery?.[m.slug] ?? pictures.map((url, i) => ({ id: `img_${m.slug}${i}`, url, thumb: url, width: 1280, height: 720, caption: i === 0 ? "The first evening" : i === 2 ? "Seen from the old watchtower, just before the storm" : null })),
      links: { source: `https://github.com/example/${m.slug}`, issues: `https://github.com/example/${m.slug}/issues`, ...(m.up > 1000 ? { discord: "https://discord.gg/example", donate: "https://ko-fi.com/example" } : {}) },
      licence: { spdx: "MIT", name: "MIT", url: "https://spdx.org/licenses/MIT.html" }, members: [{ user: { id: `u_${m.by}`, name: m.by }, role: "owner", credit: null }, ...(m.team ? [{ user: { id: "u_wren", name: "Wren" }, role: "member", credit: "Sounds" }] : [])],
      latestRelease: release, latestBeta: beta, created: ago(m.days + 200), page: `https://kiln.nexus/mods/${m.slug}`,
      ...(seed.addonOf === null ? {} : { addons: MODS.filter((x) => mainOf(x) === m).map(addon) }),
    };
  };
  const version = (vid: unknown): ModVersion | Why => {
    const m = MODS.find((x) => linesOf(x).some((l) => l.id === vid));
    if (!m) return "not-found";
    const l = linesOf(m).find((x) => x.id === vid)!;
    const code = (m.kinds ?? ["kiln"])[0] !== "kiln";
    return {
      ...l, project: { id: id(m.slug), slug: m.slug, title: m.title }, state: "published", changelog: changes(m, l.version) ?? "", files: [{ role: "primary", name: `${m.slug}-${l.version}.kiln`, size: l.size },
        ...(l.version === m.version ? [...(m.files ?? []).map((f) => ({ role: "optional", name: `${m.slug}-${f.id}.zip`, size: f.size ?? 0, title: f.title, about: f.about ?? null, installs: true })), ...(m.byHand ?? []).map((f) => ({ role: "optional", installs: false, ...f }))] : [])],
      parts: [{ kind: (m.kinds ?? ["kiln"])[0], mod: m.slug, name: m.title, version: l.version, side: l.side }],
      deps: [...(m.needs ?? []).map((s) => ({ type: "required", kind: "kiln", mod: s, range: ">=1.0", name: find(s)?.title ?? s, project: find(s) ? { id: id(s), slug: s, title: find(s)!.title } : null, external: null, note: null })),
        ...(m.slug === "the-extraordinarily-complete-overhaul" ? [{ type: "optional", kind: "kiln", mod: "deep-winter", range: "*", name: "Deep Winter", project: { id: id("deep-winter"), slug: "deep-winter", title: "Deep Winter" }, external: null, note: "Snow on roofs" },
          { type: "required", kind: "native", mod: "font-pack", range: "*", name: "Font Pack", project: null, external: { name: "Font Pack", url: "https://example.com/font-pack" }, note: null }, { type: "incompatible", kind: "kiln", mod: "hardcore-hunger", range: "*", name: "Hardcore Hunger", project: { id: id("hardcore-hunger"), slug: "hardcore-hunger", title: "Hardcore Hunger" }, external: null, note: null }] : [])],
      checks: { ok: true, complete: true, noCode: m.cats[0] === "building" && !code, summary: { passed: 9, failed: 0, unknown: 0 } },
      review: { state: "done", scannedAt: ago(1), reviewedAt: ago(1), facts: [...(code ? [{ id: "native-code", label: "Contains native code", names: [] }] : []), ...(m.cats[0] === "server" ? [{ id: "network", label: "Can use the network", names: [] }] : []), ...(m.slug === "ember-net" ? [{ id: "programs", label: "Includes program files", names: ["relay.exe"] }] : [])] },
    };
  };
  const changes = (m: MockMod, v: string) => {
    const at = [m.version, ...(m.more ?? [])].indexOf(v);
    return at === 0 ? "- New: a slider for how strong it is\n- Fixed: the effect stayed after you left the area\n- Works with the December game update" : at === 1 ? "Small fixes. Thanks to everyone who sent logs." : at === 2 ? "" : at === 3 ? null : "First version.";
  };

  const packId = (p: MockPack) => `pk_${p.slug.replace(/-/g, "")}`;
  const packCard = (p: MockPack): PackCard => ({ id: packId(p), slug: p.slug, title: p.title, summary: p.summary, icon: seed.art?.[p.slug]?.icon ?? (p.art ? scene(p.slug, 400, 400) : null), tags: p.tags, owner: { id: `u_${p.by}`, name: p.by }, upvotes: p.up, comments: Math.round(p.up / 12),
    installs: p.installs, mods: p.mods.length, builds: [26430253], serverPack: !!p.server, latest: `pv_browse${PACKS.indexOf(p)}`, created: ago(p.days + 60), updated: ago(p.days), page: `https://kiln.nexus/packs/${p.slug}` });
  const packVersions = (p: MockPack) => [p.version, "0.9.0", "0.8.0"].map((v, i) => ({ id: i ? `pv_browse${PACKS.indexOf(p)}v${i}` : `pv_browse${PACKS.indexOf(p)}`, number: 3 - i, version: v, changes: i === 0 ? "- Two mods joined\n- Every mod updated for the December game update" : i === 1 ? "Lighter: three mods left." : null, size: p.mods.length * 6_400_000, installs: Math.round(p.installs / (i + 2)), kiln: null, api: "0.2.70", published: ago(p.days + i * 30), status: "ready" }));
  const pack = (x: unknown) => PACKS.find((p) => p.slug === x || packId(p) === x) ?? null;

  /** What a target has: the launcher's own mock profile, then the seed, then what was pressed here. */
  const markOf = (m: MockMod, target: Target): Mark => {
    const own = modOf(m);
    const mine = target.kind === "profile" ? deps.profile(target.id).mods[own.kind]?.find((x) => x.id === own.id) : undefined;
    const offer = { version: m.version, versionId: mv(m.slug, m.version), beta: channel(m.version) === "beta" };
    const stays = deps.stays(`${own.kind}/${own.id}`);
    const base: Mark = {
      have: mine ? "installed" : "none", version: mine?.version ?? null, versionId: mine ? mv(m.slug, mine.version) : null, on: mine?.enabled ?? true, keys: [`${own.kind}/${own.id}`], from: null,
      offer, update: !!mine && mine.version !== m.version && !stays, fit: fits(m) ? "compatible" : "incompatible", kiln: fits(m) ? null : { needs: apiOf(m), from: "game" }, stays, pack: null, waiting: false, pulled: null, checked: true,
    };
    // (the install window writes to the profile itself: what was pressed here before that is old)
    const pressed = put.get(`${key(target)} ${m.slug}`);
    return { ...base, ...seed.marks?.[m.slug], ...seed.marks?.[`${key(target)} ${m.slug}`], ...(pressed && (!mine || mine.version === pressed.version) ? pressed : {}) };
  };

  const install = (m: MockMod, target: Target, v: string, stay: boolean) => {
    const at = `${key(target)} ${m.slug}`;
    const total = linesOf(m).find((l) => l.version === v)?.size ?? 5_000_000;
    const steps = 6;
    const ms = seed.installMs ?? 260;
    const was = markOf(m, target);
    const task = deps.startTask(INSTALL_TASK, `${was.have === "installed" ? "Updating" : "Installing"} ${m.title}`, Array.from({ length: steps }, () => ""), () => {
      going.delete(at);
      if (seed.breaks?.includes(m.slug)) throw { code: "refused", message: "The file doesn't hold what kiln.nexus says. Nothing was installed." };
      const mod = modOf(m);
      const ref: LibraryRef = { ...mod, version: v, hash: deps.addDownload(mod.kind, mod.id, v) };
      if (seed.waits?.includes(m.slug)) {
        put.set(at, { waiting: true });
        const p = deps.profile(target.id);
        return { outcomes: [{ state: "waiting", profile: p.id, created: p.created, group: `${mod.kind}/${mod.id}`, notes: [], mods: [{ kind: mod.kind, id: mod.id, name: m.title, from: null, to: ref, switchOn: true }] }], asks: [], stays: stay };
      }
      put.set(at, { have: "installed", version: v, versionId: mv(m.slug, v), on: true, update: v !== m.version && !stay, stays: stay, waiting: false, pack: null });
      if (target.kind === "server") return { refs: [ref], token: 1, stays: stay, added: { items: [], mods: [], live: false } };
      const p = deps.profile(target.id);
      const list = p.mods[mod.kind] ?? [];
      deps.save({ ...p, mods: { ...p.mods, [mod.kind]: [...list.filter((x) => x.id !== mod.id), { id: mod.id, version: v, hash: ref.hash, enabled: true }] } });
      const from = was.version ? { ...ref, version: was.version } : null;
      return { outcomes: [{ state: "updated", profile: p.id, created: p.created, group: `${mod.kind}/${mod.id}`, notes: [], notActivated: [], history: deps.record(p.id, [ref], m.title), mods: [{ kind: mod.kind, id: mod.id, name: m.title, from, to: ref, switchOn: true }] }], asks: [], stays: stay };
    }, ms);
    going.set(at, { task, project: id(m.slug), target });
    emit(BYTES_EVENT, { task, project: id(m.slug), target, done: 0, total, stage: "download" });
    for (let i = 1; i <= steps; i++) setTimeout(() => {
      if (!going.has(at)) return;
      emit(BYTES_EVENT, { task, project: id(m.slug), target, done: Math.round((total * i) / steps), total, stage: i === steps ? "import" : "download" });
    }, ms * i);
    return task;
  };

  // (a place of an earlier `era` is lost, as after the site's own change; "never": it takes none at all)
  const page = <T>(all: T[], cursor: unknown, size: number) => {
    if (cursor && (seed.era === "repeat" || seed.era === "cycle"))
      return { items: all.slice(0, size), next: seed.era === "cycle" ? String(cursor) : "new-" + String(cursor) };
    const [from, era] = String(cursor ?? `0@${seed.era ?? 0}`).split("@");
    if (era !== String(seed.era ?? 0) || (cursor && seed.era === "never")) return "bad-cursor" as const;
    const at = Number(from);
    return { items: all.slice(at, at + size), next: at + size < all.length ? `${at + size}@${seed.era ?? 0}` : null };
  };
  const handlers: Record<string, (a: Record<string, unknown>) => unknown> = {
    mod_browse_feedback: ({ report }) => {
      const enabled = !!seed.bugReports && seed.bugReports !== "off";
      if (!report) return { enabled, signedIn: seed.bugReports !== "signed-out" };
      if (seed.bugReports !== "on") throw new Error("Report refused");
      return { sent: true };
    },
    mod_browse_open: read("open", () => ({ packs: !seed.noPacks })),
    mod_browse_lists: read("lists", () => ({ kinds: KINDS, categories: CATEGORIES, builds: BUILDS })),
    mod_browse_search: read("search", (a) => {
      const q = a.query as ModQuery;
      const got = page(mods().filter((m) => passes(m, q)).sort(order(q)), a.cursor, 20);
      if (typeof got === "string") return got;
      const { items, next } = got;
      return { mods: items.map(card), next, works: q.works && !seed.noKiln ? KILN : null };
    }),
    mod_browse_facets: read("facets", (a) => {
      const q = a.query as ModQuery;
      const count = (but: string, of: (m: MockMod) => string[]): FacetCount[] => {
        const n = new Map<string, number>();
        for (const m of mods().filter((x) => passes(x, q, but))) for (const x of of(m)) n.set(x, (n.get(x) ?? 0) + 1);
        return [...n].map(([x, c]) => ({ id: x, count: c }));
      };
      return { kinds: count("kind", (m) => m.kinds ?? ["kiln"]), sides: count("side", (m) => m.sides ?? ["client"]), categories: count("category", (m) => m.cats), builds: [], works: null };
    }),
    mod_browse_project: read("project", (a) => { const m = find(a.project); return m ? project(m) : "not-found"; }),
    mod_browse_versions: read("versions", (a) => { const m = find(a.project); if (!m) return "not-found"; const got = page(linesOf(m), a.cursor, 20);
      if (typeof got === "string") return got;
      const { items, next } = got; return { versions: items, next }; }),
    mod_browse_version: read("version", (a) => version(a.version)),
    mod_browse_changelogs: read("changelogs", (a) => {
      const m = find(a.project);
      if (!m) return "not-found";
      const got = page(linesOf(m), a.cursor, 5);
      if (typeof got === "string") return got;
      const { items, next } = got;
      return { entries: items.map((l) => ({ id: l.id, version: l.version, channel: l.channel, published: l.published, changelog: changes(m, l.version) })), next };
    }),
    mod_browse_packs: read("packs", (a) => {
      const q = a.query as PackQuery;
      const words = (q.q ?? "").toLowerCase();
      const all = (seed.empty ? [] : PACKS).filter((p) => (!words || `${p.title} ${p.summary} ${p.by}`.toLowerCase().includes(words)) && (!q.server || p.server) && (q.tags ?? []).every((x) => p.tags.includes(x))
        && (!q.size || (q.size === "lt10" ? p.mods.length < 10 : q.size === "10-30" ? p.mods.length >= 10 && p.mods.length <= 30 : p.mods.length > 30)))
        .sort((x, y) => ({ top: y.up - x.up, installs: y.installs - x.installs, updated: x.days - y.days, new: x.days - y.days })[q.sort ?? "top"]);
      const got = page(all, a.cursor, 12);
      if (typeof got === "string") return got;
      const { items, next } = got;
      return { packs: items.map(packCard), next };
    }),
    mod_browse_pack: read("pack", (a): Pack | Why => {
      const p = pack(a.pack);
      return p ? { ...packCard(p), newest: packVersions(p)[0], body: `## ${p.title}\n\n${p.summary}\n\nWe play it every Friday. It starts gently and stops being gentle on the third night.\n\n### Before you start\n\n- Start a **new world**\n- Agree on who cooks\n` } : "not-found";
    }),
    mod_browse_pack_versions: read("packVersions", (a) => { const p = pack(a.pack); return p ? packVersions(p) : "not-found"; }),
    mod_browse_check: read("check", () => ({ at: new Date().toISOString() })),
    mod_browse_marks: (a) => {
      const target = a.target as Target;
      return { target, kiln: seed.noKiln ? null : KILN, checkedAt: new Date().toISOString(), silent: seed.silent ?? null,
        marks: Object.fromEntries((a.projects as string[]).map((x) => { const m = find(x); return [x, m ? markOf(m, target) : null]; }).filter((x) => x[1])) };
    },
    mod_browse_pack_marks: () => ({}),
    mod_browse_pages: (a) => Object.fromEntries(MODS.flatMap((m) => { const k = markOf(m, a.target as Target); return k.have === "installed" ? k.keys.map((x) => [x, { project: id(m.slug), slug: m.slug, versionId: k.versionId }]) : []; })),
    mod_browse_install: async (a) => {
      await wait(seed.ms ?? 60);
      const m = find(a.project);
      const target = a.target as Target;
      if (seed.off) return { state: "failed", trouble: trouble(seed.off) };
      if (!m) return { state: "failed", trouble: trouble("not-found") };
      const now = going.get(`${key(target)} ${m.slug}`);
      if (now) return { state: "going", task: now.task };
      const line = a.version ? linesOf(m).find((l) => l.id === a.version) : null;
      const k = markOf(m, target);
      if (seed.have?.includes(m.slug)) return { state: "have" };
      if (seed.linked?.includes(m.slug)) {
        const v = line?.version ?? m.version;
        put.set(`${key(target)} ${m.slug}`, { have: "installed", version: v, versionId: mv(m.slug, v), from: null, on: k.on, update: v !== m.version && !a.stay, stays: !!a.stay, waiting: false, pack: null });
        return { state: "linked" };
      }
      const why: AskWhy | null = seed.ask?.[m.slug] ?? (line && k.have === "installed" && above(k.version!, line.version) ? "newer" : m.adult ? "adult" : k.kiln && !line ? "kiln" : k.have === "elsewhere" ? "elsewhere" : k.pack ? "pack" : m.needs?.length ? "also" : !line && m.files && k.have !== "installed" ? "files" : null);
      if (why) return { state: "ask", link: `kiln://crucible/mod/${m.slug}${line ? `/${line.id}` : ""}`, why };
      return { state: "going", task: install(m, target, line?.version ?? m.version, !!a.stay) };
    },
    mod_browse_going: () => [...going.values()].map((g) => ({ ...g, done: 0, total: 0 })),
  };
  if (typeof window !== "undefined")
    (window as unknown as { __kilnBrowseMock?: unknown }).__kilnBrowseMock = { calls: () => calls, set: (patch: BrowseSeed) => { seed = { ...seed, ...patch }; } };
  return overReal(Object.fromEntries(Object.entries(handlers).map(([command, f]) => [command, (a: Record<string, unknown>) => { calls.push({ command, args: JSON.parse(JSON.stringify(a ?? {})) as Record<string, unknown> }); return f(a); }])));
}

type Answers = Record<string, (a: Record<string, unknown>) => unknown>;
/** The run over the launcher's real commands and a site on this computer (tests/site-browse-real.spec.ts) answers in the
 *  mock's place, when the page has it. */
export const overReal = (handlers: Answers): Answers => Object.fromEntries(Object.entries(handlers).map(([command, f]) => [command, async (a: Record<string, unknown>) => {
  const real = typeof window === "undefined" ? undefined : (window as unknown as { __kilnBrowseReal?: (command: string, a: unknown) => Promise<{ ok: unknown } | { error: unknown }> }).__kilnBrowseReal;
  if (!real) return f(a);
  const said = await real(command, a ?? {});
  if ("error" in said) throw said.error;
  return said.ok;
}]));

/** The pack window's own read, for the packs of this mock: laid over the launcher's mock (../packMock.ts). */
export function packWindowMock(handlers: Record<string, (a: Record<string, unknown>) => unknown>): Record<string, (a: Record<string, unknown>) => unknown> {
  const base = handlers.crucible_open;
  if (!base) return {};
  return overReal({
    crucible_open: (a) => {
      const at = /^pv_browse(\d+)/.exec(String(a.target))?.[1];
      const p = at === undefined ? undefined : PACKS[Number(at)];
      if (!p) return base(a);
      // (any pack of the launcher's mock gives the shape: this one's name and mods go into it)
      const like = JSON.parse(JSON.stringify(base({ ...a, target: "pv_cinder3" }))) as import("../../../api/commands").CruciblePreview;
      const first = like.index.mods[0];
      const list = p.mods.map((s) => MODS.find((m) => m.slug === s)!).filter(Boolean);
      const mods = list.map((m) => ({ ...first, kind: (m.mod?.kind ?? (m.kinds?.[0] ?? "kiln")) as ModKind, id: m.mod?.id ?? m.slug, version: m.version, name: m.title, dep: "required" as const, credit: undefined, file: undefined,
        source: { type: "kiln.nexus", project: id(m.slug), version: mv(m.slug, m.version), sha256: "ab".repeat(32), size: 6_400_000 } }));
      return {
        ...like, pack: { ...like.pack, id: `pk_${p.slug.replace(/-/g, "")}`, slug: p.slug, title: p.title, summary: p.summary, owner: { id: `u_${p.by}`, name: p.by }, upvotes: p.up, installs: p.installs, mods: mods.length },
        version: { ...like.version, id: String(a.target), version: p.version }, index: { ...like.index, name: p.title, version: p.version, mods }, missing: mods.map((m) => ({ kind: m.kind, id: m.id, version: m.version, hash: m.hash })), present: [], code: [], optional: {},
        size: mods.length * 6_400_000, download: mods.length * 6_400_000,
        linked: { count: mods.length, download: mods.length * 6_400_000, missing: 0, fetches: true, pages: list.map((m) => ({ kind: (m.mod?.kind ?? (m.kinds?.[0] ?? "kiln")) as ModKind, id: m.mod?.id ?? m.slug, maker: m.by, page: `https://kiln.nexus/mods/${m.slug}`, ...(m.adult ? { adult: true } : {}) })) },
      };
    },
  });
}
