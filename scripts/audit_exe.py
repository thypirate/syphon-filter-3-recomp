"""Check that a build holds no bytes copied from the game disc or a retail BIOS.

Usage: python -I scripts/audit_exe.py <exe> --disc <image.bin> [--against FILE ...] [--min-run 32] [--show 20]

Every run of --min-run (default 32) bytes of the exe is compared with every run of the same length on the disc
(the 2048-byte user data of its Mode 2 Form 1 sectors: the boot EXE, overlays, archives; Form 2 sectors are XA
audio and movies) and in each --against file (a retail BIOS, say). The release exe is compiled from C translated
from the game's code, so it should hold machine code of its own and none of the disc's bytes. A shared run means
game code or data was embedded in it (a raw image, a table copied verbatim).

Runs any binary may share by chance are ignored: those with fewer than 12 distinct byte values (zero fill,
sparse tables) and those whose bytes follow a repeating step with a period of 8 or less, give or take 6 breaks
(padding, counting tables like 00 01 00 02 00 03, digit strings). Together they set aside about 7% of the boot
EXE's 32-byte code runs, so any copied block of code longer than a few dozen bytes is still caught. Exit status 0: clean; 1: shared
runs found, listed with exe offsets and disc files; 2: bad input. Needs numpy 2 (build-win-tools/venv has it).
The disc is untrusted data: run with -I.
"""

import argparse
import struct
import sys
from pathlib import Path

try:
    import numpy as np
except ImportError:
    sys.exit("audit_exe.py needs numpy (pip install numpy, or use build-win-tools/venv/Scripts/python.exe)")

RAW, USER_OFF, USER = 2352, 24, 2048
CHUNK = 4 << 20
MIN_DISTINCT = 12
MAX_PERIOD = 8
MAX_BREAKS = 6  # a step pattern may break this often in a window (00 00 30 31 .. 39 61 62: digit tables)
BITMAP_BITS = 30  # prefilter: 2^30 bits (128 MiB) set from the exe's hashes
U = np.uint64
K = [U(c) for c in (0x9E3779B97F4A7C15, 0xC2B2AE3D27D4EB4F, 0x165667B19E3779F9, 0x27D4EB2F165667C5,
                    0xFF51AFD7ED558CCD)]


def window_hashes(b, n, w):
    """64-bit hash (never 0) of b[i:i+w] for i in range(n). len(b) >= n + w - 1."""
    # Every unaligned little-endian 64-bit word of b, as a strided view (no copy).
    words = np.ndarray((n + w - 8,), "<u8", buffer=np.ascontiguousarray(b), strides=(1,))
    h = np.zeros(n, U)
    with np.errstate(over="ignore"):
        offs = list(range(0, w - 7, 8)) + ([w - 8] if (w - 8) % 8 else [])
        for j, off in enumerate(offs):
            h ^= words[off:off + n] * K[j % 4]
            h = (h << U(13)) | (h >> U(51))
        h ^= h >> U(31)
        h *= K[4]
        h ^= h >> U(29)
    h[h == 0] = 1
    return h


def trivial(b, n, w):
    """True for windows any binary may hold: few distinct bytes, or a step pattern of period <= MAX_PERIOD."""
    out = np.zeros(n, bool)
    s = b[:n + w - 1].astype(np.int16)
    for p in range(1, MAX_PERIOD + 1):
        # Second difference over lag p is 0 mod 256 for every lane of a counter or a repeat; allow a few breaks.
        bent = ((s[2 * p:] - 2 * s[p:-p] + s[:-2 * p]) & 0xFF) != 0
        cs = np.concatenate(([0], np.cumsum(bent, dtype=np.int32)))
        span = w - 2 * p
        out |= (cs[span:span + n] - cs[:n]) <= MAX_BREAKS
    # Distinct byte values: OR one-hot 256-bit sets over the window by doubling, then count bits.
    lanes = []
    for q in range(4):
        v = np.where((b[:n + w - 1] >> 6) == q, U(1) << (b[:n + w - 1] & 63).astype(U), U(0))
        span = 1
        while span < w:
            step = min(span, w - span)
            v = v[:len(v) - step] | v[step:]
            span += step
        lanes.append(np.bitwise_count(v[:n]).astype(np.int16))
    out |= sum(lanes) < MIN_DISTINCT
    return out


def chunks(data, w, filtered):
    for start in range(0, max(len(data) - w + 1, 0), CHUNK):
        n = min(CHUNK, len(data) - w + 1 - start)
        b = data[start:start + n + w - 1]
        h = window_hashes(b, n, w)
        if filtered:
            h[trivial(b, n, w)] = 0
        yield start, h


