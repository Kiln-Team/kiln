// Pictures for the browser mock: small drawn landscapes and signs, a different one for every mod, as data addresses.
const seeded = (seed: string) => {
  let h = 0x811c9dc5;
  for (const c of seed) h = Math.imul(h ^ c.charCodeAt(0), 16777619) >>> 0;
  return () => { h = (Math.imul(h, 1664525) + 1013904223) >>> 0; return h / 4294967296; };
};
const SKIES: [string, string, string, string][] = [
  ["#1d1430", "#7a2f3b", "#f08a4b", "#120b12"], ["#0b1c2c", "#1f5a6b", "#8fd3c1", "#07121a"], ["#1b0f0b", "#7c2d12", "#ffb35c", "#120805"], ["#101a12", "#33613a", "#cfe28a", "#0a120c"],
  ["#151334", "#4b3f9a", "#e6a4d8", "#0c0a1e"], ["#0f1720", "#48627a", "#e9eef2", "#0a1016"], ["#24110f", "#a13a2d", "#ffd27a", "#160a08"], ["#0c1f1d", "#1e7a63", "#f2e08d", "#071311"],
];
const uri = (svg: string) => `data:image/svg+xml;utf8,${encodeURIComponent(svg)}`;

/** A landscape: sky, sun or moon, ridges, trees or towers. */
export function scene(seed: string, w = 640, h = 360): string {
  const r = seeded(seed);
  const [a, b, c, d] = SKIES[Math.floor(r() * SKIES.length)];
  const cx = w * (0.2 + r() * 0.6);
  const cy = h * (0.25 + r() * 0.2);
  const size = h * (0.07 + r() * 0.12);
  const ridge = (base: number, amp: number, steps: number) => {
    let y = base;
    const points = Array.from({ length: steps + 1 }, (_, i) => { y = base + (r() - 0.5) * amp; return `${((i * w) / steps).toFixed(0)},${y.toFixed(0)}`; });
    return `M0,${h} L${points.join(" L")} L${w},${h}Z`;
  };
  const trees = Array.from({ length: 16 }, (_, i) => {
    const x = (i + r()) * (w / 16);
    const t = h * (0.1 + r() * 0.16);
    return `<path d="M${x - t * 0.18},${h} L${x},${h - t} L${x + t * 0.18},${h}Z"/>`;
  }).join("");
  const tx = w * (0.15 + r() * 0.7);
  const th = h * (0.3 + r() * 0.16);
  const tower = `<path d="M${tx - 15},${h} V${h - th} h6 v-9 h6 v9 h6 v-9 h6 v9 h6 V${h}Z"/><path d="M${tx - 3},${h - th + 26} h6 v12 h-6z" fill="${c}"/>`;
  const sparks = Array.from({ length: 22 }, () => `<circle cx="${(r() * w).toFixed(0)}" cy="${(r() * h * 0.8).toFixed(0)}" r="${(0.7 + r() * 1.5).toFixed(1)}" opacity="${(0.25 + r() * 0.6).toFixed(2)}"/>`).join("");
  return uri(`<svg xmlns="http://www.w3.org/2000/svg" width="${w}" height="${h}" viewBox="0 0 ${w} ${h}"><defs><linearGradient id="s" x2="0" y2="1"><stop stop-color="${a}"/><stop offset=".6" stop-color="${b}"/><stop offset="1" stop-color="${c}"/></linearGradient><radialGradient id="g"><stop stop-color="${c}" stop-opacity=".9"/><stop offset="1" stop-color="${c}" stop-opacity="0"/></radialGradient></defs><rect width="${w}" height="${h}" fill="url(#s)"/><circle cx="${cx}" cy="${cy}" r="${size * 3.6}" fill="url(#g)" opacity=".7"/><circle cx="${cx}" cy="${cy}" r="${size}" fill="${c}"/><path d="${ridge(h * 0.6, h * 0.22, 7)}" fill="${b}" opacity=".8"/><path d="${ridge(h * 0.73, h * 0.18, 10)}" fill="${a}" opacity=".9"/><g fill="${d}"><path d="${ridge(h * 0.9, h * 0.08, 14)}"/>${r() > 0.45 ? trees : ""}${r() > 0.4 ? tower : ""}</g><g fill="${c}">${sparks}</g></svg>`);
}

const SIGNS = [
  "M32 10c3 9 13 13 13 25a13 13 0 0 1-26 0c0-6 4-9 5-14 4 3 5 5 6 8 3-5 4-11 2-19Z", // a flame
  "M46 10 26 34l-4 10 10-4L52 16V10ZM20 40l4 4-10 10-4-4Z", // a sword
  "M12 48C10 24 26 12 52 12c0 26-14 40-34 38l12-20Z", // a leaf
  "M12 26a8 8 0 0 1 8-8h24a8 8 0 0 1 8 8v6H36v-2h-8v2H12Zm0 10h16v4h8v-4h16v12H12Z", // a chest
  "M20 14h24l10 12-22 26L10 26Zm12 6-6 7 6 16 6-16Z", // a gem
  "M40 10a22 22 0 1 0 14 32A20 20 0 0 1 40 10Z", // a moon
  "M32 8 54 20v24L32 56 10 44V20Zm0 12-11 6v12l11 6 11-6V26Z", // a stone
  "M12 52V26l8-8 6 6 6-12 6 12 6-6 8 8v26H38V40a6 6 0 0 0-12 0v12Z", // a castle
  "M14 40c0-16 8-26 18-26s18 10 18 26l-6-4-4 6-4-6-4 6-4-6-4 6-4-6Z", // a ghost of the shroud
  "M32 10a14 14 0 0 1 14 14c0 10-14 30-14 30S18 34 18 24a14 14 0 0 1 14-14Zm0 9a5 5 0 1 0 0 10 5 5 0 0 0 0-10Z", // a map pin
];
export function sign(seed: string): string {
  const r = seeded(`${seed} sign`);
  const [a, b, c] = SKIES[Math.floor(r() * SKIES.length)];
  return uri(`<svg xmlns="http://www.w3.org/2000/svg" width="128" height="128" viewBox="0 0 64 64"><defs><linearGradient id="s" x2="1" y2="1"><stop stop-color="${b}"/><stop offset="1" stop-color="${a}"/></linearGradient></defs><rect width="64" height="64" fill="url(#s)"/><path d="${SIGNS[Math.floor(r() * SIGNS.length)]}" fill="${c}" fill-rule="evenodd"/></svg>`);
}
