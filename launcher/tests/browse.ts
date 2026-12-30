// What the specs of Browse (site-browse-*.spec.ts) share: the page over its mock (src/modInstall/site/browse/mock.ts), with
// every request that would leave this computer stopped and written down.
import { expect, type Locator, type Page } from "@playwright/test";

export interface Call { command: string; args: Record<string, unknown> }
interface W {
  __kilnBrowseSeed: unknown;
  __kilnBrowseMock: { calls: () => Call[]; set: (patch: unknown) => void };
  __kilnMock: { emit: (n: string, v: unknown) => void; opened: () => string[] };
}
export interface Open { path?: string; look?: "new" | "classic"; seed?: Record<string, unknown>; query?: string; deck?: boolean;
  /** Clips the CDN serves in this test, by address. Any other request off this computer is refused. */
  clips?: Record<string, Buffer> }

/** -> what tried to leave this computer (nothing should). */
export async function open(page: Page, { path = "/browse", look = "new", seed = {}, query = "", deck = false, clips = {} }: Open = {}): Promise<string[]> {
  const left: string[] = [];
  await page.route("**/*", (route) => {
    const url = route.request().url();
    if (/^(data:|blob:|https?:\/\/(localhost|127\.0\.0\.1)[:/])/.test(url)) return route.continue();
    if (clips[url]) return route.fulfill({ status: 200, contentType: "video/webm", body: clips[url] });
    left.push(url);
    return route.abort();
  });
  await page.addInitScript((s) => { (window as unknown as W).__kilnBrowseSeed = s; }, seed);
  await page.goto(`/?look=${look}${deck ? "&deck=steamdeck" : ""}${query}#${path}`);
  if (!deck) await page.locator(".k-splash").waitFor({ state: "detached" });
  return left;
}
export const calls = async (page: Page, command?: string): Promise<Call[]> =>
  (await page.evaluate(() => (window as unknown as W).__kilnBrowseMock.calls())).filter((c) => !command || c.command === command);
export const seed = (page: Page, patch: Record<string, unknown>) => page.evaluate((p) => (window as unknown as W).__kilnBrowseMock.set(p), patch);
/** The addresses the browser was asked to open. */
export const opened = (page: Page) => page.evaluate(() => (window as unknown as W).__kilnMock.opened());

export const card = (page: Page, slug: string) => page.locator(`[data-testid="browse-card"][data-mod="${slug}"]`);
export const cards = (page: Page) => page.getByTestId("browse-card");
export const doOf = (at: Locator) => at.getByTestId("browse-do");
/** The words on a mod's button (it also holds unseen ones, for its size). */
export const says = (at: Locator) => doOf(at).locator(".k-bw-face:not(.room) > span");
export const names = (page: Page) => cards(page).evaluateAll((els) => els.map((e) => (e as HTMLElement).dataset.mod!));
/** The list is there and answers for the place. */
export const ready = (page: Page) => expect(doOf(card(page, "ember-ui"))).toHaveAttribute("data-state", /install|installed/, { timeout: 20_000 });
export const lastQuery = async (page: Page) => (await calls(page, "mod_browse_search")).at(-1)!.args.query as Record<string, unknown>;
export const toast = (page: Page, text: string | RegExp) => page.locator(".k-toast").filter({ hasText: text });
/** What a profile has of a mod: its version, or null. */
export const inProfile = (page: Page, id: string, profile = "ember-run", kind = "kiln") => page.evaluate(async ([p, k, m]) => {
  const api = (await import("/src/api/commands.ts")) as unknown as { profileGet: (p: string) => Promise<{ mods: Record<string, { id: string; version: string }[]> }> };
  return (await api.profileGet(p)).mods[k]?.find((x) => x.id === m)?.version ?? null;
}, [profile, kind, id]);

/** One press on the controller. */
export const press = async (page: Page, button: string) => {
  for (const pressed of [true, false]) await page.evaluate(([b, p]) => (window as unknown as W).__kilnMock.emit("kiln://gamepad", { kind: "button", button: b, pressed: p, repeat: false, device: "event9" }), [button, pressed] as const);
};
