// Browse (src/modInstall/site/browse) as pictures for whoever reviews its looks: a capture run only, skipped unless
// KILN_BROWSE_SHOTS names the folder to write to (KILN_BROWSE_SET=first: the four main pages in the new look).
// KILN_BROWSE_LANGS (de,ru,...): the pages with the most words in these languages instead, and <lang>-<page>.json beside
// each picture: which words are cut off, and which buttons and labels take more than one line.
// KILN_BROWSE_ART: a folder with real pictures (<slug>-icon.png, <slug>-cover.jpg, <slug>-banner.jpg), never committed.
import { expect, test, type Page } from "@playwright/test";
import { createHash } from "node:crypto";
import { existsSync, mkdirSync, readdirSync, readFileSync, writeFileSync } from "node:fs";
import { join } from "node:path";

const DIR = process.env.KILN_BROWSE_SHOTS;
const ART = process.env.KILN_BROWSE_ART;
const FIRST = process.env.KILN_BROWSE_SET === "first";
const LANGS = (process.env.KILN_BROWSE_LANGS ?? "").split(",").filter(Boolean);
test.skip(!DIR, "a capture run only: set KILN_BROWSE_SHOTS to a folder");

const files = new Map<string, string>();
const art: Record<string, Record<string, string>> = {};
if (ART && existsSync(ART)) for (const f of readdirSync(ART)) {
  const m = /^(.+)-(icon|cover|banner)\.(png|jpg)$/.exec(f);
  if (!m) continue;
  const url = `https://cdn.frostdev.io/im/${createHash("sha256").update(f).digest("hex")}`;
  files.set(url, join(ART, f));
  (art[m[1]] ??= {})[m[2]] = url;
}

/** Nothing leaves this computer; the site's pictures come from the art folder. */
async function quiet(page: Page) {
  await page.route("**/*", (route) => {
    const url = route.request().url();
    const file = files.get(url);
    if (file) return route.fulfill({ body: readFileSync(file), contentType: file.endsWith("png") ? "image/png" : "image/jpeg" });
    return /^(data:|blob:|https?:\/\/(localhost|127\.0\.0\.1)[:/])/.test(url) ? route.continue() : route.abort();
  });
}
export interface Shot { name: string; path: string; look?: "new" | "classic"; size?: { width: number; height: number }; seed?: Record<string, unknown>; act?: (page: Page) => Promise<void>; still?: boolean; lang?: string }

