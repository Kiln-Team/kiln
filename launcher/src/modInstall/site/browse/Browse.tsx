// Browse: kiln.nexus's mods and modpacks as one of the launcher's main pages. Words, filters and the place in the list
// survive opening a mod and coming back (./state.ts); every button is about the place named at the top.
import { useQueryClient } from "@tanstack/react-query";
import { ArrowDownAZ, Clock, Download, EyeOff, FilterX, Flame, LayoutGrid, Package, PackageCheck, Rows3, Search, SlidersHorizontal, Sparkles, ThumbsUp, TrendingUp, X, type LucideIcon } from "lucide-react";
import { useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState, type KeyboardEvent, type ReactNode } from "react";
import { createPortal } from "react-dom";
import { Link } from "react-router-dom";
import { Button, fmtAgo, Page, Tabs, Toggle, useNarrow } from "../../../ui";
import { useCrucibleOn } from "../../../crucible/state";
import { useCoverPage } from "../../../ui/Modal";
import { useSiteT } from "../words";
import { bk, type FacetCount, type Mark, type ModCard, type PackCard, type PackSort, type SideId, type Sort } from "./api";
import { BlueprintTile, BlueprintWindows, useGallery, type WindowOf } from "./blueprints/Gallery";
import { problem } from "./blueprints/Shared";
import { tags as blueprintTags, type Sort as BlueprintSort } from "./blueprints/api";
import { categoryIcon, KindGlyph, SIDE_ICON } from "./glyphs";
import { AdultChip, byName, CategoryChip, ChannelChip, Downloads, InstallButton, KindChip, PlacePicker, Upvotes, short } from "./parts";
import { categoryName, kindName, worksUnknown } from "./siteNames";
import { Cover, ModIcon, PackPicture } from "./Picture";
import { Picker } from "./PopMenu";
import { usePressFeed } from "./press";
import {
  canClear, clearedFilters, modQuery, NO_PACK_FILTERS, opened, PACK_SORTS, packQuery, places as scrolls, sortOf, SORTS, toggled, troubleOf, useBrowse, useFacets, useLists, useMarks, useMods, useOpen, usePackList, usePackMarks, usePlaces, useMore, useAutoMore,
  type Places,
} from "./state";
import { OldLine, TroublePanel } from "./Trouble";
import "./style.css";

const SORT_ICON: Record<Sort, LucideIcon> = { relevance: Sparkles, trending: Flame, downloads: Download, popular: TrendingUp, upvotes: ThumbsUp, updated: Clock, new: Sparkles, name: ArrowDownAZ };
const PACK_SORT_ICON: Record<PackSort, LucideIcon> = { top: ThumbsUp, installs: Download, updated: Clock, new: Sparkles };
const TYPED_MS = 220;

export default function BrowsePage() {
  const st = useSiteT();
  const selected = useBrowse((s) => s.tab);
  const blueprints = useCrucibleOn();
  const tab = selected === "blueprints" && !blueprints ? "mods" : selected;
  const places = usePlaces();
  const open = useOpen();
  usePressFeed();
  const trouble = troubleOf(open);
  return (
    <Page fill className="k-bw-page">
      <header className="k-bw-top">
        <h1 className="k-page-title">{st("browse.title")}</h1>
        <Tabs aria-label={st(blueprints ? "browse.tabs.aria" : "browse.title")} value={tab} onChange={(id) => useBrowse.getState().set({ tab: id })}
          items={[{ id: "mods", label: st("browse.tabs.mods") }, { id: "packs", label: st("browse.tabs.packs") },
            ...(blueprints ? [{ id: "blueprints" as const, label: st("browse.tabs.blueprints") }] : [])]} />
        <span className="k-spacer" />
        {tab === "mods" && <PlacePicker places={places} />}
      </header>
      {tab === "blueprints" ? <BlueprintsTab /> : trouble ? <TroublePanel trouble={trouble} busy={open.isFetching} retry={() => void open.refetch()} />
        : tab === "mods" ? <ModsTab places={places} there={open.isSuccess} /> : <PacksTab there={open.isSuccess} />}
    </Page>
  );
}

/** What the box says now, and what is asked: a moment after the typing stops. */
function useTyped(value: string, commit: (v: string) => void): [string, (v: string) => void] {
  const [text, setText] = useState(value);
  const sent = useRef(value);
  const send = useRef(commit);
  send.current = commit;
  // (words cleared elsewhere, by a chip or "Clear")
  useEffect(() => { if (value !== sent.current) { sent.current = value; setText(value); } }, [value]);
  useEffect(() => {
    if (text === sent.current) return;
    const timer = setTimeout(() => { sent.current = text; send.current(text); }, text ? TYPED_MS : 0);
    return () => clearTimeout(timer);
  }, [text]);
  return [text, setText];
}

