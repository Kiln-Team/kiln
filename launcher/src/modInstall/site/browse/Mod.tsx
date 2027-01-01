// A mod's page in Browse: what it looks like, what it does, its versions and what changed, what it needs and what the
// checks found, and its add-ons. Every Install is about the place named at the top, as on the list.
import { useQueryClient } from "@tanstack/react-query";
import { ArrowLeft, BookOpen, Bug, Check, CircleCheck, Clock, Code2, ExternalLink, FilePlus2, Flag, Globe, HeartHandshake, MessageCircle, Package2, Scale, TriangleAlert, Users, type LucideIcon } from "lucide-react";
import { useEffect, useMemo, useState, type ReactNode } from "react";
import { Link, useLocation, useNavigate, useParams, useSearchParams } from "react-router-dom";
import { Button, fmtAgo, fmtBytes, fmtDay, Modal, Page, Skeleton, Tabs, Toggle } from "../../../ui";
import { useSiteT } from "../words";
import { bk, type Addon, type Dependency, type Mark, type ModVersion, type Project, type VersionLine } from "./api";
import { ReportBug } from "./ReportBug";
import { Checks } from "./Checks";
import { useAddons } from "./detail";
import { AdultChip, byName, CategoryChip, ChannelChip, Downloads, fileFacts, InstallButton, KindChip, PlacePicker, Stat, Upvotes } from "./parts";
import { Cover, ModIcon } from "./Picture";
import { PictureGrid, Viewer } from "./Pictures";
import { Markdown, openLink } from "./Markdown";
import { ModActions } from "./ModActions";
import { useInstall, usePress, usePressFeed, windowAsks } from "./press";
import { troubleOf, useChanges, useLists, useMarks, useMod, useMore, useOpen, usePlaces, placeKey, useVersion, useVersions, type Places } from "./state";
import { OldLine, TroublePanel } from "./Trouble";
import "./style.css";

/** Back to where this page was opened from: the list, another mod, or the Mods page. */
export function useBack() {
  const nav = useNavigate();
  const { key } = useLocation();
  return () => (key === "default" ? nav("/browse") : nav(-1));
}
export function BackRow({ places }: { places?: Places }) {
  const st = useSiteT();
  const back = useBack();
  return (
    <div className="k-bw-backrow">
      <button type="button" className="k-bw-back" onClick={back} data-testid="browse-back"><ArrowLeft aria-hidden /><span>{st("browse.back")}</span></button>
      <span className="k-spacer" />
      {places && <PlacePicker places={places} />}
    </div>
  );
}

export type ModTab = "about" | "addons" | "pictures" | "versions" | "changes";
const TABS: ModTab[] = ["about", "addons", "pictures", "versions", "changes"];

export default function ModPage() {
  const { slug = "" } = useParams();
  const st = useSiteT();
  const nav = useNavigate();
  const qc = useQueryClient();
  const places = usePlaces();
  usePressFeed();
  useOpen();
  const q = useMod(slug);
  const mod = q.data?.data;
  const target = places.now?.target ?? null;
  const ids = useMemo(() => (mod ? [[mod.id]] : []), [mod]);
  const marks = useMarks(ids, target, places.gameId);
  const mark = mod ? marks.of(mod.id) : undefined;
  const trouble = troubleOf(q);
  return (
    <Page fill className="k-bw-page k-bw-one">
      <BackRow places={places} />
      {trouble && !mod ? <TroublePanel trouble={trouble} busy={q.isFetching} retry={() => void q.refetch()} back={{ label: st("browse.toList"), go: () => nav("/browse") }} />
        : (
          <div className="k-bw-scroll k-bw-read-page" key={slug}>
            <OldLine of={q.data} busy={q.isFetching} retry={() => void qc.invalidateQueries({ queryKey: bk.all })} />
            {mod ? <Loaded mod={mod} mark={mark} known={marks.ready} places={places} /> : <Blank />}
          </div>
        )}
    </Page>
  );
}

const Blank = () => (
  <div className="k-bw-hero blank" aria-busy="true" data-testid="browse-waiting"><span className="k-bw-cover" /><div className="k-bw-hero-row"><span className="k-bw-icon" /><div className="k-bw-hero-text"><Skeleton lines={3} /></div></div></div>
);

