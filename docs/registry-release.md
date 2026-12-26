# Releasing the library

A release is a commit on `main` with an immutable tag `v<version>`. Projects take
it from GitHub, pinned to that commit (README, "PlatformIO Dependency"). Nothing
is published to the PlatformIO Registry or the Arduino Library Manager
(Publication switch).

## A release, in order

1. Set the version in `library.json`, `library.properties` and the boot
   banner's `NIVALO_LIBRARY_VERSION` (`src/NivaloConsole.h`), and write its
   section in `CHANGELOG.md`. The release check refuses versions that differ.
2. Merge it. The release commit is its commit on `main`.
3. Scan the whole history: `gitleaks git .` must be clean (`.gitleaks.toml`
   allows only the tests' exact made-up values). Then tag that commit
   `v<version>` outside any workflow and push the tag. Never move or reuse a
   tag.
4. The tag push runs `Registry release` (`.github/workflows/registry-release.yml`)
   in validation mode. It checks that the tag names the version, runs the host
   tests and the Python checks, and builds every example environment. Then it
   stages the package from the tagged commit's Git tree
   (`scripts/prepare_registry_release.py`), packs it
   (`scripts/pack_registry_archive.py`) and builds from that archive in an empty
   PlatformIO folder (`scripts/verify_registry_archives.py`): Hello on the
   Feather, and the archived starter template on every kit, each of which must
   resolve exactly the tagged commit and version as its SDK. The archive is kept
   for seven days.
5. Once it is green, give the commit SHA to the platform: the product snippet's
   and Nivalo Build's SDK pin.

The same check runs by hand: dispatch the workflow with the tag's
`refs/tags/v<version>` and `publish=false`, or locally from a clean checkout of
the tag (`git checkout --detach 'v<version>^{commit}'`; on Windows keep the empty
folder's path short, for example `C:\pio-empty`):

```sh
python tests/validate_registry_release.py
python scripts/prepare_registry_release.py --tag v<version> \
  --release-commit "$(git rev-parse HEAD)" --output .release-stage
python scripts/pack_registry_archive.py .release-stage/device --output dist/device-<version>.tar.gz
python scripts/verify_registry_archives.py dist/device-<version>.tar.gz --fresh-core-dir <empty folder>
```

What the archive holds comes from the commit's tree only, never from the working
directory: `library.json`, `library.properties`, `README.md`, `LICENSE`, `src`,
the examples, the starter template and the scripts it needs. No tests, no build
output, no ignored configuration, no symlinks, no private key. The archived
template names the release commit as its SDK in place of the repository's
`@NIVALO_SDK_COMMIT@`. The archive is byte-reproducible: the same commit packs to
the same SHA-256.

## Publication switch

The repository variable `NIVALO_REGISTRY_PUBLISH_ENABLED` is not set, so nothing
can be published: a dispatch with `publish=true` fails at once, and the publish
job and its step check the variable again. Only the owner sets it to `true`, to
publish, and removes it afterwards.

A publication is then a dispatch against the tag with `publish=true` and the
confirmation `PUBLISH v<version>`, approved in the protected
`registry-publication` environment. It publishes the archive the validation
packed, after checking its SHA-256 and that the tag still names the commit,
with the token `NIVALO_DEVICE_PLATFORMIO_AUTH_TOKEN` as the owner
`NIVALO_DEVICE_PLATFORMIO_OWNER`. The tag passed the history scan of step 3. A
published version is never overwritten; a bad one is deprecated and followed by
a new patch version.

Arduino Library Manager submission is a separate step of the owner's. On a
public repository the release workflow runs Arduino Lint's strict submission
check.
