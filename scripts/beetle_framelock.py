"""Frame-exact differential run, no input: does the recompiled game write the same values at the same guest frames
as the Beetle PSX oracle?

Usage (from the repo root):
  python3 scripts/beetle_framelock.py [--label lock1] [--frames 7200] [--native-hle]
  python3 scripts/beetle_framelock.py --schedule inputs/entry_cross.txt --rel-frames 5400 --label ilock1 \
      --native-exe build-reference/SyphonFilter3_Recompiled          # input-locked, aligned at game entry

Each backend boots the same disc with SCPH-1001 (native LLE unless --native-hle), runs unpaced (guest timing is
unaffected) with NO input, and has RAM write traces armed over TCP within its first frames on:
  0x80121B88 game state, 0x80121B8C transition flag, 0x8012E2C4 level index
(all BSS, so nothing writes them before the game's own startup clears them). At --frames guest frames the
traces are dumped. compare.json lists, per address, both write sequences as (frame, old -> new, pc) and the first
index where they differ (value, writing PC or frame). With no input the title runs on its own (attract/demo), so
a faithful recompilation should match the oracle frame for frame.

Input-locked mode (--schedule): both backends read the same PSX_INPUT_SCHEDULE file (psxrecomp
runtime/include/input_schedule.h, thypirate fork), whose frames count from the first hit of the --anchor PC
(default 0x800FB368, the game EXE entry) on each side, so the boot-time offset between the backends (CD drive
model, see CLAUDE.md) drops out. Each run stops --rel-frames after its own anchor and every write's frame is
reported relative to it ("frame" in compare.json); writes before the anchor are dropped.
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
TRACES = {"state": (0x80121B88, 0x80121B8C), "transition": (0x80121B8C, 0x80121B90), "level": (0x8012E2C4, 0x8012E2C8)}


def frame_of(client, backend):
    r = client.call("ping") if backend == "beetle" else client.call("frame")
    return r.get("frame")


def run(backend, port, out, frames, native_hle, native_exe=EXE, schedule=None, anchor=0x800FB368):
    out.mkdir(parents=True, exist_ok=True)
    log = (out / "runtime.log").open("w")
    extra = {}
    if schedule:
        extra = {"PSX_INPUT_SCHEDULE": str(schedule), "PSX_CYC_WATCH": f"0x{anchor:08X}", "PSX_CYC_WATCH_N": "1"}
    if backend == "native":
        env = {**os.environ, **MUTED, **extra, "PSX_DEBUG_SERVER": "1"}
        if not native_hle:
            env["PSX_BIOS_HLE"] = "0"
        cmd = [str(native_exe), "--headless", "--no-launcher", "--bios", str(ROOT / "bios" / "SCPH1001.BIN"),
               "--disc", str(DISC), "--debug-port", str(port)]
        cwd = native_exe.parent
    else:
        env = {**os.environ, **MUTED, **extra, "SDL_VIDEODRIVER": "dummy", "SDL_RENDER_DRIVER": "software",
               "PSX_BEETLE_UNPACED": "1"}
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
        if schedule:
            st = client.call("input_schedule_status")
            if not st.get("ok") or st.get("steps", 0) <= 0:
                raise RuntimeError(f"{backend}: input schedule not loaded: {st}")
            result["schedule_steps"] = st["steps"]
        t0 = time.time()
        while True:
            if schedule:
                st = client.call("input_schedule_status")
                f = st.get("rel_frame")
                if f is not None and f >= frames:
                    # Same reply, same instant: the frame counter at relative frame 0.
                    result["anchor_frame"] = st["frame"] - st["rel_frame"]
                    result["applied_input_frames"] = st.get("applied")
                    break
            else:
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
                fr = e.get("frame")
                if schedule:
                    if fr is None or fr < result["anchor_frame"]:
                        continue
                    fr -= result["anchor_frame"]
                rows.append({"frame": fr, "addr": hex(a_), "old": hex(prev[a_]) if a_ in prev else None,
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
    ap.add_argument("--schedule", type=Path, help="PSX_INPUT_SCHEDULE file; enables anchor-relative mode")
    ap.add_argument("--anchor", type=lambda v: int(v, 0), default=0x800FB368)
    ap.add_argument("--rel-frames", type=int, default=None, help="frames after the anchor (schedule mode)")
    a = ap.parse_args()
    frames = a.rel_frames if a.schedule and a.rel_frames else a.frames
    sched = a.schedule.resolve() if a.schedule else None
    base = ROOT / "analysis" / "oracle" / a.label
    runs = {}
    for i, backend in enumerate(("native", "beetle")):
        if a.compare_only or backend not in a.backends.split(","):
            runs[backend] = json.loads((base / backend / "run.json").read_text())
            continue
        print(f"running {backend} to {'anchor-relative ' if sched else ''}frame {frames} ...", flush=True)
        runs[backend] = run(backend, 4370 + 12 * i, base / backend, frames, a.native_hle, a.native_exe.resolve(),
                            sched, a.anchor)
        if sched:
            print(f"  {backend}: anchor at frame {runs[backend]['anchor_frame']}, "
                  f"input on {runs[backend]['applied_input_frames']} frames", flush=True)
        print(f"  {backend}: armed at frame {runs[backend]['armed_at_frame']}, stopped at "
              f"{runs[backend]['stopped_at_frame']}, writes "
              f"{ {k: len(v) for k, v in runs[backend]['writes'].items()} }", flush=True)
    cmp = {"label": a.label, "frames": frames, "schedule": str(sched) if sched else None,
           "anchor": hex(a.anchor) if sched else None, "native_boot": "HLE" if a.native_hle else "LLE",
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
