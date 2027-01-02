// Browse on the Steam Deck: the same questions, marks and installs as the desktop's pages (./state.ts, ./press.ts), as one
// grid of big pictures and a page per mod or modpack. Mods go to a profile: that UI has no server pages.
import { Check, Download, EyeOff, Layers, Package, Search, SlidersHorizontal, ThumbsUp, Users, ArrowUpDown } from "lucide-react";
import { useEffect, useMemo, useRef, useState, type ReactNode } from "react";
import { useNavigate, useParams, useSearchParams } from "react-router-dom";
import { useCrucibleOn } from "../../../crucible/state";
import { BlueprintWindows, useGallery, type WindowOf } from "./blueprints/Gallery";
import { BlueprintPicture, problem } from "./blueprints/Shared";
import { tags as blueprintTags, type Sort as BlueprintSort } from "./blueprints/api";
import { taskCancel } from "../../../api/commands";
import { focusEl } from "../../../deck/focus";
import type { DeckAction } from "../../../deck/layers";
import { DeckButton, Dialog, Row, Screen, Word } from "../../../deck/ui";
import { fmtAgo, fmtBytes, fmtDay, toast } from "../../../ui";
import { useDescribedInstallProgress } from "../InstallActivity";
import { useSiteT } from "../words";
import type { Dependency, Mark, ModCard, Pack, PackCard, Project, VersionLine } from "./api";
import { bk } from "./api";
import { findings } from "./Checks";
import { categoryIcon, KindGlyph, SIDE_ICON } from "./glyphs";
import { Markdown } from "./Markdown";
import { ReportBug } from "./ReportBug";
import { DeckMine } from "./Mine";
import { copyDetails, hasCopy, useAddons, useCurrentCopy } from "./detail";
import { openPack, usePackInside } from "./Pack";
import { byName, doWords, fileFacts, many, PlaceMark, short } from "./parts";
import { GalleryMedia, MediaMark } from "./GalleryMedia";
import { Cover, Img, ModIcon, PackPicture } from "./Picture";
import { useInstall, usePress, usePressFeed, windowAsks } from "./press";
import {
  clearedFilters, modQuery, opened, PACK_SORTS, packQuery, places as scrolls, placeKey, sortOf, SORTS, toggled, troubleOf, useBrowse, useChanges, useFacets, useLists, useMarks, useMod, useMods, useOpen, usePack, usePackList, usePackMarks,
  useAutoMore, useMore, usePlaces, useVersion, useVersions, type Place, type Places, type Said,
} from "./state";
import { categoryName, kindName } from "./siteNames";
import { troubleWords, useLeft } from "./Trouble";
import "./style.css";

type T = ReturnType<typeof useSiteT>;

/** What happened, and Try again: in place of a list or a page. */
function Failed({ trouble, busy, retry }: { trouble: NonNullable<ReturnType<typeof troubleOf>>; busy: boolean; retry: () => void }) {
  const st = useSiteT();
  const left = useLeft(trouble);
  const { title, text } = troubleWords(trouble, left);
  const gone = ["not-found", "gone", "update-kiln"].includes(trouble.why);
  const box = useRef<HTMLDivElement>(null);
  // it comes when the screen has long given its first button the cursor: that goes to Try again, unless a dialog is open
  useEffect(() => {
    const again = box.current?.querySelector<HTMLElement>("button:not(:disabled)");
    if (again && !again.closest("[inert]")) focusEl(again);
  }, [left > 0]);
  return (
    <div ref={box} className="deck-bw-state" role="status" data-testid="browse-trouble" data-why={trouble.why}>
      <h2>{title}</h2><p className="deck-note">{text}</p>
      {!gone && <DeckButton id="bw-again" primary autoFocus disabled={busy || left > 0} onClick={retry}>{st("browse.trouble.again")}</DeckButton>}
    </div>
  );
}
function Old({ of }: { of: Said<unknown> | undefined }) {
  const st = useSiteT();
  if (!of?.asOf) return null;
  return <p className="deck-note" role="status" data-testid="browse-old">{st("browse.old", { why: of.trouble ? troubleWords(of.trouble).title : "", when: fmtAgo(of.asOf) })}</p>;
}

/** The state of a mod for the picked profile as one word: on a card, and beside a version. */
function State({ mod, mark, place }: { mod: Pick<ModCard, "id">; mark: Mark | undefined; place: Place | null }) {
  const st = useSiteT();
  const press = usePress(place?.target ?? null, mod.id);
  if (!place) return null;
  if (press) return <Word tone="ember">{press.progress ? st("browse.do.goingPct", { pct: Math.round(press.progress * 100) }) : st("browse.do.going")}</Word>;
  if (!mark) return null;
  const { state, words } = doWords(st, mark, place);
  if (state === "install" || state === "add") return null;
  return <Word tone={state === "installed" || state === "elsewhere" ? "ok" : state === "update" || state === "waiting" ? "ember" : "warn"}>{words}</Word>;
}

// ---------------------------------------------------------------- the list

type Ask = "filters" | "sort" | "place" | "search" | null;

export default function DeckBrowse() {
  const blueprints = useCrucibleOn();
  const selected = useBrowse((s) => s.tab);
  return blueprints && selected === "blueprints" ? <DeckBlueprints /> : <DeckCatalog blueprints={blueprints} />;
}

