#!/usr/bin/env bash
# Invoked by eq_gate_support.py inside the detached BASE worktree.
set -euo pipefail

build="$1"
if [[ "$build" == build-win-pgxp ]]; then
    pack="${RETCOMM_TOOLCHAIN_DIR:-$HOME/.local/share/retcomm/toolchains/cmake-clang-v1/latest}"
    [[ -f "$pack/env.sh" ]] || pack="$pack/cmake-clang-v1/latest"
    source "$pack/env.sh"
    python=python
    suffix=.exe
    extra=(--no-toolchain-download --cmake-extra=-DPSXRECOMP_REQUIRE_GAME_C=ON
           --cmake-extra=-DSF3_PGXP=ON --cmake-extra=-DPSX_EXECUTION_PROFILE=ENHANCED)
else
    python=python3
    suffix=
    extra=()
fi
if [[ -n "${SF3_EQ_WEBP_SOURCE:-}" ]]; then
    extra+=("--cmake-extra=-DFETCHCONTENT_SOURCE_DIR_PSX_LIBWEBP=$SF3_EQ_WEBP_SOURCE")
fi

./psxrecomp/tools/ci/build_emitters.sh --build-dir build-win-recompiler
export PSXRECOMP_GAME="$PWD/build-win-recompiler/psxrecomp-game$suffix"
export PSXRECOMP_BIOS="$PWD/build-win-recompiler/psxrecomp-bios$suffix"
export PSXRECOMP_BIOS_ROM="$PWD/bios/SCPH1001.BIN"
"$python" -I psxrecomp/psxrecomp_cli.py generate --config game.toml --project-root . \
    --disc "disc/Syphon Filter 3 (USA).cue"
"$python" -I psxrecomp/psxrecomp_cli.py rebuild --config game.toml --project-root . \
    --build-dir "$build" --no-pgo --cmake-extra=-DBUILD_TESTING=OFF "${extra[@]}"