function SearchBox({ value, onChange, label, limit = 100 }: { limit?: number; value: string; onChange: (v: string) => void; label: string }) {
  const st = useSiteT();
  const [text, setText] = useTyped(value, onChange);
  const box = useRef<HTMLInputElement>(null);
  return (
    <div className="k-bw-search">
      <Search aria-hidden />
      <input ref={box} type="search" value={text} placeholder={label} aria-label={label} autoComplete="off" spellCheck={false} maxLength={limit} data-testid="browse-search"
        onChange={(e) => setText(e.target.value)} onKeyDown={(e) => { if (e.key === "Escape" && text) { e.preventDefault(); e.stopPropagation(); setText(""); } }} />
      {text && <button type="button" className="k-bw-search-x" aria-label={st("browse.search.clear")} title={st("browse.search.clear")} onClick={() => { setText(""); box.current?.focus(); }}><X aria-hidden /></button>}
    </div>
  );
}

function ShapeSwitch() {
  const st = useSiteT();
  const shape = useBrowse((s) => s.shape);
  const set = useBrowse((s) => s.set);
  const one = (id: "grid" | "list", Icon: LucideIcon) => (
    <button type="button" role="radio" aria-checked={shape === id} aria-label={st(`browse.shape.${id}`)} title={st(`browse.shape.${id}`)} className={shape === id ? "on" : ""} data-testid={`browse-shape-${id}`}
      onClick={() => set({ shape: id })}><Icon aria-hidden /></button>
  );
  return <span className="k-bw-shape" role="radiogroup" aria-label={st("browse.shape.aria")}>{one("grid", LayoutGrid)}{one("list", Rows3)}</span>;
}

// ---------------------------------------------------------------- the list's frame

/** A scrolling list that remembers its place while its question stays the same, loads on near its end, and takes the
 *  arrow keys from card to card. `loading`: any page of it, as the next one would end what is on its way. `failed`: the next page did not come. Only the button asks for it again then: the end of
 *  the list stays in view, and the site would be asked without a pause. */
function Scroller({ id, more, loading, failed, onMore, manual, children }: { id: string; more: boolean; loading: boolean; failed: boolean; onMore: () => void; manual?: boolean; children: ReactNode }) {
  const st = useSiteT();
  const box = useRef<HTMLDivElement>(null);
  const end = useRef<HTMLDivElement>(null);
  const was = useRef<string | null>(null);
  useLayoutEffect(() => {
    const el = box.current;
    if (!el || was.current === id) return;
    // back from a mod's page: where the list was; another question starts at its top
    el.scrollTop = was.current === null ? scrolls.get(id) ?? 0 : 0;
    if (was.current === null && opened.slug) el.querySelector<HTMLElement>(`[data-open="${CSS.escape(opened.slug)}"]`)?.focus({ preventScroll: true });
    was.current = id;
  }, [id]);
  useAutoMore(box, end, more && !loading && !failed && !manual, onMore);
  const keys = (e: KeyboardEvent<HTMLDivElement>) => {
    if (!["ArrowDown", "ArrowUp", "ArrowLeft", "ArrowRight"].includes(e.key) || !(e.target as HTMLElement).matches("[data-open]")) return;
    const all = [...e.currentTarget.querySelectorAll<HTMLElement>("[data-open]")];
    const at = all.indexOf(e.target as HTMLElement);
    const top = (el: HTMLElement) => el.closest("article")!.offsetTop;
    const cols = Math.max(1, all.filter((el) => top(el) === top(all[0])).length);
    const to = all[at + { ArrowLeft: -1, ArrowRight: 1, ArrowUp: -cols, ArrowDown: cols }[e.key as "ArrowUp"]];
    if (!to) return;
    e.preventDefault();
    to.focus({ preventScroll: true });
    to.closest("article")!.scrollIntoView({ block: "nearest" });
  };
  return (
    <div ref={box} className="k-bw-scroll" data-testid="browse-list" onScroll={(e) => scrolls.set(id, e.currentTarget.scrollTop)} onKeyDown={keys}>
      {children}
      <div ref={end} className="k-bw-end">
        {more && <Button variant="secondary" loading={loading} onClick={onMore} data-testid="browse-more">{st("browse.more")}</Button>}
      </div>
      {failed && <p className="k-bw-note" role="alert">{st("browse.moreFailed")}</p>}
    </div>
  );
}

