"""Inputs, isolated runtime installations, and clean baseline builds for eq_gate."""

import errno
import hashlib
import json
import os
import re
import shutil
import subprocess
import tomllib
from dataclasses import dataclass
from pathlib import Path

from smoke_boot import ROOT

ANALYSIS = ROOT / "analysis"
EXE_NAME = "SyphonFilter3_Recompiled" + (".exe" if os.name == "nt" else "")
BUILD_DIR = "build-win-pgxp" if os.name == "nt" else "build-release"
BIOS = ROOT / "bios" / "SCPH1001.BIN"


def git(cwd, *args):
    return subprocess.check_output(["git", "-C", str(cwd), *args], text=True).strip()


def primary_checkout():
    return Path(git(ROOT, "rev-parse", "--path-format=absolute", "--git-common-dir")).parent


def private_fixture(name):
    # Resolve before testing containment, including junctions/symlinks.
    for analysis in (ANALYSIS, primary_checkout() / "analysis"):
        fixture = (analysis / name).resolve()
        if not fixture.is_relative_to(analysis.resolve()):
            raise ValueError(f"fixture must be a folder inside analysis/: {name}")
        if fixture.is_dir():
            return fixture
    raise ValueError(f"fixture not found under analysis/: {name}")


@dataclass(frozen=True)
class Scenario:
    path: Path
    frames: int
    steps: tuple
    fixture: Path | None
    slot: int | None
    card_from: str | None
    card_write: bool
    card_file: str | None
    card_read_from: int | None
    checkpoints: tuple

    @classmethod
    def read(cls, path):
        source = path.read_text(encoding="utf-8")
        metadata = dict(re.findall(r"^#\s*([\w-]+):\s*([^\n]+)", source, re.M))
        frames = int(metadata.get("rel-frames", "0"))
        if not 0 < frames <= 20000:
            raise ValueError(f"{path}: expected '# rel-frames: N' with 1..20000 frames")
        fixture = private_fixture(metadata["card-fixture"].strip()) if "card-fixture" in metadata else None
        slot = int(metadata["state-slot"]) if "state-slot" in metadata else None
        if slot is not None and not 0 <= slot < 12:
            raise ValueError(f"{path}: invalid state slot {slot}")
        card_from = metadata.get("card-from", "").strip() or None
        if card_from and (fixture or not re.fullmatch(r"[a-zA-Z0-9_-]+", card_from)):
            raise ValueError(f"{path}: card-from needs a scenario name and cannot use card-fixture")
        if slot is not None and not fixture:
            raise ValueError(f"{path}: state-slot requires card-fixture")

        steps = []
        end = 0
        for line_num, line in enumerate(source.splitlines(), 1):
            fields = line.partition("#")[0].split()
            if not fields:
                continue
            if len(fields) not in (2, 3, 7):
                raise ValueError(f"{path}:{line_num}: expected frame, buttons, optional hold and four axes")
            start, buttons = int(fields[0], 0), int(fields[1], 16)
            hold = int(fields[2], 0) if len(fields) >= 3 else 2
            axes = tuple(int(axis, 16 if axis.lower().startswith("0x") else 10) for axis in fields[3:])
            if (start < end or not 0 < hold or start + hold > frames + 1 or
                    not 0 <= buttons <= 0xFFFF or any(not 0 <= axis <= 255 for axis in axes)):
                raise ValueError(f"{path}:{line_num}: invalid or overlapping step")
            if axes and slot is not None:
                raise ValueError(f"{path}:{line_num}: restored input routes support buttons only")
            steps.append((start, buttons, hold, axes))
            end = start + hold
        if not steps:
            raise ValueError(f"{path}: schedule is empty")
        checkpoints = []
        for line_num, line in enumerate(source.splitlines(), 1):
            checkpoint = re.match(r"^\s*#\s*expect:\s*(.*)", line)
            if not checkpoint:
                continue
            fields = checkpoint.group(1).partition("#")[0].split()
            if len(fields) != 3 or not re.fullmatch(r"[0-9]+", fields[0]):
                raise ValueError(f"{path}:{line_num}: expected checkpoint frame, signal and value")
            rel, signal, expected = fields
            if int(rel) > frames:
                raise ValueError(f"{path}:{line_num}: checkpoint lies past the end")
            checkpoints.append((int(rel), signal, int(expected, 0)))
        card_file = metadata.get("card-file", "").strip() or None
        card_write = metadata.get("card-write", "").strip() == "required"
        if card_file and not re.fullmatch(r"[a-zA-Z0-9_-]{1,20}", card_file):
            raise ValueError(f"{path}: invalid memory-card filename")
        read_from = int(metadata["card-read-from"]) if "card-read-from" in metadata else None
        if read_from is not None and (not card_file or card_write or not 0 <= read_from < frames
                                      or any(rel < read_from for rel, _, _ in checkpoints)):
            raise ValueError(f"{path}: card-read-from needs a card read before all checkpoints")
        return cls(path, frames, tuple(steps), fixture, slot, card_from, card_write,
                   card_file, read_from, tuple(sorted(checkpoints)))

    @property
    def analog_frames(self):
        return sum(hold for _, _, hold, axes in self.steps if axes)


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def card_images(path):
    return {f.name: digest(f) for f in sorted(path.glob("card*.mcd")) if f.is_file()}


