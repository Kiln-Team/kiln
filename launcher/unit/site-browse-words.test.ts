// Browse's words (src/modInstall/site/browse, and what the install window says for it): every key its pages ask for is in the site's words, and no word of the
// `browse` part is left that nothing asks for. A key with a part filled in (`browse.sort.${s}`) stands for all that fit it.
import { expect, test } from "bun:test";
import { readdirSync, readFileSync } from "node:fs";
import { join } from "node:path";
import { fill, flatten } from "../src/i18n/format";
import { worksUnknown } from "../src/modInstall/site/browse/siteNames";

const site = join(import.meta.dir, "..", "src", "modInstall", "site");
const words = [...new Set(Object.keys(flatten(JSON.parse(readFileSync(join(site, "words", "en.json"), "utf8")))).map((k) => k.replace(/\.(zero|one|two|few|many|other)$/, "")))];
const asked = [...readdirSync(join(site, "browse"), { recursive: true }).filter((f) => /\.tsx?$/.test(f)).map((f) => join("browse", f)), "stay.ts", "InstallWindow.tsx"].flatMap((f) =>
  [...readFileSync(join(site, f), "utf8").matchAll(/["`]((?:browse|install)\.(?:\$\{[^}]*\}|[A-Za-z0-9.+-])+)["`]/g)].map((m) => ({ f, key: m[1] })));
const fits = (key: string) => new RegExp(`^${key.split(/\$\{[^}]*\}/).map((x) => x.replace(/[.*+?^$()|[\]\\]/g, "\\$&")).join("[^.]+")}$`);

test("every word the pages ask for is there", () => {
  expect(asked.length).toBeGreaterThan(150);
  expect(asked.filter(({ key }) => !words.some((w) => fits(key).test(w))).map(({ f, key }) => `${f}: ${key}`)).toEqual([]);
});
test("every word of Browse is asked for", () => {
  const all = asked.map(({ key }) => fits(key));
  expect(words.filter((w) => w.startsWith("browse.") && !all.some((r) => r.test(w)))).toEqual([]);
});

test("the version filter names the selected place and makes sense before a game is added", () => {
  for (const file of readdirSync(join(site, "words")).filter((f) => f.endsWith(".json"))) {
    const table = flatten(JSON.parse(readFileSync(join(site, "words", file), "utf8")));
    const st = (key: string, ...args: unknown[]) => fill(table[key], args, file.slice(0, -5));
    expect(worksUnknown(st, "Ember")).toContain("Ember");
    for (const name of [undefined, "", "  "]) {
      const text = worksUnknown(st, name);
      expect(text).toBe(table["browse.filter.worksUnknownNoGame"]);
      expect(text).not.toMatch(/\{place\}|  |«»/);
    }
  }
});
