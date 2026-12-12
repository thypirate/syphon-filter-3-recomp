"""Smooth-motion flicker probe: capture a burst of presented frames from a savestate and find one-frame flashes.

Usage (from the repo root; analysis needs numpy + Pillow, e.g. build-win-tools/venv on Windows):
  python scripts/flicker_probe.py --slot 8 --buttons FFEF --label walk8
  python scripts/flicker_probe.py --slot 10 --buttons FFDF --label turn10 --mode oggeo
  python scripts/flicker_probe.py --analyze-only analysis/flicker/walk8

Launches the runtime (default build-win-pgxp/SyphonFilter3_Recompiled.exe on Windows) with a hidden window, the
settings of the Windows test launchers' "[2] Smooth" (--mode smooth; oggeo = "[3] Smooth, original geometry";
classic = "[1] Classic") and Smooth Motion on (SF3_60FPS=1), savestates from --cards (default analysis/tokyo/cards,
slots 0..11). It waits for the title, loads --slot, holds --buttons (PS1 active-low mask: FFEF up, FFDF right,
FF7F left, FFBF down) for --settle seconds, then stages a present_shot burst (PSX_PRESENT_SHOT_BURST=--frames) of
the composed frames, in presentation order: every vblank, game frames and in-between frames alike.

A flash pixel differs from both neighbouring frames by more than --diff while those neighbours agree within
--agree (--dark: and is darker than both by --diff, which skips texture shimmer on moving surfaces): something drawn for one frame only (a black strip at the screen edge, a sliver at a wall corner). The
report lists flash pixels per frame with their bounding box and writes crops of the worst frames (prev / frame /
next side by side) to <out>/crops. Output: analysis/flicker/<label>/ (burst PNGs, flicker.json, runtime.log).
Savestates are rejected after builds that change hook sites (execution cookie, header +16/+32): restamp them.
"""

import argparse
import json
import os
import re
import socket
import subprocess
import sys
import time
from pathlib import Path

# Test runs make no sound: SDL's dummy audio driver (SDL3 reads SDL_AUDIO_DRIVER, SDL2 SDL_AUDIODRIVER).
MUTED = {"SDL_AUDIO_DRIVER": "dummy", "SDL_AUDIODRIVER": "dummy"}

ROOT = Path(__file__).resolve().parent.parent
EXE = (ROOT / "build-win-pgxp" / "SyphonFilter3_Recompiled.exe" if sys.platform == "win32"
       else ROOT / "build-release" / "SyphonFilter3_Recompiled")
DISC = ROOT / "disc" / "Syphon Filter 3 (USA).cue"
STATE = 0x80121B88

# The looks the old test launchers set (SF3_SMOOTH=1, with SF3_GEOMETRY=0 for oggeo; SF3_SMOOTH=0 for classic).
# "smooth" leaves the texture filter to game.toml ("stable"), as a player's run does: forcing PSX_TEXTURE_FILTER
# hid a bug where Smooth Motion's in-betweens read only that variable (fixed 2026-12-06, sf3_scene.c render_pair).
MODES = {
    "smooth": {"PSX_GEOMETRY_CORRECTION": "1", "PSX_PERSPECTIVE_TEXTURING": "1", "PSX_PGXP_DEPTH": "0",
               "PSX_PGXP_WELD": "1", "PSX_DITHERING": "2",
               "PSX_POST_SHADER": str(ROOT / "shaders" / "polish.pfx")},
    "oggeo": {"PSX_GEOMETRY_CORRECTION": "0", "PSX_PERSPECTIVE_TEXTURING": "1", "PSX_PGXP_DEPTH": "0",
              "PSX_PGXP_WELD": "0", "PSX_TEXTURE_FILTER": "2", "PSX_DITHERING": "2",
              "PSX_POST_SHADER": str(ROOT / "shaders" / "polish_all.pfx")},
    "classic": {"PSX_GEOMETRY_CORRECTION": "0", "PSX_PERSPECTIVE_TEXTURING": "0", "PSX_PGXP_DEPTH": "0",
                "PSX_PGXP_WELD": "0", "PSX_TEXTURE_FILTER": "0", "PSX_DITHERING": "1", "PSX_POST_SHADER": ""},
}
COMMON = {"PSX_SUPERSAMPLE": "1", "PSX_AA_MODE": "off", "PSX_DYNRES": "0", "PSX_LOW_LATENCY_INPUT": "1",
          "PSX_VSYNC": "0", "PSX_RENDER_THREAD": "0", "PSX_PRESENT_THREAD": "0", "SF3_60FPS": "1"}


