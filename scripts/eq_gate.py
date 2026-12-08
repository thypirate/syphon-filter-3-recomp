"""RAM equivalence gate: does a change leave the game's state untouched where it should?

Replays each scenario (an input schedule in inputs/eq/) on two builds, BASE (before the change) and NEW (after),
and compares the runtime's per-frame fingerprints: running hashes of every main-RAM, scratchpad and device-register
write, the write counts and the guest cycle count (`frame_fingerprint`). One build fed the same input is
deterministic (scripts/determinism_probe.py), so any difference comes from the change.

Frames are compared after game EXE entry (rel frames), frame by frame: the fingerprint columns are running totals
from power-on, and the additive ones (the sum over written addresses and values, the RAM/scratchpad/device-register
write counts, movie-quiet writes, guest cycles) give each frame's own share when differenced. So a change to the
power-on/BIOS phase (for example a build with or without the recompiled retail BIOS, which reaches game entry ~64
frames apart) does not hide what the game does afterwards. When both builds reach game entry on the same frame, the
comparison is the stricter ordered one instead: every column, write order and store PCs included, from
power-on. The report names the first rel
frame that differs and which columns; with --locate both builds are run again with that frame recorded
(`record_frame`) and the first differing access (kind, address, value, PC) is printed.

  python -I scripts/eq_gate.py --base build-base/SyphonFilter3_Recompiled.exe \
      --new build-win-pgxp/SyphonFilter3_Recompiled.exe [--scenario tokyo_actions ...] [--locate] [--label NAME]

Each run is headless and muted, boots the SCPH-1001 BIOS from bios/ and the disc from disc/, and gets a fresh,
empty memory-card folder (--memcard-dir): with the player's own card the title can stop on "not enough space" and
the replay never reaches gameplay. Runs start in their own folder under analysis/eq/<label>/, so nothing is written
next to the builds. Settings come from each build's folder (settings.toml, game_options.toml, input.ini,
keybinds.ini, game.toml): the gate warns when they differ, because then the builds don't run the same options.

A build compiles some code at run time on first use (kernel and low-RAM code, overlays; cached in <build>/cache) and
runs it in the interpreter until it is ready, at a point that depends on host timing. A pair whose cache grew during
the run is therefore run again (up to 3 attempts); a build compared for the first time costs one extra run.

A scenario file is a PSX_INPUT_SCHEDULE ("<frame> <pad word> [<hold>]", frames after game EXE entry 0x800FB368)
with a "# rel-frames: N" line giving where the runs stop.

What it proves: the two builds wrote the same values to RAM, scratchpad and device registers, in the same order, on
every compared frame, for these inputs. It does not prove the game is faithful to the console (that is the Beetle
comparison), and code the scenarios never reach is not tested. Features that change the game on purpose (camera
collision, draw distance) show up as differences while they are on in both builds.

Exit status: 0 all scenarios identical, 1 a scenario differs, 2 a run failed.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from smoke_boot import DISC, ROOT, Client  # noqa: E402

# Test runs make no sound: SDL's dummy audio driver (SDL3 reads SDL_AUDIO_DRIVER, SDL2 SDL_AUDIODRIVER).
MUTED = {"SDL_AUDIO_DRIVER": "dummy", "SDL_AUDIODRIVER": "dummy"}
ANCHOR = 0x800FB368  # game EXE entry; schedule frames count from its first hit
COLS = ("wr", "pc", "wc", "ws", "mmio", "mc", "sp", "sc", "qc", "cyc")
ADDITIVE = ("ws", "wc", "sc", "mc", "qc", "cyc")  # running sums: a frame's own value is a difference
COL_NAMES = {"wr": "RAM writes (ordered)", "pc": "RAM store PCs", "wc": "RAM write count",
             "ws": "RAM written addresses and values", "mmio": "device-register writes",
             "mc": "device-register write count", "sp": "scratchpad writes", "sc": "scratchpad write count",
             "qc": "movie-quiet writes", "cyc": "guest cycles", "since": "frames between fingerprints"}
SETTINGS_FILES = ("settings.toml", "game_options.toml", "input.ini", "keybinds.ini", "game.toml")
SCENARIOS = ROOT / "inputs" / "eq"
STALL_S = 60            # a run whose guest frame stops advancing this long has hung
ANCHOR_BY_FRAME = 3000  # game entry is normally at frame ~986 with the SCPH-1001 BIOS


def scenario_frames(path):
    m = re.search(r"^#\s*rel-frames:\s*(\d+)", path.read_text(), re.M)
    if not m:
        raise SystemExit(f"{path}: no '# rel-frames: N' line")
    return int(m.group(1))


def file_hash(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()[:16] if p.is_file() else None


def run_build(exe, schedule, rel_frames, run_dir, port, record_frame=None):
    """One headless run to rel_frames after the anchor. Returns anchor, fingerprints, screenshot and, when
    record_frame is given, that frame's ordered access log."""
    if run_dir.exists():
        shutil.rmtree(run_dir)
    cards = run_dir / "cards"
    cards.mkdir(parents=True)
    env = {**os.environ, **MUTED, "PSX_DEBUG_SERVER": "1", "PSX_BIOS_HLE": "0",
           "PSX_INPUT_SCHEDULE": str(schedule), "PSX_CYC_WATCH": f"0x{ANCHOR:08X}", "PSX_CYC_WATCH_N": "1"}
    cmd = [str(exe), "--headless", "--no-launcher", "--bios", str(ROOT / "bios" / "SCPH1001.BIN"),
           "--disc", str(DISC), "--debug-port", str(port), "--memcard-dir", str(cards)]
    log = (run_dir / "runtime.log").open("w")
    proc = subprocess.Popen(cmd, cwd=run_dir, stdout=log, stderr=subprocess.STDOUT, env=env)
    res = {"exe": str(exe)}
    try:
        client = None
        for _ in range(600):
            try:
                client = Client(port)
                break
            except OSError:
                if proc.poll() is not None:
                    raise RuntimeError("exited before its debug server answered")
                time.sleep(0.05)
        if client is None:
            raise RuntimeError("no debug server")
        st = client.call("input_schedule_status")
        if not st.get("ok") or st.get("steps", 0) <= 0:
            raise RuntimeError(f"input schedule not loaded: {st}")
        if record_frame is not None:
            r = client.call("record_frame", frame=record_frame)
            if not r.get("ok") or r.get("cur_frame", 0) >= record_frame:
                raise RuntimeError(f"record_frame {record_frame} could not be armed in time: {r}")
        t0 = time.time()
        last_frame, last_move = -1, time.time()
        while True:
            st = client.call("input_schedule_status")
            f = st.get("rel_frame")
            g = st.get("frame", 0)
            if g != last_frame:
                last_frame, last_move = g, time.time()
            elif time.time() - last_move > STALL_S:
                raise RuntimeError(f"guest frame stuck at {g} for {STALL_S} s")
            if (f is None or f < 0) and g > ANCHOR_BY_FRAME:
                raise RuntimeError(f"game entry {ANCHOR:08X} not reached by frame {g}: the build may lack "
                                   f"PSX_CYC_WATCH / PSX_INPUT_SCHEDULE (fork feat/input-schedule)")
            if record_frame is not None and st.get("frame", 0) > record_frame + 1:
                res["anchor_frame"] = st["frame"] - f if f is not None and f >= 0 else None
                break
            if f is not None and f >= rel_frames:
                # Same reply, same instant: the frame counter at relative frame 0.
                res["anchor_frame"] = st["frame"] - f
                res["input_frames"] = st.get("applied")
                break
            if proc.poll() is not None:
                raise RuntimeError(f"exited at rel_frame {f}")
            if time.time() - t0 > 1800:
                raise RuntimeError(f"timeout at rel_frame {f}")
            time.sleep(0.2)
        if record_frame is None:
            fp = client.call("frame_fingerprint", count=32768, timeout=120)
            if not fp.get("ok"):
                raise RuntimeError(f"frame_fingerprint failed: {fp}")
            res["entries"] = fp.get("entries", [])
            shot = (run_dir / "last.png").resolve()
            res["screenshot"] = str(shot) if client.call("screenshot_file", path=str(shot)).get("ok") else None
        else:
            log_entries, offset, total = [], 0, None
            while total is None or offset < total:
                r = client.call("record_frame_dump", offset=offset, count=4000, timeout=60)
                if not r.get("ok"):
                    raise RuntimeError(f"record_frame_dump failed: {r}")
                total = r.get("total", 0)
                ents = r.get("entries", [])
                if not ents:
                    break
                log_entries += ents
                offset += len(ents)
            res["record"] = {"frame": record_frame, "total": total, "entries": log_entries}
        res["wall_s"] = round(time.time() - t0, 1)
        try:
            client.call("quit", timeout=5)
        except OSError:
            pass
    except Exception as e:  # noqa: BLE001 - reported per run
        res["error"] = str(e)
    finally:
        try:
            proc.wait(timeout=20)
        except subprocess.TimeoutExpired:
            proc.kill()
        log.close()
    return res


