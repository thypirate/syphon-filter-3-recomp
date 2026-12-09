"""Compare two SF3 builds at fixed guest frames using a pinned test profile.

Run inputs/eq/*.txt headless with fresh private cards. Compare ordered RAM,
scratchpad and MMIO write fingerprints and guest cycles from power-on when
the entry frame matches, or frame-local counts and RAM sums across BIOS
phases. Restored runs compare ordered fingerprints from the same save point.
Card images are compared after clean shutdown. Runs whose compile cache
grew are repeated. --locate reruns the first divergent frame for its writes.

  python -I scripts/eq_gate.py --base-ref main --new build-win-pgxp/SyphonFilter3_Recompiled.exe
  python -I scripts/eq_gate.py --base OLD.exe --new NEW.exe --profile shipped --locate

Results land in analysis/eq/<label>/report.json. Exit 0 identical, 1 differs,
2 incomplete run. See docs/EQ_GATE.md for scenario headers and limitations.
"""

import argparse
import concurrent.futures
import json
import os
import re
import socket
import struct
import subprocess
import sys
import time
from dataclasses import dataclass
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from eq_gate_support import (ANALYSIS, BIOS, Scenario, card_file_info, card_images, clean_baseline,
                             copy_cards, digest, profile_env, stage_runtime, stage_state, state_path)
import eq_gate_coverage
from smoke_boot import Client, DISC, ROOT, WATCH, connect, read_le

ANCHOR = 0x800FB368
RESTORE_BOOT_FRAMES = 1200
COLS = ("wr", "pc", "wc", "ws", "mmio", "mc", "sp", "sc", "qc", "cyc")
ADDITIVE = ("ws", "wc", "sc", "mc", "qc", "cyc")
COL_NAMES = {"wr": "ordered RAM writes", "pc": "RAM store PCs", "wc": "RAM write count",
             "ws": "RAM address/value sum", "mmio": "device-register writes",
             "mc": "device-register write count", "sp": "scratchpad writes",
             "sc": "scratchpad write count", "qc": "movie-quiet writes", "cyc": "guest cycles",
             "since": "fingerprint frame coverage"}
SCENARIOS = ROOT / "inputs" / "eq"
CHECKS = {**WATCH, "night_vision": (0x80121A80, 1)}
RAM_CHECK = re.compile(r"ram(8|16|32)@0x([0-9A-Fa-f]{8})")
SAVE_SLOT = 0


