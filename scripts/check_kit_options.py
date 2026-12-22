#!/usr/bin/env python3
"""Drift test for the kit build flavor: the cmake options each build path passes to `psxrecomp_cli.py rebuild`.

    py -3 scripts/check_kit_options.py [--table] [REPO ...]      (default REPO: this checkout)

Paths read (all optional except the player scripts):
  wizard  codegen_setup.c rebuild_cmake_options_file and kRebuildCmakeExtra (the setup launcher's first-run rebuild;
          `#ifdef _WIN32` parts apply to Windows only). Only the Windows kit ships the launcher; the non-Windows list
          is still compared. A codegen_setup.c with neither gives the wizard no flavor, and the check fails.
  cmd     packaging/kit/Build_From_Disc.cmd (Windows)
  sh      packaging/kit/build_from_disc.sh (Linux, macOS)
  cache   scripts/build_kit_cache.sh (seeds the Windows kit's compiler cache; must equal the Windows player build)
  ci      .github/workflows/release.yml, step "Compile runtime and title sources (no game C)" (all three runners)
  test    scripts/test_build.sh (the pre-push test build, Windows)
A path may take its options from packaging/kit/cmake_options.txt instead of literal flags: `rebuild
--cmake-options-file` (scripts) or `.rebuild_cmake_options_file` (codegen_setup.c). The file is read with the
framework's own parser (psxrecomp/psxrecomp_cli.py), per platform: `windows:`, `linux:` and `macos:` lines apply on
that platform only, unless the call passes --cmake-options-platform. As in `rebuild`, file options come first.

Each path's options are resolved to EFFECTIVE values: the framework defaults at the repo's psxrecomp pin (option()
and CACHE set() in cmake/ and runtime/, PSX_MOD_DEVELOPER_CHANNEL from the CI variable), the port's own option()
defaults, what `rebuild` always passes, then the path's flags in order (the last one wins). Every (path, platform)
is compared with that platform's player script (cmd on Windows, sh on Linux and macOS), and sh with cmd. A difference
fails unless ALLOWED lists it with its value and the reason. Flags that only restate a default are reported as notes,
not failures. Exit status 1 on any unlisted difference.
"""
import argparse
import fnmatch
import importlib.util
import re
import shlex
import subprocess
import sys
import tomllib
from pathlib import Path

OPTIONS_FILE = "packaging/kit/cmake_options.txt"
CI_STEP = "Compile runtime and title sources (no game C)"
PLATFORMS = ("windows", "linux", "macos")
REFERENCE = ("cmd", "windows")
VERSION_REFS = ("%VERSION%", "${VERSION}", "$VERSION", "${{ needs.prepare.outputs.version }}")

# (game, path, platform, option, value the path ends up with, reason). Shell-style patterns; "*" for any.
ALLOWED = [
    ("*", "ci", "*", "PSXRECOMP_REQUIRE_GAME_C", "OFF",
     "CI has no disc, so it compiles the runtime in the framework's no-game-C (setup-host) shape"),
    ("*", "ci", "*", "PSXRECOMP_FORCE_SETUP_HOST", "ON", "CI: no-game-C shape (see PSXRECOMP_REQUIRE_GAME_C)"),
    ("*", "ci", "*", "PSX_SETUP_WIZARD", "ON", "CI: no-game-C shape (see PSXRECOMP_REQUIRE_GAME_C)"),
    ("*", "ci", "*", "PSXRECOMP_ALLOW_NO_BIOS", "ON", "CI: no retail BIOS on a runner"),
    ("*", "ci", "*", "PSX_DEPS_OFFLINE", "ON", "CI: any download fails, proving the kit carries its dependencies"),
    ("*", "ci", "*", "PSX_MOD_DEVELOPER_CHANNEL", "OFF",
     "framework default follows the CI variable (runtime.cmake); a player's PC has no CI variable, so ON there"),
    ("*", "cache", "windows", "PSXRECOMP_CCACHE_SEED_DIR", "*", "cache mechanics: where the seeded cache is written"),
    ("*", "cache", "windows", "PSXRECOMP_CCACHE_SEED_STATS", "ON", "cache mechanics: hit/miss counts for the checks"),
    ("*", "wizard", "*", "PSX_GAME_VERSION", "<VERSION_FILE>",
     "the wizard passes no version: CMakeLists.txt's VERSION_FILE gives the kit's VERSION, the value the scripts pass"),
]


