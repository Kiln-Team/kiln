// The main button stays about the chosen place. When it offers an update or the player picked another
// destination, keep a separate, visible account of what's installed in the current profile.
import { Check } from "lucide-react";
import { useSiteT } from "../words";
import { buttonOf, type Mark, type Project } from "./api";
import { copyDetails, hasCopy, useCurrentCopy } from "./detail";
import { DestinationActions } from "./Destinations";
import { MineLinks } from "./Mine";
import { InstallButton } from "./parts";
import type { Place, Places } from "./state";

function Presence({ place, mark, current, inline }: { place: Place; mark: Mark; current: boolean; inline?: boolean }) {
  const st = useSiteT();
  const where = current ? st("browse.action.current", { name: place.name }) : place.name;
  return (
    <span className="k-bw-presence" role="status" data-testid={current ? "browse-current" : "browse-selected"}>
      {!inline && <span><Check aria-hidden />{st("browse.do.installed")}</span>}
      <small>{copyDetails(st, where, mark)}</small>
    </span>
  );
}

export function ModActions({ mod, mark, known, places, onVersions }: {
  mod: Project; mark?: Mark; known: boolean; places: Places; onVersions: () => void;
}) {
  const st = useSiteT();
  const place = places.now;
  const { current, here, mine } = useCurrentCopy(mod.id, places, mark);
  const latest = mod.latestRelease ?? mod.latestBeta;
  const inButton = !!latest && buttonOf(mark) === "installed";
  const presence = place && hasCopy(mark) && <Presence place={place} mark={mark} current={here} inline={inButton} />;
  return (
    <>
      {!here && current && hasCopy(mine) && <Presence place={current} mark={mine} current />}
      {!inButton && presence}
      {latest ? (
        <InstallButton mod={mod} mark={places.loading ? undefined : mark} known={known && !places.loading} place={place} gameId={places.gameId} large
          detail={inButton ? presence : !here && place ? <small dir="auto">{place.name}</small> : null} />
      ) : <p className="k-bw-note">{st("browse.mod.noVersion")}</p>}
      {latest && <DestinationActions mod={mod} main={place} gameOnly={mod.sides.length > 0 && !mod.sides.includes("server")} />}
      <MineLinks mark={mark} places={places} onVersions={onVersions} />
    </>
  );
}