function DeckCatalog({ blueprints }: { blueprints: boolean }) {
  const st = useSiteT();
  const nav = useNavigate();
  const places = usePlaces(true);
  const open = useOpen();
  usePressFeed();
  const { tab, q, sort, filters, packQ, packSort, packFilters, set } = useBrowse();
  const [ask, setAsk] = useState<Ask>(null);
  const packs = tab === "packs";
  const words = packs ? packQ : q;
  const target = places.now?.target ?? null;
  const query = useMemo(() => modQuery({ q, sort, filters }), [q, sort, filters]);
  const pq = useMemo(() => packQuery({ packQ, packSort, packFilters }), [packQ, packSort, packFilters]);
  const ready = open.isSuccess && !places.loading;
  const mods = useMods(query, target, places.gameId, ready && !packs);
  const packList = usePackList(pq, open.isSuccess && packs);
  const moreMods = useMore(bk.search(query, query.works ? target : null), mods);
  const morePacks = useMore(bk.packs(pq), packList);
  const pages = useMemo(() => mods.data?.pages.map((p) => p.data.mods) ?? [], [mods.data]);
  const marks = useMarks(pages, target, places.gameId);
  const have = usePackMarks().data;
  const list = packs ? packList : mods;
  const trouble = troubleOf(open) ?? (list.data ? null : troubleOf(list));
  const all = useMemo(() => [...new Map(pages.flat().map((m) => [m.id, m])).values()], [pages]);
  const hidden = (m: ModCard) => filters.hideHave && ["installed", "elsewhere"].includes(marks.of(m.id)?.have ?? "");
  const packCards = packList.data?.pages.flatMap((p) => p.data.packs) ?? [];
  const sortWord = packs ? st(`browse.packs.sort.${packSort}`) : st(`browse.sort.${sortOf({ sort, q })}`);
  const on = packs ? packFilters.tags.length + (packFilters.size ? 1 : 0) + (packFilters.server ? 1 : 0)
    : filters.kind.length + filters.category.length + (filters.side ? 1 : 0) + [filters.hideHave, filters.hideAdult].filter(Boolean).length;
  const actions: DeckAction[] = [
    { button: "x", label: st("browse.deck.search"), run: () => setAsk("search") },
    { button: "y", label: st("browse.filter.title"), run: () => setAsk("filters") },
  ];
  const say = [places.now && !packs ? `${st("browse.place.word")} ${places.now.name}` : null, sortWord, words.trim() ? `“${words.trim()}”` : null].filter(Boolean).join(" · ");
  const id = JSON.stringify(packs ? pq : query);
  // back from a page: the list where it was
  const box = useRef<HTMLDivElement>(null);
  const count = packs ? packCards.length : all.filter((m) => !hidden(m)).length;
  const placed = useRef(false);
  useEffect(() => {
    if (placed.current || !count || !box.current) return;
    placed.current = true;
    box.current.scrollTop = scrolls.get(`deck ${id}`) ?? 0;
  }, [count, id]);
  return (
    <Screen name="browse" title={st("browse.title")} say={say} actions={actions}>
      <div className="deck-places deck-bw-bar">
        <DeckButton id="bw-mods" pressed={!packs} onClick={() => set({ tab: "mods" })}>{st("browse.tabs.mods")}</DeckButton>
        <DeckButton id="bw-packs" pressed={packs} onClick={() => set({ tab: "packs" })}>{st("browse.tabs.packs")}</DeckButton>
        {blueprints && <DeckButton id="bw-blueprints" pressed={false} onClick={() => set({ tab: "blueprints" })}>{st("browse.tabs.blueprints")}</DeckButton>}
        <span className="deck-bw-gap" />
        <DeckButton id="bw-search" onClick={() => setAsk("search")}><Search aria-hidden />{words.trim() || st("browse.deck.search")}</DeckButton>
        <DeckButton id="bw-filters" onClick={() => setAsk("filters")}><SlidersHorizontal aria-hidden />{st("browse.filter.title")}{on > 0 && <b className="deck-bw-n">{on}</b>}</DeckButton>
        <DeckButton id="bw-sort" onClick={() => setAsk("sort")} aria-label={`${st("browse.sort.label")}: ${sortWord}`}><ArrowUpDown aria-hidden />{sortWord}</DeckButton>
        {!packs && places.now && <DeckButton id="bw-place" onClick={() => setAsk("place")} aria-label={st("browse.place.aria", { name: places.now.name })}><PlaceMark place={places.now} /><span className="deck-bw-clip">{places.now.name}</span></DeckButton>}
      </div>
      {trouble ? <Failed trouble={trouble} busy={open.isFetching || list.isFetching} retry={() => { void open.refetch(); if (open.isSuccess) void list.refetch(); }} /> : (
        <div ref={box} className="deck-scroll deck-bw-scroll" data-testid="browse-list" onScroll={(e) => scrolls.set(`deck ${id}`, e.currentTarget.scrollTop)}>
          <Old of={list.data?.pages.find((p) => p.asOf)} />
          {!packs && marks.silent && <p className="deck-note">{st("browse.place.silent", { place: places.now?.name ?? "" })}</p>}
          <div className="deck-bw-cards" aria-busy={!list.data || undefined}>
            {!list.data ? Array.from({ length: 6 }, (_, i) => <span key={i} className="deck-bw-card blank" aria-hidden><span className="k-bw-cover" /></span>)
              : packs ? packCards.map((p) => <PackCardButton key={p.id} pack={p} mine={!!have?.[p.id]?.length} open={() => { opened.slug = p.slug; nav(`/deck/browse/pack/${encodeURIComponent(p.slug)}`); }} />)
                : all.map((m) => <CardButton hidden={hidden(m)} key={m.id} mod={m} end={<State mod={m} mark={marks.of(m.id)} place={places.now} />} open={() => { opened.slug = m.slug; nav(`/deck/browse/mod/${encodeURIComponent(m.slug)}`); }} />)}
          </div>
          {list.data && !count && !list.hasNextPage && <p className="deck-note" data-testid="browse-nothing">{words.trim() ? st(packs ? "browse.packs.nothingWords" : "browse.nothing.words", { q: words.trim() }) : st(packs ? "browse.packs.nothing" : "browse.nothing.filters")}</p>}
          {list.hasNextPage && <More manual={!packs && filters.hideHave} busy={list.isFetching} failed={(packs ? morePacks : moreMods).failed} go={(packs ? morePacks : moreMods).go} box={box} />}
        </div>
      )}
      {ask === "search" && <SearchDialog value={words} onClose={() => setAsk(null)} onGo={(v) => { set(packs ? { packQ: v } : { q: v }); setAsk(null); }} />}
      {ask === "sort" && <Choose title={st("browse.sort.label")} onClose={() => setAsk(null)} value={packs ? packSort : sortOf({ sort, q })}
        options={(packs ? PACK_SORTS : SORTS.filter((s) => s !== "relevance" || q.trim())).map((s) => ({ id: s, label: st(packs ? `browse.packs.sort.${s}` : `browse.sort.${s}`) }))}
        onPick={(s) => { set(packs ? { packSort: s as typeof packSort } : { sort: s as typeof sort }); setAsk(null); }} />}
      {ask === "place" && <PlaceDialog places={places} onClose={() => setAsk(null)} />}
      {ask === "filters" && (packs ? <PackFilterDialog tags={[...new Set(packCards.flatMap((p) => p.tags))].slice(0, 12)} onClose={() => setAsk(null)} /> : <FilterDialog places={places} onClose={() => setAsk(null)} />)}
    </Screen>
  );
}

