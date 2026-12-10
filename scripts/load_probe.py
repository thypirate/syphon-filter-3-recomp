"""Mission-load smoothness probe: how evenly the Tokyo briefing (the level load) reaches the screen.

Usage (from the repo root):
  python scripts/load_probe.py --label base
  python scripts/load_probe.py --label nofast --no-turbo

Starts a new game (no memory card needed): waits for the title (game state 4), then presses Cross every --step
seconds until the briefing (state 1) is up, and stops pressing. While the briefing loads it polls the debug server
for every present (gl_present_ring: guest frame and wall-clock ms of each SwapWindow) and for the Fast Loading
switch edges (load_transitions). The load is over once no read or speed-up edge has come for --idle seconds.

Reported for the load window (briefing up to the last load/speed-up edge):
wall time, guest frames, presents, present gaps (ms, p50/p95/max), guest frames advanced per present (the bar's
visible step), and how often the speed-up switched. Output: analysis/loadprobe/<label>/ (load.json, runtime.log).
Same window and looks as scripts/flicker_probe.py (--mode smooth, Smooth Motion on), muted.
"""

import argparse
import json
import os
import shutil
import socket
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from flicker_probe import COMMON, DISC, EXE, MODES, MUTED, ROOT, STATE, call, read_u32, wait_for  # noqa: E402

BRIEFING = 1
TITLE = 4
CROSS = "0xBFFF"


def call_all(port, cmd, timeout=15, **args):
    """Like flicker_probe.call, for replies spread over several lines (load_transitions): read to close."""
    with socket.create_connection(("127.0.0.1", port), timeout=timeout) as sock:
        sock.sendall((json.dumps({"cmd": cmd, "id": 1, **args}) + "\n").encode())
        buf = b""
        while True:
            chunk = sock.recv(65536)
            if not chunk:
                break
            buf += chunk
            try:
                return json.loads(buf.replace(b"\n", b""))
            except json.JSONDecodeError:
                pass
    return json.loads(buf.replace(b"\n", b""))


def name_profile(prof, exe, top):
    """host_profile reply -> [[share %, function]] using psxrecomp/tools/host_profile.py's symbol lookup."""
    import bisect
    sys.path.insert(0, str(ROOT / "psxrecomp" / "tools"))
    import host_profile as hp
    table = hp.symbols(hp.find_nm(None), str(exe))
    keys = [t[0] for t in table]
    size = hp.image_size(str(exe))
    per = {}
    for rva_s, n in prof["top"]:
        rva = int(rva_s, 16)
        i = bisect.bisect_right(keys, rva) - 1
        name = "(outside the executable)" if (size is not None and rva >= size) or i < 0 else table[i][1]
        per[name] = per.get(name, 0) + n
    total = prof.get("samples") or 1
    return [[round(100.0 * n / total, 1), k] for k, n in sorted(per.items(), key=lambda kv: -kv[1])[:top]]


STATE_LOG = []  # [wall ms, state] at each change of the game state


def state(port):
    """Game state word, or None while the debug server is too busy to answer (boot runs unpaced)."""
    try:
        v = read_u32(port, STATE)
    except OSError:
        return None
    if not STATE_LOG or STATE_LOG[-1][1] != v:
        STATE_LOG.append([int(time.time() * 1000), v])
    return v


def pct(values, p):
    if not values:
        return None
    s = sorted(values)
    return s[min(len(s) - 1, int(round(p / 100.0 * (len(s) - 1))))]


