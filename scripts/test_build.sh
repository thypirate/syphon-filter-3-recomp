#!/usr/bin/env bash
# Test build: build what is on origin/main from a clean checkout into a playtest zip on this machine
# (scripts/release_zip.sh --test-build): build-testbuild-tree/dist/SyphonFilter3-vX.Y.Z-<sha>-windows-x64.zip.
# Nothing is uploaded: the zip holds the game's code, compiled, so only the build kits are published
# (docs/RELEASING.md). The version is the VERSION file's at that commit.
#
#   scripts/test_build.sh [--wait SHA] [--log FILE]
#
# .githooks/pre-push starts this in the background after every push to main (git config core.hooksPath .githooks;
# SF3_NO_TEST_BUILD=1 git push skips it). --wait SHA first waits up to 15 minutes for the push to reach GitHub;
# --log appends all output to FILE.
#
# Needs the disc and BIOS in disc/ and bios/ (hard-linked into the checkout, never copied or uploaded) and the
# cmake-clang-v1 toolchain pack. The clean checkout is the git worktree
# build-testbuild-tree/ (gitignored, kept between runs so builds are incremental); its submodules come from this
# repo's own submodule checkouts, after checking that the pinned commits are on GitHub. generated/ is made there
# from the disc with that commit's game.toml, and only again when the inputs of generate change. Uncommitted work
# in this checkout never reaches a test build.
set -euo pipefail
# A push from a linked worktree runs the hook with GIT_DIR set to that worktree's absolute git dir, and this script
# inherits it: every git -C <submodule> then acted on the pushing worktree's superproject instead (2026-12-13: the
# psxrecomp check fetched into it, failed on its uninitialised recomp-ui and said a pinned commit already on GitHub
# was not). Drop the repository-local variables so each git command finds its repository from its directory.
unset $(git rev-parse --local-env-vars)
# SELF: the checkout this script came from, whose scripts run (the hook starts the pushing checkout's copy).
# ROOT: the repository's main checkout, whichever worktree pushed. The test tree, the lock, the disc and BIOS and the
# submodule sources live there. A linked worktree as ROOT nested the test tree inside it, with no disc/ or bios/,
# and its submodules took over that worktree's module directories (2026-12-09: build-rel0100-tree's psxrecomp was
# pointed at build-rel0100-tree/build-testbuild-tree/psxrecomp, and the build stopped at lib/recomp-net).
SELF="$(cd "$(dirname "$0")/.." && pwd)"
ROOT="$(cd "$(dirname "$(git -C "$SELF" rev-parse --path-format=absolute --git-common-dir)")" && pwd)"
cd "$ROOT"
WT="$ROOT/build-testbuild-tree"
BUILD=build-win-pgxp
WAIT=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --wait) WAIT="$2"; shift ;;
        --no-publish) ;;   # accepted for old callers: nothing is published any more
        --log) exec >>"$2" 2>&1; shift ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
    shift
done
say() { echo "[$(date '+%Y-%m-%d %H:%M:%S')] $*"; }
# Below-normal priority for this process; the compilers it starts inherit it, so the PC stays responsive.
powershell.exe -NoProfile -NonInteractive -Command     "(Get-Process -Id $(cat /proc/$$/winpid)).PriorityClass = 'BelowNormal'" >/dev/null 2>&1 || true

# One build at a time; a run that waited builds the newest main, so pushes in quick succession share one build.
mkdir -p dist
LOCK="$ROOT/dist/test-build.lock"
until mkdir "$LOCK" 2>/dev/null; do
    pid="$(cat "$LOCK/pid" 2>/dev/null || true)"
    if [[ -n "$pid" ]] && ! kill -0 "$pid" 2>/dev/null; then rm -rf "$LOCK"; continue; fi
    sleep 30
done
echo $$ > "$LOCK/pid"
trap 'rm -rf "$LOCK"' EXIT

