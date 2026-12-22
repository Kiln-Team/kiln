// The windows a kiln:// link opens (src/shell/ModLinkHost.tsx) over the running page: the browser mock has no links.
// Used by ../link-windows-deck.spec.ts through the dev server, so they share the page's modules.
import { useState } from "react";
import { createRoot } from "react-dom/client";
import { MemoryRouter } from "react-router-dom";
import type { ModLinkFetched } from "../../src/api/commands";
import { Frame } from "../../src/modInstall/Frame";
import { ModLinkBody, UnknownLink } from "../../src/shell/ModLinkHost";
import { Button } from "../../src/ui";

const address = "https://github.com/moth/night-owl/releases/latest/download/night-owl.kiln";
const fetched: ModLinkFetched = {
  id: "0123456789abcdef", link: `kiln://mod?url=${encodeURIComponent(address)}`, address,
  linkHost: "github.com", fileHost: "release-assets.githubusercontent.com", hops: ["github.com", "release-assets.githubusercontent.com"],
  linkSiteKnown: true, fileSiteKnown: true, unknownHosts: [], size: 2048, sha256: "ab".repeat(32), pinned: false,
  mod: { id: "night-owl", name: "Night Owl", version: "1.2.0", authors: ["Moth"], description: "Lanterns glow at night.",
    code: true, side: "client", apiVersion: "0.2.66", requires: ["lantern-core"], url: null, hiddenCharacters: false },
  library: null,
};

function Review({ close, installed, locked }: { close: () => void; installed: () => void; locked?: boolean }) {
  const [trust, setTrust] = useState(false);
  return (
    <Frame title="Install a mod" onClose={close} locked={locked} backLabel="Cancel" footer={<>
      <Button onClick={close}>Cancel</Button>
      <Button variant="primary" disabled={!trust} data-testid="mod-link-install" onClick={installed}>Install</Button>
    </>}>
      <ModLinkBody fetched={fetched} trust={trust} onTrust={setTrust} />
    </Frame>
  );
}

/** Opens one; what the player did is kept in `window.__linkWindow`. */
export function open(kind: "unknown" | "review" | "locked", deck: boolean) {
  const root = createRoot(document.body.appendChild(document.createElement("div")));
  const done = (what: string) => () => { (window as unknown as { __linkWindow?: string }).__linkWindow = what; root.unmount(); };
  root.render(
    <MemoryRouter initialEntries={[deck ? "/deck" : "/"]}>
      {kind === "unknown" ? <UnknownLink close={done("closed")} />
        : <Review close={done("closed")} installed={done("installed")} locked={kind === "locked"} />}
    </MemoryRouter>,
  );
}
