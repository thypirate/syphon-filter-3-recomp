"""Make (or verify) first-gameplay savestates for every Syphon Filter 3 campaign level, plus the title menu.

Usage (from the repo root, pack Python):
  python -I scripts/make_level_saves.py --exe <build copy>/SyphonFilter3_Recompiled.exe --title
         [--levels 0 5 18] [--verify-only] [--library analysis/levelsaves/library] [--port 4471]

Use a copy of a dev build that links the retail BIOS (build-win-pgxp; player zips have only OpenBIOS and ignore
--bios): the runs write to the build's cache/. Savestates only load on a build with the same recompiled code, so
make the set again after code or hook changes (about 30 min for all levels, unattended).

Route per level (cold boot, SCPH-1001, muted, pads blocked, one process at a time on --port):
  boot -> title (state 4) -> Cross taps. TITLE zeroes the pending-level word 0x80158DD0 on the title Cross
  (pc 0x80154A5C) and passes it to the level loader FUN_8002ACBC about 6 frames later (level index 0x8012E2C4).
  While the title is up the script writes the target back within a poll of any change. Then briefing (state 8,
  level checked) -> Cross -> save on the first frame of state 0. AFRICA2 and JUNGLE2 have no briefing page.
Title save: SCEA logo -> intro movie (512 px display, Cross skips it after a while) -> One Player menu (320 px).
Each save is then loaded in a fresh process: gameplay of the right level for 600 frames (title: takes input).

Library (12 slots per save folder): set1 = title (slot 00) + levels 0-10 (01-11), set2 = levels 11-18 (00-07),
each set1|set2/scph1001/state_800FB368_slotNN.{pst,thumb}; shots/ has briefing and +600-frame screenshots.
Load one set with --memcard-dir <library>/setN, or copy its scph1001/ into a build's saves/. UI slot = file + 1.
"""

import argparse
import hashlib
import json
import os
import shutil
import socket
import subprocess
import sys
import time
import traceback
from pathlib import Path

STATE, LEVEL, PENDING = 0x80121B88, 0x8012E2C4, 0x80158DD0
CROSS = 0xBFFF
LEVELS = ("TOKYO JUNGLE JUNGLE3 AFRICA1 AFRICA2 AFGHAN2 LONDON1 JUNGLE2 LONDON2 LONDON3 AFGHAN1 AFGHAN3 "
          "TRIAGE1 TRIAGE2 SNOWCAMP RIDGE MCAVES SENATE SENATE2").split()
ROOT = Path(__file__).resolve().parent.parent
STATE_STEM = "state_800FB368_slot"


class Client:
    def __init__(self, port):
        self.port, self.next_id = port, 1

    def call(self, cmd, timeout=15, **args):
        req = {"cmd": cmd, "id": self.next_id, **args}
        self.next_id += 1
        with socket.create_connection(("127.0.0.1", self.port), timeout=timeout) as sock:
            sock.sendall((json.dumps(req) + "\n").encode())
            buf = b""
            while True:
                chunk = sock.recv(65536)
                buf += chunk
                whole = buf.strip()
                if whole.startswith(b"{"):
                    try:
                        return json.loads(whole)
                    except json.JSONDecodeError:
                        pass
                first = whole.split(b"\n", 1)[0].strip()
                if first.startswith(b"{") and first.endswith(b"}") and b"\n" in whole:
                    try:
                        return json.loads(first)
                    except json.JSONDecodeError:
                        pass
                if not chunk:
                    raise ConnectionError(f"no reply to {cmd}")

    def ok(self, cmd, **args):
        reply = self.call(cmd, **args)
        if not reply.get("ok", True) or reply.get("error"):
            raise RuntimeError(f"{cmd}: {reply}")
        return reply

    def word(self, addr, size=4):
        r = self.call("read_ram", addr=f"0x{addr:08X}", len=size)
        data = r.get("hex") or r.get("data") or ""
        return int.from_bytes(bytes.fromhex(data[: size * 2]), "little")

    def frame(self):
        return self.call("frame", timeout=5).get("frame", 0)

    def sample(self):
        return {"frame": self.frame(), "state": self.word(STATE), "level": self.word(LEVEL, 2),
                "pending": self.word(PENDING)}


def wait_for(pred, seconds, interval=0.02):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        v = pred()
        if v:
            return v
        time.sleep(interval)
    raise TimeoutError(f"timed out after {seconds}s")


