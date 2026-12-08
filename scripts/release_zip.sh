#!/usr/bin/env bash
# Build the Windows release zip, and optionally publish it as a GitHub release.
#
#   scripts/release_zip.sh [--publish [--latest]] [--test-build] [--allow-dirty] [--no-smoke] [--build-dir DIR]
#                          [--root DIR]
#
# Run on the Windows machine that has the disc and BIOS (disc/, bios/) and a configured PGXP build (CLAUDE.md
# "Windows build"; default build dir build-win-pgxp). The version comes from the commits (scripts/version.sh,
# Semantic Versioning from the feat:/fix:/chore: subjects); the build carries it (PSX_GAME_VERSION, VERSION.txt).
# Steps:
#   1. refuse uncommitted changes to tracked files and untracked files in what gets built or packaged
#      (src/, mods/, packaging/, shaders/): a release holds committed work only (--allow-dirty for a test zip)
#   2. build, then the boot smoke test (scripts/smoke_boot.py; --no-smoke skips it)
#   3. package with scripts/package_windows.sh into dist/SyphonFilter3-vX.Y.Z-windows-x64.zip (it refuses an exe
#      that links a recompiled retail BIOS)
#   4. audit the zip: no disc image, memory card, save state or BIOS other than the bundled OpenBIOS
#   5. write the .sha256
#   6. with --publish: create the release vX.Y.Z at HEAD (a pre-release unless --latest; HEAD must be pushed)
#      with the zip and checksum, notes from the CHANGELOG.md section "## [X.Y.Z]"; an existing release gets new
#      assets
#      with --publish --test-build: replace the rolling pre-release "test-build" with this build instead
#      (zip SyphonFilter3-vX.Y.Z-<sha>-windows-x64.zip, notes from the recent commits). scripts/publish_test_build.sh
#      does this after every push to main.
#
# --root DIR builds and packages another checkout of this repo (the clean worktree publish_test_build.sh uses).
#
# CI cannot make this zip: it never has the disc, and code generated from it is never committed. The zip holds
# the recompiled game code; no disc data or retail BIOS is included (players bring their own).
set -euo pipefail
SELF="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$SELF/.." && pwd)"

PUBLISH=0 ALLOW_DIRTY=0 SMOKE=1 LATEST=0 TEST_BUILD=0 BUILD=build-win-pgxp
while [[ $# -gt 0 ]]; do
    case "$1" in
        --publish) PUBLISH=1 ;;
        --allow-dirty) ALLOW_DIRTY=1 ;;
        --no-smoke) SMOKE=0 ;;
        --latest) LATEST=1 ;;
        --test-build) TEST_BUILD=1 ;;
        --build-dir) BUILD="$2"; shift ;;
        --root) ROOT="$(cd "$2" && pwd)"; shift ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
    shift
done
cd "$ROOT"

# The version counts from the newest vX.Y.Z tag, so have GitHub's tags first (a stale clone would compute an
# older version, and publishing would then name a release that already exists).
if ! git fetch -q --no-tags origin 'refs/tags/v*:refs/tags/v*'; then
    [[ $PUBLISH == 1 ]] && { echo "cannot fetch the version tags from origin; not publishing" >&2; exit 1; }
    echo "warning: could not fetch the version tags; the version may be stale" >&2
fi
HEAD_SHA="$(git rev-parse HEAD)"
SHORT="$(git rev-parse --short=7 HEAD)"
VERSION="$("$SELF/version.sh" "$HEAD_SHA")"
TAG="v$VERSION"
NAME="SyphonFilter3-$TAG-windows-x64"
if [[ $TEST_BUILD == 1 ]]; then
    TAG="test-build"
    NAME="SyphonFilter3-v$VERSION-$SHORT-windows-x64"
fi
ZIP="dist/$NAME.zip"

# 1. Committed work only.
dirty="$(git status --porcelain --untracked-files=all -- . ':(exclude)SyphonFilter3-*' |
    grep -E '^( ?[MADRCU]|[MADRCU] )|^\?\? (src|mods|packaging|shaders)/' || true)"
