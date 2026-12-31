// A mod's text as its maker wrote it, shown safely: React text only. HTML in it is dropped, never markup; a link opens in
// the browser after a click, and only a plain https address does; only media ids in the current project can embed a picture or clip.
import { Fragment, type ReactNode } from "react";
import * as commands from "../../../api/commands";
import { toast } from "../../../ui";
import { GalleryMedia } from "./GalleryMedia";
import { linkOf, type Picture } from "./api";

export function openLink(url: string | null | undefined) {
  const ok = linkOf(url);
  if (ok) void commands.appOpenUrl(ok).catch((e) => toast.error(e));
}

/** Tags out, their text stays. (Code keeps it as written.) */
const plain = (s: string) => s.replace(/<\/?[A-Za-z][^<>]*>/g, "");
/** Comments out. (By hand: a pattern looks through the whole text again for every one that never ends.) */
function noComments(s: string): string {
  let out = "";
  let at = 0;
  for (let i = s.indexOf("<!--"); i >= 0; i = s.indexOf("<!--", at)) {
    out += s.slice(at, i);
    const end = s.indexOf("-->", i + 4);
    if (end < 0) return out;
    at = end + 3;
  }
  return out + s.slice(at);
}

function renderInline(text: string, key: string, media: (id: string) => Picture | undefined, deck: boolean): ReactNode[] {
  const out: ReactNode[] = [];
  const re = /(\*\*([^*]+)\*\*|__([^_]+)__|\*([^*\s][^*]*)\*|_([^_\s][^_]*)_|`([^`]+)`|!?\[([^\[\]]{1,300})\]\(([^)\s]{1,400})\))/g;
  let last = 0;
  let n = 0;
  for (let m = re.exec(text); m; m = re.exec(text)) {
    if (m.index > last) out.push(plain(text.slice(last, m.index)));
    const k = `${key}-${n++}`;
    if (m[2] ?? m[3]) out.push(<strong key={k}>{plain(m[2] ?? m[3])}</strong>);
    else if (m[4] ?? m[5]) out.push(<em key={k}>{plain(m[4] ?? m[5])}</em>);
    else if (m[6]) out.push(<code key={k}>{m[6]}</code>);
    else if (m[7]) {
      const id = m[0].startsWith("!") && /^media:(img_[a-z2-7]{26})$/.exec(m[8])?.[1];
      const item = id && media(id);
      if (item) {
        out.push(<GalleryMedia key={`${k}-${item.id}`} item={item} label={plain(m[7])} inline deck={deck} />);
        last = m.index + m[0].length;
        continue;
      }
      const url = linkOf(m[8]);
      out.push(url ? <button key={k} type="button" className="k-link" title={url} onClick={() => openLink(url)}>{plain(m[7])}</button> : <Fragment key={k}>{plain(m[7])}</Fragment>);
    }
    last = m.index + m[0].length;
  }
  if (last < text.length) out.push(plain(text.slice(last)));
  return out;
}

const BULLET = /^\s*[-*+]\s+/;
const NUMBER = /^\s*\d+[.)]\s+/;
export function Markdown({ text, pictures = [], deck = false }: { text: string; pictures?: Picture[]; deck?: boolean }) {
  const gallery = new Map(pictures.map((item) => [item.id, item]));
  let count = 0;
  const media = (id: string) => gallery.has(id) && ++count <= 12 ? gallery.get(id) : undefined;
  const inline = (s: string, k: string) => renderInline(s, k, media, deck);
  const blocks: ReactNode[] = [];
  const lines = noComments(text).replace(/\r\n?/g, "\n").split("\n");
  let i = 0;
  while (i < lines.length) {
    const line = lines[i];
    const key = `b${i}`;
    if (!line.trim()) { i++; continue; }
    if (line.startsWith("```")) {
      const body: string[] = [];
      for (i++; i < lines.length && !lines[i].startsWith("```"); i++) body.push(lines[i]);
      i++;
      blocks.push(<pre key={key} tabIndex={0}><code>{body.join("\n")}</code></pre>);
      continue;
    }
    const h = /^(#{1,6})\s+(.*)$/.exec(line);
    if (h) { blocks.push(h[1].length <= 2 ? <h3 key={key}>{inline(h[2], key)}</h3> : <h4 key={key}>{inline(h[2], key)}</h4>); i++; continue; }
    if (/^\s*([-*_])(?:\s*\1){2,}\s*$/.test(line)) { blocks.push(<hr key={key} />); i++; continue; }
    if (BULLET.test(line) || NUMBER.test(line)) {
      const mark = NUMBER.test(line) ? NUMBER : BULLET;
      const items: string[] = [];
      while (i < lines.length && mark.test(lines[i])) { items.push(lines[i].replace(mark, "")); i++; }
      const list = items.map((x, j) => <li key={j}>{inline(x, `${key}-${j}`)}</li>);
      blocks.push(mark === NUMBER ? <ol key={key}>{list}</ol> : <ul key={key}>{list}</ul>);
      continue;
    }
    if (line.startsWith(">")) {
      const q: string[] = [];
      while (i < lines.length && lines[i].startsWith(">")) { q.push(lines[i].replace(/^>\s?/, "")); i++; }
      blocks.push(<blockquote key={key}>{inline(q.join(" "), key)}</blockquote>);
      continue;
    }
    const para: string[] = [];
    // (the first line is always taken: whatever it looks like, the loop goes on)
    do { para.push(lines[i].trim()); i++; } while (i < lines.length && lines[i].trim() && !/^(#{1,6}\s|```|>)/.test(lines[i]) && !BULLET.test(lines[i]) && !NUMBER.test(lines[i]));
    const said = inline(para.join(" "), key);
    if (said.some((x) => typeof x !== "string" || x.trim())) blocks.push(<p key={key}>{said}</p>);
  }
  return <div className="k-bw-md">{blocks}</div>;
}
