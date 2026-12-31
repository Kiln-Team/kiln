// The same editors as a pack layer, with a local revision instead of a pack source or a profile.
import { useState } from "react";
import { useQuery, useQueryClient } from "@tanstack/react-query";
import { useNavigate } from "react-router-dom";
import * as api from "../../api/commands";
import { useT } from "../../i18n";
import { Banner, Button, Field, Modal, Page, PageHeader, Spinner, TextArea, TextInput, pickPaths, toast } from "../../ui";
import DataTab from "../data/DataTab";
import { Standalone, useDraft, useDrafts } from "../data/store";
import { DatapackShelf, DeleteDraft, draftUrl, shelfKey } from "./Shelf";

const initial: api.DatapackDetails = { name: "", id: "", version: "1.0.0", author: "", description: "", license: "" };
const projectKey = (key: string) => ["studio_layer_lint", "datapack:" + key, "project"] as const;
const suggestId = (name: string) => name.toLowerCase().replace(/[^a-z0-9]+/g, "-").slice(0, 64).replace(/^-|-$/g, "");
const safeId = (id: string) => /^[a-z0-9][a-z0-9._-]{0,63}$/.test(id) && !id.endsWith(".") && !/^(con|aux|prn|nul|com[1-9]|lpt[1-9])($|\.)/.test(id);

type Confirmation = { base: api.DatapackBase; folder: string; file: string; fingerprint: string };

