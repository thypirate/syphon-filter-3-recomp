#!/usr/bin/env bash
# Build the parts of a player's first build that do not depend on the disc or the BIOS, so the Windows build kit can
# ship them and the player's PC compiles little more than the game C.
#
#   scripts/build_kit_cache.sh --kit DIR --out DIR [--work DIR] [--no-toolchain-download] [--no-verify]
#
# --kit DIR: an extracted Windows kit made by scripts/package_source_kit.sh --platform windows-x64 --no-setup-host
# (the folder holding game.toml and psxrecomp/). The cache is built from that very tree: ccache keys on source bytes,
# and the kit's files (git archive, LF, vendored archives) differ from a CI working copy (CRLF on Windows).
#
# Writes --out DIR/:
#   build-recompiler/   psxrecomp-game.exe + psxrecomp-bios.exe + overlay_codegen_hash.h, stamped with a digest of the
#                       kit's framework sources (psxrecomp_cli.py stage-emitters). generate uses them while the sources
#                       still match the stamp, so it neither configures nor builds the recompiler.
#   kit-cache/ccache/   a compiler cache holding the runtime, launcher, shared-core, third-party and OpenBIOS objects,
#                       compiled with the kit's exact flags (CMakeLists.txt points PSXRECOMP_CCACHE_SEED_DIR at it when
#                       present). A lookup that misses just compiles, so a stale or foreign cache only costs time.
#   KIT_CACHE_BUILD.txt what scripts/package_source_kit.sh --kit-cache checks.
#
# Nothing here comes from a disc or a retail BIOS: the kit holds neither, the game C is replaced by stub files that
# hold no code (they only satisfy configure's checks, so the compile flags match a real build) and are never compiled,
# and SCPH-1001 likewise. OpenBIOS C is generated from the bundled, MIT-licensed openbios.bin. The object list leaves
# out every generated/ and SCPH1001 object, and the script fails if the cache holds more compiles than that list.
#
# Verification (unless --no-verify) builds the same objects again from a second copy of the kit at another path,
# with a fresh copy of the cache, and requires that every one hits: the cache must not depend on its folder.
# Windows only (Git Bash); the portable cmake-clang toolchain is used, downloaded once if missing.
set -euo pipefail

KIT=""
OUT=""
WORK=""
TC_ARGS=()
EMIT_ARGS=()
VERIFY=1
GAME_STEM="SCUS_946.40"   # CMakeLists.txt GEN_MARKER / GEN_FULL_GLOB
# Must equal the player's rebuild (Build_From_Disc.cmd / build_from_disc.sh and codegen_setup.c's kRebuildCmakeExtra),
# or the cache keys differ and nothing hits. PSX_MOD_DEVELOPER_CHANNEL defaults by the CI environment variable, which
# a player does not set: pin the player's value so the CI-built cache matches.
FLAVOR=(--cmake-extra=-DSF3_PGXP=ON --cmake-extra=-DPSX_EXECUTION_PROFILE=ENHANCED --cmake-extra=-DPSX_SDL_BACKEND=SDL3
        --cmake-extra=-DPSX_PGXP_VARIANT=OFF --cmake-extra=-DBUILD_TESTING=OFF --cmake-extra=-DPSX_MOD_DEVELOPER_CHANNEL=ON
        --cmake-extra=-DPSX_GPU_DISPLAY_HISTORY=ON)

die() { echo "build_kit_cache: error: $*" >&2; exit 1; }

while [[ $# -gt 0 ]]; do
  case "$1" in
    --kit) KIT="${2:?}"; shift 2 ;;
    --out) OUT="${2:?}"; shift 2 ;;
    --work) WORK="${2:?}"; shift 2 ;;
    --no-toolchain-download) TC_ARGS+=(--no-toolchain-download); EMIT_ARGS+=(--no-download); shift ;;
    --no-verify) VERIFY=0; shift ;;
    -h|--help) sed -n '2,29p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) die "unknown argument: $1" ;;
  esac
