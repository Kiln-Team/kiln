// Automatic game-art scheduling (components/GameArt.tsx) and quiet mod-only task tray filtering (ui/TaskProgress.tsx).
import { expect, test } from "bun:test";
import type { AssetsStatus, Task, TaskId } from "../src/api/commands";
import { ART_DEFER_MS, ART_SETTLE_MS, ArtAutoScheduler, artWork, hasArtWriter, nextArtWork, stuckArtWork } from "../src/components/GameArt";
import { nextQuietRevealMs, QUIET_MODDED_MS, shownTasks, type TaskTiming } from "../src/ui/TaskProgress";

function makeClock() {
  let now = 10_000;
  let nextId = 1;
  const timers = new Map<number, { at: number; fn: () => void }>();
  return {
    now: () => now,
    setTimeout: (fn: () => void, ms: number) => {
      const id = nextId++;
      timers.set(id, { at: now + ms, fn });
      return id as unknown as ReturnType<typeof setTimeout>;
    },
    clearTimeout: (id: ReturnType<typeof setTimeout>) => {
      timers.delete(id as unknown as number);
    },
    advance(ms: number) {
      const target = now + ms;
      while (true) {
        let pick: [number, { at: number; fn: () => void }] | null = null;
        for (const entry of timers.entries()) {
          if (entry[1].at <= target && (!pick || entry[1].at < pick[1].at)) pick = entry;
        }
        if (!pick) break;
        timers.delete(pick[0]);
        now = pick[1].at;
        pick[1].fn();
      }
      now = target;
    },
  };
}

const flush = () => new Promise<void>((r) => setTimeout(r, 0));

function makeStatus(over: Partial<NonNullable<AssetsStatus["editor"]["modded"]>> = {}): AssetsStatus {
  return {
    root: "/tmp/kiln",
    editor: {
      present: true,
      bytes: 100,
      source: "game",
      build: "1326332",
      gameId: "client-steam",
      gameBuild: "1326332",
      current: true,
      canExtract: true,
      task: null,
      modded: {
        items: 1,
        icons: 0,
        current: false,
        version: "oldver",
        inputFingerprint: "fp-1",
        generated: "2026-12-31T00:00:00Z",
        mods: ["alpha"],
        ...over,
      },
    },
    admin: { map: true, catalog: true, bytes: 100, current: true, canExtract: true },
  };
}

test("several rapid mod changes close together settle into a single automatic run", async () => {
  const clock = makeClock();
  const starts: Array<{ kind: string; sig: string }> = [];
  const scheduler = new ArtAutoScheduler({
    refreshStatus: () => {},
    start: async (kind, sig) => { starts.push({ kind, sig }); },
    setTimeout: clock.setTimeout,
    clearTimeout: clock.clearTimeout,
    now: clock.now,
  });

  const sig1 = artWork(makeStatus({ inputFingerprint: "aaa" }), "editor")!;
  const sig2 = artWork(makeStatus({ inputFingerprint: "bbb" }), "editor")!;
  const sig3 = artWork(makeStatus({ inputFingerprint: "ccc" }), "editor")!;
  expect(sig1).not.toBe(sig2);
  expect(sig2).not.toBe(sig3);

  scheduler.update({ enabled: true, gameActive: false, artRunning: false, writersBusy: false, work: { kind: "editor", sig: sig1 } });
  clock.advance(1000);
  scheduler.update({ enabled: true, gameActive: false, artRunning: false, writersBusy: false, work: { kind: "editor", sig: sig2 } });
  clock.advance(1000);
  scheduler.update({ enabled: true, gameActive: false, artRunning: false, writersBusy: false, work: { kind: "editor", sig: sig3 } });
  clock.advance(ART_SETTLE_MS - 1);
  expect(starts).toEqual([]);

  clock.advance(1);
  await flush();
  expect(starts).toEqual([{ kind: "editor", sig: sig3 }]);
  scheduler.dispose();
});

