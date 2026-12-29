// kiln.nexus's screens and words are in a direct build alone. The Nexus Mods build (vite.config.ts, KILN_NEXUS_BUILD=1)
// already takes stand-ins for all of src/modInstall, the only door to them; this holds it to that: a Nexus build with
// one of their modules fails. `bun scripts/catalog-off-check.ts <dist>` looks through what was built.
import type { Plugin } from "vite";

/** The site's own modules, as paths with forward slashes. A new part of the site adds its folder here. */
export const SITE_MODULES = [/\/src\/modInstall\/site\//];

export function catalogOff(): Plugin {
  return {
    name: "kiln-catalog-off",
    generateBundle() {
      const left = [...this.getModuleIds()].filter((id) => SITE_MODULES.some((r) => r.test(id.replaceAll("\\", "/"))));
      if (left.length) this.error(`the Nexus Mods build holds kiln.nexus modules: ${left.join(", ")}`);
    },
  };
}
