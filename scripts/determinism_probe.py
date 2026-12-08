"""Determinism probe: does the same build, fed the same input, make exactly the same guest state every run?

Runs the native build RUNS times with the same PSX_INPUT_SCHEDULE (headless, muted, real BIOS, debug server on),
stops each run REL_FRAMES after game entry (0x800FB368), dumps the runtime's per-frame fingerprint ring
(`frame_fingerprint`: running hashes of every main-RAM, scratchpad and device-register write, write counts and the
guest cycle count) and reports the first frame where any run differs from run 0. The ring works in Release builds
(PSX_DEBUG_TOOLS off) when PSX_DEBUG_SERVER=1.

Each run gets a fresh, empty memory-card folder (--memcard-dir) and starts in its own folder, so runs can't affect
each other and nothing is written next to the build. With the build folder's own card the replay never left the
title: the card was full, the game asked "Continue anyway?", and Cross picked No.

Runs stop a few frames apart (the stop is polled), so only the frames every run recorded are compared. Movie frames
are "FMV quiet" (writes counted in the qc column, not hashed). Determinism is the precondition for the RAM
equivalence gate (plan item 16). Checked 2026-12-08 with entry_cross.txt to rel 5400: with fresh cards the replay
reaches Tokyo gameplay (state 0x80121B88 = 0 from rel ~1746) and the runs are identical. The first check, with the
build folder's card, only covered boot, the intro movie and the title.

  python -I scripts/determinism_probe.py --runs 3 --rel-frames 5400 --label seq
  python -I scripts/determinism_probe.py --runs 3 --rel-frames 5400 --parallel --label par

Output: analysis/determinism/<label>/run<N>/ (runtime.log, fp.json). Exit status 1 when runs differ or fail.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from smoke_boot import DISC, EXE, ROOT, Client  # noqa: E402

# Test runs make no sound: SDL's dummy audio driver (SDL3 reads SDL_AUDIO_DRIVER, SDL2 SDL_AUDIODRIVER).
MUTED = {"SDL_AUDIO_DRIVER": "dummy", "SDL_AUDIODRIVER": "dummy"}
ANCHOR = 0x800FB368  # game EXE entry; schedule frames count from its first hit
COLS = ("wr", "pc", "wc", "ws", "mmio", "mc", "sp", "sc", "qc", "cyc")
STALL_S = 60            # a run whose guest frame stops advancing this long has hung
ANCHOR_BY_FRAME = 3000  # game entry is normally at frame ~986 with the SCPH-1001 BIOS


def one_run(idx, exe, schedule, out, rel_frames, results):
    port = 4370 + 12 * (idx + 1)
    if out.exists():
        shutil.rmtree(out)
    cards = out / "cards"
    cards.mkdir(parents=True)
    env = {**os.environ, **MUTED, "PSX_DEBUG_SERVER": "1", "PSX_BIOS_HLE": "0",
           "PSX_INPUT_SCHEDULE": str(schedule), "PSX_CYC_WATCH": f"0x{ANCHOR:08X}", "PSX_CYC_WATCH_N": "1"}
    cmd = [str(exe), "--headless", "--no-launcher", "--bios", str(ROOT / "bios" / "SCPH1001.BIN"),
           "--disc", str(DISC), "--debug-port", str(port), "--memcard-dir", str(cards)]
    log = (out / "runtime.log").open("w")
    proc = subprocess.Popen(cmd, cwd=out, stdout=log, stderr=subprocess.STDOUT, env=env)
    res = {"run": idx}
    try:
        client = None
        for _ in range(400):
            try:
                client = Client(port)
                break
            except OSError:
                time.sleep(0.05)
        if client is None:
            raise RuntimeError("no debug server")
        st = client.call("input_schedule_status")
        if not st.get("ok") or st.get("steps", 0) <= 0:
            raise RuntimeError(f"input schedule not loaded: {st}")
        t0 = time.time()
        last_frame, last_move = -1, time.time()
        while True:
            st = client.call("input_schedule_status")
            f = st.get("rel_frame")
            g = st.get("frame", 0)
            if g != last_frame:
                last_frame, last_move = g, time.time()
            elif time.time() - last_move > STALL_S:
                raise RuntimeError(f"guest frame stuck at {g} for {STALL_S} s")
            if (f is None or f < 0) and g > ANCHOR_BY_FRAME:
                raise RuntimeError(f"game entry {ANCHOR:08X} not reached by frame {g}: the build may lack "
                                   f"PSX_CYC_WATCH / PSX_INPUT_SCHEDULE (fork feat/input-schedule)")
            if f is not None and f >= rel_frames:
                # Same reply, same instant: the frame counter at relative frame 0.
                res["anchor_frame"] = st["frame"] - st["rel_frame"]
                res["applied"] = st.get("applied")
                break
            if proc.poll() is not None:
                raise RuntimeError(f"exited at rel_frame {f}")
            if time.time() - t0 > 1200:
                raise RuntimeError(f"timeout at rel_frame {f}")
            time.sleep(0.25)
        fp = client.call("frame_fingerprint", count=32768, timeout=120)
        if not fp.get("ok"):
            raise RuntimeError(f"frame_fingerprint failed: {fp}")
        res["fp_total"] = fp.get("total")
        res["entries"] = fp.get("entries", [])
        res["wall_s"] = round(time.time() - t0, 1)
        try:
            client.call("quit", timeout=5)
        except OSError:
            pass
    except Exception as e:  # noqa: BLE001 - reported per run, the others still compare
        res["error"] = str(e)
    finally:
        try:
            proc.wait(timeout=15)
        except subprocess.TimeoutExpired:
            proc.kill()
        log.close()
    (out / "fp.json").write_text(json.dumps(res))
    results[idx] = res


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    ap.add_argument("--runs", type=int, default=2)
    ap.add_argument("--rel-frames", type=int, default=5400, help="frames after game entry to stop at")
    ap.add_argument("--schedule", type=Path, default=ROOT / "inputs" / "entry_cross.txt")
    ap.add_argument("--exe", type=Path, default=EXE)
    ap.add_argument("--parallel", action="store_true", help="start all runs at once (adds CPU load)")
    ap.add_argument("--label", default="probe")
    a = ap.parse_args()
    if a.runs < 2:
        ap.error("--runs must be at least 2")
    base_out = ROOT / "analysis" / "determinism" / a.label
    exe = a.exe.resolve()
    results = {}
    if a.parallel:
        ts = [threading.Thread(target=one_run, args=(i, exe, a.schedule, base_out / f"run{i}", a.rel_frames, results))
              for i in range(a.runs)]
        for t in ts:
            t.start()
        for t in ts:
            t.join()
    else:
        for i in range(a.runs):
            one_run(i, exe, a.schedule, base_out / f"run{i}", a.rel_frames, results)

    ok = True
    for i in range(a.runs):
        r = results[i]
        print(f"run{i}: anchor_frame={r.get('anchor_frame')} input_frames={r.get('applied')} "
              f"frames={len(r.get('entries', []))} wall={r.get('wall_s')}s"
              + (f" ERROR {r['error']}" if r.get("error") else ""))
        ok &= not r.get("error")
    base = {e["frame"]: e for e in results[0].get("entries", [])}
    for i in range(1, a.runs):
        other = {e["frame"]: e for e in results[i].get("entries", [])}
        common = sorted(set(base) & set(other))
        if not common:
            print(f"run0 vs run{i}: no common frames")
            ok = False
            continue
        if results[0].get("anchor_frame") != results[i].get("anchor_frame"):
            print(f"run0 vs run{i}: anchor frames differ")
            ok = False
        first = next(((fr, [c for c in COLS if base[fr].get(c) != other[fr].get(c)]) for fr in common
                      if any(base[fr].get(c) != other[fr].get(c) for c in COLS)), None)
        if first:
            fr, diff = first
            rel = fr - (results[0].get("anchor_frame") or 0)
            print(f"run0 vs run{i}: FIRST DIFF at frame {fr} (rel {rel}), columns {diff}")
            print("  run0:", {c: base[fr].get(c) for c in diff})
            print(f"  run{i}:", {c: other[fr].get(c) for c in diff})
            print(f"  next: record_frame {fr} on both runs names the first differing write")
            ok = False
        else:
            print(f"run0 vs run{i}: {len(common)} common frames ({common[0]}..{common[-1]}), all identical")
    print("DETERMINISTIC" if ok else "NOT DETERMINISTIC (or a run failed)")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
