// One-off additions from a mod's page or its local details. The selection belongs to this dialog alone.
// Only the chosen target is read (reading a remote server can involve a connection).
import { useQuery, useQueryClient } from "@tanstack/react-query";
import { useState } from "react";
import { useNavigate } from "react-router-dom";
import { studioList } from "../../../api/commands";
import { qk, useActiveProfile, useGame, useProfiles } from "../../../api/hooks";
import { useCrucibleOn } from "../../../crucible/state";
import { useT } from "../../../i18n";
import { useServers } from "../../../pages/servers/serverApi";
import { sk } from "../../../studio/state";
import { Button, errorText, Modal, Spinner, toast } from "../../../ui";
import { useSiteT } from "../words";
import { bk, marks, type Mark } from "./api";
import { destinationAction, isCurrent, packDestinations, type Destination } from "./detail";
import { doWords, InstallProgress } from "./parts";
import { useInstall, usePress, type Pressed } from "./press";
import { placeKey, takesMods, type Place } from "./state";
import "./actions.css";

type Kind = "pack" | "server";
interface Props {
  mod: Pressed;
  main?: Place | null;
  gameOnly?: boolean;
  /** From local details: use the actual installed version when known. */
  version?: string;
  flush?: () => Promise<boolean>;
}

export function DestinationActions({ mod, main, gameOnly, version, flush }: Props) {
  const st = useSiteT();
  const studio = useCrucibleOn();
  const [kind, setKind] = useState<Kind | null>(null);
  const [adding, setAdding] = useState<Destination | null>(null);
  const install = useInstall();
  const press = usePress(adding?.target ?? null, mod.id);
  const go = async (to: Destination, game: string | null, mark: Mark) => {
    setKind(null);
    setAdding(to);
    try { await install(to, game, mod, { fixed: true, version, mark }); } finally { setAdding(null); }
  };
  return (
    <>
      <span className="k-bw-destinations">
        {studio && <Button size="s" disabled={!!press} aria-haspopup="dialog" data-testid="browse-add-pack" onClick={() => setKind("pack")}>{st("browse.action.pack")}</Button>}
        <Button size="s" disabled={!!press} aria-haspopup="dialog" data-testid="browse-add-server" onClick={() => setKind("server")}>{st("browse.action.server")}</Button>
      </span>
      {adding && press && (!main || placeKey(adding.target) !== placeKey(main.target)) && (
        <span className="k-bw-adding">
          <span dir="auto">{adding.name}</span>
          <InstallProgress name={mod.title} press={press} large testId="browse-add-progress" />
        </span>
      )}
      {kind && (kind === "server" || studio) && <Choose kind={kind} mod={mod} version={version} gameOnly={gameOnly} flush={flush} onAdd={go} onClose={() => setKind(null)} />}
    </>
  );
}

const keyOf = (d: Destination) => d.pack?.id ?? d.target.id;

