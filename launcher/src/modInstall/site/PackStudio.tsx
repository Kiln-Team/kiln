// Linked mods on the maker's side, kiln.nexus's part: Pack Studio's "In the pack" / "Link to its page", and what a
// publish or a share says when the site does not take the pack. The Nexus Mods build has ../off.tsx's stand-ins.
import { useState } from "react";
import { useQuery, useQueryClient } from "@tanstack/react-query";
import * as api from "../../api/commands";
import type { KilnError, Studio, StudioMod } from "../../api/commands";
import { sk } from "../../studio/state";
import { Banner, Button, Select, toast } from "../../ui";
import { siteT, useSiteT } from "./words";

const keyOf = (m: { kind: string; id: string }) => m.kind + "/" + m.id;

/** `show`: the choice has a place; `can`: the mods that could be linked, by kind/id. */
export interface PackLinks { show: boolean; can: string[]; error: string | null }

/** Which mods can be linked. The chosen ones are looked up again whenever the pack changes (a mod got a new version). */
export function usePackLinks(st: Studio): PackLinks {
  const qc = useQueryClient();
  const q = useQuery({
    queryKey: ["studio_links", st.source.id, st.revision],
    queryFn: async () => {
      const r = await api.studioLinks(st.source.id);
      // (a save on its way answers with the newer source itself)
      if (!qc.isMutating({ mutationKey: ["studio_save", st.source.id] })) qc.setQueryData(sk.get(st.source.id), r.studio);
      return { offered: r.offered, can: r.can };
    },
    enabled: st.mods.length > 0, retry: false, refetchOnWindowFocus: false, staleTime: 60_000, placeholderData: (before) => before,
  });
  return {
    show: !!q.data?.offered || st.mods.some((m) => m.link),
    can: q.data?.can ?? [],
    error: q.error ? api.toKilnError(q.error).message : null,
  };
}

/** Chooses for these mods; the studio as it is then, or null when it failed (said). */
async function choose(qc: ReturnType<typeof useQueryClient>, id: string, mods: string[], on: boolean): Promise<Studio | null> {
  try {
    const next = await api.studioLinkSet(id, mods, on);
    qc.setQueryData(sk.get(id), next);
    return next;
  } catch (e) {
    toast.error(e, siteT("pack.studio.changeFailed"));
    return null;
  }
}

export function PackLinkColumn() {
  const site = useSiteT();
  return <>{site("pack.studio.column")}</>;
}

/** One mod's choice; a mod with no page only says that it is in the pack. */
export function PackLinkCell({ studio: st, mod: m, links }: { studio: Studio; mod: StudioMod; links: PackLinks }) {
  const site = useSiteT();
  const qc = useQueryClient();
  const [busy, setBusy] = useState(false);
  if (!m.link && !links.can.includes(keyOf(m))) return <span className="kst-dim">{site("pack.studio.inPack")}</span>;
  const set = async (v: string) => {
    setBusy(true);
    await choose(qc, st.source.id, [keyOf(m)], v === "link");
    setBusy(false);
  };
  return (
    <>
      <Select value={m.link ? "link" : "pack"} disabled={busy} aria-label={site("pack.studio.choiceAria", { name: m.name })} data-testid={"studio-link-" + m.id}
        onChange={(v) => void set(v)} options={[{ value: "pack", label: site("pack.studio.inPack") }, { value: "link", label: site("pack.studio.link") }]} />
      {m.link && !m.linked && <div className="kst-warn-text" data-testid={"studio-link-none-" + m.id}>{site("pack.studio.goesIn")}</div>}
    </>
  );
}

/** Over the list: every mod that has a page, at once. Also says why nothing could be asked. */
export function PackLinkAll({ studio: st, links }: { studio: Studio; links: PackLinks }) {
  const site = useSiteT();
  const qc = useQueryClient();
  const [busy, setBusy] = useState(false);
  const left = st.mods.filter((m) => !m.link && links.can.includes(keyOf(m))).map(keyOf);
  return (
    <>
      {links.error && <p className="kst-p kst-warn-text" data-testid="studio-link-error">{site("pack.studio.lookFailed", { error: links.error })}</p>}
      {links.show && links.can.length > 0 && (
        <div className="kst-row">
          <Button size="s" loading={busy} disabled={!left.length} data-testid="studio-link-all"
            onClick={() => { setBusy(true); void choose(qc, st.source.id, left, true).finally(() => setBusy(false)); }}>{site("pack.studio.linkAll")}</Button>
        </div>
      )}
    </>
  );
}