/** The next page comes by itself near the end; the button is for whoever gets there first, and the only way once one did
 *  not come (`failed`). */
function More({ manual, busy, failed, go, box }: { manual: boolean; busy: boolean; failed: boolean; go: () => void; box: React.RefObject<HTMLDivElement | null> }) {
  const st = useSiteT();
  const end = useRef<HTMLDivElement>(null);
  useAutoMore(box, end, !busy && !failed && !manual, go);
  return <div ref={end} className="deck-bw-more">{failed && <p className="deck-note" role="alert">{st("browse.moreFailed")}</p>}<DeckButton id="bw-more" disabled={busy} onClick={go}>{st("browse.more")}</DeckButton></div>;
}

function CardButton({ hidden, mod, end, open }: { hidden: boolean; mod: ModCard; end: ReactNode; open: () => void }) {
  const st = useSiteT();
  return (
    <button type="button" className="deck-bw-card" style={hidden ? { display: "none" } : undefined} data-deck-id={hidden ? undefined : `bw-${mod.slug}`} data-deck-a={st("browse.deck.open")} data-testid={hidden ? undefined : "browse-card"} data-mod={mod.slug} onClick={open}>
      <Cover id={mod.id} src={mod.cover?.thumb} icon={mod.icon} title={mod.title} eager blur={mod.adult}>{mod.adult && mod.cover && <span className="k-bw-veil"><EyeOff /></span>}</Cover>
      <span className="deck-bw-card-row">
        <ModIcon id={mod.id} src={mod.icon} title={mod.title} />
        <span className="deck-bw-card-text"><b dir="auto">{mod.title}</b><small dir="auto">{[byName(mod), mod.adult ? st("browse.adult.chip") : null].filter(Boolean).join(" · ")}</small></span>
      </span>
      <span className="deck-bw-card-foot"><span><Download aria-hidden />{short(mod.downloads)}</span><span><ThumbsUp aria-hidden />{short(mod.upvotes)}</span><span className="k-spacer" />{end}</span>
    </button>
  );
}
function PackCardButton({ pack, mine, open }: { pack: PackCard; mine: boolean; open: () => void }) {
  const st = useSiteT();
  return (
    <button type="button" className="deck-bw-card pack" data-deck-id={`bw-${pack.slug}`} data-deck-a={st("browse.deck.open")} data-testid="browse-pack" data-pack={pack.slug} onClick={open}>
      <span className="k-bw-packart" aria-hidden><PackPicture id={pack.id} src={pack.icon} className="glow" /><PackPicture id={pack.id} src={pack.icon} /></span>
      <span className="deck-bw-card-row"><span className="deck-bw-card-text"><b dir="auto">{pack.title}</b><small dir="auto">{pack.owner?.name}</small></span></span>
      <span className="deck-bw-card-foot"><span><Package aria-hidden />{st("browse.packs.mods", { count: pack.mods })}</span><span><ThumbsUp aria-hidden />{short(pack.upvotes)}</span><span className="k-spacer" />{mine && <Word tone="ok">{st("browse.packs.have")}</Word>}</span>
    </button>
  );
}

