#!/usr/bin/env bash
# Assemble the Windows x64 package from a Windows build (see CLAUDE.md "Windows build"): native llvm-mingw
# (build-win-pgxp) or the macOS MinGW cross-build (build-windows).
#
#   scripts/package_windows.sh [build-dir] [package-dir] [zip]
#   defaults: build-windows  build-windows-x64  SyphonFilter3-Windows-x64.zip
#
# Copies the exe and its staged runtime files (game.toml, game_options.toml, assets/, bios/, mods/bundled/), the
# licences, shaders/ (port-common's post-effect presets, polish.pfx the default) and packaging/windows/
# (HOW_TO_RUN.txt and config.ini with the save-state hotkeys; players start the exe, no scripts), writes VERSION.txt with the source revisions,
# rebuilds the zip and checks that the exe imports only system DLLs. Refuses an exe that links a recompiled retail
# BIOS, a build whose bios/ holds anything but OpenBIOS, and an exe that holds bytes of the disc or a retail BIOS
# (port-common/tools/audit_exe.py; needs disc/ and a python with numpy).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/${1:-build-windows}"
PKG="$ROOT/${2:-build-windows-x64}"
ZIP="$ROOT/${3:-SyphonFilter3-Windows-x64.zip}"
EXE="$BUILD/SyphonFilter3_Recompiled.exe"
[[ -f "$EXE" ]] || { echo "no $EXE; build it first" >&2; exit 1; }

# Only the redistributable OpenBIOS may ship. The framework links a recompiled retail BIOS (SCPH1001 and the like)
# whenever its generated C exists in psxrecomp/generated/; that code is derived from Sony's BIOS, and v0.4.8 shipped
# with it by mistake. Each linked BIOS leaves a <stem>_psx_bios_backend symbol. If OpenBIOS's symbol is missing too,
# the names were stripped and nothing can be verified, so refuse as well. Players' own BIOS is recompiled on their
# machine at first start instead.
backends=$(grep -a -o -E '[A-Za-z0-9_]+_psx_bios_backend' "$EXE" | sort -u || true)
retail=$(grep -v -x 'OpenBIOS_psx_bios_backend' <<<"$backends" | grep . || true)
if [[ -n "$retail" ]] || grep -a -q -E 'SCPH[0-9]+_func_' "$EXE"; then
    echo "refusing to package: $EXE links a recompiled retail BIOS (${retail//$'\n'/ })." >&2
    echo "Move psxrecomp/generated/<stem>_full.c and <stem>_dispatch.c aside (or build from a clean worktree) and rebuild." >&2
    exit 1
fi
if ! grep -q -x 'OpenBIOS_psx_bios_backend' <<<"$backends"; then
    echo "refusing to package: cannot tell which BIOS backends $EXE links (symbol names stripped?)." >&2
    exit 1
fi
bad_bios=$(cd "$BUILD/bios" && find . -type f ! -name openbios.bin ! -name OpenBIOS.LICENSE | sed 's|^\./||')
if [[ -n "$bad_bios" ]]; then
    echo "refusing to package: $BUILD/bios holds files other than OpenBIOS: ${bad_bios//$'\n'/ }" >&2
    exit 1
fi

# The exe may carry the game only as code compiled from translated C, never as the disc's own bytes (a raw EXE or
# overlay image, a table copied verbatim) nor a retail BIOS's. port-common/tools/audit_exe.py compares every
# 32-byte run of the exe with the disc's data sectors and the BIOS dumps in bios/ (about a minute). It needs numpy: the venv of
# this checkout, or of the main checkout when this is a worktree (publish_test_build.sh), or a python that has it.
DISC_BIN="${SF3_DISC_BIN:-$ROOT/disc/Syphon Filter 3 (USA).bin}"
[[ -f "$DISC_BIN" ]] || { echo "refusing to package: no $DISC_BIN to audit the exe against (set SF3_DISC_BIN)" >&2; exit 1; }
MAIN="$(cd "$(git -C "$ROOT" rev-parse --path-format=absolute --git-common-dir)/.." && pwd)"
AUDIT_PY=""
for py in "$ROOT/build-win-tools/venv/Scripts/python.exe" "$MAIN/build-win-tools/venv/Scripts/python.exe" python3 python; do
    if "$py" -I -c "import numpy" >/dev/null 2>&1; then AUDIT_PY="$py"; break; fi
done
[[ -n "$AUDIT_PY" ]] || { echo "refusing to package: no python with numpy to audit the exe (see CLAUDE.md, build-win-tools/venv)" >&2; exit 1; }
against=()
while IFS= read -r -d '' f; do against+=(--against "$f"); done < <(
    find "$ROOT/bios" -maxdepth 1 -type f ! -iname openbios.bin ! -iname '*.license' -print0 2>/dev/null)