sub="$(git -C psxrecomp status --porcelain --untracked-files=no)"
if [[ -n "$dirty$sub" ]]; then
    if [[ $PUBLISH == 1 || $ALLOW_DIRTY == 0 ]]; then
        echo "uncommitted changes (commit them, or --allow-dirty for a local test zip):" >&2
        [[ -n "$dirty" ]] && echo "$dirty" >&2
        [[ -n "$sub" ]] && { echo "psxrecomp/:"; echo "$sub"; } >&2
        exit 1
    fi
    echo "warning: packaging uncommitted changes (test zip only)" >&2
fi

# 2. Build and smoke test. The toolchain pack puts its own clang, cmake and python first on PATH.
# RETCOMM_TOOLCHAIN_DIR may name the pack itself (as its env.sh sets it) or the toolchains folder above it.
PACK="$HOME/.local/share/retcomm/toolchains/cmake-clang-v1/latest/env.sh"
for _d in "${RETCOMM_TOOLCHAIN_DIR:-}" "${RETCOMM_TOOLCHAIN_DIR:-}/cmake-clang-v1/latest"; do
    [[ -n "${RETCOMM_TOOLCHAIN_DIR:-}" && -f "$_d/env.sh" ]] && { PACK="$_d/env.sh"; break; }
done
# shellcheck disable=SC1090
[[ -f "$PACK" ]] && source "$PACK"
# The build carries the version (only psx_lobby_client.c sees the define, so this recompiles one file).
cmake -S . -B "$BUILD" -DPSX_GAME_VERSION="$VERSION" >/dev/null
cmake --build "$BUILD"
if [[ $SMOKE == 1 ]]; then
    PY="python"
    [[ -x build-win-tools/venv/Scripts/python.exe ]] && PY="build-win-tools/venv/Scripts/python.exe"
    # No sound from test runs (the SDL dummy audio driver), whatever the smoke script version.
    smoke="$(SDL_AUDIO_DRIVER=dummy SDL_AUDIODRIVER=dummy "$PY" -I scripts/smoke_boot.py --exe "$BUILD/SyphonFilter3_Recompiled.exe" | tail -1)"
    echo "$smoke"
    if [[ $PUBLISH == 1 && "$smoke" != *PASS* ]]; then echo "smoke test failed; not publishing" >&2; exit 1; fi
fi

# 3. Package.
mkdir -p dist
rm -f "$ZIP" "$ZIP.sha256"
SF3_VERSION="$VERSION+$SHORT" scripts/package_windows.sh "$BUILD" "dist/$NAME" "$ZIP"

# 4. Audit.
list="$(unzip -Z1 "$ZIP")"
bad="$(grep -iE '\.(cue|iso|img|chd|ccd|sub|mcd|mcr|pst|psxrpl)$|(^|/)(disc|saves|generated)/|(^|/)SCPH[^/]*$' <<< "$list" || true)"
bad+="$(grep -iE '\.bin$' <<< "$list" | grep -vE '(^|/)bios/openbios\.bin$' || true)"
if [[ -n "$bad" ]]; then
    echo "the zip holds files that must not ship:" >&2; echo "$bad" >&2; exit 1
fi
untracked="$(for f in packaging/windows/*; do git ls-files --error-unmatch "$f" >/dev/null 2>&1 || echo "$f"; done)"
if [[ -n "$untracked" && $ALLOW_DIRTY == 0 ]]; then
    echo "untracked packaging files would ship:" >&2; echo "$untracked" >&2; exit 1
fi

# 5. Checksum.
(cd dist && sha256sum "$NAME.zip" > "$NAME.zip.sha256")
echo "built $ZIP ($(du -h "$ZIP" | cut -f1))"
cat "dist/$NAME.zip.sha256"

# 6. Publish.
[[ $PUBLISH == 1 ]] || exit 0
command -v gh >/dev/null || { echo "gh (GitHub CLI) is needed to publish" >&2; exit 1; }
git fetch -q --no-tags origin main
if [[ -n "$(git rev-list origin/main..HEAD)" ]]; then
    echo "HEAD is not pushed to origin/main; push it first (and the psxrecomp fork before it)" >&2; exit 1
