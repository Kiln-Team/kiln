// Direct browser mock only. The native file reader and Crucible wire have separate FakeTransport fixtures.
import type { Account, Blueprint, Preview, Share } from "./api";

interface Seed { rows?: Blueprint[]; account?: Account | null; preview?: Preview; files?: Partial<Record<"kschem" | "png" | "save", string | null>> }
const seed = () => (typeof window === "undefined" ? undefined : (window as unknown as { __kilnBlueprintSeed?: Seed }).__kilnBlueprintSeed) ?? {};
export function mockFile(ext: "kschem" | "png" | "save", name = "Hut." + ext) {
  const files = seed().files;
  return files && ext in files ? files[ext] : "/mock/" + name;
}

const png = "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhWpMIQAAAABJRU5ErkJggg==";
const base = { name: "Hut", description: "A small house in the woods.", size: [6, 4, 5], cells: 120, bytes: 400, propCount: 2, tags: ["house"], sha256: "a".repeat(64) };
const sample: Blueprint = { ...base, author: { id: "123", name: "Builder" }, code: "KS-7H2K-9M3P", updated: "2026-12-01", downloads: 35, upvotes: 8, visibility: "public", localOwner: false };
type Handler = (args: Record<string, unknown>) => unknown;
export function blueprintMock(handlers: Record<string, Handler>): Record<string, Handler> {
  const rows = [...seed().rows ?? [sample]];
  const account = () => {
    if ("account" in seed()) return seed().account;
    const status = handlers.crucible_status({}) as { account?: { id: string; name: string } };
    return status.account ? { ...status.account, eligible: true, banned: false } : null;
  };
  const find = (code: unknown) => {
    const row = rows.find((r) => r.code === code);
    if (!row) throw { code: "not_found", message: "gone", detail: { service: { error: "not-found" } } };
    return row;
  };
  return {
    blueprint_list: ({ words, tag, page, sort }) => {
      const matches = rows.filter((r) => r.visibility === "public" && (!tag || r.tags.includes(String(tag))) &&
        (r.name + " " + r.description).toLowerCase().includes(String(words).toLowerCase()));
      if (sort === "downloads") matches.sort((a, b) => b.downloads - a.downloads);
      const end = Number(page) * 24;
      return { blueprints: matches.slice(end - 24, end), page, more: matches.length > end };
    },
    blueprint_detail: ({ code }) => find(code),
    blueprint_image: () => png,
    blueprint_save: ({ code }) => { find(code); },
    blueprint_account: account,
    blueprint_inspect: () => seed().preview ?? { ...base, thumbnail: png },
    blueprint_thumbnail: () => png,
    blueprint_share: ({ request }) => {
      const { name, description, tags, visibility } = request as Share;
      const me = account();
      const code = "KS-7H2K-9M" + "23456789ABCDEFGHJKMNPQRSTVWXYZ"[Math.floor(rows.length / 30)] + "23456789ABCDEFGHJKMNPQRSTVWXYZ"[rows.length % 30];
      const { size, bytes, cells, propCount, sha256 } = seed().preview ?? base;
      const row = { ...sample, size, bytes, cells, propCount, sha256, code, name, description, tags, visibility, author: me ?? { id: "", name: "Anonymous" }, localOwner: !me, updated: new Date().toISOString() };
      rows.unshift(row);
      return row;
    },
    blueprint_unshare: ({ code }) => { rows.splice(rows.indexOf(find(code)), 1); },
  };
}
