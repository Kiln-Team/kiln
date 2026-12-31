// Direct launcher only. The native Crucible client owns every URL it contacts and every secret.
import { invoke } from "@tauri-apps/api/core";
import { isTauri, loadMock, toKilnError } from "../../../../api/commands";
import { pickPaths } from "../../../../ui/DropZone";
import { saveDialog } from "../../../../ui/dialogFolder";

export const tags = ["house", "castle", "tower", "village", "garden", "bridge", "dungeon", "decoration", "terrain", "other"] as const;
export type Sort = "" | "top" | "new" | "downloads";
export type Visibility = "link" | "public";
export interface Account { id: string; name: string; eligible: boolean; banned: boolean }
export interface Metadata { name: string; description: string; tags: string[] }
export interface Facts { size: number[]; cells: number; propCount: number; bytes: number; sha256: string }
export interface Preview extends Metadata, Facts { thumbnail: string | null }
export interface Blueprint extends Metadata, Facts {
  code: string; author: { id: string; name: string }; downloads: number; upvotes: number; updated: string;
  visibility: Visibility; localOwner: boolean;
}
interface Page { blueprints: Blueprint[]; page: number; more: boolean }
export interface Share extends Metadata { path: string; sha256: string; thumbnail: string; visibility: Visibility; accountId: string | null }

export function parseCode(text: string): string | null {
  const raw = text.replace(/^[ \t\r\n]*https:\/\/(?:frostdev\.io\/kiln\/crucible|kiln\.nexus)\/blueprints\//i, "");
  if (!raw || raw.length > 40 || /[^a-zA-Z0-9 \t\r\n-]/.test(raw)) return null;
  const code = raw.replace(/[- \t\r\n]/g, "").toUpperCase();
  return /^KS[23456789ABCDEFGHJKMNPQRSTVWXYZ]{8}$/.test(code) ? "KS-" + code.slice(2, 6) + "-" + code.slice(6) : null;
}

export const shareUrl = (code: string) => "https://frostdev.io/kiln/crucible/blueprints/" + encodeURIComponent(code);
export const validName = (s: string) => !!s.trim() && s.length <= 100 && !/(?!\u200d)[\p{Cc}\p{Cf}]/u.test(s);
export const validDescription = (s: string) => s.length <= 2000 && !/(?![\n\r\u200d])[\p{Cc}\p{Cf}]/u.test(s);

async function call<T>(command: string, args: Record<string, unknown> = {}): Promise<T> {
  try {
    return isTauri() ? await invoke<T>(command, args) : await (await loadMock()).mockInvoke<T>(command, args);
  } catch (e) {
    throw toKilnError(e);
  }
}
export const list = (words: string, tag: string, sort: Sort, page: number) => call<Page>("blueprint_list", { words, tag, sort, page });
export const detail = (code: string) => call<Blueprint>("blueprint_detail", { code });
export const image = (code: string) => call<string>("blueprint_image", { code });
export const account = () => call<Account | null>("blueprint_account");
export const inspect = (path: string) => call<Preview>("blueprint_inspect", { path });
export const thumbnail = (path: string) => call<string>("blueprint_thumbnail", { path });
export const share = (request: Share) => call<Blueprint>("blueprint_share", { request });
export const unshare = (code: string) => call<void>("blueprint_unshare", { code });

const filters = (ext: string) => [{ name: "." + ext, extensions: [ext, ext.toUpperCase()] }];
export async function choose(ext: "kschem" | "png", title: string) {
  if (!isTauri()) return (await import("./mock")).mockFile(ext);
  return (await pickPaths({ title, kind: "file", filters: filters(ext) }))?.[0];
}

/** The build's name as a file name on every system, else its code. */
export function fileNameOf({ name, code }: Pick<Blueprint, "name" | "code">): string {
  const safe = name.replace(/[\\/:*?"<>|\p{Cc}\p{Cf}]/gu, " ").replace(/\s+/g, " ").trim().slice(0, 80).replace(/^[. ]+|[. ]+$/g, "");
  return (!safe || /^(con|prn|aux|nul|com\d|lpt\d)(\.|$)/i.test(safe) ? code : safe) + ".kschem";
}

export async function save(row: Blueprint, title: string) {
  const { code, sha256 } = row;
  const fileName = fileNameOf(row);
  const path = isTauri() ? await saveDialog({ kind: "file", fileName, title, filters: filters("kschem") })
    : (await import("./mock")).mockFile("save", fileName);
  if (!path) return null;
  await call<void>("blueprint_save", { code, sha256, path });
  return path;
}