done
[[ -n "${KIT}" && -n "${OUT}" ]] || die "--kit DIR and --out DIR are required"
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) ;; *) die "the kit cache is built on Windows only" ;; esac
KIT="$(cd "${KIT}" && pwd)"
[[ -f "${KIT}/game.toml" && -f "${KIT}/psxrecomp/psxrecomp_cli.py" && -f "${KIT}/VERSION" ]] || die "${KIT} is not an extracted kit"
[[ ! -e "${KIT}/kit-cache" && ! -e "${KIT}/build-recompiler" ]] || die "${KIT} already holds a kit cache (use a kit made without one)"
VERSION="$(tr -d '\r\n' < "${KIT}/VERSION")"
TITLE_COMMIT="$(sed -n 's/^title //p' "${KIT}/KIT_MANIFEST.txt" 2>/dev/null | tr -d '\r')"
[[ -n "${TITLE_COMMIT}" ]] || die "${KIT}/KIT_MANIFEST.txt names no title commit"

PY=""
for cand in python py; do
  if command -v "${cand}" >/dev/null 2>&1 && "${cand}" -c 'import sys; sys.exit(0 if sys.version_info >= (3, 11) else 1)' 2>/dev/null; then
    PY="${cand}"; break
  fi
done
[[ -n "${PY}" ]] || die "Python 3.11+ is required"

OWN_WORK=0
if [[ -z "${WORK}" ]]; then
  WORK="$(mktemp -d "${TMPDIR:-/tmp}/sf3-kit-cache.XXXXXX")"; OWN_WORK=1
fi
cleanup() { [[ "${OWN_WORK}" -eq 1 ]] && rm -rf "${WORK}"; return 0; }
trap cleanup EXIT
mkdir -p "${OUT}"
OUT="$(cd "${OUT}" && pwd)"
CACHE="${OUT}/kit-cache/ccache"

copy_kit() {
  rm -rf "$1" && mkdir -p "$1"
  cp -r "${KIT}/." "$1/"
  [[ ! -e "$1/generated" ]] || die "the kit has a generated/ directory"
  if ls "$1"/psxrecomp/generated/SCPH* >/dev/null 2>&1; then die "the kit has retail BIOS C"; fi
}

# Stub game C and SCPH-1001 C: comments and three declarations, no code. They make configure take the same path as a
# player's tree (game C linked, native spans, overlay dispatch, both BIOS backends), so every framework object gets the
# same flags. They are never compiled.
write_stubs() {
  local s="$1"
  mkdir -p "${s}/generated" "${s}/psxrecomp/generated"
  printf '/* kit-cache stub: no game code */\nint psx_game_text_native_ok(unsigned a);\nint psx_game_text_native_ok_full(unsigned a);\nunsigned psx_game_source_page_crc32(unsigned p);\n' \
    > "${s}/generated/${GAME_STEM}_dispatch.c"
  printf '/* kit-cache stub: no game code; psx_native_span.h */\n' > "${s}/generated/${GAME_STEM}_full_0.c"
  printf '/* kit-cache stub: no game code */\n' > "${s}/generated/overlays_static.c"
  printf '/* kit-cache stub: no BIOS code */\n' > "${s}/psxrecomp/generated/SCPH1001_full.c"
  printf '/* kit-cache stub: no BIOS code; SCPH1001_psx_bios_backend */\n' > "${s}/psxrecomp/generated/SCPH1001_dispatch.c"
}

