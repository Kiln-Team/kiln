// api/channel.ts: the channels' names (stable is the Release since 1.0.4, the dev line is "Dev builds") and the select's
// choices, with the stored values a 0.2.0-dev.28 launcher keeps reading.
import { describe, expect, test } from "bun:test";
import { RELEASE_CHANNEL, STABLE_RELEASED, channelName, channelOptions, channelWord } from "../src/api/channel";

describe("channel names", () => {
  test("with a stable release: stable is the Release, dev the dev builds, beta the test builds", () => {
    expect(STABLE_RELEASED).toBe(true);
    expect(channelName("stable")).toBe("Release");
    expect(channelName("dev")).toBe("Dev builds");
    expect(channelName("beta")).toBe("Beta (test builds)");
    expect(channelWord("stable")).toBe("Release");
    expect(channelWord("dev")).toBe("Dev");
    expect(channelWord("beta")).toBe("Beta");
    expect(RELEASE_CHANNEL).toBe("stable");
  });
  test("the select lists Release first, then the dev builds and Beta, whatever is chosen", () => {
    for (const current of ["stable", "dev", "beta"] as const) {
      expect(channelOptions(current)).toEqual([
        { value: "stable", label: "Release" }, { value: "dev", label: "Dev builds" }, { value: "beta", label: "Beta (test builds)" },
      ]);
    }
  });
  test("plain words: no jargon in a name", () => {
    for (const ch of ["stable", "dev", "beta"] as const) {
      expect(channelName(ch)).not.toMatch(/pre-?release|channel|nightly/i);
    }
  });
});

import { acceptedRestore, switchWords } from "../src/api/channel";

test("switch instructions say how to install the game runtime and handle dev.28", () => {
  // before the restart the Runtime page has only this build's Kiln (and its tab is hidden by default): say when, not where
  expect(switchWords("to-beta").say.join(" ")).toContain("install it when the launcher offers it after the restart");
  expect(switchWords("to-beta").say.join(" ")).not.toContain("Runtime page");
  expect(switchWords("back", "0.2.0-dev.28").say.join(" ")).toContain("Runtime");
  expect(switchWords("back", "0.2.0-dev.29").say.join(" ")).toContain("next Play");
});

test("reopening Ready renders the backend's accepted restore choice", () => {
  expect(acceptedRestore({ phase: "ready", restoreRequested: true }, false)).toBe(true);
  expect(acceptedRestore({ phase: "ready", restoreRequested: false }, true)).toBe(false);
  expect(acceptedRestore({ phase: "idle", restoreRequested: false }, true)).toBe(true);
});