fi
if [[ $TEST_BUILD == 1 ]]; then
    notes="$(mktemp)"
    {
        echo "Automatic test build of \`$SHORT\` (version $VERSION), made after a push to main by"
        echo "\`scripts/publish_test_build.sh\`. It replaces the previous test build. Not a release: it has had no"
        echo "playtest yet. Releases are the \`vX.Y.Z\` entries; the changes are in"
        echo "[CHANGELOG.md](https://github.com/$(gh repo view --json nameWithOwner -q .nameWithOwner)/blob/main/CHANGELOG.md)."
        echo
        echo "## Latest commits"
        echo
        git log --first-parent --no-merges -n 15 --format='%H %s' HEAD | while read -r sha subject; do
            echo "- $subject (\`${sha:0:7}\`, $("$SELF/version.sh" "$sha"))"
        done
        cat <<EON

## Download

\`$NAME.zip\`: Windows 10 or later, 64-bit. It does not include the game: you need your own Syphon Filter 3
(USA, SCUS-94640) disc dumped as BIN + CUE, and preferably an SCPH-1001 BIOS from your own console. See
\`HOW_TO_RUN.txt\` in the zip. Experimental: expect bugs. Non-commercial use only (PolyForm Noncommercial 1.0.0).
EON
    } > "$notes"
    # One rolling pre-release. Upload the new build as a draft first, so a failed upload leaves the old test
    # build in place; then drop the old release and its tag and publish the draft as "test-build" at its commit
    # (that "published" event starts the Check release workflow on the new zip).
    NEXT="$TAG-next"
    if gh release view "$NEXT" >/dev/null 2>&1; then gh release delete "$NEXT" --cleanup-tag --yes; fi
    gh release create "$NEXT" "$ZIP" "$ZIP.sha256" --draft --target "$HEAD_SHA" --prerelease \
        --title "Test build v$VERSION ($SHORT)" --notes-file "$notes"
    rm -f "$notes"
    if gh release view "$TAG" >/dev/null 2>&1; then gh release delete "$TAG" --cleanup-tag --yes; fi
    git tag -d "$TAG" >/dev/null 2>&1 || true
    gh release edit "$NEXT" --tag "$TAG" --target "$HEAD_SHA" --draft=false --prerelease
    echo "published the test build v$VERSION ($SHORT) as release $TAG"
    exit 0
fi
if gh release view "$TAG" >/dev/null 2>&1; then
    tagged="$(git rev-parse -q --verify "$TAG^{commit}" || true)"
    if [[ "$tagged" != "$HEAD_SHA" ]]; then
        echo "release $TAG exists for commit ${tagged:-unknown}, not HEAD $SHORT: refusing to replace its assets" >&2
        exit 1
    fi
    gh release upload "$TAG" "$ZIP" "$ZIP.sha256" --clobber
    echo "replaced the assets of release $TAG"
    exit 0
fi
notes="$(mktemp)"
awk -v v="$VERSION" '
    /^## / { if (found) exit; h = $0; gsub(/[][]/, "", h); split(h, w, /[ \t]+/); x = w[2]; sub(/^v/, "", x)
             if (x == v) { found = 1; next } }
    found { print }' CHANGELOG.md > "$notes"
if ! grep -q '[^[:space:]]' "$notes"; then
    echo "no '## [$VERSION]' section in CHANGELOG.md: rename [Unreleased] to [$VERSION] - date first" >&2; exit 1
fi
cat >> "$notes" <<EOF

## Download

\`$NAME.zip\`: Windows 10 or later, 64-bit. It does not include the game: you need your own Syphon Filter 3
(USA, SCUS-94640) disc dumped as BIN + CUE, and preferably an SCPH-1001 BIOS from your own console. See
\`HOW_TO_RUN.txt\` in the zip. Experimental: expect bugs. Non-commercial use only (PolyForm Noncommercial 1.0.0).
EOF
kind=(--prerelease)
[[ $LATEST == 1 ]] && kind=(--latest)
gh release create "$TAG" "$ZIP" "$ZIP.sha256" --target "$(git rev-parse HEAD)" "${kind[@]}" \
    --title "Syphon Filter 3 Recompiled $TAG" --notes-file "$notes"
rm -f "$notes"