const Waiting = ({ shape, n = 9 }: { shape: "grid" | "list"; n?: number }) => (
  <div className={`k-bw-cards ${shape}`} aria-busy="true" data-testid="browse-waiting">
    {Array.from({ length: n }, (_, i) => (
      <div key={i} className="k-bw-card blank" aria-hidden><span className="k-bw-cover" /><span className="k-bw-card-body"><i /><i /><i /><i /></span></div>
    ))}
  </div>
);

// ---------------------------------------------------------------- mods

function ModsTab({ places, there }: { places: Places; there: boolean }) {
  const st = useSiteT();
  const qc = useQueryClient();
  const { q, sort, filters, shape, set, filter } = useBrowse();
  const target = places.now?.target ?? null;
  const query = useMemo(() => modQuery({ q, sort, filters }), [q, sort, filters]);
  const ready = there && !places.loading;
  const list = useMods(query, target, places.gameId, ready);
  const id = `mods ${JSON.stringify(query)}`;
  const more = useMore(bk.search(query, query.works ? target : null), list);
  const facets = useFacets(query, target, places.gameId, ready);
  const lists = useLists(there);
  const narrow = useNarrow(960);
  const [drawer, setDrawer] = useState(false);
  const pages = useMemo(() => list.data?.pages.map((p) => p.data.mods) ?? [], [list.data]);
  const marks = useMarks(pages, target, places.gameId);
  const all = useMemo(() => { const seen = new Set<string>(); return pages.flat().filter((m) => !seen.has(m.id) && !!seen.add(m.id)); }, [pages]);
  const has = (m: ModCard) => { const x = marks.of(m.id); return x?.have === "installed" || x?.have === "elsewhere"; };
  const shown = filters.hideHave ? all.filter((m) => !has(m)) : all;
  const trouble = troubleOf(list);
  const answer = list.data?.pages[0];
  const first = !list.data && !trouble;
  const names = useMemo(() => new Map((lists.data?.data.categories ?? []).map((c) => [c.id, c.label])), [lists.data]);
  const kinds = useMemo(() => new Map((lists.data?.data.kinds ?? []).map((k) => [k.id, k.label])), [lists.data]);
  const again = () => { void qc.invalidateQueries({ queryKey: bk.all }); };

  const chips: { key: string; label: string; off: () => void }[] = [
    ...(q.trim() ? [{ key: "q", label: `“${q.trim()}”`, off: () => set({ q: "" }) }] : []),
    ...(filters.side ? [{ key: "side", label: st(`browse.side.${filters.side}`), off: () => filter({ side: null }) }] : []),
    ...filters.category.map((c) => ({ key: `c-${c}`, label: categoryName(st, { id: c, label: names.get(c) }), off: () => filter({ category: filters.category.filter((x) => x !== c) }) })),
    ...filters.kind.map((k) => ({ key: `k-${k}`, label: kindName(st, { id: k, label: kinds.get(k) ?? k }), off: () => filter({ kind: filters.kind.filter((x) => x !== k) }) })),
    ...(filters.works ? [{ key: "works", label: st("browse.filter.works"), off: () => filter({ works: false }) }] : []),
    ...(filters.hideHave ? [{ key: "have", label: st("browse.filter.hideHave"), off: () => filter({ hideHave: false }) }] : []),
    ...(filters.hideAdult ? [{ key: "adult", label: st("browse.filter.hideAdult"), off: () => filter({ hideAdult: false }) }] : []),
  ];
  const clear = () => { set({ q: "" }); filter(clearedFilters(filters)); };
  const clearable = canClear(q, filters);
  // (on by default: not one of the player's own)
  const own = chips.filter((c) => c.key !== "works").length;
  const panel = <ModFilters facets={facets.data?.data} lists={lists.data?.data} kiln={answer?.data.works?.kiln ?? marks.kiln?.kiln ?? null} />;
  return (
    <>
      <div className="k-bw-bar">
        <SearchBox value={q} onChange={(v) => set({ q: v })} label={st("browse.search.mods")} />
        {narrow && <button type="button" className="k-bw-pick" aria-haspopup="dialog" data-testid="browse-filters" onClick={() => setDrawer(true)}><SlidersHorizontal aria-hidden /><span>{st("browse.filter.title")}</span>{own > 0 && <b>{own}</b>}</button>}
        <Picker label={st("browse.sort.label")} value={sortOf({ sort, q })} testId="browse-sort" align="right"
          options={SORTS.filter((s) => s !== "relevance" || q.trim()).map((s) => { const Icon = SORT_ICON[s]; return { value: s, label: st(`browse.sort.${s}`), icon: <Icon aria-hidden /> }; })} onChange={(s) => set({ sort: s })} />
        <ShapeSwitch />
      </div>
      <div className="k-bw-body">
        {!narrow && <aside className="k-bw-filters" aria-label={st("browse.filter.title")} data-testid="browse-filter-panel">{panel}</aside>}
        <div className="k-bw-main">
          {chips.length > 0 && (
            <div className="k-bw-chips" data-testid="browse-chips">
              {chips.map((c) => <button key={c.key} type="button" className="k-bw-on" aria-label={st("browse.filter.off", { name: c.label })} onClick={c.off}><span>{c.label}</span><X aria-hidden /></button>)}
              {clearable && <button type="button" className="k-link" onClick={clear} data-testid="browse-clear">{st("browse.filter.clear")}</button>}
            </div>
          )}
          <OldLine of={list.data?.pages.find((p) => p.asOf)} retry={again} busy={list.isFetching} />
          {filters.works && answer && !answer.data.works && <p className="k-bw-note" role="status">{worksUnknown(st, places.now?.name)}</p>}
          {marks.silent && <p className="k-bw-note" role="status">{st("browse.place.silent", { place: places.now?.name ?? "" })}</p>}
          {trouble && !list.data ? <TroublePanel trouble={trouble} busy={list.isFetching} retry={() => void list.refetch()} />
            : first ? <div className="k-bw-scroll"><Waiting shape={shape} /></div>
              : (
                <Scroller id={id} more={!!list.hasNextPage} loading={list.isFetching} failed={more.failed} onMore={more.go} manual={filters.hideHave}>
                  {!shown.length && !list.hasNextPage && (
                    <Nothing title={q.trim() ? st("browse.nothing.words", { q: q.trim() }) : st("browse.nothing.filters")} hint={filters.hideHave && all.length ? st("browse.nothing.have") : st("browse.nothing.hint")}
                      action={clearable || filters.works ? <>
                        {clearable && <Button onClick={clear}>{st("browse.filter.clear")}</Button>}
                        {filters.works && <Button onClick={() => filter({ works: false })} data-testid="browse-any-kiln">{st("browse.nothing.works")}</Button>}
                      </> : undefined} />
                  )}
                  <div className={`k-bw-cards ${shape}`} data-old={list.isPlaceholderData ? "" : undefined}>
                    {all.map((m) => <Card hidden={filters.hideHave && has(m)} key={m.id} mod={m} mark={marks.of(m.id)} known={marks.ready} places={places} names={names} shape={shape} />)}
                  </div>
                </Scroller>
              )}
        </div>
      </div>
      {drawer && narrow && <Drawer title={st("browse.filter.title")} onClose={() => setDrawer(false)}>{panel}</Drawer>}
    </>
  );
}

