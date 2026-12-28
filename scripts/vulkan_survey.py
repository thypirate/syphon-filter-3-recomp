"""Vulkan survey: run the same build with OpenGL and Vulkan and compare their pictures.

Usage (from the repo root):
  python3 scripts/vulkan_survey.py --exe <runtime> --disc <disc.cue> --bios <BIOS> --out <new folder>
      [--port 4595] [--against vulkan|opengl|software] [--schedule inputs/eq/tokyo_actions.txt]
      [--frames 700,1250,1600,1750,2000,2300,2450,2550,2700]

The first run uses OpenGL; --against picks the second renderer (default
vulkan). Both runs use the same input schedule, the same fixed settings from
port-common/tools/smooth_gate.py and the constants from the brief:
SF3_WIDESCREEN=4:3, SF3_60FPS=0, 1x internal resolution, no dithering, no
post shader, no render/present thread and nearest filtering. The game is
paused with PSX_X_DEBUG_PAUSE=1, stepped to each listed frame counted from
game entry (PSX_CYC_WATCH 0x800FB368), and a screenshot_file is taken there.
A frame whose display is disabled is recorded as no_picture; both blank
pictures are recorded as blank. The two PNGs of each compared frame are
decoded with zlib and compared (including colours and strong differences);
the per-frame guest fingerprints are compared too. Output is one line per
frame and one SUMMARY {json} line without paths.

Exit status: 0 all frames compared (visible differences are reported), 2
incomplete (setup error, renderer fallback, no_picture, blank, missing
picture, lost connection, early exit, size mismatch, guest-state difference,
decode error).
"""
import argparse
import importlib.util
import json
import os
import subprocess
import sys
import zlib
from collections import namedtuple
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# Load the shared gate helpers under a private name, like scripts/smoke_boot.py.
_spec = importlib.util.spec_from_file_location(
    "port_common_smooth_gate", ROOT / "port-common" / "tools" / "smooth_gate.py")
shared = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(shared)

Game = shared.Game
GateError = shared.GateError
FIXED = shared.FIXED
QUIET = shared.QUIET
check_port = shared.check_port

ANCHOR = 0x800FB368          # game EXE entry (scripts/determinism_probe.py)
DEFAULT_SCHEDULE = ROOT / "inputs" / "eq" / "tokyo_actions.txt"
DEFAULT_FRAMES = "700,1250,1600,1750,2000,2300,2450,2550,2700"
ANCHOR_BY_FRAME = 3000       # scripts/determinism_probe.py: game entry normally before this frame
BOOT_TIMEOUT = 900           # seconds for a first run (BIOS module compile)
QUIT_WAIT = 10
TERMINATE_WAIT = 5

SETTINGS = {
    "SF3_WIDESCREEN": "4:3",
    "SF3_60FPS": "0",
    "PSX_INTERNAL_RESOLUTION": "1x",
    "PSX_SUPERSAMPLE": "1",
    "PSX_DYNRES": "0",
    "PSX_VSYNC": "0",
    "PSX_RENDER_THREAD": "0",
    "PSX_PRESENT_THREAD": "0",
    "PSX_PGXP_DEPTH": "0",
    "PSX_DITHERING": "0",
    "PSX_TEXTURE_FILTER": "0",
    "PSX_AA_MODE": "off",
    "PSX_POST_SHADER": "",
}


class SurveyError(RuntimeError):
    def __init__(self, code: str, detail: str = ""):
        super().__init__(detail or code)
        self.code = code
        self.detail = detail or code


Picture = namedtuple("Picture", "width height rgb")


def parse_frames(text: str) -> list[int]:
    try:
        frames = [int(part.strip()) for part in text.split(",") if part.strip()]
    except ValueError as err:
        raise argparse.ArgumentTypeError(f"bad --frames {text!r}: expected comma-separated integers") from err
    if not frames:
        raise argparse.ArgumentTypeError("--frames must contain at least one frame")
    if any(frame < 0 for frame in frames):
        raise argparse.ArgumentTypeError("--frames must be zero or positive")
    return sorted(set(frames))