def cache_files(exe):
    """The build's run-time compile cache (code the runtime compiles in the background on first use)."""
    root = exe.parent / "cache"
    return {str(p.relative_to(root)) for p in root.rglob("*") if p.is_file()} if root.is_dir() else set()


def run_pair(base, new, schedule, rel_frames, out, ports, record_frames=(None, None)):
    """Both builds at once (one build is deterministic under load). record_frames: the absolute frame to record
    in each build, or None."""
    results = {}

    def go(key, exe, port, rec):
        results[key] = run_build(exe, schedule, rel_frames, out / key, port, rec)

    ts = [threading.Thread(target=go, args=(k, e, p, r))
          for k, e, p, r in (("base", base, ports[0], record_frames[0]), ("new", new, ports[1], record_frames[1]))]
    for t in ts:
        t.start()
    for t in ts:
        t.join()
    return results["base"], results["new"]


def per_frame(entries, anchor):
    """Per-frame values keyed by frame after game entry. The fingerprint columns are running totals from power-on;
    the additive ones (sums and counts) differenced against the previous recorded frame give that frame's own
    writes, so builds whose BIOS phase differs still compare frame by frame after game entry."""
    out, prev = {}, None
    for e in sorted(entries, key=lambda x: x["frame"]):
        rel = e["frame"] - anchor
        # Both ends after game entry: the entry frame itself still holds the end of the BIOS phase.
        if prev is not None and prev["frame"] - anchor >= 0:
            d = {"since": prev["frame"] - anchor, "frame": e["frame"]}
            for c in ADDITIVE:
                v, p = e.get(c), prev.get(c)
                if isinstance(v, str):
                    v, p = int(v, 16), int(p, 16)
                d[c] = (v - p) % (1 << 64)
            out[rel] = d
        prev = e
    return out