function Nothing({ title, hint, action }: { title: string; hint: string; action?: ReactNode }) {
  return (
    <div className="k-bw-trouble" role="status" data-testid="browse-nothing">
      <span className="k-bw-trouble-icon" aria-hidden><FilterX /></span>
      <h2>{title}</h2><p>{hint}</p>
      {action && <div className="k-bw-trouble-do">{action}</div>}
    </div>
  );
}

/** The place a mod is opened from is kept, for the way back. */
const go = (slug: string) => () => { opened.slug = slug; };

/** Who made it (a long name gives way) and when it was updated. */
function By({ name, updated }: { name: string; updated: string }) {
  const st = useSiteT();
  const when = fmtAgo(updated);
  return (
    <p className="k-bw-by who">
      {name && <span className="k-bw-maker" dir="auto">{st("browse.by", { name })}</span>}
      <span title={st("browse.stat.updated", { when })}><span aria-hidden>{name ? "· " : ""}{when}</span><span className="k-bw-read">{st("browse.stat.updated", { when })}</span></span>
    </p>
  );
}

function Card({ hidden, mod, mark, known, places, names, shape }: { hidden: boolean; mod: ModCard; mark: Mark | undefined; known: boolean; places: Places; names: Map<string, string>; shape: "grid" | "list" }) {
  const by = byName(mod);
  const cat = mod.categories[0];
  const chips = (
    <span className="k-bw-tags">
      {mod.adult && <AdultChip />}
      {mod.latest && <ChannelChip channel={mod.latest.channel} />}
      {cat && <CategoryChip id={cat} label={names.get(cat) ?? cat} />}
      {mod.kinds.slice(0, 2).map((k) => <KindChip key={k.id} kind={k} />)}
    </span>
  );
  const stats = (
    <span className="k-bw-stats">
      <Downloads n={mod.downloads} /><Upvotes n={mod.upvotes} />
    </span>
  );
  return (
    <article className="k-bw-card" style={hidden ? { display: "none" } : undefined} data-testid={hidden ? undefined : "browse-card"} data-mod={mod.slug} data-have={mark?.have}>
      <Cover id={mod.id} src={mod.cover?.thumb} icon={mod.icon} title={mod.title} eager blur={mod.adult}>
        {mod.adult && mod.cover && <span className="k-bw-veil"><EyeOff /></span>}
      </Cover>
      <div className="k-bw-card-body">
        <div className="k-bw-card-head">
          <ModIcon id={mod.id} src={mod.icon} title={mod.title} />
          <div>
            <h3 className="k-bw-name" dir="auto"><Link to={`/browse/mod/${encodeURIComponent(mod.slug)}`} data-open={hidden ? undefined : mod.slug} onClick={go(mod.slug)}>{mod.title}</Link></h3>
            <By name={by} updated={mod.updated} />
          </div>
        </div>
        <p className="k-bw-sum" dir="auto">{mod.summary}</p>
        {chips}
        {shape === "list" && stats}
      </div>
      <div className="k-bw-card-foot">
        {shape === "grid" && stats}
        <InstallButton mod={mod} mark={mark} known={known} place={places.now} gameId={places.gameId} />
      </div>
    </article>
  );
}

