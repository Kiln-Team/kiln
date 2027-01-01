// The optional files of a version in its install window: one tick each, for every place it goes into. What a tick changes besides (a
// file it needs, a copy it takes the place of) stands under it. The title and the line are the author's own words.
import { useT } from "../../i18n";
import { fmtBytes } from "../../ui";
import type { OptionalFile } from "./install";
import { useSiteT } from "./words";

export function OptionalFiles({ files, on, differ = [], busy, onPress, onPage }: {
  files: OptionalFile[]; on: readonly string[];
  /** Files that only some of the places have: neither ticked nor not, until the player says it. */
  differ?: readonly string[];
  busy: boolean; onPress: (id: string) => void;
  /** The version has files Kiln does not install: opens the mod's page, where they are. */
  onPage?: () => void;
}) {
  const t = useT();
  const s = useSiteT();
  const titleOf = (id: string) => files.find((f) => f.id === id)?.title;
  return (
    <section data-testid="mi-optional">
      {files.length > 0 && (
        <>
          <h3 className="k-mi-head" id="mi-optional">{s("install.optional.title")}</h3>
          <ul className="k-mi-files" aria-labelledby="mi-optional">
            {files.map((f) => {
              const ticked = on.includes(f.id);
              const some = differ.includes(f.id);
              const needs = f.needs.flatMap((id) => titleOf(id) ?? []);
              return (
                <li key={f.id}>
                  <label className="k-mi-file" data-testid="mi-file" data-deck-row="">
                    {/* (one that can't go there can still be taken away) */}
                    <input type="checkbox" className="k-check" checked={ticked && !some} ref={(el) => { if (el) el.indeterminate = some; }} disabled={busy || (!!f.cannot && !ticked)} onChange={() => onPress(f.id)} />
                    <span className="k-mi-file-text">
                      <span><bdi className="k-mi-file-title">{f.title}</bdi> <span className="k-hint k-mi-file-size">{fmtBytes(f.size)}</span></span>
                      {f.about && <span className="k-hint" dir="auto">{f.about}</span>}
                      {needs.length > 0 && <span className="k-hint">{s("install.optional.needs", { names: needs.join(", ") })}</span>}
                      {!f.cannot && f.instead.map((i) => (
                        <span key={i.name} className="k-mi-note warn">{s(`install.optional.${i.from}`, { name: i.name, version: i.version })}</span>
                      ))}
                      {f.cannot && <span className="k-mi-note warn">{s(f.cannot.row === "older-kiln" ? "install.optional.olderKiln" : "install.optional.newerKiln")}</span>}
                    </span>
                  </label>
                </li>
              );
            })}
          </ul>
          {differ.length > 0 && <p className="k-hint" data-testid="mi-files-differ">{s("install.optional.differ", { names: differ.flatMap((id) => titleOf(id) ?? []).join(", ") })}</p>}
        </>
      )}
      {onPage && (
        <p className="k-hint" data-testid="mi-by-hand">{s("install.optional.byHand")}{" "}
          <button type="button" className="k-link" onClick={onPage}>{t("modInstall.openPage")}</button></p>
      )}
    </section>
  );
}
