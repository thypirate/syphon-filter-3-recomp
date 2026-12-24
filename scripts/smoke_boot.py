"""Boot smoke test of this port: the shared smoke_boot.py with Syphon Filter 3's values.

Usage (from the repo root):
  python3 scripts/smoke_boot.py [--seconds 90] [--max-seconds 600] [--bios bios/SCPH1001.BIN] [--port 0]
                                [--out analysis/smoke] [--disc "disc/Syphon Filter 3 (USA).cue"]
                                [--exe build-win-pgxp/SyphonFilter3_Recompiled.exe] [--quit-wait 120] [--expect-state 4]

The game's values: the runtime (build-win-pgxp/SyphonFilter3_Recompiled.exe on Windows, the native build in CLAUDE.md;
build-release/SyphonFilter3_Recompiled elsewhere), the disc in disc/, the BIOS bios/SCPH1001.BIN and the game state
words found by static analysis (scratchpad.md): state 0x80121B88, level index 0x8012E2C4 (u16), variant flag
0x80121B78 (u8).

The test itself is port-common/tools/smoke_boot.py, a pinned copy of the ps1-recomp skill's script
(github.com/thypirate/psx-recomp-skills; port-common/tools/check_skills_sync.py fails when it drifts). This file only
passes the game's values; "python3 scripts/smoke_boot.py --help" lists the shared options, and any of them given here
wins over the defaults below. The run is muted and blocks connected pads; the debug port is a free one (--port 0). It
passes when the runtime stayed up for the whole --seconds window, the frame counter advanced, state --expect-state
(default 4 = title) was seen and the runtime quit cleanly over TCP by itself within --quit-wait seconds (default 120)
with a fresh run report. If the state has not been seen after --seconds (a slow, loaded PC), watching goes on until it
is, up to --max-seconds (default 600). Output (samples, screenshots, runtime.log, the run report, result.json) goes to
--out. This observes the native runtime only; the differential test against psx-beetle is a separate step.
"""

import argparse
import importlib.util
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
# Loaded under its own name: this file is smoke_boot too, and the probes in scripts/ import ROOT, EXE, DISC, WATCH,
# MUTED, Client, connect and read_le from it.
_spec = importlib.util.spec_from_file_location("port_common_smoke_boot",
                                               ROOT / "port-common" / "tools" / "smoke_boot.py")
shared = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(shared)

Client, connect, read_le = shared.Client, shared.connect, shared.read_le
MUTED = shared.QUIET  # test runs make no sound and take no input from connected pads

EXE = (ROOT / "build-win-pgxp" / "SyphonFilter3_Recompiled.exe" if sys.platform == "win32"
       else ROOT / "build-release" / "SyphonFilter3_Recompiled")
DISC = ROOT / "disc" / "Syphon Filter 3 (USA).cue"
BIOS = ROOT / "bios" / "SCPH1001.BIN"
WATCH = {"state": (0x80121B88, 4), "level": (0x8012E2C4, 2), "variant": (0x80121B78, 1)}


def main(argv=None):
    ap = argparse.ArgumentParser(add_help=False)
    ap.add_argument("--expect-state", type=lambda v: int(v, 0), default=4)
    own, rest = ap.parse_known_args(argv)
    args = ["--exe", str(EXE), "--disc", str(DISC), "--bios", str(BIOS), "--out", str(ROOT / "analysis" / "smoke"),
            "--seconds", "90", "--max-seconds", "600", "--interval", "10", "--quit-wait", "120",
            "--clean-quit", "--consecutive", "1", "--log-grep", "bios_backend=", "--log-grep", "bios phase:"]
    for name, (addr, size) in WATCH.items():
        args += ["--watch", f"{name}=0x{addr:08X}:{size}"]
    args += ["--expect", f"state={own.expect_state}"]
    return shared.main(args + rest)  # options given on the command line come later and win


if __name__ == "__main__":
    sys.exit(main())
