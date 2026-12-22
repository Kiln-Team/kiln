// kiln.nexus in the browser mock (../mock.ts): what it says of mods, the mods it asks about, and which new versions are
// its own. A test sets a case as `window.__kilnInstallSeed.site`.
import type { ModKind, Profile } from "../../api/commands";
import type { Group } from "../api";
import type { SiteNote, SiteSaid } from "./types";

export interface SiteSeed {
  /** `version`: said only while the profile has it. */
  notes?: (Partial<SiteNote> & { key: string })[];
  questions?: { key: string; name: string; version: string; sameFile?: boolean }[];
  /** Mods (keys) whose new version comes from kiln.nexus. */
  from?: Record<string, { ownerChanged?: boolean; sameSource?: boolean; beta?: boolean; brings?: Group["brings"]; leaves?: Group["leaves"] }>;
}

const parts = (key: string): [ModKind, string] => [key.slice(0, key.indexOf("/")) as ModKind, key.slice(key.indexOf("/") + 1)];

export function siteMock(seed: SiteSeed = {}) {
  const answered = new Set<string>();
  const said = (p: Profile): SiteSaid => ({
    notes: (seed.notes ?? []).flatMap(({ key, ...n }) => {
      const [kind, id] = parts(key);
      const m = p.mods[kind]?.find((x) => x.id === id);
      if (!m || (n.version && n.version !== m.version)) return [];
      return [{ kind, id, name: id, version: m.version, pulled: false, gone: false, outdated: false, ownerChanged: false, goBack: null, with: [], pageUrl: null, ...n }];
    }),
    questions: (seed.questions ?? []).filter((q) => !answered.has(q.key)).map((q) => {
      const [kind, id] = parts(q.key);
      return { libraryRef: { kind, id, version: q.version, hash: `mock:${id}` }, name: q.name, project: `p-${id}`, versionId: q.sameFile ? `v-${id}` : null, version: q.sameFile ? q.version : null };
    }),
  });
  const planned = (g: Group): Group => {
    const of = g.mods.flatMap((m) => seed.from?.[`${m.kind}/${m.id}`] ?? []);
    if (!of.length) return g;
    return {
      ...g,
      mods: g.mods.map((m) => {
        const f = seed.from?.[`${m.kind}/${m.id}`];
        return f ? { ...m, source: { provider: "catalog", ownerChanged: !!f.ownerChanged, sameSource: f.sameSource ?? true, beta: !!f.beta } } : m;
      }),
      brings: of.flatMap((f) => f.brings ?? []),
      leaves: of.flatMap((f) => f.leaves ?? []),
    };
  };
  const match = (a: Record<string, unknown>) => { answered.add(`${a.kind as string}/${a.id as string}`); return true; };
  return { said, planned, match };
}
