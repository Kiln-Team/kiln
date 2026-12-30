import { useState } from "react";
import { useQuery, useQueryClient } from "@tanstack/react-query";
import { Link, useNavigate } from "react-router-dom";
import { datapackDelete, datapackDrafts, toKilnError } from "../../api/commands";
import { useT } from "../../i18n";
import { Banner, Button, ConfirmDanger, Spinner, toast } from "../../ui";
import { useDrafts } from "../data/store";
import "./datapack.css";

export const shelfKey = ["datapack_drafts"] as const;
export const draftUrl = (key: string) => "/studio?datapack=" + encodeURIComponent(key);

/** Moves one draft to the backups, with its unsaved edits. `name` and `word` are its file for one that cannot be read. */
export function DeleteDraft({ draftKey, name, word, onClose, onDeleted }: {
  draftKey: string; name: string; word: string; onClose: () => void; onDeleted?: () => void;
}) {
  const t = useT();
  const qc = useQueryClient();
  return <ConfirmDanger open title={t("studio.deleteTitle", { name })} message={t("studio.datapack.deleteText")} word={word} relaxable
    action={t("common.delete")} onClose={onClose} onConfirm={async () => {
      try { await datapackDelete(draftKey); } catch (e) { toast.error(e); throw e; }
      const { by, set } = useDrafts.getState();
      for (const key of Object.keys(by)) if (key.startsWith("datapack:" + draftKey + ":")) set(key, null);
      void qc.invalidateQueries({ queryKey: shelfKey });
      onDeleted?.();
    }} />;
}

export function DatapackShelf() {
  const t = useT();
  const nav = useNavigate();
  const [unreadable, setUnreadable] = useState<string | null>(null);
  const list = useQuery({ queryKey: shelfKey, queryFn: datapackDrafts, retry: false });
  return (
    <section className="kst-section kdp-shelf" aria-labelledby="kdp-drafts">
      <div className="kst-row kst-between">
        <div>
          <h2 className="kst-h3" id="kdp-drafts">{t("studio.datapack.title")}</h2>
          <p className="kst-p kst-dim">{t("studio.datapack.lead")}</p>
        </div>
        <Button onClick={() => nav(draftUrl("new"))} data-testid="datapack-new">{t("studio.datapack.new")}</Button>
      </div>
      {list.isLoading && <Spinner />}
      {list.error && <Banner tone="err" title={t("studio.datapack.openFailed")}
        actions={<Button size="s" onClick={() => void list.refetch()}>{t("common.retry")}</Button>}>{toKilnError(list.error).message}</Banner>}
      {!!list.data?.length && <ul className="kst-packs" data-testid="datapack-drafts">
        {list.data.map(({ key, details, error }) => (
          <li key={key}>
            {details ? <Link to={draftUrl(key)} className="kst-pack" data-testid={"datapack-draft-" + key}>
              <span className="kst-pack-text">
                <span className="kst-pack-name">{details.name}</span>
                <span className="kst-pack-sub">{details.id} · {details.version} · {details.author}</span>
              </span>
            </Link> : <Banner tone="err" title={t("studio.datapack.openFailed")}
              actions={<Button size="s" data-testid="datapack-delete-broken" onClick={() => setUnreadable(key)}>{t("common.delete")}</Button>}>{key}.json · {error}</Banner>}
          </li>
        ))}
      </ul>}
      {unreadable && <DeleteDraft draftKey={unreadable} name={unreadable + ".json"} word={unreadable} onClose={() => setUnreadable(null)} />}
    </section>
  );
}