function DeckBlueprints() {
  const st = useSiteT();
  const { set, blueprintQ, blueprintSort, blueprintTag } = useBrowse();
  const { list, id, more, rows } = useGallery();
  const [show, setShow] = useState<WindowOf>(null);
  const [ask, setAsk] = useState<Ask>(null);
  const box = useRef<HTMLDivElement>(null);
  const scrollId = "deck " + id;
  useEffect(() => {
    if (box.current && list.data) box.current.scrollTop = scrolls.get(scrollId) ?? 0;
  }, [scrollId, !!list.data]);
  const sorts: BlueprintSort[] = blueprintQ.trim() ? ["", "top", "downloads", "new"] : ["top", "downloads", "new"];
  const actions: DeckAction[] = [
    { button: "x", label: st("browse.deck.search"), run: () => setAsk("search") },
    { button: "y", label: st("browse.filter.title"), run: () => setAsk("filters") },
  ];
  return <Screen name="browse-blueprints" title={st("browse.title")} say={blueprintQ || st("browse.blueprints.intro")} actions={actions}>
    <div className="deck-places deck-bw-bar">
      <DeckButton id="bw-mods" pressed={false} onClick={() => set({ tab: "mods" })}>{st("browse.tabs.mods")}</DeckButton>
      <DeckButton id="bw-packs" pressed={false} onClick={() => set({ tab: "packs" })}>{st("browse.tabs.packs")}</DeckButton>
      <DeckButton id="bw-blueprints" pressed autoFocus>{st("browse.tabs.blueprints")}</DeckButton>
      <span className="deck-bw-gap" />
      <DeckButton id="bw-search" onClick={() => setAsk("search")}>{st("browse.deck.search")}</DeckButton>
      <DeckButton id="bw-filters" onClick={() => setAsk("filters")}>{blueprintTag ? st(`browse.blueprints.tag.t-${blueprintTag}`) : st("browse.packs.tags")}</DeckButton>
      <DeckButton id="bw-sort" onClick={() => setAsk("sort")}>{st("browse.sort.label")}</DeckButton>
      <DeckButton id="bp-code" onClick={() => setShow("code")}>{st("browse.blueprints.code")}</DeckButton>
      <DeckButton id="bp-share" primary onClick={() => setShow("share")}>{st("browse.blueprints.share")}</DeckButton>
    </div>
    <div className="deck-scroll deck-bw-scroll" data-testid="browse-list" ref={box} onScroll={(e) => scrolls.set(scrollId, e.currentTarget.scrollTop)}>
      {!list.data && list.error ? <div className="deck-bw-state"><p role="alert">{problem(list.error)}</p>
        <DeckButton disabled={list.isFetching} onClick={() => void list.refetch()}>{st("browse.trouble.again")}</DeckButton></div>
        : <div className="deck-bw-cards" aria-busy={list.isFetching}>
          {!list.data && Array.from({ length: 6 }, (_, i) => <span key={i} className="deck-bw-card blank" aria-hidden><span className="k-bw-cover" /></span>)}
          {rows.map((row) => <button type="button" className="deck-bw-card" key={row.code} data-deck-id={"bp-" + row.code} data-testid="bp-card" onClick={() => setShow({ code: row.code })}>
            <BlueprintPicture row={row} />
            <span className="deck-bw-card-row"><span className="deck-bw-card-text"><b dir="auto">{row.name}</b><small dir="auto">{row.author.name}</small></span></span>
            <span className="deck-bw-card-foot"><span><Download aria-hidden />{short(row.downloads)}</span><span><ThumbsUp aria-hidden />{short(row.upvotes)}</span>{row.size.join(" × ")}</span>
          </button>)}
        </div>}
      {list.data && !rows.length && !list.hasNextPage && <p className="deck-note">{st("browse.blueprints.empty")}</p>}
      {(list.hasNextPage || list.isRefetchError) && <More manual={false} box={box} busy={list.isFetching} failed={more.failed} go={more.go} />}
    </div>
    {ask === "search" && <SearchDialog limit={200} value={blueprintQ} onClose={() => setAsk(null)} onGo={(v) => { set({ blueprintQ: v }); setAsk(null); }} />}
    {ask === "filters" && <Choose title={st("browse.packs.tags")} value={blueprintTag} onClose={() => setAsk(null)}
      options={["", ...blueprintTags].map((id) => ({ id, label: id ? st(`browse.blueprints.tag.t-${id}`) : st("browse.blueprints.all") }))}
      onPick={(v) => { set({ blueprintTag: v }); setAsk(null); }} />}
    {ask === "sort" && <Choose title={st("browse.sort.label")} value={blueprintSort || sorts[0]} onClose={() => setAsk(null)}
      options={sorts.map((id) => ({ id, label: id === "top" ? st("browse.packs.sort.top") : st(`browse.sort.${id || "relevance"}`) }))}
      onPick={(v) => { set({ blueprintSort: v as BlueprintSort }); setAsk(null); }} />}
    <BlueprintWindows show={show} setShow={setShow} />
  </Screen>;
}

// ---------------------------------------------------------------- its dialogs

function SearchDialog({ value, onClose, onGo, limit = 100 }: { value: string; limit?: number; onClose: () => void; onGo: (v: string) => void }) {
  const st = useSiteT();
  const [v, setV] = useState(value);
  return (
    <Dialog name="browse-search" title={st("browse.deck.search")} onClose={onClose}
      buttons={<><DeckButton id="bw-go" primary onClick={() => onGo(v)}>{st("browse.deck.search")}</DeckButton>{value && <DeckButton id="bw-clear" onClick={() => onGo("")}>{st("browse.search.clear")}</DeckButton>}</>}>
      <input className="kdc-input" type="search" data-deck-autofocus="" data-testid="browse-search" aria-label={st("browse.deck.search")} maxLength={limit} value={v} onChange={(e) => setV(e.target.value)}
        onKeyDown={(e) => { if (e.key === "Enter") { e.preventDefault(); onGo(v); } }} />
      <p className="deck-note">{st("browse.deck.keyboard")}</p>
    </Dialog>
  );
}

function Choose({ title, options, value, onPick, onClose }: { title: string; options: { id: string; label: string }[]; value: string; onPick: (id: string) => void; onClose: () => void }) {
  return (
    <Dialog name="browse-choose" title={title} onClose={onClose}>
      <div className="deck-list">{options.map((o) => <Row key={o.id} id={`bw-o-${o.id}`} title={o.label} autoFocus={o.id === value} end={o.id === value ? <Check aria-hidden /> : undefined} onClick={() => onPick(o.id)} />)}</div>
    </Dialog>
  );
}

function PlaceDialog({ places, onClose }: { places: Places; onClose: () => void }) {
  const st = useSiteT();
  return (
    <Dialog name="browse-place" title={st("browse.place.pick")} onClose={onClose}>
      <div className="deck-list">
        {places.profiles.map((p) => {
          const on = placeKey(p.target) === placeKey(places.now!.target);
          return <Row key={p.target.id} id={`bw-p-${p.target.id}`} title={p.name} icon={<PlaceMark place={p} />} sub={p.target.id === places.active ? st("browse.place.inUse") : undefined} autoFocus={on} end={on ? <Check aria-hidden /> : undefined}
            onClick={() => { useBrowse.setState({ picked: p.target.id === places.active ? null : p.target }); onClose(); }} />;
        })}
      </div>
    </Dialog>
  );
}