// ---------------------------------------------------------------- the filters

function Pickable({ on, icon, label, count, onClick, testId, radio }: { on: boolean; icon: ReactNode; label: string; count?: number; onClick: () => void; testId?: string; radio?: boolean }) {
  return (
    <button type="button" role={radio ? "radio" : "checkbox"} aria-checked={on} className="k-bw-choice" data-testid={testId} data-empty={count === 0 && !on ? "" : undefined} onClick={onClick}>
      {icon}<span>{label}</span>{count !== undefined && <b>{short(count)}</b>}
    </button>
  );
}

function ModFilters({ facets, lists, kiln }: { facets: { kinds: FacetCount[]; sides: FacetCount[]; categories: FacetCount[] } | undefined; lists: { kinds: { id: string; label: string }[]; categories: { id: string; label: string }[] } | undefined; kiln: string | null }) {
  const st = useSiteT();
  const { filters, filter } = useBrowse();
  const count = (list: FacetCount[] | undefined, id: string) => (list ? list.find((x) => x.id === id)?.count ?? 0 : undefined);
  const side = (id: SideId) => { const Icon = SIDE_ICON[id]; return <Pickable key={id} on={filters.side === id} icon={<Icon aria-hidden />} label={st(`browse.side.${id}`)} count={count(facets?.sides, id)} onClick={() => filter({ side: filters.side === id ? null : id })} testId={`browse-side-${id}`} />; };
  return (
    <>
      <section className="k-bw-switches">
        <Toggle checked={filters.works} onChange={(works) => filter({ works })} label={st("browse.filter.works")} hint={kiln ? st("browse.filter.worksKiln", { kiln }) : undefined} />
        <Toggle checked={filters.hideHave} onChange={(hideHave) => filter({ hideHave })} label={st("browse.filter.hideHave")} />
        <Toggle checked={filters.hideAdult} onChange={(hideAdult) => filter({ hideAdult })} label={st("browse.filter.hideAdult")} />
      </section>
      <section role="group" aria-label={st("browse.filter.side")}><h2>{st("browse.filter.side")}</h2>{side("client")}{side("server")}</section>
      {!!lists?.categories.length && (
        <section role="group" aria-label={st("browse.filter.category")}><h2>{st("browse.filter.category")}</h2>
          {lists.categories.map((c) => { const Icon = categoryIcon(c.id); return <Pickable key={c.id} on={filters.category.includes(c.id)} icon={<Icon aria-hidden />} label={categoryName(st, c)} count={count(facets?.categories, c.id)} onClick={() => filter({ category: toggled(filters.category, c.id) })} testId={`browse-category-${c.id}`} />; })}
        </section>
      )}
      {!!lists?.kinds.length && (
        <section role="group" aria-label={st("browse.filter.kind")}><h2>{st("browse.filter.kind")}</h2>
          {lists.kinds.map((k) => <Pickable key={k.id} on={filters.kind.includes(k.id)} icon={<KindGlyph kind={k.id} size={16} />} label={kindName(st, k)} count={count(facets?.kinds, k.id)} onClick={() => filter({ kind: toggled(filters.kind, k.id) })} testId={`browse-kind-${k.id}`} />)}
        </section>
      )}
    </>
  );
}

