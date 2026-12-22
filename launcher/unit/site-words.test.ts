// kiln.nexus's own words (src/modInstall/site/words): the rules of src/i18n, and every language has every text.
import { expect, test } from "bun:test";
import { readdirSync, readFileSync } from "node:fs";
import { join } from "node:path";
import { flatten } from "../src/i18n/format";
import { checkLocale, pluralShapeProblems, untranslated } from "../scripts/i18n-check";

const src = join(import.meta.dir, "..", "src");
const words = join(src, "modInstall", "site", "words");
const read = (path: string) => JSON.parse(readFileSync(path, "utf8")) as unknown;
const en = flatten(read(join(words, "en.json")));
const langs = (dir: string) => readdirSync(dir).filter((f) => f.endsWith(".json")).sort();

test("the site's words are in every language the launcher is in", () => {
  expect(langs(words)).toEqual(langs(join(src, "i18n")));
  expect(pluralShapeProblems(en)).toEqual([]);
  for (const file of langs(words)) {
    const table = read(join(words, file));
    expect({ file, problems: checkLocale(en, table), untranslated: untranslated(en, table) }).toEqual({ file, problems: [], untranslated: [] });
  }
});
