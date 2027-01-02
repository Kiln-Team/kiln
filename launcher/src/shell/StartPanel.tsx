// The start's bar on the Play page (and the bar alone on the Deck's Home): the running step's line (a status), the bar
// (a progressbar with the step and the time left as its text), the time left or the first start's sentence (where the
// number comes from on hover) with the start's running time, the mods being prepared side by side, and, where there is
// room, every step: the done ones with what they took, the running one, the ones to come with what they usually take.
// shell/startProgress.ts has the words. `action` sits after the time left, on its line when there is room (Play's "Stop
// waiting" while Steam has not started the game).
import type { ReactNode } from "react";
import type { PreStart, StartTimeline } from "../api/commands";
import { calmText, cleanModName, cooking, countText, displayStepLabel, isDataDecodeStep, spokenLine, startWords, stepTime } from "./startProgress";
import { clock } from "./play";
import { isolateModName } from "../ui/taskTitle";
import { useT } from "../i18n";

/** The running step's line. It may count every second ("model 3 of 14"), so a screen reader is not told of each change of
 *  it but of the work itself, beside it (shell/startProgress.ts spokenLine). */
export function StartLine({ t: tl, words, prep, className, title }: { t: StartTimeline; words: ReturnType<typeof startWords>; prep?: PreStart | null; className: string; title?: string }) {
  return (
    <>
      <p className={className} role="status" aria-live="off" title={title}>{words.line}</p>
      <span className="k-sr-only" aria-live="polite" data-testid="start-spoken">{spokenLine(tl, prep)}</span>
    </>
  );
}

/** How long the start has run, "02:14": something on the screen moves whatever the step says. */
export function StartClock({ t: tl, className = "k-start-clock" }: { t: StartTimeline; className?: string }) {
  return <span className={className} data-testid="start-clock">{clock(Math.max(0, Math.floor(tl.atMs / 1000)))}</span>;
}

/** The mods being prepared side by side, in the order they began: each with how far its tool says it is and how long it
 *  has run; at most `max` rows, then how many more. One mod is the start's own line. */
export function CookMods({ t: tl, max, className = "k-start-mods" }: { t: StartTimeline; max: number; className?: string }) {
  const t = useT();
  const mods = cooking(tl)?.cook.mods ?? [];
  if (mods.length < 2) return null;
  const shown = mods.length > max ? mods.slice(0, max - 1) : mods;
  return (
    <ul className={className} aria-label={t("shell.startPanel.modsAria")} data-testid="start-mods">
      {shown.map((m, i) => (
        <li key={`${m.ms} ${m.name} ${shown.slice(0, i).filter((x) => x.ms === m.ms && x.name === m.name).length}`}>
          <span className="k-start-modname">{isolateModName(cleanModName(m.name))}</span>
          <span className="k-start-modcount">{countText(m)}</span>
          <span className="k-start-time">{clock(Math.max(0, Math.floor((tl.atMs - m.ms) / 1000)))}</span>
        </li>
      ))}
      {shown.length < mods.length && <li className="k-start-more">{t("shell.startPanel.andMore", { count: mods.length - shown.length })}</li>}
    </ul>
  );
}

/** The sentence about large mods, when this start is one it is true for (shell/startProgress.ts calmText). */
export function CalmLine({ t: tl, className = "k-start-calm" }: { t: StartTimeline; className?: string }) {
  const text = calmText(tl);
  return text ? <p className={className} data-testid="start-calm">{text}</p> : null;
}

export function StartBar({ t: tl, words, className = "k-start-bar" }: { t: StartTimeline; words: ReturnType<typeof startWords>; className?: string }) {
  const t = useT();
  return (
    <div className={className + (words.first ? " by-steps" : "")} role="progressbar" aria-label={t("shell.startPanel.barAria")} aria-valuemin={0} aria-valuemax={100}
      aria-valuenow={words.pct} aria-valuetext={words.valueText} data-phase={tl.phase}>
      <i style={{ width: `${Math.max(1.5, words.pct)}%` }} />
    </div>
  );
}

export function StartProgress({ t: tl, prep, action }: { t: StartTimeline; prep?: PreStart | null; action?: ReactNode }) {
  const t = useT();
  const words = startWords(tl, prep);
  const steps = tl.steps.filter((s) => s.state !== "skipped");
  return (
    <div className="k-start" data-testid="start-progress">
      <StartLine t={tl} words={words} prep={prep} className="k-hero-say k-start-line" title={words.line} />
      <StartBar t={tl} words={words} />
      <div className="k-start-leftrow">
        <p className={"k-start-left" + (tl.estimate.slow ? " k-tone-warn" : "")} title={words.basis ?? undefined} data-testid="start-left">
          {words.left}
          {words.basis && <span className="k-start-basis"> {words.basis}.</span>}
        </p>
        <StartClock t={tl} />
        {action}
      </div>
      <CalmLine t={tl} />
      <CookMods t={tl} max={5} />
      <ol className="k-start-steps" aria-label={t("shell.startPanel.stepsAria")}>
        {steps.map((s) => (
          <li key={s.id} className={`k-start-step is-${s.state}`} aria-current={s.state === "running" ? "step" : undefined}>
            <span className="k-start-dot" aria-hidden />
            <span className="k-start-name">{
              s.state === "running"
                ? displayStepLabel(s)
                : s.state === "done" && s.id === "cook"
                  ? t("shell.startPanel.cookingMods")
                  : isDataDecodeStep(s)
                    ? t("shell.startProgress.dataDecodeStep")
                    : s.label
            }</span>
            <span className="k-start-time">{stepTime(s)}</span>
          </li>
        ))}
      </ol>
    </div>
  );
}
