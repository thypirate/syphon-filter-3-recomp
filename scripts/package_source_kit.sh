#!/usr/bin/env bash
# Assemble a self-build kit: the tagged sources plus a script that builds the
# game on the player's machine from the player's own disc.
#
#   scripts/package_source_kit.sh --platform windows-x64|linux-x64|macos-universal \
#       [--version X.Y.Z] [--out-dir dist] [--deps-cache DIR] [--no-vendor] [--allow-moved-submodules] \
#       [--setup-host DIR | --no-setup-host] [--kit-cache DIR] [--allow-dirty]
#
# Writes dist/SyphonFilter3-v<version>-<platform>-build-kit.{zip|tar.gz} (one folder, SyphonFilter3-<version>/)
# and a .sha256 beside it.
#
# Why a kit and not the game: the recompiled game C is derived from the disc, so this repo never commits
# generated/ (see .gitignore and CLAUDE.md) and CI has no disc. Without that C, CI cannot link the game. The
# framework's prebuilt release path (psxrecomp/docs/ci/BUNDLED_RELEASES.md) requires committed generated/; its
# GUI self-build wizard is not used here (recomp-ui ships only as the player launcher). What CI can ship is the source and the
# framework's headless contract (psxrecomp/docs/LOCAL_CODEGEN_SDK.md: psxrecomp_cli.py generate + rebuild),
# driven by packaging/kit/. The compiled game is built where the disc is.
#
# What can ship: only files COMMITTED at HEAD, taken with `git archive` from this repo and from every submodule
# at the commit this repo pins. Untracked files (generated/, disc/, bios/, saves/, evidence/, analysis/, build
# trees, zips) cannot enter the kit, whatever is on disk. The tracked-file and staged-tree gates below refuse
# the kit anyway if a disc image, BIOS dump, memory card or generated game C ever gets committed.
#
# --no-vendor skips tools/ci/vendor_deps.sh (SDL3, zlib and libwebp archives into psxrecomp/third_party/; on
# windows-x64 also the overlay toolchain's python.org embeddable zip and TinyCC zip). With them vendored the player's
# build needs no download beyond the portable toolchain.
#
# --setup-host DIR (windows-x64, required there unless --no-setup-host): the setup launcher that
# scripts/build_setup_host.sh wrote to DIR. It goes in the kit root as SyphonFilter3.exe, with its
# assets/, mods/bundled/ and bios/ (OpenBIOS only). It holds no game or retail BIOS code; DIR/SETUP_HOST_BUILD.txt
# must say so, match --version and match the exe's SHA-256, or the kit is refused.
#
# --allow-dirty (local tests only, never for a release): the kit holds this checkout's working copy, every tracked
# file plus every new file that is not ignored, taken through a temporary index (the real index, branch and history
# are not touched). KIT_MANIFEST.txt then names the title as <HEAD>+worktree-<tree>. The gates below apply as usual.
# The top-level submodule pins come from that same tree, so an uncommitted pin bump (a submodule checked out at
# another commit) is packed and recorded; each submodule is still archived at a commit, never its uncommitted edits.
#
# --kit-cache DIR (windows-x64, optional): what scripts/build_kit_cache.sh wrote to DIR from a kit of this same commit
# made with --no-setup-host: build-recompiler/ (prebuilt emitters, stamped with the framework sources' digest) and
# kit-cache/ccache/ (the framework objects, compiled with the kit's flags). They make the player's first build compile
# little more than the game C. Neither holds game or retail BIOS code. DIR/KIT_CACHE_BUILD.txt must match --version
# and HEAD and record a passed verification, and the staged framework must match the emitters' stamp, or the kit is
# refused.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PLATFORM=""
VERSION=""
OUT_DIR="${ROOT}/dist"
DEPS_CACHE=""
VENDOR=1
ALLOW_MOVED=0
SETUP_HOST=""
NO_SETUP_HOST=0
KIT_CACHE=""
ALLOW_DIRTY=0
PRODUCT="SyphonFilter3"
# Pinned archives the runtime build would otherwise download (psxrecomp/third_party/deps.manifest).
VENDOR_DEPS=(SDL3 psx_zlib psx_libwebp)

