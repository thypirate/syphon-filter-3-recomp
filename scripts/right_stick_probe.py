"""Exercise a save with timed DualShock input and capture the camera and display."""

import argparse
from functools import partial
import json
import os
from pathlib import Path
import struct
import subprocess
import time

from flicker_probe import COMMON, DISC, MODES, MUTED, ROOT, STATE, analyze, call, wait_for


FOLLOW = 0x8012B5A0
PLAYER_FOLLOW = 0x8012B62C
PAD = 0x8012622C
DECODED_PAD = 0x8012604C
VIEW = 0x8012D120
VIEW_CONTROLLERS = 0x80122320


def memory(request, address, length):
    return bytes.fromhex(request("read_ram", addr=hex(address), len=length)["hex"])


def word(request, address):
    return int.from_bytes(memory(request, address, 4), "little")


def snapshot(request, controller_slot):
    state = word(request, STATE)
    pad = memory(request, PAD, 8)
    model, *pivot = struct.unpack("<Iiii", memory(request, FOLLOW, 16))
    player, *player_pivot = struct.unpack("<Iiii", memory(request, PLAYER_FOLLOW, 16))
    rotation = memory(request, VIEW, 32)
    controllers = struct.unpack("<II", memory(request, controller_slot, 8))
    controller = controllers[0]
    view = word(request, controller) if 0x80010000 <= controller < 0x801FF000 else 0
    node = word(request, view) if 0x80010000 <= view < 0x801FF000 else 0
    camera = memory(request, node, 36) if 0x80010000 <= node < 0x801FF000 else b""
    profile = word(request, controller + 0xA4) if view else 0
    stock_eye = struct.unpack("<iii", memory(request, profile + 0x51C, 12)) \
        if 0x80010000 <= profile <= 0x801FFAD8 else None
    return {
        "state": state, "transition": word(request, STATE + 4), "pad": pad.hex(),
        "decoded_pad": memory(request, DECODED_PAD, 10).hex(),
        "model": hex(model), "pivot": pivot,
        "player": hex(player), "player_pivot": player_pivot,
        "actor": list(struct.unpack("<9h2xiiiI", memory(request, player, 36)))
        if 0x80010000 <= player < 0x801FF000 else None,
        "view_matrix": list(struct.unpack("<9h2xiii", rotation)),
        "controller_slot": hex(controller_slot), "controllers": list(map(hex, controllers)),
        "view": hex(view), "node": hex(node),
        "camera": list(struct.unpack("<9h2xiiiI", camera)) if camera else None,
        "profile": struct.pack("<I", profile).hex() if view else None,
        "profile_address": hex(profile),
        "stock_eye": stock_eye,
        "view_mode": word(request, controller + 0x134) if view else None,
    }


