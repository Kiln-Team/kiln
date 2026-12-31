// What the checks found about a version, in the words of the install window (../InstallWindow.tsx): findings, never a verdict.
import { useSiteT } from "../words";
import type { ModVersion } from "./api";

/** The findings Kiln has words for; another one shows the site's own label. */
const FACTS = ["network", "process", "registry", "native-code", "scripts", "files-outside", "programs"];
export function findings(st: (key: string) => string, v: Pick<ModVersion, "checks" | "review">): { id: string; text: string; names: string[] }[] {
  const { checks: c, review: r } = v;
  return [
    ...(c.noCode ? [{ id: "no-code", text: st("install.checks.noCode"), names: [] }] : []),
    ...r.facts.map((f) => ({ id: f.id, text: FACTS.includes(f.id) ? st(`install.fact.${f.id}`) : f.label, names: f.names })),
    ...(!c.complete ? [{ id: "incomplete", text: st("install.checks.incomplete"), names: [] }] : []),
    ...(!c.ok ? [{ id: "failed", text: st("install.checks.failed"), names: [] }] : []),
    ...(!r.facts.length && !c.noCode && c.complete && c.ok ? [{ id: "nothing", text: st("install.checks.nothing"), names: [] }] : []),
  ];
}
export function Checks({ version }: { version: ModVersion }) {
  const st = useSiteT();
  return (
    <ul className="k-bw-found" data-testid="browse-checks">
      {findings(st, version).map((f) => <li key={f.id} data-fact={f.id}><span dir="auto">{f.text}</span>{f.names.length > 0 && <small dir="ltr">{f.names.join(", ")}</small>}</li>)}
    </ul>
  );
}
