// Proves that a built front end holds nothing of kiln.nexus (the Nexus Mods build, vite.catalog.ts).
//
//   bun scripts/catalog-off-check.ts <dist dir or file>...
//
// Looked for: the site's address, its test ids, CSS classes and button ids, and its words in every language (a text
// with a {placeholder} by its longest piece). A few words that today's launcher has anywhere else ("Install anyway") are
// left out: they prove nothing. A whole sentence never is: one that stands elsewhere too was copied. Exit 0 clean,
// 1 hits, 2 bad use. A launcher binary carries its front end compressed: look at dist.
import { readdirSync, readFileSync, statSync } from "node:fs";
import { join } from "node:path";

const src = new URL("../src", import.meta.url).pathname;
const targets = process.argv.slice(2);
if (!targets.length) {
  console.error("usage: bun scripts/catalog-off-check.ts <dist dir or file>...");
  process.exit(2);
}

const FIXED = ["kiln.nexus", "k-site-", "site-note", "site-row", "site-remove", "site-goback", "site-owner", "site-brings",
  "site-leaves", "site-question", "site-match", "site-look", "site-yes", "site-together",
  "install-window", "k-mi-install", "k-mi-target", "mi-into-"];

function files(path: string, out: string[] = []): string[] {
  if (statSync(path).isDirectory()) for (const n of readdirSync(path)) files(join(path, n), out);
  else out.push(path);
  return out;
}

const values = (o: unknown, out: string[] = []): string[] => {
  if (typeof o === "string") out.push(o);
  else if (o && typeof o === "object") for (const v of Object.values(o)) values(v, out);
  return out;
};
/** A text's longest piece between its {placeholders} and quotes. */
const piece = (v: string) => v.split(/\{[^}]*\}|["\\]/).map((x) => x.trim()).sort((a, b) => b.length - a.length)[0] ?? "";

/** Every source file and language file outside the site's own folder. */
const elsewhere = files(src)
  .filter((f) => !f.includes("/modInstall/site/") && /\.(tsx?|json|css|html)$/.test(f))
  .map((f) => readFileSync(f, "utf8"))
  .join("\n");

// Chinese, Japanese and Korean say in 6 characters what takes 14 in English
const CJK = /[\u3040-\u30ff\u4e00-\u9fff\uac00-\ud7af]/;
const atLeast = (v: string, cjk: number, other: number) => v.length >= (CJK.test(v) ? cjk : other);

const words = join(src, "modInstall", "site", "words");
const own = readdirSync(words)
  .flatMap((f) => values(JSON.parse(readFileSync(join(words, f), "utf8"))))
  .map(piece)
  .filter((v) => atLeast(v, 6, 14))
  .filter((v) => atLeast(v, 24, 36) || !elsewhere.includes(v));
if (own.length < 100) {
  console.error(`only ${own.length} texts to look for in ${words}`);
  process.exit(2);
}
const markers = [...new Set([...FIXED, ...own])];

/** JavaScript's escapes undone, so a text the bundler escaped still matches. */
const decode = (s: string) => s
  .replace(/\\u\{([0-9a-fA-F]+)\}/g, (_, h: string) => String.fromCodePoint(parseInt(h, 16)))
  .replace(/\\u([0-9a-fA-F]{4})/g, (_, h: string) => String.fromCharCode(parseInt(h, 16)))
  .replace(/\\x([0-9a-fA-F]{2})/g, (_, h: string) => String.fromCharCode(parseInt(h, 16)))
  .replace(/\\(['"])/g, "$1");

let hits = 0;
const looked = targets.flatMap((t) => files(t)).filter((f) => /\.(m?js|css|html?|json|map)$/i.test(f));
if (!looked.length) {
  console.error("no built pages there");
  process.exit(2);
}
for (const f of looked) {
  // the public map's host is in every build's content rules and languages: not the site
  const text = decode(readFileSync(f, "utf8")).replace(/(?<![\w.-])assets\.kiln\.nexus/gi, "");
  for (const m of markers) {
    if (text.includes(m)) {
      hits++;
      console.log(`kiln.nexus in ${f}: ${JSON.stringify(m)}`);
    }
  }
}
console.log(hits ? `FAIL: ${hits} hit(s) in ${looked.length} file(s)` : `ok: ${looked.length} file(s), ${markers.length} markers`);
process.exit(hits ? 1 : 0);
