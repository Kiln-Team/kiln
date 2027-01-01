// What the Browse pages share: chips, numbers, the one button of a mod (always about the place mods go to), and the
// picker of that place.
import { ArrowUpCircle, Check, ChevronDown, Clock3, Download, RefreshCw, Server, ThumbsUp, TriangleAlert, X, type LucideIcon } from "lucide-react";
import { useId, type CSSProperties, type ReactNode } from "react";
import { formatLocale } from "../../../i18n";
import { taskCancel } from "../../../api/commands";
import { fmtBytes, IconButton, Spinner, toast } from "../../../ui";
import { useDescribedInstallProgress } from "../InstallActivity";
import { useSiteT } from "../words";
import { AdultChip } from "./Adult";
import { buttonOf, type CardButton, type FileLine, type KindLabel, type Mark, type ModCard } from "./api";
import { categoryIcon, KindGlyph } from "./glyphs";
import { letters } from "./Picture";
import { PopMenu } from "./PopMenu";
import { useInstall, usePress, type Pressed } from "./press";
import { categoryName, kindName, kindNeeds } from "./siteNames";
import { placeKey, useBrowse, type Place, type Places } from "./state";

export { AdultChip };

/** 1240 -> "1.2K", in the launcher's language. */
export const short = (n: number) => new Intl.NumberFormat(formatLocale(), { notation: "compact", maximumFractionDigits: 1 }).format(n);
/** 91544 -> "91,544". */
export const many = (n: number) => new Intl.NumberFormat(formatLocale()).format(n);
export const byName = (m: Pick<ModCard, "owner" | "team">) => m.team?.name ?? m.owner?.name ?? "";

export function KindChip({ kind }: { kind: KindLabel }) {
  const st = useSiteT();
  return <span className="k-bw-chip" data-kind={kind.id} title={kindNeeds(st, kind)}><KindGlyph kind={kind.id} size={13} />{kindName(st, kind)}</span>;
}
export function CategoryChip({ id, label }: { id: string; label: string }) {
  const st = useSiteT();
  const Icon = categoryIcon(id);
  return <span className="k-bw-chip"><Icon aria-hidden />{categoryName(st, { id, label })}</span>;
}
export function ChannelChip({ channel }: { channel: string }) {
  const st = useSiteT();
  if (channel === "release") return null;
  return <span className="k-bw-chip k-bw-beta">{channel === "beta" || channel === "alpha" ? st(`browse.channel.${channel}`) : channel}</span>;
}

/** A number with its icon; its words are read out and stand in its title. */
export function Stat({ icon: Icon, value, words }: { icon: LucideIcon; value: ReactNode; words: string }) {
  return <span className="k-bw-stat" title={words}><Icon aria-hidden /><span aria-hidden>{value}</span><span className="k-bw-read">{words}</span></span>;
}
export function Downloads({ n }: { n: number }) {
  const st = useSiteT();
  return <Stat icon={Download} value={short(n)} words={st("browse.stat.downloads", { count: n, n: many(n) })} />;
}
export function Upvotes({ n }: { n: number }) {
  const st = useSiteT();
  return <Stat icon={ThumbsUp} value={short(n)} words={st("browse.stat.upvotes", { count: n, n: many(n) })} />;
}

// ---------------------------------------------------------------- the button

const FACE: Record<CardButton | "going", LucideIcon> = {
  install: Download, add: Download, elsewhere: Download, installed: Check, waiting: Clock3, update: ArrowUpCircle, "update-kiln": RefreshCw, "older-kiln": TriangleAlert, unchecked: RefreshCw, going: Download,
};

/** An optional file's size, and that it is a download by hand where Kiln does not install it. */
export const fileFacts = (st: ReturnType<typeof useSiteT>, f: FileLine) => [fmtBytes(f.size), ...(f.installs ? [] : [st("browse.need.byHand")])].join(" · ");

/** What the one button of a mod says for `place`, and the longer word about it. A copy from elsewhere is there, so a card says
 *  "Installed" and a press still asks to replace it; `detail` (the mod's page, which names the copy beside it) says "Replace". */
