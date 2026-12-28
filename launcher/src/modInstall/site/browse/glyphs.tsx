// The icons of what mods are: one line glyph per kind (the ones kiln.nexus shows, our own drawings), and one per
// category. An id the launcher has not seen gets a piece of a puzzle.
import { Building2, Gem, Heart, Library, Map as MapIcon, Monitor, PanelsTopLeft, PawPrint, Server, ServerCog, Sparkles, Sword, Tag, Users, type LucideIcon } from "lucide-react";

const KIND: Record<string, string> = {
  kiln: "M4.5 20.5V11a7.5 7.5 0 0 1 15 0v9.5M2.5 20.5h19M12 18.2c-1.9 0-3-1.2-3-2.8 0-1.9 3-3.6 3-5.6 0 2 3 3.7 3 5.6 0 1.6-1.1 2.8-3 2.8Z",
  native: "M7 7h10v10H7zM10 10h4v4h-4zM9.5 3v4M14.5 3v4M9.5 17v4M14.5 17v4M3 9.5h4M3 14.5h4M17 9.5h4M17 14.5h4",
  plugin: "M9 2.5v5M15 2.5v5M6 7.5h12v3a6 6 0 0 1-12 0zM12 16.5v5",
  emf: "m12 3-9 4.6 9 4.6 9-4.6zM3 12l9 4.6 9-4.6M3 16.4l9 4.6 9-4.6",
  eml: "M3.5 7.5 12 3l8.5 4.5v9L12 21l-8.5-4.5zM12 12l8.5-4.5M12 12 3.5 7.5M12 12v9",
  xhl: "M12 2.5 20.2 7v10L12 21.5 3.8 17V7zM8.5 9.5l7 5M15.5 9.5l-7 5",
  shroudforge: "M3 7.5h13.5c0 2.6 2 3.6 4.5 3.6-1.2 1.5-3.4 2.4-6 2.4H9.5l1.5 3h3V20H6v-3.5h3l1-3H7c-2.2 0-4-1.7-4-3.9z",
  set: "M5 4v16M12 4v16M19 4v16M3 8h4M10 15h4M17 10h4",
  greeneye: "M1.5 12S5.5 5 12 5s10.5 7 10.5 7-4 7-10.5 7S1.5 12 1.5 12ZM12 15a3 3 0 1 0 0-6 3 3 0 0 0 0 6Z",
  flame: "M12 21.5c-3.9 0-6.5-2.6-6.5-6 0-4.3 4.4-6.3 4.4-11 3 1.7 5 4.8 4.6 8.2 1.1-.6 1.8-1.7 2-3 1.3 1.5 2 3.4 2 5.3 0 3.6-2.7 6.5-6.5 6.5Z",
  dllmod: "M14 2.5H6v19h12V6.5zM14 2.5v4h4M10 12l-2 2.2 2 2.3M14 12l2 2.2-2 2.3",
};
const PIECE = "M9 3.5h6v3a1.8 1.8 0 1 0 3.5 0v-.1h2v6h-3a1.8 1.8 0 1 0 0 3.5h3v4.6h-6v-3a1.8 1.8 0 1 0-3.5 0v3H3.5V15h3a1.8 1.8 0 1 0 0-3.5h-3V5.4h2v.1a1.8 1.8 0 1 0 3.5 0z";

export function KindGlyph({ kind, size = 15 }: { kind: string; size?: number }) {
  return (
    <svg width={size} height={size} viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth={1.7} strokeLinecap="round" strokeLinejoin="round" aria-hidden focusable="false">
      <path d={Object.hasOwn(KIND, kind) ? KIND[kind] : PIECE} />
    </svg>
  );
}

const CATEGORY: Record<string, LucideIcon> = {
  qol: Heart, building: Building2, combat: Sword, creatures: PawPrint, companions: Users, items: Gem, world: MapIcon, ui: PanelsTopLeft, server: ServerCog, library: Library, visuals: Sparkles,
};
export const categoryIcon = (id: string): LucideIcon => (Object.hasOwn(CATEGORY, id) ? CATEGORY[id] : Tag);
export const SIDE_ICON: Record<string, LucideIcon> = { client: Monitor, server: Server };
