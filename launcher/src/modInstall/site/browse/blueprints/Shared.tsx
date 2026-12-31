import { useQuery } from "@tanstack/react-query";
import { useEffect, useRef, useState } from "react";
import { toKilnError } from "../../../../api/commands";
import { useLocation } from "react-router-dom";
import { isDeckPath } from "../../../../deck/mode";
import { Dialog } from "../../../../deck/ui";
import { fmtBytes, Modal, type ModalProps } from "../../../../ui";
import { siteT, useSiteT } from "../../words";
import { many } from "../parts";
import { ground, letters } from "../Picture";
import * as api from "./api";

export const read = { retry: false, refetchOnWindowFocus: false, refetchOnReconnect: false } as const;
export const pngSrc = (bytes: string) => "data:image/png;base64," + bytes;

export function BlueprintPicture({ row, full = false }: { row: api.Blueprint; full?: boolean }) {
  const box = useRef<HTMLSpanElement>(null);
  const [near, setNear] = useState(full);
  useEffect(() => {
    if (full || !box.current) return;
    const observer = new IntersectionObserver(([entry]) => setNear(entry.isIntersecting), { rootMargin: "280px" });
    observer.observe(box.current);
    return () => observer.disconnect();
  }, [full]);
  return <span ref={box} className={"k-bw-cover k-bp-cover" + (full ? " full" : "")} style={ground(row.code)} data-drawn="" aria-hidden>
    {near ? <Image row={row} /> : null}
  </span>;
}

function Image({ row }: { row: api.Blueprint }) {
  const pic = useQuery({ queryKey: ["blueprint-image", row.code], queryFn: () => api.image(row.code), staleTime: 300_000, gcTime: 30_000, ...read });
  return pic.data ? <img src={pngSrc(pic.data)} data-there="" alt="" draggable={false} decoding="async" />
    : <span className="k-bw-cover-letters">{letters(row.name)}</span>;
}

export function Facts({ row }: { row: api.Facts }) {
  const st = useSiteT();
  return <div className="k-bp-line k-hint">
    <span>{row.size.join(" × ")}</span>
    <span>{st("browse.blueprints.cells", { n: many(row.cells) })}</span>
    <span>{st("browse.blueprints.props", { n: many(row.propCount) })}</span>
    <span>{fmtBytes(row.bytes)}</span>
  </div>;
}

export function problem(error: unknown): string {
  const e = toKilnError(error);
  const d = e.detail as { blueprint?: string; code?: string; status?: number; service?: { error?: string; retryAfter?: number; limit?: number } } | undefined;
  const service = d?.service;
  const why = d?.blueprint ?? service?.error;
  const text = (id: string) => siteT(`browse.blueprints.${id}`);
  if (why === "owner") return siteT("browse.blueprints.owner", { code: d?.code ?? "" });
  if (why === "gate" || why === "not-eligible") return text("gate");
  if (why === "banned" || why === "blocked" || why === "destination") return text(why);
  if (why === "too-big") return text(service?.limit === 524288 ? "picture" : "file");
  if (why === "file" || why === "bad-blueprint") return text("file");
  if (why === "picture" || why === "bad-thumbnail") return text("picture");
  if (e.code === "auth_failed") return text("ended");
  if (e.code === "hash_mismatch" || e.code === "conflict") return text("changed");
  if (e.code === "not_found" || why === "not-found" || why === "gone" || why === "under-review" || d?.status === 410) return text("missing");
  if (why === "quota") return text("quota");
  if (service?.retryAfter) return siteT("browse.blueprints.wait", { n: service.retryAfter });
  if (e.code === "network" || e.code === "timeout" || e.code === "busy") return text("offline");
  return e.message;
}

/** Dialog owns the Deck controller layer. The form contents, saved draft and validations are shared. */
export function BlueprintModal(props: ModalProps) {
  const { open, title, onClose, footer, locked, children } = props;
  if (!isDeckPath(useLocation().pathname)) return <Modal {...props} />;
  return open ? <Dialog name="blueprints" wide title={title} onClose={onClose} buttons={footer} locked={locked}>{children}</Dialog> : null;
}
