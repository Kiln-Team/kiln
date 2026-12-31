import { expect, test } from "bun:test";
import { fill, flatten } from "../src/i18n/format";
import { describeInstallProgress, formatEta } from "../src/modInstall/site/InstallActivity";
import {
  applyBytesEvent,
  DISPLAY_CADENCE_MS,
  formatSpeed,
  MIN_SPEED_SPAN_MS,
  PAUSE_RESET_MS,
  snapshotTransfer,
  STALL_THRESHOLD_MS,
  type TransferTrack,
} from "../src/modInstall/site/installProgress";
import enWords from "../src/modInstall/site/words/en.json";

const table = flatten(enWords);
const st = (key: string, params?: Record<string, string | number>) => fill(table[key], params ? [params] : [], "en");

const target = { kind: "profile" as const, id: "ember-run" };
const ev = (patch: Partial<Parameters<typeof applyBytesEvent>[1]> & { done: number; total: number }) => ({
  task: "t-1",
  project: "",
  target,
  ...patch,
});

const MB = 1024 * 1024;

test("start: no speed or ETA before enough time and wire bytes arrive", () => {
  let track: TransferTrack | undefined;
  track = applyBytesEvent(track, ev({ done: 0, total: 100 * MB, stage: "download" }), 1_000);
  expect(snapshotTransfer(track, 1_000)).toMatchObject({ speedBps: null, etaSeconds: null, stalledSeconds: null });

  // Too soon (< MIN_SPEED_SPAN_MS): still no number.
  track = applyBytesEvent(track, ev({ done: 2 * MB, total: 100 * MB, stage: "download" }), 1_000 + MIN_SPEED_SPAN_MS - 100);
  expect(snapshotTransfer(track, 1_300)).toMatchObject({ speedBps: null, etaSeconds: null });

  // Once >= MIN_SPEED_SPAN_MS with bytes, speed and ETA appear.
  track = applyBytesEvent(track, ev({ done: 5 * MB, total: 100 * MB, stage: "download" }), 1_500);
  const snap = snapshotTransfer(track, 1_500)!;
  expect(snap.speedBps).toBeCloseTo(10 * MB, -4);
  expect(snap.etaSeconds).toBe(10); // 95 MB / 10 MB/s = 9.5 -> ceil 10 s
});

test("steady download: rolling window smooths speed and updates calmly (at most twice a second)", () => {
  let track: TransferTrack | undefined;
  track = applyBytesEvent(track, ev({ done: 0, total: 157 * MB, stage: "download" }), 0);
  // 8 MB/s steady for 1 second -> first speed shown at t = 500 ms.
  track = applyBytesEvent(track, ev({ done: 4 * MB, total: 157 * MB, stage: "download" }), 500);
  const first = snapshotTransfer(track, 500)!;
  expect(first.speedBps).toBeCloseTo(8 * MB, -4);

  // Spike 200 ms later (< DISPLAY_CADENCE_MS): displayed speed holds steady until cadence expires.
  track = applyBytesEvent(track, ev({ done: 12 * MB, total: 157 * MB, stage: "download" }), 700);
  const held = snapshotTransfer(track, 700)!;
  expect(held.speedBps).toBe(first.speedBps);
  expect(held.etaSeconds).toBe(first.etaSeconds);

  // Once DISPLAY_CADENCE_MS passes (t = 1000 ms), displayed speed refreshes cleanly.
  track = applyBytesEvent(track, ev({ done: 16 * MB, total: 157 * MB, stage: "download" }), 500 + DISPLAY_CADENCE_MS);
  const refreshed = snapshotTransfer(track, 1_000)!;
  expect(refreshed.speedBps).toBeCloseTo(16 * MB, -4);
});