die() { echo "package_source_kit: error: $*" >&2; exit 1; }

while [[ $# -gt 0 ]]; do
  case "$1" in
    --platform) PLATFORM="${2:?}"; shift 2 ;;
    --version) VERSION="${2:?}"; shift 2 ;;
    --out-dir) OUT_DIR="${2:?}"; shift 2 ;;
    --deps-cache) DEPS_CACHE="${2:?}"; shift 2 ;;
    --no-vendor) VENDOR=0; shift ;;
    --allow-moved-submodules) ALLOW_MOVED=1; shift ;;
    --setup-host) SETUP_HOST="${2:?}"; shift 2 ;;
    --no-setup-host) NO_SETUP_HOST=1; shift ;;
    --kit-cache) KIT_CACHE="${2:?}"; shift 2 ;;
    --allow-dirty) ALLOW_DIRTY=1; shift ;;
    -h|--help) sed -n '2,43p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) die "unknown argument: $1" ;;
  esac
done

case "${PLATFORM}" in
  windows-x64|macos-universal) ARCHIVE_KIND=zip ;;
  linux-x64) ARCHIVE_KIND=tar.gz ;;
  *) die "--platform must be windows-x64, linux-x64 or macos-universal" ;;
esac
SETUP_EXE="SyphonFilter3.exe"
if [[ "${PLATFORM}" == windows-x64 ]]; then
  if [[ -z "${SETUP_HOST}" && "${NO_SETUP_HOST}" -eq 0 ]]; then
    die "windows-x64 needs --setup-host DIR (scripts/build_setup_host.sh --out DIR), or --no-setup-host"
  fi
elif [[ -n "${SETUP_HOST}" ]]; then
  die "--setup-host is for windows-x64 only"
fi
[[ -z "${KIT_CACHE}" || "${PLATFORM}" == windows-x64 ]] || die "--kit-cache is for windows-x64 only"
# Windows only: the overlay toolchain the build stages beside the game (release_stage.py stage_toolchain) unpacks
# python.org's embeddable Python and TinyCC's win64 zip. Vendored, the player's build stages it with no network;
# without them an offline build left every overlay outside the shipped cache interpreted. Linux and macOS stage a
# different interpreter (python-build-standalone), not these zips.
if [[ "${PLATFORM}" == windows-x64 ]]; then VENDOR_DEPS+=(psx_python_embed_win64 psx_tcc_win64); fi
# Default: the VERSION file, the only version source (docs/RELEASING.md, "Versions").
[[ -n "${VERSION}" ]] || VERSION="$(tr -d '[:space:]' < "${ROOT}/VERSION" 2>/dev/null || true)"
VERSION="${VERSION#v}"
[[ "${VERSION}" =~ ^[0-9]+\.[0-9]+\.[0-9]+([.+-][A-Za-z0-9.+-]*)?$ ]] || die "--version must be X.Y.Z (got '${VERSION}')"

cd "${ROOT}"
# Absolute (relative to the repo root): the archive is written from inside the work folder (cd), where a
# relative --out-dir such as the workflow's "dist" would name a folder that does not exist.
mkdir -p "${OUT_DIR}"
OUT_DIR="$(cd "${OUT_DIR}" && pwd)"
git rev-parse --verify -q HEAD >/dev/null || die "${ROOT} is not a git checkout"
[[ -f psxrecomp/runtime/runtime.cmake ]] || die "psxrecomp submodule missing: git submodule update --init --recursive"
# REV: what the kit holds. HEAD, or with --allow-dirty a tree of the working copy written through a temporary index.
REV="HEAD"
TITLE_ID="$(git rev-parse HEAD)"
if [[ "${ALLOW_DIRTY}" == 1 ]]; then
  TMP_INDEX="$(mktemp)"; rm -f "${TMP_INDEX}"   # an empty file is not a valid index
  GIT_INDEX_FILE="${TMP_INDEX}" git read-tree HEAD
  GIT_INDEX_FILE="${TMP_INDEX}" git add -A -- .
  REV="$(GIT_INDEX_FILE="${TMP_INDEX}" git write-tree)"
  rm -f "${TMP_INDEX}"
  TITLE_ID="${TITLE_ID}+worktree-${REV:0:12}"
  echo "package_source_kit: warning: --allow-dirty: the kit holds the working copy (${TITLE_ID}); local tests only" >&2
