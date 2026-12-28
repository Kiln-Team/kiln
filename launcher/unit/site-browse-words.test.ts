// Browse's words (src/modInstall/site/browse, and what the install window says for it): every key its pages ask for is in the site's words, and no word of the
// `browse` part is left that nothing asks for. A key with a part filled in (`browse.sort.${s}`) stands for all that fit it.
import { expect, test } from "bun:test";
import { readdirSync, readFileSync } from "node:fs";
import { join } from "node:path";
import { flatten } from "../src/i18n/format";

const site = join(import.meta.dir, "..", "src", "modInstall", "site");
const words = [...new Set(Object.keys(flatten(JSON.parse(readFileSync(join(site, "words", "en.json"), "utf8")))).map((k) => k.replace(/\.(zero|one|two|few|many|other)$/, "")))];
const asked = [...readdirSync(join(site, "browse")).filter((f) => /\.tsx?$/.test(f)).map((f) => join("browse", f)), "stay.ts", "InstallWindow.tsx"].flatMap((f) =>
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
