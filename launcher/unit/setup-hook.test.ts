// The Windows setup's own check for a program that holds the launcher's file (src-tauri/nsis/hooks.nsh) replaces a macro of Tauri's CLI.
import { readFileSync } from "node:fs";
import { expect, test } from "vitest";

const read = (rel: string) => readFileSync(new URL(rel, import.meta.url), "utf8");

test("the setup's check was compared with the macro of the Tauri CLI that builds it", () => {
  const cli = /"@tauri-apps\/cli": \["@tauri-apps\/cli@([\d.]+)"/.exec(read("../bun.lock"))?.[1];
  expect(cli).toBeTruthy();
  const compared = /@tauri-apps\/cli ([\d.]+)'s utils\.nsh/.exec(read("../src-tauri/nsis/hooks.nsh"))?.[1];
  expect(compared, "another Tauri CLI: compare CheckIfAppIsRunning in its utils.nsh with the one in hooks.nsh, then name it there").toBe(cli);
});
