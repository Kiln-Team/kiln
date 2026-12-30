import { useQuery } from "@tanstack/react-query";
import { Link, useNavigate } from "react-router-dom";
import { datapackDrafts, toKilnError } from "../../api/commands";
import { useT } from "../../i18n";
import { Banner, Button, Spinner } from "../../ui";
import "./datapack.css";

export const shelfKey = ["datapack_drafts"] as const;
export const draftUrl = (key: string) => "/studio?datapack=" + encodeURIComponent(key);

export function DatapackShelf() {
  const t = useT();
  const nav = useNavigate();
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
            </Link> : <Banner tone="err" title={t("studio.datapack.openFailed")}>{key}.json · {error}</Banner>}
          </li>
        ))}
      </ul>}
    </section>
  );
}
