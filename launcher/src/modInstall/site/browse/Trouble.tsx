// The site can't be read: what happened, in one plain sentence, and what the player can do. An older answer stays on
// screen with a line that says from when it is. Never "nothing found": that is an answer of the site.
import { useEffect, useState } from "react";
import { Button, fmtAgo } from "../../../ui";
import { useSiteT } from "../words";
import { siteT } from "../words";
import type { Trouble } from "./api";
import type { Said } from "./state";
import { CloudOff, Hourglass, MoonStar, RefreshCw, SearchX, type LucideIcon } from "lucide-react";

const ICON: Record<string, LucideIcon> = { closed: MoonStar, wait: Hourglass, "not-found": SearchX, gone: SearchX, "update-kiln": RefreshCw };

/** The words for a trouble: its title and the sentence under it. */
export function troubleWords(x: Trouble, left = x.retryAfter ?? 0): { title: string; text: string } {
  const key = { offline: "offline", server: "server", closed: "closed", wait: "wait", "bad-answer": "odd", "update-kiln": "updateKiln", "bad-cursor": "odd", "not-found": "notFound", gone: "gone" }[x.why] ?? "odd";
  return {
    title: siteT(`browse.trouble.${key}.title`),
    text: key === "wait" && left > 0 ? siteT("browse.trouble.wait.left", { count: left }) : siteT(`browse.trouble.${key}.text`, { min: x.min ?? "" }),
  };
}

/** Seconds until the site may be asked again. */
export function useLeft(x: Trouble | null) {
  const [until, setUntil] = useState(() => Date.now() + (x?.retryAfter ?? 0) * 1000);
  const [now, setNow] = useState(() => Date.now());
  useEffect(() => { setUntil(Date.now() + (x?.retryAfter ?? 0) * 1000); setNow(Date.now()); }, [x]);
  const left = Math.max(0, Math.ceil((until - now) / 1000));
  useEffect(() => {
    if (left <= 0) return;
    const timer = setTimeout(() => setNow(Date.now()), 1000);
    return () => clearTimeout(timer);
  }, [left, now]);
  return left;
}

/** In place of a list or a page. `back`: what else the player can do. */
export function TroublePanel({ trouble, retry, busy, back }: { trouble: Trouble; retry: () => void; busy?: boolean; back?: { label: string; go: () => void } }) {
  const st = useSiteT();
  const left = useLeft(trouble);
  const { title, text } = troubleWords(trouble, left);
  const Icon = ICON[trouble.why] ?? CloudOff;
  const gone = trouble.why === "not-found" || trouble.why === "gone";
  return (
    <div className="k-bw-trouble" role="status" data-testid="browse-trouble" data-why={trouble.why}>
      <span className="k-bw-trouble-icon" aria-hidden><Icon /></span>
      <h2>{title}</h2>
      <p>{text}</p>
      <div className="k-bw-trouble-do">
        {!gone && trouble.why !== "update-kiln" && <Button variant="primary" loading={busy} disabled={left > 0} onClick={retry} data-testid="browse-retry">{st("browse.trouble.again")}</Button>}
        {back && <Button variant={gone ? "primary" : "secondary"} onClick={back.go}>{back.label}</Button>}
      </div>
    </div>
  );
}

/** Above an answer from earlier: since when, and a way to ask again. */
export function OldLine({ of, retry, busy }: { of: Pick<Said<unknown>, "asOf" | "trouble"> | undefined; retry: () => void; busy?: boolean }) {
  const st = useSiteT();
  const left = useLeft(of?.trouble ?? null);
  if (!of?.asOf) return null;
  return (
    <div className="k-bw-old" role="status" data-testid="browse-old">
      <CloudOff size={16} aria-hidden />
      <span>{st("browse.old", { why: of.trouble ? troubleWords(of.trouble, left).title : "", when: fmtAgo(of.asOf) })}</span>
      <button type="button" className="k-link" disabled={busy || left > 0} onClick={retry}>{st("browse.trouble.again")}</button>
    </div>
  );
}
