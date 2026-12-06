"""Frame-rate and input-latency probe for the recompiled runtime (real OpenGL renderer, real pacing).

Usage (from the repo root):
  python3 scripts/perf_probe.py --label 720p-vsync --env PSX_INTERNAL_RESOLUTION=720p [--env K=V ...]
         [--warmup 20] [--measure 20] [--window hidden|visible] [--input-script ...]

Launches build-release/SyphonFilter3_Recompiled with the OpenGL renderer and the given environment overrides
(the runtime's own A/B knobs: PSX_INTERNAL_RESOLUTION, PSX_VSYNC=1|0|-1, PSX_LOW_LATENCY_INPUT,
PSX_RENDER_THREAD, ...), waits --warmup seconds, then reads the debug server's always-on latency ring over
--measure seconds of frames and video_info. Appends one JSON line per run to analysis/perf/results.jsonl
and prints a one-line verdict:
  fps        = 1e6 / mean frame_period
  p95_frame  = 95th-percentile frame period (16.7 ms = every frame on time at 60 Hz)
  swap_block = time blocked in the swap (vsync/queue wait)
  lag_ms     = frame period + swap_block: modelled pad-read -> frame-leaves-swap time. Per cycle the runtime
               emulates frame N, waits on the pacer, re-reads the pad (low-latency input), then presents N; the
               fresh pad state is consumed by frame N+1, which leaves the swap one period + its swap block
               later. (The ring's own input_to_swap is pad re-read -> swap of frame N, which does not contain
               that input, so it is reported but not used.) Display scan-out and the game's own input
               handling are not included.
Window "hidden" keeps the window off screen; macOS may throttle hidden or occluded windows, so confirm a
final choice with --window visible.
"""

import argparse
import json
import os
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from smoke_boot import DISC, EXE, ROOT, connect, read_le  # noqa: E402

# Test runs make no sound: SDL's dummy audio driver (SDL3 reads SDL_AUDIO_DRIVER, SDL2 SDL_AUDIODRIVER).
MUTED = {"SDL_AUDIO_DRIVER": "dummy", "SDL_AUDIODRIVER": "dummy"}

OUT = ROOT / "analysis" / "perf"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--label", required=True)
    ap.add_argument("--env", action="append", default=[], metavar="K=V")
    ap.add_argument("--warmup", type=float, default=20)
    ap.add_argument("--measure", type=float, default=20)
    ap.add_argument("--window", choices=["hidden", "visible"], default="hidden")
    ap.add_argument("--port", type=int, default=4370)
    ap.add_argument("--press", action="append", default=[], metavar="T:BUTTONS_HEX",
                    help="at T seconds after connect, hold BUTTONS_HEX (PS1 inverted mask, 0 = pressed; Cross 0xBFFF, Start 0xFFF7) for 0.2 s via set_input")
    a = ap.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)

    env = {**os.environ, **MUTED, "PSX_DEBUG_SERVER": "1"}
    env.update(dict(kv.split("=", 1) for kv in a.env))
    cmd = [str(EXE), "--no-launcher", "--renderer", "opengl", "--bios", str(ROOT / "bios" / "SCPH1001.BIN"),
           "--disc", str(DISC), "--debug-port", str(a.port)]
    if a.window == "hidden":
        cmd.append("--hidden-window")
    log_path = OUT / f"{a.label}.log"
    with log_path.open("w") as log:
        proc = subprocess.Popen(cmd, cwd=EXE.parent, stdout=log, stderr=subprocess.STDOUT, env=env)
        result = {"label": a.label, "env": dict(kv.split("=", 1) for kv in a.env), "window": a.window}
        try:
            client = connect(a.port, proc, time.time() + 30)
            if client is None:
                print("FAIL: debug server never answered", file=sys.stderr)
                return 1
            t0 = time.time()
            presses = sorted((float(t), int(b, 16)) for t, b in (p.split(":") for p in a.press))
            deadline = t0 + a.warmup + a.measure
            while time.time() < deadline:
                if proc.poll() is not None:
                    print(f"FAIL: runtime exited with {proc.returncode}", file=sys.stderr)
                    return 1
                now = time.time() - t0
                while presses and presses[0][0] <= now:
                    _, buttons = presses.pop(0)
                    client.call("set_input", buttons=f"0x{buttons:04X}")
                    time.sleep(0.2)
                    client.call("clear_input")
                time.sleep(0.1)
            frames = max(1, int(a.measure * 60))
            result["latency"] = client.call("latency", window=frames).get("summary")
            vi = client.call("video_info")
            result["video"] = {k: vi.get(k) for k in ("backend", "preset", "effective_scale", "internal_lines",
                                                      "gl_swap_interval", "drawable_w", "drawable_h")}
            result["state"] = read_le(client, 0x80121B88, 4)
            client.call("quit")
            proc.wait(timeout=20)
        finally:
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=10)
    result["log"] = [ln.strip() for ln in log_path.read_text().splitlines()
                     if any(k in ln for k in ("internal resolution", "present cadence", "sync-to-host",
                                              "render thread", "renderer ="))]
    lat = result["latency"]
    fp, ins, sb = lat["frame_period"], lat["input_to_swap"], lat["swap_block"]
    result["verdict"] = {
        "fps": round(1e6 / fp["mean_us"], 2),
        "p95_frame_ms": round(fp["p95_us"] / 1000, 2),
        "in_to_swap_ms": round(ins["mean_us"] / 1000, 2),
        "swap_block_ms": round(sb["mean_us"] / 1000, 2),
        "lag_ms": round((fp["mean_us"] + sb["mean_us"]) / 1000, 2),
        "lines": result["video"]["internal_lines"],
        "state": result["state"],
    }
    with (OUT / "results.jsonl").open("a") as f:
        f.write(json.dumps(result) + "\n")
    print(a.label, json.dumps(result["verdict"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
