import { useInfiniteQuery, useQuery, useQueryClient } from "@tanstack/react-query";
import { useState } from "react";
import { copyText } from "../../../../crucible/state";
import { useT } from "../../../../i18n";
import { Button, Field, Spinner, TextInput, fmtAgo, toast } from "../../../../ui";
import { useSiteT } from "../../words";
import { openLink } from "../Markdown";
import { Downloads, Upvotes } from "../parts";
import { useBrowse, useMore } from "../state";
import * as api from "./api";
import { Creator } from "./Creator";
import { BlueprintPicture, BlueprintModal, Facts, problem, read } from "./Shared";
import "./blueprints.css";

export function useGallery() {
  const { blueprintQ, blueprintSort, blueprintTag } = useBrowse();
  const words = blueprintQ.trim();
  const key = ["blueprints", words, blueprintTag, blueprintSort];
  const list = useInfiniteQuery({
    ...read, queryKey: key, initialPageParam: 1, staleTime: 60_000, gcTime: 30 * 60_000,
    queryFn: ({ pageParam }) => api.list(words, blueprintTag, blueprintSort, pageParam),
    getNextPageParam: (last) => last.more && last.page < 50 ? last.page + 1 : undefined,
  });
  const more = useMore(key, list);
  const rows = new Map<string, api.Blueprint>();
  for (const page of list.data?.pages ?? []) {
    for (const row of page.blueprints) if (row.visibility === "public") rows.set(row.code, row);
  }
  return { id: JSON.stringify(key), list, more, rows: [...rows.values()] };
}

function Tags({ row }: { row: api.Blueprint }) {
  const st = useSiteT();
  return <span className="k-bw-tags">{row.tags.map((tag) => <span key={tag} className="k-bw-chip">{st(`browse.blueprints.tag.t-${tag}`)}</span>)}</span>;
}

export function BlueprintTile({ row, open }: { row: api.Blueprint; open: () => void }) {
  const st = useSiteT();
  return <article className="k-bw-card k-bp-card" data-testid="bp-card" data-code={row.code}>
    <BlueprintPicture row={row} />
    <div className="k-bw-card-body">
      <h3 className="k-bw-name" dir="auto"><button type="button" data-open={row.code} onClick={open}>{row.name}</button></h3>
      <p className="k-bw-by who"><span className="k-bw-maker" dir="auto">{st("browse.by", { name: row.author.name })}</span><span>· {fmtAgo(row.updated)}</span></p>
      <p className="k-bw-sum" dir="auto">{row.description}</p>
      <Tags row={row} />
    </div>
    <div className="k-bw-card-foot">
      <span className="k-bw-stats"><Downloads n={row.downloads} /><Upvotes n={row.upvotes} /></span>
      <span className="k-bw-chip strong">{row.size.join(" × ")}</span>
    </div>
  </article>;
}

export type WindowOf = null | "share" | "code" | { code: string; shared?: api.Blueprint };
export function BlueprintWindows({ show, setShow }: { show: WindowOf; setShow: (value: WindowOf) => void }) {
  const qc = useQueryClient();
  const close = () => setShow(null);
  if (!show) return null;
  if (show === "share") return <Creator close={close} done={(shared) => {
    if (shared.visibility === "public") void qc.invalidateQueries({ queryKey: ["blueprints"] });
    setShow({ code: shared.code, shared });
  }} />;
  if (show === "code") return <OpenCode close={close} open={(code) => setShow({ code })} />;
  return <Details key={show.code} code={show.code} shared={show.shared} close={close} />;
}

function OpenCode({ close, open }: { close: () => void; open: (code: string) => void }) {
  const st = useSiteT();
  const t = useT();
  const [value, setValue] = useState("");
  const code = api.parseCode(value);
  return <BlueprintModal open title={st("browse.blueprints.code")} onClose={close} footer={<>
    <Button onClick={close}>{t("common.cancel")}</Button>
    <Button variant="primary" disabled={!code} type="submit" form="bp-open">{t("common.open")}</Button>
  </>}>
    <form id="bp-open" onSubmit={(e) => { e.preventDefault(); if (code) open(code); }}>
      <Field htmlFor="bp-input" label={t("crucible.code.hint")} error={value && !code ? st("browse.blueprints.badCode") : undefined}>
        <TextInput id="bp-input" data-autofocus="" data-deck-autofocus="" value={value} placeholder="KS-7H2K-9M3P" maxLength={160} autoComplete="off" spellCheck={false}
          onChange={(e) => setValue(e.target.value)} />
      </Field>
    </form>
  </BlueprintModal>;
}