def copy_cards(source, destination):
    if source:
        for name in card_images(source):
            shutil.copyfile(source / name, destination / name)


def card_file_info(cards, name):
    """PS1 directory entries sit in sectors 1..15 and describe 8-KiB blocks."""
    for slot, path in enumerate((cards / "card1.mcd", cards / "card2.mcd")):
        if not path.is_file():
            continue
        with path.open("rb") as stream:
            data = stream.read(128 * 1024)
        if len(data) < 128 * 1024:
            continue
        for block in range(1, 16):
            entry = data[128 * block:128 * (block + 1)]
            if entry[:1] == b"\x51" and entry[10:30].rstrip(b"\0") == name.encode("ascii"):
                size = int.from_bytes(entry[4:8], "little")
                payload = bytearray()
                index = block
                visited = set()
                while len(payload) < size and 1 <= index <= 15 and index not in visited:
                    visited.add(index)
                    payload.extend(data[index * 8192:(index + 1) * 8192])
                    follow = data[128 * index + 8:128 * index + 10]
                    index = int.from_bytes(follow, "little") + 1
                if 0 < size <= len(payload):
                    return {"slot": slot, "block": block,
                            "sha256": hashlib.sha256(payload[:size]).hexdigest()}
    return None


def state_path(cards, slot):
    return cards / "scph1001" / f"state_800FB368_slot{slot:02d}.pst"


def stage_state(source, cards, slot):
    if source:
        target = state_path(cards, slot)
        target.parent.mkdir(exist_ok=True)
        shutil.copyfile(source, target)


def profile_env(profile):
    shipped = profile == "shipped"
    enabled = str(int(shipped))
    return {
        "PSX_GEOMETRY_CORRECTION": enabled, "PSX_PERSPECTIVE_TEXTURING": enabled,
        "PSX_PGXP_DEPTH": "0", "PSX_PGXP_WELD": enabled,
        "PSX_TEXTURE_FILTER": "2" if shipped else "0",
        "PSX_DITHERING": "2" if shipped else "1",
        "PSX_POST_SHADER": "", "PSX_FMV_FILTER": "enhanced" if shipped else "nearest",
        "PSX_INTERNAL_RESOLUTION": "1x", "PSX_SUPERSAMPLE": "1",
        "PSX_AA_MODE": "off", "PSX_DYNRES": "0", "PSX_LOW_LATENCY_INPUT": "1",
        "PSX_VSYNC": "0", "PSX_RENDER_THREAD": "0", "PSX_PRESENT_THREAD": "0",
        "SF3_60FPS": enabled, "SF3_WIDESCREEN": "16:9" if shipped else "4:3",
        "SF3_CAMERA_COLLISION": enabled, "SF3_RIGHT_STICK_CAMERA": "0",
        "SF3_STEADY_CAMERA": "0", "SF3_DRAW_DISTANCE": "1.0", "SF3_FULL_MODELS": enabled,
        "SF3_NEAR_CLIP": enabled, "PSX_REPLAY_RECORD_BOOT": "0",
        "PSX_BIOS_HLE": "0", "PSX_BIOS_HLE_KEEP_INTRO": "1", "PSX_DEBUG_FMV_QUIET": "0",
    }