# Configure exactly like a player (psxrecomp_cli.py rebuild, kit flavor), building only a small target; then the
# framework objects with ninja. Prints the object count.
configure_and_build() {
  local s="$1" seed="$2" log="$3"
  (cd "${s}" && "${PY}" psxrecomp/psxrecomp_cli.py rebuild --config game.toml --project-root . \
      --build-dir build-release --exe-basename SyphonFilter3_Recompiled --no-pgo "${TC_ARGS[@]}" \
      --target psx-runtime_mod_catalog_stage --no-product "${FLAVOR[@]}" "--cmake-extra=-DPSX_GAME_VERSION=${VERSION}" \
      "--cmake-extra=-DPSXRECOMP_CCACHE_SEED_DIR=${seed}" --cmake-extra=-DPSXRECOMP_CCACHE_SEED_STATS=ON) >> "${log}" 2>&1 || { tail -40 "${log}" >&2; die "configure failed (${log})"; }
  grep -q "psxrecomp: ccache seed" "${log}" || die "configure did not enable the ccache seed (${log})"
  grep -q "linking generated game C (full runtime)" "${log}" || die "configure did not take the game-C path (${log})"
  local linked
  linked="$(grep -o 'BIOS backends linked: [^[:space:]]*' "${log}" | tail -1 | sed 's/BIOS backends linked: //')"
  [[ "${linked}" == "OpenBIOS;SCPH1001" || "${linked}" == "SCPH1001;OpenBIOS" ]] \
    || die "configure linked BIOS backends '${linked}', expected OpenBIOS and SCPH1001 (${log})"
  # Every compiled object except the game's and SCPH-1001's (stubs), and those of sources that expand __DATE__,
  # __TIME__ or __TIMESTAMP__ (crash_trace.c's build id): they differ each build, so the cache never holds them.
  local list="${s}/kit-cache-objects.txt" timed=()
  local f
  while IFS= read -r f; do timed+=(-e "/${f#./}.obj\$"); done < <(cd "${s}" && grep -rlE "__(DATE|TIME|TIMESTAMP)__" \
      --include='*.c' --include='*.cc' --include='*.cpp' --include='*.cxx' --exclude-dir=build-release . || true)
  ninja -C "${s}/build-release" -t targets all | sed -n 's/^\([^:]*\.obj\): .*_COMPILER__.*/\1/p' \
    | grep -v -e "^CMakeFiles/psx-runtime.dir/generated/" -e "SCPH1001" "${timed[@]}" | sort -u > "${list}"
  [[ -s "${list}" ]] || die "no objects to build"
  (cd "${s}/build-release" && xargs -a "${list}" -n 100 ninja) >> "${log}" 2>&1 || { tail -40 "${log}" >&2; die "object build failed (${log})"; }
  wc -l < "${list}" | tr -d ' '
}

# The ccache that configure found and filled the cache with (CMakeCache.txt's CCACHE_PROGRAM). On a CI runner it is
# the portable toolchain's, which is not on PATH there, so a bare "ccache" is not found. Set once, after the first
# configure, by find_ccache (not in a subshell, so its die stops the script).
CCACHE_BIN=""
find_ccache() {
  CCACHE_BIN="$(sed -n 's/^CCACHE_PROGRAM:FILEPATH=//p' "${SRC}/build-release/CMakeCache.txt" 2>/dev/null | tr -d '\r')"
  [[ -n "${CCACHE_BIN}" && -x "${CCACHE_BIN}" ]] || CCACHE_BIN="$(command -v ccache || true)"
  [[ -n "${CCACHE_BIN}" ]] || die "no ccache: none in ${SRC}/build-release/CMakeCache.txt and none on PATH"
}
ccache_stat() {  # ccache_stat DIR KEY -> number
  CCACHE_DIR="$1" "${CCACHE_BIN}" --print-stats | awk -v k="$2" '$1 == k {print $2}'
}

SRC="${WORK}/src"
echo "[kit-cache] copying the kit (v${VERSION}, title ${TITLE_COMMIT})"
copy_kit "${SRC}"

echo "[kit-cache] building the emitters"
LOG="${WORK}/kit-cache-build.log"; : > "${LOG}"
(cd "${SRC}" && "${PY}" psxrecomp/psxrecomp_cli.py ensure-emitters --project-root . "${EMIT_ARGS[@]}") >> "${LOG}" 2>&1 \
  || { tail -40 "${LOG}" >&2; die "emitter build failed (${LOG})"; }