def run_git(repo: Path, *args: str) -> str | None:
    p = subprocess.run(["git", "-C", str(repo), *args], capture_output=True, text=True, encoding="utf-8",
                       errors="replace")
    return p.stdout if p.returncode == 0 else None


def cat_files(repo: Path, specs: list[str]) -> list[str]:
    """Contents of `<rev>:<path>` blobs in one git process."""
    p = subprocess.run(["git", "-C", str(repo), "cat-file", "--batch"], input=("\n".join(specs) + "\n").encode(),
                       capture_output=True, text=False, check=True)
    out, data, pos = [], p.stdout, 0
    for _ in specs:
        nl = data.index(b"\n", pos)
        head = data[pos:nl].split()
        if head[-1] == b"missing":
            out.append("")
            pos = nl + 1
            continue
        size = int(head[2])
        out.append(data[nl + 1:nl + 1 + size].decode("utf-8", "replace"))
        pos = nl + 1 + size + 1
    return out


def norm_value(v: str) -> str:
    v = v.strip().strip('"')
    if v in VERSION_REFS or v.startswith("${{"):
        return "<VERSION>"
    up = v.upper()
    if up in ("ON", "TRUE", "YES", "1"):
        return "ON"
    if up in ("OFF", "FALSE", "NO", "0"):
        return "OFF"
    return v


def parse_define(arg: str) -> tuple[str, str] | None:
    m = re.fullmatch(r"-D([A-Za-z_][A-Za-z0-9_]*)(?::[A-Z]+)?=(.*)", arg.strip().strip('"'))
    return (m.group(1), norm_value(m.group(2))) if m else None


