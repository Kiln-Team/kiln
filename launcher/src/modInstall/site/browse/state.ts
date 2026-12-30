// What the Browse pages remember: the words, filters and sorting (they survive opening a mod and coming back), the
// place in each list, how the list looks, and where mods go. The site is asked through ./api.ts alone.
import { type QueryClient, useInfiniteQuery, useQueries, useQuery, useQueryClient } from "@tanstack/react-query";
import { useEffect, useMemo, useRef } from "react";
import { create } from "zustand";
import { useActiveProfile, useGame, useProfiles } from "../../../api/hooks";
import { useServers, type ServerInstanceX } from "../../../pages/servers/serverApi";
import * as api from "./api";
import type { Answer, KindId, Mark, ModCard, ModPage, ModQuery, PackPage, PackQuery, PackSort, SideId, Sort, Target, Trouble } from "./api";
import { bk } from "./api";

// ---------------------------------------------------------------- an answer as a query's result

/** The site could not be read. Its words are in ./Trouble.tsx. */
export class SiteError extends Error {
  constructor(readonly trouble: Trouble) { super(trouble.why); }
}
/** A newer question took this one's place: nothing to show, and asked again the next time it is looked at. */
export class Replaced extends Error {}

/** What the site said, and since when if it is an older answer. */
export interface Said<T> { data: T; asOf: string | null; trouble: Trouble | null }
export function said<T>(a: Answer<T>): Said<T> {
  if (a.state === "ok") return { data: a.data, asOf: a.asOf, trouble: a.trouble };
  if (a.state === "failed") throw new SiteError(a.trouble);
  throw new Replaced("replaced");
}
/** Why a query has nothing to show; null while it is asked, or when it has something. */
export const troubleOf = (q: { error: unknown }): Trouble | null =>
  q.error instanceof SiteError ? q.error.trouble : q.error && !(q.error instanceof Replaced) ? { why: "bad-answer", retryAfter: null, min: null } : null;

const MINUTE = 60_000;
const read = { retry: false, refetchOnWindowFocus: false, refetchOnReconnect: false, gcTime: 30 * MINUTE } as const;

// ---------------------------------------------------------------- filters

export type Tab = "mods" | "packs" | "blueprints";
export type Shape = "grid" | "list";
export interface Filters { kind: KindId[]; category: string[]; side: SideId | null; works: boolean; hideHave: boolean; hideAdult: boolean }
export const NO_FILTERS: Filters = { kind: [], category: [], side: null, works: true, hideHave: false, hideAdult: false };
/** What "Clear" goes back to: the defaults, so what works with the player's Kiln stays on. Hiding Adult mods is a choice
 *  that is kept: only its own switch takes it back. */
export const clearedFilters = (f: Filters): Filters => ({ ...NO_FILTERS, hideAdult: f.hideAdult });
/** There is something for "Clear" to take away. */
export const canClear = (q: string, f: Filters) => !!q.trim() || f.kind.length > 0 || f.category.length > 0 || !!f.side || f.hideHave;
export interface PackFilters { tags: string[]; size: "lt10" | "10-30" | "30+" | null; server: boolean }
export const NO_PACK_FILTERS: PackFilters = { tags: [], size: null, server: false };

/** `relevance` only means something with words. */
export const SORTS: Sort[] = ["relevance", "trending", "downloads", "upvotes", "updated", "new", "name"];
export const PACK_SORTS: PackSort[] = ["top", "installs", "updated", "new"];

const KEPT = "kiln.browse";
interface Kept { shape: Shape; hideAdult: boolean }
function kept(): Kept {
  const was: Kept = { shape: "grid", hideAdult: false };
  try {
    const got = JSON.parse(localStorage.getItem(KEPT) ?? "{}") as Partial<Kept>;
    return { shape: got.shape === "list" ? "list" : "grid", hideAdult: got.hideAdult === true };
  } catch { return was; }
}
const keep = (k: Kept) => { try { localStorage.setItem(KEPT, JSON.stringify(k)); } catch { /* this run only */ } };

