// Lightweight hook slot so TaskProgress / TaskTray can display live install progress (step, amount, speed, stall)
// in direct builds without importing src/modInstall/site/* into shared UI code or Nexus Mods builds.
import type { Task } from "../api/commands";

export interface TaskDetail {
  /** Plain-word status line (step, amount, speed/ETA, or stall message). */
  message: string;
  /** Determinate percentage (0..100), or null when work is indeterminate (never stuck at 100% while still running). */
  percent: number | null;
}

export type TaskDetailHook = (task: Task | undefined) => TaskDetail | null;

let activeHook: TaskDetailHook = () => null;

/** Called once at module load by src/modInstall/Host.tsx in direct builds. */
export function registerTaskDetail(fn: TaskDetailHook): void {
  activeHook = fn;
}

/** Always calls the same registered hook so React hook order stays constant across renders. */
export function useTaskDetail(task: Task | undefined): TaskDetail | null {
  return activeHook(task);
}