# ---------------------------------------------------------------------------------------------------- defaults
class Defaults:
    def __init__(self, repo: Path):
        self.notes: list[str] = []
        self.values: dict[str, str] = {}
        self.dev_channel_by_ci = False
        fw = repo / "psxrecomp"
        tree = run_git(repo, "ls-tree", "HEAD", "psxrecomp")
        pin = tree.split()[2] if tree else None
        texts = []
        names = run_git(fw, "ls-tree", "-r", "--name-only", pin, "--", "cmake", "runtime") if pin else None
        if names is not None:
            self.source = f"psxrecomp {pin[:8]} (pin)"
            want = [f"{pin}:{n}" for n in names.split() if n.endswith((".cmake", "CMakeLists.txt"))]
            *texts, cli = cat_files(fw, want + [f"{pin}:psxrecomp_cli.py"])
        else:  # no git objects for the pin (e.g. an extracted kit): the files on disk
            self.source = "psxrecomp working files (pin not readable)"
            for p in list((fw / "cmake").glob("*.cmake")) + list((fw / "runtime").glob("*.cmake")):
                texts.append(p.read_text(encoding="utf-8", errors="replace"))
            cli = (fw / "psxrecomp_cli.py").read_text(encoding="utf-8", errors="replace")
        seen: dict[str, set[str]] = {}
        for t in texts:
            for m in re.finditer(r'option\(\s*(\w+)\s+"(?:[^"\\]|\\.)*"\s+(\w+)\s*\)', t):
                seen.setdefault(m.group(1), set()).add(norm_value(m.group(2)))
            for m in re.finditer(r'set\(\s*(\w+)\s+"?([^"\s)]*)"?\s+CACHE\s', t):
                if not m.group(2).startswith("${"):
                    seen.setdefault(m.group(1), set()).add(norm_value(m.group(2)))
            if re.search(r"if\(NOT DEFINED PSX_MOD_DEVELOPER_CHANNEL\)\s*\n\s*if\(DEFINED ENV\{CI\}", t):
                self.dev_channel_by_ci = True
        for k, vs in seen.items():
            if len(vs) == 1:
                self.values[k] = next(iter(vs))
        self.values.setdefault("BUILD_TESTING", "ON")      # CTest's option()
        self.values.setdefault("PSX_DEPS_OFFLINE", "OFF")  # follows $PSX_DEPS_OFFLINE, which no path sets
        port = (repo / "CMakeLists.txt").read_text(encoding="utf-8", errors="replace")
        for m in re.finditer(r'option\(\s*(\w+)\s+"(?:[^"\\]|\\.)*"\s+(\w+)\s*\)', port):
            self.values[m.group(1)] = norm_value(m.group(2))
        # What `rebuild` itself passes before the caller's --cmake-extra (cmd_rebuild's cmake_extra list, plus
        # PSX_DEBUG_TOOLS=OFF in the no-PGO configure every kit path uses).
        self.cli_forced: list[tuple[str, str]] = []
        m = re.search(r"\n    cmake_extra = \[(.*?)\]", cli, re.S)
        if m:
            self.cli_forced = [d for d in (parse_define(s) for s in re.findall(r'"(-D[^"]+)"', m.group(1))) if d]
        if 'cmake_extra + ["-DPSX_DEBUG_TOOLS=OFF"] + user_extra' in cli:
            self.cli_forced.append(("PSX_DEBUG_TOOLS", "OFF"))
        if not self.dev_channel_by_ci:
            self.notes.append("PSX_MOD_DEVELOPER_CHANNEL: the CI-variable default was not found; re-check runtime.cmake")

    def base(self, ci: bool) -> dict[str, str]:
        v = dict(self.values)
        if self.dev_channel_by_ci:
            v["PSX_MOD_DEVELOPER_CHANNEL"] = "OFF" if ci else "ON"
        for k, val in self.cli_forced:
            v[k] = val
        return v


# ---------------------------------------------------------------------------------------------- single source
class Rebuild:
    """One `rebuild` call: its --cmake-options-file paths, --cmake-options-platform and --cmake-extra values."""

    def __init__(self, files: list[str], platform: str | None, extra: list[str]):
        self.files, self.platform, self.extra = files, platform, extra

    def args(self, repo: Path, plat: str, where: str) -> list[str]:
        """The options `rebuild` configures with on `plat`: every file's (in order), then --cmake-extra's."""
        out = []
        for f in self.files:
            cli = framework_cli(repo, where)
            # Kit paths: relative to the kit root, or under a variable that names it (${KIT}, %CD%).
            rel = re.sub(r"^(\$\{?\w+\}?|%\w+%)[/\\]", "", f.strip('"')).replace("\\", "/")
            try:
                out += cli.read_cmake_options_file(repo / rel, "" if self.platform == "none" else self.platform or plat)
            except cli.CmakeOptionsFileError as exc:
                raise SystemExit(f"{where}: {exc}")
        return out + self.extra


_CLI: dict[Path, object] = {}


def framework_cli(repo: Path, where: str):
    """The port's own psxrecomp_cli.py (working files), whose parser `rebuild` uses for --cmake-options-file."""
    if repo not in _CLI:
        path = repo / "psxrecomp" / "psxrecomp_cli.py"
        spec = importlib.util.spec_from_file_location(f"psxrecomp_cli_{len(_CLI)}", path)
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        if not hasattr(mod, "read_cmake_options_file"):
            raise SystemExit(f"{where} passes --cmake-options-file, which {path} does not know: bump the psxrecomp pin")
        _CLI[repo] = mod
    return _CLI[repo]