if [[ -n "$WAIT" ]]; then
    say "waiting for $WAIT to reach origin/main"
    for _ in $(seq 90); do
        git fetch -q --no-tags origin main || true   # a network hiccup: try again
        git merge-base --is-ancestor "$WAIT" origin/main 2>/dev/null && break
        sleep 10
    done
    git merge-base --is-ancestor "$WAIT" origin/main || { say "$WAIT never reached origin/main; nothing built"; exit 1; }
fi
git fetch -q --no-tags origin main 'refs/tags/v*:refs/tags/v*'
SHA="$(git rev-parse origin/main)"
VERSION="$(git show "$SHA:VERSION" | tr -d '[:space:]')"
say "test build of $SHA (version $VERSION)"
if compgen -G "$WT/dist/SyphonFilter3-v*-${SHA:0:7}-windows-x64.zip.sha256" >/dev/null; then
    say "the test build of $SHA is already in $WT/dist"; exit 0
fi

# The submodule commits main pins must be on GitHub, or the test build would not match the public sources (and
# the build kits made from them).
mods="$(mktemp)"
git show "$SHA:.gitmodules" > "$mods"
for path in $(git config -f "$mods" --get-regexp '^submodule\..*\.path$' | cut -d' ' -f2); do
    name="$(git config -f "$mods" --get-regexp '^submodule\..*\.path$' | awk -v p="$path" '$2 == p {print $1}')"
    name="${name#submodule.}"; name="${name%.path}"
    url="$(git config -f "$mods" "submodule.$name.url")"
    branch="$(git config -f "$mods" "submodule.$name.branch" || echo HEAD)"
    pin="$(git rev-parse "$SHA:$path")"
    git -C "$path" fetch -q --no-tags "$url" "$branch"
    git -C "$path" merge-base --is-ancestor "$pin" FETCH_HEAD ||
        { say "$path $pin is not on $url $branch: push it first"; rm -f "$mods"; exit 1; }
done
rm -f "$mods"

# Clean checkout of the commit.
if [[ ! -e "$WT/.git" ]]; then
    git worktree prune
    git worktree add -q --detach "$WT" "$SHA"
else
    git -C "$WT" checkout -q -f --detach "$SHA"
    git -C "$WT" clean -fdq
