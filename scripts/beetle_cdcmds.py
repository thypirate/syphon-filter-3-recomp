"""CD controller command sequence, native vs Beetle, from power-on to a guest frame.

Usage (from the repo root):
  python3 scripts/beetle_cdcmds.py [--native-exe build-reference/SyphonFilter3_Recompiled] [--frames 1300]

Both backends boot the disc with SCPH-1001 (native LLE), no input, unpaced. At --frames guest frames the native
cdrom_command_history (cycle-stamped) and Beetle's cdrom_cmd_dump (ordered, no cycle stamps) are read. Prints
both command sequences aligned by index and the first index where the command byte differs, and writes
analysis/oracle/<label>/cdcmds.json.
"""

import argparse
import json
import os
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from smoke_boot import DISC, EXE, ROOT, Client  # noqa: E402

# Test runs make no sound: SDL's dummy audio driver (SDL3 reads SDL_AUDIO_DRIVER, SDL2 SDL_AUDIODRIVER).
MUTED = {"SDL_AUDIO_DRIVER": "dummy", "SDL_AUDIODRIVER": "dummy"}

# Windows build (build-win-beetle, retcomm pack) or the macOS one (build-beetle).
BEETLE = next((p for p in (ROOT / "psxrecomp" / "runtime" / "build-win-beetle" / "psx-beetle.exe",
                           ROOT / "psxrecomp" / "runtime" / "build-beetle" / "psx-beetle") if p.exists()),
              ROOT / "psxrecomp" / "runtime" / "build-beetle" / "psx-beetle")
ORACLE_BIOS = ROOT / "analysis" / "oracle" / "bios" / "scph5501.bin"
NAMES = {0x01: "Getstat", 0x02: "Setloc", 0x03: "Play", 0x06: "ReadN", 0x07: "MotorOn", 0x08: "Stop",
         0x09: "Pause", 0x0A: "Init", 0x0B: "Mute", 0x0C: "Demute", 0x0D: "Setfilter", 0x0E: "Setmode",
         0x10: "GetlocL", 0x11: "GetlocP", 0x13: "GetTN", 0x14: "GetTD", 0x15: "SeekL", 0x16: "SeekP",
         0x19: "Test", 0x1A: "GetID", 0x1B: "ReadS", 0x1E: "ReadTOC"}


def boot(backend, port, native_exe):
    if backend == "native":
        env = {**os.environ, **MUTED, "PSX_DEBUG_SERVER": "1", "PSX_BIOS_HLE": "0"}
        cmd = [str(native_exe), "--headless", "--no-launcher", "--bios", str(ROOT / "bios" / "SCPH1001.BIN"),
               "--disc", str(DISC), "--debug-port", str(port)]
        cwd = native_exe.parent
    else:
        env = {**os.environ, **MUTED, "SDL_VIDEODRIVER": "dummy", "SDL_RENDER_DRIVER": "software", "PSX_BEETLE_UNPACED": "1"}
        cmd = [str(BEETLE), str(ORACLE_BIOS), "--port", str(port), "--disc", str(DISC)]
        cwd = ORACLE_BIOS.parent.parent
    proc = subprocess.Popen(cmd, cwd=cwd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env)
    for _ in range(200):
        try:
            return proc, Client(port)
        except OSError:
            time.sleep(0.05)
    proc.kill()
    raise RuntimeError(f"{backend}: no debug server")


def run(backend, port, frames, native_exe):
    proc, c = boot(backend, port, native_exe)
    try:
        t0 = time.time()
        while True:
            f = (c.call("ping") if backend == "beetle" else c.call("frame")).get("frame") or 0
            if f >= frames:
                break
            if time.time() - t0 > 600 or proc.poll() is not None:
                raise RuntimeError(f"{backend}: stopped at frame {f}")
            time.sleep(0.3)
        if backend == "native":
            r = c.call("cdrom_command_history", count=4096, timeout=60)
            ents = sorted(r.get("entries") or [], key=lambda e: int(e["seq"]))
            ents = [e for e in ents if e.get("kind") == "exec"] or ents  # "queued" + "exec" per command
            rows = [{"cmd": int(e["cmd"], 16), "cycle": int(e["cycle"]), "frame": e.get("frame"),
                     "params": e.get("params"), "kind": e.get("kind")} for e in ents]
        else:
            r = c.call("cdrom_cmd_dump", count=8192, timeout=60)
            ents = sorted(r.get("entries") or [], key=lambda e: int(e["seq"]))
            rows = [{"cmd": int(e["cmd"], 16), "nargs": e["nargs"],
                     "params": [e["a0"], e["a1"], e["a2"]][: e["nargs"]], "pc": e.get("pc")} for e in ents]
        return {"total": r.get("total"), "rows": rows}
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--native-exe", type=Path, default=EXE)
    ap.add_argument("--frames", type=int, default=1300)
    ap.add_argument("--label", default="cdcmds1")
    ap.add_argument("--ports", default="4371,4383")
    a = ap.parse_args()
    np_, bp = (int(x) for x in a.ports.split(","))
    n = run("native", np_, a.frames, a.native_exe.resolve())
    b = run("beetle", bp, a.frames, None)
    out = ROOT / "analysis" / "oracle" / a.label
    out.mkdir(parents=True, exist_ok=True)
    (out / "cdcmds.json").write_text(json.dumps({"native": n, "beetle": b}, indent=1))
    first = next((i for i, (x, y) in enumerate(zip(n["rows"], b["rows"])) if x["cmd"] != y["cmd"]), None)
    print(f"native {len(n['rows'])} commands (total {n['total']}), beetle {len(b['rows'])} (total {b['total']}); "
          f"first command difference at index {first}")
    for i in range(max(len(n["rows"]), len(b["rows"]))):
        x = n["rows"][i] if i < len(n["rows"]) else None
        y = b["rows"][i] if i < len(b["rows"]) else None
        fx = f"{NAMES.get(x['cmd'], hex(x['cmd'])):9s} {x['params']} c{x['cycle']}" if x else ""
        fy = f"{NAMES.get(y['cmd'], hex(y['cmd'])):9s} {y['params']}" if y else ""
        mark = "  " if x and y and x["cmd"] == y["cmd"] else "!!"
        print(f"{mark}{i:4d}  {fx:55s} | {fy}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
