"""Differential run: the recompiled runtime vs psx-beetle (Beetle PSX oracle), same disc, same BIOS, same input rules.

Usage (from the repo root):
  python3 scripts/beetle_compare.py [--label run1] [--max-seconds 150] [--gameplay-seconds 10]
                                    [--backends native,beetle] [--native-hle]

Both backends boot SCPH-1001 (native: LLE unless --native-hle; Beetle: the same dump copied as
analysis/oracle/bios/scph5501.bin, the name Beetle loads for an NTSC-U disc) and run paced at ~60 Hz.
Each backend runs alone, driven by the same state-based rules (state word 0x80121B88):
  state 4 (title): press Cross every 4 s
  state 8 (briefing): wait 3 s, press Cross
  state 0 after having been in state 8 (gameplay): keep running --gameplay-seconds, then stop
Recorded per backend: a timeline of (t, state, level, beetle frame), a screenshot on every state change and every
5 s, and at the end a 2 MB RAM dump. Output: analysis/oracle/<label>/{native,beetle}/ and compare.json with
  - the state sequence of each backend and the time each state was first reached;
  - per shared milestone, a pixel score (mean absolute difference, 0-255, on 160x120 greyscale) and a
    side-by-side montage PNG;
  - the RAM diff over the EXE image (0x80010000-0x801DC000) split into the overlay arena and the rest.
Pixel scores are a guide: the two backends render at different resolutions and are captured at slightly different
moments; the montages are the thing to look at.
"""

import argparse
import json
import os
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from smoke_boot import DISC, EXE, ROOT, Client, read_le  # noqa: E402

# Test runs make no sound: SDL's dummy audio driver (SDL3 reads SDL_AUDIO_DRIVER, SDL2 SDL_AUDIODRIVER).
MUTED = {"SDL_AUDIO_DRIVER": "dummy", "SDL_AUDIODRIVER": "dummy"}

# Windows build (build-win-beetle, retcomm pack) or the macOS one (build-beetle).
BEETLE = next((p for p in (ROOT / "psxrecomp" / "runtime" / "build-win-beetle" / "psx-beetle.exe",
                           ROOT / "psxrecomp" / "runtime" / "build-beetle" / "psx-beetle") if p.exists()),
              ROOT / "psxrecomp" / "runtime" / "build-beetle" / "psx-beetle")
ORACLE_BIOS = ROOT / "analysis" / "oracle" / "bios" / "scph5501.bin"
CROSS = 0xBFFF
STATE, LEVEL = 0x80121B88, 0x8012E2C4
ARENA = (0x80146950, 0x80170728)


# ---------- PNG helpers (8-bit RGB/RGBA, non-interlaced) ----------
def png_read(path):
    d = Path(path).read_bytes(); pos = 8; idat = b""; w = h = ct = 0
    while pos < len(d):
        n = struct.unpack(">I", d[pos:pos + 4])[0]; t = d[pos + 4:pos + 8]; c = d[pos + 8:pos + 8 + n]; pos += 12 + n
        if t == b"IHDR": w, h, _bd, ct = struct.unpack(">IIBB", c[:10])
        elif t == b"IDAT": idat += c
    raw = zlib.decompress(idat); bpp = 4 if ct == 6 else 3; stride = w * bpp
    rows, prev, i = [], bytearray(stride), 0
    for _ in range(h):
        f = raw[i]; i += 1; line = bytearray(raw[i:i + stride]); i += stride
        for x in range(stride):
            a = line[x - bpp] if x >= bpp else 0; b = prev[x]; c = prev[x - bpp] if x >= bpp else 0
            if f == 1: line[x] = (line[x] + a) & 255
            elif f == 2: line[x] = (line[x] + b) & 255
            elif f == 3: line[x] = (line[x] + (a + b) // 2) & 255
            elif f == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(bytes(line) if bpp == 3 else bytes(v for p in range(w) for v in line[p * 4:p * 4 + 3]))
        prev = line
    return w, h, rows


def png_write(path, w, h, rows):
    def chunk(t, c): return struct.pack(">I", len(c)) + t + c + struct.pack(">I", zlib.crc32(t + c) & 0xFFFFFFFF)
    data = b"".join(b"\0" + r for r in rows)
    Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                           + chunk(b"IDAT", zlib.compress(data)) + chunk(b"IEND", b""))


