#!/usr/bin/env bash
# Build the Windows setup launcher that the build kit ships as SyphonFilter3.exe at its root.
#
#   scripts/build_setup_host.sh --out DIR [--version X.Y.Z] [--work DIR] [--no-toolchain-download]
#
# The setup launcher is the runtime with no game C and no retail BIOS C (-DSF3_SETUP_HOST=ON, codegen_setup.c): on
# first start it asks for the player's disc (and an optional SCPH-1001 dump; OpenBIOS otherwise), runs generate and
# rebuild with the kit's flavor into build-release/, and from then on starts that exe. It holds none of the game's
# code, so it can ship.
#
# Why a separate copy: a developer checkout has generated/ (the game's code) and may have psxrecomp/generated/
# SCPH1001_*.c (recompiled Sony BIOS), and the runtime build links any BIOS C it finds. So the launcher is built
# from a copy of the git-TRACKED files only (this repo and every submodule, working-copy contents, so uncommitted
# edits to tracked files are included), where neither can exist. The configure log must say "setup host (no game C"
# and link exactly the OpenBIOS backend, or the script fails.
#
# Writes DIR/: SyphonFilter3.exe, psx_game_version.txt, assets/{fonts,img}, mods/bundled/,
# bios/{openbios.bin,OpenBIOS.LICENSE}, SETUP_HOST_BUILD.txt (what scripts/package_source_kit.sh --setup-host checks).
# Windows only (Git Bash); the portable cmake-clang toolchain is used, downloaded once if missing.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT=""
VERSION=""
WORK=""
TC_ARGS=()
EXE_BASE="SyphonFilter3"   # the launcher; the game it builds is build-release/SyphonFilter3_Recompiled.exe

die() { echo "build_setup_host: error: $*" >&2; exit 1; }

while [[ $# -gt 0 ]]; do
  case "$1" in
    --out) OUT="${2:?}"; shift 2 ;;
    --version) VERSION="${2:?}"; shift 2 ;;
    --work) WORK="${2:?}"; shift 2 ;;
    --no-toolchain-download) TC_ARGS+=(--no-toolchain-download); shift ;;
    -h|--help) sed -n '2,21p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) die "unknown argument: $1" ;;
  esac
done
[[ -n "${OUT}" ]] || die "--out DIR is required"
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) ;; *) die "the setup launcher is built on Windows only" ;; esac
if [[ -z "${VERSION}" ]]; then
  VERSION="$(bash "${ROOT}/scripts/version.sh" 2>/dev/null || cat "${ROOT}/VERSION" 2>/dev/null || true)"
fi
[[ "${VERSION}" =~ ^[0-9]+\.[0-9]+\.[0-9]+ ]] || die "no version (pass --version X.Y.Z)"

PY=""
for cand in python py; do
  if command -v "${cand}" >/dev/null 2>&1 && "${cand}" -c 'import sys; sys.exit(0 if sys.version_info >= (3, 11) else 1)' 2>/dev/null; then
    PY="${cand}"; break
  fi
done
[[ -n "${PY}" ]] || die "Python 3.11+ is required"

OWN_WORK=0
if [[ -z "${WORK}" ]]; then
  WORK="$(mktemp -d "${TMPDIR:-/tmp}/sf3-setup-host.XXXXXX")"; OWN_WORK=1
fi
cleanup() { [[ "${OWN_WORK}" -eq 1 ]] && rm -rf "${WORK}"; return 0; }
trap cleanup EXIT
SRC="${WORK}/src"
rm -rf "${SRC}" && mkdir -p "${SRC}"

# Tracked files only, from the working copy, recursively through every submodule (gitlink entries, mode 160000).
echo "[setup-host] copying tracked sources"
"${PY}" - "${ROOT}" "${SRC}" <<'PYEOF'
import os, shutil, subprocess, sys

def copy_tracked(repo, dest):
    out = subprocess.run(['git', '-C', repo, 'ls-files', '--stage', '-z'], check=True,
                         capture_output=True).stdout.decode('utf-8')
    for entry in filter(None, out.split('\0')):
        meta, path = entry.split('\t', 1)
        mode = meta.split()[0]
        src, dst = os.path.join(repo, path), os.path.join(dest, path)
        if mode == '160000':
            if os.path.isdir(src):
                copy_tracked(src, dst)
            continue
        if not os.path.isfile(src):
            continue  # deleted in the working copy
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copy2(src, dst)

copy_tracked(sys.argv[1], sys.argv[2])
PYEOF
printf '%s\n' "${VERSION}" > "${SRC}/VERSION"
[[ ! -e "${SRC}/generated" ]] || die "the tracked copy has a generated/ directory"
if ls "${SRC}"/psxrecomp/generated/SCPH* >/dev/null 2>&1; then die "the tracked copy has retail BIOS C"; fi

echo "[setup-host] building (no game C, OpenBIOS only)"
LOG="${WORK}/setup-host-build.log"
(cd "${SRC}" && "${PY}" psxrecomp/psxrecomp_cli.py rebuild --config game.toml --project-root . \
    --build-dir build-setup --exe-basename "${EXE_BASE}" --no-pgo "${TC_ARGS[@]}" \
    --cmake-extra=-DSF3_SETUP_HOST=ON --cmake-extra=-DPSXRECOMP_REQUIRE_GAME_C=OFF \
    --cmake-extra=-DPSX_SDL_BACKEND=SDL3 --cmake-extra=-DBUILD_TESTING=OFF \
    "--cmake-extra=-DPSX_GAME_VERSION=${VERSION}") > "${LOG}" 2>&1 || { tail -40 "${LOG}"; die "build failed (log above)"; }

grep -q 'setup host (no game C' "${LOG}" || die "configure did not take the setup-host path (${LOG})"
linked="$(grep -o 'BIOS backends linked: [^[:space:]]*' "${LOG}" | tail -1 | sed 's/BIOS backends linked: //')"
[[ "${linked}" == "OpenBIOS" ]] || die "setup launcher links BIOS backends '${linked}', expected OpenBIOS only"
B="${SRC}/build-setup"
[[ -f "${B}/${EXE_BASE}.exe" ]] || die "no ${EXE_BASE}.exe in the build"

echo "[setup-host] staging ${OUT}"
rm -rf "${OUT}" && mkdir -p "${OUT}/assets" "${OUT}/mods" "${OUT}/bios"
cp "${B}/${EXE_BASE}.exe" "${OUT}/"
[[ -f "${B}/psx_game_version.txt" ]] && cp "${B}/psx_game_version.txt" "${OUT}/"
cp -r "${B}/assets/fonts" "${B}/assets/img" "${OUT}/assets/"
cp -r "${B}/mods/bundled" "${OUT}/mods/"
cp "${B}/bios/openbios.bin" "${B}/bios/OpenBIOS.LICENSE" "${OUT}/bios/"
{
  echo "setup_host=1"
  echo "version=${VERSION}"
  echo "bios_backends=${linked}"
  echo "exe_sha256=$(sha256sum "${OUT}/${EXE_BASE}.exe" | cut -d' ' -f1)"
  echo "source_commit=$(git -C "${ROOT}" rev-parse HEAD)"
  echo "source_dirty=$([[ -n "$(git -C "${ROOT}" status --porcelain --untracked-files=no)" ]] && echo 1 || echo 0)"
} > "${OUT}/SETUP_HOST_BUILD.txt"
echo "[setup-host] done: ${OUT}"
