# Releasing

A release is the **build kits** for Windows, Linux and macOS: the sources at one commit plus a script that builds
the game on the player's computer from their own disc. `.github/workflows/release.yml` assembles them, checks each
on GitHub's runners and publishes the release; `.github/workflows/check-release.yml` then checks what was
published.

The pipeline is shared with the other ports: `release.yml` and `check-release.yml` call the reusable workflows in
`port-common/` (thypirate/psx-port-common, `.github/workflows/kit-release.yml` and `kit-check-release.yml`, pinned
to the commit the `port-common/` submodule pins), and the `scripts/` named here run `port-common/kit/`. This port
keeps only its values, in `packaging/port.env` (`port-common/kit/README.md` lists the keys), and its own
`packaging/kit/BUILD_FROM_DISC.txt` and `cmake_options.txt`. A change to the pipeline itself goes to
psx-port-common first, then a `port-common` bump here.

No prebuilt game is ever published. The Windows zip `scripts/release_zip.sh` makes on the machine with the disc and
BIOS (`disc/`, `bios/`, a configured `build-win-pgxp`, see `CLAUDE.md`, "Windows build") holds the game's code,
translated to C and compiled, so it is for playtesting on that machine only. Releases up to v0.4.10 also carried
that zip.

## Versions

The `VERSION` file at the repository root (one line, `X.Y.Z`, a [Semantic Version](https://semver.org)) is the only
version source. CMake hands it to the build (the runtime's `PSX_GAME_VERSION`); the playtest zip's `VERSION.txt` adds
the commit (first line `X.Y.Z+<commit>`). `scripts/release_zip.sh`, `scripts/test_build.sh` (the file at the commit
it builds), `scripts/build_setup_host.sh`, the kit scripts and `release.yml` read it too. Between releases it holds
the last released version: nothing counts commits, and no tag or script works the version out.

A release sets it in one commit, `chore: release X.Y.Z`, that changes `VERSION` to `X.Y.Z` and renames the CHANGELOG's
`## [Unreleased]` to `## [X.Y.Z] - YYYY-MM-DD` (with a new, empty `## [Unreleased]` above it). Pick X.Y.Z from what
changed since the last release:

| Changes since the last release | Bump | Example |
|---|---|---|
| fixes only (`fix: ...`) | patch | 0.2.0 → 0.2.1 |
| a new feature (`feat: ...`) | minor, patch back to 0 | 0.2.1 → 0.3.0 |
| a breaking change (`feat!: ...`, `BREAKING CHANGE:`) | major (minor while still 0.x) | 0.3.0 → 0.4.0, 1.2.3 → 2.0.0 |

Then run the release workflow (below). Without a version it uses `VERSION`, and it refuses to publish when the tag
`vX.Y.Z` exists already: the bump was forgotten, and publishing would replace the last release's kits.

## Test build after every push

Each push to `main` builds a playtest zip of it on the machine with the disc and BIOS. Enable it once per clone.
First run `git config --global core.hooksPath`.

If it prints nothing, Git has no global hook folder:

```bash
git config core.hooksPath .githooks
```

If it prints a folder, do not run that command: it switches the global hooks off for this clone, including any secret
check before a push. The global pre-push hook must call `.githooks/pre-push` itself. The maintainer's hook does so with:

```bash
git config secretcheck.chain .githooks
```

`.githooks/pre-push` then starts `scripts/test_build.sh` in the background, hidden and at below-normal priority, so
the push is not held up. The builder:

1. waits until the pushed commit is on `origin/main` (up to 15 minutes), and builds the newest `main` then, so
   several quick pushes share one build;
2. stops if a submodule commit `main` pins is not on GitHub (push the framework fork first): the kits are made from
   GitHub's copies, and the test build must match them;
3. checks the commit out cleanly in the worktree `build-testbuild-tree/` (gitignored, kept so later builds are
   incremental), with the submodules taken from this clone's checkouts and the disc and BIOS hard-linked in.
   Uncommitted work in your checkout never reaches a test build;
4. builds the recompiler, runs `generate` from the disc (and the BIOS, which its overlay pass reads through
   `PSXRECOMP_BIOS_ROM`) when anything `generate` may read changed, then `rebuild` (the same flags as
   `build-win-pgxp`) with the version;
5. starts the new build once, muted, until its debug server answers: a fresh build compiles the retail BIOS backend
   on its first start (cached afterwards), which takes longer than the smoke test waits;
6. runs `scripts/release_zip.sh --test-build`: smoke test (muted), package, audit, checksum. The zip is
   `build-testbuild-tree/dist/SyphonFilter3-vX.Y.Z-<commit>-windows-x64.zip`. Nothing is uploaded.

Progress and errors go to `dist/test-build.log` (the previous run's is `dist/test-build.log.1`). The first run
takes about 15 minutes (generate, a full compile with ccache, the BIOS backend); later ones only rebuild what
changed. Skip one push with `SF3_NO_TEST_BUILD=1 git push`; run it by hand with `scripts/test_build.sh`.

## 1. Prepare

- Commit everything the release should contain. `scripts/release_zip.sh` refuses uncommitted changes to tracked
  files, and untracked files in `src/`, `mods/`, `packaging/` and `shaders/`.
- Push the framework fork first if `psxrecomp/` points at a new commit
  (`git -C psxrecomp push fork main`), and the launcher fork if `recomp-ui/` moved; then push
  `main`. The kits are made from what is on GitHub.
- Set the version: commit `chore: release X.Y.Z`, with `VERSION` changed to `X.Y.Z` and the CHANGELOG's
  `## [Unreleased]` renamed to `## [X.Y.Z] - YYYY-MM-DD` (see "Versions"). That section's text becomes the release
  notes.

## 2. Playtest

```bash
scripts/release_zip.sh            # dist/SyphonFilter3-vX.Y.Z-windows-x64.zip + .sha256, for this machine only
```

It builds, runs the boot smoke test (`--no-smoke` skips it), packages with `scripts/package_windows.sh`, and
refuses a zip that holds a disc image, memory card, save state, generated source or any BIOS other than the
bundled OpenBIOS. `package_windows.sh` also refuses an exe that links a recompiled retail BIOS: the framework links
one (e.g. `SCPH1001_psx_bios_backend`) whenever its generated C sits in `psxrecomp/generated/`, as it does in a tree
used for BIOS work, and v0.4.8 shipped that way. Move those files aside or build from a clean worktree; players'
own BIOS is recompiled on their machine at first start. It then runs `port-common/tools/audit_exe.py`: every 32-byte run of
the exe is compared with the disc's data sectors and the retail BIOS dumps in `bios/`, and any shared run (a raw
EXE or overlay image, a table copied verbatim) stops the packaging with its exe offset and disc file. Runs any
binary may share (fill, counting tables, digit strings) are ignored. It takes about a minute and needs numpy
(`build-win-tools/venv`, or the main checkout's from a worktree); the disc image is `disc/Syphon Filter 3 (USA).bin`
unless `SF3_DISC_BIN` names another. Play the zip before publishing. `--allow-dirty` builds a zip from uncommitted
work. `--publish` is refused: the zip is never uploaded.

The kits compile the same sources on the player's machine, but the zip does not test the kit itself: the
test build sets `PSXRECOMP_BIOS_ROM` and builds from this checkout, and the release workflow checks each kit only
with a stand-in disc. v0.9.0's Windows kit failed on a player's machine without a BIOS (the overlay pass needs the
retail BIOS when `aot/overlays.json` sets `bios_resident`), and nothing before publishing caught it. So test the
kit too:

```bash
scripts/build_setup_host.sh --out dist/setup-host --version X.Y.Z    # the launcher, from tracked files only
# Prebuilt emitters + framework compiler cache, built from a kit of this commit (needs a commit, like the kit):
scripts/package_source_kit.sh --platform windows-x64 --version X.Y.Z --out-dir dist/prekit --no-setup-host
mkdir -p dist/prekit-x && unzip -q dist/prekit/SyphonFilter3-vX.Y.Z-windows-x64-build-kit.zip -d dist/prekit-x
scripts/build_kit_cache.sh --kit dist/prekit-x/SyphonFilter3-X.Y.Z --out dist/kit-cache
scripts/package_source_kit.sh --platform windows-x64 --version X.Y.Z --setup-host dist/setup-host \
  --kit-cache dist/kit-cache
# dist/SyphonFilter3-vX.Y.Z-windows-x64-build-kit.zip
```

`--allow-dirty` on both `package_source_kit.sh` calls packs the working copy instead of `HEAD` (through a temporary
index; nothing is committed), for testing the tooling itself. The submodule pins come from that working copy too, so
an uncommitted pin bump (`psxrecomp/` checked out at the new commit, nothing staged) is packed and named in
`KIT_MANIFEST.txt`; each submodule is still archived at a commit, without its own uncommitted edits. Never publish
such a kit.

The Windows kit also ships `build-recompiler/` (the recompiler, prebuilt) and `kit-cache/ccache/` (the runtime,
launcher, shared cores, third-party libraries and OpenBIOS, already compiled with the kit's flags), so a player's
first build compiles little more than the game C. `build_kit_cache.sh` makes them from a kit made without them
(ccache keys on source bytes, and a kit's files are not the working copy's), with stub game and SCPH-1001 files that
hold no code and are never compiled, and rebuilds the objects from a second folder to prove they all hit.
`package_source_kit.sh --kit-cache` refuses them unless they match the version, the commit and the staged
framework sources. If the kit's sources ever drift from them, the player's build just compiles as before.

The Windows kit's `SyphonFilter3.exe` is the framework's setup host: the runtime with no game C and only the
OpenBIOS backend (`-DSF3_SETUP_HOST=ON`, `codegen_setup.c`). On first start its wizard asks for the disc (BIOS
optional), runs generate and rebuild with the kit's flavor, and afterwards starts
`build-release/SyphonFilter3_Recompiled.exe`. It holds none
of the game's code. `build_setup_host.sh` builds it from a copy of the tracked files, so `generated/` and any
local retail BIOS C cannot reach it, and fails unless the configure log shows the setup-host path with OpenBIOS
only; `package_source_kit.sh` checks its `SETUP_HOST_BUILD.txt` again. The kit's flavor is
`packaging/kit/cmake_options.txt`, which the wizard (`codegen_setup.c`'s `rebuild_cmake_options_file`), both player
scripts, the kit cache and CI pass to `rebuild --cmake-options-file`. `scripts/check_kit_options.py` checks that every
path still gets the same options; run it after touching any of them.

Unzip it into a fresh folder outside the repo, with no `PSXRECOMP_*` variables set, and build from the disc the
way a player does: `SyphonFilter3.exe` (pick the CUE in its wizard), then `Build_From_Disc.cmd` with only the CUE,
then again with the CUE and the BIOS. Each must build and reach gameplay. The owner tests the kit and OKs it
before anything is published.

## 3. Publish

```bash
gh workflow run release.yml --ref main -f version=X.Y.Z -f publish=true -f prerelease=false
gh run watch                      # follow it
```

Run it on the ref the playtested commit is on (`main`, or a release branch) once it is pushed: the kits hold that
ref's sources and the release is created at the commit the workflow ran on. The version defaults to the `VERSION`
file's. The workflow builds a Windows, Linux and macOS kit, checks each on Linux x64, Windows x64 and macOS arm64
(the universal macOS kit is not run on Intel), then creates the release `vX.Y.Z` with the kits, their `.sha256` files
and the CHANGELOG section as notes, plus a table of the downloads. A full release is marked "Latest"; `-f
prerelease=true` makes a pre-release instead. Running it again for an existing release with `-f version=X.Y.Z`
replaces the kits and keeps the notes. Without `-f publish=true` it only builds and checks the kits (Actions
artifacts).

If the macOS check never starts ("The job was not acquired by Runner of type hosted even after multiple attempts",
GitHub's macOS arm64 runners are often busy), nothing is published. Run it again later, or add
`-f skip_macos_verify=true`: the macOS kit is then built and published without its Mac test build, and the release
notes say so. The Windows and Linux kits are still checked.

Then run `check-release.yml` by hand: it does not start by itself, because a release that `release.yml` creates
with the workflow's own token triggers no other workflow.

```bash
gh workflow run check-release.yml --ref main -f tag=vX.Y.Z
gh run watch
```

It passes only when the release holds nothing but build kits (any other asset, such as a Windows zip, fails it),
each matching its `.sha256`, none holding a built game, disc, BIOS, save or generated content, and each holding
what RecompLauncher starts: `recomplauncher.json`, and `play.sh` plus `build_from_disc.sh` in the Linux and macOS
kits (the launcher runs the programs its profile names from the top of the download). The checks are
`scripts/check_release_assets.sh DIR` (a folder holding the kits and their `.sha256` files); `release.yml` runs it on
the kits it makes, and it runs offline on local kits too. If it fails, delete
the bad asset (`gh release delete-asset vX.Y.Z FILE`). A version tag without a release (such as `v0.1.0`, which
only marks where the versions start) has nothing to check.

## Releasing fixes without what came after them (release branch)

When `main` has moved past the commits a release should hold (for example fixes are ready but a newer `feat:` is
not), release from a branch instead. v0.4.10 was made this way: the countdown clock fix plus three camera and wall
fixes, without the two movie upscale features already on `main`.

1. Branch from the last commit to ship: `git worktree add -b release/X.Y.Z build-release-tree <commit>` (add
   `/build-release-tree/` to `.git/info/exclude`; it is not in `.gitignore`). Work in the worktree **on the branch**,
   not on a detached HEAD, or the commits never reach the branch.
2. Cherry-pick the fixes from `main` (or squash them into one `fix:` commit listing the `main` commits; the
   version comes from `VERSION` alone, so the number of commits does not matter).
3. Set the version on the branch: a `chore: release X.Y.Z` commit with `VERSION` = `X.Y.Z` and the `## [X.Y.Z] -
   YYYY-MM-DD` CHANGELOG section (see "Versions"), and push the branch (`SF3_NO_TEST_BUILD=1`; the hook only builds
   `main`).
4. Playtest it like a test build, in the worktree: a copy of `scripts/test_build.sh` with `WT` set to
   `build-release-tree` and `SHA` to the branch, or `scripts/release_zip.sh --root build-release-tree --build-dir <build dir>` once
   the worktree has `generated/` and a configured build.
5. Publish from the branch: `gh workflow run release.yml --ref release/X.Y.Z -f version=X.Y.Z -f publish=true
   -f prerelease=false`.
6. Bring the release into `main` as a `chore:` commit: `VERSION` = `X.Y.Z`, and the `[X.Y.Z]` CHANGELOG section
   in place of the `[Unreleased]` entries it covers (entries for what did not ship stay under `[Unreleased]`).
   Do not merge the branch.
7. Once the release workflow has passed, delete the branch (`git push origin --delete release/X.Y.Z`,
   `git branch -D release/X.Y.Z`) and the worktree (`git worktree remove build-release-tree`). The tag keeps the
   commits.
