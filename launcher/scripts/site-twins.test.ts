// A Nexus Mods build and the command-line tools hold nothing of kiln.nexus. The checks that prove it look for the site's
// own sentences in the finished pages and programs (site-markers.ts), so a sentence of the site that stands elsewhere
// too looks like a leak there. Those checks run after a build of many minutes; this one finds the twin in the sources.
import { expect, test } from "bun:test";
import { readFileSync } from "node:fs";
import { relative } from "node:path";
import { rust } from "./catalog-off-programs";
import { files, siteWords } from "./site-markers";

const repo = new URL("../../", import.meta.url).pathname;
const START = 6; // no text of siteWords() is shorter
const LIMIT = 60_000; // every language is read, for each sentence

/** The texts of `words` that stand in one of `sources`, each with the file. */
function twins(words: string[], sources: Iterable<[string, string]>): string[] {
  const byStart = new Map<string, string[]>();
  for (const w of words) byStart.set(w.slice(0, START), [...(byStart.get(w.slice(0, START)) ?? []), w]);
  const found = new Set<string>();
  for (const [name, text] of sources) {
    for (let i = 0; i + START <= text.length; i++) {
      for (const w of byStart.get(text.slice(i, i + START)) ?? []) if (text.startsWith(w, i)) found.add(`${name}: ${w}`);
    }
  }
  return [...found];
}

function* pages(): Generator<[string, string]> {
  for (const f of files(`${repo}launcher/src`)) {
    if (!f.includes("/modInstall/site/") && /\.(tsx?|json|css|html)$/.test(f)) yield [relative(repo, f), readFileSync(f, "utf8").replace(/\\(["'])/g, "$1")];
  }
}

/** Rust of the builds that must not hold the site: all but the crate that updates installed mods, in direct builds only. */
function* programs(): Generator<[string, string]> {
  for (const f of rust()) {
    if (f.includes("/crates/kiln-mod-updates/")) continue;
    const text = readFileSync(f, "utf8").replace(/^\s*\/\/.*$/gm, "").replace(/\\\r?\n\s*/g, "").replace(/\\(["'])/g, "$1");
    yield [relative(repo, f), text];
  }
}

test("a copied sentence is found, wherever it starts", () => {
  expect(twins(["Check your connection and try again."], [["a.rs", 'bail!("No answer. Check your connection and try again.")']]))
    .toEqual(["a.rs: Check your connection and try again."]);
  expect(twins(["Check your connection and try again."], [["a.rs", "Check your connection"]])).toEqual([]);
});

test("no sentence of the site's own words stands in the launcher's other texts", () => {
  expect(twins(siteWords(), pages())).toEqual([]);
}, LIMIT);

test("no sentence of the site's own words stands in the programs' Rust", () => {
  expect(twins(siteWords(), programs())).toEqual([]);
}, LIMIT);
