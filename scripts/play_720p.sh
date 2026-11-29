#!/bin/sh
set -eu

project_dir=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
runtime="$project_dir/build-release/SyphonFilter3_Recompiled"
if [ ! -x "$runtime" ]; then
    printf '%s\n' "Release runtime missing at $runtime" >&2
    exit 1
fi

export PSX_INTERNAL_RESOLUTION=720p
export PSX_SUPERSAMPLE=1
export PSX_AA_MODE=off
export PSX_DYNRES=0
export PSX_LOW_LATENCY_INPUT=1
export PSX_VSYNC=0
export PSX_RENDER_THREAD=0
export PSX_PRESENT_THREAD=0

exec "$runtime" --no-launcher --game "$project_dir/game.toml" --renderer opengl \
    --bios "$HOME/Downloads/SCPH1001.BIN" \
    --disc "$HOME/Downloads/Syphon Filter 3 (USA)/Syphon Filter 3 (USA).cue" "$@"