/** One thing to pick in a filter dialog: A turns it on and off, the dialog stays. */
function Pick({ id, on, icon, label, count, onClick }: { id: string; on: boolean; icon?: ReactNode; label: string; count?: number; onClick: () => void }) {
  return <DeckButton id={id} pressed={on} onClick={onClick} className="deck-bw-choice">{icon}{label}{count !== undefined && <small>{short(count)}</small>}</DeckButton>;
}

function FilterDialog({ places, onClose }: { places: Places; onClose: () => void }) {
  const st = useSiteT();
  const { q, sort, filters, filter } = useBrowse();
  const lists = useLists().data?.data;
  const facets = useFacets(modQuery({ q, sort, filters }), places.now?.target ?? null, places.gameId, !places.loading).data?.data;
  const n = (list: { id: string; count: number }[] | undefined, id: string) => (list ? list.find((x) => x.id === id)?.count ?? 0 : undefined);
  return (
    <Dialog name="browse-filters" wide title={st("browse.filter.title")} onClose={onClose} backLabel={st("browse.filter.done")}
      actions={[{ button: "y", label: st("browse.filter.clear"), run: () => filter(clearedFilters(filters)) }]}>
      <div className="deck-places">
        <Pick id="bw-f-works" on={filters.works} label={st("browse.filter.works")} onClick={() => filter({ works: !filters.works })} />
        <Pick id="bw-f-have" on={filters.hideHave} label={st("browse.filter.hideHave")} onClick={() => filter({ hideHave: !filters.hideHave })} />
        <Pick id="bw-f-adult" on={filters.hideAdult} label={st("browse.filter.hideAdult")} onClick={() => filter({ hideAdult: !filters.hideAdult })} />
        {(["client", "server"] as const).map((s) => { const I = SIDE_ICON[s]; return <Pick key={s} id={`bw-f-${s}`} on={filters.side === s} icon={<I aria-hidden />} label={st(`browse.side.${s}`)} count={n(facets?.sides, s)} onClick={() => filter({ side: filters.side === s ? null : s })} />; })}
      </div>
      {!!lists?.categories.length && <><h3 className="deck-bw-h">{st("browse.filter.category")}</h3><div className="deck-places">
        {lists.categories.map((c) => { const I = categoryIcon(c.id); return <Pick key={c.id} id={`bw-c-${c.id}`} on={filters.category.includes(c.id)} icon={<I aria-hidden />} label={categoryName(st, c)} count={n(facets?.categories, c.id)} onClick={() => filter({ category: toggled(filters.category, c.id) })} />; })}
      </div></>}
      {!!lists?.kinds.length && <><h3 className="deck-bw-h">{st("browse.filter.kind")}</h3><div className="deck-places">
        {lists.kinds.map((k) => <Pick key={k.id} id={`bw-k-${k.id}`} on={filters.kind.includes(k.id)} icon={<KindGlyph kind={k.id} size={20} />} label={kindName(st, k)} count={n(facets?.kinds, k.id)} onClick={() => filter({ kind: toggled(filters.kind, k.id) })} />)}
      </div></>}
    </Dialog>
  );
}

function PackFilterDialog({ tags, onClose }: { tags: string[]; onClose: () => void }) {
  const st = useSiteT();
  const { packFilters: f, set } = useBrowse();
  const patch = (p: Partial<typeof f>) => set({ packFilters: { ...f, ...p } });
  return (
    <Dialog name="browse-filters" wide title={st("browse.filter.title")} onClose={onClose} backLabel={st("browse.filter.done")}
      actions={[{ button: "y", label: st("browse.filter.clear"), run: () => patch({ tags: [], size: null, server: false }) }]}>
      <div className="deck-places">
        <Pick id="bw-f-server" on={f.server} label={st("browse.packs.server")} onClick={() => patch({ server: !f.server })} />
        {(["lt10", "10-30", "30+"] as const).map((s) => <Pick key={s} id={`bw-f-${s}`} on={f.size === s} icon={<Package aria-hidden />} label={st(`browse.packs.size.${s}`)} onClick={() => patch({ size: f.size === s ? null : s })} />)}
      </div>
      {tags.length > 0 && <><h3 className="deck-bw-h">{st("browse.packs.tags")}</h3><div className="deck-places">{tags.map((x) => <Pick key={x} id={`bw-t-${x}`} on={f.tags.includes(x)} label={x} onClick={() => patch({ tags: toggled(f.tags, x) })} />)}</div></>}
    </Dialog>
  );
}

// ---------------------------------------------------------------- a mod

type Part = "about" | "addons" | "pictures" | "versions" | "changes";

export function DeckMod() {
  const { slug = "" } = useParams();
  const st = useSiteT();
  const nav = useNavigate();
  const places = usePlaces(true);
  usePressFeed();
  useOpen();
  const q = useMod(slug);
  const mod = q.data?.data;
  const trouble = troubleOf(q);
  return (
    <Screen name={`browse-${slug}`} className="deck-bw-one" title={mod?.title ?? st("browse.title")} say={mod ? [st("browse.by", { name: byName(mod) }), st("browse.stat.updated", { when: fmtAgo(mod.updated) })].join(" · ") : undefined}
      back={() => nav("/deck/browse")} backLabel={st("browse.title")}>
      {trouble && !mod ? <Failed trouble={trouble} busy={q.isFetching} retry={() => void q.refetch()} /> : mod ? <ModBody key={slug} mod={mod} said={q.data} places={places} /> : <div className="deck-bw-hero blank" aria-busy="true"><span className="k-bw-cover" /></div>}
    </Screen>
  );
}