def stage_runtime(exe, profile, side):
    """Keep the original install read-only and preserve a private warm cache."""
    config = exe.parent / "game.toml"
    if not config.is_file():
        raise ValueError(f"{exe}: expected the build's staged game.toml next to the executable")
    key = hashlib.sha256(f"{exe}:{digest(exe)}:{digest(config)}".encode()).hexdigest()[:12]
    target = ANALYSIS / "eq" / f"rt-{key}-{profile}-{side}"
    target.mkdir(parents=True, exist_ok=True)
    staged = target / exe.name
    ready = target / ".staged"
    if not ready.exists():
        shutil.copy2(exe, staged)
        for folder in ("assets", "bios", "overlay_toolchain", "shaders", "cache"):
            source = exe.parent / folder
            if source.is_dir():
                shutil.copytree(source, target / folder, dirs_exist_ok=True,
                                ignore=shutil.ignore_patterns("tmp", "__pycache__", "*.lock", "*.lock.*",
                                                             "*.pair-lock", "*.invocation", "*.tmp"))
        for dll in exe.parent.glob("*.dll"):
            shutil.copy2(dll, target / dll.name)
        ready.touch()
    shutil.copyfile(config, target / "game.toml")
    # A profile always starts with the same settings, controller mode, and no
    # persisted native game options. Runtime-specific patches stay in game.toml.
    (target / "settings.toml").write_text(
        '[video]\ninternal_resolution = "1x"\n[runtime]\nfast_boot = false\n'
        '[controller]\np1_mode = "analog"\n', encoding="utf-8")
    (target / "game_options.toml").write_text("", encoding="utf-8")

    mods = target / "mods"
    bundled = mods / "bundled"
    # Take the gate revision's feature defaults for both builds, including when
    # a player's source install has installed third-party mods.
    for source in (ROOT / "psxrecomp" / "mods" / "builtin" / "packages",
                   ROOT / "mods" / "preloaded" / "packages"):
        shutil.copytree(source, bundled, dirs_exist_ok=True)
    lines = ["format_version = 2"]
    for manifest in sorted(bundled.glob("*/*/manifest.toml")):
        data = tomllib.loads(manifest.read_text(encoding="utf-8"))
        package = data["id"]
        for feature in data.get("feature", []):
            identifier = feature["id"]
            on = feature.get("default_enabled", False)
            if profile == "faithful" and package.startswith("sf3.enhancement."):
                on = False
            if identifier == "playable-replays":
                on = False
            lines += ["", "[[feature]]", f"package_id = {json.dumps(package)}",
                      f"id = {json.dumps(identifier)}", f"enabled = {str(on).lower()}"]
    (mods / "state.toml").write_text("\n".join(lines) + "\n", encoding="utf-8")
    return staged


