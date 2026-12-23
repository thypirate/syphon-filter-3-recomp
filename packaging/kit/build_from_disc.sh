#!/usr/bin/env bash
# Build SyphonFilter3 Recompiled on this machine from your own disc (Linux and macOS).
#
#   ./build_from_disc.sh "/path/to/Syphon Filter 3 (USA).cue" [--bios /path/to/SCPH1001.BIN] [--app]
#
# Runs the framework's headless pipeline (psxrecomp/docs/LOCAL_CODEGEN_SDK.md):
#   psxrecomp_cli.py generate  checks the disc against game.toml, recompiles the game into generated/
#   psxrecomp_cli.py rebuild   builds build-release/SyphonFilter3_Recompiled (downloads the portable
#                              cmake-clang toolchain once, or uses cmake/ninja/clang already on PATH)
# --bios also compiles the SCPH-1001 BIOS backend from your dump. --app (macOS) wraps the result in a .app.
# Nothing is uploaded anywhere; the disc and BIOS stay where they are.
#
#   ./build_from_disc.sh --prepare --disc=/path/to/disc.cue [--bios=/path/to/SCPH1001.BIN]
#
# --prepare is the setup step for a launcher (RecompLauncher): it never asks anything, prints
# "progress <0..1> <text>" lines, and on a disc that fails the checksum prints "wrong-input game <reason>"
# and exits 3. When build-release/ already holds the build of this kit (psxrecomp_prepared.txt), it prints
# "progress 1 Already built" and exits 0 without reading the disc. The Windows kit's SyphonFilter3.exe takes
# the same arguments.
set -euo pipefail

KIT="$(cd "$(dirname "$0")" && pwd)"
cd "${KIT}"
EXE_NAME="SyphonFilter3_Recompiled"
GEN_MARKER="generated/SCUS_946.40_dispatch.c"
STAMP="build-release/psxrecomp_prepared.txt"
DISC=""
BIOS=""
MAKE_APP=0
PREPARE=0
INPUT_ID="game"

die() { echo "error: $*" >&2; exit 1; }
progress() { [[ "${PREPARE}" == 1 ]] && echo "progress $1 $2"; return 0; }

while [[ $# -gt 0 ]]; do
  case "$1" in
    --bios) BIOS="${2:?--bios needs a path}"; shift 2 ;;
    --bios=*) BIOS="${1#--bios=}"; shift ;;
    --disc) DISC="${2:?--disc needs a path}"; shift 2 ;;
    --disc=*) DISC="${1#--disc=}"; shift ;;
    --input-id=*) INPUT_ID="${1#--input-id=}"; shift ;;
    --prepare) PREPARE=1; shift ;;
    --app) MAKE_APP=1; shift ;;
    -h|--help) sed -n '2,19p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    -*) die "unknown option $1" ;;
    *) DISC="$1"; shift ;;
  esac
done

# What this kit builds: its version and source commits, and the BIOS choice. A build whose record matches is
# current; a new kit (or another BIOS) builds again.
stamp_text() {
  local f
  for f in VERSION KIT_MANIFEST.txt; do
    [[ -f "${f}" ]] && { printf '[%s]\n' "${f}"; cat "${f}"; }
  done
  printf '[bios]\n%s\n' "${1:-OpenBIOS}"
}

if [[ "${PREPARE}" == 1 ]]; then
  if [[ -n "${BIOS}" && -f "${BIOS}" ]]; then
    BIOS="$(cd "$(dirname "${BIOS}")" && pwd)/$(basename "${BIOS}")"
  fi
  if [[ -f "${STAMP}" && -f "${GEN_MARKER}" && -f "build-release/${EXE_NAME}" ]] && \
     cmp -s "${STAMP}" <(stamp_text "${BIOS}"); then
    progress 1 "Already built"
    exit 0
  fi
  if [[ -z "${DISC}" ]]; then
    echo "No disc given. Pass --disc=<your .cue or .chd>." >&2
    exit 2
  fi
  if [[ ! -f "${DISC}" ]]; then
    echo "wrong-input ${INPUT_ID} That file was not found. Choose your disc's .cue (with its .bin beside it) or .chd."
    exit 3
  fi
  rm -f "${STAMP}"
fi

if [[ -z "${DISC}" ]]; then
  read -r -p "Drag your Syphon Filter 3 (USA) .cue file here and press Enter: " DISC