def call(port, cmd, timeout=15, **args):
    """One JSON command per connection (scripts/smoke_boot.py Client, one-line replies only)."""
    with socket.create_connection(("127.0.0.1", port), timeout=timeout) as sock:
        sock.sendall((json.dumps({"cmd": cmd, "id": 1, **args}) + "\n").encode())
        buf = b""
        while True:
            chunk = sock.recv(65536)
            buf += chunk
            line = buf.strip().split(b"\n", 1)[0]
            if line.startswith(b"{"):
                try:
                    return json.loads(line)
                except json.JSONDecodeError:
                    pass
            if not chunk:
                raise ConnectionError(f"no reply to {cmd}: {buf[:200]!r}")


def read_u32(port, addr):
    r = call(port, "read_ram", addr=f"0x{addr:08X}", len=4)
    h = r.get("hex") or r.get("data") or ""
    return int.from_bytes(bytes.fromhex(h[:8]), "little") if h else None


def wait_for(pred, timeout, step=0.25):
    end = time.time() + timeout
    while time.time() < end:
        v = pred()
        if v:
            return v
        time.sleep(step)
    return None


def capture(a, out):
    env = {**os.environ, **MUTED, **COMMON, **MODES[a.mode], "PSX_DEBUG_SERVER": "1",
           "PSX_PRESENT_SHOT_BURST": str(a.frames), "PSX_INTERNAL_RESOLUTION": a.res}
    env.update(kv.split("=", 1) for kv in a.env)
    exe = a.exe.resolve()
    cmd = [str(exe), "--no-launcher", "--hidden-window", "--renderer", "opengl", "--game", "game.toml",
           "--bios", str(a.bios.resolve()), "--disc", str(DISC), "--debug-port", str(a.port),
           "--memcard-dir", str(a.cards.resolve())]
    for old in out.glob("burst_*.png"):
        old.unlink()
    log = (out / "runtime.log").open("w")
    proc = subprocess.Popen(cmd, cwd=exe.parent, stdout=log, stderr=subprocess.STDOUT, env=env)
    info = {"cmd": cmd, "mode": a.mode, "slot": a.slot, "buttons": a.buttons}
    try:
        def up():
            if proc.poll() is not None:
                raise RuntimeError(f"runtime exited with {proc.returncode}")
            try:
                return call(a.port, "ping", timeout=2).get("ok")
            except OSError:
                return None
        if not wait_for(up, 30):
            raise RuntimeError("debug server never answered")
        if not wait_for(lambda: read_u32(a.port, STATE) == 4, 60):
            raise RuntimeError("title (state 4) not reached in 60 s")
        before = call(a.port, "savestate_status")
        r = call(a.port, "savestate", op="load", slot=a.slot)
        f_load = call(a.port, "input_schedule_status").get("frame", 0)
        if not r.get("ok"):
            raise RuntimeError(f"savestate load refused: {r}")
        time.sleep(1.5)
        after = call(a.port, "savestate_status")
        info["savestate_status"] = after
        if after == before or re.search(r'"(error|fail|reject)', json.dumps(after), re.I):
            # A refused state (e.g. stamped by an older build) leaves the boot running: a burst would then capture
            # the intro instead of the saved scene, and two runs would "match" without testing anything.
            raise RuntimeError(f"savestate slot {a.slot} did not load (restamp it with this build): "
                               f"{json.dumps(after)[:400]}")
        state = read_u32(a.port, STATE)
        info["state_after_load"] = state
        for args in a.mod_cmd + (["mark1"] if a.mark else []):  # e.g. "u0": the src/sf3_scene.c debug switches, for A/B in one build
            info.setdefault("mod_cmd", []).append(call(a.port, "mod_cmd", name="sf3_scene", args=args))
        axes = {k: v for k, v in (("lx", a.lx), ("ly", a.ly), ("rx", a.rx), ("ry", a.ry), ("pad_type", a.pad_type)) if v is not None}
        call(a.port, "set_input", buttons=f"0x{a.buttons}", **axes)
        if a.at_frames:  # same game moment in every run, whatever the load time
            if not wait_for(lambda: call(a.port, "input_schedule_status").get("frame", 0) >= f_load + a.at_frames,
                            120, step=0.005):
                raise RuntimeError("--at-frames never reached")
        else:
            time.sleep(a.settle)
        seq0 = call(a.port, "present_shot_seq").get("seq")
        call(a.port, "present_shot", path=str(out / "burst"))
        if not wait_for(lambda: call(a.port, "present_shot_seq").get("seq") != seq0, 60):
            raise RuntimeError("burst never completed")
        call(a.port, "clear_input")
        info["under"] = call(a.port, "mod_cmd", name="sf3_scene", args="under").get("reply")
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
    return info