def clean_baseline(ref):
    source = primary_checkout()
    rev = git(source, "rev-parse", "--verify", "--end-of-options", ref + "^{commit}")
    existing = source / "build-testbuild-tree"
    exe = existing / BUILD_DIR / EXE_NAME
    if (existing / ".git").exists() and exe.is_file() and git(existing, "rev-parse", "HEAD") == rev:
        if not git(existing, "status", "--porcelain", "--untracked-files=no"):
            return rev, exe

    tree = source / f"build-eq-base-{rev[:12]}-tree"
    if not tree.exists():
        git(source, "worktree", "add", "--detach", str(tree), rev)
    if (git(tree, "rev-parse", "HEAD") != rev or
            git(tree, "status", "--porcelain", "--untracked-files=no", "--ignore-submodules=dirty")):
        raise ValueError(f"baseline worktree must have clean tracked files at {rev}: {tree}")
    sync_submodules(tree, ROOT, source)
    for directory in ("disc", "bios"):
        (tree / directory).mkdir(exist_ok=True)
        for file in (source / directory).iterdir():
            target = tree / directory / file.name
            if file.is_file() and not target.exists():
                try:
                    os.link(file.resolve(), target)
                except OSError as err:
                    if err.errno != errno.EXDEV:
                        raise
                    shutil.copyfile(file, target)
    output = tree / BUILD_DIR / EXE_NAME
    stamp = output.parent / ".eq-base-revision"
    if output.is_file() and stamp.is_file() and stamp.read_text().strip() == rev:
        return rev, output
    configured_bash = os.getenv("SF3_EQ_BASH")
    git_bash = Path(os.environ.get("ProgramFiles", "C:/Program Files")) / "Git" / "bin" / "bash.exe"
    bash = configured_bash or (str(git_bash) if os.name == "nt" and git_bash.is_file() else "bash")
    helper = ROOT / "scripts" / "eq_gate_build.sh"
    env = os.environ.copy()
    archives = existing / ".cache" / "overlay-toolchain"
    if archives.is_dir():
        target = tree / ".cache" / "overlay-toolchain"
        target.mkdir(parents=True, exist_ok=True)
        for archive in archives.iterdir():
            if archive.is_file() and archive.name.endswith((".zip", ".tar.gz")):
                if not (target / archive.name).exists():
                    shutil.copyfile(archive, target / archive.name)
    cached_webp = existing / BUILD_DIR / "_deps" / "psx_libwebp-src"
    dependency = "psxrecomp/runtime/texture_image_dependency.cmake"
    if (cached_webp.is_dir() and (tree / dependency).is_file()
            and (tree / dependency).read_bytes() == (existing / dependency).read_bytes()):
        env["SF3_EQ_WEBP_SOURCE"] = cached_webp.as_posix()
    with (tree / "eq-base-build.log").open("w") as log:
        result = subprocess.run([bash, helper.as_posix(), BUILD_DIR], cwd=tree,
                                env=env, stdout=log, stderr=subprocess.STDOUT)
    overlay_tool = output.parent / "overlay_toolchain" / "compile_overlays.py"
    if result.returncode or not output.is_file() or (os.name == "nt" and not overlay_tool.is_file()):
        raise ValueError(f"BASE build failed (exit {result.returncode}): {tree / 'eq-base-build.log'}")
    stamp.write_text(rev + "\n", encoding="ascii")
    return rev, output


def sync_submodules(tree, *sources):
    if not (tree / ".gitmodules").is_file():
        return
    for line in git(tree, "config", "-f", ".gitmodules", "--get-regexp", r"^submodule\..*\.path$").splitlines():
        key, path = line.split(maxsplit=1)
        url = git(tree, "config", "-f", ".gitmodules", key.removesuffix(".path") + ".url")
        candidates = [source / path for source in dict.fromkeys(sources)]
        pin = git(tree, "rev-parse", f"HEAD:{path}")
        args = []
        for local in candidates:
            if not (local / ".git").exists():
                continue
            found = subprocess.run(["git", "-C", str(local), "cat-file", "-e", pin + "^{commit}"],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0
            if found:
                args = ["-c", "protocol.file.allow=always", "-c", f"url.{local.as_posix()}.insteadOf={url}"]
                break
        git(tree, *args, "submodule", "update", "--init", "--", path)
        sync_submodules(tree / path, *candidates)