function ModBody({ mod, said, places }: { mod: Project; said: Said<Project> | undefined; places: Places }) {
  const st = useSiteT();
  const nav = useNavigate();
  const [params] = useSearchParams();
  const [part, setPart] = useState<Part>(params.get("tab") === "versions" ? "versions" : "about");
  const [ask, setAsk] = useState<"place" | null>(null);
  const [viewing, setViewing] = useState<number | null>(null);
  const ids = useMemo(() => [[mod.id]], [mod.id]);
  const marks = useMarks(ids, places.now?.target ?? null, places.gameId);
  const mark = marks.of(mod.id);
  const { current, mine } = useCurrentCopy(mod.id, places, mark);
  const latest = mod.latestRelease ?? mod.latestBeta;
  const version = useVersion(latest?.id ?? null).data?.data;
  const optional = version?.files.filter((f) => f.role === "optional") ?? [];
  const addons = useAddons(mod, places);
  const parts: Part[] = ["about", ...(addons.list.length ? ["addons" as const] : []), ...(mod.images.length ? ["pictures" as const] : []), "versions", "changes"];
  return (
    <div className="deck-scroll deck-bw-page">
      <Old of={said} />
      <div className="deck-bw-hero">
        <Cover id={mod.id} src={mod.cover?.thumb ?? mod.images[0]?.thumb ?? mod.banner?.url} icon={mod.icon} title={mod.title} eager />
        <div className="deck-bw-hero-text">
          <p className="deck-line" dir="auto">{mod.summary}</p>
          <p className="deck-note">{[...(mod.adult ? [st("browse.adult.chip")] : []), st("browse.stat.downloads", { count: mod.downloads, n: many(mod.downloads) }), st("browse.stat.upvotes", { count: mod.upvotes, n: many(mod.upvotes) }), ...mod.kinds.map((k) => kindName(st, k))].join(" · ")}</p>
          {current && hasCopy(mine) && <p className="deck-note" data-testid="browse-current">
            {[st("browse.do.installed"), copyDetails(st, st("browse.action.current", { name: current.name }), mine)].join(" · ")}
          </p>}
          <div className="deck-places">
            {places.now && latest ? <Do mod={mod} mark={mark} known={marks.ready} place={places.now} gameId={places.gameId} /> : <p className="deck-note">{latest ? st("browse.place.none") : st("browse.mod.noVersion")}</p>}
            {places.now && <DeckButton id="bw-place" onClick={() => setAsk("place")} aria-label={st("browse.place.aria", { name: places.now.name })}><PlaceMark place={places.now} /><span className="deck-bw-clip">{places.now.name}</span></DeckButton>}
            <DeckMine mark={mark} places={places} />
            {mod.addonOf && <DeckButton id="bw-main" onClick={() => nav(`/deck/browse/mod/${encodeURIComponent(mod.addonOf!.slug)}`)}>
              <ModIcon id={mod.addonOf.id} src={mod.addonOf.icon} title={mod.addonOf.title} /><span className="deck-bw-clip wide" dir="auto">{st("browse.addons.for", { title: mod.addonOf.title })}</span></DeckButton>}
          </div>
        </div>
      </div>
      <div className="deck-places" role="group" aria-label={st("browse.mod.tabs")}>
        {parts.map((p) => <DeckButton key={p} id={`bw-tab-${p}`} pressed={part === p} onClick={() => setPart(p)}>{st(`browse.mod.tab.${p}`)}</DeckButton>)}
      </div>
      {part === "about" && (
        <>
          <ReportBug key={mod.id} deck mod={mod} installed={mark?.have === "installed" ? mark.version : null} />
          <div className="deck-bw-text">{mod.body.trim() ? <Markdown text={mod.body} pictures={mod.images} deck /> : <p className="deck-note">{st("browse.mod.noText")}</p>}</div>
          {!!version?.deps.length && <><h3 className="deck-bw-h">{st("browse.mod.needs")}</h3><div className="deck-list">{version.deps.map((d) => needRow(st, d, nav))}</div></>}
          {!!optional.length && <><h3 className="deck-bw-h">{st("install.optional.title")}</h3><ul className="k-bw-found" data-testid="deck-files">{optional.map((f, i) => <li key={i}><span dir="auto">{f.title ?? f.name}</span>{f.about && <small dir="auto">{f.about}</small>}<small>{fileFacts(st, f)}</small></li>)}</ul></>}
          {version && <><h3 className="deck-bw-h">{st("install.checks.title")}</h3><ul className="k-bw-found">{findings(st, version).map((f) => <li key={f.id}><span dir="auto">{f.text}</span></li>)}</ul></>}
        </>
      )}
      {part === "addons" && (
        <>
          <p className="deck-note" dir="auto">{st("browse.addons.lead", { title: mod.title })}</p>
          <div className="deck-list" data-testid="deck-addons">{addons.list.map((a) => (
            <Row key={a.id} id={`bw-addon-${a.slug}`} icon={<ModIcon id={a.id} src={a.icon} title={a.title} />} title={a.title} a={st("browse.deck.open")}
              sub={<>{a.summary && <span className="deck-bw-addon-sum" dir="auto">{a.summary}</span>}<span>{[...(a.adult ? [st("browse.adult.chip")] : []), a.version.version, ...(a.version.channel === "beta" || a.version.channel === "alpha" ? [st(`browse.channel.${a.version.channel}`)] : []),
                ...(a.version.size === null ? [] : [fmtBytes(a.version.size)]), ...(byName(a) ? [st("browse.by", { name: byName(a) })] : [])].join(" · ")}</span></>}
              end={<State mod={a} mark={addons.marks.of(a.id)} place={places.now} />} onClick={() => nav(`/deck/browse/mod/${encodeURIComponent(a.slug)}`)} />
          ))}</div>
        </>
      )}
      {part === "pictures" && <div className="deck-bw-shots">{mod.images.map((p, i) => <button key={p.id} type="button" className="deck-bw-shot" data-deck-id={`bw-pic-${i}`} data-deck-a={st("browse.deck.open")} aria-label={p.caption ?? st("browse.pictures.nth", { n: i + 1 })} onClick={() => setViewing(i)}><Img src={p.thumb} /><MediaMark item={p} /></button>)}</div>}
      {part === "versions" && <Versions key={places.now && placeKey(places.now.target)} mod={mod} mark={mark} places={places} />}
      {part === "changes" && <Changes id={mod.id} />}
      {ask === "place" && <PlaceDialog places={places} onClose={() => setAsk(null)} />}
      {viewing !== null && mod.images[viewing] && (
        <Dialog name="browse-picture" wide title={mod.images[viewing].caption ?? st("browse.pictures.nth", { n: viewing + 1 })} onClose={() => setViewing(null)}
          buttons={mod.images.length > 1 ? <>
            <DeckButton id="bw-prev" onClick={() => setViewing((viewing - 1 + mod.images.length) % mod.images.length)}>{st("browse.pictures.back")}</DeckButton>
            <DeckButton id="bw-next" primary onClick={() => setViewing((viewing + 1) % mod.images.length)}>{st("browse.pictures.next")}</DeckButton></> : undefined}>
          <span className="deck-bw-big"><GalleryMedia key={mod.images[viewing].id} item={mod.images[viewing]} deck /></span>
        </Dialog>
      )}
    </div>
  );
}

