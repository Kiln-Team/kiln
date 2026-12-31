// (1.1.2) shell/gpuRest.ts: when the window lets go of its big pictures and when it takes them back.
import { afterEach, beforeEach, expect, test } from "bun:test";
import { GAME_EXIT_GRACE_MS, gameActive } from "../src/shell/gameActive";
import { followGpuRest, LEFT_MS, USED_MS } from "../src/shell/gpuRest";

const g = globalThis as unknown as Record<string, unknown>;
const real = { window: g.window, document: g.document, setTimeout: g.setTimeout, clearTimeout: g.clearTimeout, now: performance.now };
let now = 0, armed: { at: number; fn: () => void; id: number }[] = [], ids = 0, focused = true, stop = () => {};
let win: EventTarget;

const picture = (src: string, side: number) => {
  let is = src;
  return { isConnected: true, naturalWidth: side, naturalHeight: side, getAttribute: () => is, setAttribute: (_: string, v: string) => { is = v; } };
};
let cover = picture("cover.webp", 512), tile = picture("tile.webp", 256), picked = picture("blob:own", 512);
const gone = () => cover.getAttribute().startsWith("data:image/svg+xml");

beforeEach(() => {
  now = 0; armed = []; ids = 0; focused = true;
  cover = picture("cover.webp", 512); tile = picture("tile.webp", 256); picked = picture("blob:own", 512);
  win = new EventTarget();
  g.window = win;
  g.document = Object.assign(new EventTarget(), { images: [cover, tile, picked], querySelectorAll: () => [], hasFocus: () => focused, hidden: false, visibilityState: "visible" });
  performance.now = () => now;
  g.setTimeout = (fn: () => void, ms = 0) => { armed.push({ at: now + ms, fn, id: ++ids }); return ids; };
  g.clearTimeout = (id: number) => { armed = armed.filter((t) => t.id !== id); };
  gameActive.reset();
  stop = followGpuRest();
});
afterEach(() => {
  stop();
  gameActive.reset();
  performance.now = real.now;
  for (const k of ["window", "document", "setTimeout", "clearTimeout"] as const) { if (real[k] === undefined) delete g[k]; else g[k] = real[k]; }
});

/** Runs the timers of the next `ms`. */
function pass(ms: number) {
  const to = now + ms;
  for (;;) {
    const due = armed.filter((t) => t.at <= to).sort((a, b) => a.at - b.at)[0];
    if (!due) break;
    armed = armed.filter((t) => t !== due);
    now = due.at;
    due.fn();
  }
  now = to;
}
const fire = (name: string) => win.dispatchEvent(new Event(name));
const blur = () => { focused = false; fire("blur"); };
const focus = () => { focused = true; fire("focus"); };

test("no game: a window in the background, or unused, keeps its pictures", () => {
  blur();
  pass(USED_MS * 3);
  expect(gone()).toBe(false);
});

test("a game runs: the pictures go soon after the window is left, a tile and a picked file stay, and focus brings them back at once", () => {
  gameActive.setRunning("client-steam", true);
  blur();
  pass(LEFT_MS - 1);
  expect(gone()).toBe(false);
  pass(1);
  expect(gone()).toBe(true);
  expect(tile.getAttribute()).toBe("tile.webp");
  expect(picked.getAttribute()).toBe("blob:own");
  fire("pointermove"); // the pointer crosses a window in the background
  expect(gone()).toBe(true);
  focus();
  expect(cover.getAttribute()).toBe("cover.webp");
});

test("a window in use during the game keeps them until a minute after the last input", () => {
  gameActive.setRunning("client-steam", true);
  blur();
  pass(1000);
  focus();
  for (let i = 0; i < 5; i++) { pass(USED_MS / 2); fire("pointermove"); }
  expect(gone()).toBe(false);
  pass(USED_MS - 1);
  expect(gone()).toBe(false);
  pass(1);
  expect(gone()).toBe(true);
  fire("wheel");
  expect(gone()).toBe(false);
});

test("the game's end brings them back without the player, and leaves no timer", () => {
  gameActive.setRunning("client-steam", true);
  blur();
  pass(LEFT_MS);
  expect(gone()).toBe(true);
  gameActive.setRunning("client-steam", false);
  pass(GAME_EXIT_GRACE_MS);
  expect(cover.getAttribute()).toBe("cover.webp");
  expect(armed).toEqual([]);
});

test("a picture the page changed meanwhile keeps its new address", () => {
  gameActive.setRunning("client-steam", true);
  blur();
  pass(LEFT_MS);
  cover.setAttribute("src", "newer.webp");
  focus();
  expect(cover.getAttribute()).toBe("newer.webp");
});