def resample(img, tw, th):
    w, h, rows = img
    return [bytes(b for x in range(tw) for b in rows[y * h // th][(x * w // tw) * 3:(x * w // tw) * 3 + 3])
            for y in range(th)]


def pixel_score(a, b):
    ra, rb = resample(a, 160, 120), resample(b, 160, 120)
    tot = 0
    for la, lb in zip(ra, rb):
        for x in range(0, len(la), 3):
            ga = (la[x] * 30 + la[x + 1] * 59 + la[x + 2] * 11) // 100
            gb = (lb[x] * 30 + lb[x + 1] * 59 + lb[x + 2] * 11) // 100
            tot += abs(ga - gb)
    return round(tot / (160 * 120), 2)


def montage(a, b, out):
    ra, rb = resample(a, 320, 240), resample(b, 320, 240)
    png_write(out, 640, 240, [x + y for x, y in zip(ra, rb)])


# ---------- running one backend ----------
def launch(backend, port, out, native_hle):
    log = (out / "runtime.log").open("w")
    if backend == "native":
        env = {**os.environ, **MUTED, "PSX_DEBUG_SERVER": "1"}
        if not native_hle:
            env["PSX_BIOS_HLE"] = "0"
        cmd = [str(EXE), "--hidden-window", "--no-launcher", "--renderer", "opengl",
               "--bios", str(ROOT / "bios" / "SCPH1001.BIN"), "--disc", str(DISC), "--debug-port", str(port)]
        cwd = EXE.parent
    else:
        env = {**os.environ, **MUTED, "SDL_VIDEODRIVER": "dummy", "SDL_RENDER_DRIVER": "software"}
        cmd = [str(BEETLE), str(ORACLE_BIOS), "--port", str(port), "--disc", str(DISC)]
        cwd = ORACLE_BIOS.parent.parent
    return subprocess.Popen(cmd, cwd=cwd, stdout=log, stderr=subprocess.STDOUT, env=env), log


def run_backend(backend, port, out, max_seconds, gameplay_seconds, native_hle):
    out.mkdir(parents=True, exist_ok=True)
    proc, log = launch(backend, port, out, native_hle)
    timeline, shots, first_seen = [], [], {}
    try:
        client = None
        for _ in range(120):
            if proc.poll() is not None:
                raise RuntimeError(f"{backend} exited early ({proc.returncode})")
            try:
                client = Client(port); break
            except OSError:
                time.sleep(0.5)
        if client is None:
            raise RuntimeError(f"{backend}: debug server never answered")
        t0 = time.time(); last_state = None; last_shot = -99.0; seen_briefing = False
        next_press = None; gameplay_since = None
        while (now := time.time() - t0) < max_seconds:
            state = read_le(client, STATE, 4); level = read_le(client, LEVEL, 2)
            frame = client.call("ping").get("frame") if backend == "beetle" else None
            timeline.append({"t": round(now, 2), "state": state, "level": level, "frame": frame})
            if state not in first_seen:
                first_seen[state] = round(now, 2)
            changed = state != last_state
            if changed or now - last_shot >= 5:
                name = f"{len(shots):03d}_t{int(now):03d}_s{state}.png"
                r = client.call("screenshot_file", path=str(out / name))
                ok = bool(r.get("ok")) and (out / name).exists()
                shots.append({"t": round(now, 2), "state": state, "file": name, "on_change": changed, "ok": ok})
                if ok or not changed:
                    last_shot = now
            if changed:
                next_press = now + (3 if state == 8 else 4) if state in (4, 8) else None
            last_state = state
            if state == 8:
                seen_briefing = True
            if state in (4, 8) and next_press is not None and now >= next_press:
                client.call("set_input", buttons=f"0x{CROSS:04X}"); time.sleep(0.25); client.call("clear_input")
                next_press = now + 4
            if state == 0 and seen_briefing:
                gameplay_since = gameplay_since or now
                if now - gameplay_since >= gameplay_seconds:
                    break
            time.sleep(0.25)
        name = f"{len(shots):03d}_final_s{last_state}.png"
        r = client.call("screenshot_file", path=str(out / name))
        shots.append({"t": round(time.time() - t0, 2), "state": last_state, "file": name, "final": True,
                      "ok": bool(r.get("ok")) and (out / name).exists()})
        ram = client.call("read_ram", addr="0x80000000", len=0x200000, timeout=60)
        (out / "ram.bin").write_bytes(bytes.fromhex(ram.get("hex", "")))
        try:
            client.call("quit")
        except (OSError, ConnectionError):
            pass
    finally:
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.terminate()
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                proc.kill()
        log.close()
    result = {"backend": backend, "first_seen": first_seen, "timeline": timeline, "shots": shots,
              "reached_gameplay": 0 in first_seen and 8 in first_seen}
    (out / "run.json").write_text(json.dumps(result, indent=1))
    return result


def state_sequence(timeline):
    seq = []
    for row in timeline:
        if not seq or seq[-1] != row["state"]:
            seq.append(row["state"])
    return seq


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--label", default="run1")
    ap.add_argument("--max-seconds", type=float, default=150)
    ap.add_argument("--gameplay-seconds", type=float, default=10)
    ap.add_argument("--backends", default="native,beetle")
    ap.add_argument("--native-hle", action="store_true", help="native uses the HLE boot (default: LLE, like Beetle)")
    ap.add_argument("--compare-only", action="store_true", help="re-run the comparison on an existing label")
    a = ap.parse_args()
    base = ROOT / "analysis" / "oracle" / a.label
    runs = {}
    for i, backend in enumerate(a.backends.split(",")):
        if a.compare_only:
            runs[backend] = json.loads((base / backend / "run.json").read_text())
            continue
        print(f"running {backend} ...", flush=True)
        runs[backend] = run_backend(backend, 4370 + 12 * i, base / backend, a.max_seconds, a.gameplay_seconds,
                                    a.native_hle)
        print(f"  {backend}: states {state_sequence(runs[backend]['timeline'])} first_seen {runs[backend]['first_seen']}",
              flush=True)
    cmp = {"label": a.label, "native_boot": "HLE" if a.native_hle else "LLE"}
    if {"native", "beetle"} <= runs.keys():
        n, b = runs["native"], runs["beetle"]
        cmp["state_sequence"] = {"native": state_sequence(n["timeline"]), "beetle": state_sequence(b["timeline"])}
        cmp["first_seen"] = {"native": n["first_seen"], "beetle": b["first_seen"]}
        milestones = []
        for key, pick in (("title (first state 4)", lambda s: s["state"] == 4),
                          ("briefing (first state 8)", lambda s: s["state"] == 8),
                          ("gameplay start (state 0 after briefing)", None),
                          ("final", lambda s: s.get("final"))):
            def find(run):
                shots = [s for s in run["shots"] if s.get("ok", True) and (base / run["backend"] / s["file"]).exists()]
                if pick is not None:
                    return next((s for s in shots if pick(s)), None)
                seen8 = False
                for s in shots:
                    seen8 = seen8 or s["state"] == 8
                    if seen8 and s["state"] == 0:
                        return s
                return None
            sn, sb = find(n), find(b)
            if not (sn and sb):
                milestones.append({"milestone": key, "missing": [k for k, v in (("native", sn), ("beetle", sb)) if not v]})
                continue
            fn, fb = base / "native" / sn["file"], base / "beetle" / sb["file"]
            ia, ib = png_read(fn), png_read(fb)
            out = base / f"montage_{len(milestones)}.png"
            montage(ia, ib, out)
            milestones.append({"milestone": key, "native": sn["file"], "beetle": sb["file"],
                               "native_size": ia[:2], "beetle_size": ib[:2], "pixel_mad": pixel_score(ia, ib),
                               "montage": out.name})
        cmp["milestones"] = milestones
        rn, rb = (base / "native" / "ram.bin").read_bytes(), (base / "beetle" / "ram.bin").read_bytes()
        if len(rn) == len(rb) == 0x200000:
            def diff(lo, hi):
                lo -= 0x80000000; hi -= 0x80000000
                return sum(1 for i in range(lo, hi, 4) if rn[i:i + 4] != rb[i:i + 4])
            exe = (0x80010000, 0x801DC000)
            arena = diff(*ARENA); total = diff(*exe)
            cmp["ram_diff_words"] = {"exe_image_total": total, "overlay_arena": arena,
                                     "exe_outside_arena": total - arena,
                                     "words_in_exe_image": (exe[1] - exe[0]) // 4}
            exe_file = (ROOT / "disc" / "SCUS_946.40").read_bytes()[0x800:]
            def vs_file(ram):
                lo = 0x80010000 - 0x80000000
                return sum(1 for i in range(0, 0x1CC000, 4)
                           if not (ARENA[0] - 0x80010000 <= i < ARENA[1] - 0x80010000)
                           and ram[lo + i:lo + i + 4] != exe_file[i:i + 4])
            cmp["exe_words_changed_vs_file_outside_arena"] = {"native": vs_file(rn), "beetle": vs_file(rb)}
    (base / "compare.json").write_text(json.dumps(cmp, indent=1))
    print(json.dumps({k: v for k, v in cmp.items()}, indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
