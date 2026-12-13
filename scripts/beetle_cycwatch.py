"""Guest-cycle boot anchors: at which absolute guest cycle does each backend first reach a PC?

Usage (from the repo root):
  python3 scripts/beetle_cycwatch.py [--native-exe build-reference/SyphonFilter3_Recompiled] [--label cyc1]
  python3 scripts/beetle_cycwatch.py --set shell --hits 64 --label cyc2-shell   # CD/file steps inside the shell phase

For each anchor (native PC, Beetle PC) both backends boot the disc with SCPH-1001 (native LLE), no input, unpaced,
with the watch armed from power-on through PSX_CYC_WATCH (the framework's documented boot-anchor mechanism,
psxrecomp/docs/beetle-macos.md section 7). The first hit's `cycles` is the guest cycle count charged before the
anchor block. Anchors whose code runs from a ROM-keyed BIOS window have a different key on each side (the
SCPH-1001 shell is 0xBFC18000 natively, 0x80030000 in Beetle).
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
CPU_HZ = 33868800
ANCHORS = [
    ("SCPH-1001 shell entry", 0xBFC18000, 0x80030000),
    ("game EXE entry", 0x800FB368, 0x800FB368),
    # The native observer fires only at function entries / dispatch points, so anchors must be function
    # entries: FUN_8002c3f8 is the game-state switch; its first call is the game's first state change.
    ("first game-state change (FUN_8002c3f8)", 0x8002C3F8, 0x8002C3F8),
]
# Kernel/ROM entry points on the shell -> game-entry path, from the A0 table the SCPH-1001 kernel installs at
# 0x200 (read from Beetle RAM). Kernel-RAM (dispatch_key "ram") and ROM code share a PC on both sides.
SHELL_ANCHORS = [
    ("A0:54 CdInit", 0xBFC073A0, 0xBFC073A0),
    ("A0:00 open", 0x80002958, 0x80002958),
    ("A0:02 read", 0x80002B28, 0x80002B28),
    ("A0:A5 CdReadSector", 0xBFC07C1C, 0xBFC07C1C),
    ("A0:51 LoadExec", 0xBFC03AA4, 0xBFC03AA4),
    ("game EXE entry", 0x800FB368, 0x800FB368),
]


def frame_of(client, backend):
    return (client.call("ping") if backend == "beetle" else client.call("frame")).get("frame")


def hits(backend, pc, native_exe, port, n=1, until_frame=None, timeout=300):
    """First n hits of pc as [{cycles, pc}], or stop at until_frame guest frames if fewer arrive."""
    env = {**os.environ, **MUTED, "PSX_CYC_WATCH": f"0x{pc:08X}", "PSX_CYC_WATCH_N": str(n)}
    if backend == "native":
        env.update(PSX_DEBUG_SERVER="1", PSX_BIOS_HLE="0")
        cmd = [str(native_exe), "--headless", "--no-launcher", "--bios", str(ROOT / "bios" / "SCPH1001.BIN"),
               "--disc", str(DISC), "--debug-port", str(port)]
        cwd = native_exe.parent
    else:
        env.update(SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software", PSX_BEETLE_UNPACED="1")
        cmd = [str(BEETLE), str(ORACLE_BIOS), "--port", str(port), "--disc", str(DISC)]
        cwd = ORACLE_BIOS.parent.parent
    proc = subprocess.Popen(cmd, cwd=cwd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env)
    try:
        client = None
        for _ in range(200):
            try:
                client = Client(port); break
            except OSError:
                time.sleep(0.05)
        t0 = time.time()
        while time.time() - t0 < timeout:
            r = client.call("cyc_watch_dump")
            entries = r.get("entries") or []
            done = len(entries) >= n or (until_frame is not None and (frame_of(client, backend) or 0) >= until_frame)
            if done and entries:
                return {"cycles": int(entries[0]["cycles"]), "all": [int(e["cycles"]) for e in entries][:n],
                        "anchor": r.get("anchor"), "anchor_phys": r.get("anchor_phys")}
            if done:
                return {"cycles": None, "all": [], "error": f"no hit by frame {until_frame}"}
            time.sleep(0.3)
        return {"cycles": None, "all": [], "error": "no hit before timeout"}
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--native-exe", type=Path, default=EXE)
    ap.add_argument("--label", default="cyc1")
    ap.add_argument("--set", choices=("boot", "shell"), default="boot")
    ap.add_argument("--hits", type=int, default=1, help="hits to record per anchor")
    ap.add_argument("--until-frame", type=int, default=None,
                    help="stop waiting for more hits at this guest frame (default: 1500 when --hits > 1)")
    a = ap.parse_args()
    until = a.until_frame if a.until_frame is not None else (1500 if a.hits > 1 else None)
    rows = []
    for name, npc, bpc in (ANCHORS if a.set == "boot" else SHELL_ANCHORS):
        n = hits("native", npc, a.native_exe.resolve(), 4370, a.hits, until)
        b = hits("beetle", bpc, None, 4382, a.hits, until)
        row = {"anchor": name, "native_pc": hex(npc), "beetle_pc": hex(bpc), "native": n, "beetle": b}
        if n.get("cycles") is not None and b.get("cycles") is not None:
            d = n["cycles"] - b["cycles"]
            row["native_minus_beetle_cycles"] = d
            row["native_minus_beetle_frames"] = round(d / (CPU_HZ / 59.94), 1)
        rows.append(row)
        print(json.dumps({k: row[k] for k in row if k not in ("native", "beetle")}
                         | {"native_cycles": n.get("cycles"), "beetle_cycles": b.get("cycles"),
                            "native_hits": len(n["all"]), "beetle_hits": len(b["all"])}), flush=True)
    for prev, cur in zip(rows, rows[1:]):
        if all(r.get("native", {}).get("cycles") is not None and r.get("beetle", {}).get("cycles") is not None
               for r in (prev, cur)):
            dn = cur["native"]["cycles"] - prev["native"]["cycles"]
            db = cur["beetle"]["cycles"] - prev["beetle"]["cycles"]
            print(f"phase '{prev['anchor']}' -> '{cur['anchor']}': native {dn} cycles, beetle {db} cycles, "
                  f"native/beetle = {dn / db:.4f}")
    out = ROOT / "analysis" / "oracle" / a.label
    out.mkdir(parents=True, exist_ok=True)
    (out / "cycwatch.json").write_text(json.dumps(rows, indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
