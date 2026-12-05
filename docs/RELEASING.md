# Releasing

A release is the **Windows zip**, built on the Windows machine that has the disc and BIOS (`disc/`, `bios/`) and a
configured PGXP build (`build-win-pgxp`, see `CLAUDE.md`, "Windows build"). CI can't build it: it never has the
disc, and code generated from the disc is never committed. GitHub Actions checks what you publish.

## 1. Prepare

- Commit everything the release should contain. `scripts/release_zip.sh` refuses uncommitted changes to tracked
  files, and untracked files in `src/`, `mods/`, `packaging/` and `shaders/`.
- Push the framework fork first if `psxrecomp/` points at a new commit
  (`git -C psxrecomp push fork feat/input-schedule`), then push `main`.
- Bump `VERSION`.
- In `CHANGELOG.md`, rename `## [Unreleased]` to `## [X.Y.Z] - YYYY-MM-DD`. Its text becomes the release notes.

## 2. Test build

```bash
scripts/release_zip.sh            # dist/SyphonFilter3-vX.Y.Z-windows-x64.zip + .sha256
```

It builds, runs the boot smoke test (`--no-smoke` skips it), packages with `scripts/package_windows.sh`, and
refuses a zip that holds a disc image, memory card, save state, generated source or any BIOS other than the
bundled OpenBIOS. Play the zip before publishing. `--allow-dirty` builds a local test zip from uncommitted work
(never publishable).

## 3. Publish

```bash
scripts/release_zip.sh --publish            # pre-release vX.Y.Z
scripts/release_zip.sh --publish --latest   # normal release, shown as "Latest"
```

It needs `gh` logged in and HEAD pushed to `origin/main`. It creates the release and tag `vX.Y.Z` at HEAD with the
zip, its `.sha256` and the CHANGELOG notes. Run again for the same version to replace the assets.

Publishing runs `.github/workflows/check-release.yml`: it downloads the zip, checks the `.sha256` and the contents
again. If it fails, delete the bad asset (`gh release delete-asset vX.Y.Z FILE`) and publish again.

## Source kits (optional)

`.github/workflows/release.yml` ("Build kits") builds a Windows, Linux and macOS kit: the sources plus a script that
builds the game from the player's own disc. It no longer runs on tags. Start it from the Actions tab (Run workflow)
to attach kits to an existing release.