test("background cook and installs hold automatic art work until they finish and settle, then run once", async () => {
  const clock = makeClock();
  const starts: Array<{ kind: string; sig: string }> = [];
  let refreshes = 0;
  let currentWork: { kind: "editor"; sig: string } | null = { kind: "editor", sig: "editor|1" };
  const scheduler = new ArtAutoScheduler({
    refreshStatus: () => {
      refreshes++;
      currentWork = { kind: "editor", sig: "editor|post-cook" };
      scheduler.update({ enabled: true, gameActive: false, artRunning: false, writersBusy: false, work: currentWork });
    },
    start: async (kind, sig) => {
      starts.push({ kind, sig });
      currentWork = null;
    },
    setTimeout: clock.setTimeout,
    clearTimeout: clock.clearTimeout,
    now: clock.now,
  });

  // Mod install runs: nothing starts.
  scheduler.update({ enabled: true, gameActive: false, artRunning: false, writersBusy: true, work: currentWork });
  clock.advance(10_000);
  expect(starts).toEqual([]);
  expect(refreshes).toBe(0);

  // Install ends, then background cook starts 2 s later (within ART_SETTLE_MS): still nothing starts.
  scheduler.update({ enabled: true, gameActive: false, artRunning: false, writersBusy: false, work: currentWork });
  clock.advance(2_000);
  expect(starts).toEqual([]);
  expect(refreshes).toBe(0);
  scheduler.update({ enabled: true, gameActive: false, artRunning: false, writersBusy: true, work: { kind: "editor", sig: "editor|2" } });
  clock.advance(15_000);
  expect(starts).toEqual([]);
  expect(refreshes).toBe(0);

  // Background cook finishes and workspace stays quiet for ART_SETTLE_MS: one refresh and one run.
  scheduler.update({ enabled: true, gameActive: false, artRunning: false, writersBusy: false, work: { kind: "editor", sig: "editor|2" } });
  clock.advance(ART_SETTLE_MS - 1);
  expect(starts).toEqual([]);
  expect(refreshes).toBe(0);

  clock.advance(1);
  await flush();
  expect(refreshes).toBe(1);
  expect(starts).toEqual([{ kind: "editor", sig: "editor|post-cook" }]);
  scheduler.dispose();
});

test("scheduler resumes cleanly after dispose (React StrictMode remount)", async () => {
  const clock = makeClock();
  const starts: Array<{ kind: string; sig: string }> = [];
  const scheduler = new ArtAutoScheduler({
    refreshStatus: () => {},
    start: async (kind, sig) => { starts.push({ kind, sig }); },
    setTimeout: clock.setTimeout,
    clearTimeout: clock.clearTimeout,
    now: clock.now,
  });

  scheduler.update({ enabled: true, gameActive: false, artRunning: false, writersBusy: false, work: { kind: "character", sig: "character|1" } });
  scheduler.dispose();
  clock.advance(ART_SETTLE_MS * 2);
  expect(starts).toEqual([]);

  scheduler.resume();
  scheduler.update({ enabled: true, gameActive: false, artRunning: false, writersBusy: false, work: { kind: "character", sig: "character|1" } });
  clock.advance(ART_SETTLE_MS);
  await flush();
  expect(starts).toEqual([{ kind: "character", sig: "character|1" }]);
  scheduler.dispose();
});

test("a canceled or refused run starts again at a later check, a failed one after ten minutes", async () => {
  for (const how of ["defer", "recordFailure"] as const) {
    const clock = makeClock();
    let starts = 0;
    const input = { enabled: true, gameActive: false, artRunning: false, writersBusy: false, work: { kind: "editor" as const, sig: "editor|1" } };
    const scheduler: ArtAutoScheduler = new ArtAutoScheduler({
      refreshStatus: () => {},
      start: async (_kind, sig) => { starts++; scheduler[how](sig); },
      setTimeout: clock.setTimeout,
      clearTimeout: clock.clearTimeout,
      now: clock.now,
    });
    scheduler.update(input);
    clock.advance(ART_SETTLE_MS);
    await flush();
    expect(starts).toBe(1);
    // the status is read again right after the run, and nothing changed: it does not start over and over
    scheduler.update(input);
    clock.advance(ART_DEFER_MS - 1);
    await flush();
    expect(starts).toBe(1);
    // the next check, a minute after the first
    clock.advance(ART_DEFER_MS);
    scheduler.update(input);
    clock.advance(ART_SETTLE_MS);
    await flush();
    expect(starts).toBe(how === "defer" ? 2 : 1);
    clock.advance(10 * 60 * 1000);
    scheduler.update(input);
    clock.advance(ART_SETTLE_MS);
    await flush();
    expect(starts).toBe(how === "defer" ? 3 : 2);
    scheduler.dispose();
  }
});

test("only the mods' overlay waits for installs and cooks; the game's own art does not", () => {
  const kinds = ["editor", "admin", "character"] as const;
  const mods = makeStatus();
  expect(nextArtWork(mods, kinds, false)?.kind).toBe("editor");
  expect(nextArtWork(mods, kinds, true)).toBeNull();
  // the map or the character's art is not held up by the overlay that waits
  expect(nextArtWork({ ...mods, admin: { ...mods.admin, map: false } }, kinds, true)?.kind).toBe("admin");
  // the first start after an install, and a game update: made at once also while the mods cook
  const first = { ...mods, editor: { ...mods.editor, present: false, source: null, modded: null } } as AssetsStatus;
  expect(nextArtWork(first, kinds, true)?.kind).toBe("editor");
  expect(nextArtWork({ ...mods, editor: { ...mods.editor, current: false } }, kinds, true)?.kind).toBe("editor");
  expect(nextArtWork(makeStatus({ current: true }), kinds, false)).toBeNull();
});