const DECK = { width: 1280, height: 800 };
const NARROW = { width: 900, height: 860 };
const WIDE = { width: 1920, height: 1080 };
const marks = {
  "night-sky": { have: "installed", version: "0.9.0", versionId: "mv_nightsky090", update: true }, "busy-hands": { have: "installed", version: "1.4.0", versionId: "mv_busyhands140", update: false }, "big-stacks": { have: "elsewhere", from: "nexus" },
};
const list = "/browse", mod = "/browse/mod/busy-hands", pack = "/browse/pack/builders-delight";
const first: Shot[] = [
  { name: "browse", path: list }, { name: "mod", path: mod },
  { name: "modpack", path: pack }, { name: "deck-list", path: "/deck/browse", size: DECK },
];
const tab = (id: "packs") => async (page: Page) => { await page.locator(".k-tabs").first().getByRole("tab").nth(id === "packs" ? 1 : 0).click(); };
const rest: Shot[] = [];
for (const look of ["new", "classic"] as const) {
  const more = (x: Omit<Shot, "look">) => rest.push({ ...x, look, name: `${look}-${x.name}` });
  more({ name: "browse", path: list });
  more({ name: "browse-list", path: list, act: async (p) => { await p.getByTestId("browse-shape-list").click(); } });
  more({ name: "browse-900", path: list, size: NARROW });
  more({ name: "browse-900-filters", path: list, size: NARROW, act: async (p) => { await p.getByTestId("browse-filters").click(); } });
  more({ name: "browse-1920", path: list, size: WIDE });
  more({ name: "browse-place", path: list, act: async (p) => { await p.getByTestId("browse-place").click(); } });
  more({ name: "browse-packs", path: list, act: tab("packs") });
  more({ name: "browse-loading", path: list, seed: { ms: 60_000 }, still: true });
  more({ name: "browse-closed", path: list, seed: { off: "closed" } });
  more({ name: "browse-wait", path: list, seed: { fail: { search: "wait" }, retryAfter: 40 } });
  more({ name: "browse-old", path: list, seed: { off: "offline", old: new Date(Date.now() - 7_200_000).toISOString() } });
  more({ name: "browse-nothing", path: list, act: async (p) => { await p.getByTestId("browse-search").fill("zzzz"); await p.getByTestId("browse-nothing").waitFor(); } });
  more({ name: "mod", path: mod });
  more({ name: "mod-900", path: mod, size: NARROW });
  more({ name: "mod-1920", path: mod, size: WIDE });
  more({ name: "mod-pictures", path: `${mod}?tab=pictures` });
  more({ name: "mod-picture", path: `${mod}?tab=pictures`, act: async (p) => { await p.getByTestId("browse-shot").first().click(); } });
  more({ name: "mod-history", path: `${mod}?tab=versions` });
  more({ name: "mod-older", path: `${mod}?tab=versions`, act: async (p) => { await p.getByTestId("browse-version-do").nth(1).click(); } });
  more({ name: "installing", path: "/browse/mod/lantern-glow", seed: { installMs: 950 }, act: async (p) => {
    await p.locator('[data-testid="browse-mod"] [data-testid="browse-do"][data-state="install"]').click();
    await p.locator('[data-testid="browse-do"][data-state="going"]').waitFor();
  } });
  more({ name: "mod-stay", path: "/browse/mod/lantern-glow?tab=versions", act: async (p) => { await p.locator('[data-testid="browse-mod"] [data-testid="browse-do"]').click(); await p.locator('[data-testid="browse-version"][data-here]').waitFor(); await p.getByTestId("browse-version-do").first().click(); await p.getByTestId("mi-stay").waitFor(); } });
  more({ name: "mod-changes", path: `${mod}?tab=changes` });
  more({ name: "mod-addons", path: "/browse/mod/weather-plus?tab=addons", seed: { addonOf: { "velvet-wardrobe": "weather-plus" } } });
  more({ name: "mod-addons-900", path: "/browse/mod/weather-plus?tab=addons", size: NARROW });
  more({ name: "mod-addon", path: "/browse/mod/deep-winter" });
  more({ name: "mod-long", path: "/browse/mod/the-extraordinarily-complete-overhaul" });
  more({ name: "mod-gone", path: "/browse/mod/nothing-here" });
  more({ name: "modpack", path: pack });
  more({ name: "modpack-900", path: pack, size: NARROW });
  more({ name: "deck-list", path: "/deck/browse", size: DECK });
  more({ name: "deck-filters", path: "/deck/browse", size: DECK, act: async (p) => { await p.locator('[data-deck-id="bw-filters"]').click(); } });
  more({ name: "deck-packs", path: "/deck/browse", size: DECK, act: async (p) => { await p.locator('[data-deck-id="bw-packs"]').click(); } });
  more({ name: "deck-mod", path: "/deck/browse/mod/busy-hands", size: DECK });
  more({ name: "deck-addons", path: "/deck/browse/mod/weather-plus", size: DECK, act: async (p) => { await p.locator('[data-deck-id="bw-tab-addons"]').click(); } });
  more({ name: "deck-addon", path: "/deck/browse/mod/deep-winter", size: DECK });
  more({ name: "deck-pack", path: "/deck/browse/pack/builders-delight", size: DECK });
  more({ name: "deck-stay", path: "/deck/browse/mod/lantern-glow", size: DECK, act: async (p) => { await p.locator('[data-deck-id="bw-do"]').click(); await p.locator('[data-testid="browse-do"][data-state="installed"]').waitFor(); await p.locator('[data-deck-id="bw-tab-versions"]').click(); await p.locator('[data-deck-id^="bw-v-"]').nth(1).click(); await p.getByTestId("mi-stay").waitFor(); } });
  more({ name: "deck-closed", path: "/deck/browse", size: DECK, seed: { off: "closed" } });
  // what the rest of the launcher shows of it
  more({ name: "add-menu", path: "/", act: async (p) => { await p.getByTestId("mods-add").click(); } });
  more({ name: "my-mod", path: "/", act: async (p) => { await p.locator('button.k-mod-name[data-mod-key$="weather-plus"]').click(); await p.getByTestId("details-from").waitFor(); } });
  more({ name: "server-mods", path: "/servers/lab/mods", seed: { marks: { "server/lab fps-unlock": { have: "installed", version: "2.0.0", versionId: "mv_fpsunlock200" } } }, act: async (p) => { await p.getByTestId("row-home").first().waitFor(); await p.getByTestId("server-mods-add").click(); } });
  more({ name: "pack-server", path: "/browse/pack/admins-toolbox", act: async (p) => { await p.getByTestId("browse-pack-server").click(); } });
  more({ name: "deck-mods", path: "/deck/mods", size: DECK });
  more({ name: "deck-my-mod", path: "/deck/browse/mod/weather-plus", size: DECK, act: async (p) => { await p.locator('[data-deck-id="bw-show"]').click(); await p.getByTestId("deck-home").waitFor(); } });
}
const WORDS = ["browse", "browse-list", "browse-900-filters", "browse-place", "browse-packs", "mod", "mod-history", "mod-older", "mod-stay", "mod-addons", "mod-addon", "modpack", "deck-list", "deck-filters", "deck-packs", "deck-mod", "deck-stay", "deck-addons", "deck-addon", "deck-pack", "pack-server"];
const spoken = LANGS.flatMap((lang) => rest.filter((x) => x.look === "new" && WORDS.includes(x.name.slice(4))).map((x) => ({ ...x, lang, name: `${lang}-${x.name.slice(4)}` })));