interface BrowseStore {
  tab: Tab;
  q: string;
  sort: Sort | null;
  filters: Filters;
  blueprintQ: string;
  blueprintTag: string;
  blueprintSort: import("./blueprints/api").Sort;
  packQ: string;
  packSort: PackSort;
  packFilters: PackFilters;
  shape: Shape;
  /** The player's pick of where mods go; null: the profile in use. */
  picked: Target | null;
  set: (patch: Partial<Omit<BrowseStore, "set" | "filter">>) => void;
  filter: (patch: Partial<Filters>) => void;
}
const first = kept();
export const useBrowse = create<BrowseStore>((set, get) => ({
  tab: "mods", q: "", sort: null, filters: { ...NO_FILTERS, hideAdult: first.hideAdult }, packQ: "", packSort: "top", packFilters: NO_PACK_FILTERS,
  blueprintQ: "", blueprintTag: "", blueprintSort: "",
  shape: first.shape, picked: null,
  set: (patch) => {
    set(patch);
    if (patch.shape) keep({ shape: patch.shape, hideAdult: get().filters.hideAdult });
  },
  filter: (patch) => {
    set((s) => ({ filters: { ...s.filters, ...patch } }));
    if (patch.hideAdult !== undefined) keep({ shape: get().shape, hideAdult: patch.hideAdult });
  },
}));

/** How far each list was scrolled, by its question, and the card that was opened: coming back finds both. */
export const places = new Map<string, number>();
export const opened: { slug: string | null } = { slug: null };

export const toggled = <T,>(list: T[], x: T): T[] => (list.includes(x) ? list.filter((y) => y !== x) : [...list, x]);
/** The sorting in use: the player's, else best match with words and most downloaded without. */
export const sortOf = (s: { sort: Sort | null; q: string }): Sort => (s.sort && (s.sort !== "relevance" || s.q.trim()) ? s.sort : s.q.trim() ? "relevance" : "downloads");

export function modQuery(s: Pick<BrowseStore, "q" | "sort" | "filters">): ModQuery {
  const f = s.filters;
  return {
    ...(s.q.trim() ? { q: s.q.trim() } : {}), ...(f.kind.length ? { kind: f.kind } : {}), ...(f.category.length ? { category: f.category } : {}),
    ...(f.side ? { side: f.side } : {}), ...(f.works ? { works: true } : {}), ...(f.hideAdult ? { hideAdult: true } : {}), sort: sortOf(s),
  };
}
export const packQuery = (s: Pick<BrowseStore, "packQ" | "packSort" | "packFilters">): PackQuery => ({
  ...(s.packQ.trim() ? { q: s.packQ.trim() } : {}), ...(s.packFilters.tags.length ? { tags: s.packFilters.tags } : {}), ...(s.packFilters.size ? { size: s.packFilters.size } : {}),
  ...(s.packFilters.server ? { server: true } : {}), sort: s.packSort,
});

// ---------------------------------------------------------------- where mods go

/** `folder`: a server whose folder is on this PC (a modpack can only go into one of those). */
export interface Place { target: Target; name: string; folder?: boolean }
export const placeKey = (t: Target) => `${t.kind}/${t.id}`;

export interface Places {
  gameId: string | null;
  /** Where Install puts a mod now; null: there is no profile and no server yet. */
  now: Place | null;
  profiles: Place[];
  servers: Place[];
  /** The profile in use. */
  active: string | null;
  loading: boolean;
}
/** Kiln can write to this server's mods. */
export const takesMods = (s: ServerInstanceX): boolean => s.runner !== "control" && (s.kind !== "local" || ["remote", "rented"].includes(s.runner ?? "") || !!s.dir);
/** The places a mod can go to: every profile, and the servers Kiln can write to. `deck`: profiles alone (that UI has no
 *  server pages). */
export function usePlaces(deck = false): Places {
  const { game, loading } = useGame();
  const gameId = game?.id ?? null;
  const profiles = useProfiles();
  const servers = useServers();
  const active = useActiveProfile(gameId);
  // A re-applied profile can have different mods and switches without changing its id. Game events
  // refresh the activation separately from Browse's local marks.
  const qc = useQueryClient();
  const previous = useRef(active.data);
  useEffect(() => {
    const was = previous.current;
    const now = active.data;
    previous.current = now;
    if (now && was && now.gameId === was.gameId && now.profileId === was.profileId && now.generation !== was.generation) {
      void qc.invalidateQueries({ queryKey: [...bk.marks, { kind: "profile", id: now.profileId }] });
    }
  }, [qc, active.data]);
  const picked = useBrowse((s) => s.picked);
  return useMemo(() => {
    const ps: Place[] = (profiles.data ?? []).map((p) => ({ target: { kind: "profile", id: p.id }, name: p.name }));
    const ss: Place[] = deck ? [] : (servers.data ?? []).filter(takesMods)
      .map((s) => ({ target: { kind: "server", id: s.id }, name: s.name, folder: s.kind === "local" && !!s.dir }));
    const all = [...ps, ...ss];
    const mine = active.data?.profileId ?? null;
    const pendingServer = !deck && picked?.kind === "server" && servers.isPending;
    const now = pendingServer ? null : (picked && all.find((x) => placeKey(x.target) === placeKey(picked))) || ps.find((x) => x.target.id === mine) || ps[0] || ss[0] || null;
    return { gameId, now, profiles: ps, servers: ss, active: mine, loading: loading || pendingServer || profiles.isPending || (!!gameId && active.isPending) };
  }, [profiles.data, profiles.isPending, servers.data, servers.isPending, active.data, active.isPending, picked, gameId, loading, deck]);
}