function Choose({ kind, mod, version, gameOnly, flush, onAdd, onClose }: Props & {
  kind: Kind; onAdd: (to: Destination, game: string | null, mark: Mark) => void; onClose: () => void;
}) {
  const st = useSiteT();
  const t = useT();
  const nav = useNavigate();
  const pack = kind === "pack";
  const title = st(pack ? "browse.action.pack" : "browse.action.server");
  const qc = useQueryClient();
  const game = useGame();
  const gameId = game.game?.id ?? null;
  const active = useActiveProfile(gameId);
  const profiles = useProfiles();
  const servers = useServers();
  const packs = useQuery({ queryKey: sk.list, queryFn: studioList, enabled: pack, retry: false, staleTime: 0 });
  const list = pack ? packs : servers;
  const error = list.error ?? (pack ? profiles.error ?? active.error ?? game.error : null);
  const loading = list.isPending || game.loading || (pack && (profiles.isPending || (!!gameId && active.isPending)));
  const current = gameId ? active.data?.profileId ?? null : null;
  const choices: Destination[] = pack ? packDestinations(packs.data ?? [], profiles.data ?? [])
    : (servers.data ?? []).filter(takesMods).map((s) => ({ name: s.name, target: { kind: "server", id: s.id } }));
  const [picked, setPicked] = useState<string | null>(null);
  const [saving, setSaving] = useState(false);
  const to = choices.find((d) => keyOf(d) === picked);
  const target = to?.target;
  const status = useQuery({
    queryKey: target ? [...bk.marksOf(target, [mod.id]), gameId] : [...bk.marks, "none"],
    queryFn: () => marks([mod.id], target!, gameId), enabled: !!target, retry: false, staleTime: 0,
  });
  const mark = status.data?.marks[mod.id];
  const busy = usePress(target ?? null, mod.id);
  const action = destinationAction(mark, version);
  const blocked = !pack && gameOnly;
  const failed = !!to && !status.isFetching && (!!status.error || !!status.data?.silent || !mark);
  const disabled = !to || !action || !!error || loading || list.isFetching || status.isFetching || failed || !!busy || saving;
  const shared = to?.pack && choices.filter((d) => d.target.id === to.target.id && d.pack?.id !== to.pack?.id).map((d) => d.name);
  const add = async () => {
    if (disabled || !to || !mark) return;
    if (flush) {
      setSaving(true);
      try { if (!await flush()) return; } catch (e) { toast.error(e); return; } finally { setSaving(false); }
    }
    onAdd(to, gameId, mark);
  };
  const retry = () => {
    void list.refetch();
    if (pack && profiles.error) void profiles.refetch();
    if (pack && game.error) void qc.invalidateQueries({ queryKey: qk.games });
    if (pack && active.error) void active.refetch();
  };
  return (
    <Modal open title={title} onClose={onClose} locked={saving} width={500}
      footer={<div className="k-bw-destination-buttons">
        <Button variant="ghost" disabled={saving} onClick={onClose}>{t("common.cancel")}</Button>
        {!blocked && !error && !loading && !choices.length && (
          <Button onClick={() => { onClose(); nav(pack ? "/studio" : "/servers"); }}>{t(pack ? "studio.title" : "nav.servers")}</Button>
        )}
        {!blocked && !error && choices.length > 0 && (
          <Button variant="primary" data-testid="browse-add-confirm" disabled={disabled} loading={saving} onClick={() => void add()}>
            {action === "update" && to ? doWords(st, mark, to).words : title}
          </Button>
        )}
      </div>}>
      <div className="k-bw-destination" data-testid="browse-destination">
        <strong dir="auto">{mod.title}</strong>
        {blocked ? <p>{st("install.gameOnly")}</p>
          : error ? <div role="alert">{errorText(error)} <Button onClick={retry}>{st("browse.trouble.again")}</Button></div>
          : loading ? <Spinner />
          : !choices.length ? <p>{st(pack ? "browse.action.noPacks" : "browse.action.noServers")}</p>
          : (
            <>
              <div role="radiogroup" aria-label={title} className="k-bw-destination-list">
                {choices.map((d) => (
                  <label key={keyOf(d)}>
                    <input type="radio" name="browse-destination" value={keyOf(d)} checked={d === to} disabled={saving} onChange={() => setPicked(keyOf(d))} />
                    <span>
                      <bdi>{d.name}</bdi>
                      {choices.some((other) => other !== d && other.name === d.name) && <small dir="ltr">{keyOf(d)}</small>}
                      {d.pack && <small>{d.pack.version} · {st(isCurrent(d, current) ? "browse.action.current" : "browse.action.profile", { name: d.pack.profile })}</small>}
                    </span>
                  </label>
                ))}
              </div>
              {to && <div role="status">
                {status.isFetching ? <Spinner /> : failed ? (
                  <>{status.error ? errorText(status.error) : st("browse.place.silent", { place: to.name })} <Button size="s" onClick={() => void status.refetch()}>{st("browse.trouble.again")}</Button></>
                ) : mark && (
                  <>
                    {busy ? <p>{st("browse.do.going")}</p> : mark.waiting ? <p>{st("browse.do.waiting")}</p> : mark.have === "installed"
                      ? <p>{[st("browse.do.installed"), mark.version, !mark.on && st("browse.action.disabled")].filter(Boolean).join(" · ")}</p>
                      : mark.have === "elsewhere" && <p>{doWords(st, mark, to).hint}</p>}
                    {action && to.pack && isCurrent(to, current) && <p className="k-tone-warn">{st("browse.action.changes", { name: to.pack.profile })}</p>}
                    {action && !!shared?.length && <p className="k-tone-warn">{st("browse.action.shared", { names: shared.join(", ") })}</p>}
                  </>
                )}
              </div>}
            </>
          )}
      </div>
    </Modal>
  );
}
