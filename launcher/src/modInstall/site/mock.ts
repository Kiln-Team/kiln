// kiln.nexus in the browser mock (../mock.ts): what it says of mods, the mods it asks about, and which new versions are
// its own. A test sets a case as `window.__kilnInstallSeed.site`.
import type { ModKind, Profile } from "../../api/commands";
import type { Group } from "../api";
import type { SiteNote, SiteSaid, Together, WithFiles } from "./types";

export interface SiteSeed {
  /** `version`: said only while the profile has it. */
  notes?: (Partial<SiteNote> & { key: string })[];
  /** `with`: the download's other mods. */
  questions?: { key: string; name: string; version: string; sameFile?: boolean; adult?: boolean; with?: { key: string; name: string }[] }[];
  downloads?: Together[];
  /** The mods whose version has optional files. */
  optional?: WithFiles[];
  /** Mods (keys) whose new version comes from kiln.nexus. `late`: the first plan does not know of the new owner yet;
   *  `gone`: the new version no longer has it, so it goes. */
  from?: Record<string, { ownerChanged?: boolean; late?: boolean; sameSource?: boolean; beta?: boolean; brings?: Group["brings"]; leaves?: Group["leaves"]; gone?: boolean }>;
}

const parts = (key: string): [ModKind, string] => [key.slice(0, key.indexOf("/")) as ModKind, key.slice(key.indexOf("/") + 1)];

export function siteMock(seed: SiteSeed = {}) {
  const answered = new Set<string>();
  const seen = new Set<string>();
  const said = (p: Profile): SiteSaid => ({
    notes: (seed.notes ?? []).flatMap(({ key, ...n }) => {
      const [kind, id] = parts(key);
      const m = p.mods[kind]?.find((x) => x.id === id);
      if (!m || (n.version && n.version !== m.version)) return [];
      return [{ kind, id, name: id, version: m.version, pulled: null, gone: false, outdated: false, ownerChanged: false, goBack: null, with: [], pageUrl: null, ...n }];
    }),
    questions: (seed.questions ?? []).filter((q) => !answered.has(q.key)).map((q) => {
      const [kind, id] = parts(q.key);
      const all = [q, ...(q.with ?? [])];
      return { libraryRef: { kind, id, version: q.version, hash: `mock:${id}` }, name: q.name, project: `p-${id}`, owner: null,
        file: q.sameFile ? { versionId: `v-${id}`, version: q.version, sha256: "" } : null, names: all.map((m) => m.name), mods: all.map((m) => m.key), adult: !!q.adult };
    }),
    downloads: seed.downloads ?? [],
    optional: seed.optional ?? [],
  });
  const planned = (g: Group): Group => {
    const of = g.mods.flatMap((m) => seed.from?.[`${m.kind}/${m.id}`] ?? []);
    if (!of.length) return g;
    const gone = g.mods.filter((m) => seed.from?.[`${m.kind}/${m.id}`]?.gone);
    return {
      ...g,
      mods: g.mods.filter((m) => !gone.includes(m)).map((m) => {
        const key = `${m.kind}/${m.id}`;
        const f = seed.from?.[key];
        if (!f) return m;
        const known = !f.late || seen.has(key);
        seen.add(key);
        return { ...m, source: { provider: "catalog", ownerChanged: !!f.ownerChanged && known, sameSource: f.sameSource ?? true, beta: !!f.beta } };
      }),
      brings: of.flatMap((f) => f.brings ?? []),
      leaves: [...of.flatMap((f) => f.leaves ?? []), ...gone.map(({ kind, id, name }) => ({ kind, id, name }))],
    };
  };
  const match = (a: Record<string, unknown>) => { answered.add(`${a.kind as string}/${a.id as string}`); return true; };
  /** The mods (keys) a choice about one counts for. */
  const chosenWith = (key: string) => seed.downloads?.find((d) => d.mods.includes(key))?.mods ?? [key];
  return { said, planned, match, chosenWith };
}
