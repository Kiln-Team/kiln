// Linked mods on the maker's side, kiln.nexus's part: Pack Studio's "Carry the file" / "Link to its page", and what a
// publish or a share says when the site does not take the pack. The Nexus Mods build has ../off.tsx's stand-ins.
import { useState, type ReactNode } from "react";
import { useQuery, useQueryClient } from "@tanstack/react-query";
import * as api from "../../api/commands";
import type { KilnError, Studio, StudioMod } from "../../api/commands";
import { sk } from "../../studio/state";
import { Banner, Button, Select, toast } from "../../ui";
import { siteT, useSiteT } from "./words";

const keyOf = (m: { kind: string; id: string }) => m.kind + "/" + m.id;

/** `show`: the choice has a place; `can`: the mods that could be linked, by kind/id; `leave`: those whose authors ask
 *  modpacks to leave them out, which only the maker's own choice links. */
export interface PackLinks { show: boolean; can: string[]; leave: string[]; error: string | null }

/** Which mods can be linked. The chosen ones are looked up again whenever the pack changes (a mod got a new version). */
export function usePackLinks(st: Studio): PackLinks {
  const qc = useQueryClient();
  const q = useQuery({
    queryKey: ["studio_links", st.source.id, st.revision],
    queryFn: async () => {
      const r = await api.studioLinks(st.source.id);
      // (a save on its way answers with the newer source itself)
      if (!qc.isMutating({ mutationKey: ["studio_save", st.source.id] })) qc.setQueryData(sk.get(st.source.id), r.studio);
      return { offered: r.offered, can: r.can, leave: r.leave };
    },
    enabled: st.mods.length > 0, retry: false, refetchOnWindowFocus: false, staleTime: 60_000, placeholderData: (before) => before,
  });
  return {
    show: !!q.data?.offered || st.mods.some((m) => m.link) || !!q.data?.leave.length,
    can: q.data?.can ?? [],
    leave: q.data?.leave ?? [],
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

/** One mod's choice; a mod with no page only says that the pack carries its file. */
export function PackLinkCell({ studio: st, mod: m, links }: { studio: Studio; mod: StudioMod; links: PackLinks }) {
  const site = useSiteT();
  const qc = useQueryClient();
  const [busy, setBusy] = useState(false);
  const leave = links.leave.includes(keyOf(m)) && <div className="kst-warn-text" data-testid={"studio-leave-" + m.id}>{site("pack.studio.leaveOut")}</div>;
  if (!m.link && !links.can.includes(keyOf(m))) return <><span className="kst-dim">{site("pack.studio.inPack")}</span>{leave}</>;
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
      {leave}
    </>
  );
}

/** Over the list: every mod that has a page, at once. Also says why nothing could be asked. */
export function PackLinkAll({ studio: st, links }: { studio: Studio; links: PackLinks }) {
  const site = useSiteT();
  const qc = useQueryClient();
  const [busy, setBusy] = useState(false);
  const left = st.mods.filter((m) => !m.link && links.can.includes(keyOf(m)) && !links.leave.includes(keyOf(m))).map(keyOf);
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

/** Where a mod comes from, in the Mods tab: a linked one's page, else what the tab says. */
export function PackLinkSource({ mod: m, children }: { mod: StudioMod; children: ReactNode }) {
  if (!m.linked) return <>{children}</>;
  const page = "kiln.nexus/mods/" + m.linked.project;
  const open = () => void api.appOpenUrl("https://" + page).catch((e) => toast.error(e));
  return <button type="button" className="k-link" data-menu-link={"https://" + page} onClick={open} data-testid={"studio-page-" + m.id}>{page}</button>;
}

/** Whether a mod's page names its maker, so the pack needs no credit for it. */
export const creditOnPage = (m: StudioMod) => !!m.linked;

/** The Credits tab: a linked mod is credited by its page. */
export function PackCreditByPage() {
  const site = useSiteT();
  return <span data-testid="studio-credit-by-page">{site("pack.studio.byPage")}</span>;
}

/** The Credits tab, instead of two empty fields: its page names the maker, and `onType` opens the fields. */
export function PackCreditOnPage({ name, onType }: { name: string; onType: () => void }) {
  const site = useSiteT();
  return (
    <span className="kst-row">
      <span className="kst-dim">{site("pack.studio.pageNames")}</span>
      <Button size="s" variant="ghost" onClick={onType} aria-label={site("pack.studio.typeCredit") + ": " + name} data-testid="studio-credit-type">{site("pack.studio.typeCredit")}</Button>
    </span>
  );
}

// ------------------------------------------------------------------------------- the site did not take the pack

/** `choice`: the pack carries what it may not; `link`: a mod it links to can't be had; `off`: no links right now.
 *  `linkable`: it can be linked to instead; `carry`: its file can go in instead. `links` (off): how many it linked to. */
export interface PackRefusal { kind: "link" | "choice" | "off"; links?: number; mods: { key: string; name: string; why: string; linkable: boolean; carry: boolean }[] }

/** The one thing that puts a refusal right: the mods to link to, or the ones whose files go in instead (`all`: of every
 *  linked mod). */
export interface PackFix { label: string; to: "link" | "carry"; mods: string[]; all?: boolean }

/** The links as they are after `fix`. */
export const fixedLinks = (links: string[], fix: PackFix) =>
  fix.to === "link" ? [...new Set([...links, ...fix.mods])] : fix.all ? [] : links.filter((k) => !fix.mods.includes(k));

/** In `notLinks`: no mod at all. */
const ANY = "*";

interface Refused { where?: string; kind?: string; id: string; reason: string; page?: string }

const WHY = ["missing", "unpublished", "withdrawn", "pulled", "none", "mismatch"];
/** The reasons that are about the link only: the file itself may still go into the pack (the site has the word). */
const CARRY = ["missing", "unpublished", "withdrawn", "mismatch"];

/** A publish's or share's error as one of these; null: something else. `names`: the pack's mods by kind/id; `linked`:
 *  the pack links to something; `tried`: the mods asked to be linked (one refused all the same has no page for this
 *  copy); `no`: what `notLinks` said of the tries before. Linking either is not offered a second time, and a mod whose
 *  author asks modpacks to leave it out (`leave`) is never offered. */
export function packRefusal(k: KilnError, names: Record<string, string>, linked: boolean, tried: string[] = [], no: string[] = [], leave: string[] = []): PackRefusal | null {
  const s = (k.detail as { service?: { error?: string; message?: string; mods?: Refused[] } } | undefined)?.service;
  if (!s) return null;
  if (s.error === "bad-index") return linked && s.message?.includes("links to mods") ? { kind: "off", links: tried.length, mods: [] } : null;
  if ((s.error !== "pack-link" && s.error !== "pack-choice") || !s.mods?.length) return null;
  const link = s.error === "pack-link";
  return {
    kind: link ? "link" : "choice",
    mods: s.mods.map((m) => {
      const key = m.kind ? m.kind + "/" + m.id : m.id;
      // a mod with a page others can open may be linked to; a settings file or the layer's can't
      const could = !link && (m.where ?? "mod") === "mod" && ["reference", "unset", "public"].includes(m.reason) && !!m.page;
      const left = could && leave.includes(key);
      const neither = could && (no.includes(key) || no.includes(ANY));
      const linkable = could && !left && !neither && !tried.includes(key);
      const why = link ? (WHY.includes(m.reason) ? m.reason : "missing")
        : left ? "none" : could ? (neither ? "neither" : !linkable ? "otherCopy" : m.reason === "public" ? "linkOnly" : "carry") : m.reason === "none" ? "none" : "closed";
      return { key, name: names[key] ?? m.id, why, linkable, carry: link && CARRY.includes(why) };
    }),
  };
}

/** The one thing that puts it right. Null: nothing Kiln can do. */
export function packRefusalFix(refusal: PackRefusal): PackFix | null {
  if (refusal.kind === "off") return { label: siteT("pack.refused.putIn", { count: refusal.links || 2 }), to: "carry", mods: [], all: true };
  const to = refusal.kind === "link" ? "carry" : "link";
  const mods = refusal.mods.filter((m) => (to === "link" ? m.linkable : m.carry)).map((m) => m.key);
  return mods.length ? { label: siteT(to === "link" ? "pack.refused.linkInstead" : "pack.refused.putIn", { count: mods.length }), to, mods } : null;
}

/** The mods the site did not take as a link. While a button puts one refusal after the other right, they are not offered
 *  to be linked again; a try the player starts anew asks the site afresh. */
export const notLinks = (refusal: PackRefusal | null) =>
  (refusal?.kind === "link" ? refusal.mods.map((m) => m.key) : refusal?.kind === "off" ? [ANY] : []);

/** What the site said, with that button; `bare`: the window has the button among its own (the Deck). */
export function PackRefusalBanner({ refusal, busy, bare, onFix }: { refusal: PackRefusal; busy?: boolean; bare?: boolean; onFix?: (fix: PackFix) => void }) {
  const site = useSiteT();
  const fix = bare ? null : packRefusalFix(refusal);
  const rest = refusal.mods.filter((m) => !m.linkable && !m.carry).length;
  const action = fix
    ? <Button size="s" variant="primary" loading={busy} data-testid={fix.to === "link" ? "pack-link-instead" : "pack-put-in"}
        onClick={() => onFix?.(fix)}>{fix.label}</Button>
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
            {rest > 0 && <div>{site("pack.refused.takeOut", { count: rest })}</div>}
          </>
        )}
      </div>
    </Banner>
  );
}