test("an overlay that is still out of date after its run is not made again and again", () => {
  const after = makeStatus({ version: "newver", inputFingerprint: "fp-1" });
  after.editor.task = "the run itself";
  // the state the next status check finds
  expect(stuckArtWork("fp-1", after)).toBe(artWork(makeStatus({ version: "newver", inputFingerprint: "fp-1" }), "editor"));
  expect(stuckArtWork("fp-1", makeStatus({ inputFingerprint: "fp-2" }))).toBeNull(); // a mod changed meanwhile
  expect(stuckArtWork("fp-1", makeStatus({ current: true }))).toBeNull();
  expect(stuckArtWork(undefined, after)).toBeNull();
});

test("hasArtWriter detects running background cook, installs, and direct profile activations", () => {
  const mk = (id: string, kind: string, state: Task["state"] = "running"): Task =>
    ({ id, kind, title: kind, state, progress: null, message: null, started: "2026-12-31T00:00:00Z", finished: null });

  expect(hasArtWriter({}, {})).toBe(false);
  expect(hasArtWriter({ a: mk("a", "cook_ahead", "done") }, {})).toBe(false);
  expect(hasArtWriter({ a: mk("a", "cook_ahead", "running") }, {})).toBe(true);
  expect(hasArtWriter({ a: mk("a", "library_add", "queued") }, {})).toBe(true);
  expect(hasArtWriter({ a: mk("a", "modpack_install", "running") }, {})).toBe(true);
  expect(hasArtWriter({ a: mk("a", "runtime_install", "running") }, {})).toBe(true);
  for (const kind of ["crucible_install", "crucible_own_update", "crucible_repair"]) expect(hasArtWriter({ a: mk("a", kind) }, {})).toBe(true);
  expect(hasArtWriter({ a: mk("a", "app_assets_import", "running") }, {})).toBe(false);
  expect(hasArtWriter({}, { "client-steam": true })).toBe(true);
});

test("task tray hides fast mod-only refreshes (<3 s) while showing longer ones, game art, and errors", () => {
  const t0 = 1_798_700_000_000;
  const iso = (ms: number) => new Date(ms).toISOString();
  const make = (id: string, over: Partial<Task> = {}): Task => ({
    id,
    kind: "app_assets_import",
    title: "Preparing game art",
    state: "running",
    stage: "modded",
    progress: null,
    message: null,
    started: iso(t0),
    finished: null,
    ...over,
  });

  // 1. Running mod-only refresh: hidden before 3 s, revealed at 3 s.
  const runFast = make("m1");
  const timingsFast: Record<TaskId, TaskTiming> = { m1: { seen: t0 } };
  expect(shownTasks({ m1: runFast }, ["m1"], t0 + 500, timingsFast)).toEqual([]);
  expect(nextQuietRevealMs({ m1: runFast }, ["m1"], t0 + 500, timingsFast)).toBe(QUIET_MODDED_MS - 500);
  expect(shownTasks({ m1: runFast }, ["m1"], t0 + QUIET_MODDED_MS - 1, timingsFast)).toEqual([]);
  expect(shownTasks({ m1: runFast }, ["m1"], t0 + QUIET_MODDED_MS, timingsFast)).toEqual(["m1"]);
  expect(nextQuietRevealMs({ m1: runFast }, ["m1"], t0 + QUIET_MODDED_MS, timingsFast)).toBeNull();

  // 2. Done within 3 s: stays completely hidden from the tray.
  const doneFast = make("m2", { state: "done", finished: iso(t0 + 1800) });
  expect(shownTasks({ m2: doneFast }, ["m2"], t0 + 5000, { m2: { seen: t0, ended: t0 + 1800 } })).toEqual([]);
  expect(shownTasks({ m2: doneFast }, ["m2"], t0 + 5000)).toEqual([]);

  // 3. Done after >= 3 s: stays shown in the tray as today.
  const doneSlow = make("m3", { state: "done", finished: iso(t0 + 4200) });
  expect(shownTasks({ m3: doneSlow }, ["m3"], t0 + 5000, { m3: { seen: t0, ended: t0 + 4200 } })).toEqual(["m3"]);
  expect(shownTasks({ m3: doneSlow }, ["m3"], t0 + 5000)).toEqual(["m3"]);

  // 4. Error on a fast mod-only refresh: ALWAYS shown immediately.
  const failedFast = make("m4", { state: "failed", finished: iso(t0 + 150), error: { code: "io", message: "disk full" } });
  expect(shownTasks({ m4: failedFast }, ["m4"], t0 + 200, { m4: { seen: t0, ended: t0 + 150 } })).toEqual(["m4"]);

  // 5. Game's own art (no "modded" stage) and character/map extractions ALWAYS show immediately.
  const gameArt = make("g1", { stage: undefined });
  const charArt = make("c1", { title: "Preparing character art", stage: undefined });
  expect(shownTasks({ g1: gameArt, c1: charArt }, ["g1", "c1"], t0 + 100, { g1: { seen: t0 }, c1: { seen: t0 } })).toEqual(["g1", "c1"]);
  expect(nextQuietRevealMs({ g1: gameArt, c1: charArt }, ["g1", "c1"], t0 + 100)).toBeNull();
});
