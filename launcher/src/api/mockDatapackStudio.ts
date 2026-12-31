// Browser fixture only. Real package bytes and reader compatibility are covered in kiln-manage.
import type { DatapackBase, DatapackDraft, DatapackProject, LintReport, StudioPickHit } from "./commands";

/** ?studio=...,baddraft: one draft on the shelf cannot be read. */
const isBroken = () => typeof location !== "undefined" && !!new URLSearchParams(location.search).get("studio")?.split(",").includes("baddraft");

type Args = Record<string, unknown>;
type Layer = { layer: Map<string, string> };
export function mockDatapackStudio(lint: (s: Layer) => LintReport, pick: (args: Args, s: Layer) => StudioPickHit[]) {
  const records = new Map<string, DatapackProject>();
  const files = new Map<string, string>();
  const broken = new Set(isBroken() ? ["f".repeat(32)] : []);
  let next = 0;
  const fail = (message: string): never => { throw { code: "invalid_argument", message }; };
  const layer = (draft: DatapackDraft) => ({ layer: new Map(Object.entries(draft.files)) });
  const read = (key: string) => records.get(key) ?? fail("Unknown draft");
  const current = (base: DatapackBase) => {
    const p = read(base.key);
    return p.base.revision === base.revision ? p : fail("Draft changed");
  };
  return {
    datapack_drafts: () => [...[...records.values()].reverse().map((p) => ({ key: p.base.key, details: p.draft.details, error: null })),
      ...[...broken].map((key) => ({ key, details: null, error: "expected value at line 1 column 1" }))],
    datapack_open: (a: Args) => {
      const p = read(String(a.key));
      return { ...p, lint: lint(layer(p.draft)) };
    },
    datapack_pick: (a: Args) => pick(a, layer(read(String(a.key)).draft)),
    datapack_save: (a: Args) => {
      const base = a.base as DatapackBase | null;
      if (base) current(base);
      const draft = structuredClone(a.draft as DatapackDraft);
      if (!/^v?\d+(\.\d+){0,2}([-+][a-z0-9.+-]+)?$/i.test(draft.details.version)) fail("Use a semantic version such as 1.2.3");
      const key = base?.key ?? String(++next).padStart(32, "0");
      const hasChanges = Object.values(draft.files).some((text) => /"(?!format"|comment")[^"]+"\s*:\s*[{[]/.test(text));
      const saved = { base: { key, revision: String(++next) }, draft, lint: lint(layer(draft)), hasChanges };
      records.set(key, saved);
      return saved;
    },
    datapack_delete: (a: Args) => {
      if (!broken.delete(String(a.key))) { read(String(a.key)); records.delete(String(a.key)); }
      return null;
    },
    datapack_export: (a: Args) => {
      const p = current(a.base as DatapackBase);
      if (!p.lint.ok || !p.hasChanges) fail("Invalid content");
      const file = a.outDir + "/" + p.draft.details.id + "-" + p.draft.details.version + ".kiln";
      const fingerprint = files.get(file);
      if (fingerprint && !a.replace) return { status: "exists", file, fingerprint };
      if (a.replace && a.replace !== fingerprint) fail("File changed");
      files.set(file, p.base.revision);
      return { status: "saved", file };
    },
  };
}
