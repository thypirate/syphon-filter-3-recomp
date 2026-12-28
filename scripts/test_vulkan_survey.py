"""Tests for scripts/vulkan_survey.py with made-up pictures and fake runtimes."""
import contextlib
import io
import json
import os
import struct
import subprocess
import sys
import tempfile
import time
import unittest
import zlib
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import vulkan_survey as v  # noqa: E402

PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
DEFAULT_IMAGE = (2, 2, [(10, 20, 30), (40, 50, 60), (70, 80, 90), (100, 110, 120)])


def write_png(path, width, height, pixels):
    raw = bytearray()
    for y in range(height):
        raw.append(0)
        for x in range(width):
            r, g, b = pixels[y * width + x]
            raw.extend((r, g, b))

    def chunk(kind, payload):
        return (struct.pack(">I", len(payload)) + kind + payload +
                struct.pack(">I", zlib.crc32(kind + payload) & 0xFFFFFFFF))

    data = (PNG_SIGNATURE +
            chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(bytes(raw))) +
            chunk(b"IEND", b""))
    Path(path).write_bytes(data)


def make_row(value=0):
    row = {column: 0 for column in v.shared.COLUMNS}
    row.update({
        "wr": f"0x{value + 1:016x}", "pc": f"0x{value + 2:016x}", "wc": value,
        "ws": f"0x{value + 3:016x}", "mmio": f"0x{value + 4:016x}", "mc": value,
        "sp": f"0x{value + 5:016x}", "sc": value, "qc": 0, "cyc": 1000 + value,
    })
    return row


class FakeProc:
    def __init__(self):
        self.returncode = None
        self.terminated = False
        self.killed = False
        self.running = True

    def poll(self):
        return None if self.running else self.returncode

    def wait(self, timeout=None):
        if self.running:
            raise subprocess.TimeoutExpired(cmd="fake", timeout=timeout)
        return self.returncode

    def terminate(self):
        self.terminated = True
        self.running = False
        self.returncode = -15

    def kill(self):
        self.killed = True
        self.running = False
        self.returncode = -9

    def stop_clean(self, code=0):
        self.running = False
        self.returncode = code


class FakeGame:
    def __init__(self, port, proc, config):
        self.port = port
        self.proc = proc
        self.config = config
        self.frame = config.get("initial_frame", 0)
        self.entry_abs = config.get("entry_abs", 5)
        self.rel = self._relative_frame()
        self.calls = []
        self.pause_count = 0

    def _relative_frame(self):
        if self.entry_abs is None or self.frame < self.entry_abs:
            return -1
        return self.frame - self.entry_abs

    def _check_running(self, what):
        if self.proc.poll() is not None:
            raise v.GateError(f"the runtime exited ({self.proc.returncode}) while waiting for {what}")

    def call(self, cmd, timeout=60, **args):
        self.calls.append((cmd, dict(args)))
        action = self.config.get("raise_on", {}).get(cmd)
        if action is not None:
            if isinstance(action, type):
                raise action("fake connection lost")
            raise action
        if cmd == "pause":
            self.pause_count += 1
            if self.config.get("exit_after_pause"):
                self.proc.stop_clean(7)
            offset = self.config.get("pause_frame_offset", 0)
            return {"ok": True, "paused": True, "frame": self.frame + offset}
        if cmd == "step":
            frames = int(args.get("frames", 1))
            if self.config.get("exit_after_step"):
                self.proc.stop_clean(9)
                return {"ok": True, "frames": frames, "frame": self.frame}
            self.frame += frames
            self.rel = self._relative_frame()
            return {"ok": True, "frames": frames, "frame": self.frame}
        if cmd == "video_info":
            return {"ok": True, "backend": self.config.get("backend", "opengl"),
                    "effective_scale": self.config.get("scale", 1)}
        if cmd == "input_schedule_status":
            return {"ok": True, "steps": 1, "rel_frame": self.rel, "applied": 0,
                    "frame": self.frame, "error": self.config.get("schedule_error", "")}
        if cmd == "screenshot_file":
            rel = self.rel
            if rel in self.config.get("display_disabled_at", ()):
                return {"ok": False, "error": "display disabled"}
            if rel in self.config.get("missing_picture_at", ()):
                return {"ok": True, "path": args.get("path", ""), "width": 2, "height": 2}
            image = self.config.get("images", {}).get(rel, DEFAULT_IMAGE)
            write_png(args["path"], image[0], image[1], image[2])
            return {"ok": True, "path": args["path"], "width": image[0], "height": image[1]}
        if cmd == "frame_fingerprint":
            rows = self.config.get("fp_rel")
            if rows is None:
                rows = {rel: make_row(rel) for rel in range(100)}
            entries = []
            base = self.entry_abs if self.entry_abs is not None else 0
            for rel in sorted(rows):
                row = dict(rows[rel])
                row["frame"] = base + rel
                entries.append(row)
            return {"ok": True, "total": len(entries), "available": len(entries), "entries": entries}
        if cmd == "continue":
            return {"ok": True}
        if cmd == "quit":
            if not self.config.get("ignore_quit"):
                self.proc.stop_clean(0)
            return {"ok": True}
        return {"ok": False, "error": f"unknown command {cmd}"}

    def ok(self, cmd, **args):
        reply = self.call(cmd, **args)
        if not reply.get("ok"):
            raise v.GateError(f"{cmd} {args}: {reply}")
        return reply

    def wait(self, pred, seconds, what):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            if self.proc.poll() is not None:
                raise v.GateError(f"the runtime exited ({self.proc.returncode}) while waiting for {what}")
            value = pred()
            if value:
                return value
            time.sleep(0.001)
        raise v.GateError(f"timed out waiting for {what}")

    def settled(self, frame=None):
        self._check_running(f"the guest to park at frame {frame}")
        if frame is not None and self.frame != frame:
            raise v.GateError(f"parked at frame {self.frame}, wanted {frame}")
        return self.frame

    def step(self, frame, n=1):
        self.ok("step", frames=n)
        return self.settled(frame + n)


