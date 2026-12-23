// Proves that a built front end holds nothing of kiln.nexus (the Nexus Mods build, vite.catalog.ts), and with
// `--present` that a direct build's does: without that the first proves nothing.
//
//   bun scripts/catalog-off-check.ts [--present] <dist dir or file>...
//
// Looked for: the site's address, its test ids, CSS classes and button ids, and its words in every language (a text
// with a {placeholder} by its longest piece; site-markers.ts). A few words that today's launcher has anywhere else
// ("Install anyway") are left out: they prove nothing. A whole sentence never is: one that stands elsewhere too was
// copied. Exit 0 as wanted, 1 not, 2 bad use. A launcher binary carries its front end compressed: catalog-off-programs.ts.
import { readFileSync } from "node:fs";
import { decode, files, pageMarkers, withoutMap } from "./site-markers";

const present = process.argv[2] === "--present";
const targets = process.argv.slice(present ? 3 : 2);
if (!targets.length) {
  console.error("usage: bun scripts/catalog-off-check.ts [--present] <dist dir or file>...");
  process.exit(2);
}

const markers = pageMarkers();
let hits = 0;
const seen = new Set<string>();
const looked = targets.flatMap((t) => files(t)).filter((f) => /\.(m?js|css|html?|json|map)$/i.test(f));
if (!looked.length) {
  console.error("no built pages there");
  process.exit(2);
}
for (const f of looked) {
  const text = withoutMap(decode(readFileSync(f, "utf8")));
  for (const m of markers) {
    if (text.includes(m)) {
      hits++;
      seen.add(m);
      if (!present) console.log(`kiln.nexus in ${f}: ${JSON.stringify(m)}`);
    }
  }
}
if (present) {
  // the address and a good part of the words: a direct build has the site's screens in one language at least
  const ok = seen.has("kiln.nexus") && seen.size >= 100;
  console.log(ok ? `ok: ${seen.size} of ${markers.length} markers in ${looked.length} file(s)`
    : `FAIL: only ${seen.size} of ${markers.length} markers in ${looked.length} file(s): no site in a direct build's pages`);
  process.exit(ok ? 0 : 1);
}
console.log(hits ? `FAIL: ${hits} hit(s) in ${looked.length} file(s)` : `ok: ${looked.length} file(s), ${markers.length} markers`);
process.exit(hits ? 1 : 0);
