"""Audio health probe: does the music keep up during gameplay at a given aspect ratio?

Usage (from the repo root):
  python3 scripts/audio_probe.py --build-dir build-test --aspect 16:9 [--env K=V ...] [--measure 30]

Launches <build-dir>/SyphonFilter3_Recompiled muted (SDL dummy audio driver) with the OpenGL renderer, Smooth
Motion 60 (SF3_60FPS=1) and 1440p, presses Cross five times to reach Tokyo gameplay, then reads the debug
server's audio_stats twice, --measure seconds apart, and prints the deltas:
  spu_frames_per_s / host_frames_per_s  samples the SPU made vs samples the output drained. Equal = in step.
  underruns / out_underruns             times the output ran dry (an audible dropout each).
  fill_ms vs target_ms                  output buffer level vs the rate controller's target (bridge-pull mode).
  correction                            the rate controller's resampling correction (it can only stretch ~0.5%).
  fps                                   presented frame rate over the same window (`latency`).
Below 60 fps the guest runs slower than real time, so the SPU falls behind the output: see the 2026-12-12
scratchpad entry (16:9 at 50 fps: 36,837 vs 42,837 samples/s, 20 underruns in 30 s).
"""

import argparse
import json
import os
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from smoke_boot import DISC, ROOT, connect  # noqa: E402

MUTED = {"SDL_AUDIO_DRIVER": "dummy", "SDL_AUDIODRIVER": "dummy"}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build-dir", default="build-release")
    ap.add_argument("--aspect", default="16:9")
    ap.add_argument("--env", action="append", default=[], metavar="K=V")
    ap.add_argument("--warmup", type=float, default=60, help="seconds after connect before the first sample")
    ap.add_argument("--measure", type=float, default=30)
    ap.add_argument("--port", type=int, default=4384)
    a = ap.parse_args()

    exe = ROOT / a.build_dir / "SyphonFilter3_Recompiled"
    env = {**os.environ, **MUTED, "PSX_DEBUG_SERVER": "1", "SF3_WIDESCREEN": a.aspect, "SF3_60FPS": "1",
           "PSX_INTERNAL_RESOLUTION": "1440p"}
    env.update(dict(kv.split("=", 1) for kv in a.env))
    cmd = [str(exe), "--no-launcher", "--renderer", "opengl", "--bios", str(ROOT / "bios" / "SCPH1001.BIN"),
           "--disc", str(DISC), "--debug-port", str(a.port)]
    proc = subprocess.Popen(cmd, cwd=exe.parent, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT, env=env)
    try:
        client = connect(a.port, proc, time.time() + 30)
        if client is None:
            print("FAIL: debug server never answered", file=sys.stderr)
            return 1
        t0 = time.time()
        for t in (15, 23, 31, 39, 47):  # title -> One Player -> cutscene -> briefing -> Tokyo
            while time.time() - t0 < t:
                time.sleep(0.05)
            client.call("set_input", buttons="0xBFFF")
            time.sleep(0.2)
            client.call("clear_input")
        while time.time() - t0 < a.warmup:
            time.sleep(0.1)
        s0 = client.call("audio_stats")
        time.sleep(a.measure)
        s1 = client.call("audio_stats")
        lat = client.call("latency", window=max(1, int(a.measure * 60))).get("summary")
        d = {k: s1[k] - s0[k] for k in ("pump_calls", "pump_skips", "underruns")}
        d["out_underruns"] = s1["out"]["underruns"] - s0["out"]["underruns"]
        d["overflow_drops"] = s1["out"]["overflow_drops"] - s0["out"]["overflow_drops"]
        if "late_vblanks" in s1:  # builds with late presentation (Smooth Motion in-betweens skipped while behind)
            d["late_vblanks"] = s1["late_vblanks"] - s0["late_vblanks"]
        d["spu_frames_per_s"] = round((s1["taps"][0]["frames"] - s0["taps"][0]["frames"]) / a.measure)
        d["host_frames_per_s"] = round((s1["taps"][2]["frames"] - s0["taps"][2]["frames"]) / a.measure)
        for k in ("fill_ms", "target_ms", "mode", "correction"):
            d[k] = s1["out"][k]
        d["fps"] = round(1e6 / lat["frame_period"]["mean_us"], 2)
        print(a.aspect, " ".join(a.env), json.dumps(d))
        client.call("quit")
        proc.wait(timeout=20)
    finally:
        if proc.poll() is None:
            proc.terminate()
            proc.wait(timeout=10)
    return 0


if __name__ == "__main__":
    sys.exit(main())
