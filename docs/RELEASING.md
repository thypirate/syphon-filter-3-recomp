# Releasing

A release is the **Windows zip**, built on the Windows machine that has the disc and BIOS (`disc/`, `bios/`) and a
configured PGXP build (`build-win-pgxp`, see `CLAUDE.md`, "Windows build"). CI can't build it: it never has the
disc, and code generated from the disc is never committed. GitHub Actions checks what you publish.

## Versions

Every commit has a [Semantic Version](https://semver.org), worked out from the commit subjects by
`scripts/version.sh` (`scripts/version.sh [REV]`, `--full` adds the commit: `0.2.1+abc1234`). It starts at the
newest `vX.Y.Z` tag (`v0.1.0` marks where the scheme began) and walks the commits after it, oldest first:

| Subject | Bump | Example |
|---|---|---|
| `fix: ...` | patch | 0.2.0 → 0.2.1 |
| `feat: ...` | minor, patch back to 0 | 0.2.1 → 0.3.0 |
| `feat!: ...`, `fix!: ...`, or a `BREAKING CHANGE:` line in the body | major (minor while still 0.x) | 0.3.0 → 0.4.0, 1.2.3 → 2.0.0 |
| `chore: ...` and anything else | none | 0.3.0 → 0.3.0 |

A `Version-Set: X.Y.Z` line in a commit's body sets that commit's version to X.Y.Z, and later commits count on from
it. It keeps `main` in step with a release made on a release branch (see below).

The build carries its version: the runtime's `PSX_GAME_VERSION` and the first line of the zip's `VERSION.txt`
(with the commit). The `VERSION` file is only the fallback base for a checkout with no version tag.

## Test build after every push

Each push to `main` publishes the rolling pre-release **Test build** (tag `test-build`), replacing the previous one.
Enable it once per clone on the machine with the disc and BIOS:

```bash
git config core.hooksPath .githooks
```

`.githooks/pre-push` then starts `scripts/publish_test_build.sh` in the background, hidden and at below-normal
priority, so the push is not held up. The publisher:

1. waits until the pushed commit is on `origin/main` (up to 15 minutes), and builds the newest `main` then, so
   several quick pushes share one build;
2. stops if a submodule commit `main` pins is not on GitHub (push the framework fork first);
3. checks the commit out cleanly in the worktree `build-testbuild-tree/` (gitignored, kept so later builds are
   incremental), with the submodules taken from this clone's checkouts and the disc and BIOS hard-linked in.
   Uncommitted work in your checkout never reaches a test build;
4. builds the recompiler, runs `generate` from the disc (and the BIOS, which its overlay pass reads through
   `PSXRECOMP_BIOS_ROM`) when anything `generate` may read changed, then `rebuild` (the same flags as
   `build-win-pgxp`) with the version;
5. starts the new build once, muted, until its debug server answers: a fresh build compiles the retail BIOS backend
   on its first start (cached afterwards), which takes longer than the smoke test waits;
6. runs `scripts/release_zip.sh --publish --test-build`: smoke test (muted), package, audit, checksum, then uploads
   `SyphonFilter3-vX.Y.Z-<commit>-windows-x64.zip` + `.sha256` as a draft (`test-build-next`), and only once that
   worked deletes the old Test build and its tag and publishes the draft as `test-build` at the commit, with the
   latest commits as notes. `check-release.yml` then checks it.

Progress and errors go to `dist/test-build.log` (the previous run's is `dist/test-build.log.1`). The first run
takes about 15 minutes (generate, a full compile with ccache, the BIOS backend); later ones only rebuild what
changed. Skip one push with
`SF3_NO_TEST_BUILD=1 git push`; run it by hand with `scripts/publish_test_build.sh` (`--no-publish` stops after
the zip).

## 1. Prepare

- Commit everything the release should contain. `scripts/release_zip.sh` refuses uncommitted changes to tracked
  files, and untracked files in `src/`, `mods/`, `packaging/` and `shaders/`.
- Push the framework fork first if `psxrecomp/` points at a new commit
  (`git -C psxrecomp push fork feat/input-schedule`), then push `main`.
- Check the version: `scripts/version.sh` (see "Versions"). Nothing to bump by hand.
- In `CHANGELOG.md`, rename `## [Unreleased]` to `## [X.Y.Z] - YYYY-MM-DD` with that version. Its text becomes the
  release notes.

## 2. Test build

```bash
scripts/release_zip.sh            # dist/SyphonFilter3-vX.Y.Z-windows-x64.zip + .sha256
```

It builds, runs the boot smoke test (`--no-smoke` skips it), packages with `scripts/package_windows.sh`, and
refuses a zip that holds a disc image, memory card, save state, generated source or any BIOS other than the
bundled OpenBIOS. `package_windows.sh` also refuses an exe that links a recompiled retail BIOS: the framework links
one (e.g. `SCPH1001_psx_bios_backend`) whenever its generated C sits in `psxrecomp/generated/`, as it does in a tree
used for BIOS work, and v0.4.8 shipped that way. Move those files aside or build from a clean worktree; players'
own BIOS is recompiled on their machine at first start. Play the zip before publishing. `--allow-dirty` builds a local test zip from uncommitted work
(never publishable).

## 3. Publish

```bash
scripts/release_zip.sh --publish            # pre-release vX.Y.Z
scripts/release_zip.sh --publish --latest   # normal release, shown as "Latest"
```

It needs `gh` logged in and HEAD pushed to `origin/main`. It creates the release and tag `vX.Y.Z` at HEAD with the
zip, its `.sha256` and the CHANGELOG notes. Run again for the same version to replace the assets. The new tag is
then the base `scripts/version.sh` counts from.

Publishing runs `.github/workflows/check-release.yml`: it downloads the zip, checks the `.sha256` and the contents
again. If it fails, delete the bad asset (`gh release delete-asset vX.Y.Z FILE`) and publish again. Run it by hand
from the Actions tab for the Test build (the default) or a release tag; a version tag without a release (such as
`v0.1.0`, which only marks where the versions start) has nothing to check.

## Releasing fixes without what came after them (release branch)

When `main` has moved past the commits a release should hold (for example fixes are ready but a newer `feat:` is
not), release from a branch instead. v0.4.10 was made this way: the countdown clock fix plus three camera and wall
fixes, without the two movie upscale features already on `main`.

1. Branch from the last commit to ship: `git worktree add -b release/X.Y.Z build-release-tree <commit>` (add
   `/build-release-tree/` to `.git/info/exclude`; it is not in `.gitignore`). Work in the worktree **on the branch**,
   not on a detached HEAD, or the commits never reach the branch.
2. Cherry-pick the fixes from `main`. Each `fix:` bumps the patch, so to land on a chosen version squash them into
   one `fix:` commit on the branch (`git reset --soft <base>` then one commit listing the `main` commits); `main`
   keeps them separate.
3. Add the `## [X.Y.Z] - YYYY-MM-DD` CHANGELOG section in a `chore: release X.Y.Z` commit, check
   `scripts/version.sh release/X.Y.Z`, and push the branch (`SF3_NO_TEST_BUILD=1`; the hook only builds `main`).
4. Build it like a test build, in the worktree: `scripts/publish_test_build.sh` with `WT` set to
   `build-release-tree`, `SHA` to the branch, and `release_zip.sh --root "$WT" --build-dir "$BUILD"` without
   `--publish` at the end. `release_zip.sh --publish` refuses a HEAD that is not on `origin/main`, so publish by hand
   once the smoke test passes:

   ```bash
   gh release create vX.Y.Z dist/SyphonFilter3-vX.Y.Z-windows-x64.zip{,.sha256} --target <branch sha> --latest        --title "Syphon Filter 3 Recompiled vX.Y.Z" --notes-file notes.md
   ```

   with `notes.md` = the CHANGELOG section plus the same "Download" paragraph `release_zip.sh` appends.
5. Run the source kit workflow on the branch (below) with the same version.
6. Bring the CHANGELOG section into `main` as a `chore:` commit: replace the `[Unreleased]` entries it covers with
   the `[X.Y.Z]` section. Do not merge the branch. The tag stays off `main`, so `main` would keep counting from the
   previous tag (after v0.4.10 it reached 0.7.0). Put a `Version-Set:` line in that commit's body so `main` follows
   the release: `Version-Set: X.Y.Z` if everything on `main` up to it shipped, otherwise the version it now has as
   counted from the release (one minor more if unreleased `feat:`s remain, one patch more if only `fix:`es). Check
   with `scripts/version.sh`.
7. Once the kit workflow has passed, delete the branch (`git push origin --delete release/X.Y.Z`,
   `git branch -D release/X.Y.Z`) and the worktree (`git worktree remove build-release-tree`). The tag keeps the
   commits.

## Source kits (optional)

`.github/workflows/release.yml` ("Build playable zip kit") builds a Windows, Linux and macOS kit: the sources plus a
script that builds the playable game on the player's computer from their own disc (GitHub never has the disc, so it
cannot build the game itself). It no longer runs on tags. Start it from the Actions tab (Run workflow) or with

```bash
gh workflow run release.yml --ref <branch> -f version=X.Y.Z -f publish=true -f prerelease=false
```

Run it on the ref the release was built from (`main`, or the release branch): the kits hold that ref's sources.
Its version defaults to the commit's (`scripts/version.sh`). Each kit is checked on Linux x64, Windows x64 and
macOS arm64 (the universal macOS kit is not run on Intel). With `publish`, an existing release just gets the kits
added (its notes, zip and "Latest" mark stay); otherwise it creates a published release, marked "Latest" unless
`prerelease` is ticked, so it shows in the repository sidebar.