elif ! git diff --quiet HEAD -- 2>/dev/null; then
  echo "package_source_kit: note: uncommitted changes are NOT part of the kit (it is built from HEAD)" >&2
fi

# --- Submodules: archive each at the commit the parent pins, never a moved checkout. ---
# pin_of SM: the commit the kit archives for submodule SM. A top-level submodule's pin comes from REV, the tree the kit
# packs: HEAD, or with --allow-dirty the working copy's tree, whose gitlink is the commit checked out (so an uncommitted
# pin bump is packed, not the old pin). A nested submodule's pin comes from its parent submodule's HEAD, which the
# check below holds at the parent's own pin; the parent is archived from a commit, never its working copy.
pin_of() {
  local parent
  parent="$(dirname "$1")"
  if [[ "${parent}" == "." ]]; then
    git -C "${ROOT}" ls-tree "${REV}" -- "$1" | awk '{print $3}'
  else
    git -C "${ROOT}/${parent}" ls-tree HEAD -- "$(basename "$1")" | awk '{print $3}'
  fi
}
SUBMODULES=()
while IFS= read -r sm; do
  [[ -n "${sm}" ]] && SUBMODULES+=("${sm}")
done < <(git submodule foreach --recursive --quiet 'printf "%s\n" "$displaypath"')
[[ " ${SUBMODULES[*]} " == *" psxrecomp "* ]] || die "psxrecomp is not an initialised submodule"
for sm in "${SUBMODULES[@]}"; do
  pinned="$(pin_of "${sm}")"
  actual="$(git -C "${ROOT}/${sm}" rev-parse HEAD)"
  pin_src="HEAD"
  [[ "${ALLOW_DIRTY}" == 1 && "$(dirname "${sm}")" == "." ]] && pin_src="the working copy"
  if [[ "${pinned}" != "${actual}" ]]; then
    if [[ "${ALLOW_MOVED}" == 1 ]]; then
      echo "package_source_kit: warning: ${sm} is at ${actual}, pinned ${pinned}; archiving the pin" >&2
    else
      die "${sm} is checked out at ${actual} but ${pin_src} pins ${pinned} (git submodule update --recursive)"
    fi
  fi
done

# --- Gate 1: nothing disc-derived or proprietary may be COMMITTED in the title repo. ---
TRACKED_BAD="$(git ls-tree -r --name-only "${REV}" | grep -iE \
  '^(generated|disc|bios|isos|prepared_disc|saves|evidence|analysis|gameplay-recording|build[^/]*|dist|release-stage)/|^scratchpad\.md$|^plan\.md$|\.(bin|cue|iso|img|chd|ccd|sub|mcd|mcr|car|mp4|zip)$|(^|/)SCPH[^/]*$' \
  || true)"
[[ -z "${TRACKED_BAD}" ]] || die "refusing: disc-derived/private files are tracked in this repo:
${TRACKED_BAD}"

# --- Stage from git archive (committed files only). ---
KIT_NAME="${PRODUCT}-v${VERSION}-${PLATFORM}-build-kit"
# The folder inside the archive is short: on Windows, Explorer extracts X.zip into X\, the kit's deepest source
# path is ~130 characters and CMake adds object paths under the build tree, all under MAX_PATH (260).
TOP_DIR="${PRODUCT}-${VERSION}"
WORK="${OUT_DIR}/.kit-work-${PLATFORM}"
STAGE="${WORK}/${TOP_DIR}"
rm -rf "${WORK}"
mkdir -p "${STAGE}" "${OUT_DIR}"