def analyze(out, a):
    import numpy as np
    from PIL import Image
    files = sorted(out.glob("burst_*.png"), key=lambda p: int(p.name.split("_")[1]))
    if len(files) < 3:
        raise RuntimeError(f"only {len(files)} burst frames in {out}")
    frames = [np.asarray(Image.open(f).convert("RGB"), dtype=np.int16) for f in files]
    h, w, _ = frames[0].shape
    # --mark: in-betweens carry a corner marker (sf3_scene mark1), red alpha 1/3, green 2/3; game frames none.
    corner = (slice(0, max(32, h // 28)), slice(0, max(32, w // 38)))
    def kind(f):
        r, g, b = (float(v) for v in f[2:max(4, h // 160), 2:max(4, w // 200)].reshape(-1, 3).mean(axis=0))
        return "a" if r > 200 and g < 60 and b < 60 else "b" if g > 200 and r < 60 and b < 60 else "R"
    kinds = [kind(f) for f in frames] if a.mark else ["?"] * len(frames)
    rows, crops = [], out / "crops"
    crops.mkdir(exist_ok=True)
    for old in crops.glob("*.png"):
        old.unlink()
    for i in range(1, len(frames) - 1):
        p, c, n = frames[i - 1], frames[i], frames[i + 1]
        d_pc = np.abs(c - p).max(axis=2)
        d_cn = np.abs(c - n).max(axis=2)
        d_pn = np.abs(p - n).max(axis=2)
        m = (d_pc > a.diff) & (d_cn > a.diff) & (d_pn <= a.agree)
        if a.dark:  # only pixels darker than both neighbours (black strips, slivers), not texture shimmer
            lum_c, lum_n = c.mean(axis=2), np.minimum(p.mean(axis=2), n.mean(axis=2))
            m &= lum_c < lum_n - a.diff
        if a.mark:
            m[corner] = False
        cnt = int(m.sum())
        row = {"i": i, "file": files[i].name, "flash": cnt, "kind": kinds[i]}
        if cnt:
            ys, xs = np.nonzero(m)
            row["bbox"] = [int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max())]
            row["dark"] = round(float((c[m].mean(axis=1) < p[m].mean(axis=1)).mean()), 2)
            row["left_edge"] = int((xs < w * 0.03).sum())
        rows.append(row)
    worst = sorted((r for r in rows if r["flash"] >= a.min_flash), key=lambda r: -r["flash"])[: a.crops]
    for r in worst:
        x0, y0, x1, y1 = r["bbox"]
        pad = 24
        x0, y0, x1, y1 = max(0, x0 - pad), max(0, y0 - pad), min(w, x1 + pad + 1), min(h, y1 + pad + 1)
        trip = [frames[r["i"] + k][y0:y1, x0:x1].astype(np.uint8) for k in (-1, 0, 1)]
        Image.fromarray(np.concatenate(trip, axis=1)).save(crops / f"flash_{r['i']:03d}.png")
    total = sum(r["flash"] for r in rows)
    flashing = [r for r in rows if r["flash"] >= a.min_flash]
    summary = {"frames": len(frames), "size": [w, h], "flash_px_total": total,
               "frames_with_flash": len(flashing),
               "left_edge_px": sum(r.get("left_edge", 0) for r in rows),
               "worst": [{k: r[k] for k in ("i", "kind", "flash", "bbox", "dark", "left_edge")} for r in worst]}
    if a.mark:
        summary["kinds"] = "".join(kinds)
        summary["flash_by_kind"] = {k: sum(r["flash"] for r in rows if r["kind"] == k) for k in "Rab"}
    return summary, rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", type=Path, default=EXE)
    ap.add_argument("--bios", type=Path, default=ROOT / "bios" / "SCPH1001.BIN")
    ap.add_argument("--cards", type=Path, default=ROOT / "analysis" / "tokyo" / "cards")
    ap.add_argument("--slot", type=int, default=8)
    ap.add_argument("--buttons", default="FFEF", help="held pad mask, hex, active low (FFEF = up)")
    ap.add_argument("--lx", type=int)
    ap.add_argument("--ly", type=int)
    ap.add_argument("--rx", type=int, help="right stick x 0..255 (0x80 centre)")
    ap.add_argument("--ry", type=int)
    ap.add_argument("--pad-type", type=int, help="set_input pad_type (-1 automatic)")
    ap.add_argument("--mode", choices=sorted(MODES), default="smooth")
    ap.add_argument("--res", default="720p", help="PSX_INTERNAL_RESOLUTION")
    ap.add_argument("--frames", type=int, default=240, help="burst length in presented frames (max 240)")
    ap.add_argument("--settle", type=float, default=1.0, help="seconds of held input before the burst")
    ap.add_argument("--at-frames", type=int, default=0,
                    help="start the burst this many vblanks after the savestate load (replaces --settle)")
    ap.add_argument("--port", type=int, default=4370)
    ap.add_argument("--env", action="append", default=[], metavar="K=V")
    ap.add_argument("--mod-cmd", action="append", default=[], metavar="ARGS",
                    help="mod_cmd sf3_scene ARGS after the load (e.g. u0 = underlay off)")
    ap.add_argument("--mark", action="store_true",
                    help="label frames: in-betweens draw a corner marker (sf3_scene mark1); R game, a/b in-between")
    ap.add_argument("--label", default="probe")
    ap.add_argument("--out", type=Path)
    ap.add_argument("--analyze-only", type=Path, metavar="DIR")
    ap.add_argument("--diff", type=int, default=40, help="flash: channel difference to both neighbours")
    ap.add_argument("--agree", type=int, default=12, help="flash: neighbours agree within this")
    ap.add_argument("--min-flash", type=int, default=20, help="pixels for a frame to count as flashing")
    ap.add_argument("--crops", type=int, default=12)
    ap.add_argument("--dark", action="store_true", help="count only flashes darker than both neighbours")
    a = ap.parse_args()
    out = (a.analyze_only or a.out or ROOT / "analysis" / "flicker" / a.label).resolve()
    out.mkdir(parents=True, exist_ok=True)
    info = {}
    if not a.analyze_only:
        info = capture(a, out)
    summary, rows = analyze(out, a)
    (out / "flicker.json").write_text(json.dumps({"run": info, "summary": summary, "frames": rows}, indent=1))
    print(json.dumps(summary, indent=1))
    print(f"output in {out}")


if __name__ == "__main__":
    sys.exit(main())