// ---------------------------------------------------------------- reads

/** Whether the catalog is there, and once the site's list of updates, so the cards know what is new. */
export function useOpen() {
  const qc = useQueryClient();
  const q = useQuery({ queryKey: bk.open, queryFn: async () => said(await api.open()), staleTime: 5 * MINUTE, ...read });
  const there = q.isSuccess;
  useEffect(() => {
    if (!there) return;
    let live = true;
    void api.check().then((a) => { if (live && a.state === "ok") void qc.invalidateQueries({ queryKey: bk.marks }); }).catch(() => {});
    return () => { live = false; };
  }, [there, qc]);
  return q;
}
export const useLists = (enabled = true) => useQuery({ queryKey: bk.lists, enabled, queryFn: async () => said(await api.lists()), staleTime: 60 * MINUTE, ...read });

type Page = ModPage | PackPage | api.VersionPage | api.ChangesPage;
const rows = (p: Page) => "mods" in p ? p.mods : "packs" in p ? p.packs : "entries" in p ? p.entries : p.versions;

/** A successful HTTP reply can still send us in circles. Reject it before appending it to the cache.
 *  On a refresh the old pages are stale, so only compare with them when extending the list. */
function checkedPage<T extends Page>({ client, queryKey, pageParam }: { client: QueryClient; queryKey: readonly unknown[]; pageParam: string | null }, a: Answer<T>) {
  const page = said(a);
  const next = page.data.next;
  if (next === null) return page;
  const past = client.getQueryData<{ pages: Said<T>[]; pageParams: unknown[] }>(queryKey);
  const append = pageParam !== null && past && !past.pageParams.includes(pageParam);
  const ids = new Set(append ? past.pages.flatMap((p) => rows(p.data).map((x) => x.id)) : []);
  if (!next || next === pageParam || (append && past.pageParams.includes(next)) || !rows(page.data).some((x) => !ids.has(x.id))) {
    throw new SiteError({ why: "bad-answer", min: null, retryAfter: null });
  }
  return page;
}

export function useMods(query: ModQuery, target: Target | null, gameId: string | null, on: boolean) {
  // (the target only matters to the question of what works with its Kiln)
  const of = query.works ? target : null;
  return useInfiniteQuery({
    queryKey: bk.search(query, of), enabled: on, initialPageParam: null as string | null, staleTime: 5 * MINUTE, ...read,
    queryFn: async (ctx) => checkedPage(ctx, await api.search(query, of, gameId, ctx.pageParam)),
    getNextPageParam: (last: Said<ModPage>) => last.data.next,
    placeholderData: (was) => was,
  });
}
export const useFacets = (query: ModQuery, target: Target | null, gameId: string | null, on: boolean) => {
  const of = query.works ? target : null;
  return useQuery({ queryKey: bk.facets(query, of), enabled: on, staleTime: 5 * MINUTE, ...read, queryFn: async () => said(await api.facets(query, of, gameId)), placeholderData: (was) => was });
};
export const usePackList = (query: PackQuery, on: boolean) => useInfiniteQuery({
  queryKey: bk.packs(query), enabled: on, initialPageParam: null as string | null, staleTime: 5 * MINUTE, ...read,
  queryFn: async (ctx) => checkedPage(ctx, await api.packs(query, ctx.pageParam)),
  getNextPageParam: (last: Said<PackPage>) => last.data.next,
  placeholderData: (was) => was,
});
/** Restart a rejected cursor once per list. Reset just this query so a long list does not replay every
 *  previous request. All other failures wait for a press, even if the end of the list is still on screen. */
