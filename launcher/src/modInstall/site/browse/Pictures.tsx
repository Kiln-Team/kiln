// A mod's pictures: a grid of them, and the viewer (arrow keys, Escape).
import { ChevronLeft, ChevronRight } from "lucide-react";
import { useEffect, useRef } from "react";
import { IconButton, Modal } from "../../../ui";
import { useSiteT } from "../words";
import { GalleryMedia, MediaMark } from "./GalleryMedia";
import { clipSrc, type Picture } from "./api";
import { Img } from "./Picture";

export function PictureGrid({ pictures, onOpen }: { pictures: Picture[]; onOpen: (at: number) => void }) {
  const st = useSiteT();
  return (
    <div className="k-bw-shots">
      {pictures.map((p, i) => (
        <button key={p.id} type="button" className="k-bw-shot" onClick={() => onOpen(i)} data-testid="browse-shot" aria-label={(clipSrc(p) ? st("browse.pictures.play") + " · " : "") + (p.caption ?? st("browse.pictures.nth", { n: i + 1 }))} style={{ aspectRatio: `${p.width} / ${p.height}` }}>
          <Img src={p.thumb} />
          <MediaMark item={p} />
          {p.caption && <span dir="auto">{p.caption}</span>}
        </button>
      ))}
    </div>
  );
}

export function Viewer({ pictures, at, onMove, onClose }: { pictures: Picture[]; at: number; onMove: (at: number) => void; onClose: () => void }) {
  const st = useSiteT();
  const p = pictures[at];
  const move = useRef(onMove);
  move.current = onMove;
  useEffect(() => {
    const key = (e: KeyboardEvent) => {
      if (e.defaultPrevented || e.target instanceof HTMLVideoElement) return;
      const step = e.key === "ArrowRight" ? 1 : e.key === "ArrowLeft" ? -1 : 0;
      if (!step) return;
      e.preventDefault();
      move.current((at + step + pictures.length) % pictures.length);
    };
    window.addEventListener("keydown", key);
    return () => window.removeEventListener("keydown", key);
  }, [at, pictures.length]);
  if (!p) return null;
  return (
    <Modal open onClose={onClose} width={1120} title={<span dir="auto">{p.caption ?? st("browse.pictures.nth", { n: at + 1 })}</span>}>
      <div className="k-bw-viewer" data-testid="browse-viewer">
        <div className="k-bw-viewer-pic" style={{ aspectRatio: `${p.width} / ${p.height}` }}><GalleryMedia key={p.id} item={p} /></div>
        {pictures.length > 1 && (
          <div className="k-bw-viewer-nav">
            <IconButton label={st("browse.pictures.back")} icon={<ChevronLeft />} onClick={() => onMove((at - 1 + pictures.length) % pictures.length)} />
            <span aria-live="polite">{st("browse.pictures.of", { n: at + 1, count: pictures.length })}</span>
            <IconButton label={st("browse.pictures.next")} icon={<ChevronRight />} onClick={() => onMove((at + 1) % pictures.length)} />
          </div>
        )}
      </div>
    </Modal>
  );
}