class Game:
    """One muted, pad-blocked, headless runtime with its own save folder; quits (or kills) only its own PID."""

    def __init__(self, exe, out, port, bios, disc, seed_saves=None):
        self.exe, self.out, self.port = Path(exe), Path(out), port
        out.mkdir(parents=True, exist_ok=True)
        self.saves = out / "saves"
        (self.saves / "scph1001").mkdir(parents=True, exist_ok=True)
        for src in seed_saves or ():
            shutil.copyfile(src, self.saves / "scph1001" / Path(src).name)
        env = {**os.environ, "PSX_DEBUG_SERVER": "1", "SDL_AUDIODRIVER": "dummy", "SDL_AUDIO_DRIVER": "dummy"}
        for key in ("JOYSTICK_ALLOW_BACKGROUND_EVENTS", "XINPUT_ENABLED", "JOYSTICK_RAWINPUT", "JOYSTICK_HIDAPI",
                    "JOYSTICK_WGI", "DIRECTINPUT_ENABLED", "JOYSTICK_DIRECTINPUT", "JOYSTICK_GAMEINPUT"):
            env["SDL_" + key] = "0"
        # Some pads (a Steam Controller) get past those switches: ignore every device but one that does not exist.
        env["SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT"] = "0x0001/0x0001"
        with socket.socket() as test:  # fail early if another process owns the port
            test.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
            test.bind(("127.0.0.1", port))
        self.args = [str(self.exe), "--headless", "--no-launcher", "--bios", str(bios), "--disc", str(disc),
                     "--debug-port", str(port), "--memcard-dir", str(self.saves)]
        self.log = (out / "runtime.log").open("w")
        self.proc = subprocess.Popen(self.args, cwd=self.exe.parent, env=env, stdout=self.log,
                                     stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW)
        self.client = Client(port)

        def up():
            if self.proc.poll() is not None:
                raise RuntimeError(f"runtime exited {self.proc.returncode}")
            try:
                return self.client.frame() > 0
            except OSError:
                return False
        wait_for(up, 120, 0.25)

    def close(self):
        if self.proc.poll() is None:
            try:
                self.client.call("quit", timeout=8)
            except (OSError, ValueError):
                pass
            try:
                self.proc.wait(timeout=60)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=20)
        self.log.close()
        return self.proc.returncode


def state_request(c, op, slot):
    gen = c.ok("savestate_status")["generation"]
    ack = c.ok("savestate", op=op, slot=slot)

    def done():
        s = c.ok("savestate_status")
        return s if s["generation"] != gen and not s["pending"] else None
    status = wait_for(done, 60, 0.002)
    if not status.get("last_ok") or status.get("last_slot") != slot or status.get("last_op") != op:
        raise RuntimeError(f"savestate {op} {slot}: {status}")
    return {"ack": ack, "status": status}


def wait_state(c, value, seconds, interval=0.02):
    return wait_for(lambda: c.word(STATE) == value, seconds, interval)


def to_briefing(c, level, log):
    """Cold boot -> briefing of `level`, holding the pending-level word at the target."""
    wait_state(c, 4, 180, 0.1)
    log["title_frame"] = c.frame()
    # TITLE zeroes the pending word on the title Cross press (pc 0x80154A5C) and the loader reads it about six
    # frames later, so while the title is up the word is re-written within a poll (~1 ms) of any change.
    # Only while state 4: outside the title that address belongs to other overlays.
    seen, rewrites = [], []
    end = time.monotonic() + 240
    next_press = 0.0
    while time.monotonic() < end:
        st = c.word(STATE)
        if not seen or seen[-1][1] != st:
            seen.append((c.frame(), st))
        if st == 8:
            break
        if st == 4:
            if c.word(PENDING) != level:
                # write_ram writes one byte; write_bulk writes the whole little-endian word at once.
                c.ok("write_bulk", addr=f"0x{PENDING:08X}", hex=level.to_bytes(4, "little").hex())
                rewrites.append(c.frame())
        else:
            time.sleep(0.01)
        if time.monotonic() >= next_press:
            c.call("press", buttons=CROSS, frames=8)
            next_press = time.monotonic() + 1.5
    else:
        raise TimeoutError(f"no briefing; states {seen}")
    log["pending_rewrites"] = rewrites
    c.call("clear_input")
    log["state_path"] = seen
    s = c.sample()
    log["briefing"] = s
    if s["level"] != level:
        raise RuntimeError(f"briefing shows level {s['level']}, wanted {level}")


def where(level):
    """Library folder and file slot: set1 = title + levels 0-10 (slots 00-11), set2 = levels 11-18 (00-07)."""
    if level is None:
        return "set1", 0
    return ("set1", level + 1) if level <= 10 else ("set2", level - 11)


def pair(folder, slot):
    return [folder / "scph1001" / f"{STATE_STEM}{slot:02}.{ext}" for ext in ("pst", "thumb")]