def first_difference(base, new):
    """Ordered comparison (every hash column) when both builds reach game entry on the same frame and match
    before it; otherwise, and for the frames after the first ordered difference, per-frame sums from game entry."""
    a, b = base["per_frame"], new["per_frame"]
    common = sorted(set(a) & set(b))
    for rel in common:
        diff = [c for c in ADDITIVE if a[rel][c] != b[rel][c]]
        if a[rel]["since"] != b[rel]["since"]:
            diff.append("since")
        if diff:
            return common, rel, diff, a[rel], b[rel]
    return common, None, [], None, None


def ordered_first_difference(base, new):
    """Same game-entry frame: compare every column, ordered hashes included, frame by frame from power-on.
    Returns (common rel frames, first differing rel frame or None, columns, base entry, new entry)."""
    anchor = base["anchor_frame"]
    x = {e["frame"]: e for e in base["entries"]}
    y = {e["frame"]: e for e in new["entries"]}
    common = sorted(set(x) & set(y))
    for f in common:
        diff = [c for c in COLS if x[f].get(c) != y[f].get(c)]
        if diff:
            return [c - anchor for c in common if c >= anchor], f - anchor, diff, x[f], y[f]
    return [c - anchor for c in common if c >= anchor], None, [], None, None


def first_access_difference(base_rec, new_rec):
    a, b = base_rec["entries"], new_rec["entries"]
    key = lambda e: (e.get("kind"), e.get("addr"), e.get("val"), e.get("pc"))  # noqa: E731
    for i in range(min(len(a), len(b))):
        if key(a[i]) != key(b[i]):
            return i
    return min(len(a), len(b)) if len(a) != len(b) else None


