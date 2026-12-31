// The Mods lists and Browse point at each other: a mod of the site shows it in its row, its name opens its page here, and
// a mod's page here leads back to the list it is in. Where a mod has its page is read from what Kiln wrote down: the site
// is not asked.
import { useQuery } from "@tanstack/react-query";
import { LayoutGrid } from "lucide-react";
import type { ReactNode } from "react";
import { useNavigate } from "react-router-dom";
import { DeckButton } from "../../../deck/ui";
import { Button } from "../../../ui";
import { keyOf, serverOf } from "../../api";
import { askPage, detailsOf } from "../../flows";
import type { ModInstall, RowMod } from "../../useModInstall";
import { useSiteT } from "../words";
import * as api from "./api";
import { DestinationActions } from "./Destinations";
import { bk, type Mark, type Target } from "./api";
import { useBrowse, type Place, type Places } from "./state";
import "./mine.css";

/** A new answer about a list's mods (their versions changed) is a new question here too; every row shares it. */
const seen = new WeakMap<object, number>();
let count = 0;
const stamp = (x: object) => { if (!seen.has(x)) seen.set(x, ++count); return seen.get(x)!; };

const targetOf = (mi: ModInstall): Target => {
  const server = serverOf(mi.at.profile);
  return server ? { kind: "server", id: server } : { kind: "profile", id: mi.at.profile };
};

/** The page of a list's mod: undefined for a mod that isn't the site's. */
function usePageOf(mi: ModInstall | null, mod: RowMod): { slug: string; target: Target; project: string; versionId: string | null } | undefined {
  const target = mi ? targetOf(mi) : null;
  const q = useQuery({
    queryKey: [...bk.pages(target ?? { kind: "profile", id: "" }), mi ? stamp(mi.data) : 0], enabled: !!target, queryFn: () => api.pages(target!),
    placeholderData: (was, query) => {
      const prev = query?.queryKey[2] as Target | undefined;
      return target && prev?.kind === target.kind && prev.id === target.id ? was : undefined;
    }, staleTime: 60_000, retry: false, refetchOnWindowFocus: false,
  });
  const page = target && mod.kind && mod.entry ? q.data?.[keyOf({ kind: mod.kind, id: mod.id })] : undefined;
  return page && target ? { ...page, slug: page.slug ?? page.project, target } : undefined;
}

/** To a mod's page, with the list it was opened from as the place mods go to. */
function useOpenPage() {
  const nav = useNavigate();
  return (page: { slug: string; target: Target }, versions = false, deck = false) => {
    // The local Mods list follows the active profile. Only a server row picks an alternate destination.
    useBrowse.setState({ picked: page.target.kind === "profile" ? null : page.target });
    nav(`${deck ? "/deck" : ""}/browse/mod/${encodeURIComponent(page.slug)}${versions ? "?tab=versions" : ""}`);
  };
}

/** In a row, beside the mod's kind: it is from the site; a press opens its page. */
export function RowHome({ mi, mod, name }: { mi: ModInstall | null; mod: RowMod; name: string }) {
  const st = useSiteT();
  const page = usePageOf(mi, mod);
  const open = useOpenPage();
  if (!page) return null;
  return (
    <button type="button" className="k-site-from" title={st("browse.mine.sign")} aria-label={st("browse.mine.signAria", { name })} data-testid="row-home" onClick={(e) => { e.stopPropagation(); open(page); }}>
      <LayoutGrid aria-hidden />
    </button>
  );
}

/** A mod's name over its details: of a mod from the site it opens its page. */
export function ModName({ mi, mod, children }: { mi: ModInstall | null; mod: RowMod; children: ReactNode }) {
  const st = useSiteT();
  const page = usePageOf(mi, mod);
  const open = useOpenPage();
  if (!page) return <>{children}</>;
  return <button type="button" className="k-site-name" title={st("browse.mine.open")} data-testid="details-home" onClick={() => open(page)}>{children}</button>;
}

/** The first line of a mod's details: where it is from, and its other versions. */
export function DetailsHome({ mi, mod }: { mi: ModInstall; mod: RowMod }) {
  const st = useSiteT();
  const page = usePageOf(mi, mod);
  const open = useOpenPage();
  if (!page) return null;
  return (
    <div className="k-site-home" data-testid="details-from">
      <span><LayoutGrid aria-hidden />{st("browse.mine.sign")}</span>
      <button type="button" className="k-link" data-testid="details-versions" onClick={() => open(page, true)}>{st("browse.mine.versions")}</button>
      <DestinationActions key={page.project} mod={{ id: page.project, title: "name" in mod && typeof mod.name === "string" ? mod.name : mod.id }}
        version={page.versionId ?? undefined} flush={mi.at.flush} />
    </div>
  );
}

/** The same two ways on a Deck mod's page. */
export function DeckHome({ mi, mod }: { mi: ModInstall; mod: RowMod }) {
  const st = useSiteT();
  const page = usePageOf(mi, mod);
  const open = useOpenPage();
  if (!page) return null;
  return (
    <div className="k-mi-page-line" data-testid="deck-home">
      <p className="deck-note">{st("browse.mine.sign")}</p>
      <DeckButton id="mi-home" onClick={() => open(page, false, true)}>{st("browse.mine.open")}</DeckButton>
      <DeckButton id="mi-versions" onClick={() => open(page, true, true)}>{st("browse.mine.versions")}</DeckButton>
    </div>
  );
}

// ---------------------------------------------------------------- the way back

/** Where a mod the place has can be seen: the Mods list of the profile in use, or the server's. Null: it isn't there, or in
 *  a profile that isn't in use, whose list no page shows. */
export function mineAt(mark: Mark | undefined, place: Place | null, places: Places): { to: string; key: string } | null {
  if (!mark || !place || mark.have !== "installed" || !mark.keys.length) return null;
  const key = mark.keys[0];
  if (place.target.kind === "server") return { to: `/servers/${encodeURIComponent(place.target.id)}/mods?inspect=${encodeURIComponent(key)}`, key };
  return place.target.id === places.active ? { to: detailsOf(key), key } : null;
}

/** On a mod's page, under Installed: to the list it is in, and to its other versions. */
export function MineLinks({ mark, places, onVersions }: { mark: Mark | undefined; places: Places; onVersions: () => void }) {
  const st = useSiteT();
  const nav = useNavigate();
  const place = places.now;
  if (!place || mark?.have !== "installed") return null;
  const mine = mineAt(mark, place, places);
  return (
    <span className="k-bw-mine" data-testid="browse-mine">
      {mine && <Button size="s" onClick={() => nav(mine.to)} data-testid="browse-show">{place.target.kind === "server" ? st("browse.mine.showServer") : st("browse.mine.show")}</Button>}
      <Button size="s" onClick={onVersions} data-testid="browse-others">{st("browse.mine.versions")}</Button>
    </span>
  );
}

/** The Deck's way to the mod in its Mods list. */
export function DeckMine({ mark, places }: { mark: Mark | undefined; places: Places }) {
  const st = useSiteT();
  const nav = useNavigate();
  const mine = mineAt(mark, places.now, places);
  if (!mine) return null;
  return <DeckButton id="bw-show" onClick={() => { askPage(mine.key); nav("/deck/mods"); }}>{st("browse.mine.show")}</DeckButton>;
}