def run(a, out):
    env = {**os.environ, **MUTED, **COMMON, **MODES[a.mode], "PSX_DEBUG_SERVER": "1",
           "PSX_INTERNAL_RESOLUTION": a.res}
    env.update(kv.split("=", 1) for kv in a.env)
    exe = a.exe.resolve()
    cards = Path(tempfile.mkdtemp(prefix="sf3loadprobe_"))
    cmd = [str(exe), "--no-launcher", "--renderer", "opengl", "--game", "game.toml",
           "--bios", str(a.bios.resolve()), "--disc", str(DISC), "--debug-port", str(a.port),
           "--memcard-dir", str(cards)]
    if a.hidden:
        cmd.insert(2, "--hidden-window")
    log = (out / "runtime.log").open("w")
    proc = subprocess.Popen(cmd, cwd=exe.parent, stdout=log, stderr=subprocess.STDOUT, env=env)
    presents, edges = {}, {}
    info = {"cmd": cmd, "mode": a.mode, "res": a.res, "env": a.env}

    def poll():
        r = call(a.port, "gl_present_ring", n=4096, timeout=10)
        for e in r.get("events", []):
            presents[e[0]] = (e[1], e[3], e[2])    # seq -> (guest frame, wall ms, present path)
        r = call_all(a.port, "load_transitions", count=512)
        for e in r.get("edges", []):
            edges[e["seq"]] = e

    try:
        def up():
            if proc.poll() is not None:
                raise RuntimeError(f"runtime exited with {proc.returncode}")
            try:
                return call(a.port, "ping", timeout=2).get("ok")
            except OSError:
                return None
        if not wait_for(up, 120):
            raise RuntimeError("debug server never answered")
        if a.no_turbo:  # the load at normal speed, for comparison
            call(a.port, "turbo_loads", n=0)
        if not wait_for(lambda: state(a.port) == TITLE, 90):
            raise RuntimeError("title (state 4) not reached in 90 s")
        end = time.time() + 120
        started = False
        while state(a.port) != BRIEFING:
            if time.time() > end:
                raise RuntimeError("briefing (state 1) not reached in 120 s")
            # --watch: once the new game is loading (state 3), stop pressing so the cutscene plays out.
            started = started or (a.watch and state(a.port) == 3)
            if started:
                time.sleep(0.1)
                continue
            call(a.port, "set_input", buttons=CROSS)
            time.sleep(0.2)
            call(a.port, "clear_input")
            t = time.time() + a.step
            while time.time() < t and state(a.port) != BRIEFING:
                time.sleep(0.05)
        info["briefing_ms"] = call(a.port, "gl_present_ring", n=1).get("now_ms")
        info["state_log"] = STATE_LOG
        poll()
        quiet_since, seen = time.time(), len(edges)
        end = time.time() + 30
        while time.time() < end:
            time.sleep(0.5)
            poll()
            if len(edges) != seen:
                quiet_since, seen = time.time(), len(edges)
            elif time.time() - quiet_since >= a.idle:
                break
        info["turbo_frames"] = call(a.port, "turbo_loads").get("turbo_frames")
        info["audio_sink"] = call(a.port, "turbo_audio_sink")
        # Where the host time goes while the bar fills: the always-on sampler over the briefing's guest frames.
        t0 = info["briefing_ms"]
        fr = [e["frame"] for e in edges.values() if e["host_ms"] >= t0 - 50]
        if fr:
            info["profile_frames"] = [min(fr), max(fr)]
            info["profile"] = call_all(a.port, "host_profile", frame_lo=min(fr), frame_hi=max(fr), top=400)
        if a.leave:
            # Let the briefing music play, press Cross to start the mission, and keep recording the hand-over.
            time.sleep(a.leave)
            info["leave_ms"] = call(a.port, "gl_present_ring", n=1).get("now_ms")
            call(a.port, "set_input", buttons=CROSS)
            time.sleep(0.2)
            call(a.port, "clear_input")
            t = time.time() + a.after
            while time.time() < t:
                time.sleep(0.5)
                poll()
        if a.audio:
            # What the speakers got (T3, written by the device callback, so its end is "now" in wall time)
            # and what the SPU made (T1), as WAVs for the load and the seconds around it.
            info["audio_now_ms"] = call(a.port, "gl_present_ring", n=1).get("now_ms")
            for tap, name in ((2, "host"), (0, "spu")):
                r = call(a.port, "audio_wav", tap=tap, path=str((out / f"{name}.wav").resolve()),
                          start=-1, count=str(44100 * a.audio))
                info[f"audio_{name}"] = r
            info["audio_events"] = call_all(a.port, "audio_events", count=8192).get("events")
        info["state_at_end"] = state(a.port)
        try:
            call(a.port, "quit", timeout=3)
        except (OSError, ConnectionError):
            pass
    finally:
        try:
            proc.wait(timeout=15)
        except subprocess.TimeoutExpired:
            proc.kill()
        log.close()
        shutil.rmtree(cards, ignore_errors=True)

    t0 = info["briefing_ms"]
    t_end = info.get("leave_ms", 1 << 62)
    ev = [edges[k] for k in sorted(edges) if t0 - 50 <= edges[k]["host_ms"] < t_end]
    info["edges_after_leave"] = [edges[k] for k in sorted(edges) if edges[k]["host_ms"] >= t_end]
    # The load: from the briefing appearing to the last edge (load and speed-up off: the bar is full then).
    w0 = t0
    w1 = ev[-1]["host_ms"] if ev else max(v[1] for v in presents.values())
    pr = sorted((ms, f, path) for f, ms, path in presents.values() if w0 <= ms <= w1)
    gaps = [b[0] - a_[0] for a_, b in zip(pr, pr[1:])]
    steps = [b[1] - a_[1] for a_, b in zip(pr, pr[1:])]
    prev, switches = 0, 0
    for e in ev:
        if w0 <= e["host_ms"] <= w1 and e["turbo"] != prev:
            switches += 1
        prev = e["turbo"]
    summary = {
        "window_ms": w1 - w0,
        "guest_frames": (pr[-1][1] - pr[0][1]) if pr else None,
        "presents": len(pr),
        "gap_ms": {"p50": pct(gaps, 50), "p95": pct(gaps, 95), "max": max(gaps) if gaps else None,
                   "mean": round(statistics.mean(gaps), 2) if gaps else None},
        "frames_per_present": {"p50": pct(steps, 50), "max": max(steps) if steps else None},
        "turbo_edges": switches,
        "guest_fps": round(1000.0 * (pr[-1][1] - pr[0][1]) / (w1 - w0), 1) if pr and w1 > w0 else None,
    }
    prof = info.get("profile") or {}
    if prof.get("ok") and prof.get("supported") and a.top:
        summary["host_profile"] = name_profile(prof, exe, a.top)
    info["summary"] = summary
    info["edges"] = ev
    info["presents"] = pr
    (out / "load.json").write_text(json.dumps(info, indent=1))
    return summary


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", type=Path, default=EXE)
    ap.add_argument("--bios", type=Path, default=ROOT / "bios" / "SCPH1001.BIN")
    ap.add_argument("--mode", choices=sorted(MODES), default="smooth")
    ap.add_argument("--res", default="1440p", help="PSX_INTERNAL_RESOLUTION (the launcher's default)")
    ap.add_argument("--step", type=float, default=1.5, help="seconds between Cross presses on the way in")
    ap.add_argument("--idle", type=float, default=2.0, help="seconds without a read or speed-up edge before the load counts as done")
    ap.add_argument("--port", type=int, default=4371)
    ap.add_argument("--hidden", action="store_true", help="hidden window (default: visible, as a player sees it)")
    ap.add_argument("--env", action="append", default=[], metavar="K=V")
    ap.add_argument("--audio", type=int, default=0, metavar="SECONDS",
                    help="dump the last SECONDS of speaker (host.wav) and SPU (spu.wav) audio, plus audio_events")
    ap.add_argument("--leave", type=float, default=0, metavar="SECONDS",
                    help="after the load, wait SECONDS (briefing music), press Cross and keep recording --after s")
    ap.add_argument("--after", type=float, default=6.0)
    ap.add_argument("--watch", action="store_true", help="stop pressing once the new game loads: watch the cutscene")
    ap.add_argument("--top", type=int, default=25, help="host functions to list from the sampler (0: none)")
    ap.add_argument("--no-turbo", action="store_true", help="switch Fast Loading off at start (turbo_loads n=0)")
    ap.add_argument("--label", default="probe")
    a = ap.parse_args()
    out = ROOT / "analysis" / "loadprobe" / a.label
    out.mkdir(parents=True, exist_ok=True)
    print(json.dumps(run(a, out), indent=1))


if __name__ == "__main__":
    main()
