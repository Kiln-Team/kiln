// A modpack's page in Browse: its picture and text, the mods in it, its versions. Install opens the launcher's own pack
// window (../../../crucible/Preview.tsx), which plans and installs every pack.
import { useQuery, useQueryClient } from "@tanstack/react-query";
import { ChevronDown, Clock, Download, ExternalLink, Package, PackageCheck, Server } from "lucide-react";
import { useNavigate, useParams, useSearchParams } from "react-router-dom";
import { crucibleOpen, type PackMod } from "../../../api/commands";
import { useCrucibleUi } from "../../../crucible/state";
import { Button, fmtAgo, fmtBytes, fmtDay, Page, Skeleton, Tabs } from "../../../ui";
import { useSiteT } from "../words";
import { AdultChip } from "./Adult";
import { bk, type Pack } from "./api";
import { KindGlyph } from "./glyphs";
import { Markdown, openLink } from "./Markdown";
import { BackRow } from "./Mod";
import { Downloads, PlaceMark, Stat, Upvotes } from "./parts";
import { ModIcon, PackPicture } from "./Picture";
import { PopMenu } from "./PopMenu";
import { placeKey, troubleOf, usePack, usePackMarks, usePackVersions, usePlaces } from "./state";
import { OldLine, TroublePanel } from "./Trouble";
import "./style.css";

type PackTab = "about" | "mods" | "versions";
/** How many of its mods stand beside the text; the Mods tab has them all. */
const FEW = 5;

export default function PackPage() {
  const { slug = "" } = useParams();
  const st = useSiteT();
  const nav = useNavigate();
  const qc = useQueryClient();
  const q = usePack(slug);
  const pack = q.data?.data;
  const trouble = troubleOf(q);
  return (
    <Page fill className="k-bw-page k-bw-one">
      <BackRow />
      {trouble && !pack ? <TroublePanel trouble={trouble} busy={q.isFetching} retry={() => void q.refetch()} back={{ label: st("browse.toList"), go: () => nav("/browse") }} />
        : (
          <div className="k-bw-scroll k-bw-read-page" key={slug}>
            <OldLine of={q.data} busy={q.isFetching} retry={() => void qc.invalidateQueries({ queryKey: bk.all })} />
            {pack ? <Loaded pack={pack} /> : <div className="k-bw-hero blank" aria-busy="true" data-testid="browse-waiting"><span className="k-bw-cover" /><div className="k-bw-hero-row"><span className="k-bw-icon" /><div className="k-bw-hero-text"><Skeleton lines={3} /></div></div></div>}
          </div>
        )}
    </Page>
  );
}

/** What the pack window reads of a pack: the names of its mods, their makers and pages. */
export function usePackInside(pack: Pack | undefined) {
  const { gameId } = usePlaces();
  const latest = pack?.latest ?? null;
  return useQuery({ queryKey: ["mod_browse", "pack-inside", latest, gameId], enabled: !!latest, queryFn: () => crucibleOpen(latest!, gameId), staleTime: 60_000, retry: false, refetchOnWindowFocus: false });
}

/** The pack window, for its newest version. */
export const openPack = (pack: Pick<Pack, "latest">) => { if (pack.latest) useCrucibleUi.getState().openPreview({ kind: "crucible", target: pack.latest }); };