def rebuild_from_words(words: list[str]) -> Rebuild:
    files, platform, extra = [], None, []
    for i, w in enumerate(words):
        nxt = words[i + 1] if i + 1 < len(words) else ""
        if w.startswith("--cmake-extra="):
            extra.append(w[len("--cmake-extra="):])
        elif w == "--cmake-options-file" or w.startswith("--cmake-options-file="):
            files.append(w.partition("=")[2] or nxt)
        elif w == "--cmake-options-platform" or w.startswith("--cmake-options-platform="):
            platform = w.partition("=")[2] or nxt
    return Rebuild(files, platform, extra)


# ------------------------------------------------------------------------------------------------- extractors
def logical_lines(text: str) -> list[str]:
    return text.replace("\\\r\n", " ").replace("\\\n", " ").splitlines()


def bash_rebuild_args(text: str, where: str) -> Rebuild:
    """The `psxrecomp_cli.py rebuild` call in a bash text, expanding "${ARRAY[@]}"."""
    arrays: dict[str, list[str]] = {}
    for m in re.finditer(r"(?m)^\s*(?:local\s+)?([A-Za-z_]\w*)=\((.*?)\)", text, re.S):
        try:
            arrays[m.group(1)] = shlex.split(m.group(2), comments=True)
        except ValueError:
            pass

    def expand(words, depth=0):
        for w in words:
            m = re.fullmatch(r"\$\{(\w+)\[@\]\}", w)
            if m and depth < 5:
                yield from expand(arrays.get(m.group(1), []), depth + 1)
            else:
                yield w

    found = []
    for line in logical_lines(text):
        if "psxrecomp_cli.py" not in line:
            continue
        try:
            lex = shlex.shlex(line, posix=True, punctuation_chars=True)  # "( ... )" subshells: ")" is its own word
            lex.whitespace_split, lex.commenters = True, "#"
            words = list(expand(list(lex)))
        except ValueError:
            continue
        if "rebuild" in words:
            found.append(rebuild_from_words(words))
    if len(found) != 1:
        raise SystemExit(f"{where}: expected one rebuild call, found {len(found)}")
    return found[0]


def cmd_rebuild_args(text: str, where: str) -> Rebuild:
    calls = [l for l in logical_lines(text) if "psxrecomp_cli.py rebuild" in l and not l.lstrip().lower().startswith("rem")]
    if len(calls) != 1:
        raise SystemExit(f"{where}: expected one rebuild line, found {len(calls)}")
    return rebuild_from_words(re.findall(r'"[^"]*"|\S+', calls[0]))


def wizard_args(text: str, where: str) -> dict[str, Rebuild]:
    """codegen_setup.c: rebuild_cmake_options_file, then kRebuildCmakeExtra (`#ifdef _WIN32` parts: Windows only)."""
    m = re.search(r'\.rebuild_cmake_options_file\s*=\s*"([^"]+)"', text)
    files = [m.group(1)] if m else []
    out = {"windows": [], "posix": []}
    m = re.search(r"kRebuildCmakeExtra\[\]\s*=\s*\{(.*?)\};", text, re.S)
    stack: list[set[str]] = []
    body = re.sub(r"/\*.*?\*/|//[^\n]*", "", m.group(1), flags=re.S) if m else ""
    for line in body.splitlines():
        s = line.strip()
        if re.match(r"#\s*(ifdef\s+_WIN32|if\s+defined\(_WIN32\))", s):
            stack.append({"windows"})
        elif re.match(r"#\s*ifndef\s+_WIN32", s):
            stack.append({"posix"})
        elif re.match(r"#\s*else", s) and stack:
            stack[-1] = {"windows", "posix"} - stack[-1]
        elif re.match(r"#\s*endif", s) and stack:
            stack.pop()
        elif re.match(r"#\s*if", s):
            raise SystemExit(f"{where}: unsupported #if in kRebuildCmakeExtra: {s}")
        else:
            active = set.intersection({"windows", "posix"}, *stack) if stack else {"windows", "posix"}
            for tok in re.finditer(r'"([^"]*)"|\b([A-Z][A-Z0-9_]*)\b', s):
                if tok.group(2) and tok.group(2) != "NULL":
                    raise SystemExit(f"{where}: kRebuildCmakeExtra uses {tok.group(2)}, which this check cannot read")
                for plat in active:
                    if tok.group(1) is not None:
                        out[plat].append(tok.group(1))
    return {plat: Rebuild(files, None, extra) for plat, extra in out.items()}


