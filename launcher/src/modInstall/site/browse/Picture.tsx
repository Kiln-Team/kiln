// The site's pictures, always through ./api.ts `pictureSrc`: a mod's icon, its cover on a card, the banner of its page. A mod
// without one gets a calm drawn ground in a colour of its own (from its id), with its first letters. Room for a picture
// is there before it loads, so nothing jumps.
import { useState, type CSSProperties, type ReactNode } from "react";
import { coverFor } from "../../../crucible/code";
import { pictureSrc } from "./api";

/** A hue between ember and violet or teal, the same for the same mod everywhere. */
function hueOf(id: string): number {
  let h = 0x811c9dc5;
  for (const c of id) h = Math.imul(h ^ c.charCodeAt(0), 16777619) >>> 0;
  return [18, 28, 38, 350, 330, 278, 222, 200, 172, 150][h % 10];
}
export const ground = (id: string) => ({ "--h": hueOf(id) }) as CSSProperties;

const first = (word: string) => [...word][0]?.toLocaleUpperCase() ?? "";
/** Two letters of a name: the first of two words, or one sign where a sign is a word. */
export function letters(title: string): string {
  const words = title.split(/[\s\-_/:]+/).filter((w) => /^[\p{L}\p{N}]/u.test(w));
  if (!words.length) return "?";
  if (/[\u3040-\u30ff\u4e00-\u9fff\uac00-\ud7af]/.test(words[0])) return first(words[0]);
  return first(words[0]) + (words[1] ? first(words[1]) : "");
}

export function Img({ src: given, className, alt = "", eager, onBroken }: { src: string | null | undefined; className?: string; alt?: string; eager?: boolean; onBroken?: () => void }) {
  const src = pictureSrc(given);
  const [state, setState] = useState<"loading" | "there" | "broken">("loading");
  if (!src || state === "broken") return null;
  // no crossOrigin: the picture host sends no CORS header, and with it no picture would show. It sets no cookie either.
  return (
    <img referrerPolicy="no-referrer" src={src} alt={alt} className={className} loading={eager ? "eager" : "lazy"} decoding="async" draggable={false} data-there={state === "there" ? "" : undefined}
      onLoad={() => setState("there")} onError={() => { setState("broken"); onBroken?.(); }} />
  );
}

export function ModIcon({ id, src, title, className }: { id: string; src: string | null | undefined; title: string; className?: string }) {
  const [broken, setBroken] = useState(false);
  const has = !!pictureSrc(src) && !broken;
  return (
    <span className={"k-bw-icon" + (className ? ` ${className}` : "")} style={ground(id)} data-drawn={has ? undefined : ""} aria-hidden>
      {has ? <Img src={src} eager onBroken={() => setBroken(true)} /> : <span>{letters(title)}</span>}
    </span>
  );
}

/** The wide picture of a card or a page. `blur`: an Adult mod in a list. Without one, the mod's icon lights the ground. */
export function Cover({ id, src, icon, title, blur, eager, className, children }: { id: string; src: string | null | undefined; icon?: string | null; title: string; blur?: boolean; eager?: boolean; className?: string; children?: ReactNode }) {
  const [broken, setBroken] = useState(false);
  const [bare, setBare] = useState(false);
  const has = !!pictureSrc(src) && !broken;
  const lit = !has && !blur && !!pictureSrc(icon) && !bare;
  return (
    <span className={"k-bw-cover" + (className ? ` ${className}` : "")} style={ground(id)} data-drawn={has ? undefined : lit ? "lit" : ""} data-blur={blur && has ? "" : undefined} aria-hidden>
      {has ? <Img src={src} eager={eager} onBroken={() => setBroken(true)} /> : lit ? <><Img src={icon} className="glow" eager={eager} onBroken={() => setBare(true)} /><Img src={icon} className="sign" eager={eager} /></> : <span className="k-bw-cover-letters">{letters(title)}</span>}
      {children}
    </span>
  );
}

/** A modpack's picture: its own, else the launcher's painted cover for that pack (the same one its other pages show). */
export function PackPicture({ id, src: given, className, eager }: { id: string; src: string | null | undefined; className?: string; eager?: boolean }) {
  const [broken, setBroken] = useState(false);
  const src = pictureSrc(given);
  return (
    <span className={"k-bw-icon k-bw-pack-icon" + (className ? ` ${className}` : "")} style={ground(id)} aria-hidden>
      {src && !broken ? <Img src={src} eager={eager} onBroken={() => setBroken(true)} /> : <img src={coverFor(id)} alt="" data-there="" draggable={false} />}
    </span>
  );
}
