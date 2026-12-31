# Installing mods from Browse

On a kiln.nexus mod page, **Installed** shows the profile and version that have the mod. **Disabled** means the mod is already there and switched off. A copy from GitHub, Nexus Mods or a local file shows its source. **Replace** asks before switching that copy to kiln.nexus. A download in the Library alone still needs installing into the profile.

The main button follows the destination at the top of Browse. If you pick a different profile or server, the page still shows any copy in your current game profile. **Update** installs a newer eligible version. Open **Other versions** to choose a specific release for the selected destination.

## Optional files

A version on kiln.nexus can have optional files beside its main file. The mod's page lists them with their size. **Install** opens the install window for such a mod: tick what you want, and the mod and the ticked files go in together. One **Undo** takes all of it back.

- A file that needs another one of the list ticks that one too. What a file needs from another mod is named under **Also installs**, like the needs of the mod itself.
- A tick in the place of a copy you have from GitHub, Nexus Mods or a file says so. Without the tick Kiln leaves that copy alone.
- To add or remove one later, open the mod's menu in your list and choose **Optional files…** (on Deck: the mod's page). A server's Mods page has the same entry.
- An update keeps your choice. A file that the new version no longer has goes with the update, and the window names it first. A new optional file is never installed by itself.
- Removing an optional file's mod from the list is the same as taking its tick away.
- Files that Kiln can't install are downloads by hand on the mod's page at kiln.nexus.

A shared profile holds a mod from an optional file itself, as it does with any mod a pack can't link to.

## Adding to a pack or server

On desktop, open a mod in Browse or open its local details in Mods. Browse uses the latest offered version. Local details use the installed version when Kiln knows its kiln.nexus version ID.

- **Add to pack** lists editable [Pack Studio](pack-studio.md) packs. The pack stores mods in the profile shown under its name. Check the warning if this is your current profile or another pack uses it too. Create a pack with its own profile first if you want the change to stay separate.
- **Add to server** lists [servers](servers.md) Kiln can manage. A server managed only through a control panel cannot receive a mod this way. If a server is unreachable, check the connection and choose **Try again**.

Select one destination and review the copy already there. Kiln prevents a second add while one is queued or the mod is already present. An eligible update has a separate **Update** action. Confirm the selection and review any compatibility, dependency or replacement prompts. Cancel to leave the destination unchanged.

These actions keep your usual Browse destination and active profile selected. On Deck the mod page shows the profile status and retains the profile picker.
