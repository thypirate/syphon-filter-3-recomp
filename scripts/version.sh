#!/usr/bin/env bash
# Print the Semantic Version of a commit, worked out from the commit subjects (feat: / fix: / chore:).
#
#   scripts/version.sh [REV]          X.Y.Z            (default REV = HEAD)
#   scripts/version.sh --full [REV]   X.Y.Z+<short sha>
#
# The base is the newest version tag vX.Y.Z reachable from REV (the first one, v0.1.0, marks where this scheme
# started). Without one it is the VERSION file at REV. Every commit after the base, oldest first along the first
# parent, then bumps the version by its subject, so each commit has its own version:
#   type!: ... or a "BREAKING CHANGE:" line in the body   major (minor while the major is 0, as SemVer allows 0.x)
#   feat: ...                                             minor, patch reset to 0
#   fix: ...                                              patch
#   chore: ... and anything else                          no change (same version, different build)
# Example: v0.1.0, then fix → 0.1.1, feat → 0.2.0, chore → 0.2.0, fix → 0.2.1.
# A "Version-Set: X.Y.Z" line in a commit's body sets that commit's version to X.Y.Z instead, and later commits count
# on from it. A release made on a release branch leaves its tag off main, so a commit on main uses this to make main
# follow that release (docs/RELEASING.md, "release branch").
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
FULL=0
if [[ "${1:-}" == "--full" ]]; then FULL=1; shift; fi
REV="${1:-HEAD}"
git -C "$ROOT" rev-parse --verify --quiet "$REV^{commit}" >/dev/null || { echo "version.sh: no commit $REV" >&2; exit 2; }

BASE_TAG="$(git -C "$ROOT" describe --tags --abbrev=0 --match 'v[0-9]*.[0-9]*.[0-9]*' "$REV" 2>/dev/null || true)"
if [[ -n "$BASE_TAG" ]]; then
    VER="${BASE_TAG#v}"
    RANGE="$BASE_TAG..$REV"
else
    VER="$(git -C "$ROOT" show "$REV:VERSION" | tr -d '[:space:]')"
    RANGE=""
fi
VER="${VER%%[-+]*}"
[[ "$VER" =~ ^([0-9]+)\.([0-9]+)\.([0-9]+)$ ]] || { echo "version.sh: base '$VER' is not X.Y.Z" >&2; exit 2; }
MAJ=${BASH_REMATCH[1]} MIN=${BASH_REMATCH[2]} PAT=${BASH_REMATCH[3]}

if [[ -n "$RANGE" ]]; then
    # One record per commit: subject, then body, NUL-terminated.
    while IFS= read -r -d '' rec; do
        rec="${rec#$'\n'}"   # git ends each record with a newline, so the next one starts with it
        subject="${rec%%$'\n'*}"
        set_line="$(grep -E '^Version-Set: *[0-9]+\.[0-9]+\.[0-9]+ *$' <<<"$rec" | tail -n 1 || true)"
        if [[ -n "$set_line" ]]; then
            [[ "$set_line" =~ ([0-9]+)\.([0-9]+)\.([0-9]+) ]]
            MAJ=${BASH_REMATCH[1]} MIN=${BASH_REMATCH[2]} PAT=${BASH_REMATCH[3]}
        elif [[ "$subject" =~ ^[a-z]+(\([^\)]*\))?!: ]] || grep -qE '^BREAKING[ -]CHANGE:' <<<"$rec"; then
            if (( MAJ == 0 )); then MIN=$((MIN + 1)); else MAJ=$((MAJ + 1)); MIN=0; fi
            PAT=0
        elif [[ "$subject" =~ ^feat(\([^\)]*\))?: ]]; then
            MIN=$((MIN + 1)); PAT=0
        elif [[ "$subject" =~ ^fix(\([^\)]*\))?: ]]; then
            PAT=$((PAT + 1))
        fi
    done < <(git -C "$ROOT" log --reverse --first-parent --no-merges --format='%s%n%b%x00' "$RANGE")
fi

if (( FULL )); then
    echo "$MAJ.$MIN.$PAT+$(git -C "$ROOT" rev-parse --short=7 "$REV")"
else
    echo "$MAJ.$MIN.$PAT"
fi
