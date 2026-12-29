// "Is this mod the one on kiln.nexus?": one list with switches, asked once per download. The answer is kept; a yes means
// its updates come from there, and never by themselves when only the name matched. Both looks.
import { useQueryClient } from "@tanstack/react-query";
import { useState } from "react";
import { useT } from "../../i18n";
import { checkNow } from "../../shell/modUpdates";
import { Button, Toggle, toast } from "../../ui";
import * as api from "../api";
import { keyOf } from "../api";
import { closeWindow, refresh, type Win } from "../flows";
import { Frame } from "../Frame";
import { AdultChip } from "./browse/Adult";
import type { Question } from "./types";
import { useSiteT } from "./words";
import "./style.css";

const keyFor = (q: Question) => keyOf(q.libraryRef);

export function MatchWindow({ win }: { win: Extract<Win, { kind: "match" }> }) {
  const t = useT();
  const site = useSiteT();
  const qc = useQueryClient();
  const { at, questions } = win;
  // the same file is on already; a name alone is for the player to say
  const [on, setOn] = useState<Record<string, boolean>>(() => Object.fromEntries(questions.map((q) => [keyFor(q), q.file !== null])));
  const [saving, setSaving] = useState(false);

  const save = async () => {
    if (saving) return;
    setSaving(true);
    try {
      for (const q of questions) await api.match(q.libraryRef.kind, q.libraryRef.id, on[keyFor(q)]);
    } catch (e) {
      toast.error(e, site("match.failed"));
      setSaving(false);
      return;
    }
    closeWindow();
    await refresh(qc, at.profile).catch(() => {});
    const yes = questions.filter((q) => on[keyFor(q)]).flatMap((q) => q.mods);
    if (yes.length) await checkNow(qc, yes);
  };

  return (
    <Frame onClose={closeWindow} title={site("match.title")} width={600} backLabel={site("match.later")}
      footer={<>
        {/* (the start: saving takes kiln.nexus as the source of what is switched on) */}
        <Button variant="ghost" data-deck-autofocus="" onClick={closeWindow}>{site("match.later")}</Button>
        <Button variant="primary" data-testid="site-save" loading={saving} onClick={() => void save()}>{site("match.save")}</Button>
      </>}>
      <div className="k-mi" data-testid="site-match">
        <p>{site("match.intro")}</p>
        <ul className="k-mi-list">
          {questions.map((q) => (
            <li key={keyFor(q)} className="k-mi-item choose" data-testid="site-question">
              <Toggle checked={on[keyFor(q)]} aria-label={site("match.use", { name: q.names.join(", ") })} onChange={(yes) => setOn((was) => ({ ...was, [keyFor(q)]: yes }))} />
              <div className="k-mi-mods">
                <p className="k-mi-line"><strong><bdi>{q.names.join(", ")}</bdi></strong><code className="k-mono"><bdi>{q.libraryRef.version}</bdi></code>{q.adult && <> <AdultChip /></>}</p>
                <p className="k-hint">{site(q.file !== null ? "match.sameFile" : "match.sameName")}</p>
              </div>
            </li>
          ))}
        </ul>
        <p className="k-hint">{site("match.privacy")}</p>
        {questions.length === 0 && <p>{t("modInstall.window.nothing")}</p>}
      </div>
    </Frame>
  );
}
