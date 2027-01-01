// Only a row supplied by the project can provide a source. A clip plays by itself like a GIF on a web page: silent, in a
// loop and only while it is on screen. Where the launcher keeps still (ui/motion.ts: reduced motion, no graphics card, a
// window in the background) it waits for Play. The grid and hero always render the still alone.
import { useEffect, useId, useRef, useState } from "react";
import { appOpenUrl } from "../../../api/commands";
import { toast } from "../../../ui";
import { motionAllowed } from "../../../ui/motion";
import { useGpuRest } from "../../../shell/gpuRest";
import { usePageHidden } from "../../../shell/pageHidden";
import { useSiteT } from "../words";
import { clipSrc, pictureSrc, type Picture } from "./api";
import { Img } from "./Picture";
import "./gallery-media.css";

/** Asked of an element that never loads anything, before one with a source is made: on a Linux without GStreamer's
 *  plugins WebKitGTK's page process aborts at the first <video src>, also one that never plays. */
const canPlay = () => !!document.createElement("video").canPlayType('video/webm; codecs="vp8"');

export function MediaMark({ item }: { item: Picture }) {
  return clipSrc(item) ? <small className="k-bw-clip-mark" aria-hidden>▶ 0:{String(Math.ceil(item.durationMs! / 1000)).padStart(2, "0")}</small> : null;
}

export function GalleryMedia({ item, label, inline, deck }: { item: Picture; label?: string; inline?: boolean; deck?: boolean }) {
  const st = useSiteT();
  const controlId = useId();
  const src = clipSrc(item);
  const poster = pictureSrc(item.url);
  const alt = label || item.caption || "";
  const ref = useRef<HTMLVideoElement>(null);
  const [broken, setBroken] = useState(() => !!src && !canPlay());
  const [playing, setPlaying] = useState(false);
  const choice = useRef<{ src: string; play: boolean } | null>(null); // the player's own Play or Pause, which counts from then on
  // a game runs and nobody uses the window: no file and no poster, unless the clip plays where somebody may be watching
  const hidden = usePageHidden();
  const away = useGpuRest() && (!playing || hidden);
  useEffect(() => {
    const video = ref.current;
    if (!video || !away) return;
    const at = video.currentTime;
    video.load(); // its address is gone: lets go of the file
    setPlaying(false);
    return () => { if (at) video.currentTime = at; };
  }, [away]);
  useEffect(() => {
    const video = ref.current;
    if (!video || !src || away) return;
    let shown = false;
    let ours = 0; // play and pause events still to come from update()
    const update = () => {
      const play = shown && !document.hidden && (choice.current?.src === src ? choice.current.play : motionAllowed(video));
      if (play !== video.paused) return;
      ours++;
      if (!play) video.pause();
      // A webview that refuses leaves the poster and the controls, and fires no event. A broken file fires `error`.
      else void video.play().catch((e) => { if (e.name === "NotAllowedError") ours--; });
    };
    const changed = () => { if (ours) ours--; else choice.current = { src, play: !video.paused }; };
    const observer = new IntersectionObserver((entries) => { shown = entries.at(-1)!.isIntersecting; update(); }, { threshold: .25 });
    observer.observe(video);
    for (const e of ["play", "pause"]) video.addEventListener(e, changed);
    for (const e of ["focus", "blur"]) window.addEventListener(e, update);
    document.addEventListener("visibilitychange", update);
    return () => {
      observer.disconnect();
      for (const e of ["play", "pause"]) video.removeEventListener(e, changed);
      for (const e of ["focus", "blur"]) window.removeEventListener(e, update);
      document.removeEventListener("visibilitychange", update);
      video.pause();
    };
  }, [src, broken, away]);

  if (!poster) return null;
  if (!src) return <Img src={poster} className={inline ? "k-bw-inline-still" : undefined} eager={!inline} alt={alt} />;
  const toggle = () => {
    const video = ref.current;
    if (!video) return;
    if (away) choice.current = { src, play: true }; // it has no file yet: it plays when that is back
    else if (video.paused) void video.play().catch(() => {});
    else video.pause();
  };
  return (
    <span className="k-bw-clip" data-inline={inline ? "" : undefined} style={{ aspectRatio: `${item.width} / ${item.height}` }}>
      {broken ? <>
        <Img src={poster} alt={alt} />
        <button type="button" className="k-bw-clip-action" data-deck-id={controlId} data-deck-autofocus={deck && !inline ? "" : undefined}
          data-deck-a={st("browse.pictures.browser")} onClick={() => void appOpenUrl(src).catch((error) => toast.error(error))}>
          {st("browse.pictures.browser")}
        </button>
      </> : <>
        <video ref={ref} controls muted loop playsInline preload="none" poster={away ? undefined : poster} src={away ? undefined : src} aria-label={alt || st("browse.pictures.play")}
          onError={() => setBroken(true)} onPlay={() => setPlaying(true)} onPause={() => setPlaying(false)} />
        {deck && <button type="button" className="k-bw-clip-action" data-deck-id={controlId} data-deck-autofocus={inline ? undefined : ""}
          data-deck-a={playing ? st("browse.pictures.pause") : st("browse.pictures.play")} onClick={toggle}>
          {playing ? st("browse.pictures.pause") : st("browse.pictures.play")}
        </button>}
      </>}
    </span>
  );
}
