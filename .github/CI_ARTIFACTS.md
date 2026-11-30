# What CI uploads

One workflow, `.github/workflows/ci.yml`, checks every push and makes every release.

## Releases

Every push to `master` is a development release, and a tag `v<version>` is a versioned release.
Every job builds as on any check; the Release jobs then package what they built, and
**Publish the release** puts the engine packages into one GitHub Release:

- `afterlight-engine-<version>-<linux|windows|android-arm64-v8a|android-x86_64>.aepackage` - the engine,
  per platform. The Android packages ship the in-process editor library (`ae_editor`) and Android
  runtime library (`libae_android.so`), which Afterlight Hub loads via `dlopen` per `contracts/v2/`;
  `Release / Android` builds and verifies ELF symbol isolation, and `Publish the release` packages
  them with the release's tag.

each with a `.sha256` beside it. Afterlight Hub installers (`AfterlightHubSetup-*`, `.deb`, and signed
`AfterlightHub-*.apk`) are built and released separately from `WestwardStudio/Afterlight_Hub`. The files
travel between jobs as artifacts, which are deleted once the release is published (and kept for
seven days if publishing fails, so the builds are not lost).

Every build is published to the development repository (`DEV_RELEASES_REPOSITORY`) and only from the
official repository itself; a fork builds and tests and publishes nothing, and holds none of the release
secrets. The Hub does not read the development repository - install its engines with the Hub's **Engines
→ Import package...**. Master builds are the prerelease `v<engine version>-beta`, whose files each later
push of that version replaces; a `v<version>` tag is a final build.

The stable repository (named in `Engine/Distribution/engine_feed.json`, read by the Hub) is written only by
the manual **Promote to stable** workflow (`promote-stable.yml`). It copies a tested `v<version>` release
from the development repository unchanged, after it has checked the checksums, that the packages say
channel `stable`, that the commit is on master, verified and passed `All CI Checks`, and that the version
was not released before. It needs the repository variable `STABLE_PROMOTION` set to `on` (off by default),
the typed confirmation, and approval in the `stable-release` environment.

## Measurements - off by default

The repository variable `DIAGNOSTIC_ARTIFACTS` set to `true` uploads the test log of a failed Linux
run. Nothing else changes when it is off; errors and test results remain in the job log.

## Everything else

Checks and builds do not upload anything. Release / Windows still stages the editor with its DLLs and
starts it, so the package a release would ship is proven to run.