function Details({ code, shared, close }: { code: string; shared?: api.Blueprint; close: () => void }) {
  const t = useT();
  const st = useSiteT();
  const qc = useQueryClient();
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const [saved, setSaved] = useState("");
  const [confirm, setConfirm] = useState(false);
  const query = useQuery({ queryKey: ["blueprint", code], queryFn: () => api.detail(code), ...read, gcTime: 0, enabled: !shared });
  const row = shared ?? query.data;
  // A named share belongs to the account that made it, whichever computer it was made on.
  const account = useQuery({ queryKey: ["blueprint-account", "details"], queryFn: api.account, ...read, staleTime: 60_000, enabled: !!row?.author.id });
  const mine = !!row && (row.localOwner || (!!row.author.id && account.data?.id === row.author.id));
  const url = api.shareUrl(code);
  const copy = async (value: string, what: string) => {
    if (await copyText(value)) toast.ok(what);
    else toast.info(t("crucible.share.noClipboard"));
  };
  const save = async () => {
    if (busy || !row) return;
    setBusy(true); setError(""); setSaved("");
    try {
      const path = await api.save(row, st("browse.blueprints.save"));
      if (path) setSaved(path);
    } catch (e) { setError(problem(e)); }
    finally { setBusy(false); }
  };
  const remove = async () => {
    setError(""); setBusy(true);
    try {
      await api.unshare(code);
      qc.removeQueries({ queryKey: ["blueprint-image", code] });
      if (row?.visibility === "public") void qc.invalidateQueries({ queryKey: ["blueprints"] });
      close();
    } catch (e) { setError(problem(e)); setBusy(false); }
  };
  return <BlueprintModal open title={shared ? t("crucible.share.sharedTitle", { name: shared.name }) : row?.name ?? code} width={660} locked={busy}
    onClose={close} footer={confirm ? <>
      <Button disabled={busy} onClick={() => setConfirm(false)}>{t("common.cancel")}</Button>
      <Button variant="danger" loading={busy} onClick={() => void remove()}>{t("common.delete")}</Button>
    </> : <>
      <Button disabled={busy} onClick={close}>{t("common.close")}</Button>
      {row && <Button variant="primary" loading={busy} data-testid="bp-save" onClick={() => void save()}>{st("browse.blueprints.save")}</Button>}
    </>}>
    <div className="k-bp-panel" data-testid="bp-details">
      {!row ? query.error ? <>
        <p role="alert">{problem(query.error)}</p>
        <Button loading={query.isFetching} onClick={() => void query.refetch()}>{t("common.retry")}</Button>
      </> : <Spinner /> : confirm ? <p>{st("browse.blueprints.delete", { name: row.name })}</p> : <>
        <BlueprintPicture row={row} full />
        <div className="k-bp-line">
          <strong dir="auto">{st("browse.by", { name: row.author.name })}</strong>
          <span className="k-bw-chip strong">{row.visibility === "public" ? t("studio.state.public") : t("studio.state.link")}</span>
          <span className="k-bw-stats"><Downloads n={row.downloads} /><Upvotes n={row.upvotes} /></span>
        </div>
        <Facts row={row} />
        {row.description && <p dir="auto" className="k-bp-description">{row.description}</p>}
        <Tags row={row} />
        {row.visibility === "link" && <p className="k-hint">{st("browse.blueprints.unlisted")}</p>}
        <div className="k-bp-line">
          <code data-testid="bp-result-code">{code}</code>
          <Button size="s" onClick={() => void copy(code, t("crucible.share.codeCopied"))}>{t("common.copy")}</Button>
          <Button size="s" onClick={() => void copy(url, t("crucible.share.linkCopied"))}>{t("crucible.share.copyLink")}</Button>
          <button type="button" className="k-link" onClick={() => openLink(url)}>{st("browse.blueprints.site")}</button>
          {mine && <Button size="s" variant="danger" onClick={() => setConfirm(true)}>{t("common.delete")}</Button>}
        </div>
        {saved && <p role="status" className="k-hint">{t("crucible.save.done", { name: saved })}</p>}
      </>}
      {error && <p className="k-error-text" role="alert">{error}</p>}
    </div>
  </BlueprintModal>;
}