export default function DatapackPage({ draftKey, back }: { draftKey: string; back: string }) {
  const t = useT();
  const nav = useNavigate();
  const qc = useQueryClient();
  const creating = draftKey === "new";
  const packId = "datapack:" + draftKey;
  const query = useQuery({
    queryKey: projectKey(draftKey), queryFn: () => api.datapackOpen(draftKey),
    enabled: !creating && draftKey !== "list", retry: false, refetchOnWindowFocus: false,
  });
  const project = query.data;
  const meta = useDraft(packId + ":details", project?.base.revision, () => project?.draft.details ?? initial);
  const dirty = useDrafts((s) => Object.entries(s.by).some(([k, d]) => k.startsWith(packId + ":") && d.dirty));
  const [busy, setBusy] = useState<"details" | "files" | "exporting" | null>(null);
  const [error, setError] = useState<{ title: string; message: string } | null>(null);
  const [confirm, setConfirm] = useState<Confirmation | null>(null);
  const [deleting, setDeleting] = useState(false);
  const [result, setResult] = useState<{ revision: string; file: string } | null>(null);

  if (draftKey === "list") return <Page wide><PageHeader title={t("studio.title")} /><DatapackShelf /></Page>;
  const backButton = <Button variant="ghost" disabled={!!busy} onClick={() => nav(back)} data-testid="datapack-back">{t("studio.title")}</Button>;
  if (!creating && !project) {
    return <Page>{query.error ? <Banner tone="err" title={t("studio.datapack.openFailed")} actions={backButton}>
      {api.toKilnError(query.error).message}</Banner> : <Spinner />}</Page>;
  }

  const details = meta.value;
  const id = details.id;
  const valid = !!details.name.trim() && !!details.author.trim() && safeId(id) && !!details.version.trim();
  const save = async (draft: api.DatapackDraft, kind: "details" | "files") => {
    const at = document.activeElement;
    setBusy(kind);
    setError(null);
    setResult(null);
    try {
      const saved = await api.datapackSave(project?.base ?? null, draft);
      const key = projectKey(saved.base.key);
      await qc.cancelQueries({ queryKey: key });
      qc.setQueryData(key, saved);
      void qc.invalidateQueries({ queryKey: shelfKey });
      void qc.invalidateQueries({ queryKey: ["studio_pick", packId] });
      return saved;
    } finally {
      setBusy(null);
      // The locked editor drops the focus. Saving with the keyboard goes on where it was.
      requestAnimationFrame(() => {
        if (document.activeElement === document.body && at instanceof HTMLElement && at.isConnected) at.focus({ preventScroll: true });
      });
    }
  };
  const saveDetails = async () => {
    if (!valid || busy) return;
    try {
      const saved = await save({
        details: { id, name: details.name.trim(), version: details.version.trim(), author: details.author.trim(),
          description: details.description.trim(), license: details.license.trim() },
        files: project?.draft.files ?? {},
      }, "details");
      meta.saved();
      if (creating) nav(draftUrl(saved.base.key), { replace: true });
    } catch (e) { setError({ title: t("studio.datapack.saveFailed"), message: api.toKilnError(e).message }); }
  };
  const input = (field: keyof api.DatapackDetails, label: string, required = true) => {
    const name = "datapack-" + field;
    const invalid = field === "id" && !!id && !safeId(id);
    const change = (value: string) => {
      setError(null);
      const next = { ...details, [field]: value };
      if (creating && field === "name" && (!id || id === suggestId(details.name))) next.id = suggestId(value);
      meta.change(next);
    };
    return <Field htmlFor={name} label={label} error={invalid ? t("studio.datapack.idHint") : undefined}
      hint={field === "id" && !invalid ? t("studio.datapack.idHint") : undefined}>
      {field === "description"
        ? <TextArea id={name} data-testid={name} rows={2} maxLength={2000} value={details[field]} onChange={(e) => change(e.target.value)} />
        : <TextInput id={name} data-testid={name} required={required} invalid={invalid} maxLength={field === "id" ? 64 : 100}
          mono={field === "id" || field === "version"} value={details[field]} placeholder={field === "id" ? "camp-gear" : undefined}
          onChange={(e) => change(e.target.value)} />}
    </Field>;
  };

  const reason = !project ? null : dirty ? t("studio.datapack.unsaved") : !project.lint.ok ? t("studio.datapack.invalid")
    : !project.hasChanges ? t("studio.datapack.empty") : null;
  const exportFile = async (approved?: Confirmation) => {
    if (!project || reason || busy) return;
    setBusy("exporting");
    setResult(null);
    setError(null);
    try {
      const folder = approved?.folder ?? (api.isTauri()
        ? (await pickPaths({ directory: true, kind: "studioPackSave", title: t("studio.datapack.pick") }))?.[0]
        : (await api.loadMock()).mockPickFolder());
      if (!folder) return;
      const base = approved?.base ?? project.base;
      const reply = await api.datapackExport(base, folder, approved?.fingerprint ?? null);
      if (reply.status === "exists") setConfirm({ ...reply, folder, base });
      else setResult({ revision: base.revision, file: reply.file });
    } catch (e) {
      setError({ title: t("studio.datapack.exportFailed"), message: api.toKilnError(e).message });
    } finally { setBusy(null); }
  };

  return (
    <Page wide className="kdp-page">
      <PageHeader title={project?.draft.details.name ?? t("studio.datapack.new")} sub={t("studio.datapack.scope")} actions={<>
        {backButton}
        {project && <Button variant="ghost" disabled={!!busy} onClick={() => setDeleting(true)} data-testid="datapack-delete">{t("common.delete")}</Button>}
      </>} />
      <fieldset className="kdp-editor kst-section" disabled={!!busy}>
        <form className="kdp-details" data-testid="datapack-details" onSubmit={(e) => { e.preventDefault(); void saveDetails(); }}>
          {input("name", t("studio.newName"))}
          {input("id", t("studio.datapack.id"))}
          {input("version", t("studio.publish.version"))}
          {input("author", t("studio.credits.author"))}
          {input("license", t("mods.details.license"), false)}
          {input("description", t("studio.data.added.description"), false)}
          <div className="kst-row kdp-actions">
            <Button type="submit" variant={creating ? "primary" : "secondary"} data-testid="datapack-save" disabled={!valid || !meta.dirty}
              loading={busy === "details"}>{creating ? t("studio.datapack.create") : t("studio.datapack.save")}</Button>
            {meta.dirty && <Button variant="ghost" onClick={() => { meta.saved(); setError(null); }}>{t("studio.data.discard")}</Button>}
            {project && <span className={meta.dirty ? "kst-warn-text" : "kst-dim"} role="status">{meta.dirty ? t("studio.data.unsaved") : t("studio.data.saved")}</span>}
          </div>
        </form>
        {error && <Banner tone="err" title={error.title}>{error.message}</Banner>}
        {project && <>
          <div className="kst-row kst-between kdp-export">
            <div>
              <span className="kst-mono">{project.draft.details.id}-{project.draft.details.version}.kiln</span>
              {reason && <p className="kst-p kst-warn-text" data-testid="datapack-blocked" role="status">{reason}</p>}
            </div>
            <div className="kst-row">
              <Button variant="ghost" disabled={dirty} onClick={() => { setError(null); void query.refetch(); }}>{t("studio.recheck")}</Button>
              <Button variant="primary" loading={busy === "exporting"} disabled={!!reason || !!query.error} data-testid="datapack-export"
                onClick={() => void exportFile()}>{t("studio.datapack.export")}</Button>
            </div>
          </div>
          {query.error && <Banner tone="err" title={t("studio.datapack.openFailed")}>{api.toKilnError(query.error).message}</Banner>}
          {result && !dirty && result.revision === project.base.revision &&
            <Banner tone="ok" title={t("studio.datapack.exported")} actions={<Button size="s" onClick={() => void api.appOpenPath(result.file).catch((e) => toast.error(e))}>
              {t("engineSettings.showInFolder")}</Button>}><span data-testid="datapack-file" data-menu-copy={result.file}>{result.file}</span></Banner>}
          <Standalone.Provider value={{ project, saveFiles: async (files) => (await save({ ...project.draft, files }, "files")).lint }}>
            <DataTab packId={packId} />
          </Standalone.Provider>
        </>}
      </fieldset>
      {project && deleting && <DeleteDraft draftKey={draftKey} name={project.draft.details.name} word={project.draft.details.id}
        onClose={() => setDeleting(false)} onDeleted={() => { nav(back, { replace: true }); qc.removeQueries({ queryKey: projectKey(draftKey) }); }} />}
      {confirm && <Modal open title={t("studio.datapack.replaceTitle")} onClose={() => setConfirm(null)} footer={<>
        <Button data-autofocus onClick={() => setConfirm(null)}>{t("common.cancel")}</Button>
        <Button variant="danger" data-testid="datapack-replace" onClick={() => { setConfirm(null); void exportFile(confirm); }}>{t("studio.datapack.replace")}</Button>
      </>}><p className="kst-mono kdp-path">{confirm.file}</p></Modal>}
    </Page>
  );
}
