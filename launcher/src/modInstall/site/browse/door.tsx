// What the rest of the launcher takes of Browse (../../index.tsx hands it on, ../../off.tsx has the stand-ins): its place in
// the header, its pages, the Deck's, and the Add menu of the Mods lists. Function declarations: the header's list
// (shell/nav.ts) asks for its pages while modules still load.
import { FileUp, LayoutGrid } from "lucide-react";
import { cloneElement, lazy, Suspense, type ButtonHTMLAttributes, type ReactElement, type ReactNode } from "react";
import { Route, useNavigate } from "react-router-dom";
import { useDistribution } from "../../../api/hooks";
import { useServers } from "../../../pages/servers/serverApi";
import type { NavItem } from "../../../shell/nav";
import { Skeleton } from "../../../ui";
import { siteT, useSiteT } from "../words";
import type { Target } from "./api";
import { PopMenu } from "./PopMenu";
import { takesMods, useBrowse } from "./state";

const BrowsePage = lazy(() => import("./Browse"));
const ModPage = lazy(() => import("./Mod"));
const PackPage = lazy(() => import("./Pack"));
const DeckBrowse = lazy(() => import("./Deck"));
const DeckMod = lazy(() => import("./Deck").then((m) => ({ default: m.DeckMod })));
const DeckPack = lazy(() => import("./Deck").then((m) => ({ default: m.DeckPack })));

/** Pages of the header that not every build has, after Play. */
export function morePages(): NavItem[] {
  return [{ get label() { return siteT("browse.title"); }, to: "/browse", id: "browse" }];
}
/** Whether this launcher shows a page of the header (one that says so of its pages alone). */
export function usePageHere(): (id: string) => boolean {
  const direct = useDistribution() === "direct";
  return (id) => id !== "browse" || direct;
}
/** Where a player with no mods yet finds some: the button's words, and where it leads on the desktop and on the Deck. */
export function useFindMods(): { label: string; to: string; deck: string; tabsHint: string } | null {
  const st = useSiteT();
  return usePageHere()("browse") ? { label: st("browse.add.browse"), tabsHint: st("browse.tabsHint"), to: "/browse", deck: "/deck/browse" } : null;
}
/** The Nexus page is not the only place to look for mods in: it goes by its own name then. */
export function nexusName(): string | null { return "Nexus Mods"; }

const wait = (el: ReactNode) => <Suspense fallback={<div className="k-page"><Skeleton lines={4} /></div>}>{el}</Suspense>;
export function pageRoutes(): ReactElement[] {
  return [
    <Route key="browse" path="browse" element={wait(<BrowsePage />)} />,
    <Route key="browse-mod" path="browse/mod/:slug" element={wait(<ModPage />)} />,
    <Route key="browse-pack" path="browse/pack/:slug" element={wait(<PackPage />)} />,
  ];
}
/** The Deck's tab after Home, and its pages. */
export function moreDeckTabs(): { to: `/deck/${string}`; readonly label: string }[] {
  return [{ to: "/deck/browse", get label() { return siteT("browse.title"); } }];
}
export function deckRoutes(): ReactElement[] {
  const quiet = (el: ReactNode) => <Suspense fallback={null}>{el}</Suspense>;
  return [
    <Route key="browse" path="browse" element={quiet(<DeckBrowse />)} />,
    <Route key="browse-mod" path="browse/mod/:slug" element={quiet(<DeckMod />)} />,
    <Route key="browse-pack" path="browse/pack/:slug" element={quiet(<DeckPack />)} />,
  ];
}

/** The Add button of a Mods list: Browse first, then the button's own way (a file). `into`: the list is a server's. The
 *  button keeps its look; a build without Browse has it as it is. */
export function AddMenu({ into, children }: { into?: Target; children: AddButton }) {
  // While the build is unknown a click would briefly take the button's old action.
  const distribution = useDistribution();
  if (!distribution) return cloneElement(children, { disabled: true });
  if (distribution !== "direct") return children;
  return into ? <ServerAdd into={into}>{children}</ServerAdd> : <AddChoices>{children}</AddChoices>;
}
type AddButton = ReactElement<ButtonHTMLAttributes<HTMLButtonElement>>;
/** (a server Kiln can't write to is no place to browse for) */
function ServerAdd({ into, children }: { into: Target; children: AddButton }) {
  const server = useServers().data?.find((s) => s.id === into.id);
  return server && takesMods(server) ? <AddChoices into={into}>{children}</AddChoices> : children;
}
function AddChoices({ into, children }: { into?: Target; children: AddButton }) {
  const st = useSiteT();
  const nav = useNavigate();
  const own = children.props;
  return (
    <PopMenu label={st("browse.add.menu")} testId="mods-add-menu" align="right"
      trigger={(p) => cloneElement(children, { ...p, disabled: false, title: undefined })}
      groups={[{ items: [
        { key: "browse", icon: <LayoutGrid aria-hidden />, label: st("browse.add.browse"), hint: st("browse.add.browseHint"), testId: "mods-add-browse",
          onSelect: () => { useBrowse.setState({ picked: into ?? null, tab: "mods" }); nav("/browse"); } },
        { key: "file", icon: <FileUp aria-hidden />, label: st("browse.add.file"), hint: own.disabled ? own.title : st("browse.add.fileHint"), disabled: own.disabled, testId: "mods-add-file",
          onSelect: () => (own.onClick as (() => void) | undefined)?.() },
      ] }]} />
  );
}
