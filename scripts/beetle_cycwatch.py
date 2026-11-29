"""Guest-cycle boot anchors: at which absolute guest cycle does each backend first reach a PC?

Usage (from the repo root):
  python3 scripts/beetle_cycwatch.py [--native-exe build-reference/SyphonFilter3_Recompiled] [--label cyc1]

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

BEETLE = ROOT / "psxrecomp" / "runtime" / "build-beetle" / "psx-beetle"
ORACLE_BIOS = ROOT / "analysis" / "oracle" / "bios" / "scph5501.bin"
CPU_HZ = 33868800
ANCHORS = [
    ("SCPH-1001 shell entry", 0xBFC18000, 0x80030000),
    ("game EXE entry", 0x800FB368, 0x800FB368),
    # The native observer fires only at function entries / dispatch points, so anchors must be function
    # entries: FUN_8002c3f8 is the game-state switch; its first call is the game's first state change.
    ("first game-state change (FUN_8002c3f8)", 0x8002C3F8, 0x8002C3F8),
]


def first_hit(backend, pc, native_exe, port, timeout=150):
    env = {**os.environ, "PSX_CYC_WATCH": f"0x{pc:08X}", "PSX_CYC_WATCH_N": "1"}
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
            if entries:
                e = entries[0]
                return {"cycles": int(e["cycles"]), "pc": e.get("pc"), "anchor": r.get("anchor"),
                        "anchor_phys": r.get("anchor_phys")}
            time.sleep(0.3)
        return {"cycles": None, "error": "no hit before timeout"}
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
    a = ap.parse_args()
    rows = []
    for name, npc, bpc in ANCHORS:
        n = first_hit("native", npc, a.native_exe.resolve(), 4370)
        b = first_hit("beetle", bpc, None, 4382)
        row = {"anchor": name, "native_pc": hex(npc), "beetle_pc": hex(bpc), "native": n, "beetle": b}
        if n.get("cycles") is not None and b.get("cycles") is not None:
            d = n["cycles"] - b["cycles"]
            row["native_minus_beetle_cycles"] = d
            row["native_minus_beetle_frames"] = round(d / (CPU_HZ / 59.94), 1)
        rows.append(row)
        print(json.dumps({k: row[k] for k in row if k not in ("native", "beetle")}
                         | {"native_cycles": n.get("cycles"), "beetle_cycles": b.get("cycles")}), flush=True)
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