function Loaded({ mod, mark, known, places }: { mod: Project; mark: Mark | undefined; known: boolean; places: Places }) {
  const st = useSiteT();
  const [params, setParams] = useSearchParams();
  const asked = params.get("tab") as ModTab | null;
  const addons = useAddons(mod, places);
  const empty: Partial<Record<ModTab, boolean>> = { pictures: !mod.images.length, addons: !addons.list.length };
  const tab: ModTab = asked && TABS.includes(asked) && !empty[asked] ? asked : "about";
  const show = (id: ModTab) => setParams(id === "about" ? {} : { tab: id }, { replace: true });
  const [viewing, setViewing] = useState<number | null>(null);
  const lists = useLists().data?.data;
  const latest = mod.latestRelease ?? mod.latestBeta;
  const version = useVersion(latest?.id ?? null);
  const by = byName(mod);
  const wide = mod.banner?.url ?? mod.images[0]?.url ?? mod.cover?.thumb ?? null;
  return (
    <>
      <header className="k-bw-hero" data-testid="browse-mod" data-mod={mod.slug}>
        <Cover id={mod.id} src={wide} icon={mod.icon} title={mod.title} eager />
        <div className="k-bw-hero-row">
          <ModIcon id={mod.id} src={mod.icon} title={mod.title} />
          <div className="k-bw-hero-text">
            {mod.addonOf && (
              <Link className="k-bw-addon-of" to={`/browse/mod/${encodeURIComponent(mod.addonOf.slug)}`} data-testid="browse-main">
                <ModIcon id={mod.addonOf.id} src={mod.addonOf.icon} title={mod.addonOf.title} /><span dir="auto">{st("browse.addons.for", { title: mod.addonOf.title })}</span>
              </Link>
            )}
            <h1 dir="auto">{mod.title}</h1>
            {by && <p className="k-bw-by" dir="auto">{st("browse.by", { name: by })}</p>}
            <p className="k-bw-lead" dir="auto">{mod.summary}</p>
            <span className="k-bw-tags">
              {mod.adult && <AdultChip />}
              {latest && <ChannelChip channel={latest.channel} />}
              {mod.categories.map((c) => <CategoryChip key={c} id={c} label={lists?.categories.find((x) => x.id === c)?.label ?? c} />)}
              {mod.kinds.map((k) => <KindChip key={k.id} kind={k} />)}
            </span>
          </div>
          <div className="k-bw-hero-side">
            <ModActions mod={mod} mark={mark} known={known} places={places} onVersions={() => show("versions")} />
            <span className="k-bw-stats"><Downloads n={mod.downloads} /><Upvotes n={mod.upvotes} /><Stat icon={Clock} value={fmtAgo(mod.updated)} words={st("browse.stat.updated", { when: fmtAgo(mod.updated) })} /></span>
          </div>
        </div>
      </header>
      <div className="k-bw-cols">
        <main className="k-bw-text">
          <Tabs aria-label={st("browse.mod.tabs")} value={tab} onChange={show} items={[
            { id: "about", label: st("browse.mod.tab.about") },
            ...(addons.list.length ? [{ id: "addons" as const, label: st("browse.mod.tab.addons"), count: addons.list.length }] : []),
            ...(mod.images.length ? [{ id: "pictures" as const, label: st("browse.mod.tab.pictures"), count: mod.images.length }] : []),
            { id: "versions", label: st("browse.mod.tab.versions") },
            { id: "changes", label: st("browse.mod.tab.changes") },
          ]} />
          <div role="tabpanel" className="k-bw-panel" data-testid={`browse-tab-${tab}`}>
            {tab === "about" && (mod.body.trim() ? <Markdown text={mod.body} pictures={mod.images} /> : <p className="k-bw-note">{st("browse.mod.noText")}</p>)}
            {tab === "addons" && <Addons mod={mod} addons={addons} places={places} />}
            {tab === "pictures" && <PictureGrid pictures={mod.images} onOpen={setViewing} />}
            {tab === "versions" && <Versions key={places.now && placeKey(places.now.target)} mod={mod} mark={mark} places={places} />}
            {tab === "changes" && <Changes mod={mod} />}
          </div>
        </main>
        <Side mod={mod} installed={mark?.have === "installed" ? mark.version : null} version={version.data?.data} trouble={version.isError} />
      </div>
      {viewing !== null && <Viewer pictures={mod.images} at={viewing} onMove={setViewing} onClose={() => setViewing(null)} />}
    </>
  );
}

// ---------------------------------------------------------------- add-ons

