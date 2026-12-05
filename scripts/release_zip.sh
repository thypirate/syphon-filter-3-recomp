#!/usr/bin/env bash
# Build the Windows release zip, and optionally publish it as a GitHub pre-release.
#
#   scripts/release_zip.sh [--publish [--latest]] [--allow-dirty] [--no-smoke] [--build-dir DIR]
#
# Run on the Windows machine that has the disc and BIOS (disc/, bios/) and a configured PGXP build (CLAUDE.md
# "Windows build"; default build dir build-win-pgxp). The version is the VERSION file. Steps:
#   1. refuse uncommitted changes to tracked files and untracked files in what gets built or packaged
#      (src/, mods/, packaging/, shaders/): a release holds committed work only (--allow-dirty for a test zip)
#   2. build, then the boot smoke test (scripts/smoke_boot.py; --no-smoke skips it)
#   3. package with scripts/package_windows.sh into dist/SyphonFilter3-vX.Y.Z-windows-x64.zip
#   4. audit the zip: no disc image, memory card, save state or BIOS other than the bundled OpenBIOS
#   5. write the .sha256
#   6. with --publish: create the release vX.Y.Z at HEAD (a pre-release unless --latest; HEAD must be pushed)
#      with the zip and checksum, notes from the CHANGELOG.md section "## [X.Y.Z]"; an existing release gets new
#      assets
#
# CI cannot make this zip: it never has the disc, and code generated from it is never committed. The zip holds
# the recompiled game code; no disc data or retail BIOS is included (players bring their own).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

PUBLISH=0 ALLOW_DIRTY=0 SMOKE=1 LATEST=0 BUILD=build-win-pgxp
while [[ $# -gt 0 ]]; do
    case "$1" in
        --publish) PUBLISH=1 ;;
        --allow-dirty) ALLOW_DIRTY=1 ;;
        --no-smoke) SMOKE=0 ;;
        --latest) LATEST=1 ;;
        --build-dir) BUILD="$2"; shift ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
    shift
done

VERSION="$(tr -d '[:space:]' < VERSION)"
TAG="v$VERSION"
NAME="SyphonFilter3-$TAG-windows-x64"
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
PACK="${RETCOMM_TOOLCHAIN_DIR:-$HOME/.local/share/retcomm/toolchains}/cmake-clang-v1/latest/env.sh"
# shellcheck disable=SC1090
[[ -f "$PACK" ]] && source "$PACK"
cmake --build "$BUILD"
if [[ $SMOKE == 1 ]]; then
    PY="python"
    [[ -x build-win-tools/venv/Scripts/python.exe ]] && PY="build-win-tools/venv/Scripts/python.exe"
    "$PY" -I scripts/smoke_boot.py --exe "$BUILD/SyphonFilter3_Recompiled.exe" | tail -1
fi

# 3. Package.
mkdir -p dist
rm -f "$ZIP" "$ZIP.sha256"
scripts/package_windows.sh "$BUILD" "dist/$NAME" "$ZIP"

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
git fetch -q origin
if [[ -n "$(git rev-list origin/main..HEAD)" ]]; then
    echo "HEAD is not pushed to origin/main; push it first (and the psxrecomp fork before it)" >&2; exit 1
fi
if gh release view "$TAG" >/dev/null 2>&1; then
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