test("resume: excludes resumed bytes from speed calculation and labels 'Continues at'", () => {
  let track: TransferTrack | undefined;
  const total = 157 * MB;
  const resumed = 40 * MB;
  // Starts at 40 MB already on disk.
  track = applyBytesEvent(track, ev({ done: resumed, total, resumed, stage: "download" }), 10_000);
  expect(snapshotTransfer(track, 10_000)).toMatchObject({ resumed, speedBps: null, etaSeconds: null });

  // 1 second later, 8 MB of new wire bytes arrived (48 MB total). Speed must be 8 MB/s, NOT 48 MB/s.
  track = applyBytesEvent(track, ev({ done: 48 * MB, total, resumed, stage: "download" }), 11_000);
  const snap = snapshotTransfer(track, 11_000)!;
  expect(snap.speedBps).toBeCloseTo(8 * MB, -4);
  expect(snap.etaSeconds).toBe(Math.ceil((109 * MB) / (8 * MB)));

  const described = describeInstallProgress(snap, undefined, st, "Ember run");
  expect(described.resumedText).toBe("Continues at 40 MB");
  expect(described.amountText).toBe("48 MB of 157 MB");
  expect(described.rateText).toContain("8.0 MB/s");
});

test("a file that starts over, or the next one, no longer says where an earlier one continued", () => {
  const total = 157 * MB;
  let track = applyBytesEvent(undefined, ev({ done: 40 * MB, total, resumed: 40 * MB, stage: "download" }), 0);
  track = applyBytesEvent(track, ev({ done: 44 * MB, total, resumed: 40 * MB, stage: "download" }), 500);
  // what was there was not the file: it is thrown away and all of it comes again (`resumed` is left out at 0)
  track = applyBytesEvent(track, ev({ done: 0, total, stage: "download" }), 1_000);
  track = applyBytesEvent(track, ev({ done: 8 * MB, total, stage: "download" }), 2_000);
  const snap = snapshotTransfer(track, 2_000)!;
  expect(snap.resumed).toBe(0);
  expect(snap.speedBps).toBeCloseTo(8 * MB, -4);
  expect(describeInstallProgress(snap, undefined, st).resumedText).toBeNull();
});

test("without a task yet, and for the step after the download on a server, it still says what it does", () => {
  expect(describeInstallProgress(null, undefined, st, "Ember run")).toMatchObject({ stepText: "Installing in Ember run…", percent: null });
  expect(describeInstallProgress(null, undefined, st).stepText).toBe("Installing…");
  const adding = { kind: "server_mods_add", stage: null };
  expect(describeInstallProgress(null, adding, st, "Hollow Lab").stepText).toBe("Putting it into Hollow Lab");
});

test("pause and 10 s silence: replaces frozen speed with stall message and recovers cleanly on resume", () => {
  let track: TransferTrack | undefined;
  const total = 100 * MB;
  track = applyBytesEvent(track, ev({ done: 0, total, stage: "download" }), 0);
  track = applyBytesEvent(track, ev({ done: 10 * MB, total, stage: "download" }), 1_000);
  expect(snapshotTransfer(track, 1_000)!.speedBps).toBeCloseTo(10 * MB, -4);

  // Just before 10 s silence: not yet stalled.
  expect(snapshotTransfer(track, 1_000 + STALL_THRESHOLD_MS - 100)!.stalledSeconds).toBeNull();

  // At 12 s of silence: speed & ETA cleared, stall message shown.
  const stalled = snapshotTransfer(track, 13_000)!;
  expect(stalled.stalledSeconds).toBe(12);
  expect(stalled.speedBps).toBeNull();
  expect(stalled.etaSeconds).toBeNull();
  const stalledDesc = describeInstallProgress(stalled, undefined, st, "Ember run");
  expect(stalledDesc.stalled).toBe(true);
  expect(stalledDesc.rateText).toBe("No data from kiln.nexus for 12 seconds, still trying");
  // (an update may come from GitHub or Nexus Mods)
  expect(describeInstallProgress(stalled, { kind: "mod_updates_update", stage: "download" }, st).rateText).toBe("No data for 12 seconds, still trying");

  // Recovery after pause (> PAUSE_RESET_MS): stall clears, old pre-pause window discarded, no distorted speed.
  expect(13_500 - 1_000).toBeGreaterThan(PAUSE_RESET_MS);
  track = applyBytesEvent(track, ev({ done: 12 * MB, total, stage: "download" }), 13_500);
  const recovering = snapshotTransfer(track, 13_500)!;
  expect(recovering.stalledSeconds).toBeNull();
  expect(recovering.speedBps).toBeNull(); // waiting for fresh post-pause span

  // 1 second later at 4 MB/s -> reports clean 4.0 MB/s.
  track = applyBytesEvent(track, ev({ done: 16 * MB, total, stage: "download" }), 14_500);
  const recovered = snapshotTransfer(track, 14_500)!;
  expect(recovered.speedBps).toBeCloseTo(4 * MB, -4);
  expect(recovered.etaSeconds).toBe(Math.ceil((84 * MB) / (4 * MB)));
});

