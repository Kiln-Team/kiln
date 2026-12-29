// The mock's side of linked mods (?packlinks=..., several with commas), laid over the Studio's, the share's and the pack
// window's answers; without the flag nothing changes. Not in the Nexus Mods build (../mockOff.ts).
//   leave: one mod's author asks modpacks to leave it out
//   marked: the Library has one of the two linked mods already, and it was taken down since · same: it has the other
//   one's version number with other contents
//   on: the site lets packs link (Pack Studio offers it) · choice: it refuses a carried mod until that one is linked
//   kept: "Ember run" (?crucible=shared) was shared with that mod linked
//   off: it takes no links just now · healthy | gone | offline: a pack window whose last two mods are linked
import type { CruciblePreview, CrucibleShareRequest, KilnError, PackIndex, PackPreview, Profile, Studio, StudioMod } from "../../api/commands";

type Handler = (args: Record<string, unknown>) => unknown;

const MB = 1_048_576;
/** The mod whose author asks packs to link to it (`choice`), one whose author asks to leave it out (`leave`), and one
 *  that has no page (the maker's own). */
const LINK_ONLY = "new-items";
const LEFT_OUT = "more-hotbars";
const NO_PAGE = "night-sky";
const key = (m: { kind: string; id: string }) => m.kind + "/" + m.id;
const source = (m: { id: string }, size = 4 * MB) => ({ type: "kiln.nexus", project: m.id, version: "mv_" + m.id, sha256: "ab".repeat(32), size });