/** The filters of a narrow window: a sheet from the side. Escape and a click beside it close it. */
function Drawer({ title, onClose, children }: { title: string; onClose: () => void; children: ReactNode }) {
  const st = useSiteT();
  const box = useRef<HTMLDivElement>(null);
  const close = useRef(onClose);
  close.current = onClose;
  useCoverPage(true);
  useEffect(() => {
    const before = document.activeElement as HTMLElement | null;
    box.current?.querySelector<HTMLElement>("button, input")?.focus();
    const key = (e: globalThis.KeyboardEvent) => {
      if (e.key === "Escape") { e.preventDefault(); e.stopPropagation(); close.current(); }
      if (e.key !== "Tab" || !box.current) return;
      const all = [...box.current.querySelectorAll<HTMLElement>("button:not([disabled]), input:not([disabled])")];
      const [a, z] = [all[0], all[all.length - 1]];
      if (e.shiftKey && document.activeElement === a) { e.preventDefault(); z?.focus(); }
      else if (!e.shiftKey && document.activeElement === z) { e.preventDefault(); a?.focus(); }
    };
    window.addEventListener("keydown", key, true);
    return () => { window.removeEventListener("keydown", key, true); before?.focus?.(); };
  }, []);
  return createPortal(
    <div className="k-bw-drawer-back" onMouseDown={(e) => { if (e.target === e.currentTarget) onClose(); }}>
      <div ref={box} className="k-bw-drawer k-bw-filters" role="dialog" aria-modal="true" aria-label={title} data-testid="browse-drawer">
        <div className="k-bw-drawer-head"><h2>{title}</h2><Button size="s" variant="primary" onClick={onClose}>{st("browse.filter.done")}</Button></div>
        {children}
      </div>
    </div>,
    document.body,
  );
}

// ---------------------------------------------------------------- modpacks

