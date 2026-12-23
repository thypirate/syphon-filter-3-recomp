#!/usr/bin/env bash
# Play SyphonFilter3 Recompiled (Linux and macOS). Builds the game from your disc first if it is not built yet.
#
#   ./play.sh --disc "/path/to/Syphon Filter 3 (USA).cue" [--bios /path/to/SCPH1001.BIN] [game options]
#   ./play.sh                      after a build: plays with the disc (and BIOS) the build used (build-release/play.sh)
#
# The first run takes 10 to 30 minutes: it runs ./build_from_disc.sh with your disc (see BUILD_FROM_DISC.txt).
# A failed build stops here, before the game. RecompLauncher starts the game through this file.
set -euo pipefail

KIT="$(cd "$(dirname "$0")" && pwd)"
cd "${KIT}"
EXE="build-release/SyphonFilter3_Recompiled"
DISC=""
BIOS=""
PASS=()

while [[ $# -gt 0 ]]; do
  case "$1" in
    --disc) DISC="${2:?--disc needs a path}"; shift 2 ;;
    --disc=*) DISC="${1#--disc=}"; shift ;;
    --bios) BIOS="${2:?--bios needs a path}"; shift 2 ;;
    --bios=*) BIOS="${1#--bios=}"; shift ;;
    *) PASS+=("$1"); shift ;;
  esac
done

if [[ -z "${DISC}" ]]; then
  if [[ -z "${BIOS}" && -x build-release/play.sh ]]; then
    exec build-release/play.sh ${PASS[@]+"${PASS[@]}"}
  fi
  echo "error: not built yet, or no disc given. Run:  ./play.sh --disc \"/path/to/Syphon Filter 3 (USA).cue\"" >&2
  exit 1
fi
[[ -f "${DISC}" ]] || { echo "error: disc not found: ${DISC}" >&2; exit 1; }
DISC="$(cd "$(dirname "${DISC}")" && pwd)/$(basename "${DISC}")"
if [[ -n "${BIOS}" ]]; then
  [[ -f "${BIOS}" ]] || { echo "error: BIOS not found: ${BIOS}" >&2; exit 1; }
  BIOS="$(cd "$(dirname "${BIOS}")" && pwd)/$(basename "${BIOS}")"
  PASS=(--bios "${BIOS}" ${PASS[@]+"${PASS[@]}"})
fi

if [[ ! -x "${EXE}" ]]; then
  echo "First start: building the game from your disc (10 to 30 minutes)."
  BUILD=(--disc="${DISC}")
  [[ -n "${BIOS}" ]] && BUILD+=(--bios="${BIOS}")
  bash "${KIT}/build_from_disc.sh" "${BUILD[@]}" </dev/null
fi

cd build-release
exec ./SyphonFilter3_Recompiled --disc "${DISC}" ${PASS[@]+"${PASS[@]}"}
