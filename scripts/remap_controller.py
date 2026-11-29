"""Swap two PS1 button bindings in PSXRecomp's existing input.ini."""
import argparse
import os
from pathlib import Path
import re
import stat
import tempfile

BUTTONS = (
    "up", "down", "left", "right", "cross", "circle", "square", "triangle",
    "l1", "r1", "l2", "r2", "l3", "r3", "start", "select",
)
BINDING = re.compile(r"^([ \t]*([a-z0-9]+)[ \t]*=[ \t]*)([^;#\r\n]*)([^\r\n]*)(\r?\n)?$", re.I)


def swap_bindings(path, section, buttons):
    with path.open(encoding="utf-8", newline="") as source:
        lines = source.readlines()
    current = ""
    matches = {}
    for index, line in enumerate(lines):
        header = line.split(";", 1)[0].split("#", 1)[0].strip()
        if header.startswith("[") and header.endswith("]"):
            current = header[1:-1].strip().lower()
            continue
        match = BINDING.fullmatch(line)
        if current != section or not match:
            continue
        key = match[2].lower()
        if key not in buttons:
            continue
        if key in matches:
            raise ValueError(f"Duplicate binding for {key} in [{section}].")
        matches[key] = (index, match)

    for key in buttons:
        if key not in matches:
            raise ValueError(f"Missing binding for {key} in [{section}].")
    for key, replacement in (buttons, buttons[::-1]):
        index, match = matches[key]
        value = matches[replacement][1][3].strip()
        spacing = match[3][len(match[3].rstrip()):]
        lines[index] = match[1] + value + spacing + match[4] + (match[5] or "")

    with tempfile.NamedTemporaryFile(
        mode="w", encoding="utf-8", newline="", dir=path.parent, delete=False
    ) as output:
        temporary = Path(output.name)
        try:
            output.writelines(lines)
            output.close()
            temporary.chmod(stat.S_IMODE(path.stat().st_mode))
            os.replace(temporary, path)
        finally:
            temporary.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("first", choices=BUTTONS)
    parser.add_argument("second", choices=BUTTONS)
    default = Path(__file__).resolve().parents[1] / "build-release/input.ini"
    parser.add_argument("--config", type=Path, default=default)
    parser.add_argument("--guid", help="edit an existing per-device mapping")
    args = parser.parse_args()
    if args.first == args.second:
        parser.error("choose two different buttons")
    section = f"mapping.{args.guid.lower()}" if args.guid else "mapping"
    try:
        swap_bindings(args.config.resolve(strict=True), section, (args.first, args.second))
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")
    print(f"Swapped {args.first} and {args.second} in [{section}]. Restart the game to apply.")


if __name__ == "__main__":
    main()