class FakeRuntime:
    def __init__(self, configs):
        self.configs = list(configs)
        self.procs = []
        self.commands = []
        self.envs = []
        self.games = []

    def popen(self, cmd, **kwargs):
        proc = FakeProc()
        self.procs.append(proc)
        self.commands.append(list(cmd))
        self.envs.append(dict(kwargs["env"]))
        return proc

    def make_game(self, port, proc):
        index = len(self.games)
        config = self.configs[index] if index < len(self.configs) else self.configs[-1]
        game = FakeGame(port, proc, config)
        self.games.append(game)
        return game


class SurveyTests(unittest.TestCase):
    def setUp(self):
        self.tmpdir = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmpdir.cleanup)
        self.tmp = Path(self.tmpdir.name)
        self.exe = self.tmp / "game.exe"
        self.disc = self.tmp / "disc.cue"
        self.bios = self.tmp / "bios.bin"
        self.schedule = self.tmp / "actions.txt"
        for path in (self.exe, self.disc, self.bios, self.schedule):
            path.write_bytes(b"fake")
        self.out = self.tmp / "out"

    def invoke(self, configs, frames="1", against=None, check_port=None, out=None):
        runtime = FakeRuntime(configs)
        port_fn = check_port if check_port is not None else (lambda port: None)
        argv = [
            "--exe", str(self.exe), "--disc", str(self.disc), "--bios", str(self.bios),
            "--out", str(out or self.out), "--schedule", str(self.schedule),
            "--frames", frames,
        ]
        if against is not None:
            argv += ["--against", against]
        stdout = io.StringIO()
        stderr = io.StringIO()
        with mock.patch.object(v, "Game", new=runtime.make_game), \
                mock.patch.object(v.subprocess, "Popen", side_effect=runtime.popen), \
                mock.patch.object(v, "check_port", side_effect=port_fn):
            with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
                code = v.main(argv)
        return code, stdout.getvalue(), stderr.getvalue(), runtime

    def summary(self, stdout):
        lines = [line for line in stdout.splitlines() if line.startswith("SUMMARY ")]
        self.assertEqual(len(lines), 1, stdout)
        return lines[0], json.loads(lines[0][len("SUMMARY "):])

    def assert_summary_has_no_path(self, summary_line):
        self.assertNotIn(str(self.tmp), summary_line)
        self.assertNotIn(str(self.out), summary_line)
        self.assertNotIn("/", summary_line)
        self.assertNotIn("\\", summary_line)
        self.assertNotIn('"path"', summary_line)

    # ---- picture decoding and comparison ----
    def test_compare_equal_pictures(self):
        a, b = self.tmp / "a.png", self.tmp / "b.png"
        pixels = [(10, 20, 30), (40, 50, 60)]
        write_png(a, 2, 1, pixels)
        write_png(b, 2, 1, pixels)
        stats = v.compare_pictures(a, b)
        self.assertEqual(stats["first_size"], [2, 1])
        self.assertEqual(stats["second_size"], [2, 1])
        self.assertEqual(stats["first_colours"], 2)
        self.assertEqual(stats["second_colours"], 2)
        self.assertFalse(stats["blank"])
        self.assertTrue(stats["comparable"])
        self.assertEqual(stats["pixels"], 2)
        self.assertEqual(stats["differing_pixels"], 0)
        self.assertEqual(stats["differ_fraction"], 0.0)
        self.assertEqual(stats["strong_pixels"], 0)
        self.assertEqual(stats["strong_fraction"], 0.0)
        self.assertEqual(stats["max_diff"], 0)
        self.assertEqual(stats["mean_diff"], 0.0)

    def test_compare_one_changed_pixel(self):
        a, b = self.tmp / "a.png", self.tmp / "b.png"
        write_png(a, 2, 1, [(10, 20, 30), (40, 50, 60)])
        write_png(b, 2, 1, [(10, 20, 30), (50, 51, 61)])
        stats = v.compare_pictures(a, b)
        self.assertEqual(stats["differing_pixels"], 1)
        self.assertEqual(stats["differ_fraction"], 0.5)
        self.assertEqual(stats["max_diff"], 10)
        self.assertEqual(stats["mean_diff"], 2.0)
        self.assertEqual(stats["strong_pixels"], 0)
        self.assertEqual(stats["first_colours"], 2)
        self.assertEqual(stats["second_colours"], 2)

    def test_compare_different_sizes(self):
        a, b = self.tmp / "a.png", self.tmp / "b.png"
        write_png(a, 2, 1, [(1, 2, 3), (4, 5, 6)])
        write_png(b, 3, 1, [(1, 2, 3), (4, 5, 6), (7, 8, 9)])
        stats = v.compare_pictures(a, b)
        self.assertFalse(stats["comparable"])
        self.assertFalse(stats["blank"])
        self.assertEqual(stats["first_size"], [2, 1])
        self.assertEqual(stats["second_size"], [3, 1])
        self.assertEqual(stats["first_colours"], 2)
        self.assertEqual(stats["second_colours"], 3)
        self.assertIsNone(stats["pixels"])
        self.assertIsNone(stats["differ_fraction"])
        self.assertIsNone(stats["strong_fraction"])

    def test_compare_strong_difference_16_and_17(self):
        base = self.tmp / "base.png"
        p16 = self.tmp / "p16.png"
        p17 = self.tmp / "p17.png"
        write_png(base, 2, 1, [(10, 10, 10), (100, 100, 100)])
        write_png(p16, 2, 1, [(10, 10, 10), (116, 100, 100)])
        write_png(p17, 2, 1, [(10, 10, 10), (117, 100, 100)])
        stats16 = v.compare_pictures(base, p16)
        self.assertEqual(stats16["differing_pixels"], 1)
        self.assertEqual(stats16["max_diff"], 16)
        self.assertEqual(stats16["strong_pixels"], 0)
        self.assertEqual(stats16["strong_fraction"], 0.0)
        stats17 = v.compare_pictures(base, p17)
        self.assertEqual(stats17["differing_pixels"], 1)
        self.assertEqual(stats17["max_diff"], 17)
        self.assertEqual(stats17["strong_pixels"], 1)
        self.assertEqual(stats17["strong_fraction"], 0.5)

    def test_compare_both_blank_and_one_blank(self):
        black = self.tmp / "black.png"
        white = self.tmp / "white.png"
        mixed = self.tmp / "mixed.png"
        write_png(black, 2, 1, [(0, 0, 0), (0, 0, 0)])
        write_png(white, 2, 1, [(255, 255, 255), (255, 255, 255)])
        write_png(mixed, 2, 1, [(0, 0, 0), (255, 0, 0)])
        both = v.compare_pictures(black, white)
        self.assertTrue(both["blank"])
        self.assertEqual(both["first_colours"], 1)
        self.assertEqual(both["second_colours"], 1)
        one = v.compare_pictures(black, mixed)
        self.assertFalse(one["blank"])
        self.assertEqual(one["first_colours"], 1)
        self.assertEqual(one["second_colours"], 2)
        self.assertEqual(one["differing_pixels"], 1)
        self.assertEqual(one["strong_pixels"], 1)

    # ---- main behaviour ----
    def test_display_disabled_frame_continues_to_later_frames(self):
        configs = [
            {"backend": "opengl", "display_disabled_at": {1}},
            {"backend": "vulkan", "display_disabled_at": {1}},
        ]
        code, stdout, stderr, runtime = self.invoke(configs, frames="1,2")
        self.assertEqual(code, 2, stderr)
        summary_line, summary = self.summary(stdout)
        self.assertFalse(summary["complete"])
        self.assertEqual([r["status"] for r in summary["results"]], ["no_picture", "compared"])
        self.assertFalse(summary["results"][0]["compared"])
        self.assertTrue(summary["results"][1]["compared"])
        self.assertIn("no_picture", summary["errors"])
        self.assertIn("frame 1:", stdout)
        self.assertIn("no_picture", stdout)
        self.assertIn("frame 2:", stdout)
        self.assertIn("differ=0.000000", stdout)
        self.assertEqual(len(runtime.procs), 2)
        self.assert_summary_has_no_path(summary_line)

    def test_both_pictures_blank(self):
        blank = (2, 2, [(0, 0, 0), (0, 0, 0), (0, 0, 0), (0, 0, 0)])
        configs = [
            {"backend": "opengl", "images": {1: blank}},
            {"backend": "vulkan", "images": {1: blank}},
        ]
        code, stdout, stderr, runtime = self.invoke(configs, frames="1")
        self.assertEqual(code, 2, stderr)
        summary_line, summary = self.summary(stdout)
        self.assertEqual(summary["results"][0]["status"], "blank")
        self.assertFalse(summary["results"][0]["compared"])
        self.assertIn("blank", summary["errors"])
        self.assertIn("status=blank", stdout)
        self.assert_summary_has_no_path(summary_line)

    def test_one_picture_blank_is_a_normal_compared_frame(self):
        blank = (2, 2, [(0, 0, 0), (0, 0, 0), (0, 0, 0), (0, 0, 0)])
        mixed = (2, 2, [(0, 0, 0), (0, 0, 0), (0, 0, 0), (1, 1, 1)])
        configs = [
            {"backend": "opengl", "images": {1: blank}},
            {"backend": "vulkan", "images": {1: mixed}},
        ]
        code, stdout, stderr, runtime = self.invoke(configs, frames="1")
        self.assertEqual(code, 0, stderr)
        summary_line, summary = self.summary(stdout)
        result = summary["results"][0]
        self.assertEqual(result["status"], "compared")
        self.assertTrue(result["compared"])
        self.assertEqual(result["first_colours"], 1)
        self.assertEqual(result["second_colours"], 2)
        self.assertTrue(summary["complete"])
        self.assertNotIn("status=blank", stdout)
        self.assertIn("colours=1", stdout)
        self.assertIn("colours=2", stdout)
        self.assert_summary_has_no_path(summary_line)

    def test_different_sizes_exit2_and_later_frames_compared(self):
        wide = (3, 1, [(1, 2, 3), (4, 5, 6), (7, 8, 9)])
        configs = [{"backend": "opengl"}, {"backend": "vulkan", "images": {1: wide}}]
        code, stdout, stderr, runtime = self.invoke(configs, frames="1,2")
        self.assertEqual(code, 2, stderr)
        summary_line, summary = self.summary(stdout)
        self.assertFalse(summary["complete"])
        self.assertEqual(summary["errors"], ["size_mismatch"])
        self.assertEqual([r["status"] for r in summary["results"]], ["size_mismatch", "compared"])
        self.assertFalse(summary["results"][0]["compared"])
        self.assertIn("status=size_mismatch", stdout)
        self.assert_summary_has_no_path(summary_line)

    def test_both_runs_get_the_fixed_settings_and_no_inherited_ones(self):
        expected = {
            "SF3_WIDESCREEN": "4:3", "SF3_60FPS": "0", "PSX_INTERNAL_RESOLUTION": "1x", "PSX_SUPERSAMPLE": "1",
            "PSX_DYNRES": "0", "PSX_VSYNC": "0", "PSX_RENDER_THREAD": "0", "PSX_PRESENT_THREAD": "0",
            "PSX_PGXP_DEPTH": "0", "PSX_DITHERING": "0", "PSX_TEXTURE_FILTER": "0", "PSX_AA_MODE": "off",
            "PSX_POST_SHADER": "", "PSX_X_DEBUG_PAUSE": "1", "PSX_DEBUG_SERVER": "1", "PSX_BIOS_HLE": "0",
            "PSX_CYC_WATCH": "0x800FB368", "PSX_CYC_WATCH_N": "1", "SDL_AUDIO_DRIVER": "dummy",
            "PSX_INPUT_SCHEDULE": str(self.schedule.resolve()),
        }
        inherited = {"PSX_TEST_LEFTOVER": "1", "SF3_TEST_LEFTOVER": "1", "PSX_INTERNAL_RESOLUTION": "4k",
                     "SF3_60FPS": "1", "SURVEY_TEST_KEPT": "1"}
        with mock.patch.dict(os.environ, inherited):
            code, stdout, stderr, runtime = self.invoke([{"backend": "opengl"}, {"backend": "vulkan"}], frames="1")
        self.assertEqual(code, 0, stderr)
        self.assertEqual(len(runtime.envs), 2)
        for env in runtime.envs:
            self.assertEqual({key: env.get(key) for key in expected}, expected)
            self.assertNotIn("PSX_TEST_LEFTOVER", env)
            self.assertNotIn("SF3_TEST_LEFTOVER", env)
            self.assertEqual(env.get("SURVEY_TEST_KEPT"), "1")
        self.assertEqual(runtime.envs[0], runtime.envs[1])

    def test_against_opengl_uses_named_folders_and_output(self):
        configs = [{"backend": "opengl"}, {"backend": "opengl"}]
        code, stdout, stderr, runtime = self.invoke(configs, frames="1", against="opengl")
        self.assertEqual(code, 0, stderr)
        summary_line, summary = self.summary(stdout)
        self.assertEqual(summary["first_renderer"], "opengl")
        self.assertEqual(summary["second_renderer"], "opengl")
        self.assertTrue((self.out / "first_opengl" / "frame_00001.png").is_file())
        self.assertTrue((self.out / "second_opengl" / "frame_00001.png").is_file())
        self.assertFalse((self.out / "vulkan").exists())
        self.assertEqual([cmd[cmd.index("--renderer") + 1] for cmd in runtime.commands],
                         ["opengl", "opengl"])
        self.assertIn("opengl=2x2 colours=4 opengl=2x2 colours=4", stdout)
        self.assert_summary_has_no_path(summary_line)

    def test_against_software_uses_software_name(self):
        configs = [{"backend": "opengl"}, {"backend": "software"}]
        code, stdout, stderr, runtime = self.invoke(configs, frames="1", against="software")
        self.assertEqual(code, 0, stderr)
        summary_line, summary = self.summary(stdout)
        self.assertEqual(summary["second_renderer"], "software")
        self.assertTrue((self.out / "first_opengl" / "frame_00001.png").is_file())
        self.assertTrue((self.out / "second_software" / "frame_00001.png").is_file())
        self.assertEqual([cmd[cmd.index("--renderer") + 1] for cmd in runtime.commands],
                         ["opengl", "software"])
        self.assertIn("software=2x2", stdout)
        self.assert_summary_has_no_path(summary_line)

    def test_wrong_renderer_opengl_fallback_exit2(self):
        configs = [{"backend": "opengl"}, {"backend": "opengl"}]
        code, stdout, stderr, runtime = self.invoke(configs, frames="1")
        self.assertEqual(code, 2)
        summary_line, summary = self.summary(stdout)
        self.assertIn("renderer_mismatch", summary["errors"])
        self.assertEqual(len(runtime.procs), 2)
        self.assert_summary_has_no_path(summary_line)

    def test_wrong_renderer_software_fallback_exit2(self):
        configs = [{"backend": "software"}]
        code, stdout, stderr, runtime = self.invoke(configs, frames="1")
        self.assertEqual(code, 2)
        summary_line, summary = self.summary(stdout)
        self.assertIn("renderer_mismatch", summary["errors"])
        self.assertEqual(len(runtime.procs), 1)
        self.assert_summary_has_no_path(summary_line)

    def test_wrong_scale_exit2(self):
        configs = [{"backend": "opengl", "scale": 2}]
        code, stdout, stderr, runtime = self.invoke(configs, frames="1")
        self.assertEqual(code, 2)
        summary_line, summary = self.summary(stdout)
        self.assertIn("wrong_scale", summary["errors"])
        self.assertEqual(len(runtime.procs), 1)
        self.assert_summary_has_no_path(summary_line)

    def test_missing_picture_exit2_and_child_stopped(self):
        configs = [{"backend": "opengl", "missing_picture_at": {1}, "ignore_quit": True}]
        code, stdout, stderr, runtime = self.invoke(configs, frames="1")
        self.assertEqual(code, 2)
        summary_line, summary = self.summary(stdout)
        self.assertIn("missing_picture", summary["errors"])
        proc = runtime.procs[0]
        self.assertIsNotNone(proc.poll())
        self.assertTrue(proc.terminated or proc.killed)
        self.assert_summary_has_no_path(summary_line)

    def test_lost_connection_exit2_and_child_stopped(self):
        configs = [{"backend": "opengl", "raise_on": {"step": ConnectionResetError},
                    "ignore_quit": True}]
        code, stdout, stderr, runtime = self.invoke(configs, frames="1")
        self.assertEqual(code, 2)
        summary_line, summary = self.summary(stdout)
        self.assertIn("connection_lost", summary["errors"])
        proc = runtime.procs[0]
        self.assertIsNotNone(proc.poll())
        self.assertTrue(proc.terminated or proc.killed)
        self.assert_summary_has_no_path(summary_line)

    def test_game_exits_early_exit2(self):
        configs = [{"backend": "opengl", "exit_after_pause": True}]
        code, stdout, stderr, runtime = self.invoke(configs, frames="1")
        self.assertEqual(code, 2)
        summary_line, summary = self.summary(stdout)
        self.assertIn("early_exit", summary["errors"])
        self.assertIsNotNone(runtime.procs[0].poll())
        self.assert_summary_has_no_path(summary_line)

    def test_frame_mismatch_stops_at_once(self):
        configs = [{"backend": "opengl", "pause_frame_offset": 1, "ignore_quit": True}]
        code, stdout, stderr, runtime = self.invoke(configs, frames="1,2")
        self.assertEqual(code, 2)
        summary_line, summary = self.summary(stdout)
        self.assertIn("frame_mismatch", summary["errors"])
        self.assertIsNotNone(runtime.procs[0].poll())
        self.assert_summary_has_no_path(summary_line)

    def test_existing_out_folder_refused(self):
        self.out.mkdir()
        code, stdout, stderr, runtime = self.invoke([], frames="1")
        self.assertEqual(code, 2)
        summary_line, summary = self.summary(stdout)
        self.assertIn("out_exists", summary["errors"])
        self.assertEqual(runtime.procs, [])
        self.assert_summary_has_no_path(summary_line)

    def test_busy_port_refused_before_launch(self):
        calls = []

        def busy(port):
            calls.append(port)
            raise v.GateError("debug port 4595 is in use")

        code, stdout, stderr, runtime = self.invoke(
            [{"backend": "opengl"}], frames="1", check_port=busy)
        self.assertEqual(code, 2)
        summary_line, summary = self.summary(stdout)
        self.assertIn("port_in_use", summary["errors"])
        self.assertEqual(runtime.procs, [])
        self.assertEqual(calls, [4595])
        self.assert_summary_has_no_path(summary_line)

    def test_port_taken_before_second_run(self):
        calls = []

        def taken_second(port):
            calls.append(port)
            if len(calls) == 2:
                raise v.GateError("debug port 4595 is in use")

        configs = [{"backend": "opengl"}, {"backend": "vulkan"}]
        code, stdout, stderr, runtime = self.invoke(
            configs, frames="1", check_port=taken_second)
        self.assertEqual(code, 2)
        summary_line, summary = self.summary(stdout)
        self.assertIn("port_in_use", summary["errors"])
        self.assertEqual(len(runtime.procs), 1)
        self.assertEqual(calls, [4595, 4595])
        self.assert_summary_has_no_path(summary_line)

    def test_entry_not_reached(self):
        configs = [{"backend": "opengl", "entry_abs": None}]
        with mock.patch.object(v, "ANCHOR_BY_FRAME", 5):
            code, stdout, stderr, runtime = self.invoke(configs, frames="1")
        self.assertEqual(code, 2)
        summary_line, summary = self.summary(stdout)
        self.assertIn("entry_not_reached", summary["errors"])
        self.assert_summary_has_no_path(summary_line)

    def test_guest_state_match(self):
        row_a, row_b = make_row(1), make_row(2)
        first = {-1: make_row(9), 0: row_a, 1: row_b, 2: row_a, 3: make_row(7)}
        second = {-1: make_row(8), 0: row_a, 1: row_b, 2: row_a, 3: make_row(6)}
        configs = [
            {"backend": "opengl", "fp_rel": first},
            {"backend": "vulkan", "fp_rel": second},
        ]
        code, stdout, stderr, runtime = self.invoke(configs, frames="2")
        self.assertEqual(code, 0, stderr)
        summary_line, summary = self.summary(stdout)
        self.assertIsNone(summary["first_guest_difference"])
        self.assertTrue(summary["complete"])
        self.assert_summary_has_no_path(summary_line)

    def test_guest_state_differs(self):
        row_a = make_row(1)
        first = {0: row_a, 1: make_row(2), 2: row_a}
        second = {0: row_a, 1: make_row(99), 2: row_a}
        configs = [
            {"backend": "opengl", "fp_rel": first},
            {"backend": "vulkan", "fp_rel": second},
        ]
        code, stdout, stderr, runtime = self.invoke(configs, frames="2")
        self.assertEqual(code, 2)
        summary_line, summary = self.summary(stdout)
        self.assertEqual(summary["first_guest_difference"], 1)
        self.assertIn("guest_state_difference", summary["errors"])
        self.assertFalse(summary["complete"])
        self.assert_summary_has_no_path(summary_line)

    def test_guest_state_exists_in_one_run_only(self):
        row_a, row_b = make_row(1), make_row(2)
        first = {0: row_a, 1: row_b}
        second = {0: row_a, 1: row_b, 2: row_a}
        configs = [
            {"backend": "opengl", "fp_rel": first},
            {"backend": "vulkan", "fp_rel": second},
        ]
        code, stdout, stderr, runtime = self.invoke(configs, frames="2")
        self.assertEqual(code, 2)
        summary_line, summary = self.summary(stdout)
        self.assertEqual(summary["first_guest_difference"], 2)
        self.assertIn("guest_state_difference", summary["errors"])
        self.assert_summary_has_no_path(summary_line)

    def test_guest_state_empty(self):
        configs = [
            {"backend": "opengl", "fp_rel": {}},
            {"backend": "vulkan", "fp_rel": {}},
        ]
        code, stdout, stderr, runtime = self.invoke(configs, frames="1")
        self.assertEqual(code, 2)
        summary_line, summary = self.summary(stdout)
        self.assertIn("no_guest_rows", summary["errors"])
        self.assertIsNone(summary["first_guest_difference"])
        self.assertFalse(summary["complete"])
        self.assert_summary_has_no_path(summary_line)

    def test_summary_line_holds_no_path(self):
        configs = [{"backend": "opengl"}, {"backend": "vulkan"}]
        code, stdout, stderr, runtime = self.invoke(configs, frames="1")
        self.assertEqual(code, 0, stderr)
        summary_line, summary = self.summary(stdout)
        self.assert_summary_has_no_path(summary_line)
        self.assertEqual(summary["exit_code"], 0)


if __name__ == "__main__":
    unittest.main()