# core.autocrlf=false: on Windows, git archive would otherwise write CRLF line endings into the kit (a CI kit,
# made on Linux, has LF), and vendor_deps.sh then reads every URL with a trailing carriage return.
git -c core.autocrlf=false archive --format=tar "${REV}" | tar -xf - -C "${STAGE}"
for sm in "${SUBMODULES[@]}"; do
  pinned="$(pin_of "${sm}")"
  mkdir -p "${STAGE}/${sm}"
  git -c core.autocrlf=false -C "${ROOT}/${sm}" archive --format=tar "${pinned}" | tar -xf - -C "${STAGE}/${sm}"
done
# The post-effect presets: the game reads shaders/ in its game root, the kit root. The shared set comes from
# port-common/ (submodule thypirate/psx-port-common); a file of the same name this repo commits in shaders/ is the
# game's own and stays.
mkdir -p "${STAGE}/shaders"
for f in "${STAGE}"/port-common/shaders/*; do
  [[ -e "${STAGE}/shaders/$(basename "${f}")" ]] || cp "${f}" "${STAGE}/shaders/"
done

# Not player inputs: this repo's CI, the framework's committed scratch cache, and the framework's synthetic
# memory-card test fixtures (kept out so the kit carries no card image of any kind).
rm -rf "${STAGE}/.github" "${STAGE}/psxrecomp/.cache"
rm -f "${STAGE}"/psxrecomp/runtime/tests/fixtures/memcards/*.mcd \
      "${STAGE}"/psxrecomp/runtime/tests/fixtures/memcards/*.mcr \
      "${STAGE}"/psxrecomp/runtime/tests/test_card_synth.mcd \
      "${STAGE}"/psxrecomp/runtime/tests/test_dir/card1.mcd

# --- Vendored dependency archives (verified against psxrecomp/third_party/deps.manifest). ---
if [[ "${VENDOR}" == 1 ]]; then
  TP="${STAGE}/psxrecomp/third_party"
  if [[ -n "${DEPS_CACHE}" && -d "${DEPS_CACHE}" ]]; then
    for f in "${DEPS_CACHE}"/*; do [[ -f "${f}" ]] && cp -f "${f}" "${TP}/"; done
  fi
  bash "${STAGE}/psxrecomp/tools/ci/vendor_deps.sh" "${VENDOR_DEPS[@]}"
  bash "${STAGE}/psxrecomp/tools/ci/vendor_deps.sh" --check "${VENDOR_DEPS[@]}"
  if [[ -n "${DEPS_CACHE}" ]]; then
    mkdir -p "${DEPS_CACHE}"
    while read -r name file _rest; do
      [[ -z "${name}" || "${name}" == \#* ]] && continue
      for want in "${VENDOR_DEPS[@]}"; do
        [[ "${name}" == "${want}" && -f "${TP}/${file}" ]] && cp -f "${TP}/${file}" "${DEPS_CACHE}/"
      done
    done < "${TP}/deps.manifest"
  fi
fi

# --- Player-facing build entry points and instructions. ---
# From the staged tree, not the working copy: the kit holds what REV holds, with its line endings (.gitattributes).
KIT_SRC="${STAGE}/packaging/kit"
[[ -f "${KIT_SRC}/BUILD_FROM_DISC.txt" ]] || die "missing ${KIT_SRC}/BUILD_FROM_DISC.txt"
case "${PLATFORM}" in
  windows-x64)
    cp "${KIT_SRC}/Build_From_Disc.cmd" "${STAGE}/Build_From_Disc.cmd"
    if [[ -n "${SETUP_HOST}" ]]; then
      INFO="${SETUP_HOST}/SETUP_HOST_BUILD.txt"
      [[ -f "${INFO}" && -f "${SETUP_HOST}/${SETUP_EXE}" ]] || die "--setup-host ${SETUP_HOST}: no ${SETUP_EXE} or SETUP_HOST_BUILD.txt"
      info() { sed -n "s/^$1=//p" "${INFO}" | tr -d '\r'; }
      [[ "$(info setup_host)" == 1 ]] || die "${INFO}: not a setup launcher build"
      [[ "$(info bios_backends)" == OpenBIOS ]] || die "${INFO}: links '$(info bios_backends)', expected OpenBIOS only"
      [[ "$(info version)" == "${VERSION}" ]] || die "${INFO}: built as v$(info version), kit is v${VERSION}"
      [[ "$(info exe_sha256)" == "$(sha256sum "${SETUP_HOST}/${SETUP_EXE}" | cut -d' ' -f1)" ]] \
        || die "${INFO}: SHA-256 does not match ${SETUP_EXE}"
      cp "${SETUP_HOST}/${SETUP_EXE}" "${STAGE}/${SETUP_EXE}"
      [[ -f "${SETUP_HOST}/psx_game_version.txt" ]] && cp "${SETUP_HOST}/psx_game_version.txt" "${STAGE}/"
      mkdir -p "${STAGE}/assets" "${STAGE}/mods" "${STAGE}/bios"
      cp -r "${SETUP_HOST}/assets/fonts" "${SETUP_HOST}/assets/img" "${STAGE}/assets/"
      cp -r "${SETUP_HOST}/mods/bundled" "${STAGE}/mods/"
      cp "${SETUP_HOST}/bios/openbios.bin" "${SETUP_HOST}/bios/OpenBIOS.LICENSE" "${STAGE}/bios/"
    fi
    if [[ -n "${KIT_CACHE}" ]]; then
      CINFO="${KIT_CACHE}/KIT_CACHE_BUILD.txt"
      [[ -f "${CINFO}" && -d "${KIT_CACHE}/build-recompiler" && -d "${KIT_CACHE}/kit-cache/ccache" ]] \
        || die "--kit-cache ${KIT_CACHE}: no KIT_CACHE_BUILD.txt, build-recompiler/ or kit-cache/ccache/"
      cinfo() { sed -n "s/^$1=//p" "${CINFO}" | tr -d '\r'; }
      [[ "$(cinfo kit_cache)" == 1 ]] || die "${CINFO}: not a kit cache build"
      [[ "$(cinfo version)" == "${VERSION}" ]] || die "${CINFO}: built for v$(cinfo version), kit is v${VERSION}"
      [[ "$(cinfo title_commit)" == "${TITLE_ID}" ]] || die "${CINFO}: built from $(cinfo title_commit), kit is ${TITLE_ID}"
      [[ "$(cinfo verify_hits)" =~ ^[0-9]+$ ]] || die "${CINFO}: the cache was not verified (build_kit_cache.sh without --no-verify)"
      cp -r "${KIT_CACHE}/build-recompiler" "${STAGE}/build-recompiler"
      mkdir -p "${STAGE}/kit-cache"
      cp -r "${KIT_CACHE}/kit-cache/ccache" "${STAGE}/kit-cache/ccache"
      # The emitters are only used while the kit's framework sources match their stamp; a mismatch here means the
      # cache was built from another tree, and every player would rebuild the emitters anyway.
      # Run each candidate: on Windows a bare python3 can be the Microsoft Store stub, which exists and fails.
      KPY=""
      for cand in python3 python py; do
        if command -v "${cand}" >/dev/null 2>&1 && "${cand}" -c 'import sys; sys.exit(0 if sys.version_info >= (3, 9) else 1)' 2>/dev/null; then
          KPY="${cand}"; break
        fi
      done
      [[ -n "${KPY}" ]] || die "--kit-cache needs Python 3.9+ to check the emitters' stamp"
      STAGE_DIGEST="$("${KPY}" -c "import sys; sys.path.insert(0, sys.argv[1] + '/psxrecomp'); from pathlib import Path; import psxrecomp_cli as c; print(c.emitter_source_digest(Path(sys.argv[1])))" "${STAGE}")"
      [[ "${STAGE_DIGEST}" == "$(cinfo emitters_digest)" ]] \
        || die "${CINFO}: emitters were built from other framework sources (${STAGE_DIGEST:0:16} staged, $(cinfo emitters_digest | cut -c1-16) stamped)"
      [[ "$(tr -d '\r\n' < "${STAGE}/build-recompiler/psxrecomp-emitters.srcstamp")" == "${STAGE_DIGEST}" ]] \
        || die "build-recompiler/psxrecomp-emitters.srcstamp does not match KIT_CACHE_BUILD.txt"
    fi
    ;;
  linux-x64|macos-universal)
    cp "${KIT_SRC}/build_from_disc.sh" "${STAGE}/build_from_disc.sh"
    # play.sh is the start program in recomplauncher.json: it must be in the download, so it builds on first start.
    cp "${KIT_SRC}/play.sh" "${STAGE}/play.sh"
    chmod 755 "${STAGE}/build_from_disc.sh" "${STAGE}/play.sh"
    ;;
esac
sed -e "s/@VERSION@/${VERSION}/g" -e "s/@PLATFORM@/${PLATFORM}/g" \
  "${KIT_SRC}/BUILD_FROM_DISC.txt" > "${STAGE}/BUILD_FROM_DISC.txt"
if [[ "${PLATFORM}" == windows-x64 ]]; then
  # Notepad-friendly line endings for the one file Windows players open first.
  awk '{ sub(/\r$/, ""); printf "%s\r\n", $0 }' "${STAGE}/BUILD_FROM_DISC.txt" > "${STAGE}/BUILD_FROM_DISC.txt.crlf"
  mv "${STAGE}/BUILD_FROM_DISC.txt.crlf" "${STAGE}/BUILD_FROM_DISC.txt"
fi
printf '%s\n' "${VERSION}" > "${STAGE}/VERSION"
{
  echo "${PRODUCT} build kit v${VERSION} (${PLATFORM})"
  echo "title ${TITLE_ID}"
  for sm in "${SUBMODULES[@]}"; do
    echo "${sm} $(pin_of "${sm}")"
  done
  echo "contains: sources committed at the commits above; no game data, no generated game C, no BIOS dump"
  if [[ -n "${KIT_CACHE}" ]]; then
    echo "prebuilt: build-recompiler/ (emitters, framework sources $(cinfo emitters_digest | cut -c1-16)) and" \
         "kit-cache/ccache/ ($(cinfo objects) framework objects; no game C, no retail BIOS)"
  fi
  if [[ -n "${SETUP_HOST}" ]]; then
    echo "setup launcher: ${SETUP_EXE} sha256 $(info exe_sha256), built from $(info source_commit)" \
         "(no game C, OpenBIOS only)"
  fi
} > "${STAGE}/KIT_MANIFEST.txt"

# --- Gate 2: the staged tree, whatever produced it. ---
STAGED_BAD="$(cd "${STAGE}" && find . -type f | sed 's|^\./||' | grep -iE \
  '^(generated|disc|bios|saves|evidence|analysis|prepared_disc|gameplay-recording)/|\.(cue|iso|img|chd|ccd|sub|mcd|mcr|car|mp4)$|(^|/)SCPH[^/]*\.(bin|c|h)$|(^|/)SCPH[0-9]*_(full|dispatch)[^/]*\.c$|_full_[0-9]+\.c$|(^|/)overlays_static[^/]*\.c$' \
  | grep -vxE 'bios/(openbios\.bin|OpenBIOS\.LICENSE)' || true)"
# The setup launcher's OpenBIOS copy (bios/) is the only bios/ content allowed at the kit root.
STAGED_BIN="$(cd "${STAGE}" && find . -type f -iname '*.bin' | sed 's|^\./||' | grep -vxE '(psxrecomp/)?bios/openbios\.bin' || true)"
if [[ -n "${STAGED_BAD}${STAGED_BIN}" ]]; then
  die "refusing to package: staged kit holds disc/BIOS/card/generated content:
${STAGED_BAD}
${STAGED_BIN}"
fi
for f in LICENSE LICENSE-PolyForm.md psxrecomp/LICENSE psxrecomp/PERMISSIONS.md port-common/LICENSE; do
  [[ -f "${STAGE}/${f}" ]] || die "staged kit is incomplete: no ${f}"
done
[[ ! -e "${STAGE}/generated" ]] || die "staged kit has a generated/ directory"
[[ -f "${STAGE}/psxrecomp/psxrecomp_cli.py" && -f "${STAGE}/game.toml" && -f "${STAGE}/CMakeLists.txt" ]] \
  || die "staged kit is incomplete (psxrecomp_cli.py, game.toml or CMakeLists.txt missing)"
# What the game reads beside it: the post shaders game.toml names (from port-common/, above) and the step that
# stages them.
for f in shaders/polish.pfx shaders/vivid.pfx port-common/cmake/stage_shaders.cmake; do
  [[ -e "${STAGE}/${f}" ]] || die "staged kit is incomplete: no ${f}"
done

# --- Archive. ---
EPOCH="$(git log -1 --format=%ct HEAD)"
export SOURCE_DATE_EPOCH="${EPOCH}"
case "${ARCHIVE_KIND}" in
  zip)
    ARCHIVE="${OUT_DIR}/${KIT_NAME}.zip"
    rm -f "${ARCHIVE}"
    # No -y: symlinks are stored as the files they point to (Windows extractors mishandle links).
    if command -v zip >/dev/null 2>&1; then
      (cd "${WORK}" && zip -qr -X "${ARCHIVE}" "${TOP_DIR}")
    else
      # Git Bash on Windows has unzip but no zip: use 7-Zip there (a local kit for the owner's test).
      SEVENZIP="$(command -v 7z || true)"
      [[ -z "${SEVENZIP}" && -x "/c/Program Files/7-Zip/7z.exe" ]] && SEVENZIP="/c/Program Files/7-Zip/7z.exe"
      [[ -n "${SEVENZIP}" ]] || die "no zip or 7z to build ${ARCHIVE}"
      (cd "${WORK}" && "${SEVENZIP}" a -tzip -bso0 -bsp0 "${ARCHIVE}" "${TOP_DIR}")
    fi
    # Test the archive. GitHub's Windows runner has 7z but no unzip.
    if command -v unzip >/dev/null 2>&1; then
      unzip -tq "${ARCHIVE}" >/dev/null
    else
      TESTER="${SEVENZIP:-$(command -v 7z || true)}"
      [[ -z "${TESTER}" && -x "/c/Program Files/7-Zip/7z.exe" ]] && TESTER="/c/Program Files/7-Zip/7z.exe"
      [[ -n "${TESTER}" ]] || die "no unzip or 7z to test ${ARCHIVE}"
      "${TESTER}" t -bso0 -bsp0 "${ARCHIVE}"
    fi
    ;;
  tar.gz)
    ARCHIVE="${OUT_DIR}/${KIT_NAME}.tar.gz"
    rm -f "${ARCHIVE}"
    if tar --version 2>/dev/null | grep -q 'GNU tar'; then
      (cd "${WORK}" && tar --sort=name --owner=0 --group=0 --numeric-owner --mtime="@${EPOCH}" \
        -czf "${ARCHIVE}" "${TOP_DIR}")
    else
      (cd "${WORK}" && tar --uid 0 --gid 0 -czf "${ARCHIVE}" "${TOP_DIR}")
    fi
    tar -tzf "${ARCHIVE}" >/dev/null
    ;;
esac
(
  cd "${OUT_DIR}"
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$(basename "${ARCHIVE}")" > "$(basename "${ARCHIVE}").sha256"
  else
    shasum -a 256 "$(basename "${ARCHIVE}")" > "$(basename "${ARCHIVE}").sha256"
  fi
)
rm -rf "${WORK}"
ls -la "${ARCHIVE}" "${ARCHIVE}.sha256"