def _paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def decode_png(path: Path) -> Picture:
    """Decode an 8-bit, non-interlaced PNG to RGB bytes. Raises SurveyError on bad input."""
    data = Path(path).read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise SurveyError("png_error", f"not a PNG: {path}")
    pos = 8
    width = height = color_type = None
    bit_depth = interlace = None
    idat = bytearray()
    palette = None
    while pos + 8 <= len(data):
        length = int.from_bytes(data[pos:pos + 4], "big")
        if pos + 12 + length > len(data):
            raise SurveyError("png_error", f"truncated PNG: {path}")
        chunk_type = data[pos + 4:pos + 8]
        payload = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if chunk_type == b"IHDR":
            if length != 13:
                raise SurveyError("png_error", f"bad IHDR: {path}")
            width = int.from_bytes(payload[0:4], "big")
            height = int.from_bytes(payload[4:8], "big")
            bit_depth, color_type = payload[8], payload[9]
            compression, filter_method, interlace = payload[10], payload[11], payload[12]
            if compression != 0 or filter_method != 0:
                raise SurveyError("png_error", f"unsupported PNG compression/filter: {path}")
        elif chunk_type == b"PLTE":
            palette = payload
        elif chunk_type == b"IDAT":
            idat.extend(payload)
        elif chunk_type == b"IEND":
            break
    if width is None or height is None or not idat:
        raise SurveyError("png_error", f"missing PNG header/data: {path}")
    if bit_depth != 8 or interlace != 0:
        raise SurveyError("png_error", f"PNG must be 8-bit non-interlaced: {path}")
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(color_type)
    if channels is None:
        raise SurveyError("png_error", f"unsupported PNG colour type {color_type}: {path}")
    try:
        raw = zlib.decompress(bytes(idat))
    except zlib.error as err:
        raise SurveyError("png_error", f"zlib error in {path}: {err}") from err
    stride = width * channels
    need = height * (stride + 1)
    if len(raw) < need or width <= 0 or height <= 0:
        raise SurveyError("png_error", f"short PNG image data: {path}")
    rows = bytearray()
    prev = bytearray(stride)
    for y in range(height):
        base = y * (stride + 1)
        filt = raw[base]
        cur = bytearray(raw[base + 1:base + 1 + stride])
        if filt == 1:
            for i in range(channels, stride):
                cur[i] = (cur[i] + cur[i - channels]) & 0xFF
        elif filt == 2:
            for i in range(stride):
                cur[i] = (cur[i] + prev[i]) & 0xFF
        elif filt == 3:
            for i in range(stride):
                left = cur[i - channels] if i >= channels else 0
                cur[i] = (cur[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif filt == 4:
            for i in range(stride):
                left = cur[i - channels] if i >= channels else 0
                up = prev[i]
                up_left = prev[i - channels] if i >= channels else 0
                cur[i] = (cur[i] + _paeth(left, up, up_left)) & 0xFF
        elif filt != 0:
            raise SurveyError("png_error", f"bad PNG filter {filt}: {path}")
        rows.extend(cur)
        prev = cur
    if color_type == 2:
        rgb = bytes(rows)
    elif color_type == 6:
        out = bytearray(width * height * 3)
        j = 0
        for i in range(0, len(rows), 4):
            out[j:j + 3] = rows[i:i + 3]
            j += 3
        rgb = bytes(out)
    elif color_type == 0:
        out = bytearray(width * height * 3)
        j = 0
        for value in rows:
            out[j] = out[j + 1] = out[j + 2] = value
            j += 3
        rgb = bytes(out)
    elif color_type == 4:
        out = bytearray(width * height * 3)
        j = 0
        for i in range(0, len(rows), 2):
            value = rows[i]
            out[j] = out[j + 1] = out[j + 2] = value
            j += 3
        rgb = bytes(out)
    else:  # palette index
        if palette is None:
            raise SurveyError("png_error", f"palette PNG without PLTE: {path}")
        out = bytearray(width * height * 3)
        j = 0
        for index in rows:
            off = index * 3
            if off + 3 > len(palette):
                raise SurveyError("png_error", f"palette index out of range: {path}")
            out[j:j + 3] = palette[off:off + 3]
            j += 3
        rgb = bytes(out)
    return Picture(width, height, rgb)


def count_colours(rgb: bytes) -> int:
    colours = set()
    for i in range(0, len(rgb), 3):
        colours.add(rgb[i] | (rgb[i + 1] << 8) | (rgb[i + 2] << 16))
    return len(colours)


def compare_decoded(a: Picture, b: Picture) -> dict:
    first_colours = count_colours(a.rgb)
    second_colours = count_colours(b.rgb)
    result = {
        "first_size": [a.width, a.height],
        "second_size": [b.width, b.height],
        "first_colours": first_colours,
        "second_colours": second_colours,
        "blank": first_colours == 1 and second_colours == 1,
        "comparable": False,
        "pixels": None,
        "differing_pixels": None,
        "differ_fraction": None,
        "strong_pixels": None,
        "strong_fraction": None,
        "max_diff": None,
        "mean_diff": None,
    }
    if (a.width, a.height) != (b.width, b.height):
        return result
    n = a.width * a.height
    if len(a.rgb) != n * 3 or len(b.rgb) != n * 3:
        raise SurveyError("png_error", "decoded picture has the wrong byte count")
    differing = 0
    strong = 0
    max_diff = 0
    total = 0
    ar, br = a.rgb, b.rgb
    for i in range(0, n * 3, 3):
        dr = ar[i] - br[i]
        dg = ar[i + 1] - br[i + 1]
        db = ar[i + 2] - br[i + 2]
        if dr or dg or db:
            differing += 1
        dr = -dr if dr < 0 else dr
        dg = -dg if dg < 0 else dg
        db = -db if db < 0 else db
        if dr > 16 or dg > 16 or db > 16:
            strong += 1
        if dr > max_diff:
            max_diff = dr
        if dg > max_diff:
            max_diff = dg
        if db > max_diff:
            max_diff = db
        total += dr + dg + db
    result.update({
        "comparable": True,
        "pixels": n,
        "differing_pixels": differing,
        "differ_fraction": differing / n if n else 0.0,
        "strong_pixels": strong,
        "strong_fraction": strong / n if n else 0.0,
        "max_diff": max_diff,
        "mean_diff": total / (n * 3) if n else 0.0,
    })
    return result


def compare_pictures(path_a: Path, path_b: Path) -> dict:
    return compare_decoded(decode_png(path_a), decode_png(path_b))


def format_frame_line(frame: int, stats: dict, first_name: str = "opengl",
                      second_name: str = "vulkan") -> str:
    a = stats["first_size"]
    b = stats["second_size"]
    sizes = (f"{first_name}={a[0]}x{a[1]} colours={stats['first_colours']} "
             f"{second_name}={b[0]}x{b[1]} colours={stats['second_colours']}")
    if stats.get("blank"):
        return f"frame {frame}: {sizes} status=blank"
    if not stats["comparable"]:
        return f"frame {frame}: {sizes} status=size_mismatch differ=- max_diff=- mean_diff=-"
    return (f"frame {frame}: {sizes} differ={stats['differ_fraction']:.6f} "
            f"({stats['differing_pixels']}/{stats['pixels']}) "
            f"strong={stats['strong_fraction']:.6f} ({stats['strong_pixels']}/{stats['pixels']}) "
            f"max_diff={stats['max_diff']} mean_diff={stats['mean_diff']:.6f}")


def build_env(schedule: Path) -> dict:
    env = {k: v for k, v in os.environ.items() if not k.startswith(("PSX_", "SF3_"))}
    env.update(QUIET)
    env.update(FIXED)
    env.update(SETTINGS)
    env.update({
        "PSX_BIOS_HLE": "0",
        "PSX_INPUT_SCHEDULE": str(schedule),
        "PSX_CYC_WATCH": f"0x{ANCHOR:08X}",
        "PSX_CYC_WATCH_N": "1",
    })
    return env


def schedule_status(game) -> dict:
    status = game.ok("input_schedule_status")
    if status.get("error"):
        raise SurveyError("schedule_error", str(status["error"]))
    try:
        steps = int(status.get("steps", 0))
    except (TypeError, ValueError):
        steps = 0
    if steps <= 0:
        raise SurveyError("schedule_error", "the input schedule has no steps")
    return status


def step_to_relative(game, frame: int, target: int) -> int:
    """Step a paused guest until its input-schedule relative frame is target; return its absolute frame."""
    while True:
        status = schedule_status(game)
        status_frame = status.get("frame")
        if isinstance(status_frame, int) and status_frame != frame:
            raise SurveyError("frame_mismatch", f"parked at frame {frame}, status says {status_frame}")
        rel = status.get("rel_frame")
        if not isinstance(rel, int):
            raise SurveyError("schedule_error", "input_schedule_status has no rel_frame")
        if rel < 0:
            if frame > ANCHOR_BY_FRAME:
                raise SurveyError("entry_not_reached",
                                  f"game entry not reached by absolute frame {frame}")
            frame = game.step(frame, 1)
            continue
        if rel > target:
            raise SurveyError("stepped_past", f"parked at entry frame {rel}, past target {target}")
        if rel == target:
            return frame
        delta = target - rel
        if delta > 100000:
            delta = 100000
        frame = game.step(frame, delta)


def stop_process(proc, game) -> None:
    """Stop only the process this script started."""
    if proc is None:
        return
    if proc.poll() is None and game is not None:
        for command in ("continue", "quit"):
            try:
                game.call(command, timeout=2)
            except (OSError, ValueError, KeyError):
                pass
    if proc.poll() is not None:
        return
    try:
        proc.wait(timeout=QUIT_WAIT)
        return
    except subprocess.TimeoutExpired:
        pass
    try:
        proc.terminate()
    except OSError:
        pass
    try:
        proc.wait(timeout=TERMINATE_WAIT)
        return
    except subprocess.TimeoutExpired:
        pass
    try:
        proc.kill()
    except OSError:
        pass
    try:
        proc.wait(timeout=TERMINATE_WAIT)
    except subprocess.TimeoutExpired:
        pass


def run_renderer(mode: str, args, env: dict, out_dir: Path) -> dict:
    out_dir.mkdir(parents=True, exist_ok=True)
    cards = out_dir / "cards"
    cards.mkdir(parents=True, exist_ok=True)
    log_path = out_dir / "runtime.log"
    cmd = [
        str(args.exe), "--no-launcher", "--hidden-window", "--renderer", mode,
        "--game", "game.toml",
        "--bios", str(args.bios), "--disc", str(args.disc),
        "--debug-port", str(args.port), "--memcard-dir", str(cards),
    ]
    shots: dict[int, Path | None] = {}
    guest_rows: dict[int, tuple] = {}
    proc = None
    game = None
    with log_path.open("w", encoding="utf-8", errors="replace") as log:
        try:
            try:
                check_port(args.port)
            except GateError as err:
                raise SurveyError("port_in_use", str(err)) from err
            proc = subprocess.Popen(
                cmd, cwd=str(args.exe.parent), env=env, stdout=log, stderr=subprocess.STDOUT,
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            game = Game(args.port, proc)

            def up():
                try:
                    return game.call("pause", timeout=5).get("ok")
                except (OSError, ValueError):
                    return False

            game.wait(up, BOOT_TIMEOUT, "the debug server")
            frame = game.settled()
            info = game.ok("video_info")
            backend = info.get("backend")
            if backend != mode:
                raise SurveyError("renderer_mismatch",
                                  f"asked for {mode}, active renderer is {backend!r}")
            try:
                shared.check_scale(info, 1)
            except (GateError, KeyError) as err:
                raise SurveyError("wrong_scale", str(err)) from err
            schedule_status(game)
            for target in args.frames:
                frame = step_to_relative(game, frame, target)
                reply = game.ok("pause")
                if reply.get("frame") not in (None, frame):
                    raise SurveyError("frame_mismatch",
                                      f"{mode} frame {target}: pause reported {reply.get('frame')}, wanted {frame}")
                if game.settled(frame) != frame:
                    raise SurveyError("frame_mismatch", f"{mode} frame {target}: did not stay parked")
                shot = out_dir / f"frame_{target:05d}.png"
                reply = game.call("screenshot_file", path=str(shot), timeout=30)
                if not isinstance(reply, dict) or not reply.get("ok"):
                    error = str(reply.get("error", "")) if isinstance(reply, dict) else ""
                    if "display disabled" in error.lower():
                        shots[target] = None
                        continue
                    raise SurveyError("screenshot_error",
                                      f"{mode} frame {target}: {error or 'screenshot_file failed'}")
                if not shot.is_file():
                    raise SurveyError("missing_picture", f"{mode} frame {target}: screenshot_file wrote no picture")
                shots[target] = shot
            last_target = args.frames[-1]
            status = schedule_status(game)
            rel = status.get("rel_frame")
            status_frame = status.get("frame")
            if rel != last_target or not isinstance(status_frame, int):
                raise SurveyError("frame_mismatch",
                                  f"{mode}: last frame is rel {rel} at abs {status_frame}, wanted rel {last_target}")
            entry_abs = status_frame - rel
            fingerprint = game.ok("frame_fingerprint", count=32768, timeout=120)
            entries = fingerprint.get("entries")
            if not isinstance(entries, list):
                raise SurveyError("protocol_error", "frame_fingerprint returned no entries list")
            for entry in entries:
                if not isinstance(entry, dict):
                    continue
                row_frame = entry.get("frame")
                if not isinstance(row_frame, int):
                    continue
                row_rel = row_frame - entry_abs
                # Row F holds writes up to the park at F - 1, so rows through
                # last_target cover up to the frame before the last picture.
                if 0 <= row_rel <= last_target:
                    guest_rows[row_rel] = tuple(entry.get(col) for col in shared.COLUMNS)
        finally:
            stop_process(proc, game)
    return {"shots": shots, "guest_rows": guest_rows}


def classify_error(exc: Exception) -> tuple[str, str]:
    if isinstance(exc, SurveyError):
        return exc.code, exc.detail
    if isinstance(exc, (ConnectionError, OSError)):
        return "connection_lost", str(exc)
    if isinstance(exc, GateError):
        message = str(exc)
        if "the runtime exited" in message:
            return "early_exit", message
        if "timed out" in message:
            return "timeout", message
        return "game_error", message
    if isinstance(exc, KeyError):
        return "protocol_error", str(exc)
    return "error", str(exc)


def print_summary(results: list[dict], complete: bool, errors: list[str],
                  first_renderer: str = "opengl", second_renderer: str = "vulkan",
                  first_guest_difference=None) -> None:
    summary = {
        "complete": complete,
        "exit_code": 0 if complete else 2,
        "first_renderer": first_renderer,
        "second_renderer": second_renderer,
        "first_guest_difference": first_guest_difference,
        "errors": errors,
        "results": results,
    }
    print("SUMMARY " + json.dumps(summary, separators=(",", ":"), sort_keys=True), flush=True)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        description=__doc__.splitlines()[0],
        formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--exe", type=Path, required=True, help="recompiled runtime executable")
    parser.add_argument("--disc", type=Path, required=True, help="the user's disc (.cue)")
    parser.add_argument("--bios", type=Path, required=True, help="the user's BIOS file")
    parser.add_argument("--out", type=Path, required=True, help="a new output folder (refused if it exists)")
    parser.add_argument("--port", type=int, default=4595, help="debug port, must be free (default 4595)")
    parser.add_argument("--schedule", type=Path, default=DEFAULT_SCHEDULE,
                        help=f"input schedule (default {DEFAULT_SCHEDULE.relative_to(ROOT).as_posix()})")
    parser.add_argument("--frames", type=parse_frames, default=parse_frames(DEFAULT_FRAMES),
                        help=f"comma-separated frames from game entry (default {DEFAULT_FRAMES})")
    parser.add_argument("--against", choices=("vulkan", "opengl", "software"), default="vulkan",
                        help="second renderer; the first is always opengl (default vulkan)")
    args = parser.parse_args(argv)

    args.exe = args.exe.resolve()
    args.disc = args.disc.resolve()
    args.bios = args.bios.resolve()
    args.schedule = args.schedule.resolve()
    args.out = args.out.resolve()

    if args.out.exists():
        print(f"error: --out {args.out} already exists; choose a new folder", file=sys.stderr)
        print_summary([], False, ["out_exists"])
        return 2
    if args.port < 1 or args.port > 65535:
        print(f"error: --port {args.port} is not a valid TCP port", file=sys.stderr)
        print_summary([], False, ["bad_port"])
        return 2
    for label, path in (("--exe", args.exe), ("--disc", args.disc), ("--bios", args.bios), ("--schedule", args.schedule)):
        if not path.is_file():
            print(f"error: {label} {path} does not exist or is not a file", file=sys.stderr)
            print_summary([], False, ["missing_input"])
            return 2

    first_name = "opengl"
    second_name = args.against
    args.out.mkdir(parents=True)
    env = build_env(args.schedule)
    runs: dict[str, dict] = {}
    errors: list[str] = []
    complete = True
    for label, mode in (("first", first_name), ("second", second_name)):
        try:
            runs[label] = run_renderer(mode, args, env, args.out / f"{label}_{mode}")
        except Exception as exc:  # reported as incomplete, never as a result
            code, detail = classify_error(exc)
            print(f"{mode}: {detail}", file=sys.stderr)
            errors.append(code)
            complete = False
            break

    both_runs = "first" in runs and "second" in runs
    results: list[dict] = []
    if both_runs:
        first_shots = runs["first"]["shots"]
        second_shots = runs["second"]["shots"]
        for target in args.frames:
            first_shot = first_shots.get(target)
            second_shot = second_shots.get(target)
            if first_shot is None or second_shot is None:
                errors.append("no_picture")
                complete = False
                print(f"frame {target}: {first_name}="
                      f"{'present' if first_shot is not None else 'no_picture'} "
                      f"{second_name}="
                      f"{'present' if second_shot is not None else 'no_picture'} status=no_picture",
                      flush=True)
                results.append({
                    "frame": target, "status": "no_picture", "compared": False,
                    "first_size": None, "second_size": None,
                    "first_colours": None, "second_colours": None,
                    "blank": False, "comparable": False, "pixels": None,
                    "differing_pixels": None, "differ_fraction": None,
                    "strong_pixels": None, "strong_fraction": None,
                    "max_diff": None, "mean_diff": None,
                })
                continue
            try:
                stats = compare_pictures(first_shot, second_shot)
            except (OSError, SurveyError) as exc:
                code, detail = classify_error(exc)
                errors.append(code)
                print(f"{target}: {detail}", file=sys.stderr)
                print(f"frame {target}: {first_name}=error {second_name}=error", flush=True)
                complete = False
                break
            if stats["blank"]:
                status = "blank"
                errors.append("blank")
                complete = False
            elif not stats["comparable"]:
                status = "size_mismatch"
                errors.append("size_mismatch")
                complete = False
            else:
                status = "compared"
            print(format_frame_line(target, stats, first_name, second_name), flush=True)
            results.append({"frame": target, "status": status,
                            "compared": status == "compared", **stats})
    else:
        for target in args.frames:
            print(f"frame {target}: incomplete", flush=True)
            results.append({"frame": target, "status": "incomplete", "compared": False,
                            "comparable": False})

    first_guest_difference = None
    if both_runs:
        first_rows = runs["first"]["guest_rows"]
        second_rows = runs["second"]["guest_rows"]
        if not first_rows and not second_rows:
            errors.append("no_guest_rows")
            complete = False
        else:
            for rel in sorted(set(first_rows) | set(second_rows)):
                if first_rows.get(rel) != second_rows.get(rel):
                    first_guest_difference = rel
                    break
            if first_guest_difference is not None:
                errors.append("guest_state_difference")
                complete = False

    print_summary(results, complete, errors, first_name, second_name, first_guest_difference)
    return 0 if complete else 2


if __name__ == "__main__":
    sys.exit(main())
