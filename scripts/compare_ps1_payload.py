"""Compare two PS1 file manifests created by the ps1-recomp skill's scripts/extract_disc.py."""
import argparse
import csv
from pathlib import Path


def read_manifest(path):
    with path.open(encoding="utf-8", newline="") as source:
        rows = csv.DictReader(source, delimiter="\t")
        required = {"path", "size", "form", "sha1"}
        if not required.issubset(rows.fieldnames or ()):
            raise ValueError(f"Unexpected manifest columns in {path}")
        entries = {}
        for row in rows:
            name = row["path"]
            if name in entries:
                raise ValueError(f"Duplicate path {name} in {path}")
            entries[name] = (row["size"], row["form"], row["sha1"].lower())
        if not entries:
            raise ValueError(f"Empty manifest: {path}")
        return entries


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("retail", type=Path)
    parser.add_argument("candidate", type=Path)
    args = parser.parse_args()
    try:
        retail, candidate = map(read_manifest, (args.retail, args.candidate))
    except (OSError, ValueError) as error:
        parser.exit(2, f"{error}\n")
    added = candidate.keys() - retail.keys()
    removed = retail.keys() - candidate.keys()
    common = retail.keys() & candidate.keys()
    changed = {name for name in common if retail[name] != candidate[name]}
    for label, paths in (("added", added), ("removed", removed), ("changed", changed)):
        for name in sorted(paths):
            print(f"{label}\t{name}")
    print(f"Identical: {len(common - changed)}; changed: {len(changed)}; "
          f"added: {len(added)}; removed: {len(removed)}")
    return int(bool(added or removed or changed))


if __name__ == "__main__":
    raise SystemExit(main())
