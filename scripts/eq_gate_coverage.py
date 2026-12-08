"""Observed guest PCs for the gate's intervention inventory."""

import json
import re
import tomllib
from collections import defaultdict

from smoke_boot import ROOT

PC = r"0x[0-9A-Fa-f]{8}"
REGISTER = re.compile(
    r'\bpsx_mod_register_(instruction_plugin|function_override|function_entry_plugin)'
    r'\s*\([^,]+,\s*([^,]+),'
)


def inventory():
    sites = defaultdict(set)

    def add(address, owner):
        sites[int(address, 0) | 0x80000000].add(owner)

    config = tomllib.loads((ROOT / "game.toml").read_text(encoding="utf-8"))
    for pc in config["recompiler"].get("mod_instruction_sites", ()):
        add(pc, "game.toml mod_instruction_sites")
    for key, values in config.get("widescreen", {}).get("cull", {}).items():
        for pc in values:
            add(pc, f"game.toml widescreen.cull.{key}")
    for section, table in config.items():
        if not isinstance(table, dict):
            continue
        for key, value in table.items():
            if re.search(r"hook|patch|replacement", key) and key != "mod_instruction_sites":
                for pc in re.findall(PC, json.dumps(value)):
                    add(pc, f"game.toml {section}.{key}")

    for file in sorted((ROOT / "src").glob("*.c")):
        source = re.sub(r"/\*.*?\*/|//[^\n]*", "", file.read_text(encoding="utf-8"), flags=re.S)
        definitions = dict(re.findall(rf"^\s*#define\s+(\w+)\s+({PC})[uU]?\b", source, re.M))
        arrays = dict(re.findall(r"\b(\w+)\s*\[[^\]]*\]\s*=\s*\{([^{}]*)\}", source))
        for kind, token in REGISTER.findall(source):
            name = token.strip()
            if "[" in name:
                address = arrays.get(name.split("[", 1)[0].strip(), "")
            else:
                address = definitions.get(name, name)
            addresses = re.findall(PC, address)
            if not addresses:
                raise ValueError(f"{file.name}: cannot resolve intervention address {name}")
            owner = f"src/{file.name}" + (" (function replacement)" if kind == "function_override" else "")
            for pc in addresses:
                add(pc, owner)

    def aot_patches(value):
        if isinstance(value, dict):
            for patch in value.get("runtime_patches", []):
                add(patch["address"], "aot/overlays.json (guest patch)")
            for child in value.values():
                aot_patches(child)
        elif isinstance(value, list):
            for child in value:
                aot_patches(child)

    aot_patches(json.loads((ROOT / "aot" / "overlays.json").read_text(encoding="utf-8")))
    return {f"0x{pc:08X}": sorted(owners) for pc, owners in sorted(sites.items())}


# fntrace arms up to 32 actual dispatch targets. Put known entry points first.
# Remaining addresses use pc_probe, which observes block leaders in full-debug
# builds. A zero count for a mid-block site cannot prove non-execution.
ENTRY_POINTS = (0x800115AC, 0x800142F4, 0x80018D28, 0x8001B10C, 0x8001BC50,
                0x8001E07C, 0x800F5AF8, 0x800F70D0)


def trace_environment(sites):
    priority = [f"0x{pc:08X}" for pc in ENTRY_POINTS if f"0x{pc:08X}" in sites]
    dispatch = (priority + [pc for pc in sites if pc not in priority])[:32]
    probes = [pc for pc in sites if pc not in dispatch][:16]
    return dispatch, probes, {"PSX_FNTRACE_ARM": ",".join(dispatch), "PSX_PC_PROBE": ",".join(probes)}


def collect(client, sites, origin, end, trace_start):
    hits = {}
    dispatch, probes, _ = trace_environment(sites)
    armed = client.call("fntrace_armed")
    for pc in dispatch:
        target = int(pc, 16)
        dump = client.call("fntrace_dump", target_lo=pc, target_hi=f"0x{target + 1:08X}",
                           seq_lo=str(trace_start), count=16)
        if not dump.get("ok"):
            continue
        for entry in dump["entries"]:
            frame = entry["frame"]
            if origin <= frame <= end:
                hits[pc] = {"first_rel": frame - origin, "method": "dispatch",
                            "first_exact": trace_start >= dump["total"] - dump["available"]}
                break
    probe = client.call("pc_probe_dump")
    if probe.get("ok"):
        for entry in probe["samples"]:
            pc = f"0x{int(entry['pc'], 16) | 0x80000000:08X}"
            frame = entry["frame"]
            if pc in sites and origin <= frame <= end and pc not in hits:
                hits[pc] = {"first_rel": frame - origin, "method": "block/instruction probe",
                            "first_exact": False}
    for pc, owners in sites.items():
        if not any("guest patch" in owner for owner in owners):
            continue
        address = int(pc, 16) & 0x1FFFFFFF
        writes = client.call("wtrace_all_dump", addr_lo=hex(address), addr_hi=hex(address + 4), count=256)
        for entry in writes.get("entries", ()):
            if origin <= entry["frame"] <= end and entry["new"] == "0x00000000":
                hits[pc] = {"first_rel": entry["frame"] - origin, "method": "patch write",
                            "first_exact": writes["total"] == writes["available"]}
                break
    return {"hits": hits, "armed_dispatch": armed.get("targets", []),
            "armed_probes": probes, "probe_slots": probe.get("slots", [])}


def add_write_hits(hits, sites, writes, rel):
    for event in writes:
        pc = f"0x{int(event['pc'], 16) | 0x80000000:08X}"
        if pc not in sites or event["kind"] not in ("ramw", "spw", "mmiow"):
            continue
        if pc not in hits or rel < hits[pc]["first_rel"]:
            hits[pc] = {"first_rel": rel, "method": "write recorder", "first_exact": False}


def write_table(out, sites, scenarios):
    lines = ["| Address | Owner | Observed scenario/build and relative frame |",
             "| --- | --- | --- |"]
    for pc, owners in sites.items():
        cells = []
        for name, result in scenarios.items():
            for side in ("base", "new"):
                hit = result.get(side, {}).get("coverage", {}).get("hits", {}).get(pc)
                if hit:
                    frame = hit["first_rel"]
                    qualifier = "" if hit["first_exact"] else "by "
                    cells.append(f"{name}/{side} {qualifier}{frame} ({hit['method']})")
        lines.append(f"| `{pc}` | {', '.join(owners)} | {'; '.join(cells) or 'No hit observed'} |")
    (out / "coverage.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
