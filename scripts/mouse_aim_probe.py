"""Capture the guest mouse-aim trace while an input schedule drives the game."""

import argparse
import csv
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from smoke_boot import DISC, MUTED, ROOT, connect

COLUMNS = ("sequence", "frame", "path", "mode", "player", "vector", "sp",
           "stock_yaw", "stock_pitch", "injected_yaw", "injected_pitch",
           "old_yaw", "old_pitch", "applied_yaw", "applied_pitch", "view_yaw", "view_pitch")


def probe(args):
    build = args.exe.resolve().parent
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    cards = out / "cards"
    cards.mkdir(exist_ok=True)
    if args.cards:
        shutil.copytree(args.cards.resolve(), cards, dirs_exist_ok=True,
                        ignore=shutil.ignore_patterns("replays", "*backup*"))
    # The shipped default is intentionally off. Enable the package and aim
    # option only in this isolated build tree so the probe can exercise hooks.
    (build / "mods" / "state.toml").write_text(
        'format_version = 2\n\n'
        '[[feature]]\n'
        'package_id = "sf3.enhancement.mouse-aim"\n'
        'id = "mouse-aim"\n'
        'enabled = true\n'
        '[feature.values]\n'
        'aim = "on"\n'
        f'sensitivity = "{args.sensitivity}"\n'
        f'walk_turn = "{args.walk_turn}"\n', encoding="utf-8")
    scratch = out / "tmp"
    scratch.mkdir(exist_ok=True)

    env = {key: value for key, value in os.environ.items() if not key.startswith(("PSX_", "SF3_"))}
    env.update(MUTED, TEMP=str(scratch), TMP=str(scratch), PSX_DEBUG_SERVER="1",
               PSX_INPUT_SCHEDULE=str(args.schedule.resolve()), PSX_CYC_WATCH=args.anchor,
               PSX_CYC_WATCH_N="1", PSX_REPLAY_RECORD_BOOT="0", PSX_INTERNAL_RESOLUTION="1x",
               PSX_BIOS_HLE="0", PSX_BIOS_HLE_KEEP_INTRO="1", PSX_VSYNC="0",
               PSX_FRAME_TRACE="1", PSX_FNTRACE_ARM="0x80054BC4",
               SF3_WIDESCREEN=args.aspect, SF3_60FPS=str(args.smooth))
    if args.record:
        env.update(PSX_REPLAY_RECORD_BOOT="1", PSX_REPLAY_RECORD_FILE=str(out / "session.psxrpl"))
    command = [str(args.exe.resolve()), "--no-launcher", "--game", str(build / "game.toml"),
               "--bios", str(args.bios.resolve()), "--disc", str(args.disc.resolve()),
               "--debug-port", str(args.port), "--memcard-dir", str(cards)]
    command += ["--hidden-window"] if args.display else ["--headless"]
    with (out / "runtime.txt").open("w") as log:
        proc = subprocess.Popen(command, cwd=out, env=env, stdout=log, stderr=subprocess.STDOUT)
        client = None
        paused = False
        try:
            client = connect(args.port, proc, time.time() + 180)
            if not client:
                raise RuntimeError(f"No debug connection. See {log.name}.")
            if args.slot is not None:
                deadline = time.monotonic() + 150
                while time.monotonic() < deadline:
                    status = client.call("read_ram", addr="0x80121B88", len=4)
                    if status.get("hex") == "04000000":
                        break
                    time.sleep(.15)
                else:
                    raise RuntimeError("Title did not arrive before savestate request")
                before = client.call("savestate_status")
                if not before.get("ok"):
                    raise RuntimeError(f"Could not inspect savestate status: {before}")
                load = client.call("savestate", op="load", slot=args.slot)
                if not load.get("ok"):
                    raise RuntimeError(f"Load failed {load}")
                deadline = time.monotonic() + 30
                while time.monotonic() < deadline:
                    receipt = client.call("savestate_status")
                    if (receipt.get("ok") and receipt.get("generation") != before.get("generation")
                            and not receipt.get("pending")):
                        break
                    time.sleep(.005)
                else:
                    raise RuntimeError(f"Savestate load did not finish: {receipt}")
                if not receipt.get("last_ok") or receipt.get("last_slot") != args.slot:
                    raise RuntimeError(f"Savestate load refused: {receipt}")
                scene = client.call("read_ram", addr="0x80121B88", len=4)
                expected_state = args.expected_state.to_bytes(4, "little").hex()
                if scene.get("hex") != expected_state:
                    raise RuntimeError(f"Loaded state {scene.get('hex')} does not match {expected_state}")
                level = client.call("read_ram", addr="0x8012E2C4", len=4)
                if args.expected_level is not None:
                    expected = args.expected_level.to_bytes(4, "little").hex()
                    if level.get("hex") != expected:
                        raise RuntimeError(f"Loaded level {level.get('hex')} does not match {expected}")
            deadline = time.monotonic() + 250
            records = {}
            cursor = 0
            started = False
            last = {}
            while time.monotonic() < deadline:
                if proc.poll() is not None:
                    raise RuntimeError(f"Runtime quit with status {proc.returncode}. See {log.name}.")
                tick = client.call("input_schedule_status")
                if tick.get("error"):
                    raise RuntimeError(f"Schedule rejected {tick}")
                if not started and tick["rel_frame"] >= args.start:
                    origin = tick["frame"] - tick["rel_frame"]
                    begin = client.call("mod_cmd", name="sf3_mouse_aim", args=args.trace)["reply"]
                    if "enabled=1 errors=0x0" not in begin:
                        raise RuntimeError(begin)
                    started = True
                if started:
                    # Request a pause one frame before the endpoint so the
                    # host-thread command can settle on the requested frame.
                    # The exact settled frame is asserted below; reject an
                    # early or late pause rather than hash another frame.
                    pause_trigger = args.end - 1
                    if not paused and tick["rel_frame"] >= pause_trigger:
                        pause = client.call("host_pause", on=1)
                        if not pause.get("ok"):
                            raise RuntimeError(f"Could not pause at schedule endpoint: {pause}")
                        previous = client.call("input_schedule_status")
                        stable = 0
                        settle_deadline = time.monotonic() + 5
                        while time.monotonic() < settle_deadline and stable < 3:
                            time.sleep(.02)
                            current = client.call("input_schedule_status")
                            if (current.get("frame") == previous.get("frame") and
                                    current.get("rel_frame") == previous.get("rel_frame")):
                                stable += 1
                            else:
                                stable = 0
                            previous = current
                        if stable < 3 or previous.get("rel_frame") != args.end:
                            raise RuntimeError(f"Runtime did not settle into pause: {previous}")
                        tick = previous
                        paused = True
                    message = client.call("mod_cmd", name="sf3_mouse_aim", args=str(cursor))["reply"]
                    lines = message.splitlines()
                    last = dict(field.split("=", 1) for field in lines[0].split())
                    if int(last["oldest"]) > cursor:
                        raise RuntimeError(f"Aim trace overran at record {cursor}")
                    for row in lines[1:]:
                        fields = row.split()
                        if len(fields) != len(COLUMNS):
                            raise RuntimeError(f"Malformed aim trace row {row}")
                        records[int(fields[0])] = fields
                        cursor = int(fields[0]) + 1
                    if paused and int(last["next"]) == cursor:
                        break
                time.sleep(.001 if started else .15)
            else:
                raise RuntimeError(f"Timed out at {tick}")
            with (out / "aim.csv").open("w", newline="") as file:
                writer = csv.writer(file)
                writer.writerow(("relative_frame", *COLUMNS))
                writer.writerows((int(row[1]) - origin, *row) for row in records.values())
            status = {"anchor_frame": origin, "schedule": tick, "paused": paused,
                      "paused_relative_frame": tick["rel_frame"], "mod": last, "samples": len(records)}
            status["function_trace"] = client.call("fntrace_dump", target_lo="0x80054BC4",
                                                    target_hi="0x80054BC5", count=32)
            status["ram"] = {
                "game_state": client.call("read_ram", addr="0x80121B88", len=4).get("hex"),
                "transition": client.call("read_ram", addr="0x80121B8C", len=4).get("hex"),
                "level": client.call("read_ram", addr="0x8012E2C4", len=4).get("hex"),
                "player_one": client.call("read_ram", addr="0x8012D890", len=4).get("hex"),
                "player_pad": client.call("read_ram", addr="0x8012622C", len=4).get("hex"),
                "view_controllers": client.call("read_ram", addr="0x80122320", len=8).get("hex"),
                "aim_site": client.call("read_ram", addr="0x80054CD0", len=4).get("hex"),
                "walk_site": client.call("read_ram", addr="0x80054F30", len=4).get("hex"),
            }
            if args.expected_state is not None:
                expected = args.expected_state.to_bytes(4, "little").hex()
                if status["ram"]["game_state"] != expected:
                    raise RuntimeError(f"Paused game state {status['ram']['game_state']} does not match {expected}")
            if args.expected_level is not None:
                expected = args.expected_level.to_bytes(4, "little").hex()
                if status["ram"]["level"] != expected:
                    raise RuntimeError(f"Paused level {status['ram']['level']} does not match {expected}")
            player = status["ram"]["player_one"]
            player_addr = int.from_bytes(bytes.fromhex(player), "little") if player else 0
            if player_addr:
                for name, offset, size in (("aim_mode", 0x24C, 4), ("aim_yaw", 0x220, 4),
                                           ("aim_pitch", 0x224, 4), ("weapon", -0x10, 4)):
                    address = player_addr + offset if offset >= 0 else 0x8012D880
                    status["ram"][name] = client.call("read_ram", addr=f"0x{address:08X}", len=size).get("hex")
            if args.ram_digest or args.ram_dump:
                full_ram = client.call("read_ram", timeout=60, addr="0x80000000", len=0x200000)
                ram_bytes = bytes.fromhex(full_ram["hex"])
                status["ram_sha256"] = hashlib.sha256(ram_bytes).hexdigest()
                if args.ram_dump:
                    (out / "ram.bin").write_bytes(ram_bytes)
            if args.display:
                status["latency"] = client.call("latency", window=120, count=120, raw=1)
            (out / "result.json").write_text(json.dumps(status, indent=2), encoding="utf-8")
            print(status["samples"], "aim updates", flush=True)
        finally:
            if client and proc.poll() is None:
                try:
                    if paused:
                        client.call("host_pause", on=0)
                    client.call("quit")
                except OSError:
                    pass
            try:
                proc.wait(timeout=45)
            except subprocess.TimeoutExpired:
                proc.terminate()
                proc.wait(timeout=25)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--schedule", type=Path, required=True)
    parser.add_argument("--start", type=int, default=0)
    parser.add_argument("--end", type=int, required=True)
    parser.add_argument("--anchor", default="0x800FB368")
    parser.add_argument("--port", type=int, default=4580, choices=range(4580, 4590))
    parser.add_argument("--bios", type=Path, default=ROOT / "bios/SCPH1001.BIN")
    parser.add_argument("--disc", type=Path, default=DISC)
    parser.add_argument("--cards", type=Path)
    parser.add_argument("--slot", type=int)
    parser.add_argument("--expected-level", type=int,
                        help="require this game level-table index after loading --slot")
    parser.add_argument("--expected-state", type=int, default=0,
                        help="require this gameplay-state word after loading --slot (default: 0)")
    parser.add_argument("--aspect", choices=("4:3", "16:9"), default="4:3")
    parser.add_argument("--smooth", type=int, choices=(0, 1), default=0)
    parser.add_argument("--display", action="store_true")
    parser.add_argument("--record", action="store_true")
    parser.add_argument("--trace", choices=("on", "off"), default="on")
    parser.add_argument("--ram-digest", action="store_true",
                        help="hash all 2 MiB of guest RAM after the schedule")
    parser.add_argument("--ram-dump", action="store_true",
                        help="save the 2 MiB RAM image too (implies --ram-digest)")
    parser.add_argument("--sensitivity", choices=("slow", "normal", "fast"), default="normal")
    parser.add_argument("--walk-turn", choices=("true", "false"), default="true")
    probe(parser.parse_args())


if __name__ == "__main__":
    main()