def ci_run_block(text: str) -> str | None:
    lines = text.splitlines()
    for i, ln in enumerate(lines):
        if ln.strip() == f"- name: {CI_STEP}":
            break
    else:
        return None
    j = i + 1
    while j < len(lines) and lines[j].strip() != "run: |":
        j += 1
    ind = len(lines[j]) - len(lines[j].lstrip()) + 2
    body = []
    for ln in lines[j + 1:]:
        if ln.strip() and len(ln) - len(ln.lstrip()) < ind:
            break
        body.append(ln[ind:])
    return "\n".join(body)


def extract(repo: Path) -> dict[tuple[str, str], list[str]]:
    """(path, platform) -> the options its `rebuild` configures with, in order."""
    calls: dict[tuple[str, str], tuple[Rebuild, str]] = {}
    rd = lambda rel: (repo / rel).read_text(encoding="utf-8", errors="replace") if (repo / rel).is_file() else None
    if (t := rd("codegen_setup.c")) is not None and "PsxrecompCodegenHostConfig" in t:
        w = wizard_args(t, "codegen_setup.c")
        for p in PLATFORMS:
            calls[("wizard", p)] = (w["windows" if p == "windows" else "posix"], "codegen_setup.c")
    calls[("cmd", "windows")] = (cmd_rebuild_args(rd("packaging/kit/Build_From_Disc.cmd"), "Build_From_Disc.cmd"),
                                 "Build_From_Disc.cmd")
    sh = bash_rebuild_args(rd("packaging/kit/build_from_disc.sh"), "build_from_disc.sh")
    calls[("sh", "linux")] = calls[("sh", "macos")] = (sh, "build_from_disc.sh")
    if (t := rd("scripts/build_kit_cache.sh")) is not None:
        calls[("cache", "windows")] = (bash_rebuild_args(t, "build_kit_cache.sh"), "build_kit_cache.sh")
    if (t := rd(".github/workflows/release.yml")) is not None and (b := ci_run_block(t)) is not None:
        ci = bash_rebuild_args(b, "release.yml")
        for p in PLATFORMS:
            calls[("ci", p)] = (ci, "release.yml")
    if (t := rd("scripts/test_build.sh")) is not None:
        calls[("test", "windows")] = (bash_rebuild_args(t, "test_build.sh"), "test_build.sh")
    return {(path, plat): call.args(repo, plat, where) for (path, plat), (call, where) in calls.items()}


# ------------------------------------------------------------------------------------------------------ check
def allowed(game, path, plat, key, value):
    for g, p, pl, k, v, why in ALLOWED:
        if (fnmatch.fnmatchcase(game, g) and fnmatch.fnmatchcase(path, p) and fnmatch.fnmatchcase(plat, pl)
                and k == key and fnmatch.fnmatchcase(value, v)):
            return why
    return None