fi
# Submodules from the local checkouts (same objects, no download), recursively. The GitHub URL is redirected for
# this command only (-c url.<local>.insteadOf): a worktree shares this clone's config, which must keep GitHub URLs.
sync_submodules() {   # $1 checkout, $2 the matching checkout in this repo
    local dir="$1" src="$2" key path name url
    [[ -f "$dir/.gitmodules" ]] || return 0
    while read -r key path; do
        name="${key#submodule.}"; name="${name%.path}"
        url="$(git -C "$dir" config -f .gitmodules "submodule.$name.url")"
        git -C "$dir" -c protocol.file.allow=always -c "url.$(cygpath -m "$src/$path").insteadOf=$url"             submodule update -q --init --force -- "$path"
        sync_submodules "$dir/$path" "$src/$path"
    done < <(git -C "$dir" config -f .gitmodules --get-regexp '^submodule\..*\.path$')
}
sync_submodules "$WT" "$ROOT"
# The disc and BIOS as hard links: no copy, and removing the checkout leaves the originals alone.
for d in disc bios; do
    mkdir -p "$WT/$d"
    for f in "$ROOT/$d"/*; do
        [[ -f "$f" && ! -e "$WT/$d/$(basename "$f")" ]] && ln "$f" "$WT/$d/$(basename "$f")"
    done
done

# RETCOMM_TOOLCHAIN_DIR may name the pack itself (as its env.sh sets it) or the toolchains folder above it.
PACK="$HOME/.local/share/retcomm/toolchains/cmake-clang-v1/latest/env.sh"
for _d in "${RETCOMM_TOOLCHAIN_DIR:-}" "${RETCOMM_TOOLCHAIN_DIR:-}/cmake-clang-v1/latest"; do
    [[ -n "${RETCOMM_TOOLCHAIN_DIR:-}" && -f "$_d/env.sh" ]] && { PACK="$_d/env.sh"; break; }
done
# shellcheck disable=SC1090
source "$PACK"
cd "$WT"
say "recompiler"
./psxrecomp/tools/ci/build_emitters.sh --build-dir build-win-recompiler >/dev/null
export PSXRECOMP_GAME="$WT/build-win-recompiler/psxrecomp-game.exe" PSXRECOMP_BIOS="$WT/build-win-recompiler/psxrecomp-bios.exe"
# generate's overlay pass reads the retail BIOS too (PSXRECOMP_BIOS_ROM, else psxrecomp/bios/, absent here).
export PSXRECOMP_BIOS_ROM="$(cygpath -w "$WT/bios/SCPH1001.BIN")"
# generate only when something it may read changed: every top-level entry except those known not to feed it
# (a new input is then picked up by default, at worst costing one extra generate).
NOT_INPUTS='src|scripts|docs|mods|packaging|shaders|port-common|assets|launcher_assets|tools|inputs|recomp-ui|\.github|\.githooks'
NOT_INPUTS+='|[A-Z][A-Z_]*\.md|VERSION|LICENSE|LICENSE-PolyForm\.md|CMakeLists\.txt|game_options\.toml|\.gitignore|\.gitattributes'
key="$(git ls-tree HEAD | grep -vE $'\t'"($NOT_INPUTS)\$" | sha256sum | cut -c1-64)"
keyfile="$BUILD/.generated-inputs"
if [[ ! -f generated/SCUS_946.40_dispatch.c || "$(cat "$keyfile" 2>/dev/null)" != "$key" ]]; then
    say "generate"
    python psxrecomp/psxrecomp_cli.py generate --config game.toml --project-root . --disc "disc/Syphon Filter 3 (USA).cue"
fi
say "rebuild"
# The players' flavor: the kit's packaging/kit/cmake_options.txt.
python psxrecomp/psxrecomp_cli.py rebuild --config game.toml --project-root . --build-dir "$BUILD" --no-pgo \
    --no-toolchain-download --cmake-options-file packaging/kit/cmake_options.txt \
    --cmake-extra=-DPSXRECOMP_REQUIRE_GAME_C=ON --cmake-extra=-DPSX_GAME_VERSION="$VERSION"
echo "$key" > "$keyfile"
if grep -q "SF3_ORBIT_TEST\|SF3_STICK_TEST\|PSX_TEST_" "$BUILD/SyphonFilter3_Recompiled.exe"; then
    say "the exe holds test hooks; not packaging"; exit 1
fi

# Warm-up: a new build compiles the retail BIOS backend on its first start (cached in $BUILD/cache, minutes on a
# fresh tree), longer than the smoke test waits. Start it once, muted, until its debug server answers.
say "warm-up"
(
    cd "$BUILD"
    SDL_AUDIO_DRIVER=dummy SDL_AUDIODRIVER=dummy PSX_DEBUG_SERVER=1 ./SyphonFilter3_Recompiled.exe --headless \
        --no-launcher --bios "$(cygpath -w "$WT/bios/SCPH1001.BIN")" \
        --disc "$(cygpath -w "$WT/disc/Syphon Filter 3 (USA).cue")" --debug-port 4399 > warmup.log 2>&1 &
    pid=$!
    up=0
    for _ in $(seq 180); do
        kill -0 "$pid" 2>/dev/null || break
        if python -I -c "import socket; socket.create_connection(('127.0.0.1', 4399), 2).close()" 2>/dev/null; then
            up=1; break
        fi
        sleep 5
    done
    kill "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
    [[ $up == 1 ]] || { say "the new build never started (see $BUILD/warmup.log)"; exit 1; }
)

say "package"
"$SELF/scripts/release_zip.sh" --root "$WT" --build-dir "$BUILD" --test-build
say "done: version $VERSION ($SHA) in $WT/dist"