const SIZES = ["lt10", "10-30", "30+"] as const;
function PacksTab({ there }: { there: boolean }) {
  const st = useSiteT();
  const qc = useQueryClient();
  const { packQ, packSort, packFilters, shape, set } = useBrowse();
  const query = useMemo(() => packQuery({ packQ, packSort, packFilters }), [packQ, packSort, packFilters]);
  const list = usePackList(query, there);
  const id = `packs ${JSON.stringify(query)}`;
  const more = useMore(bk.packs(query), list);
  const have = usePackMarks().data;
  const narrow = useNarrow(960);
  const [drawer, setDrawer] = useState(false);
  const packs = useMemo(() => { const seen = new Set<string>(); return (list.data?.pages ?? []).flatMap((p) => p.data.packs).filter((p) => !seen.has(p.id) && !!seen.add(p.id)); }, [list.data]);
  // (the site has no list of its tags: the ones of what is shown, most used first, and those that are on)
  const tags = useMemo(() => {
    const n = new Map<string, number>(packFilters.tags.map((x) => [x, 0]));
    for (const p of packs) for (const x of p.tags) n.set(x, (n.get(x) ?? 0) + 1);
    return [...n].sort((a, b) => b[1] - a[1] || a[0].localeCompare(b[0])).slice(0, 12).map(([x]) => x);
  }, [packs, packFilters.tags]);
  const trouble = troubleOf(list);
  const patch = useCallback((p: Partial<typeof packFilters>) => set({ packFilters: { ...useBrowse.getState().packFilters, ...p } }), [set]);
  const chips = [
    ...(packQ.trim() ? [{ key: "q", label: `“${packQ.trim()}”`, off: () => set({ packQ: "" }) }] : []),
    ...(packFilters.size ? [{ key: "size", label: st(`browse.packs.size.${packFilters.size}`), off: () => patch({ size: null }) }] : []),
    ...(packFilters.server ? [{ key: "server", label: st("browse.packs.server"), off: () => patch({ server: false }) }] : []),
    ...packFilters.tags.map((x) => ({ key: `t-${x}`, label: x, off: () => patch({ tags: packFilters.tags.filter((y) => y !== x) }) })),
  ];
  const clear = () => set({ packQ: "", packFilters: NO_PACK_FILTERS });
  const panel = (
    <>
      <section className="k-bw-switches"><Toggle checked={packFilters.server} onChange={(server) => patch({ server })} label={st("browse.packs.server")} hint={st("browse.packs.serverHint")} /></section>
      <section role="radiogroup" aria-label={st("browse.packs.sizeTitle")}><h2>{st("browse.packs.sizeTitle")}</h2>
        {SIZES.map((s) => <Pickable key={s} radio on={packFilters.size === s} icon={<Package aria-hidden />} label={st(`browse.packs.size.${s}`)} onClick={() => patch({ size: packFilters.size === s ? null : s })} />)}
      </section>
      {tags.length > 0 && <section role="group" aria-label={st("browse.packs.tags")}><h2>{st("browse.packs.tags")}</h2><div className="k-bw-tagcloud">
        {tags.map((x) => <button key={x} type="button" role="checkbox" aria-checked={packFilters.tags.includes(x)} className="k-bw-chip" onClick={() => patch({ tags: toggled(packFilters.tags, x) })}>{x}</button>)}
      </div></section>}
    </>
  );
  return (
    <>
      <div className="k-bw-bar">
        <SearchBox value={packQ} onChange={(v) => set({ packQ: v })} label={st("browse.search.packs")} />
        {narrow && <button type="button" className="k-bw-pick" aria-haspopup="dialog" data-testid="browse-filters" onClick={() => setDrawer(true)}><SlidersHorizontal aria-hidden /><span>{st("browse.filter.title")}</span>{chips.length > 0 && <b>{chips.length}</b>}</button>}
        <Picker label={st("browse.sort.label")} value={packSort} testId="browse-sort" align="right"
          options={PACK_SORTS.map((s) => { const Icon = PACK_SORT_ICON[s]; return { value: s, label: st(`browse.packs.sort.${s}`), icon: <Icon aria-hidden /> }; })} onChange={(s) => set({ packSort: s })} />
        <ShapeSwitch />
      </div>
      <div className="k-bw-body">
        {!narrow && <aside className="k-bw-filters" aria-label={st("browse.filter.title")} data-testid="browse-filter-panel">{panel}</aside>}
        <div className="k-bw-main">
          {chips.length > 0 && (
            <div className="k-bw-chips" data-testid="browse-chips">
              {chips.map((c) => <button key={c.key} type="button" className="k-bw-on" aria-label={st("browse.filter.off", { name: c.label })} onClick={c.off}><span>{c.label}</span><X aria-hidden /></button>)}
              <button type="button" className="k-link" onClick={clear} data-testid="browse-clear">{st("browse.filter.clear")}</button>
            </div>
          )}
          <OldLine of={list.data?.pages.find((p) => p.asOf)} retry={() => void qc.invalidateQueries({ queryKey: bk.all })} busy={list.isFetching} />
          {trouble && !list.data ? <TroublePanel trouble={trouble} busy={list.isFetching} retry={() => void list.refetch()} />
            : !list.data ? <div className="k-bw-scroll"><Waiting shape={shape} /></div>
              : !packs.length ? <Nothing title={packQ.trim() ? st("browse.packs.nothingWords", { q: packQ.trim() }) : st("browse.packs.nothing")} hint={st("browse.nothing.hint")} action={chips.length ? <Button onClick={clear}>{st("browse.filter.clear")}</Button> : undefined} />
                : (
                  <Scroller id={id} more={!!list.hasNextPage} loading={list.isFetching} failed={more.failed} onMore={more.go}>
                    <div className={`k-bw-cards packs ${shape}`} data-old={list.isPlaceholderData ? "" : undefined}>
                      {packs.map((p) => <PackTile key={p.id} pack={p} mine={have?.[p.id]?.[0]?.name ?? null} shape={shape} />)}
                    </div>
                  </Scroller>
                )}
        </div>
      </div>
      {drawer && narrow && <Drawer title={st("browse.filter.title")} onClose={() => setDrawer(false)}>{panel}</Drawer>}
    </>
  );
}