def check_repo(repo: Path, table: bool) -> int:
    game = tomllib.loads((repo / "game.toml").read_text(encoding="utf-8"))["game"]["name"]
    d = Defaults(repo)
    paths = extract(repo)
    single = (repo / OPTIONS_FILE).is_file()
    print(f"== {game} ({repo})  defaults: {d.source}" + (f"  single source: {OPTIONS_FILE}" if single else ""))
    eff, explicit = {}, {}
    for (path, plat), args in paths.items():
        v = d.base(ci=(path == "ci"))
        if not v.get("PSX_GAME_VERSION"):  # empty cache default: the VERSION_FILE the port's CMakeLists.txt passes
            v["PSX_GAME_VERSION"] = "<VERSION_FILE>"
        seen = set()
        for a in args:
            kv = parse_define(a)
            if kv is None:
                print(f"   ! {path}/{plat}: not a -D option: {a}")
                continue
            v[kv[0]] = kv[1]
            seen.add(kv[0])
        eff[(path, plat)], explicit[(path, plat)] = v, seen
    keys = sorted(set().union(*explicit.values()))
    fails = 0
    diffs: dict[tuple, list[str]] = {}  # (path, option, value, reference, its value, reason) -> platforms
    # Every path against its platform's player script, and the Linux/macOS player script against the Windows one.
    pairs = [(pp, REFERENCE if pp[1] == "windows" else ("sh", pp[1])) for pp in eff]
    pairs = [(pp, r) for pp, r in pairs if pp != r] + [(("sh", p), REFERENCE) for p in PLATFORMS if ("sh", p) in eff]
    for (path, plat), r in pairs:
        v, ref = eff[(path, plat)], eff[r]
        for k in keys:
            if v.get(k, "<unset>") == ref.get(k, "<unset>"):
                continue
            why = allowed(game, path, plat, k, v.get(k, "<unset>"))
            fails += why is None
            diffs.setdefault((path, k, v.get(k, "<unset>"), r[0], ref.get(k, "<unset>"), why), []).append(plat)
    for (path, k, val, rname, rval, why), plats in diffs.items():
        print(f"   {'allowed' if why else 'DRIFT':7} {path}/{','.join(plats)}: {k}={val} ({rname}: {rval})"
              + (f": {why}" if why else ""))
    # Notes on the player flavor (what cmd or sh pass): flags that restate a default, flags only some paths pass.
    names = sorted({p for p, _ in paths})
    by_path = {p: set().union(*(s for (pp, _), s in explicit.items() if pp == p)) for p in names}
    for k in sorted(explicit[REFERENCE] | by_path["sh"]):
        if k == "PSX_GAME_VERSION":
            continue
        dflt = d.values.get(k)
        setters = [p for p in names if k in by_path[p]]
        if dflt is not None and all(eff[pp][k] == dflt for pp, s in explicit.items() if k in s):
            print(f"   note    {k}={dflt} restates the default (passed by {', '.join(setters)})")
        elif dflt is not None and len({eff[pp][k] for pp, s in explicit.items() if k in s}) == 1:
            print(f"   note    {k}: default {dflt}, every path that passes it passes {eff[REFERENCE][k]}"
                  f" ({', '.join(setters)})")
        if missing := [p for p in names if k not in by_path[p]]:
            print(f"   note    {k} not passed by {', '.join(missing)} (same effective value unless listed above)")
    for n in d.notes:
        print(f"   note    {n}")
    if table:
        cols = list(eff)
        print("   | option | " + " | ".join(f"{p}/{pl}" for p, pl in cols) + " |")
        print("   |---|" + "---|" * len(cols))
        for k in keys:
            print(f"   | {k} | " + " | ".join(
                (eff[c].get(k, "-") + ("" if k in explicit[c] else "*")) for c in cols) + " |")
        print("   (* = not passed by that path: default or what rebuild passes)")
    print(f"   {'FAIL' if fails else 'ok'}: {fails} unclassified difference(s), {len(paths)} path/platform pairs")
    return fails


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("repos", nargs="*", type=Path, default=[Path(__file__).resolve().parent.parent])
    ap.add_argument("--table", action="store_true", help="print the effective values as a Markdown table")
    a = ap.parse_args()
    fails = sum(check_repo(r.resolve(), a.table) for r in a.repos)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