def iso_files(sectors):
    """(lba, size, path) of every file in the ISO9660 tree, read from the raw sectors."""
    def user(lba, count):
        return b"".join(sectors[i, USER_OFF:USER_OFF + USER].tobytes() for i in range(lba, lba + count))

    def walk(lba, size, prefix):
        data = user(lba, (size + USER - 1) // USER)
        pos = 0
        while pos < size:
            rec_len = data[pos]
            if rec_len == 0:
                pos = (pos // USER + 1) * USER
                continue
            rec = data[pos:pos + rec_len]
            ext_lba, ext_size = struct.unpack_from("<I", rec, 2)[0], struct.unpack_from("<I", rec, 10)[0]
            name = rec[33:33 + rec[32]]
            pos += rec_len
            if name in (b"\x00", b"\x01"):
                continue
            path = prefix + name.decode("ascii", "replace").split(";")[0]
            if rec[25] & 0x02:
                yield from walk(ext_lba, ext_size, path + "/")
            else:
                yield ext_lba, ext_size, path

    try:
        pvd = user(16, 1)
        if pvd[1:6] != b"CD001":
            return []
        root = pvd[156:190]
        return sorted(walk(struct.unpack_from("<I", root, 2)[0], struct.unpack_from("<I", root, 10)[0], ""))
    except (IndexError, UnicodeError, struct.error):
        return []


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("exe", type=Path)
    ap.add_argument("--disc", type=Path, required=True, help="raw MODE2/2352 image (.bin)")
    ap.add_argument("--against", type=Path, action="append", default=[], help="another file to compare (raw bytes)")
    ap.add_argument("--min-run", type=int, default=32)
    ap.add_argument("--show", type=int, default=20, help="shared runs to list")
    a = ap.parse_args()
    w = a.min_run
    if w < 2 * MAX_PERIOD + 8:
        sys.exit(f"--min-run must be at least {2 * MAX_PERIOD + 8}")
    for f in [a.exe, a.disc, *a.against]:
        if not f.is_file():
            print(f"no such file: {f}", file=sys.stderr)
            return 2

    raw = np.fromfile(a.disc, np.uint8)
    if len(raw) % RAW or len(raw) == 0:
        print(f"{a.disc} is not a raw 2352-byte-sector image", file=sys.stderr)
        return 2
    sectors = raw.reshape(-1, RAW)
    form1 = np.flatnonzero((sectors[:, 15] == 2) & ((sectors[:, 18] & 0x20) == 0))
    files = iso_files(sectors)
    sources = [(f"disc ({len(form1)} Form 1 sectors)",
                np.ascontiguousarray(sectors[form1, USER_OFF:USER_OFF + USER]).reshape(-1))]
    del raw, sectors
    sources += [(str(f), np.fromfile(f, np.uint8)) for f in a.against]

    def where(src, off):
        if src != 0:
            return f"{sources[src][0]} +0x{off:x}"
        lba = int(form1[off // USER])
        for flba, size, path in files:
            if flba <= lba < flba + max(1, (size + USER - 1) // USER):
                return f"disc {path} +0x{(lba - flba) * USER + off % USER:x}"
        return f"disc LBA {lba} +0x{off % USER:x}"

    exe = np.fromfile(a.exe, np.uint8)
    index = np.concatenate([h[h != 0] for _, h in chunks(exe, w, True)])
    index.sort()
    if not len(index):
        index = np.array([0], U)  # nothing to look for; hash 0 never occurs
    # Bitmap of the hashes' top bits: most disc windows are rejected by one lookup before the binary search.
    bitmap = np.zeros(1 << (BITMAP_BITS - 3), np.uint8)
    top = index >> U(64 - BITMAP_BITS)
    byte = (top >> U(3)).astype(np.int64)
    starts = np.flatnonzero(np.concatenate(([True], byte[1:] != byte[:-1])))
    bitmap[byte[starts]] = np.bitwise_or.reduceat((U(1) << (top & U(7))).astype(np.uint8), starts)
    del top, byte, starts
    first = {}  # hash -> (source, offset) of its first sighting
    for si, (_, data) in enumerate(sources):
        for start, h in chunks(data, w, False):
            top = h >> U(64 - BITMAP_BITS)
            cand = np.flatnonzero((bitmap[(top >> U(3)).astype(np.int64)] >> (top & U(7)).astype(np.uint8)) & 1)
            hc = h[cand]
            pos = np.minimum(np.searchsorted(index, hc), len(index) - 1)
            for i in cand[index[pos] == hc]:
                first.setdefault(int(h[i]), (si, start + int(i)))
    print(f"{a.exe}: {len(exe)} bytes, {len(index)} non-trivial {w}-byte runs; compared with "
          + ", ".join(f"{name} ({len(d)} bytes)" for name, d in sources))

    # Hash matches are candidates; confirm byte for byte and merge overlapping exe windows into runs.
    shared = []
    if first:
        wanted = np.array(sorted(first), U)
        for start, h in chunks(exe, w, True):
            for i in np.flatnonzero(np.isin(h, wanted)):
                e = start + int(i)
                si, off = first[int(h[i])]
                if np.array_equal(exe[e:e + w], sources[si][1][off:off + w]):
                    shared.append((e, si, off))
    if not shared:
        print("clean: no shared runs")
        return 0
    runs = []
    for e, si, off in shared:
        if runs and e <= runs[-1][0] + runs[-1][1]:
            runs[-1][1] = e + w - runs[-1][0]
        else:
            runs.append([e, w, si, off])
    total = sum(r[1] for r in runs)
    print(f"NOT CLEAN: {len(runs)} run(s), {total} bytes of the exe also appear in the sources", file=sys.stderr)
    for e, length, si, off in sorted(runs, key=lambda r: -r[1])[:a.show]:
        print(f"  exe +0x{e:x}, {length} bytes = {where(si, off)}: {exe[e:e + 16].tobytes().hex(' ')} ...",
              file=sys.stderr)
    if len(runs) > a.show:
        print(f"  ... and {len(runs) - a.show} more", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
