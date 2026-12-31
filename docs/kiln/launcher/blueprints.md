# Blueprints in Browse

When Crucible is enabled, the direct launcher offers **Blueprints** beside Mods and Modpacks on desktop and Deck. Search public Kiln Shaper builds by name, description or tag. Choose a card to see the creator, full picture, dimensions, cell and prop counts, and file size. **Open a KS code** accepts a code such as `KS-7H2K-9M3P` or a Crucible blueprint link. A code also opens an unlisted build.

**Save .kschem** opens a save dialog. Kiln downloads the original through Crucible's counted file route, checks its SHA-256 and Shaper v1 contents against the preview, then writes the chosen file. The dialog suggests the build's name. This leaves the active profile, game files and Library alone. Use the link on the detail screen to view or report the build on Crucible.

## Share a build

1. Choose **Share a blueprint** and select a Kiln Shaper v1 `.kschem` file of at most 8 MiB. Kiln reads the metadata and preview locally. The file can contain up to 4,194,304 cells and 4,096 props.
2. Keep the embedded picture or choose a PNG. Each picture must be non-interlaced 8-bit RGB or RGBA, up to 1024 × 1024 pixels and 512 KiB. Set the listing name, optional description and up to eight tags. These edits leave the original file intact. Anyone who downloads it can read any author or world information inside it.
3. Choose **Link only** or **Public** and confirm. A public listing requires a Kiln Discord member with an account at least three days old and no block role. Signed-in users who do not meet this gate can still share unlisted unless banned. Signing in from the form preserves the draft. Kiln checks the file and account again before posting.
4. Copy the code or link. Anyone with it can download an unlisted build. An unlisted link expires after one year without edits or downloads. For anonymous shares, keep both the code and the launcher's data on this device. Open the code here and confirm **Delete** to remove that share. A share made while signed in shows **Delete** on every computer where you are signed in with that account.

## Integration

The direct build registers the [Blueprint commands](contracts.md#9-tauri-commands) alongside its catalog commands. The gallery has separate query and scroll state. Crucible serves 24 entries per page, up to 50 pages. It may cache public results for a minute. Reads use the unauthenticated view so hidden or removed builds stay unavailable. The native client constructs the API paths, uses the existing Community session for account operations and keeps anonymous owner keys in private local storage.

The native fixtures in `crates/kiln-manage/src/crucible/blueprints/tests.rs` exercise the wire format, validation and saving. The browser fixtures in `launcher/tests/site-browse-blueprints.spec.ts` cover discovery, sharing, sign-in, moderation and navigation on desktop and Deck.
