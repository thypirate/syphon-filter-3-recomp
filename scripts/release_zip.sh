#!/usr/bin/env bash
# Build the Windows zip for playtesting on this machine. It is never published: it holds the game's code translated
# to C and compiled, so releases ship only the build kits (.github/workflows/release.yml, docs/RELEASING.md), which
# players build from their own disc.
#
#   scripts/release_zip.sh [--test-build] [--allow-dirty] [--no-smoke] [--build-dir DIR] [--root DIR]
#
# Run on the Windows machine that has the disc and BIOS (disc/, bios/) and a configured PGXP build (CLAUDE.md
# "Windows build"; default build dir build-win-pgxp). The version comes from the commits (scripts/version.sh,
# Semantic Versioning from the feat:/fix:/chore: subjects); the build carries it (PSX_GAME_VERSION, VERSION.txt).
# Steps:
#   1. refuse uncommitted changes to tracked files and untracked files in what gets built or packaged
#      (src/, mods/, packaging/, shaders/): a playtest zip names one commit (--allow-dirty for a local experiment)
#   2. build, then the boot smoke test (scripts/smoke_boot.py; --no-smoke skips it)
#   3. package with scripts/package_windows.sh into dist/SyphonFilter3-vX.Y.Z-windows-x64.zip (it refuses an exe
#      that links a recompiled retail BIOS, or holds bytes of the disc or a retail BIOS: scripts/audit_exe.py)
#   4. audit the zip: no disc image, memory card, save state or BIOS other than the bundled OpenBIOS
#   5. write the .sha256
# --test-build names the zip SyphonFilter3-vX.Y.Z-<sha>-windows-x64.zip (scripts/test_build.sh, after every push).
# --root DIR builds and packages another checkout of this repo (the clean worktree scripts/test_build.sh uses).
#
# CI cannot make this zip: it never has the disc, and code generated from it is never committed. The zip holds
# the recompiled game code; no disc data or retail BIOS is included. Keep it on this machine.
set -euo pipefail
SELF="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$SELF/.." && pwd)"

ALLOW_DIRTY=0 SMOKE=1 TEST_BUILD=0 BUILD=build-win-pgxp
while [[ $# -gt 0 ]]; do
    case "$1" in
        --publish|--latest)
            echo "$1: the Windows zip is no longer published (it holds the game's code, compiled). Releases are the" >&2
            echo "build kits: docs/RELEASING.md, section \"Publish\"." >&2
            exit 2 ;;
        --allow-dirty) ALLOW_DIRTY=1 ;;
        --no-smoke) SMOKE=0 ;;
        --test-build) TEST_BUILD=1 ;;
        --build-dir) BUILD="$2"; shift ;;
        --root) ROOT="$(cd "$2" && pwd)"; shift ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
    shift
done
cd "$ROOT"

# The version counts from the newest vX.Y.Z tag, so have GitHub's tags first (a stale clone computes an older one).
if ! git fetch -q --no-tags origin 'refs/tags/v*:refs/tags/v*'; then
    echo "warning: could not fetch the version tags; the version may be stale" >&2
fi
HEAD_SHA="$(git rev-parse HEAD)"
SHORT="$(git rev-parse --short=7 HEAD)"
VERSION="$("$SELF/version.sh" "$HEAD_SHA")"
NAME="SyphonFilter3-v$VERSION-windows-x64"
[[ $TEST_BUILD == 1 ]] && NAME="SyphonFilter3-v$VERSION-$SHORT-windows-x64"
ZIP="dist/$NAME.zip"

# 1. Committed work only.
dirty="$(git status --porcelain --untracked-files=all -- . ':(exclude)SyphonFilter3-*' |
    grep -E '^( ?[MADRCU]|[MADRCU] )|^\?\? (src|mods|packaging|shaders)/' || true)"
sub="$(git -C psxrecomp status --porcelain --untracked-files=no)"
if [[ -n "$dirty$sub" ]]; then
    if [[ $ALLOW_DIRTY == 0 ]]; then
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
    if [[ "$smoke" != *PASS* ]]; then echo "smoke test failed" >&2; exit 1; fi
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