test("end and stage transitions: never frozen at 100%, Library copy has no download step, multi-mod labels show", () => {
  let track: TransferTrack | undefined;
  const total = 50 * MB;
  track = applyBytesEvent(track, ev({ done: 0, total, stage: "download", item: 2, items: 3, itemName: "Core Lib" }), 0);
  track = applyBytesEvent(track, ev({ done: 25 * MB, total, stage: "download", item: 2, items: 3, itemName: "Core Lib" }), 1_000);
  const mid = describeInstallProgress(snapshotTransfer(track, 1_000), undefined, st, "Ember run");
  expect(mid.percent).toBe(50);
  expect(mid.itemText).toBe("2 of 3 · Core Lib");

  // Download hits 100% bytes while engine hasn't sent next stage yet: bar switches to indeterminate (null), never frozen at 100%.
  track = applyBytesEvent(track, ev({ done: total, total, stage: "download", item: 2, items: 3, itemName: "Core Lib" }), 2_000);
  const atEnd = describeInstallProgress(snapshotTransfer(track, 2_000), undefined, st, "Ember run");
  expect(atEnd.percent).toBeNull();
  expect(atEnd.rateText).toBeNull();

  // Check / unpack / switch steps.
  track = applyBytesEvent(track, ev({ done: total, total, stage: "check" }), 2_100);
  expect(describeInstallProgress(snapshotTransfer(track, 2_100), undefined, st, "Ember run")).toMatchObject({
    stepText: "Checking the download",
    percent: null,
    amountText: null,
  });
  track = applyBytesEvent(track, ev({ done: total, total, stage: "import" }), 2_400);
  expect(describeInstallProgress(snapshotTransfer(track, 2_400), undefined, st, "Ember run")).toMatchObject({
    stepText: "Unpacking",
    percent: null,
  });
  // The task still holds the download's last share (0.99): the bar of the unpacking does not stand there.
  const unpacking = { kind: "mod_install", stage: "import", progress: 0.99 };
  expect(describeInstallProgress(snapshotTransfer(track, 2_400), unpacking, st, "Ember run").percent).toBeNull();

  // Library-only install: straight to "switch", no download step or byte counts.
  const libTrack = applyBytesEvent(undefined, ev({ done: 0, total: 0, stage: "switch" }), 3_000);
  const libDesc = describeInstallProgress(snapshotTransfer(libTrack, 3_000), undefined, st, "Ember run");
  expect(libDesc.stepText).toBe("Putting it into Ember run");
  expect(libDesc.amountText).toBeNull();
  expect(libDesc.rateText).toBeNull();
  expect(libDesc.percent).toBeNull();
});

test("formatSpeed and formatEta format calm readable text", () => {
  expect(formatSpeed(8.4 * MB)).toBe("8.4 MB/s");
  expect(formatSpeed(520 * 1024)).toBe("520 KB/s");
  expect(formatEta(12, st)).toBe("about 12 s left");
  expect(formatEta(125, st)).toBe("about 2 min left");
  expect(formatEta(3_900, st)).toBe("about 1 h 5 min left");
});
