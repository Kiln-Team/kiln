// When automatic updates look for something new (src/shell/updateRhythm.ts): at the start, every hour, after the game,
// while something else runs, and after a failure. Time is this test's.
import { afterEach, beforeEach, expect, jest, setSystemTime, test } from "bun:test";
import { automaticDelay, forgetRhythmForTests, HOUR, keepRhythm } from "../src/shell/updateRhythm";

const SECOND = 1000;
const MINUTE = 60 * SECOND;
let now = 0;
/** When each check began. */
let checks: number[] = [];
let busy = false;
/** How the next checks end. */
let answer: () => Promise<boolean> = async () => true;
let stop: (() => void) | undefined;

const start = (rand = 0.5) => {
  stop = keepRhythm({ idle: () => !busy, run: () => { checks.push(now); return answer(); }, now: () => now, rand: () => rand });
};
/** Lets time pass, second by second, and what waits for a check's end run. */
const pass = async (ms: number) => {
  for (let i = 0; i < ms / SECOND; i++) {
    now += SECOND;
    jest.advanceTimersByTime(SECOND);
    await Promise.resolve(); await Promise.resolve(); await Promise.resolve();
  }
};

beforeEach(() => { jest.useFakeTimers(); setSystemTime(); now = 1_800_000_000_000; checks = []; busy = false; answer = async () => true; forgetRhythmForTests(); });
afterEach(() => { stop?.(); stop = undefined; jest.useRealTimers(); });

test("the first check comes within 30 seconds of the start, then one about every hour, not all at the same minute", async () => {
  expect([automaticDelay(null, 0, 0), automaticDelay(null, 0, 1)]).toEqual([10 * SECOND, 30 * SECOND]);
  expect([automaticDelay(0, 0, 0), automaticDelay(0, 0, 1)]).toEqual([HOUR, 75 * MINUTE]);
  const began = now;
  start(0);
  await pass(30 * SECOND);
  expect(checks).toEqual([began + 10 * SECOND]);
  await pass(5 * HOUR);
  expect(checks.length).toBe(6);
});

test("after the game: at once when the last check is over an hour old, else when its hour is over", async () => {
  start();
  await pass(MINUTE);
  expect(checks.length).toBe(1);
  // a short game
  stop!();
  await pass(20 * MINUTE);
  start();
  await pass(30 * MINUTE);
  expect(checks.length).toBe(1);
  await pass(20 * MINUTE);
  expect(checks.length).toBe(2);
  // a long one: nothing is asked while it runs
  stop!();
  await pass(3 * HOUR);
  expect(checks.length).toBe(2);
  start();
  await pass(30 * SECOND);
  expect(checks.length).toBe(3);
});

test("a busy launcher is asked again soon, not an hour later", async () => {
  busy = true;
  start();
  await pass(10 * MINUTE);
  expect(checks).toEqual([]);
  busy = false;
  await pass(30 * SECOND);
  expect(checks.length).toBe(1);
});

test("a failed check waits for the next hour", async () => {
  answer = async () => { throw new Error("offline"); };
  start();
  await pass(50 * MINUTE);
  expect(checks.length).toBe(1);
  await pass(30 * MINUTE);
  expect(checks.length).toBe(2);
});

test("a check that Play cut short is made up for after the game", async () => {
  for (const how of ["ends it", "leaves it running"]) {
    forgetRhythmForTests();
    checks = [];
    let end = (_: boolean) => {};
    answer = () => new Promise((r) => { end = r; });
    start();
    await pass(MINUTE);
    expect(checks.length).toBe(1);
    if (how === "ends it") { end(false); await pass(SECOND); }
    stop!();
    await pass(5 * MINUTE);
    answer = async () => true;
    start();
    await pass(30 * SECOND);
    expect(checks.length, how).toBe(2);
    stop!();
  }
});