def check_spec(signal):
    """Named signal, or ramN@0xADDR for a scenario-specific RAM value (N bits)."""
    if signal in CHECKS:
        return CHECKS[signal]
    match = RAM_CHECK.fullmatch(signal)
    return (int(match.group(2), 16), int(match.group(1)) // 8) if match else None


class GateError(RuntimeError):
    pass


class StateRefused(GateError):
    pass


@dataclass(frozen=True)
class Restore:
    file: Path
    cards: Path
    slot: int
    frames: int


def require(client, cmd, **kwargs):
    reply = client.call(cmd, **kwargs)
    if not reply.get("ok"):
        raise GateError(f"{cmd}: {reply}")
    return reply


def status(client):
    return require(client, "input_schedule_status")


def cache_files(exe):
    root = exe.parent / "cache"
    # Scratch compiler inputs and locks cannot be executed. A published DLL
    # or shared object can replace interpreted code within the measured run.
    return {p.relative_to(root) for p in root.rglob("*")
            if p.suffix.lower() in (".dll", ".so", ".dylib") and p.is_file()
            and "tmp" not in p.relative_to(root).parts}


def wait_for_frame(client, target, proc, *, precise=False):
    started = last_move = time.monotonic()
    last_frame = -1
    while True:
        reply = status(client)
        frame = reply["frame"]
        if frame >= target:
            return reply
        if frame != last_frame:
            last_frame, last_move = frame, time.monotonic()
        if proc.poll() is not None or time.monotonic() - last_move > 60:
            raise GateError(f"guest stopped at frame {frame} (wanted {target})")
        if time.monotonic() - started > 900:
            raise GateError(f"timed out at frame {frame} (wanted {target})")
        time.sleep(.001 if precise and target - frame <= 45 else .10)


def game_entry(client, proc):
    reply = status(client)
    while reply["rel_frame"] < 0:
        if reply["frame"] >= 3000:
            raise GateError(f"game entry 0x{ANCHOR:08X} not reached by frame {reply['frame']}")
        reply = wait_for_frame(client, reply["frame"] + 30, proc)
    return reply["frame"] - reply["rel_frame"]


def request_state(client, op, slot):
    before = require(client, "savestate_status")["generation"]
    reply = client.call("savestate", op=op, slot=slot)
    if not reply.get("ok"):
        raise StateRefused(f"{op} slot {slot}: {reply}")
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        reply = require(client, "savestate_status")
        if reply["generation"] != before and not reply["pending"]:
            if reply["last_slot"] != slot or reply["last_op"] != op:
                raise GateError(f"unexpected save-state receipt: {reply}")
            if not reply["last_ok"]:
                raise StateRefused(f"runtime refused {op} of slot {slot}: {reply}")
            return reply
        time.sleep(.005)
    raise GateError(f"save-state request pending: {reply}")


def start_restore(client, proc, origin, restore, steps):
    """Use a guest-frame input route armed before the load, so TCP arrival time
    does not determine the pad data in the restored session."""
    wait_for_frame(client, origin + RESTORE_BOOT_FRAMES, proc)
    require(client, "frame_fingerprint", reset_on_load=1)
    end = 0
    for start, buttons, hold, _ in steps:
        if start > end:
            require(client, "input_route_append", frames=start - end, buttons=0xFFFF)
        require(client, "input_route_append", frames=hold, buttons=buttons)
        end = start + hold
    if end <= restore.frames:
        require(client, "input_route_append", frames=restore.frames - end + 1, buttons=0xFFFF)
    require(client, "input_route_start", after_load=1)
    trace_start = require(client, "fntrace_dump", count=1)["total"]
    receipt = request_state(client, "load", restore.slot)
    reply = status(client)
    wait_for_frame(client, reply["frame"] + 2, proc)
    entries = require(client, "frame_fingerprint", count=1)["entries"]
    if not entries:
        raise GateError("no fingerprint after the state load")
    # The first snapshot ends the first (possibly partial) restored frame.
    return entries[0]["frame"] - 1, receipt, trace_start


def read_record(client, frame):
    entries = []
    while True:
        page = require(client, "record_frame_dump", offset=len(entries), count=4000, timeout=60)
        entries.extend(page["entries"])
        if len(entries) >= page["total"]:
            return {"frame": frame, "entries": entries, "overflow": page.get("overflow", 0)}
        if not page["entries"]:
            raise GateError(f"truncated write record for frame {frame}")


def run_build(exe, scenario, run_dir, port, profile, *, cards_from=None,
              record_rel=None, record_absolute=None, capture_at=None, restore=None, sites=None):
    """Run one runtime instance. Its inputs, cards and process are owned here."""
    t0 = time.monotonic()
    res = {"dir": str(run_dir)}
    cards = run_dir / "cards"
    proc = client = None
    try:
        cards.mkdir(parents=True)
        copy_cards(restore.cards if restore else cards_from or scenario.fixture, cards)
        res["cards_before"] = card_images(cards)
        if scenario.card_file and not restore:
            res["card_file_before"] = card_file_info(cards, scenario.card_file)
        fixture = restore
        if fixture is None and scenario.slot is not None:
            fixture = Restore(state_path(scenario.fixture, scenario.slot), scenario.fixture,
                              scenario.slot, scenario.frames)
        if fixture:
            stage_state(fixture.file, cards, fixture.slot)
            # A neutral step well after entry exposes the same schedule clock on
            # old and new builds without competing with the after-load route.
            schedule = run_dir / "clock.txt"
            schedule.write_text("20000 FFFF 1\n", encoding="ascii")
        else:
            schedule = scenario.path

        env = {k: v for k, v in os.environ.items() if not k.startswith(("PSX_", "SF3_"))}
        env.update(profile_env(profile), SDL_AUDIO_DRIVER="dummy", SDL_AUDIODRIVER="dummy",
                   PSX_DEBUG_SERVER="1", PSX_INPUT_SCHEDULE=str(schedule),
                   PSX_CYC_WATCH=f"0x{ANCHOR:08X}", PSX_CYC_WATCH_N="1")
        if sites:
            _, _, trace = eq_gate_coverage.trace_environment(sites)
            env.update(trace)
        cmd = [str(exe), "--headless", "--no-launcher", "--game", str(exe.parent / "game.toml"),
               "--bios", str(BIOS), "--disc", str(DISC), "--debug-port", str(port),
               "--memcard-dir", str(cards)]
        expected_steps = 1 if fixture else len(scenario.steps)
        with (run_dir / "runtime.log").open("w") as log:
            proc = subprocess.Popen(cmd, cwd=run_dir, stdout=log, stderr=subprocess.STDOUT, env=env)
        client = connect(port, proc, time.time() + 240)
        if client is None:
            raise GateError(f"no debug server (exit {proc.poll()}); see {run_dir / 'runtime.log'}")
        reply = status(client)
        if reply["steps"] != expected_steps or reply.get("error"):
            raise GateError(f"input schedule did not load completely: {reply}")
        if not fixture and scenario.analog_frames and "analog_applied" not in reply:
            raise GateError("the runtime lacks analog input schedules")
        if record_absolute is not None:
            arm_record(client, record_absolute)
        origin = game_entry(client, proc)
        res["boot_anchor"] = origin
        trace_start = 0
        if fixture:
            origin, res["load"], trace_start = start_restore(client, proc, origin, fixture,
                                                             () if restore else scenario.steps)
        res["anchor"] = origin
        last = fixture.frames if fixture else scenario.frames
        if capture_at is not None:
            requested = wait_for_frame(client, origin + capture_at, proc, precise=True)
            if requested["frame"] > origin + capture_at + 2:
                raise GateError(f"missed the save-state request window around rel {capture_at}")
            receipt = request_state(client, "save", SAVE_SLOT)
            saved = status(client)
            file = state_path(cards, SAVE_SLOT)
            res["saved"] = {"file": str(file), "requested_rel": capture_at,
                            "frame_before_request_rel": requested["frame"] - origin,
                            "frame_after_receipt_rel": saved["frame"] - origin,
                            "receipt": receipt, "stamp": state_stamp(file)}
            return res

        frame_to_record = record_absolute
        if record_rel is not None and record_absolute is None:
            frame_to_record = origin + record_rel - 1
            arm_record(client, frame_to_record)
        if frame_to_record is not None:
            wait_for_frame(client, frame_to_record + 2, proc)
            res["record"] = read_record(client, frame_to_record)
            return res

        trace_frame = origin + 2 * last // 3
        if sites and trace_frame > status(client)["frame"]:
            arm_record(client, trace_frame)
        else:
            trace_frame = None

        res["checkpoints"] = []
        if not restore:
            if scenario.card_read_from is not None:
                wait_for_frame(client, origin + scenario.card_read_from, proc, precise=True)
                require(client, "card_read_summary_reset")
            for rel, signal, expected in scenario.checkpoints:
                at = wait_for_frame(client, origin + rel, proc, precise=True)
                address, size = check_spec(signal)
                observed = read_le(client, address, size)
                expected &= (1 << (8 * size)) - 1
                res["checkpoints"].append({"rel": at["frame"] - origin, "signal": signal,
                                           "expected": expected, "observed": observed})
        reached = wait_for_frame(client, origin + last + 1, proc)
        res["input_frames"] = reached["applied"]
        res["analog_frames"] = reached.get("analog_applied", 0)
        if not fixture and res["analog_frames"] != scenario.analog_frames:
            raise GateError(f"expected {scenario.analog_frames} analog frames, got {res['analog_frames']}")
        res["entries"] = require(client, "frame_fingerprint", count=32768, frame_hi=origin + last,
                                 timeout=120)["entries"]
        first_frame = origin + 1 if fixture else 1
        expected = range(first_frame, origin + last + 1)
        if [entry["frame"] for entry in res["entries"]] != list(expected):
            raise GateError(f"incomplete fingerprint window, expected frames {first_frame}..{origin + last}")
        if scenario.card_file and not scenario.card_write and not restore:
            block = res["card_file_before"]
            res["card_read"] = []
            if block:
                reads = require(client, "card_read_summary")["entries"]
                res["card_read"] = sorted({row["sector"] for row in reads
                                           if row["slot"] == block["slot"]
                                           and row["sector"] // 64 == block["block"]
                                           and row["cmd"] == "0x52"})
        shot = run_dir / "last.png"
        if client.call("screenshot_file", path=str(shot)).get("ok"):
            res["screenshot"] = str(shot)
        if sites:
            res["coverage"] = eq_gate_coverage.collect(client, sites, origin, origin + last, trace_start)
            if trace_frame is not None:
                trace = read_record(client, trace_frame)
                eq_gate_coverage.add_write_hits(res["coverage"]["hits"], sites,
                                                trace["entries"], trace_frame - origin)
    except StateRefused as err:
        res["state_refused"] = str(err)
    except (OSError, ValueError, KeyError, GateError) as err:
        res["error"] = str(err)
    finally:
        if client is not None and proc.poll() is None:
            try:
                require(client, "quit", timeout=5)
            except (OSError, GateError):
                pass
        if proc is not None:
            try:
                proc.wait(timeout=12)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
            if proc.returncode != 0 and not res.get("error"):
                res["error"] = f"runtime did not shut down cleanly (exit {proc.returncode})"
        res["cards_after"] = card_images(cards)
        if scenario.card_file and not restore:
            res["card_file_after"] = card_file_info(cards, scenario.card_file)
        res["wall_s"] = round(time.monotonic() - t0, 2)
    return res


def arm_record(client, frame):
    reply = require(client, "record_frame", frame=frame)
    if reply["cur_frame"] >= frame:
        raise GateError(f"record_frame {frame} armed too late: {reply}")


def state_stamp(file):
    with file.open("rb") as stream:
        header = stream.read(36)
    if len(header) != 36:
        raise GateError(f"incomplete save-state header: {file}")
    words = struct.unpack("<9I", header)
    names = ("magic", "version", "bios_checksum", "entry_pc", "codegen_hash",
             "abi_tag", "codegen_ver", "section_count", "execution_cookie")
    return {**{k: f"0x{v:08X}" for k, v in zip(names, words)}, "sha256": digest(file)}


def run_pair(exes, scenario, out, ports, profile, *, card_sources=(None, None), **kwargs):
    side_options = kwargs.pop("side_options", ({}, {}))
    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
        futures = [pool.submit(run_build, exe, scenario, out / side, port, profile,
                               cards_from=source, **options, **kwargs)
                   for side, exe, port, source, options in zip(
                       ("base", "new"), exes, ports, card_sources, side_options)]
        return tuple(f.result() for f in futures)


def warm_pair(exes, scenario, out, ports, profile, **kwargs):
    for attempt in range(1, 4):
        before = tuple(cache_files(e) for e in exes)
        results = run_pair(exes, scenario, out / f"try{attempt}", ports, profile, **kwargs)
        grew = [side for exe, old, side in zip(exes, before, ("base", "new")) if cache_files(exe) - old]
        if not grew or any(r.get("error") or r.get("state_refused") for r in results):
            return results, attempt
        print(f"  cache grew on {', '.join(grew)} during attempt {attempt}", flush=True)
    for result in results:
        result["error"] = "run-time compile cache kept growing after three attempts"
    return results, attempt


def fingerprint_rows(run, ordered):
    anchor = run["anchor"]
    entries = {row["frame"] - anchor: row for row in run["entries"]}
    if ordered:
        return entries
    previous = None
    rows = {}
    for rel, row in sorted(entries.items()):
        if rel >= 0:
            if previous is not None:
                rows[rel] = {key: (number(row[key]) - number(entries[previous][key])) % (1 << 64)
                             for key in ADDITIVE}
                rows[rel]["since"] = previous
            previous = rel
    return rows


def number(value):
    return int(value, 16) if isinstance(value, str) else value


def compare_fingerprints(base, new, restored):
    ordered = restored or base["anchor"] == new["anchor"]
    columns = COLS if ordered else (*ADDITIVE, "since")
    x, y = fingerprint_rows(base, ordered), fingerprint_rows(new, ordered)
    common = sorted(set(x) & set(y))
    if not common:
        raise GateError("the builds have no matching fingerprint frames")
    info = {"compare": ("ordered from state load" if restored else "ordered from power-on") if ordered
            else "per-frame sums from game entry", "common_frames": len(common),
            "first_rel": common[0], "last_rel": common[-1]}
    for rel in sorted(set(x) | set(y)):
        a, b = x.get(rel), y.get(rel)
        diff = [c for c in columns if a[c] != b[c]] if a is not None and b is not None else ["since"]
        if diff:
            info["first_diff"] = {"rel": rel, "columns": diff,
                                  "base": {c: a.get(c) for c in diff} if a else None,
                                  "new": {c: b.get(c) for c in diff} if b else None}
            break
    return info


def summarize(run):
    result = {k: v for k, v in run.items() if k not in ("entries", "record")}
    result["fingerprints"] = len(run.get("entries", ()))
    return result


def compare(base, new, restored, card_write=False):
    info = {"base": summarize(base), "new": summarize(new)}
    if base.get("error") or new.get("error") or base.get("state_refused"):
        return {**info, "verdict": "error"}
    if new.get("state_refused"):
        return {**info, "verdict": "state-refused" if restored else "error"}
    info.update(compare_fingerprints(base, new, restored))
    info["card_diff"] = sorted(n for n in base["cards_after"].keys() | new["cards_after"].keys()
                               if base["cards_after"].get(n) != new["cards_after"].get(n))
    if card_write:
        info["card_write_observed"] = {
            side: bool(r["card_file_after"] and r["card_file_after"] != r["card_file_before"])
            if "card_file_after" in r
            else any(r["cards_after"].get(n) != h for n, h in r["cards_before"].items())
            for side, r in (("base", base), ("new", new))}
    if "card_read" in base and "card_read" in new:
        info["card_read_observed"] = {side: bool(r["card_read"]) for side, r in (("base", base), ("new", new))}
    info["checkpoint_mismatch"] = [dict(point, side=side)
                                   for side, r in (("base", base), ("new", new))
                                   for point in r.get("checkpoints", [])
                                   if point["observed"] != point["expected"]]
    if "first_diff" in info or info["card_diff"]:
        info["verdict"] = "differs"
    elif (info["checkpoint_mismatch"] or not all(info.get("card_write_observed", {}).values())
          or not all(info.get("card_read_observed", {}).values())):
        info["verdict"] = "error"
    else:
        info["verdict"] = "identical"
    return info


def locate(rec_base, rec_new):
    a, b = rec_base["entries"], rec_new["entries"]
    out = {"accesses_base": len(a), "accesses_new": len(b),
           "overflow": [rec_base["overflow"], rec_new["overflow"]]}
    for index in range(max(len(a), len(b))):
        x, y = a[index] if index < len(a) else None, b[index] if index < len(b) else None
        if x is None or y is None or any(x[k] != y[k] for k in ("kind", "addr", "val", "pc")):
            out.update(first_index=index, base=x, new=y)
            break
    return out


def show(name, result):
    print(f"[{name}] {result['verdict'].upper()}", flush=True)
    if "common_frames" in result:
        print(f"  {result['common_frames']} frames (rel {result['first_rel']}..{result['last_rel']}), "
              f"{result['compare']}")
    if diff := result.get("first_diff"):
        print(f"  rel {diff['rel']}: " + ", ".join(COL_NAMES[c] for c in diff["columns"]))
    if result.get("card_diff"):
        print(f"  card images differ: {', '.join(result['card_diff'])}")
    for side in ("base", "new"):
        run = result.get(side, {})
        if run.get("error") or run.get("state_refused"):
            print(f"  {side}: {run.get('error') or run['state_refused']}")
    for point in result.get("checkpoint_mismatch", []):
        print(f"  {point['side']} rel {point['rel']}: {point['signal']}={point['observed']}; "
              f"expected {point['expected']}")
    if result.get("card_write_observed") and not all(result["card_write_observed"].values()):
        print(f"  expected card writes: {result['card_write_observed']}")
    if result.get("card_read_observed") and not all(result["card_read_observed"].values()):
        print(f"  expected card data reads: {result['card_read_observed']}")
    if "locate" in result:
        print(f"  first differing recorded access: {result['locate']}", flush=True)


def safe_ports(ports):
    for port in ports:
        if not 1024 <= port <= 65535:
            raise ValueError(f"invalid debug port {port}")
        with socket.socket() as sock:
            try:
                sock.bind(("127.0.0.1", port))
            except OSError as err:
                raise ValueError(f"debug port {port} is already in use: {err}") from err


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    base_args = parser.add_mutually_exclusive_group(required=True)
    base_args.add_argument("--base", type=Path)
    base_args.add_argument("--base-ref", help="build or reuse BASE at this git revision")
    parser.add_argument("--new", required=True, type=Path)
    parser.add_argument("--profile", default="faithful", choices=("faithful", "shipped"))
    parser.add_argument("--scenario", action="append", help="select scenario by name (repeatable)")
    parser.add_argument("--label", default="gate")
    parser.add_argument("--port", type=int, default=4510, help="first of two consecutive debug ports")
    parser.add_argument("--locate", action="store_true")
    parser.add_argument("--savestate", metavar="SCENARIO:REL:FRAMES",
                        help="save on BASE around REL and compare FRAMES after both runtimes load it")
    args = parser.parse_args()
    scenarios = {}
    state_check = None

    def add_scenario(name, parents=()):
        if not re.fullmatch(r"[a-zA-Z0-9_-]+", name) or name in parents:
            raise ValueError(f"invalid scenario or card dependency cycle: {name}")
        if name in scenarios:
            return
        scenario = Scenario.read(SCENARIOS / f"{name}.txt")
        if scenario.card_from:
            add_scenario(scenario.card_from, (*parents, name))
        for _, signal, _ in scenario.checkpoints:
            if check_spec(signal) is None:
                raise ValueError(f"{name}: unknown checkpoint signal {signal!r}")
        scenarios[name] = scenario

    try:
        if not re.fullmatch(r"[a-zA-Z0-9_-]+", args.label):
            raise ValueError("label must contain only letters, digits, underscores and hyphens")
        for name in args.scenario or sorted(p.stem for p in SCENARIOS.glob("*.txt")):
            add_scenario(name)
        if not scenarios:
            raise ValueError("no equivalence scenarios found")
        if args.savestate:
            name, when, length = args.savestate.split(":")
            add_scenario(name)
            when, length = int(when), int(length)
            scenario = scenarios[name]
            if not 0 < when <= scenario.frames or not 1 <= length <= 10000:
                raise ValueError("save-state capture or replay frame count out of range")
            state_check = (scenario, when, length)
        if not args.new.is_file() or not BIOS.is_file() or not DISC.is_file():
            raise ValueError("NEW executable, local SCPH1001 BIOS and local CUE must exist")
        ports = (args.port, args.port + 1)
        safe_ports(ports)
        rev, base = clean_baseline(args.base_ref) if args.base_ref else (None, args.base.resolve())
        if not base.is_file():
            raise ValueError(f"BASE executable not found: {base}")
        exes = (stage_runtime(base, args.profile, "base"),
                stage_runtime(args.new.resolve(), args.profile, "new"))
        sites = eq_gate_coverage.inventory()
    except (OSError, ValueError, subprocess.CalledProcessError) as err:
        parser.error(str(err))

    report_root = ANALYSIS / "eq" / args.label
    report_root.mkdir(parents=True, exist_ok=True)
    # Keep prior evidence and allow reruns of the same label without deleting files.
    out = report_root / time.strftime("%Y%m%d-%H%M%S")
    out.mkdir()
    started = time.monotonic()
    report = {"profile": args.profile, "environment": profile_env(args.profile),
              "base_revision": rev, "base": str(base), "new": str(args.new.resolve()),
              "intervention_sites": sites, "coverage_file": str(out / "coverage.md"), "scenarios": {}}
    code = 0
    source_cards = {}
    print(f"Profile {args.profile}. Output {out}", flush=True)
    for name, scenario in scenarios.items():
        t0 = time.monotonic()
        print(f"[{name}] rel {scenario.frames}", flush=True)
        try:
            if scenario.card_from and scenario.card_from not in source_cards:
                raise GateError(f"card source {scenario.card_from} did not complete")
            cards = source_cards.get(scenario.card_from, (None, None))
            (b, n), tries = warm_pair(exes, scenario, out / name, ports, args.profile,
                                      card_sources=cards, sites=sites)
            result = compare(b, n, scenario.slot is not None, scenario.card_write)
            result.update(attempts=tries, rel_frames=scenario.frames)
            if result["verdict"] in ("differs", "identical"):
                source_cards[name] = tuple(Path(run["dir"]) / "cards" for run in (b, n))
            if args.locate and "first_diff" in result and result["first_diff"]["columns"] != ["since"]:
                rel = result["first_diff"]["rel"]
                options = ({"record_rel": rel} if scenario.slot is not None else
                           {"side_options": tuple({"record_absolute": r["anchor"] + rel - 1} for r in (b, n))})
                rb, rn = run_pair(exes, scenario, out / name / "locate", ports, args.profile,
                                  card_sources=cards, **options)
                if "record" in rb and "record" in rn:
                    result["locate"] = locate(rb["record"], rn["record"])
                else:
                    result["locate_error"] = [summarize(rb), summarize(rn)]
        except (OSError, ValueError, KeyError, GateError) as err:
            result = {"verdict": "error", "base": {"error": str(err)}}
        result["wall_s"] = round(time.monotonic() - t0, 2)
        report["scenarios"][name] = result
        show(name, result)
        code = max(code, {"identical": 0, "differs": 1, "error": 2, "state-refused": 2}[result["verdict"]])
        write_report(report_root, out, report)

    if state_check:
        scenario, when, length = state_check
        cards = source_cards.get(scenario.card_from, (None, None))[0]
        capture = run_build(exes[0], scenario, out / "state-capture", ports[0], args.profile,
                            cards_from=cards, capture_at=when)
        if "saved" in capture and not capture.get("error"):
            state = capture["saved"]
            fixture = Restore(Path(state["file"]), Path(capture["dir"]) / "cards", SAVE_SLOT, length)
            (b, n), tries = warm_pair(exes, scenario, out / "state-compare", ports, args.profile,
                                      restore=fixture, sites=sites)
            try:
                result = compare(b, n, restored=True)
            except GateError as err:
                result = {"verdict": "error", "base": {"error": str(err)}}
            result.update(capture=state, rel_frames=length, attempts=tries)
        else:
            result = {"verdict": "error", "base": capture}
        report["savestate"] = result
        show("savestate", result)
        code = max(code, {"identical": 0, "differs": 1, "error": 2, "state-refused": 0}[result["verdict"]])
    report["exit"] = code
    report["wall_s"] = round(time.monotonic() - started, 2)
    write_report(report_root, out, report)
    print(f"Report: {out / 'report.json'}", flush=True)
    return code


def write_report(report_root, out, report):
    data = json.dumps(report, indent=2) + "\n"
    (out / "report.json").write_text(data, encoding="utf-8")
    (report_root / "report.json").write_text(data, encoding="utf-8")
    scenarios = dict(report["scenarios"])
    if "savestate" in report:
        scenarios["savestate"] = report["savestate"]
    eq_gate_coverage.write_table(out, report["intervention_sites"], scenarios)


if __name__ == "__main__":
    sys.exit(main())
