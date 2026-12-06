"""Native-vs-interpreted coverage probe: play from the title into a mission and report where code ran.

Usage (from the repo root):
  python3 scripts/coverage_probe.py [--label tokyo] [--seconds 150] [--press 15:BFFF ...] [--env K=V ...]

Default presses are Cross at 15/23/31/39/47 s: title -> One Player -> cutscene -> briefing -> Tokyo gameplay
(scratchpad: state 0 = gameplay, level 0 = TOKYO). The runtime runs with the real OpenGL renderer in a hidden
window so menu timing matches real time. Every --interval seconds it records game state, level, and the debug
server's overlay_loader_status. At the end it copies psx_last_run_report.json and prints:
  - dispatch totals: native vs interpreted (overlay_loader.disp_native / disp_interp)
  - runtime overlay compiles (overlay_compile.*): code the AOT profile did not cover gets compiled here
  - interpreted addresses by place (kernel / text / overlay) and the hottest interpreted PCs
Output goes to analysis/coverage/<label>/ (gitignored, disc-derived).
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from smoke_boot import DISC, EXE, ROOT, connect, read_le  # noqa: E402

# Test runs make no sound: SDL's dummy audio driver (SDL3 reads SDL_AUDIO_DRIVER, SDL2 SDL_AUDIODRIVER).
MUTED = {"SDL_AUDIO_DRIVER": "dummy", "SDL_AUDIODRIVER": "dummy"}

DEFAULT_PRESSES = ["15:BFFF", "23:BFFF", "31:BFFF", "39:BFFF", "47:BFFF"]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--label", default="tokyo")
    ap.add_argument("--seconds", type=float, default=150)
    ap.add_argument("--interval", type=float, default=10)
    ap.add_argument("--press", action="append", default=None, metavar="T:BUTTONS_HEX",
                    help="PS1 inverted mask (0 = pressed): Cross 0xBFFF, Start 0xFFF7; default: Cross x5 into Tokyo")
    ap.add_argument("--env", action="append", default=[], metavar="K=V")
    ap.add_argument("--port", type=int, default=4370)
    a = ap.parse_args()
    out = ROOT / "analysis" / "coverage" / a.label
    out.mkdir(parents=True, exist_ok=True)

    env = {**os.environ, **MUTED, "PSX_DEBUG_SERVER": "1", **dict(kv.split("=", 1) for kv in a.env)}
    cmd = [str(EXE), "--hidden-window", "--no-launcher", "--renderer", "opengl",
           "--bios", str(ROOT / "bios" / "SCPH1001.BIN"), "--disc", str(DISC), "--debug-port", str(a.port)]
    presses = sorted((float(t), int(b, 16)) for t, b in (p.split(":") for p in (a.press or DEFAULT_PRESSES)))
    samples = []
    with (out / "runtime.log").open("w") as log:
        proc = subprocess.Popen(cmd, cwd=EXE.parent, stdout=log, stderr=subprocess.STDOUT, env=env)
        try:
            client = connect(a.port, proc, time.time() + 30)
            if client is None:
                print("FAIL: debug server never answered", file=sys.stderr)
                return 1
            t0, next_sample = time.time(), 0.0
            while (now := time.time() - t0) < a.seconds:
                if proc.poll() is not None:
                    print(f"FAIL: runtime exited with {proc.returncode} at {now:.0f}s", file=sys.stderr)
                    break
                while presses and presses[0][0] <= now:
                    _, buttons = presses.pop(0)
                    client.call("set_input", buttons=f"0x{buttons:04X}")
                    time.sleep(0.25)
                    client.call("clear_input")
                if now >= next_sample:
                    row = {"t": round(now, 1), "state": read_le(client, 0x80121B88, 4),
                           "level": read_le(client, 0x8012E2C4, 2)}
                    st = client.call("overlay_loader_status")
                    row["loader"] = {k: v for k, v in st.items() if k not in ("id", "ok")}
                    samples.append(row)
                    print(json.dumps({k: row[k] for k in ("t", "state", "level")}), flush=True)
                    next_sample += a.interval
                time.sleep(0.1)
            client.call("screenshot_file", path=str(out / "final.png"))
            client.call("quit")
            proc.wait(timeout=20)
        finally:
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=10)
    (out / "samples.json").write_text(json.dumps(samples, indent=1))
    report_path = EXE.parent / "psx_last_run_report.json"
    if not report_path.exists():
        print("FAIL: no run report", file=sys.stderr)
        return 1
    shutil.copy(report_path, out / "psx_last_run_report.json")
    rep = json.loads(report_path.read_text())

    ol, oc = rep.get("overlay_loader", {}), rep.get("overlay_compile", {})
    detail = rep.get("interp_detail", {})
    per = detail.get("per_address", {})
    summary = {
        "frames": rep.get("frame"),
        "exit": rep.get("exit_origin"),
        "states_seen": sorted({s["state"] for s in samples}, key=str),
        "disp_native": ol.get("disp_native"), "disp_interp": ol.get("disp_interp"),
        "interp_after_game_entry": ol.get("disp_interp_after_game_entry"),
        "overlay_loads": ol.get("loads"), "overlay_valid": ol.get("valid_count"), "stale_blocked": ol.get("stale_blocked"),
        "runtime_compile": {k: oc.get(k) for k in ("runs", "units_attempted", "units_compiled", "units_failed",
                                                     "units_skipped")},
        "interp_by_place": per.get("by_place"),
        "hottest_interp": per.get("hottest", [])[:12],
        "interpreter": detail.get("interpreter_after_game_entry"),
    }
    (out / "summary.json").write_text(json.dumps(summary, indent=1))
    print(json.dumps(summary, indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