export function doWords(st: ReturnType<typeof useSiteT>, mark: Mark | undefined, place: Place, detail = false): { state: CardButton; words: string; hint: string } {
  const state = buttonOf(mark);
  const words = {
    install: st("browse.do.install"), add: st("browse.do.install"), elsewhere: st(detail ? "install.replace" : "browse.do.installed"), installed: st("browse.do.installed"), waiting: st("browse.do.waiting"),
    update: st("browse.do.update", { version: mark?.offer?.version ?? "" }), "update-kiln": st("browse.do.updateKiln"), "older-kiln": st("browse.do.olderKiln"), unchecked: st("browse.do.unchecked"),
  }[state];
  const here = mark?.version ?? "";
  const hint = {
    install: st("browse.do.hint.install", { place: place.name }), add: st("browse.do.hint.add", { place: place.name }),
    elsewhere: st(`browse.do.hint.elsewhere.${mark?.from ?? "file"}`), waiting: st("browse.do.hint.waiting"),
    installed: mark?.pack ? st("browse.do.hint.pack", { pack: mark.pack }) : mark?.stays ? st("browse.do.hint.stays", { version: here }) : !mark?.on ? st("browse.do.hint.off", { version: here })
      : st("browse.do.hint.installed", { version: here, place: place.name }),
    update: st("browse.do.hint.update", { version: here, place: place.name }),
    "update-kiln": st("browse.do.hint.updateKiln", { version: mark?.offer?.version ?? "" }), "older-kiln": st("browse.do.hint.olderKiln"), unchecked: st("browse.do.hint.unchecked"),
  }[state];
  return { state, words, hint };
}

/** The one button of a mod: what it says is true for `place`. `mark` undefined with `known` false: not known yet, a calm
 *  shape in the button's size. */
export function InstallButton({ mod, mark, known, place, gameId, large, detail }: { mod: Pressed; mark: Mark | undefined; known: boolean; place: Place | null; gameId: string | null; large?: boolean; detail?: ReactNode }) {
  const st = useSiteT();
  const install = useInstall();
  const press = usePress(place?.target ?? null, mod.id);
  const size = large ? " k-btn-l" : " k-btn-s";
  if (!place) return <span className={`k-btn k-bw-do${size}`} data-testid="browse-do" data-state="nowhere" aria-disabled="true">{st("browse.do.install")}</span>;
  if (press) return <InstallProgress name={mod.title} press={press} large={large} />;
  if (!mark && !known) return <span className={`k-btn k-bw-do wait${size}`} data-testid="browse-do" data-state="asking" aria-hidden><Faces shown="install" large={large} icon={<Download aria-hidden />} text={st("browse.do.install")} /></span>;
  const { state, words, hint } = doWords(st, mark, place, large);
  const copy = state === "elsewhere" && !large;
  const Icon = copy ? Check : FACE[state];
  const cls = `k-btn k-bw-do${size} is-${state}${state === "update" || (large && ["install", "add", "elsewhere"].includes(state)) ? " k-btn-primary" : ""}`;
  const face = <Faces shown={state === "installed" || copy ? "installed" : state === "install" || state === "add" || state === "elsewhere" ? "install" : "own"} large={large} icon={<Icon aria-hidden />} text={words} />;
  if (state === "installed" || state === "waiting") return <span className={cls} title={hint} data-testid="browse-do" data-state={state}>{face}{detail}<span className="k-bw-read">{hint}</span></span>;
  return (
    <button type="button" className={cls} title={hint} aria-label={st("browse.do.aria", { what: detail ? [words, place.name].join(" · ") : words, name: mod.title })} data-testid="browse-do" data-state={state} onClick={() => void install(place, gameId, mod, { mark })}>
      {face}{detail}
    </button>
  );
}

