// A list under a button: the pickers of Browse and the Mods list's Add menu. ui/Menu's look and keys: arrows, Home, End
// and Escape; a click elsewhere closes it.
import { Check, ChevronDown } from "lucide-react";
import { useEffect, useLayoutEffect, useRef, useState, type CSSProperties, type KeyboardEvent as ReactKeyboardEvent, type ReactNode, type RefObject } from "react";
import { createPortal } from "react-dom";
import "./popmenu.css";

export interface PopItem { key: string; icon?: ReactNode; label: ReactNode; hint?: ReactNode; checked?: boolean; disabled?: boolean; testId?: string; onSelect: () => void }
export interface PopGroup { title?: string; items: PopItem[] }
/** What the button takes. Nothing is put around it: the bars that hold it measure and space their own children. */
interface TriggerProps { ref: RefObject<HTMLButtonElement>; onClick: () => void; "aria-haspopup": "menu"; "aria-expanded": boolean }

export function PopMenu({ label, groups, trigger, testId, align = "left" }: { label: string; groups: PopGroup[]; trigger: (p: TriggerProps) => ReactNode; testId?: string; align?: "left" | "right" }) {
  const [open, setOpen] = useState(false);
  const [place, setPlace] = useState<CSSProperties>({});
  const button = useRef<HTMLButtonElement>(null);
  const list = useRef<HTMLDivElement>(null);
  useLayoutEffect(() => {
    const el = list.current;
    const anchor = button.current;
    if (!open || !el || !anchor) return;
    // Play may still be settling into place when Add opens. Keep the menu with its button,
    // including when the shell restores a scroll position just after focus moved to the menu.
    const position = (event?: Event) => {
      if (event && (!(event.target instanceof Node) || !event.target.contains(anchor))) return;
      const r = anchor.getBoundingClientRect();
      if (r.bottom <= 0 || r.top >= window.innerHeight) { setOpen(false); return; }
      const below = window.innerHeight - r.bottom - 14;
      const above = r.top - 14;
      const up = el.scrollHeight > below && above > below;
      const wide = Math.min(Math.max(r.width, 240), window.innerWidth - 16);
      const left = Math.max(8, Math.min(align === "right" ? r.right - Math.max(el.offsetWidth, wide) : r.left, window.innerWidth - Math.max(el.offsetWidth, wide) - 8));
      setPlace({ left, minWidth: wide, maxHeight: Math.max(160, up ? above : below), ...(up ? { bottom: window.innerHeight - r.top + 6 } : { top: r.bottom + 6 }) });
    };
    position();
    document.addEventListener("scroll", position, true);
    (el.querySelector<HTMLElement>('[aria-checked="true"]') ?? el.querySelector<HTMLElement>(".k-menu-item:not(:disabled)"))?.focus({ preventScroll: true });
    return () => document.removeEventListener("scroll", position, true);
  }, [open, align]);
  useEffect(() => {
    if (!open) return;
    const away = (e: MouseEvent) => { const on = e.target as Node; if (!button.current?.contains(on) && !list.current?.contains(on)) setOpen(false); };
    const key = (e: KeyboardEvent) => {
      if (e.key === "Tab") { setOpen(false); return; }
      if (e.key !== "Escape") return;
      // (only this list closes, not the page or a dialog under it)
      e.preventDefault();
      e.stopPropagation();
      setOpen(false);
      button.current?.focus();
    };
    const gone = () => setOpen(false);
    document.addEventListener("mousedown", away);
    window.addEventListener("keydown", key, true);
    window.addEventListener("resize", gone);
    return () => {
      document.removeEventListener("mousedown", away);
      window.removeEventListener("keydown", key, true);
      window.removeEventListener("resize", gone);
    };
  }, [open]);
  const move = (e: ReactKeyboardEvent<HTMLDivElement>) => {
    const all = [...(list.current?.querySelectorAll<HTMLElement>(".k-menu-item:not(:disabled)") ?? [])];
    const on = all.indexOf(document.activeElement as HTMLElement);
    const to = e.key === "ArrowDown" ? (on + 1) % all.length : e.key === "ArrowUp" ? (on <= 0 ? all.length - 1 : on - 1) : e.key === "Home" ? 0 : e.key === "End" ? all.length - 1 : -1;
    if (to < 0 || !all.length) return;
    e.preventDefault();
    all[to].focus();
  };
  return (
    <>
      {/* (unseen until it has its place, but not hidden: a hidden list can't take the keyboard) */}
      {trigger({ ref: button, onClick: () => { setPlace({ opacity: 0, top: 0, left: 0 }); setOpen((o) => !o); }, "aria-haspopup": "menu", "aria-expanded": open })}
      {open && createPortal(
        <div ref={list} className="k-popover k-bw-pop" role="menu" aria-label={label} style={place} onKeyDown={move} data-testid={testId}>
          {groups.filter((g) => g.items.length).map((g, i) => (
            <div key={g.title ?? i} role="group" aria-label={g.title} className="k-bw-pop-group">
              {g.title && <div className="k-bw-pop-title" aria-hidden>{g.title}</div>}
              {g.items.map((it) => (
                <button key={it.key} type="button" role={it.checked === undefined ? "menuitem" : "menuitemradio"} aria-checked={it.checked} className="k-menu-item" disabled={it.disabled}
                  data-testid={it.testId} onClick={() => { setOpen(false); button.current?.focus(); it.onSelect(); }}>
                  {it.icon}
                  <span className="k-bw-pop-text"><span>{it.label}</span>{it.hint && <span className="k-hint">{it.hint}</span>}</span>
                  {it.checked && <Check className="k-bw-pop-tick" aria-hidden />}
                </button>
              ))}
            </div>
          ))}
        </div>,
        document.body,
      )}
    </>
  );
}

export interface PickOption<T extends string> { value: T; label: string; icon?: ReactNode }
/** A button that shows the choice and opens the others. */
export function Picker<T extends string>({ label, value, options, onChange, testId, align }: { label: string; value: T; options: PickOption<T>[]; onChange: (v: T) => void; testId?: string; align?: "left" | "right" }) {
  const now = options.find((o) => o.value === value) ?? options[0];
  return (
    <PopMenu label={label} align={align} testId={testId && `${testId}-list`}
      trigger={(p) => (
        <button type="button" className="k-bw-pick" aria-label={`${label}: ${now.label}`} data-testid={testId} {...p}>
          {now.icon}<span>{now.label}</span><ChevronDown className="k-bw-pick-down" aria-hidden />
        </button>
      )}
      groups={[{ items: options.map((o) => ({ key: o.value, icon: o.icon, label: o.label, checked: o.value === value, onSelect: () => onChange(o.value) })) }]} />
  );
}
