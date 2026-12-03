# Releasing

A release has two parts:

1. **Build kits** (automatic): pushing a `v*` tag runs `.github/workflows/release.yml`, which publishes a
   Windows, Linux and macOS kit. Each kit holds the sources at that tag plus a script that builds the game
   from the player's own disc (`packaging/kit/BUILD_FROM_DISC.txt`).
2. **Compiled builds** (manual): playable builds made on your machine with your disc, uploaded to the same
   GitHub release. CI can't make these: it has no disc, and code generated from the disc is never committed.

Every tag is published as a **pre-release** while the port is experimental. To let plain `vX.Y.Z` tags
become normal ("Latest") releases later, set the repository variable `SF3_STABLE_RELEASES` to `true`
(Settings → Secrets and variables → Actions → Variables). Tags with a dash (`v0.2.0-rc.1`) stay pre-releases.

## 1. Prepare

- Commit everything the release should contain. Kits are built from committed files only.
- Push the framework fork first if `psxrecomp/` points at a new commit
  (`git -C psxrecomp push fork feat/input-schedule`). CI cannot check out an unpushed submodule commit.
- Bump `VERSION`.
- In `CHANGELOG.md`, rename `## [Unreleased]` to `## [X.Y.Z] - YYYY-MM-DD`. Its text becomes the release
  notes; without it the workflow falls back to GitHub's generated notes.

## 2. Tag

```bash
git tag vX.Y.Z
git push origin main vX.Y.Z
```

Watch the run with `gh run watch`. It builds the three kits, unpacks and test-builds each one on its own
OS without a disc, and creates the pre-release with the kits and their `.sha256` files attached.

## 3. Compiled builds

Build these from the same commit as the tag, with the disc and BIOS in place (`disc/`, `bios/`).

| Platform | Command | Output |
|---|---|---|
| Windows (cross-built on macOS) | MinGW build into `build-windows` (see `CLAUDE.md`, "Windows x64 cross-build"), then `scripts/package_windows.sh` | `SyphonFilter3-Windows-x64.zip` |
| Windows / Linux (on a Windows or Linux host) | `scripts/package_release.sh --channel public --platform windows\|linux\|all` | `dist/SyphonFilter3…-windows-x64.zip`, `dist/…-linux-x86_64.AppImage` |
| macOS | build the release flavor, then `psxrecomp/tools/package_release_macos.sh` (see its header for arguments); or unpack the macOS kit and run `./build_from_disc.sh --app` | `…-macos-<arch>.zip` |

Rename each file to `SyphonFilter3-vX.Y.Z-<platform>.<ext>`, write a checksum
(`shasum -a 256 FILE > FILE.sha256`) and upload:

```bash
gh release upload vX.Y.Z SyphonFilter3-vX.Y.Z-windows-x64.zip SyphonFilter3-vX.Y.Z-windows-x64.zip.sha256
```

Before uploading, list the archive (`unzip -l FILE`) and check it holds no disc files and no BIOS other than
the bundled `bios/openbios.bin` (with `OpenBIOS.LICENSE`). `scripts/package_windows.sh` copies the build's
staged `bios/` folder as is, so check it rather than assuming.

## 4. Announce

Edit the release text if needed (`gh release edit vX.Y.Z --notes-file …`), and say which builds were
playtested.