export function packMock(handlers: Record<string, Handler>): Record<string, Handler> {
  const flags = new Set((typeof location !== "undefined" ? new URLSearchParams(location.search).get("packlinks") ?? "" : "").split(",").filter(Boolean));
  if (!flags.size) return {};
  const base = { ...handlers };
  const chosen = new Map<string, Set<string>>();
  const of = (pack: string) => chosen.get(pack) ?? chosen.set(pack, new Set()).get(pack)!;
  const refuse = (error: string, message: string, mods: unknown[] = []): never => {
    throw { code: "invalid_argument", message, detail: { status: 422, service: { error, message, mods } } } satisfies KilnError;
  };
  const linkOnly = (id = LINK_ONLY, name = "New items") => refuse("pack-choice", name + ": packs may not carry a copy of it. Take the file out and link to the mod: Pack Studio does it for you",
    [{ where: "mod", kind: "kiln", id, reason: "reference", page: "https://kiln.nexus/mods/" + id },
      ...(flags.has("leave") ? [{ where: "mod", kind: "kiln", id: LEFT_OUT, reason: "none" }] : [])]);
  const noLinks = () => refuse("bad-index", "This pack links to mods on kiln.nexus, which packs can't do here yet. Put the mods' files into the pack instead.");

  // ---------------------------------------------------------------- Pack Studio
  const decorate = (st: Studio): Studio => {
    const picked = of(st.source.id);
    const mods = st.mods.map((m): StudioMod => picked.has(key(m)) ? { ...m, link: true, ...(m.id === NO_PAGE ? {} : { linked: source(m) }) } : m);
    return { ...st, mods, revision: st.revision + [...picked].join(), ...(mods.some((m) => m.linked) ? { needsKiln: "1.0.0" } : {}) };
  };
  const get = (packId: unknown) => base.studio_get({ packId }) as Studio;
  const linkedNames = (packId: unknown) => decorate(get(packId)).mods.filter((m) => m.linked).map((m) => m.name);

  // ---------------------------------------------------------------- the pack window
  const state = ["healthy", "gone", "offline", "marked"].find((f) => flags.has(f));
  const linkTwo = <P extends PackPreview | CruciblePreview>(p: P): P => {
    if (!state) return p;
    const index: PackIndex = JSON.parse(JSON.stringify(p.index));
    // (marked: two mods the pack needs, so the window can't go on without the one that was taken down)
    const two = index.mods.filter((m) => m.kind === "kiln" && (state !== "marked" || m.dep !== "optional")).slice(-2);
    for (const m of two) { m.source = source(m, 6 * MB); delete m.file; delete m.credit; }
    index.format = 3;
    // (marked: the second one is in the Library already, so it is not missing)
    const lacking = state === "marked" ? two.slice(0, 1) : two;
    const fresh = lacking.length;
    const gone = state === "gone" ? two[0] : state === "marked" ? two[1] : null;
    return {
      ...p, index,
      missing: [...p.missing.filter((r) => !two.some((m) => m.kind === r.kind && m.id === r.id)), ...lacking.map((m) => ({ kind: m.kind, id: m.id, version: m.version, hash: m.hash }))],
      linked: {
        count: two.length, download: state === "offline" ? 12 * MB : (fresh - (state === "gone" ? 1 : 0)) * 6 * MB, missing: fresh, fetches: true,
        ...(gone ? { cant: [{ kind: gone.kind, id: gone.id, name: gone.name ?? gone.id, version: gone.version, why: state === "marked" ? "taken-down" : "withdrawn", optional: gone.dep === "optional",
          ...(flags.has("same") ? { same: true } : {}) }] } : {}),
        ...(state === "offline" ? { problem: "offline" } : { pages: two.map((m) => ({ kind: m.kind, id: m.id, maker: "emberforge", page: "https://kiln.nexus/mods/" + m.id })) }),
      },
    };
  };

  // ---------------------------------------------------------------- shares: the links are kept with them
  const kept = new Map<string, string[]>(flags.has("kept") ? [["ember-run", ["kiln/" + LINK_ONLY]]] : []);
  const links = (id: string, asked: unknown) => (asked as string[] | null | undefined) ?? kept.get(id) ?? [];
  const withLinks = (id: string, answer: unknown) => (answer ? { ...(answer as object), ...(kept.get(id)?.length ? { link: kept.get(id) } : {}) } : answer);

  const out: Record<string, Handler> = {
    studio_get: (a) => decorate(base.studio_get(a) as Studio),
    studio_save: (a) => decorate(base.studio_save(a) as Studio),
    studio_credits_set: (a) => decorate(base.studio_credits_set(a) as Studio),
    studio_links: (a) => {
      const studio = decorate(get(a.packId));
      return { studio, offered: flags.has("on"), can: flags.has("on") ? studio.mods.filter((m) => m.id !== NO_PAGE).map(key) : [],
        leave: flags.has("leave") ? studio.mods.filter((m) => m.id === LEFT_OUT).map(key) : [] };
    },
    studio_link_set: (a) => {
      for (const m of a.mods as string[]) { if (a.on) of(String(a.packId)).add(m); else of(String(a.packId)).delete(m); }
      return decorate(get(a.packId));
    },
    studio_publish_check: (a) => {
      const linked = linkedNames(a.packId);
      return (base.studio_publish_check(a) as string[]).flatMap((need) => {
        if (!need.startsWith("credits for ")) return [need];
        const left = need.slice("credits for ".length).split(", ").filter((n) => !linked.includes(n));
        return left.length ? ["credits for " + left.join(", ")] : [];
      });
    },
    studio_publish: (a) => {
      const studio = decorate(get(a.packId));
      if (flags.has("off") && studio.mods.some((m) => m.linked)) noLinks();
      if (flags.has("choice") && studio.mods.some((m) => m.id === LINK_ONLY && !m.linked)) linkOnly();
      return base.studio_publish(a);
    },
    crucible_share: (a) => {
      const req = a.request as CrucibleShareRequest;
      const prof = base.profile_get({ profileId: req.profile }) as Profile;
      const link = links(req.profile, req.link);
      if (flags.has("off") && link.length) noLinks();
      if (flags.has("choice") && prof.mods.kiln.some((m) => m.id === LINK_ONLY) && !link.includes("kiln/" + LINK_ONLY)) linkOnly();
      const answer = base.crucible_share(a);
      kept.set(req.profile, link);
      return answer;
    },
    crucible_shared: (a) => withLinks(String(a.profileId), base.crucible_shared(a)),
    crucible_server_shared: (a) => withLinks("server:" + a.serverId, base.crucible_server_shared(a)),
    crucible_share_server: (a) => {
      const link = links("server:" + a.serverId, a.link);
      if (flags.has("off") && link.length) noLinks();
      // (the mock server's one mod)
      if (flags.has("choice") && !link.includes("kiln/isle-icons")) linkOnly("isle-icons", "isle-icons");
      const answer = base.crucible_share_server(a);
      kept.set("server:" + a.serverId, link);
      return answer;
    },
    crucible_open: (a) => {
      const answer = base.crucible_open(a);
      const p = answer as CruciblePreview;
      return p && "index" in p ? linkTwo(p) : answer;
    },
    pack_inspect: (a) => linkTwo(base.pack_inspect(a) as PackPreview),
  };
  return out;
}
