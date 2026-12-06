#!/usr/bin/env bash
# Assemble the Windows x64 package from a Windows build (see CLAUDE.md "Windows build"): native llvm-mingw
# (build-win-pgxp) or the macOS MinGW cross-build (build-windows).
#
#   scripts/package_windows.sh [build-dir] [package-dir] [zip]
#   defaults: build-windows  build-windows-x64  SyphonFilter3-Windows-x64.zip
#
# Copies the exe and its staged runtime files (game.toml, game_options.toml, assets/, bios/, mods/bundled/), the
# licences, shaders/ (the polish post shader game.toml's [video] post_shader names) and packaging/windows/
# (HOW_TO_RUN.txt and config.ini with the save-state hotkeys; players start the exe, no scripts), writes VERSION.txt with the source revisions,
# rebuilds the zip and checks that the exe imports only system DLLs.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/${1:-build-windows}"
PKG="$ROOT/${2:-build-windows-x64}"
ZIP="$ROOT/${3:-SyphonFilter3-Windows-x64.zip}"
EXE="$BUILD/SyphonFilter3_Recompiled.exe"
[[ -f "$EXE" ]] || { echo "no $EXE; build it first" >&2; exit 1; }

rm -rf "$PKG"
mkdir -p "$PKG/mods"
cp "$EXE" "$BUILD/game.toml" "$BUILD/game_options.toml" "$PKG/"
cp -R "$BUILD/assets" "$BUILD/bios" "$PKG/"
cp -R "$BUILD/mods/bundled" "$PKG/mods/"
cp "$ROOT/packaging/windows/HOW_TO_RUN.txt" "$ROOT/packaging/windows/config.ini" "$PKG/"
mkdir -p "$PKG/shaders" && cp "$ROOT"/shaders/*.pfx "$ROOT"/shaders/*.glsl "$PKG/shaders/"
for f in LICENSE PERMISSIONS.md THIRD_PARTY_ATTRIBUTION.md; do
    if [[ -f "$ROOT/psxrecomp/$f" ]]; then cp "$ROOT/psxrecomp/$f" "$PKG/"; fi
done
# Notices of the third-party code compiled into the exe (SMAA, stb_image, toml11, ...): their licences ask that
# copies of the program carry them.
if compgen -G "$ROOT/psxrecomp/runtime/licenses/*" >/dev/null; then
    mkdir -p "$PKG/licenses" && cp "$ROOT"/psxrecomp/runtime/licenses/* "$PKG/licenses/"
fi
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