rm -rf "${OUT}/build-recompiler"
(cd "${SRC}" && "${PY}" psxrecomp/psxrecomp_cli.py stage-emitters --project-root . \
    --from psxrecomp/recompiler/build --out "${OUT}/build-recompiler") >> "${LOG}" 2>&1 \
  || { tail -20 "${LOG}" >&2; die "stage-emitters failed"; }
DIGEST="$(tr -d '\r\n' < "${OUT}/build-recompiler/psxrecomp-emitters.srcstamp")"

echo "[kit-cache] generating OpenBIOS C (bundled openbios.bin)"
(cd "${SRC}" && "${PY}" - <<'PYEOF'
import sys
from pathlib import Path
sys.path.insert(0, 'psxrecomp')
import psxrecomp_cli as cli
cli.regen_bios_profile(Path('.').resolve(), 'bios/OpenBIOS.toml', progress=cli.ProgressReporter())
PYEOF
) >> "${LOG}" 2>&1 || { tail -20 "${LOG}" >&2; die "OpenBIOS generation failed"; }

echo "[kit-cache] compiling framework objects into ${CACHE}"
write_stubs "${SRC}"
rm -rf "${OUT}/kit-cache"; mkdir -p "${CACHE}"
NOBJ="$(configure_and_build "${SRC}" "${CACHE}" "${LOG}")"
find_ccache
MISSES="$(ccache_stat "${CACHE}" cache_miss)"
[[ "${MISSES:-0}" -gt 0 ]] || die "nothing was compiled into the cache"
[[ "${MISSES}" -le "${NOBJ}" ]] || die "cache holds ${MISSES} compiles for ${NOBJ} objects: something else was compiled"
echo "[kit-cache] ${NOBJ} objects, ${MISSES} cache entries"

HITS="not run"
if [[ "${VERIFY}" -eq 1 ]]; then
  echo "[kit-cache] verifying from another folder"
  V2="${WORK}/verify/another-folder"
  copy_kit "${V2}"
  cp -r "${SRC}/psxrecomp/generated/." "${V2}/psxrecomp/generated/"
  write_stubs "${V2}"
  mkdir -p "${V2}/build-recompiler"; cp -r "${OUT}/build-recompiler/." "${V2}/build-recompiler/"
  cp -r "${OUT}/kit-cache" "${WORK}/verify/kit-cache"
  VLOG="${WORK}/kit-cache-verify.log"; : > "${VLOG}"
  CCACHE_DIR="${WORK}/verify/kit-cache/ccache" "${CCACHE_BIN}" -z >/dev/null
  configure_and_build "${V2}" "${WORK}/verify/kit-cache/ccache" "${VLOG}" >/dev/null
  HITS="$(ccache_stat "${WORK}/verify/kit-cache/ccache" direct_cache_hit)"
  VMISS="$(ccache_stat "${WORK}/verify/kit-cache/ccache" cache_miss)"
  echo "[kit-cache] verify: ${HITS} hits, ${VMISS} misses"
  [[ "${VMISS:-0}" -eq 0 ]] || die "${VMISS} objects missed the cache from another folder (${VLOG})"
  # The staged emitters must look current to a fresh copy of the kit.
  (cd "${V2}" && "${PY}" -c "
import sys; sys.path.insert(0, 'psxrecomp'); from pathlib import Path; import psxrecomp_cli as c
sys.exit(0 if c._staged_emitters(Path('.').resolve()) else 1)") || die "staged emitters do not match a fresh copy of the kit"
fi

CCACHE_DIR="${CACHE}" "${CCACHE_BIN}" -z >/dev/null
{
  echo "kit_cache=1"
  echo "version=${VERSION}"
  echo "title_commit=${TITLE_COMMIT}"
  echo "emitters_digest=${DIGEST}"
  echo "objects=${NOBJ}"
  echo "cache_entries=${MISSES}"
  echo "verify_hits=${HITS}"
} > "${OUT}/KIT_CACHE_BUILD.txt"
echo "[kit-cache] done: ${OUT} ($(du -sh "${OUT}/kit-cache" | cut -f1) cache)"