function Loaded({ pack }: { pack: Pack }) {
  const st = useSiteT();
  const nav = useNavigate();
  const [params, setParams] = useSearchParams();
  const asked = params.get("tab");
  const tab: PackTab = asked === "mods" || asked === "versions" ? asked : "about";
  const inside = usePackInside(pack);
  const versions = usePackVersions(pack.id, tab === "versions");
  const mine = usePackMarks().data?.[pack.id]?.[0];
  const mods = inside.data?.index.mods ?? [];
  const row = (m: PackMod) => {
    // (a linked mod has its page here; a carried one is only named)
    const page = m.source?.project ?? null;
    const said = inside.data?.linked?.pages?.find((p) => p.kind === m.kind && p.id === m.id);
    const by = m.credit?.author ?? said?.maker ?? null;
    const name = m.name ?? m.id;
    const body = (
      <>
        <ModIcon id={`${m.kind}/${m.id}`} src={null} title={name} />
        <span><b dir="auto">{name}</b><small dir="auto">{[m.version, by, m.dep === "optional" ? st("browse.need.optional") : null].filter(Boolean).join(" · ")}</small></span>
        {said?.adult && <AdultChip />}
        <KindGlyph kind={m.kind} />
      </>
    );
    return <li key={`${m.kind}/${m.id}`} data-testid="browse-pack-mod">{page ? <button type="button" onClick={() => nav(`/browse/mod/${encodeURIComponent(page)}`)}>{body}</button> : <div>{body}</div>}</li>;
  };
  const show = (id: PackTab) => setParams(id === "about" ? {} : { tab: id }, { replace: true });
  const servers = usePlaces().servers.filter((s) => s.folder);
  const list = (n?: number) => inside.isError ? <p className="k-bw-note">{st("browse.packs.modsUnread")}</p> : !inside.data ? <Skeleton lines={4} height={40} /> : <ul className="k-bw-inside">{(n ? mods.slice(0, n) : mods).map(row)}</ul>;
  return (
    <>
      <header className="k-bw-hero pack" data-testid="browse-pack-page" data-pack={pack.slug}>
        <span className="k-bw-packart" aria-hidden><PackPicture id={pack.id} src={pack.icon} className="glow" eager /></span>
        <div className="k-bw-hero-row">
          <PackPicture id={pack.id} src={pack.icon} eager />
          <div className="k-bw-hero-text">
            <h1 dir="auto">{pack.title}</h1>
            {pack.owner && <p className="k-bw-by" dir="auto">{st("browse.by", { name: pack.owner.name })}</p>}
            <p className="k-bw-lead" dir="auto">{pack.summary}</p>
            <span className="k-bw-tags">
              <span className="k-bw-chip strong"><Package aria-hidden />{st("browse.packs.mods", { count: pack.mods })}</span>
              {pack.serverPack && <span className="k-bw-chip" title={st("browse.packs.serverHint")}><Server aria-hidden />{st("browse.packs.withServer")}</span>}
              {pack.tags.map((x) => <span key={x} className="k-bw-chip">{x}</span>)}
            </span>
          </div>
          <div className="k-bw-hero-side">
            {mine ? <span className="k-btn k-btn-l k-bw-do is-installed" title={st("browse.packs.haveHint", { name: mine.name })}><PackageCheck aria-hidden />{st("browse.packs.have")}</span>
              : <Button variant="primary" size="l" className="k-bw-do" disabled={!pack.latest} onClick={() => openPack(pack)} data-testid="browse-pack-do"><Download aria-hidden />{st("browse.packs.install")}</Button>}
            {(mine || (pack.serverPack && pack.latest && servers.length > 0)) && (
              <span className="k-bw-mine">
                {mine && <Button size="s" onClick={() => nav("/profiles")}>{st("browse.packs.showProfile")}</Button>}
                {pack.serverPack && pack.latest && servers.length > 0 && (
                  <PopMenu label={st("browse.packs.putServer")} align="right" testId="browse-pack-servers"
                    trigger={(p) => <button type="button" className="k-btn k-btn-s" data-testid="browse-pack-server" {...p}><Server aria-hidden />{st("browse.packs.putServer")}<ChevronDown aria-hidden /></button>}
                    groups={[{ items: servers.map((s) => ({ key: placeKey(s.target), icon: <PlaceMark place={s} />, label: s.name, onSelect: () => nav(`/servers/${encodeURIComponent(s.target.id)}/mods?pack=${encodeURIComponent(pack.latest!)}`) })) }]} />
                )}
              </span>
            )}
            <span className="k-bw-stats"><Upvotes n={pack.upvotes} /><Downloads n={pack.installs} /><Stat icon={Clock} value={fmtAgo(pack.updated)} words={st("browse.stat.updated", { when: fmtAgo(pack.updated) })} /></span>
            <small className="k-bw-note">{st("browse.packs.newProfile")}</small>
          </div>
        </div>
      </header>
      <div className="k-bw-cols">
        <main className="k-bw-text">
          <Tabs aria-label={st("browse.mod.tabs")} value={tab} onChange={show} items={[
            { id: "about", label: st("browse.mod.tab.about") }, { id: "mods", label: st("browse.tabs.mods"), count: pack.mods }, { id: "versions", label: st("browse.mod.tab.versions") }]} />
          <div role="tabpanel" className="k-bw-panel" data-testid={`browse-tab-${tab}`}>
            {tab === "about" && (pack.body.trim() ? <Markdown text={pack.body} /> : <p className="k-bw-note">{st("browse.mod.noText")}</p>)}
            {tab === "mods" && list()}
            {tab === "versions" && <OldLine of={versions.data} busy={versions.isFetching} retry={() => void versions.refetch()} />}
            {tab === "versions" && (
              versions.data ? (
                <ul className="k-bw-versions packs">
                  {versions.data.data.map((v) => (
                    <li key={v.id} data-testid="browse-pack-version">
                      <div className="k-bw-version-name"><b dir="ltr">{v.version}</b></div>
                      <div className="k-bw-version-facts">{v.published && <span>{fmtDay(v.published)}</span>}<span>{fmtBytes(v.size)}</span><Downloads n={v.installs} /></div>
                      {v.changes && <div className="k-bw-version-changes"><Markdown text={v.changes} /></div>}
                    </li>
                  ))}
                </ul>
              ) : troubleOf(versions) ? <TroublePanel trouble={troubleOf(versions)!} busy={versions.isFetching} retry={() => void versions.refetch()} /> : <Skeleton lines={4} height={44} />
            )}
          </div>
        </main>
        <aside className="k-bw-side" aria-label={st("browse.mod.aside")}>
          {tab !== "mods" && <section><h2>{st("browse.packs.inside")}</h2>{list(FEW)}{mods.length > FEW && <button type="button" className="k-link k-bw-all" onClick={() => show("mods")} data-testid="browse-pack-all">{st("browse.packs.all", { count: mods.length })}</button>}</section>}
          <section><h2>{st("browse.mod.details")}</h2>
            <dl className="k-bw-facts">
              {pack.newest && <div><dt>{st("browse.mod.version")}</dt><dd dir="ltr">{pack.newest.version}</dd></div>}
              {pack.newest && <div><dt>{st("browse.mod.size")}</dt><dd>{fmtBytes(pack.newest.size)}</dd></div>}
              <div><dt>{st("browse.mod.published")}</dt><dd>{fmtDay(pack.created)}</dd></div>
              <div><dt>{st("browse.mod.updated")}</dt><dd>{fmtDay(pack.updated)}</dd></div>
            </dl>
          </section>
          <section><h2>{st("browse.mod.links")}</h2><ul className="k-bw-links"><li><button type="button" className="k-link" onClick={() => openLink(pack.page)}><ExternalLink aria-hidden />{st("browse.mod.open")}</button></li></ul></section>
        </aside>
      </div>
    </>
  );
}
