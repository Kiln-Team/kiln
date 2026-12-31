// The Adult label: on a mod's card and page, and wherever a list names a mod of the site.
import { useSiteT } from "../words";
import "./chip.css";

export function AdultChip() {
  const st = useSiteT();
  return <span className="k-bw-chip k-bw-adult" data-testid="adult-chip" title={st("browse.adult.hint")}>{st("browse.adult.chip")}</span>;
}