export function useMore(queryKey: readonly unknown[], list: { isFetchNextPageError: boolean; isRefetchError: boolean; isFetching: boolean; error: unknown; fetchNextPage: (options: { cancelRefetch: boolean }) => unknown }) {
  const qc = useQueryClient();
  const id = JSON.stringify(queryKey);
  const lost = list.isFetchNextPageError && troubleOf(list)?.why === "bad-cursor";
  const restarted = useRef("");
  // A transient failure during the automatic restart is not a prompt to press More.
  const restarting = lost && restarted.current !== id;
  const reset = () => qc.resetQueries({ queryKey, exact: true });
  useEffect(() => {
    if (!lost || list.isFetching || restarted.current === id) return;
    restarted.current = id;
    void qc.resetQueries({ queryKey, exact: true });
  }, [lost, list.isFetching, id, qc, queryKey]);
  return {
    go: () => { if (!restarting && !list.isFetching) void (lost || list.isRefetchError ? reset() : list.fetchNextPage({ cancelRefetch: false })); },
    failed: !restarting && (list.isFetchNextPageError || list.isRefetchError),
  };
}

/** At most one speculative page per scroll position. Local filtering must never cause another site request. */
export function useAutoMore(box: React.RefObject<HTMLDivElement | null>, end: React.RefObject<HTMLDivElement | null>, enabled: boolean, go: () => void) {
  const next = useRef(go);
  next.current = go;
  const last = useRef<number | null>(null);
  useEffect(() => {
    const root = box.current, button = end.current;
    if (!enabled || !root || !button) return;
    const near = () => {
      if (root.scrollTop === last.current || root.scrollHeight - root.scrollTop - root.clientHeight > 700) return;
      last.current = root.scrollTop;
      next.current();
    };
    root.addEventListener("scroll", near, { passive: true });
    near();
    return () => root.removeEventListener("scroll", near);
  }, [enabled, box, end]);
}

export const useMod = (slug: string) => useQuery({ queryKey: bk.project(slug), queryFn: async () => said(await api.project(slug)), staleTime: MINUTE, ...read });
export const useVersion = (id: string | null) => useQuery({ queryKey: bk.version(id ?? ""), enabled: !!id, queryFn: async () => said(await api.version(id!)), staleTime: 5 * MINUTE, ...read });
export const useVersions = (projectId: string | null, target: Target | null, gameId: string | null, on: boolean) => useInfiniteQuery({
  queryKey: bk.versions(projectId ?? "", target), enabled: on && !!projectId, initialPageParam: null as string | null, staleTime: MINUTE, ...read,
  queryFn: async (ctx) => checkedPage(ctx, await api.versions(projectId!, target, gameId, ctx.pageParam)), getNextPageParam: (last) => last.data.next,
});
export const useChanges = (projectId: string | null, on: boolean) => useInfiniteQuery({
  queryKey: bk.changelogs(projectId ?? ""), enabled: on && !!projectId, initialPageParam: null as string | null, staleTime: 5 * MINUTE, ...read,
  queryFn: async (ctx) => checkedPage(ctx, await api.changelogs(projectId!, ctx.pageParam)), getNextPageParam: (last) => last.data.next,
});
export const usePack = (slug: string) => useQuery({ queryKey: bk.pack(slug), queryFn: async () => said(await api.pack(slug)), staleTime: MINUTE, ...read });
export const usePackVersions = (slug: string, on: boolean) => useQuery({ queryKey: bk.packVersions(slug), enabled: on, queryFn: async () => said(await api.packVersions(slug)), staleTime: MINUTE, ...read });

/** What the target has of these mods, asked page by page: a page that joins leaves the others as they are. `undefined`:
 *  not known yet. */
export function useMarks(pages: ModCard[][] | string[][], target: Target | null, gameId: string | null): { of: (id: string) => Mark | undefined; ready: boolean; kiln: api.Works | null; silent: string | null } {
  const lists = useMemo(() => pages.map((p) => p.map((m) => (typeof m === "string" ? m : m.id))), [pages]);
  const got = useQueries({
    queries: lists.map((ids) => ({
      queryKey: target ? [...bk.marksOf(target, ids), gameId] : [...bk.marks, "none"], enabled: !!target && ids.length > 0, staleTime: 0, retry: false, refetchOnWindowFocus: false,
      queryFn: () => api.marks(ids, target!, gameId),
    })),
    combine: (all) => ({ data: all.map((q) => q.data), pending: all.some((q) => q.isPending && q.fetchStatus !== "idle"), failed: all.map((q) => q.isError) }),
  });
  return useMemo(() => {
    const marks: Record<string, Mark> = Object.assign({}, ...got.data.map((d) => d?.marks ?? {}));
    const one = got.data.find((d) => d);
    return { of: (id) => marks[id], ready: !got.pending, kiln: one?.kiln ?? null, silent: one?.silent ?? null };
  }, [got]);
}
export const usePackMarks = () => useQuery({ queryKey: bk.packMarks, queryFn: api.packMarks, staleTime: 0, retry: false, refetchOnWindowFocus: false });