def shot(c, out, stem):
    path = (out / f"{stem}.png").resolve()
    path.unlink(missing_ok=True)
    reply = c.call("screenshot_file", path=path.as_posix(), timeout=30)
    if not reply.get("ok", False):
        raise RuntimeError(f"screenshot_file: {reply}")
    # The file is written after the reply, on the next presented frame.
    wait_for(lambda: path.is_file() and path.stat().st_size > 33, 10, 0.05)
    time.sleep(0.05)
    return path


def wait_frames(c, n):
    target = c.frame() + n
    wait_for(lambda: c.frame() >= target, 120, 0.02)


def capture(c, level, slot, log, out):
    """From a cold boot: briefing of `level`, then save at the first gameplay frame (state 0) into `slot`."""
    if level is None:  # title: wait until the intro has run and the title takes input, then save
        wait_state(c, 4, 180, 0.1)
        log["title_frame"] = c.frame()
        # Logo, then the intro movie (512 px wide display): skip it with one Cross, then wait for the menu.
        end, saw_movie, next_skip = time.monotonic() + 180, False, 0
        while True:
            try:
                png = shot(c, out, "title-wait").read_bytes()
            except RuntimeError as e:  # "display disabled" between boot and the movie
                if "display disabled" not in str(e):
                    raise
                png = b""
            width = int.from_bytes(png[16:20], "big") if len(png) > 24 else 0
            if width == 512:  # logo (320) -> intro movie (512); Cross skips it to the menu (320) after a while
                saw_movie = True
                if c.frame() >= next_skip:
                    c.call("press", buttons=CROSS, frames=8)
                    next_skip = c.frame() + 60
            elif saw_movie and width == 320:
                break
            if time.monotonic() > end:
                raise TimeoutError("title menu never appeared")
            wait_frames(c, 20)
        log["menu_frame"] = c.frame()
        wait_frames(c, 150)  # past the memory card "Searching..." line to the One Player menu
        log["save"] = state_request(c, "save", slot)
        log["shot"] = str(shot(c, out, "title"))
        return
    to_briefing(c, level, log)
    c.ok("wtrace_arm", lo=hex(STATE), hi=hex(STATE + 4))
    pressed_at = c.frame()
    # Some stages (AFRICA2, JUNGLE2) have no briefing page: state 8 passes on its own, so watch it closely.
    settle = pressed_at + 45
    while c.frame() < settle and c.word(STATE) == 8:
        pass
    if c.word(STATE) == 8:
        log["briefing_shot"] = str(shot(c, out, "briefing"))
        next_press = 0.0
    else:
        log["no_briefing_page"] = True
        next_press = float("inf")
    end = time.monotonic() + 120
    while time.monotonic() < end:
        if c.word(STATE) == 0:
            break
        if time.monotonic() >= next_press:
            c.call("press", buttons=CROSS, frames=8)
            next_press = time.monotonic() + 1.5
    else:
        raise TimeoutError("briefing never left for gameplay")
    request_frame = c.frame()
    gen = c.ok("savestate_status")["generation"]
    c.ok("savestate", op="save", slot=slot)
    c.call("clear_input")

    def done():
        s = c.ok("savestate_status")
        return s if s["generation"] != gen and not s["pending"] else None
    status = wait_for(done, 60, 0.002)
    if not status.get("last_ok") or status.get("last_slot") != slot or status.get("last_op") != "save":
        raise RuntimeError(f"save failed: {status}")
    trace = c.call("wtrace_dump", addr_lo=hex(STATE), addr_hi=hex(STATE + 4)).get("entries", [])
    first0 = next((e["frame"] for e in trace if e["frame"] >= pressed_at and int(e["new"], 16) == 0), None)
    log.update(save_status=status, save_request_frame=request_frame, first_gameplay_frame=first0,
               frames_after_first_gameplay=None if first0 is None else request_frame - first0,
               state_trace=[(e["frame"], e["old"], e["new"]) for e in trace])
    s = c.sample()
    log["after_save"] = s
    if (s["state"], s["level"]) != (0, level):
        raise RuntimeError(f"saved outside gameplay of level {level}: {s}")