function PackTile({ pack, mine, shape }: { pack: PackCard; mine: string | null; shape: "grid" | "list" }) {
  const st = useSiteT();
  const stats = (
    <span className="k-bw-stats"><Upvotes n={pack.upvotes} /><Downloads n={pack.installs} /></span>
  );
  return (
    <article className="k-bw-card pack" data-testid="browse-pack" data-pack={pack.slug}>
      <span className="k-bw-packart" aria-hidden><PackPicture id={pack.id} src={pack.icon} className="glow" /><PackPicture id={pack.id} src={pack.icon} /></span>
      <div className="k-bw-card-body">
        <h3 className="k-bw-name" dir="auto"><Link to={`/browse/pack/${encodeURIComponent(pack.slug)}`} data-open={pack.slug} onClick={go(pack.slug)}>{pack.title}</Link></h3>
        <By name={pack.owner?.name ?? ""} updated={pack.updated} />
        <p className="k-bw-sum" dir="auto">{pack.summary}</p>
        <span className="k-bw-tags">
          <span className="k-bw-chip strong"><Package aria-hidden />{st("browse.packs.mods", { count: pack.mods })}</span>
          {pack.serverPack && <span className="k-bw-chip" title={st("browse.packs.serverHint")}>{(() => { const S = SIDE_ICON.server; return <S aria-hidden />; })()}{st("browse.packs.withServer")}</span>}
        </span>
        {shape === "list" && stats}
      </div>
      <div className="k-bw-card-foot">
        {shape === "grid" && stats}
        {mine ? <span className="k-btn k-btn-s k-bw-do is-installed" title={st("browse.packs.haveHint", { name: mine })}><PackageCheck aria-hidden />{st("browse.packs.have")}</span>
          : <Link className="k-btn k-btn-s k-bw-do" to={`/browse/pack/${encodeURIComponent(pack.slug)}`} onClick={go(pack.slug)} tabIndex={-1} aria-hidden>{st("browse.packs.look")}</Link>}
      </div>
    </article>
  );
}

// ---------------------------------------------------------------- Kiln Shaper blueprints

function BlueprintsTab() {
  const st = useSiteT();
  const { blueprintQ, blueprintTag, blueprintSort, shape, set } = useBrowse();
  const { id, list, more, rows } = useGallery();
  const [show, setShow] = useState<WindowOf>(null);
  const sorts: BlueprintSort[] = blueprintQ.trim() ? ["", "top", "downloads", "new"] : ["top", "downloads", "new"];
  const clear = () => set({ blueprintQ: "", blueprintTag: "" });
  return (
    <>
      <div className="k-bw-bar k-bp-bar">
        <SearchBox value={blueprintQ} limit={200} onChange={(v) => set({ blueprintQ: v })} label={st("browse.blueprints.search")} />
        <Picker label={st("browse.packs.tags")} value={blueprintTag} testId="bp-tag"
          options={[{ value: "", label: st("browse.blueprints.all") }, ...blueprintTags.map((value) => ({ value, label: st(`browse.blueprints.tag.t-${value}`) }))]}
          onChange={(v) => set({ blueprintTag: v })} />
        <Picker label={st("browse.sort.label")} value={blueprintSort || sorts[0]} testId="browse-sort" align="right"
          options={sorts.map((value) => ({ value, label: st(value === "top" ? "browse.packs.sort.top" : `browse.sort.${value || "relevance"}`) }))}
          onChange={(v) => set({ blueprintSort: v })} />
        <ShapeSwitch />
      </div>
      <div className="k-bp-bar">
        <span className="k-hint">{st("browse.blueprints.intro")}</span>
        <span className="k-spacer" />
        <Button onClick={() => setShow("code")} data-testid="bp-code">{st("browse.blueprints.code")}</Button>
        <Button variant="primary" onClick={() => setShow("share")} data-testid="bp-share">{st("browse.blueprints.share")}</Button>
      </div>
      {!list.data && list.error ? <Nothing title={problem(list.error)} hint={st("browse.blueprints.again")}
        action={<Button loading={list.isFetching} onClick={() => void list.refetch()}>{st("browse.trouble.again")}</Button>} />
        : !list.data ? <div className="k-bw-scroll"><Waiting shape={shape} /></div>
          : !rows.length && !list.hasNextPage ? <Nothing title={st("browse.blueprints.empty")} hint={st("browse.nothing.hint")}
            action={blueprintQ || blueprintTag ? <Button onClick={clear}>{st("browse.filter.clear")}</Button> : undefined} />
            : <Scroller id={id} more={!!list.hasNextPage || list.isRefetchError} loading={list.isFetching} failed={more.failed} onMore={more.go}>
              <div className={`k-bw-cards ${shape}`}>
                {rows.map((row) => <BlueprintTile key={row.code} row={row} open={() => setShow({ code: row.code })} />)}
              </div>
            </Scroller>}
      <BlueprintWindows show={show} setShow={setShow} />
    </>
  );
}
