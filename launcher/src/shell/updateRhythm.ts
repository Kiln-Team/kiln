// When automatic mod updates look for something new (shell/modUpdates.tsx; docs/kiln/launcher/catalog.md "When it runs"):
// soon after the launcher starts, then about every hour, and soon after the game closes when the last look is over an
// hour old. Never while the game or a task runs.

const SECOND = 1000;
const MINUTE = 60 * SECOND;
export const HOUR = 60 * MINUTE;
/** Busy: how long until the next try. */
export const BUSY = 30 * SECOND;

/** How long to wait for the next check. `last`: when the last one began (null: none, or it did not get to its end).
 *  Due: in 10 to 30 seconds. Else once it is an hour old, and up to 15 minutes more, so that not every launcher asks in
 *  the same minute. `rand`: 0..1. */
export function automaticDelay(last: number | null, now: number, rand: number): number {
  const age = last === null ? HOUR : now - last;
  // (a clock set back since: due)
  return age < 0 || age >= HOUR ? 10 * SECOND + rand * 20 * SECOND : HOUR - age + rand * 15 * MINUTE;
}

export interface AutomaticRhythm {
  idle: () => boolean;
  /** One check and what installs after it. False, or a throw: it did not get to its end (Play ended it, no network). */
  run: () => Promise<boolean>;
  now?: () => number;
  rand?: () => number;
  /** Tests: the first delay and the busy one, in milliseconds. */
  test?: number;
}

/** Across mounts: the watcher starts again whenever the game starts or closes. */
const memory: { last: number | null } = { last: null };
export const forgetRhythmForTests = () => { memory.last = null; };

/** Keeps the rhythm until the returned function is called. A run cut short is made up for soon after the next start of
 *  the rhythm (the game closed); while it goes on, a failure waits for the next hour, as every source holds its own
 *  pause after one. */
export function keepRhythm({ idle, run, now = Date.now, rand = Math.random, test }: AutomaticRhythm): () => void {
  let ended = false;
  let checking = false;
  let timer: ReturnType<typeof setTimeout>;
  const tick = async () => {
    if (!idle()) { timer = setTimeout(tick, test ?? BUSY); return; }
    const began = now();
    checking = true;
    const done = await run().catch(() => false);
    checking = false;
    if (ended) return;
    memory.last = done ? began : null;
    timer = setTimeout(tick, automaticDelay(began, now(), rand()));
  };
  timer = setTimeout(tick, test ?? automaticDelay(memory.last, now(), rand()));
  return () => {
    ended = true;
    clearTimeout(timer);
    if (checking) memory.last = null;
  };
}
