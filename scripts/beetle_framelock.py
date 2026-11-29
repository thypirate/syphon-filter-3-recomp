"""Frame-exact differential run, no input: does the recompiled game write the same values at the same guest frames
as the Beetle PSX oracle?

Usage (from the repo root):
  python3 scripts/beetle_framelock.py [--label lock1] [--frames 7200] [--native-hle]

Each backend boots the same disc with SCPH-1001 (native LLE unless --native-hle), runs unpaced (guest timing is
unaffected) with NO input, and has RAM write traces armed over TCP within its first frames on:
  0x80121B88 game state, 0x80121B8C transition flag, 0x8012E2C4 level index
(all BSS, so nothing writes them before the game's own startup clears them). At --frames guest frames the
traces are dumped. compare.json lists, per address, both write sequences as (frame, old -> new, pc) and the first
index where they differ (value, writing PC or frame). With no input the title runs on its own (attract/demo), so
a faithful recompilation should match the oracle frame for frame.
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

BEETLE = ROOT / "psxrecomp" / "runtime" / "build-beetle" / "psx-beetle"
ORACLE_BIOS = ROOT / "analysis" / "oracle" / "bios" / "scph5501.bin"
TRACES = {"state": (0x80121B88, 0x80121B8C), "transition": (0x80121B8C, 0x80121B90), "level": (0x8012E2C4, 0x8012E2C8)}


def frame_of(client, backend):
    r = client.call("ping") if backend == "beetle" else client.call("frame")
    return r.get("frame")


def run(backend, port, out, frames, native_hle, native_exe=EXE):
    out.mkdir(parents=True, exist_ok=True)
    log = (out / "runtime.log").open("w")
    if backend == "native":
        env = {**os.environ, "PSX_DEBUG_SERVER": "1"}
        if not native_hle:
            env["PSX_BIOS_HLE"] = "0"
        cmd = [str(native_exe), "--headless", "--no-launcher", "--bios", str(ROOT / "bios" / "SCPH1001.BIN"),
               "--disc", str(DISC), "--debug-port", str(port)]
        cwd = native_exe.parent
    else:
        env = {**os.environ, "SDL_VIDEODRIVER": "dummy", "SDL_RENDER_DRIVER": "software", "PSX_BEETLE_UNPACED": "1"}
        cmd = [str(BEETLE), str(ORACLE_BIOS), "--port", str(port), "--disc", str(DISC)]
        cwd = ORACLE_BIOS.parent.parent
    proc = subprocess.Popen(cmd, cwd=cwd, stdout=log, stderr=subprocess.STDOUT, env=env)
    result = {"backend": backend}
    try:
        client = None
        for _ in range(200):
            try:
                client = Client(port); break
            except OSError:
                time.sleep(0.05)
        if client is None:
            raise RuntimeError(f"{backend}: no debug server")
        result["armed_at_frame"] = frame_of(client, backend)
        for name, (lo, hi) in TRACES.items():
            r = client.call("wtrace_arm", lo=f"0x{lo:08X}", hi=f"0x{hi:08X}")
            if not r.get("ok"):
                raise RuntimeError(f"{backend}: wtrace_arm {name} failed: {r}")
        t0 = time.time()
        while True:
            f = frame_of(client, backend)
            if f is not None and f >= frames:
                break
            if proc.poll() is not None:
                raise RuntimeError(f"{backend} exited at frame {f}")
            if time.time() - t0 > 900:
                raise RuntimeError(f"{backend}: timeout at frame {f}")
            time.sleep(0.2)
        result["stopped_at_frame"] = frame_of(client, backend)
        writes = {}
        for name, (lo, hi) in TRACES.items():
            r = client.call("wtrace_dump", addr_lo=f"0x{lo:08X}", addr_hi=f"0x{hi:08X}", count=100000, timeout=60)
            ent = next((v for v in r.values() if isinstance(v, list)), [])
            num = lambda v: int(v, 16) if isinstance(v, str) else int(v)
            # Beetle records only the new value; derive "old" from the previous write to the same address on
            # both backends and keep the writes that change the value (the first write always counts).
            ent = sorted(ent, key=lambda e: num(e.get("seq", 0)))
            prev, rows = {}, []
            for e in ent:
                a_, v = (num(e["addr"]) & 0x1FFFFFFF) | 0x80000000, num(e["new"])
                if prev.get(a_) == v:
                    continue
                rows.append({"frame": e.get("frame"), "addr": hex(a_), "old": hex(prev[a_]) if a_ in prev else None,
                             "new": hex(v), "pc": e.get("pc"), "w": e.get("w")})
                prev[a_] = v
            writes[name] = rows
        result["writes"] = writes
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
        log.close()
    (out / "run.json").write_text(json.dumps(result, indent=1))
    return result


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--label", default="lock1")
    ap.add_argument("--frames", type=int, default=7200)
    ap.add_argument("--native-hle", action="store_true")
    ap.add_argument("--native-exe", type=Path, default=EXE,
                    help="runtime binary, e.g. build-reference/SyphonFilter3_Recompiled (PSX_EXECUTION_PROFILE=REFERENCE)")
    ap.add_argument("--backends", default="native,beetle")
    ap.add_argument("--compare-only", action="store_true")
    a = ap.parse_args()
    base = ROOT / "analysis" / "oracle" / a.label
    runs = {}
    for i, backend in enumerate(("native", "beetle")):
        if a.compare_only or backend not in a.backends.split(","):
            runs[backend] = json.loads((base / backend / "run.json").read_text())
            continue
        print(f"running {backend} to frame {a.frames} ...", flush=True)
        runs[backend] = run(backend, 4370 + 12 * i, base / backend, a.frames, a.native_hle, a.native_exe.resolve())
        print(f"  {backend}: armed at frame {runs[backend]['armed_at_frame']}, stopped at "
              f"{runs[backend]['stopped_at_frame']}, writes "
              f"{ {k: len(v) for k, v in runs[backend]['writes'].items()} }", flush=True)
    cmp = {"label": a.label, "frames": a.frames, "native_boot": "HLE" if a.native_hle else "LLE",
           "native_exe": str(a.native_exe), "traces": {}}
    for name in TRACES:
        n, b = runs["native"]["writes"][name], runs["beetle"]["writes"][name]
        first = None
        for i, (x, y) in enumerate(zip(n, b)):
            why = [k for k in ("new", "old", "pc", "frame") if x.get(k) != y.get(k)]
            if why:
                first = {"index": i, "differs_in": why, "native": x, "beetle": y}
                break
        if first is None and len(n) != len(b):
            first = {"index": min(len(n), len(b)), "differs_in": ["count"], "native_count": len(n),
                     "beetle_count": len(b)}
        cmp["traces"][name] = {"native": [(w["frame"], w["old"], w["new"], w["pc"]) for w in n],
                               "beetle": [(w["frame"], w["old"], w["new"], w["pc"]) for w in b],
                               "first_difference": first}
    (base / "compare.json").write_text(json.dumps(cmp, indent=1))
    for name, t in cmp["traces"].items():
        print(f"{name}: native {len(t['native'])} writes, beetle {len(t['beetle'])} writes; "
              f"first difference: {json.dumps(t['first_difference'])}")
        for (fn, on, nn, pn), (fb, ob, nb, pb) in list(zip(t["native"], t["beetle"]))[:12]:
            print(f"   native f{fn} {on}->{nn} @{pn}   |   beetle f{fb} {ob}->{nb} @{pb}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