fi
# Terminals quote dragged paths; accept 'x', "x" and backslash-escaped spaces.
DISC="${DISC%\'}"; DISC="${DISC#\'}"; DISC="${DISC%\"}"; DISC="${DISC#\"}"; DISC="${DISC//\\ / }"
DISC="${DISC%"${DISC##*[![:space:]]}"}"
[[ -f "${DISC}" ]] || die "disc not found: ${DISC}"
DISC="$(cd "$(dirname "${DISC}")" && pwd)/$(basename "${DISC}")"
if [[ -n "${BIOS}" ]]; then
  [[ -f "${BIOS}" ]] || die "BIOS not found: ${BIOS}"
  BIOS="$(cd "$(dirname "${BIOS}")" && pwd)/$(basename "${BIOS}")"
fi

PY=""
for cand in python3.13 python3.12 python3.11 python3 python; do
  if command -v "${cand}" >/dev/null 2>&1 && \
     "${cand}" -c 'import sys; sys.exit(0 if sys.version_info >= (3, 11) else 1)' 2>/dev/null; then
    PY="$(command -v "${cand}")"
    break
  fi
done
[[ -n "${PY}" ]] || die "Python 3.11 or newer is required (python.org, or your package manager)"

# macOS: name the SDK explicitly (CMake reads SDKROOT); a stale Command Line Tools tree otherwise wins.
if [[ "$(uname -s)" == Darwin && -z "${SDKROOT:-}" ]] && command -v xcrun >/dev/null 2>&1; then
  SDKROOT="$(xcrun --show-sdk-path 2>/dev/null || true)"
  [[ -n "${SDKROOT}" ]] && export SDKROOT
fi

VERSION="$(tr -d '[:space:]' < VERSION)"
echo "== SyphonFilter3 Recompiled ${VERSION}: build from ${DISC}"

# Toolchain: cmake + ninja + a C/C++ compiler already on PATH are used as they are (Linux needs the system
# packages for SDL3 anyway). Otherwise the framework downloads its portable cmake-clang pack once (about
# 100 MB on macOS, 800 MB on Linux) into its shared cache. SF3_KIT_TOOLCHAIN=pack|system forces one.
progress 0.05 "Checking the build tools"
TOOLCHAIN_ARGS=()
case "${SF3_KIT_TOOLCHAIN:-auto}" in
  system) TOOLCHAIN_ARGS=(--no-toolchain-download) ;;
  pack) ;;
  auto)
    if command -v cmake >/dev/null 2>&1 && command -v ninja >/dev/null 2>&1 && \
       { command -v c++ >/dev/null 2>&1 || command -v clang++ >/dev/null 2>&1 || command -v g++ >/dev/null 2>&1; }; then
      TOOLCHAIN_ARGS=(--no-toolchain-download)
      echo "== using cmake/ninja/compiler from PATH"
    else
      echo "== cmake or ninja not on PATH: the framework will download its portable toolchain"
    fi
    ;;
  *) die "SF3_KIT_TOOLCHAIN must be auto, system or pack" ;;
esac

GEN_ARGS=(generate --config game.toml --project-root "${KIT}" --disc "${DISC}")
[[ -n "${BIOS}" ]] && GEN_ARGS+=(--bios "${BIOS}")
progress 0.15 "Checking your disc and recompiling it"
GEN_RC=0
"${PY}" psxrecomp/psxrecomp_cli.py "${GEN_ARGS[@]}" ${TOOLCHAIN_ARGS[@]+"${TOOLCHAIN_ARGS[@]}"} || GEN_RC=$?
if [[ "${GEN_RC}" == 3 && "${PREPARE}" == 1 ]]; then
  # Exit 3: the disc failed verification (generate printed which check above).
  echo "wrong-input ${INPUT_ID} This is not the USA disc this port needs (SCUS-94640), or the dump is damaged."
  exit 3
fi
[[ "${GEN_RC}" == 0 ]] || die "generate stopped (exit ${GEN_RC}); the messages above say why"

# The flavor of every SF3 build: packaging/kit/cmake_options.txt (rebuild applies the lines for this platform).
progress 0.5 "Building the game"
"${PY}" psxrecomp/psxrecomp_cli.py rebuild --config game.toml --project-root "${KIT}" \
  --build-dir build-release --exe-basename "${EXE_NAME}" --no-pgo ${TOOLCHAIN_ARGS[@]+"${TOOLCHAIN_ARGS[@]}"} \
  --cmake-options-file packaging/kit/cmake_options.txt "--cmake-extra=-DPSX_GAME_VERSION=${VERSION}"

EXE="${KIT}/build-release/${EXE_NAME}"
[[ -x "${EXE}" ]] || die "build finished but ${EXE} is missing"

# A launcher that remembers where the disc (and BIOS) are. Extra arguments pass through to the game.
PLAY="${KIT}/build-release/play.sh"
{
  echo '#!/usr/bin/env bash'
  echo 'cd "$(dirname "$0")" || exit 1'
  printf 'exec ./%s --disc %q' "${EXE_NAME}" "${DISC}"
  [[ -n "${BIOS}" ]] && printf ' --bios %q' "${BIOS}"
  echo ' "$@"'
} > "${PLAY}"
chmod 755 "${PLAY}"

if [[ "${MAKE_APP}" == 1 ]]; then
  [[ "$(uname -s)" == Darwin ]] || die "--app is for macOS"
  bash psxrecomp/tools/package_release_macos.sh --repo "${KIT}" --build "${KIT}/build-release" \
    --bin "${EXE_NAME}" --app-name "SyphonFilter3 Recompiled" --package SyphonFilter3 \
    --bundle-id io.github.thypirate.syphonfilter3recomp --version "v${VERSION}" \
    --game-config game.toml --out "${KIT}/release-macos" --no-zip
fi

if [[ "${PREPARE}" == 1 ]]; then
  [[ -f "${GEN_MARKER}" ]] || die "build finished but ${GEN_MARKER} is missing"
  stamp_text "${BIOS}" > "${STAMP}"
  progress 1 "Built"
  exit 0
fi

echo
echo "Done. Play with:  ${PLAY}"
echo "Your memory cards and save states live in ${KIT}/saves/, settings in ${KIT}/build-release/."