/** The Publish tab: which Kiln players need, and the chosen mods that go into the pack after all. */
export function PackLinkPublish({ studio: st }: { studio: Studio }) {
  const site = useSiteT();
  usePackLinks(st);
  const linked = st.mods.filter((m) => m.linked).length;
  const carried = st.mods.filter((m) => m.link && !m.linked).map((m) => m.name);
  if (!linked && !carried.length) return null;
  return (
    <div data-testid="studio-linked">
      {linked > 0 && st.needsKiln && <p className="kst-p" data-testid="studio-needs-kiln">{site("pack.studio.needsKiln", { count: linked, version: st.needsKiln })}</p>}
      {carried.length > 0 && <p className="kst-p kst-warn-text" data-testid="studio-carried">{site("pack.studio.carried", { count: carried.length, list: carried.join(", ") })}</p>}
    </div>
  );
}

/** The Credits tab: a linked mod is credited by its page. */
export function PackCreditByPage() {
  const site = useSiteT();
  return <span data-testid="studio-credit-by-page">{site("pack.studio.byPage")}</span>;
}

// ------------------------------------------------------------------------------- the site did not take the pack

/** `choice`: the pack carries what it may not; `link`: a mod it links to can't be had; `off`: no links right now. */
export interface PackRefusal { kind: "link" | "choice" | "off"; mods: { key: string; name: string; why: string; linkable: boolean }[] }

interface Refused { where?: string; kind?: string; id: string; reason: string; page?: string }

const WHY = ["missing", "unpublished", "withdrawn", "pulled", "none", "mismatch"];

/** A publish's or share's error as one of these; null: something else. `names`: the pack's mods by kind/id; `linked`:
 *  the pack links to something; `tried`: the mods already asked to be linked (one refused again has no page for this
 *  copy, so linking it is not offered a second time). */
export function packRefusal(k: KilnError, names: Record<string, string>, linked: boolean, tried: string[] = []): PackRefusal | null {
  const s = (k.detail as { service?: { error?: string; message?: string; mods?: Refused[] } } | undefined)?.service;
  if (!s) return null;
  if (s.error === "bad-index") return linked && s.message?.includes("links to mods") ? { kind: "off", mods: [] } : null;
  if ((s.error !== "pack-link" && s.error !== "pack-choice") || !s.mods?.length) return null;
  const link = s.error === "pack-link";
  return {
    kind: link ? "link" : "choice",
    mods: s.mods.map((m) => {
      const key = m.kind ? m.kind + "/" + m.id : m.id;
      // a mod with a page others can open may be linked to; a settings file or the layer's can't
      const could = !link && (m.where ?? "mod") === "mod" && ["reference", "unset", "public"].includes(m.reason) && !!m.page;
      const linkable = could && !tried.includes(key);
      const why = link ? (WHY.includes(m.reason) ? m.reason : "missing")
        : could ? (!linkable ? "otherCopy" : m.reason === "public" ? "linkOnly" : "carry") : m.reason === "none" ? "none" : "closed";
      return { key, name: names[key] ?? m.id, why, linkable };
    }),
  };
}

/** The one thing that puts it right: its words, and the mods to link (null: put the files in again). Null: nothing. */
export function packRefusalFix(refusal: PackRefusal): { label: string; link: string[] | null } | null {
  if (refusal.kind === "off") return { label: siteT("pack.refused.putIn"), link: null };
  const link = refusal.mods.filter((m) => m.linkable).map((m) => m.key);
  return link.length ? { label: siteT("pack.refused.linkInstead", { count: link.length }), link } : null;
}

/** What the site said, with that button; `bare`: the window has the button among its own (the Deck). */
export function PackRefusalBanner({ refusal, busy, bare, onLink, onPutIn }: { refusal: PackRefusal; busy?: boolean; bare?: boolean; onLink?: (mods: string[]) => void; onPutIn?: () => void }) {
  const site = useSiteT();
  const fix = bare ? null : packRefusalFix(refusal);
  const rest = refusal.mods.filter((m) => !m.linkable).length;
  const action = fix
    ? <Button size="s" variant="primary" loading={busy} data-testid={fix.link ? "pack-link-instead" : "pack-put-in"}
        onClick={() => fix.link ? onLink?.(fix.link) : onPutIn?.()}>{fix.label}</Button>
    : undefined;
  return (
    <Banner tone="warn" actions={action}>
      {/* (the heading in the text: beside it, a list sat far to the right) */}
      <div className="k-stack" data-testid="pack-refused">
        <div className="k-banner-title k-tone-warn">{site("pack.refused.title")}</div>
        {refusal.kind === "off" ? <div>{site("pack.refused.off")}</div> : (
          <>
            <div>{site(refusal.kind === "link" ? "pack.refused.cant" : "pack.refused.choice")}</div>
            <ul style={{ margin: 0, paddingLeft: 20 }}>{refusal.mods.map((m) => <li key={m.key}>{m.name}: {site("pack.reason." + m.why)}</li>)}</ul>
            {refusal.kind === "choice" && rest > 0 && <div>{site("pack.refused.takeOut", { count: rest })}</div>}
          </>
        )}
      </div>
    </Banner>
  );
}