function Addons({ mod, addons: { list, marks }, places }: { mod: Project; addons: ReturnType<typeof useAddons>; places: Places }) {
  const st = useSiteT();
  return (
    <>
      <p className="k-bw-note k-bw-addons-lead" dir="auto">{st("browse.addons.lead", { title: mod.title })}</p>
      <ul className="k-bw-addons">{list.map((a) => (
        <AddonRow key={a.id} addon={a} button={<InstallButton mod={a} mark={places.loading ? undefined : marks.of(a.id)} known={marks.ready && !places.loading} place={places.now} gameId={places.gameId} />} />
      ))}</ul>
    </>
  );
}
function AddonRow({ addon: a, button }: { addon: Addon; button: ReactNode }) {
  const st = useSiteT();
  const by = byName(a);
  return (
    <li data-testid="browse-addon" data-mod={a.slug}>
      <ModIcon id={a.id} src={a.icon} title={a.title} />
      <div className="k-bw-addon-text">
        <h3><Link to={`/browse/mod/${encodeURIComponent(a.slug)}`} dir="auto">{a.title}</Link>{a.adult && <AdultChip />}<ChannelChip channel={a.version.channel} /></h3>
        {a.summary && <p dir="auto">{a.summary}</p>}
        <span className="k-bw-version-facts">
          <span dir="ltr">{a.version.version}</span>
          {a.version.size !== null && <span>{fmtBytes(a.version.size)}</span>}
          {by && <span dir="auto">{st("browse.by", { name: by })}</span>}
        </span>
      </div>
      {button}
    </li>
  );
}

// ---------------------------------------------------------------- versions

function Versions({ mod, mark, places }: { mod: Project; mark: Mark | undefined; places: Places }) {
  const st = useSiteT();
  const target = places.now?.target ?? null;
  const q = useVersions(mod.id, target, places.gameId, !places.loading);
  const more = useMore(bk.versions(mod.id, target), q);
  const [older, setOlder] = useState<VersionLine | null>(null);
  const lines = q.data?.pages.flatMap((p) => p.data.versions) ?? [];
  const trouble = troubleOf(q);
  // The newest version that fits may itself be a downgrade from the site's offer.
  const newest = lines.find((l) => l.id === mark?.offer?.versionId) ?? lines.find((l) => l.channel === "release") ?? lines[0];
  if (trouble && !lines.length) return <TroublePanel trouble={trouble} busy={q.isFetching} retry={() => void q.refetch()} />;
  if (!lines.length) return q.isSuccess ? <p className="k-bw-note">{st("browse.mod.noVersion")}</p> : <Skeleton lines={5} height={44} />;
  return (
    <>
      <OldLine of={q.data?.pages.find((p) => p.asOf)} busy={q.isFetching} retry={() => void q.refetch()} />
      <ul className="k-bw-versions">
        {lines.map((l) => {
          const here = mark?.versionId === l.id && mark.have === "installed";
          return (
            <li key={l.id} data-testid="browse-version" data-version={l.version} data-here={here ? "" : undefined} data-fit={l.fit}>
              <div className="k-bw-version-name"><b dir="ltr">{l.version}</b><ChannelChip channel={l.channel} /></div>
              <div className="k-bw-version-facts">
                <span title={l.published ? fmtDay(l.published) : undefined}>{l.published ? fmtDay(l.published) : ""}</span>
                {l.api && <span>{st("browse.version.api", { version: l.api })}</span>}
                <span>{fmtBytes(l.size)}</span>
                <Downloads n={l.downloads} />
              </div>
              <span className={`k-bw-fit ${l.fit}`}>
                {l.fit === "compatible" ? <><CircleCheck aria-hidden />{st("browse.version.fits")}</> : l.fit === "incompatible" ? <><TriangleAlert aria-hidden />{st("browse.version.fitsNot")}</> : st("browse.version.fitsUnknown")}
              </span>
              <VersionButton mod={mod} line={l} here={here} places={places} newest={newest} asks={windowAsks(mark, lines, l)} onOlder={() => setOlder(l)} />
            </li>
          );
        })}
      </ul>
      {q.hasNextPage && <div className="k-bw-end"><Button loading={q.isFetching} onClick={more.go}>{st("browse.more")}</Button></div>}
      {more.failed && <p className="k-bw-note" role="alert">{st("browse.moreFailed")}</p>}
      {older && newest && <Older mod={mod} line={older} newest={newest.version} places={places} onClose={() => setOlder(null)} />}
    </>
  );
}

/** `asks`: the install window opens for it and asks about staying (./press.ts windowAsks). */
function VersionButton({ mod, line, newest, here, places, asks, onOlder }: { mod: Project; line: VersionLine; newest: VersionLine; here: boolean; places: Places; asks: boolean; onOlder: () => void }) {
  const st = useSiteT();
  const install = useInstall();
  const press = usePress(places.now?.target ?? null, mod.id);
  if (here) return <span className="k-btn k-btn-s k-bw-do is-installed"><Check aria-hidden />{st("browse.version.here")}</span>;
  const place = places.now;
  return (
    <Button size="s" disabled={!place || !!press} aria-label={st("browse.version.installAria", { name: mod.title, version: line.version })} data-testid="browse-version-do"
      onClick={() => {
        if (line.id === newest.id) void install(place!, places.gameId, mod, { version: line.id });
        else if (asks) void install(place!, places.gameId, mod, { version: line.id, older: { version: line.version, newest: newest.version, stay: false } });
        else onOlder();
      }}>
      {st("browse.do.install")}
    </Button>
  );
}

