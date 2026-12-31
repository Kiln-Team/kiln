// For the specs of the Deck's questions: every language in turn, and what of a dialog it cuts off.
import type { Page } from "@playwright/test";

export const LANGUAGES = ["en", "de", "es", "fr", "it", "ja", "ko", "pl", "pt-BR", "ru", "zh-CN"];

/** The launcher speaks `lang` from now on. */
export async function speak(page: Page, lang: string) {
  await page.evaluate(async (l) => {
    const i18n = (await import("/src/i18n/index.ts" as string)) as { ensureLanguage: (l: string) => Promise<unknown>; setLanguage: (l: string) => void };
    await i18n.ensureLanguage(l);
    i18n.setLanguage(l);
  }, lang);
  await page.waitForTimeout(150);
}

/** The buttons and the lines of the dialog `name` that stand outside it, outside the screen or wider than their own box. */
export const cutOff = (page: Page, name: string) => page.evaluate((n) => {
  const d = document.querySelector<HTMLElement>(`[data-deck-dialog="${n}"]`)!, box = d.getBoundingClientRect(), bad: string[] = [];
  if (box.left < 0 || box.top < 0 || box.right > innerWidth || box.bottom > innerHeight) bad.push("the dialog leaves the screen");
  for (const e of d.querySelectorAll<HTMLElement>("button, h1, h2, h3, li, p, label")) {
    const r = e.getBoundingClientRect();
    if (r.left < box.left - 1 || r.right > box.right + 1 || e.scrollWidth > e.clientWidth + 1 && getComputedStyle(e).display !== "inline"
      || e.matches("button") && (r.bottom > box.bottom + 1 || e.scrollHeight > e.clientHeight + 1)) bad.push(e.textContent ?? "");
  }
  return bad;
}, name);