def capture(args):
    request = partial(call, args.port)
    exe = args.exe.resolve()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    env = {
        **os.environ, **MUTED, **COMMON, **MODES[args.mode],
        "PSX_DEBUG_SERVER": "1", "PSX_REPLAY_RECORD_BOOT": "0",
        "PSX_INTERNAL_RESOLUTION": args.res,
        "PSX_PRESENT_SHOT_BURST": str(sum(step[0] for step in args.steps)) if args.burst else "1",
        "SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS": "0", "SDL_XINPUT_ENABLED": "0",
        "SDL_JOYSTICK_RAWINPUT": "0", "SDL_JOYSTICK_HIDAPI": "0",
        "SDL_JOYSTICK_WGI": "0", "SDL_DIRECTINPUT_ENABLED": "0",
        "SDL_JOYSTICK_DIRECTINPUT": "0", "SDL_JOYSTICK_GAMEINPUT": "0",
        # Some pads (a Steam Controller) get past those switches: ignore every device but one that does not exist.
        "SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT": "0x0001/0x0001",
        **dict(option.split("=", 1) for option in args.env),
    }
    command = [str(exe), "--no-launcher", "--hidden-window", "--renderer", "opengl",
               "--game", "game.toml", "--bios", str(args.bios.resolve()),
               "--disc", str(args.disc.resolve()), "--debug-port", str(args.port),
               "--memcard-dir", str(args.cards.resolve())]
    results = {"slot": args.slot, "mode": args.mode, "env": args.env, "phases": []}
    with (out / "runtime.log").open("w") as log:
        proc = subprocess.Popen(command, cwd=exe.parent, env=env, stdout=log, stderr=subprocess.STDOUT)
        try:
            def listening():
                if proc.poll() is not None:
                    raise RuntimeError(f"Runtime exited with status {proc.returncode}. See {log.name}.")
                try:
                    return request("ping", timeout=1).get("ok")
                except OSError:
                    return False

            if not wait_for(listening, 20) or not wait_for(lambda: word(request, STATE) == 4, 60):
                raise RuntimeError(f"Runtime did not reach the title. See {log.name}.")
            for pc in (0x8002203C, 0x80036134, 0x80031F2C, 0x80031FC4, 0x8003570C, 0x80031B18):
                request("fntrace_arm", target=hex(pc))
            load = request("savestate", op="load", slot=args.slot)
            if not load.get("ok"):
                raise RuntimeError(f"Savestate load refused: {load}")
            status = wait_for(lambda: (reply if (reply := request("savestate_status"))["generation"]
                                       and not reply["pending"] else None), 10)
            if not status or not status["last_ok"]:
                raise RuntimeError(f"Savestate load failed: {status}. See {log.name}.")
            results["savestate"] = status
            time.sleep(args.settle)
            results["words"] = {hex(pc): memory(request, pc, 4).hex()
                                for pc in (0x800220D4, 0x800361C0, 0x800361E8, 0x800357C4)}
            controller_slot = VIEW_CONTROLLERS
            def frame():
                return request("input_schedule_status")["frame"]

            scene = partial(request, "mod_cmd", name="sf3_scene")
            collision = partial(request, "mod_cmd", name="sf3_camera")
            scene(args="mark1")
            request("wtrace_clear")
            request("wtrace_range", lo=hex(VIEW), hi=hex(VIEW + 32))
            if args.burst:
                seq = request("present_shot_seq")["seq"]
                request("present_shot", path=str(out / "burst"))
            for duration, buttons, rx, ry, lx, ly in args.steps:
                request("set_input", buttons=f"0x{buttons:04x}", rx=rx, ry=ry, lx=lx, ly=ly, pad_type=1)
                first = frame()
                phase = {"input": [buttons, rx, ry, lx, ly], "start": first,
                         "initial": snapshot(request, controller_slot), "samples": []}
                trace = {}
                deadline = time.monotonic() + 30
                while (current := frame()) < first + duration:
                    if time.monotonic() >= deadline:
                        raise RuntimeError(f"Frame counter did not reach {first + duration}")
                    for row in json.loads(collision(args="l").get("reply") or "[]"):
                        trace[row[0]] = row
                    if not phase["samples"] or current - phase["samples"][-1][0] >= 6:
                        phase["samples"].append([current, snapshot(request, controller_slot)])
                    time.sleep(0.005)
                phase["end"] = current
                phase["final"] = snapshot(request, controller_slot)
                phase["collision"] = list(trace.values())
                results["phases"].append(phase)
            if args.burst and not wait_for(lambda: request("present_shot_seq")["seq"] != seq, 30):
                raise RuntimeError("Present capture timed out")
            if args.quiet_seconds:
                # The command and screenshot workload perturbs presentation timings.
                time.sleep(args.quiet_seconds)
            results["pacing"] = request("latency", window=120, count=120, raw=1)
            results["settled"] = snapshot(request, controller_slot)
            results["scene"] = scene(args="").get("reply")
            results["orbit_status"] = request("mod_cmd", name="sf3_right_stick_camera").get("reply")
            results["camera_yaw"] = collision(args="y").get("reply")
            results["trace"] = request("fntrace_dump", count=1600)
            results["view_writes"] = request("wtrace_dump", addr_lo=hex(VIEW), addr_hi=hex(VIEW + 32), count=60)
        finally:
            if proc.poll() is None:
                try:
                    request("quit", timeout=2)
                    proc.wait(timeout=5)
                except (OSError, ConnectionError, subprocess.TimeoutExpired):
                    proc.kill()
                    proc.wait()
    if args.burst:
        args.mark, args.diff, args.agree, args.dark, args.min_flash, args.crops = True, 40, 12, False, 20, 6
        results["flicker"], results["flash_frames"] = analyze(out, args)
    (out / "run.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
    for phase in results["phases"]:
        print(phase["input"], phase["initial"]["pad"], phase["final"]["pad"],
              phase["initial"]["player_pivot"], phase["final"]["player_pivot"],
              phase["initial"]["view_matrix"][9:], phase["final"]["view_matrix"][9:])


def parse_step(value):
    fields = value.split(":")
    if len(fields) not in (4, 6):
        raise argparse.ArgumentTypeError("expected frames:buttons:rx:ry[:lx:ly]")
    duration = int(fields[0])
    buttons = int(fields[1], 16)
    axes = list(map(int, fields[2:])) + ([128, 128] if len(fields) == 4 else [])
    if duration < 1 or not 0 <= buttons <= 65535 or any(not 0 <= axis <= 255 for axis in axes):
        raise argparse.ArgumentTypeError("input values are out of range")
    return duration, buttons, *axes


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--cards", type=Path, required=True, help="directory with scratch copies of the saves")
    parser.add_argument("--bios", type=Path, default=ROOT / "bios" / "SCPH1001.BIN")
    parser.add_argument("--disc", type=Path, default=DISC)
    parser.add_argument("--slot", type=int, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--port", type=int, choices=range(4515, 4520), default=4515)
    parser.add_argument("--mode", choices=MODES, default="smooth")
    parser.add_argument("--res", default="720p")
    parser.add_argument("--settle", type=float, default=0.8)
    parser.add_argument("--quiet-seconds", type=float, default=0, help="sample frame pacing after a quiet interval")
    parser.add_argument("--env", action="append", default=[], metavar="KEY=VALUE")
    parser.add_argument("--step", dest="steps", action="append", required=True, type=parse_step)
    parser.add_argument("--burst", action="store_true")
    capture(parser.parse_args())