/** Words that are cut off, and buttons, chips and labels whose words take more than one line. */
const tight = (page: Page) => page.evaluate(() => {
  const out: string[] = [];
  const seen = (e: Element) => { const r = e.getBoundingClientRect(), c = getComputedStyle(e); return r.width > 1 && r.height > 1 && r.bottom > 0 && r.top < innerHeight && r.right > 0 && r.left < innerWidth && c.visibility !== "hidden" && c.opacity !== "0"; };
  const walk = document.createTreeWalker(document.body, NodeFilter.SHOW_TEXT);
  for (let n = walk.nextNode(); n; n = walk.nextNode()) {
    const e = n.parentElement, words = n.textContent!.trim();
    if (!e || words.length < 2 || !seen(e) || e.closest("[aria-hidden=true], .room, script, style")) continue;
    const range = document.createRange(); range.selectNodeContents(n);
    const rects = [...range.getClientRects()].filter((r) => r.width > 1), lines = new Set(rects.map((r) => Math.round(r.top / 4))).size;
    const right = Math.max(...rects.map((r) => r.right));
    let clip = false;
    for (let a: Element | null = e; a && a !== document.body; a = a.parentElement) {
      const c = getComputedStyle(a);
      if (c.overflowX !== "visible" && c.overflowX !== "auto" && c.overflowX !== "scroll" && right > a.getBoundingClientRect().right + 1) { clip = true; break; }
    }
    if (clip) out.push(`cut: ${words.slice(0, 90)} [${e.className || e.tagName}]`);
    else if (lines > 1 && e.closest("button, .k-btn, .k-chip, .k-bw-chip, [role=tab], [role=option], label, .deck-btn")) out.push(`${lines} lines: ${words.slice(0, 90)} [${e.className || e.tagName}]`);
  }
  return [...new Set(out)];
});

for (const s of LANGS.length ? spoken : FIRST ? first : rest) {
  test(s.name, async ({ page }) => {
    mkdirSync(DIR!, { recursive: true });
    await quiet(page);
    await page.setViewportSize(s.size ?? { width: 1360, height: 860 });
    if (s.lang) await page.addInitScript((l) => Object.defineProperty(navigator, "languages", { get: () => [l] }), s.lang);
    await page.addInitScript((seed) => { (window as unknown as { __kilnBrowseSeed: unknown }).__kilnBrowseSeed = seed; }, { art, marks, ...s.seed });
    await page.goto(`/?look=${s.look ?? "new"}#${s.path}`);
    await page.locator(".k-splash").waitFor({ state: "detached" });
    if (s.path.includes("browse") && !s.still) await expect(page.locator("[data-testid^=browse-], [data-deck-id=bw-do], [data-deck-id=bw-pack-do]").first()).toBeVisible({ timeout: 45_000 });
    if (s.act) await s.act(page);
    if (!s.still) await expect(page.locator(".k-bw-cards [aria-busy], .deck-bw-cards[aria-busy]")).toHaveCount(0);
    // the pictures in sight are there, and what moves has come to rest
    await page.waitForFunction(() => [...document.querySelectorAll<HTMLImageElement>("img")].filter((i) => { const r = i.getBoundingClientRect(); return r.bottom > 0 && r.top < innerHeight && r.width > 0; }).every((i) => i.complete));
    await page.waitForTimeout(900);
    await page.screenshot({ path: join(DIR!, `${s.name}.png`) });
    if (s.lang) writeFileSync(join(DIR!, `${s.name}.json`), JSON.stringify(await tight(page), null, 1));
  });
}