const needRow = (st: T, d: Dependency, nav: (to: string) => void) => {
  const what = d.type === "optional" ? st("browse.need.optional") : d.type === "incompatible" ? st("browse.need.not") : d.external ? st("browse.need.byHand") : !d.project ? st("browse.need.gone") : d.type === "required" ? st("browse.need.along") : d.type;
  return <Row key={`${d.type} ${d.kind}/${d.mod}`} id={`bw-need-${d.mod}`} title={d.project?.title ?? d.external?.name ?? d.name} sub={what} parked={!d.project} onClick={() => { if (d.project) nav(`/deck/browse/mod/${encodeURIComponent(d.project.slug)}`); }} />;
};

function Do({ mod, mark, known, place, gameId }: { mod: Project; mark: Mark | undefined; known: boolean; place: Place; gameId: string | null }) {
  const st = useSiteT();
  const install = useInstall();
  const press = usePress(place.target, mod.id);
  const info = useDescribedInstallProgress(press?.task);
  if (press) {
    const pct = info ? info.percent : press.progress === null ? null : Math.round(press.progress * 100);
    const label = pct === null ? (info?.stepText ?? st("browse.do.going")) : st("browse.do.goingPct", { pct });
    return (
      <DeckButton id="bw-do" className={"deck-bw-going" + (pct === null ? " indeterminate" : "")} autoFocus a={st("browse.do.cancel")} title={info?.summary}
        onClick={() => { if (press.task) void taskCancel(press.task).catch((e) => toast.error(e)); }}>
        <i style={{ width: `${pct ?? 35}%` }} aria-hidden />
        <span data-testid="browse-do" data-state="going">{label}{info?.rateText ? ` · ${info.rateText}` : ""}</span>
      </DeckButton>
    );
  }
  if (!mark && !known) return <DeckButton id="bw-do" autoFocus>{st("browse.do.install")}</DeckButton>;
  const { state, words, hint } = doWords(st, mark, place, true);
  const still = state === "installed" || state === "waiting";
  // (a button in every state: the cursor starts here)
  return <DeckButton id="bw-do" primary={!still} autoFocus title={hint} onClick={() => (still ? toast.info(hint) : void install(place, gameId, mod, { mark }))}><span data-testid="browse-do" data-state={state}>{words}</span></DeckButton>;
}

function Versions({ mod, mark, places }: { mod: Project; mark: Mark | undefined; places: Places }) {
  const st = useSiteT();
  const install = useInstall();
  const q = useVersions(mod.id, places.now?.target ?? null, places.gameId, !places.loading);
  const more = useMore(bk.versions(mod.id, places.now?.target ?? null), q);
  const [older, setOlder] = useState<VersionLine | null>(null);
  const lines = q.data?.pages.flatMap((p) => p.data.versions) ?? [];
  // The newest version that fits may itself be a downgrade from the site's offer.
  const newest = lines.find((l) => l.id === mark?.offer?.versionId) ?? lines.find((l) => l.channel === "release") ?? lines[0];
  const trouble = troubleOf(q);
  if (trouble && !lines.length) return <Failed trouble={trouble} busy={q.isFetching} retry={() => void q.refetch()} />;
  const go = (l: VersionLine, stay: boolean) => {
    setOlder(null);
    if (places.now) void install(places.now, places.gameId, mod, { version: l.id, older: l.id === newest.id ? undefined : { version: l.version, newest: newest.version, stay } });
  };
  return (
    <div className="deck-list">
      <Old of={q.data?.pages.find((p) => p.asOf)} />
      {lines.map((l) => {
        const here = mark?.versionId === l.id && mark.have === "installed";
        return <Row key={l.id} id={`bw-v-${l.version}`} title={<>{l.version}{l.channel !== "release" && <span className="deck-dim"> · {l.channel === "beta" || l.channel === "alpha" ? st(`browse.channel.${l.channel}`) : l.channel}</span>}</>} a={st("browse.do.install")}
          sub={[l.published ? fmtDay(l.published) : null, fmtBytes(l.size), l.fit === "incompatible" ? st("browse.version.fitsNot") : null].filter(Boolean).join(" · ")}
          end={here ? <Word tone="ok">{st("browse.version.here")}</Word> : undefined} onClick={() => { if (!here) { if (l.id === newest.id || windowAsks(mark, lines, l)) go(l, false); else setOlder(l); } }} />;
      })}
      {more.failed && <p className="deck-note" role="alert">{st("browse.moreFailed")}</p>}
      {q.hasNextPage && <Row id="bw-v-more" dim title={st("browse.more")} onClick={more.go} />}
      {older && newest && (
        <Dialog name="browse-older" title={st("browse.older.title", { version: older.version })} onClose={() => setOlder(null)}
          buttons={<><DeckButton id="bw-older" primary onClick={() => go(older, false)}>{st("browse.older.go", { version: older.version })}</DeckButton><DeckButton id="bw-older-stay" onClick={() => go(older, true)}>{st("browse.deck.andStay")}</DeckButton></>}>
          <p>{st("browse.older.text", { name: mod.title, place: places.now?.name ?? "", version: older.version, newest: newest.version })}</p>
          <p className="deck-note">{st("browse.older.stayOff", { newest: newest.version })}</p>
        </Dialog>
      )}
    </div>
  );
}