def verify(exe, files, slot, level, out, port, bios, disc, log):
    """Fresh process: boot to the title, load the slot, check scene, run 600 frames, screenshot."""
    g = Game(exe, out, port, bios, disc, seed_saves=files)
    try:
        c = g.client
        wait_state(c, 4, 180, 0.1)
        log["load"] = state_request(c, "load", slot)
        wait_frames(c, 10)
        start = log["start"] = c.sample()
        if level is None:
            ok = start["state"] == 4
            gen_ok = True
            log["title_takes_input"] = gen_ok = False
            for _ in range(10):  # the title can drop a press right after the load, so tap like the route
                c.call("press", buttons=CROSS, frames=8)
                try:
                    wait_for(lambda: c.word(STATE) != 4, 1.5, 0.02)
                    log["title_takes_input"] = gen_ok = True
                    break
                except TimeoutError:
                    pass
            c.call("clear_input")
            ok = ok and gen_ok
        else:
            wait_frames(c, 600)
            end = log["end"] = c.sample()
            ok = all((s["state"], s["level"]) == (0, level) for s in (start, end))
            log["frames_run"] = end["frame"] - start["frame"]
        log["shot"] = str(shot(c, out, "verify"))
        log["freeze_check"] = c.call("freeze_check")
        log["alive"] = g.proc.poll() is None
        log["sha256"] = {f.name: hashlib.sha256(f.read_bytes()).hexdigest() for f in files}
        log["verified"] = bool(ok and log["alive"])
        return log["verified"]
    finally:
        log["verify_exit"] = g.close()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe", required=True)
    ap.add_argument("--levels", type=int, nargs="*", default=list(range(len(LEVELS))))
    ap.add_argument("--title", action="store_true", help="also make/verify the title save (set1 slot 00)")
    ap.add_argument("--library", default=str(ROOT / "analysis" / "levelsaves" / "library"))
    ap.add_argument("--out", default=str(ROOT / "analysis" / "levelsaves" / "runs"))
    ap.add_argument("--port", type=int, default=4471)
    ap.add_argument("--bios", default=str(ROOT / "bios" / "SCPH1001.BIN"))
    ap.add_argument("--disc", default=str(ROOT / "disc" / "Syphon Filter 3 (USA).cue"))
    ap.add_argument("--probe", action="store_true", help="only reach the briefing and report")
    ap.add_argument("--verify-only", action="store_true")
    a = ap.parse_args()
    # The runtime starts in the exe's folder, so hand it absolute paths.
    a.exe, a.bios, a.disc = (str(Path(p).resolve()) for p in (a.exe, a.bios, a.disc))
    library = Path(a.library)
    failed = False
    todo = ([None] if a.title else []) + a.levels
    for level in todo:
        name = "title" if level is None else f"{level:02}-{LEVELS[level].lower()}"
        out = Path(a.out) / f"{name}-{time.strftime('%H%M%S')}"
        log = {"level": level, "name": "TITLE" if level is None else LEVELS[level]}
        setname, slot = where(level)
        log.update(set=setname, file_slot=slot, ui_slot=slot + 1)
        g = None
        try:
            if not a.verify_only:
                g = Game(a.exe, out / "capture", a.port, a.bios, a.disc)
                log["pid"] = g.proc.pid
                if a.probe:
                    to_briefing(g.client, level, log)
                    print(name, "briefing", log["briefing"], flush=True)
                    continue
                capture(g.client, level, slot, log, out / "capture")
                log["capture_exit"] = g.close()
                g = None
                made = pair(out / "capture" / "saves", slot)
                if not all(f.is_file() and f.stat().st_size for f in made):
                    raise RuntimeError(f"save files missing: {made}")
                dest = pair(library / setname, slot)
                dest[0].parent.mkdir(parents=True, exist_ok=True)
                for src, dst in zip(made, dest):
                    shutil.copyfile(src, dst)
                for png in ("briefing.png", "title.png"):
                    if (out / "capture" / png).is_file():
                        (library / "shots").mkdir(parents=True, exist_ok=True)
                        shutil.copyfile(out / "capture" / png, library / "shots" / f"{name}-{png}")
                print(name, "captured", {k: log.get(k) for k in ("first_gameplay_frame",
                      "frames_after_first_gameplay")}, flush=True)
            vlog = log["verify"] = {}
            okv = verify(a.exe, pair(library / setname, slot), slot, level, out / "verify", a.port, a.bios,
                         a.disc, vlog)
            if (out / "verify" / "verify.png").is_file():
                (library / "shots").mkdir(parents=True, exist_ok=True)
                shutil.copyfile(out / "verify" / "verify.png", library / "shots" / f"{name}-after-600.png")
            print(name, "verified" if okv else "VERIFY FAILED", vlog.get("start"), vlog.get("end"), flush=True)
            failed |= not okv
        except Exception:
            log["error"] = traceback.format_exc()
            print(name, "FAILED", log["error"], flush=True)
            failed = True
        finally:
            if g:
                log["exit"] = g.close()
            out.mkdir(parents=True, exist_ok=True)
            (out / "log.json").write_text(json.dumps(log, indent=1, default=str))
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