/** An older version: it is only kept from updating when the player says so. */
function Older({ mod, line, newest, places, onClose }: { mod: Project; line: VersionLine; newest: string; places: Places; onClose: () => void }) {
  const st = useSiteT();
  const install = useInstall();
  const [stay, setStay] = useState(false);
  const place = places.now;
  if (!place) return null;
  return (
    <Modal open onClose={onClose} width={500} title={st("browse.older.title", { version: line.version })}
      footer={<><Button onClick={onClose}>{st("browse.older.cancel")}</Button><Button variant="primary" data-autofocus data-testid="browse-older-go" onClick={() => { onClose(); void install(place, places.gameId, mod, { version: line.id, older: { version: line.version, newest, stay } }); }}>{st("browse.older.go", { version: line.version })}</Button></>}>
      <p>{st("browse.older.text", { name: mod.title, place: place.name, version: line.version, newest })}</p>
      <div className="k-bw-switches"><Toggle checked={stay} onChange={setStay} label={st("browse.older.stay")} hint={stay ? st("browse.older.stayOn") : st("browse.older.stayOff", { newest })} /></div>
    </Modal>
  );
}

// ---------------------------------------------------------------- changelog

function Changes({ mod }: { mod: Project }) {
  const st = useSiteT();
  const q = useChanges(mod.id, true);
  const more = useMore(bk.changelogs(mod.id), q);
  const list = q.data?.pages.flatMap((p) => p.data.entries) ?? [];
  const trouble = troubleOf(q);
  if (trouble && !list.length) return <TroublePanel trouble={trouble} busy={q.isFetching} retry={() => void q.refetch()} />;
  if (!list.length) return q.isSuccess ? <p className="k-bw-note">{st("browse.mod.noVersion")}</p> : <Skeleton lines={5} />;
  return (
    <>
      <OldLine of={q.data?.pages.find((p) => p.asOf)} busy={q.isFetching} retry={() => void q.refetch()} />
      <ol className="k-bw-changes">
        {list.map((c) => (
          <li key={c.id} data-testid="browse-change">
            <h3><span dir="ltr">{c.version}</span><ChannelChip channel={c.channel} />{c.published && <time dateTime={c.published}>{fmtDay(c.published)}</time>}</h3>
            {c.changelog?.trim() ? <Markdown text={c.changelog} /> : <p className="k-bw-note">{c.changelog === null ? st("browse.change.unread") : st("browse.change.none")}</p>}
          </li>
        ))}
      </ol>
      {q.hasNextPage && <div className="k-bw-end"><Button loading={q.isFetching} onClick={more.go}>{st("browse.more")}</Button></div>}
      {more.failed && <p className="k-bw-note" role="alert">{st("browse.moreFailed")}</p>}
    </>
  );
}

// ---------------------------------------------------------------- beside it

const LINK: Record<string, LucideIcon> = { homepage: Globe, source: Code2, issues: Bug, wiki: BookOpen, discord: MessageCircle, donate: HeartHandshake };

const Fact = ({ name, children }: { name: string; children: ReactNode }) => <div><dt>{name}</dt><dd>{children}</dd></div>;

