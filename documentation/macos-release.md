# Apple Silicon release handoff

**Merging this code leaves Mac publishing off.** For a safe test, run
[Mac checks](../.github/workflows/macos.yml). It has read-only repository
access and publishes no application, artifact, tag, release or feed.
Do not use **Release** as a dry run. Its existing Windows job publishes
to the shared server and the Linux job uploads to the release.

## Building on a maintainer's Mac

Follow the [local build instructions](macos.md#build). On Apple Silicon with
the macOS 26 SDK or newer, `tools/build/macos/build.sh` automatically packages
both renderers. No hosted runner is needed. To require Metal 4 in every release
from this checkout, run `RINKSIDE_METAL4=1 tools/build/macos/build.sh`.
The last line gives the path of the complete launcher to distribute. A
standalone game bundle lacks the launcher and its renderer selection.

The [packaging options](macos.md#local-packaging) also apply when assembling
an update with `launcher/package-macos.sh`. Both helpers must match the
launcher version and build number. The signing script signs each helper and
its libraries before signing the launcher. The feed follows the launcher's
macOS 15 minimum. Only the optional helper requires macOS 26.

## How the jobs fit together

- **Mac checks** runs on pushes to `master`, `staging` and `macos-apple-silicon`
  and on manual dispatch. Pull requests do not schedule a hosted Mac. Keep
  this workflow out of required PR checks. The runner uses the same
  `macos-26` image as the release. It type-checks the Swift helper, builds
  the native Rust programs, runs the
  launcher, core and ISO builder test suites and checks signed packaging
  with a stand-in game. It also tests the attachment script against a fake
  GitHub CLI. No private build inputs or Apple account are involved.
  If a job ends with “not acquired by Runner” and no steps, GitHub did
  not allocate a machine. Retry with manual dispatch. Increasing the
  build timeout or caching compilation cannot affect that queue.
  The signed game's `nhllegacy` executable uses the audio input entitlement
  for opt-in voice chat. Both bundles declare microphone usage.
  The offline rehearsal checks both minimums with stand-ins. With a real
  game path it tests the Native Metal package alone.
- [Release Mac](../.github/workflows/release-macos.yml) runs only in
  `rinkside15/Rinkside`, on a version tag whose GitHub release already exists.
  It does not depend on the Windows job, so it also serves releases cut by hand.
  Publishing a release by hand (`gh release create`) starts it. A release made by
  the **Release** workflow does not, because GitHub ignores events from the
  Actions token. Start it on the tag then, and for a retry:
  `gh workflow run release-macos.yml --ref v0.33.15 -f version=0.33.15`.
  The tag must contain the Mac code. It uses a
  [GitHub-hosted arm64 runner](https://docs.github.com/en/actions/reference/runners/github-hosted-runners)
  with Xcode, so nobody needs a Mac to build.
- The job stamps the tag version, for example `0.33.14`, into the game ticket
  check, payload manifest and both app bundles before compilation. Sparkle
  compares the numeric bundle build (`Release Mac` run number × 1000 + attempt).
  Preserve that sequence when replacing the workflow. Only release newer
  gameplay versions with fresh tags. Do not republish old versions.
- Two things carry over between runs, through GitHub's cache: the game's code as C++
  (about ten minutes on one core to make; `generated/default`) and the compiled objects
  (ccache). Only runs on master save them, so a trial there makes the next release's build
  fast. The first is reused only with the same private inputs, manifests and SDK patches.
  Both are stored encrypted with `MAC_INPUTS_URL`, because any pull request can read a public
  repository's caches and they are made from the game. GitHub drops a cache unused for 7 days; the build is then only slower.
  Measured on an 8-job Mac, game and SDK: 973 s without them, 36 s with both, the same program
  as with the compiled objects alone.
- Mac updates use a single ZIP containing the launcher, native installer
  and Metal game. No changes to the community service, match servers, other
  platforms' update channels, roster sync or picture packs are needed.

## Prepare a private build

1. In upstream Actions settings, protect master and release tags and create
   the `mac-release` environment. Limit deployments to those refs and
   trusted maintainers. Review workflow and build-script changes before
   allowing access to private inputs or signing keys. Use only approved
   inputs on a hosted runner. No fork or pull request needs these secrets.
2. Set environment secret `MAC_INPUTS_URL` to a private HTTPS download
   and variable `MAC_INPUTS_SHA256` to its lowercase SHA-256. The URL must
   remain valid until the Mac job starts. The ZIP root contains only the
   following regular files, with symlinks dereferenced.

   ```text
   default.xex
   metal/converter/include/*.h
   metal/converter/lib/libmetalirconverter.dylib
   metal/dxc/dxc/Support/WinAdapter.h
   metal/lib/libdxilconv.dylib
   ```

   Include the converter's companion headers. See the [build prerequisites](macos.md#build).
   The build checks the supported executable hash separately. Never commit
   the ZIP, ISO, generated code, player files or signing material. The ISO
   installer stays in the launcher.
3. Set **repository variable** `MAC_BUILD_ENABLED=true`. Leave
   `MAC_PUBLISH_ENABLED` unset. At the next release (or a manual run on its tag)
   the Mac job builds the game and tools, rehearses on a disposable copy
   and discards it. This mode affects only the Mac job. To try it without a
   release, start it on master, which never publishes, whatever the variables say:
   `gh workflow run release-macos.yml --ref master -f version=0.33.16`. For local checks
   use the [offline instructions](macos.md#fork-checks).

## Prepare distribution separately

Local builds are for local use only. Keep publishing off until maintainers
approve distribution of all bundled components, including the recompiled
game and converter libraries. If any component cannot ship, change the
packaging and retest before enabling distribution.

Releases use a free ad-hoc signature, so no Apple Developer account is needed.
macOS blocks the first launch of a downloaded copy: the player opens System
Settings > Privacy & Security and chooses **Open Anyway**, once. The hardened
runtime stays off for this signature, because its library validation would stop
the launcher and game loading their own libraries.

In the protected environment, provision the launcher's update key. It is not
an Apple credential and costs nothing.

| Name | Type | Value |
|---|---|---|
| `MAC_UPDATE_PUBLIC_KEY` | Variable | Base64 Ed25519 public key generated for the Mac app |
| `MAC_UPDATE_PRIVATE_KEY` | Secret | Matching base64 32-byte signing seed |

Optionally, an Apple Developer account removes the Open Anyway step. Set the
repository variable `MAC_NOTARIZE=true` and add these secrets.

| Name | Value |
|---|---|
| `MAC_CERT_P12` | Base64 of a password-protected Developer ID Application certificate and private key |
| `MAC_CERT_PASSWORD` | Password for that P12 |
| `MAC_NOTARY_P8` | Base64 of the App Store Connect team API key file |
| `MAC_NOTARY_KEY_ID`, `MAC_NOTARY_ISSUER` | Corresponding key and issuer IDs |

Use [Sparkle's signing tools](https://sparkle-project.org/documentation/)
or any Ed25519 tool to create the persistent key pair on a trusted computer. Keep a backed-up copy
outside Actions. Never use a rehearsal key. The framework download is
versioned and checksum-pinned in `tools/release/macos/sparkle.sh`.

Before enabling publication, verify on a real Mac the first launch of a downloaded
copy (Open Anyway, then starting the game from the launcher), a real upgrade between two builds in an isolated environment,
the install path, saved games and online play with a matching Windows
client. The rehearsal verifies signatures and the restored bundle. It
does not contact Apple, perform a live swap or exercise gameplay.

Only when ready, set repository variable `MAC_PUBLISH_ENABLED=true` as well.
The release job signs nested executables first (and notarizes and staples the
launcher when `MAC_NOTARIZE` is set), validates the signing key and signs the archive and XML. The
attachment step checks that the latest stable GitHub release matches
the tag and commit, then uploads the ZIP before the feed. It never creates
a release or overwrites an asset. No personal access token is needed.
If interrupted after uploading the ZIP, review the partial release before
retrying. A retry will refuse to overwrite the existing file.

## Player behavior

Existing local builds have no update key. Players install the first official
**RinkSide Launcher.app** in Applications once and allow it with **Open Anyway**. From there, the
launcher uses its automatic update setting and manual check button.
[Sparkle](https://sparkle-project.org/documentation/customization/) verifies
the signed feed, bundle ID and archive. The launcher asks Sparkle to defer
relaunch during a game, installation or game-file job. macOS or Sparkle
may ask for confirmation. The disc installation and saves remain separate.

The feed is `https://github.com/rinkside15/Rinkside/releases/latest/download/rinkside-macos.xml`.
It is unavailable between the Windows release and the Mac upload, and
whenever the latest stable release has no Mac assets. Retry after the
Mac job finishes. A Windows-only server deployment or branch push does
not create a Mac update. To halt future uploads, turn off
`MAC_PUBLISH_ENABLED`. This leaves previously published downloads intact.