/** An addition can be running for a different destination than the page's main button. */
export function InstallProgress({ name, press, large, testId = "browse-do" }: {
  name: string; press: NonNullable<ReturnType<typeof usePress>>; large?: boolean; testId?: string;
}) {
  const st = useSiteT();
  const tipId = useId();
  const info = useDescribedInstallProgress(press.task);
  const size = large ? " k-btn-l" : " k-btn-s";
  const fallbackPct = press.progress === null ? null : Math.round(Math.max(0, Math.min(1, press.progress)) * 100);
  const pct = info ? info.percent : fallbackPct;
  const bytesHint = press.bytes ? st("browse.do.bytes", { done: fmtBytes(press.bytes.done), total: fmtBytes(press.bytes.total) }) : undefined;
  const hint = info?.summary ?? bytesHint;
  const bar = (
    <span className="k-bw-do-wrap">
      <span
        className={`k-btn k-bw-do going${pct === null ? " indeterminate" : ""}${size}`}
        tabIndex={0}
        role="progressbar"
        aria-valuemin={0}
        aria-valuemax={100}
        aria-valuenow={pct ?? undefined}
        aria-valuetext={hint}
        aria-label={st("browse.do.goingAria", { name })}
        aria-describedby={hint ? tipId : undefined}
        title={hint}
        data-testid={testId}
        data-state="going"
        style={{ "--p": `${pct ?? 0}%` } as CSSProperties}
      >
        <span className="k-bw-do-bar" aria-hidden />
        <Faces shown="going" large={large} icon={<Spinner />} text={large && pct !== null ? st("browse.do.goingPct", { pct }) : st("browse.do.going")} />
      </span>
      {hint && <span id={tipId} className="k-bw-do-tip" role="tooltip" data-testid="browse-do-detail">{hint}</span>}
    </span>
  );
  if (!large || !press.task) return bar;
  return <span className="k-bw-do-row">{bar}<IconButton label={st("browse.do.cancel")} icon={<X />} onClick={() => void taskCancel(press.task!).catch((e) => toast.error(e))} /></span>;
}

/** Install, Installing and Installed are stacked in one cell, so a card keeps its shape from the press to the tick in
 *  every language. Only the face in use is seen and read out. */
function Faces({ shown, icon, text, large }: { shown: "install" | "going" | "installed" | "own"; icon: ReactNode; text: string; large?: boolean }) {
  const st = useSiteT();
  if (shown === "own") return <span className="k-bw-faces"><span className="k-bw-face">{icon}<span>{text}</span></span></span>;
  const room = [st("browse.do.install"), st("browse.do.installed"), large ? st("browse.do.goingPct", { pct: 100 }) : st("browse.do.going")];
  return (
    <span className="k-bw-faces">
      <span className="k-bw-face">{icon}<span>{text}</span></span>
      {room.map((w) => <span key={w} className="k-bw-face room" aria-hidden><Download /><span>{w}</span></span>)}
    </span>
  );
}

// ---------------------------------------------------------------- where mods go

export function PlaceMark({ place }: { place: Place }) {
  return place.target.kind === "server"
    ? <span className="k-bw-place-mark server" aria-hidden><Server /></span>
    : <span className="k-bw-place-mark" aria-hidden>{letters(place.name)}</span>;
}

/** "Adding to: Ember run": every button on the page is about it. */
export function PlacePicker({ places }: { places: Places }) {
  const st = useSiteT();
  const { now, profiles, servers, active } = places;
  if (!now) return places.loading ? null : <span className="k-bw-place-none">{st("browse.place.none")}</span>;
  const item = (p: Place) => ({
    key: placeKey(p.target), icon: <PlaceMark place={p} />, label: p.name, hint: p.target.kind === "profile" && p.target.id === active ? st("browse.place.inUse") : undefined,
    checked: placeKey(p.target) === placeKey(now.target), onSelect: () => useBrowse.setState({ picked: p.target.kind === "profile" && p.target.id === active ? null : p.target }),
  });
  return (
    <span className="k-bw-place">
      <span className="k-bw-place-word" id="k-bw-place-word">{st("browse.place.word")}</span>
      <PopMenu label={st("browse.place.pick")} align="right" testId="browse-place-list"
        trigger={(p) => (
          <button type="button" className="k-bw-pick k-bw-place-pick" aria-label={st("browse.place.aria", { name: now.name })} data-testid="browse-place" data-place={placeKey(now.target)} {...p}>
            <PlaceMark place={now} /><span>{now.name}</span><ChevronDown className="k-bw-pick-down" aria-hidden />
          </button>
        )}
        groups={[{ title: st("browse.place.profiles"), items: profiles.map(item) }, { title: st("browse.place.servers"), items: servers.map(item) }]} />
    </span>
  );
}