function Changes({ id }: { id: string }) {
  const st = useSiteT();
  const q = useChanges(id, true);
  const more = useMore(bk.changelogs(id), q);
  const list = q.data?.pages.flatMap((p) => p.data.entries) ?? [];
  const trouble = troubleOf(q);
  if (trouble && !list.length) return <Failed trouble={trouble} busy={q.isFetching} retry={() => void q.refetch()} />;
  return (
    <div className="deck-bw-text">
      <Old of={q.data?.pages.find((p) => p.asOf)} />
      {list.map((c) => <section key={c.id} tabIndex={0} data-deck-id={`bw-ch-${c.version}`} className="deck-bw-change"><h3>{c.version}{c.published && <small> · {fmtDay(c.published)}</small>}</h3>
        {c.changelog?.trim() ? <Markdown text={c.changelog} /> : <p className="deck-note">{c.changelog === null ? st("browse.change.unread") : st("browse.change.none")}</p>}</section>)}
      {more.failed && <p className="deck-note" role="alert">{st("browse.moreFailed")}</p>}
      {q.hasNextPage && <DeckButton id="bw-ch-more" onClick={more.go}>{st("browse.more")}</DeckButton>}
    </div>
  );
}

// ---------------------------------------------------------------- a modpack

export function DeckPack() {
  const { slug = "" } = useParams();
  const st = useSiteT();
  const nav = useNavigate();
  const q = usePack(slug);
  const pack = q.data?.data;
  const trouble = troubleOf(q);
  return (
    <Screen name={`browse-${slug}`} className="deck-bw-one" title={pack?.title ?? st("browse.title")} say={pack ? [pack.owner ? st("browse.by", { name: pack.owner.name }) : null, st("browse.stat.updated", { when: fmtAgo(pack.updated) })].filter(Boolean).join(" · ") : undefined}
      back={() => nav("/deck/browse")} backLabel={st("browse.title")}>
      {trouble && !pack ? <Failed trouble={trouble} busy={q.isFetching} retry={() => void q.refetch()} /> : pack ? <PackBody pack={pack} said={q.data} /> : <div className="deck-bw-hero blank" aria-busy="true"><span className="k-bw-cover" /></div>}
    </Screen>
  );
}

function PackBody({ pack, said }: { pack: Pack; said: Said<Pack> | undefined }) {
  const st = useSiteT();
  const nav = useNavigate();
  const inside = usePackInside(pack);
  const mine = usePackMarks().data?.[pack.id]?.[0];
  const mods = inside.data?.index.mods ?? [];
  return (
    <div className="deck-scroll deck-bw-page">
      <Old of={said} />
      <div className="deck-bw-hero pack">
        <span className="k-bw-packart" aria-hidden><PackPicture id={pack.id} src={pack.icon} className="glow" eager /><PackPicture id={pack.id} src={pack.icon} eager /></span>
        <div className="deck-bw-hero-text">
          <p className="deck-line" dir="auto">{pack.summary}</p>
          <p className="deck-note">{[st("browse.packs.mods", { count: pack.mods }), st("browse.stat.upvotes", { count: pack.upvotes, n: many(pack.upvotes) }), st("browse.stat.downloads", { count: pack.installs, n: many(pack.installs) })].join(" · ")}</p>
          <div className="deck-places"><DeckButton id="bw-pack-do" primary={!mine} autoFocus disabled={!pack.latest} onClick={() => openPack(pack)}>{mine ? <><Check aria-hidden />{st("browse.packs.have")}</> : <><Layers aria-hidden />{st("browse.packs.install")}</>}</DeckButton></div>
          <p className="deck-note">{mine ? st("browse.packs.haveHint", { name: mine.name }) : st("browse.packs.newProfile")}</p>
        </div>
      </div>
      {pack.body.trim() && <div className="deck-bw-text"><Markdown text={pack.body} /></div>}
      <h3 className="deck-bw-h">{st("browse.packs.inside")}</h3>
      {inside.isError ? <p className="deck-note">{st("browse.packs.modsUnread")}</p> : (
        <div className="deck-list">{mods.map((m) => {
          const page = m.source?.project ?? null;
          const said = inside.data?.linked?.pages?.find((p) => p.kind === m.kind && p.id === m.id);
          return <Row key={`${m.kind}/${m.id}`} id={`bw-in-${m.id}`} title={m.name ?? m.id} sub={[m.version, m.credit?.author ?? said?.maker, said?.adult ? st("browse.adult.chip") : null].filter(Boolean).join(" · ")} parked={!page} icon={<Users aria-hidden />}
            onClick={() => { if (page) nav(`/deck/browse/mod/${encodeURIComponent(page)}`); }} />;
        })}</div>
      )}
    </div>
  );
}