function Side({ mod, installed, version, trouble }: { mod: Project; installed: string | null; version: ModVersion | undefined; trouble: boolean }) {
  const st = useSiteT();
  const latest = mod.latestRelease ?? mod.latestBeta;
  const builds = useLists().data?.data.builds ?? [];
  const deps = version?.deps ?? [];
  const optional = version?.files.filter((f) => f.role === "optional") ?? [];
  const links = Object.entries(mod.links).filter((x): x is [string, string] => !!x[1]);
  const size = version?.files.filter((f) => f.role === "primary").reduce((n, f) => n + f.size, 0) ?? 0;
  const [now, setNow] = useState(false);
  // (the page is read first; what stands beside it may come a moment later without a jump)
  useEffect(() => { const timer = setTimeout(() => setNow(true), 250); return () => clearTimeout(timer); }, []);
  return (
    <aside className="k-bw-side" aria-label={st("browse.mod.aside")}>
      {!version && !trouble && now && <section><Skeleton lines={3} /></section>}
      {deps.length > 0 && (
        <section data-testid="browse-needs"><h2>{st("browse.mod.needs")}</h2>
          <ul className="k-bw-deps">{deps.map((d) => <Needs key={`${d.type} ${d.kind}/${d.mod}`} dep={d} />)}</ul>
        </section>
      )}
      {optional.length > 0 && (
        <section data-testid="browse-files"><h2>{st("install.optional.title")}</h2>
          <ul className="k-bw-deps">{optional.map((f, i) => (
            <li key={i}><FilePlus2 aria-hidden /><span><span dir="auto">{f.title ?? f.name}</span>
              {f.about && <small dir="auto">{f.about}</small>}<small>{fileFacts(st, f)}</small></span></li>
          ))}</ul>
        </section>
      )}
      {version && <section><h2>{st("install.checks.title")}</h2><Checks version={version} /></section>}
      <section><h2>{st("browse.mod.details")}</h2>
        <dl className="k-bw-facts">
          <Fact name={st("browse.mod.runsOn")}>{mod.sides.map((s) => st(`browse.side.${s}`)).join(", ")}</Fact>
          {latest && <Fact name={st("browse.mod.version")}><span dir="ltr">{latest.version}</span></Fact>}
          {latest?.api && <Fact name={st("browse.mod.api")}><span dir="ltr">{latest.api}</span></Fact>}
          {!!latest?.builds.length && <Fact name={st("browse.mod.builds")}>{latest.builds.slice(0, 3).map((b) => builds.find((x) => x.id === b)?.label ?? b).join(", ")}</Fact>}
          {size > 0 && <Fact name={st("browse.mod.size")}>{fmtBytes(size)}</Fact>}
          {mod.published && <Fact name={st("browse.mod.published")}>{fmtDay(mod.published)}</Fact>}
          <Fact name={st("browse.mod.updated")}>{fmtDay(mod.updated)}</Fact>
          <Fact name={st("browse.mod.licence")}>{mod.licence.url ? <button type="button" className="k-link" onClick={() => openLink(mod.licence.url)}><Scale aria-hidden />{mod.licence.name}</button> : mod.licence.name}</Fact>
        </dl>
      </section>
      {mod.members.length > 0 && (
        <section><h2>{st("browse.mod.makers")}</h2>
          <ul className="k-bw-makers">{mod.members.map((m) => <li key={m.user.id}><Users aria-hidden /><span dir="auto">{m.user.name}</span>{m.credit && <small dir="auto">{m.credit}</small>}</li>)}</ul>
        </section>
      )}
      <section><h2>{st("browse.mod.links")}</h2>
        <ul className="k-bw-links">
          <ReportBug key={mod.id} mod={mod} installed={installed} />
          {links.map(([id, url]) => { const Icon = LINK[id] ?? ExternalLink; return <li key={id}><button type="button" className="k-link" title={url} onClick={() => openLink(url)}><Icon aria-hidden />{Object.hasOwn(LINK, id) ? st(`browse.link.${id}`) : id}</button></li>; })}
          <li><button type="button" className="k-link" onClick={() => openLink(mod.page)} data-testid="browse-site"><ExternalLink aria-hidden />{st("browse.mod.open")}</button></li>
          <li><button type="button" className="k-link" title={st("browse.mod.reportHint")} onClick={() => openLink(mod.page)} data-testid="browse-report"><Flag aria-hidden />{st("browse.mod.report")}</button></li>
        </ul>
      </section>
    </aside>
  );
}

function Needs({ dep }: { dep: Dependency }) {
  const st = useSiteT();
  const word = dep.type === "required" ? null : dep.type === "optional" ? st("browse.need.optional") : dep.type === "incompatible" ? st("browse.need.not") : dep.type;
  return (
    <li data-type={dep.type}>
      <Package2 aria-hidden />
      <span>
        {dep.project ? <Link to={`/browse/mod/${encodeURIComponent(dep.project.slug)}`} dir="auto">{dep.project.title}</Link>
          : dep.external ? <button type="button" className="k-link" title={dep.external.url} onClick={() => openLink(dep.external!.url)}><span dir="auto">{dep.external.name}</span><ExternalLink aria-hidden /></button>
            : <span dir="auto">{dep.name}</span>}
        <small>{[word, dep.range && dep.range !== "*" ? dep.range : null, dep.external ? st("browse.need.byHand") : !dep.project ? st("browse.need.gone") : dep.type === "required" ? st("browse.need.along") : null].filter(Boolean).join(" · ")}</small>
        {dep.note && <small dir="auto">{dep.note}</small>}
      </span>
    </li>
  );
}