def fmt_access(e):
    return f"{e['kind']:5} addr {e['addr']} val {e['val']} pc {e['pc']} ra {e['ra']}" if e else "(none)"


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    ap.add_argument("--base", type=Path, required=True, help="runtime exe from before the change")
    ap.add_argument("--new", type=Path, required=True, help="runtime exe with the change")
    ap.add_argument("--scenario", action="append",
                    help="scenario name in inputs/eq/ (repeatable; default: all)")
    ap.add_argument("--locate", action="store_true",
                    help="on a difference, run both again recording the first differing frame")
    ap.add_argument("--label", default="gate")
    a = ap.parse_args()
    base, new = a.base.resolve(), a.new.resolve()
    for exe in (base, new):
        if not exe.is_file():
            ap.error(f"no such exe: {exe}")
    names = a.scenario or sorted(p.stem for p in SCENARIOS.glob("*.txt"))
    out_root = ROOT / "analysis" / "eq" / a.label
    out_root.mkdir(parents=True, exist_ok=True)

    differ = [f for f in SETTINGS_FILES if file_hash(base.parent / f) != file_hash(new.parent / f)]
    if differ:
        print(f"WARNING: the builds' folders hold different {', '.join(differ)}: they may not run the same "
              f"options, so differences can come from settings, not code.")

    report = {"base": str(base), "new": str(new), "settings_differ": differ, "scenarios": {}}
    status = 0
    for name in names:
        sched = SCENARIOS / f"{name}.txt"
        if not sched.is_file():
            ap.error(f"no scenario {sched}")
        rel = scenario_frames(sched)
        out = out_root / name
        print(f"[{name}] running both builds to rel {rel} ...", flush=True)
        for attempt in range(1, 4):
            before = (cache_files(base), cache_files(new))
            b, n = run_pair(base, new, sched, rel, out, (4610, 4622))
            grew = [k for k, exe, old_set in (("base", base, before[0]), ("new", new, before[1]))
                    if cache_files(exe) - old_set]
            if not grew:
                break
            # Code compiled during the run ran in the interpreter until it was ready, at a host-timing-dependent
            # point, so the two runs are not comparable. The cache is warm now: run the pair again.
            print(f"[{name}] {' and '.join(grew)} compiled code during the run (cold cache); running again "
                  f"(attempt {attempt + 1}) ...", flush=True)
        else:
            print(f"[{name}] the compile cache kept growing; comparing the last attempt anyway")
        rep = {"rel_frames": rel}
        for k, r in (("base", b), ("new", n)):
            rep[k] = {x: r.get(x) for x in ("anchor_frame", "input_frames", "wall_s", "screenshot", "error")}
            rep[k]["frames"] = len(r.get("entries", []))
        if b.get("error") or n.get("error"):
            print(f"[{name}] RUN FAILED: base: {b.get('error')}  new: {n.get('error')}")
            rep["verdict"] = "error"
            status = max(status, 2)
            report["scenarios"][name] = rep
            continue
        b["per_frame"] = per_frame(b["entries"], b["anchor_frame"])
        n["per_frame"] = per_frame(n["entries"], n["anchor_frame"])
        ordered = b["anchor_frame"] == n["anchor_frame"]
        if ordered:
            common, rel_d, cols, ea, eb = ordered_first_difference(b, n)
        else:
            common, rel_d, cols, ea, eb = first_difference(b, n)
        rep["common_frames"] = len(common)
        rep["compare"] = "ordered from power-on" if ordered else "per-frame sums from game entry"
        if b["anchor_frame"] != n["anchor_frame"]:
            print(f"[{name}] game entry at frame {b['anchor_frame']} (base) vs {n['anchor_frame']} (new): the "
                  f"power-on/BIOS phase differs, compared from game entry")
        if rel_d is None:
            how = ("every write in the same order, from power-on" if ordered else
                   "the same written addresses, values and counts on every frame from game entry")
            print(f"[{name}] IDENTICAL: {len(common)} frames after game entry (rel {common[0]}..{common[-1]}), "
                  f"{how}; input on {b['input_frames']} frames")
            rep["verdict"] = "identical"
            report["scenarios"][name] = rep
            continue
        status = max(status, 1)
        rep["verdict"] = "differs"
        fb, fn = b["anchor_frame"] + rel_d, n["anchor_frame"] + rel_d
        rep["first_diff"] = {"rel": rel_d, "frame_base": fb, "frame_new": fn, "columns": cols,
                             "base": {c: ea.get(c) for c in cols}, "new": {c: eb.get(c) for c in cols}}
        print(f"[{name}] DIFFERS ({rep['compare']}) from rel {rel_d} (frame {fb} base, {fn} new): "
              + ", ".join(COL_NAMES[c] for c in cols))
        for c in cols:
            print(f"    {c:5}  base {ea.get(c)}  new {eb.get(c)}")
        if a.locate:
            # Fingerprint N is taken just after the frame counter becomes N, so it holds the writes made while
            # the counter was N-1; record_frame logs the writes made while the counter equals its frame.
            print(f"[{name}] recording the writes behind fingerprint rel {rel_d} (counter {fb - 1} base, "
                  f"{fn - 1} new) on both builds ...", flush=True)
            rb, rn = run_pair(base, new, sched, rel, out / "locate", (4634, 4646), record_frames=(fb - 1, fn - 1))
            if rb.get("error") or rn.get("error"):
                print(f"[{name}] locate failed: base: {rb.get('error')}  new: {rn.get('error')}")
            else:
                ra, rbn = rb["record"], rn["record"]
                i = first_access_difference(ra, rbn)
                loc = {"accesses_base": ra["total"], "accesses_new": rbn["total"], "first_index": i}
                if i is None:
                    print(f"[{name}] rel {rel_d}: the recorded accesses are identical ({ra['total']}); the "
                          f"difference is in a column the recorder does not hold")
                else:
                    ea_ = ra["entries"][i] if i < len(ra["entries"]) else None
                    eb_ = rbn["entries"][i] if i < len(rbn["entries"]) else None
                    loc["base"], loc["new"] = ea_, eb_
                    print(f"[{name}] first differing access, #{i} of {ra['total']} (base) / {rbn['total']} (new):")
                    print(f"    base  {fmt_access(ea_)}")
                    print(f"    new   {fmt_access(eb_)}")
                    for j in range(max(0, i - 3), i):
                        print(f"    before #{j}: {fmt_access(ra['entries'][j])}")
                rep["locate"] = loc
        report["scenarios"][name] = rep

    (out_root / "report.json").write_text(json.dumps(report, indent=2))
    print(f"report: {out_root / 'report.json'}")
    print({0: "GATE PASSED: identical", 1: "GATE FAILED: differences", 2: "GATE ERROR: a run failed"}[status])
    return status


if __name__ == "__main__":
    sys.exit(main())
