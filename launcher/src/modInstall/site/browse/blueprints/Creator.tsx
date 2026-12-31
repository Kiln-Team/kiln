import { useQuery } from "@tanstack/react-query";
import { useState } from "react";
import { useLocation } from "react-router-dom";
import { DeckSignIn } from "../../../../community/SignIn";
import { isDeckPath } from "../../../../deck/mode";
import { toKilnError } from "../../../../api/commands";
import { useCommunityUi } from "../../../../community/state";
import { useCrucibleStatus } from "../../../../crucible/state";
import { useT } from "../../../../i18n";
import { Button, Field, Spinner, TextArea, TextInput } from "../../../../ui";
import { useSiteT } from "../../words";
import { toggled } from "../state";
import * as api from "./api";
import { BlueprintModal, Facts, pngSrc, problem, read } from "./Shared";

interface Draft extends api.Preview { path: string }

export function Creator({ close, done }: { close: () => void; done: (row: api.Blueprint) => void }) {
  const st = useSiteT();
  const t = useT();
  const deck = isDeckPath(useLocation().pathname);
  const [qr, setQr] = useState(false);
  const signingIn = useCommunityUi((s) => !!s.signIn);
  const status = useCrucibleStatus();
  const account = useQuery({
    ...read, queryKey: ["blueprint-account", status.data?.signedIn, status.data?.account?.id],
    queryFn: api.account, gcTime: 0, enabled: !signingIn && !qr,
  });
  const me = account.data;
  const [draft, setDraft] = useState<Draft>();
  const [visibility, setVisibility] = useState<api.Visibility>("link");
  const [error, setError] = useState<unknown>(null);
  const [busy, setBusy] = useState<"file" | "picture" | "share" | null>(null);
  const ended = toKilnError(account.error ?? error).code === "auth_failed";
  const ready = account.isSuccess && !account.isFetching && !ended && !me?.banned;
  const allowed = ready && (visibility === "link" || me?.eligible);
  const valid = draft && draft.thumbnail && api.validName(draft.name) && api.validDescription(draft.description);
  const patch = (values: Partial<Draft>) => setDraft((was) => was ? { ...was, ...values } : undefined);
  const signedIn = () => {
    setError(null);
    void status.refetch();
    void account.refetch();
  };
  const signIn = () => deck ? setQr(true) : useCommunityUi.getState().openSignIn(false, signedIn);
  async function choose(what: "file" | "picture") {
    if (busy) return;
    setBusy(what); setError(null);
    try {
      const path = await api.choose(what === "file" ? "kschem" : "png", st(what === "file" ? "browse.blueprints.choose" : "browse.blueprints.png"));
      if (!path) return;
      if (what === "file") {
        setDraft(undefined);
        if (draft) setVisibility("link");
        setDraft({ ...await api.inspect(path), path });
      } else {
        patch({ thumbnail: await api.thumbnail(path) });
      }
    } catch (e) { setError(e); }
    finally { setBusy(null); }
  }
  async function share() {
    if (busy || !allowed || !valid || !draft?.thumbnail) return;
    setBusy("share"); setError(null);
    const { path, sha256, thumbnail, name, description, tags } = draft;
    try {
      done(await api.share({ path, sha256, thumbnail, name, description, tags, visibility, accountId: me?.id ?? null }));
    } catch (e) {
      setError(e);
      if (["auth_failed", "refused"].includes(toKilnError(e).code)) void account.refetch();
    } finally { setBusy(null); }
  }

  if (qr) return <DeckSignIn onClose={() => setQr(false)} onDone={signedIn} />;
  return <BlueprintModal open={!signingIn} onClose={close} locked={!!busy} title={st("browse.blueprints.share")} width={700} footer={<>
    <Button disabled={!!busy} onClick={close}>{t("common.cancel")}</Button>
    <Button variant="primary" data-testid="bp-submit" loading={busy === "share"} disabled={!!busy || !allowed || !valid} onClick={() => void share()}>
      {visibility === "public" ? t("studio.publish.go") : t("crucible.share.button")}
    </Button>
  </>}>
    <div className="k-bp-panel" data-testid="bp-creator">
      <div className="k-bp-line">
        <Button data-autofocus="" data-deck-autofocus="" data-testid="bp-file" disabled={!!busy} loading={busy === "file"} onClick={() => void choose("file")}>{st("browse.blueprints.choose")}</Button>
        <span className="k-hint">{draft?.path.split(/[\\/]/).pop() ?? "Kiln Shaper · .kschem · ≤ 8 MiB"}</span>
      </div>
      {draft && <div className="k-bp-fields">
        <div className="k-bp-panel">
          {draft.thumbnail && <img className="k-bp-preview" alt={st("browse.blueprints.png")} src={pngSrc(draft.thumbnail)} />}
          <Button size="s" data-testid="bp-png" disabled={!!busy} loading={busy === "picture"} onClick={() => void choose("picture")}>{st("browse.blueprints.png")}</Button>
          <p className="k-hint">{st("browse.blueprints.picture")}</p>
          <Facts row={draft} />
        </div>
        <div className="k-bp-panel">
          <Field label={t("studio.newName")} htmlFor="bp-name" error={!api.validName(draft.name) ? st("browse.blueprints.text") : undefined}>
            <TextInput id="bp-name" value={draft.name} maxLength={100} disabled={!!busy} onChange={(e) => patch({ name: e.target.value })} />
          </Field>
          <Field label={st("browse.blueprints.description")} htmlFor="bp-description" badges={draft.description.length + "/2000"}
            error={!api.validDescription(draft.description) ? st("browse.blueprints.text") : undefined}>
            <TextArea id="bp-description" value={draft.description} maxLength={2000} rows={3} disabled={!!busy} onChange={(e) => patch({ description: e.target.value })} />
          </Field>
          <Field label={st("browse.packs.tags")} badges={draft.tags.length + "/8"}>
            <div className="k-bw-tagcloud" role="group" aria-label={st("browse.packs.tags")}>
              {api.tags.map((tag) => <button type="button" key={tag} className="k-bw-chip" role="checkbox" aria-checked={draft.tags.includes(tag)}
                disabled={!!busy || (draft.tags.length >= 8 && !draft.tags.includes(tag))} onClick={() => patch({ tags: toggled(draft.tags, tag) })}>
                {st(`browse.blueprints.tag.t-${tag}`)}
              </button>)}
            </div>
          </Field>
        </div>
      </div>}
      <div className="k-bp-line" role="radiogroup" aria-label={t("studio.publish.visibility")}>
        {(["link", "public"] as const).map((v) =>
          <label key={v}><input type="radio" name="bp-visibility" value={v} checked={visibility === v}
            disabled={!!busy || (v === "public" && (!me?.eligible || me.banned))} onChange={() => setVisibility(v)} /> {v === "public" ? t("studio.state.public") : t("studio.state.link")}</label>)}
      </div>
      <div className="k-bp-line">
        {account.isFetching ? <Spinner /> : account.error ? <p role="alert">{problem(account.error)}</p> : me?.banned ? <p role="alert">{st("browse.blueprints.banned")}</p>
          : me ? <strong dir="auto">{st("browse.by", { name: me.name })}</strong> : <span>{st("browse.blueprints.anon")}</span>}
        {((account.isSuccess && !me) || ended) && <Button size="s" disabled={!!busy || account.isFetching} onClick={signIn}>{t("crucible.share.signIn")}</Button>}
        {(!me?.eligible || account.error) && <Button size="s" variant="ghost" disabled={!!busy || account.isFetching} onClick={() => void account.refetch()}>{t("studio.recheck")}</Button>}
      </div>
      {!me?.eligible && !me?.banned && <p className="k-hint">{st("browse.blueprints.gate")}</p>}
      <p className="k-hint">{st(visibility === "link" ? "browse.blueprints.unlisted" : "browse.blueprints.listed")}</p>
      <p className="k-hint">{st("browse.blueprints.original")}</p>
      {!!error && <p role="alert" className="k-error-text" ref={(el) => el?.scrollIntoView({ block: "nearest" })}>{problem(error)}</p>}
    </div>
  </BlueprintModal>;
}