if ! "$AUDIT_PY" -I "$ROOT/port-common/tools/audit_exe.py" "$EXE" --disc "$DISC_BIN" "${against[@]}"; then
    echo "refusing to package: $EXE holds bytes of the disc or a retail BIOS (listed above)." >&2
    exit 1
fi

rm -rf "$PKG"
mkdir -p "$PKG/mods"
cp "$EXE" "$BUILD/game.toml" "$BUILD/game_options.toml" "$PKG/"
cp -R "$BUILD/assets" "$BUILD/bios" "$PKG/"
cp -R "$BUILD/mods/bundled" "$PKG/mods/"
cp "$ROOT/packaging/windows/HOW_TO_RUN.txt" "$ROOT/packaging/windows/config.ini" "$PKG/"
# The post-effect presets: port-common/shaders, this port's own shaders/ (if any) over them, as the build stages them.
"${CMAKE:-cmake}" -DPSX_SHADERS_DEST="$PKG/shaders" -DPSX_PORT_SHADERS="$ROOT/shaders" \
    -P "$ROOT/port-common/cmake/stage_shaders.cmake"
for f in LICENSE PERMISSIONS.md THIRD_PARTY_ATTRIBUTION.md; do
    if [[ -f "$ROOT/psxrecomp/$f" ]]; then cp "$ROOT/psxrecomp/$f" "$PKG/"; fi
done
# Notices of the third-party code compiled into the exe (SMAA, stb_image, toml11, ...): their licences ask that
# copies of the program carry them.
if compgen -G "$ROOT/psxrecomp/runtime/licenses/*" >/dev/null; then
    mkdir -p "$PKG/licenses" && cp "$ROOT"/psxrecomp/runtime/licenses/* "$PKG/licenses/"
fi
# The zip's root LICENSE is PSXRecomp's (the build is noncommercial); this port's own licences go next to the notices.
mkdir -p "$PKG/licenses"
cp "$ROOT/LICENSE" "$PKG/licenses/port-LICENSE-MIT.txt"
cp "$ROOT/LICENSE-PolyForm.md" "$PKG/licenses/port-LICENSE-PolyForm.md"
{
    [[ -n "${SF3_VERSION:-}" ]] && echo "SyphonFilter3 Recompiled $SF3_VERSION"
    echo "syphon-filter-3-recomp $(git -C "$ROOT" rev-parse --short HEAD)$(git -C "$ROOT" diff --quiet || echo '+local changes')"
    echo "psxrecomp $(git -C "$ROOT/psxrecomp" rev-parse --short HEAD)$(git -C "$ROOT/psxrecomp" diff --quiet || echo '+local changes')"
    echo "PGXP flavor: $(grep -q '^SF3_PGXP:BOOL=ON' "$BUILD/CMakeCache.txt" && echo yes || echo no)"
    echo "built $(date -u +%Y-%m-%dT%H:%MZ) with $(x86_64-w64-mingw32-gcc --version | head -1)"
} > "$PKG/VERSION.txt"

# Only Windows system DLLs and the UCRT may be imported; anything else would need bundling.
extra=$(x86_64-w64-mingw32-objdump -p "$EXE" | awk '/DLL Name:/ {print $3}' | grep -viE \
    '^(api-ms-win-.*|kernel32|user32|gdi32|advapi32|shell32|ole32|oleaut32|winmm|ws2_32|imm32|setupapi|version|opengl32|bcrypt|comdlg32|dbghelp|dwmapi|uxtheme|hid|cfgmgr32|xinput1_4|d2d1|dwrite)\.dll$' || true)
if [[ -n "$extra" ]]; then echo "exe imports non-system DLLs: $extra" >&2; exit 1; fi

rm -f "$ZIP"
# Git Bash on Windows has unzip but no zip; use 7-Zip there.
SEVENZIP="$(command -v 7z || true)"
[[ -z "$SEVENZIP" && -x "/c/Program Files/7-Zip/7z.exe" ]] && SEVENZIP="/c/Program Files/7-Zip/7z.exe"
if command -v zip >/dev/null; then
    (cd "$(dirname "$PKG")" && zip -qr -X "$ZIP" "$(basename "$PKG")")
elif [[ -n "$SEVENZIP" ]]; then
    (cd "$(dirname "$PKG")" && "$SEVENZIP" a -tzip -bso0 -bsp0 "$ZIP" "$(basename "$PKG")")
else
    echo "no zip or 7z to build $ZIP" >&2; exit 1
fi
unzip -tq "$ZIP"
ls -la "$ZIP"
cat "$PKG/VERSION.txt"
