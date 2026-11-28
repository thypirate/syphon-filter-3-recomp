"""Extract the ISO9660 filesystem from a raw MODE2/2352 PlayStation disc image.

Usage: python3 -I scripts/extract_disc.py <image.bin> <out_dir>

Form 1 sectors contribute their 2048-byte user data. Files containing any
Form 2 sector (XA audio, STR video) are written as raw 2352-byte sectors with a
`.raw2352` suffix, because their payload is 2324 bytes and interleaved.
Writes <out_dir>/manifest.tsv (path, lba, size, form, sha1) and prints the
PS-X EXE header of the boot executable named in SYSTEM.CNF.
"""

import hashlib
import struct
import sys
from pathlib import Path

RAW = 2352
USER_OFF = 24  # 12 sync + 4 header + 8 subheader
USER = 2048


def read_raw(f, lba, count=1):
    f.seek(lba * RAW)
    return f.read(RAW * count)


def user_data(f, lba, count=1):
    raw = read_raw(f, lba, count)
    return b"".join(raw[i * RAW + USER_OFF : i * RAW + USER_OFF + USER] for i in range(count))


def is_form2(sector):
    return bool(sector[18] & 0x20)  # subheader submode, bit 5


def walk(f, lba, size, prefix=""):
    data = user_data(f, lba, (size + USER - 1) // USER)
    pos = 0
    while pos < size:
        rec_len = data[pos]
        if rec_len == 0:  # records never straddle sectors; skip to the next one
            pos = (pos // USER + 1) * USER
            continue
        rec = data[pos : pos + rec_len]
        ext_lba = struct.unpack_from("<I", rec, 2)[0]
        ext_size = struct.unpack_from("<I", rec, 10)[0]
        flags = rec[25]
        name_len = rec[32]
        name = rec[33 : 33 + name_len]
        pos += rec_len
        if name in (b"\x00", b"\x01"):
            continue
        name = name.decode("ascii").split(";")[0]
        path = prefix + name
        if flags & 0x02:
            yield from walk(f, ext_lba, ext_size, path + "/")
        else:
            yield path, ext_lba, ext_size


def main():
    image, out = Path(sys.argv[1]), Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)
    rows = []
    with image.open("rb") as f:
        pvd = user_data(f, 16)
        assert pvd[1:6] == b"CD001", "no ISO9660 primary volume descriptor at LBA 16"
        root = pvd[156:190]
        root_lba, root_size = struct.unpack_from("<I", root, 2)[0], struct.unpack_from("<I", root, 10)[0]
        for path, lba, size in walk(f, root_lba, root_size):
            n = max(1, (size + USER - 1) // USER)
            raw = read_raw(f, lba, n)
            form2 = any(is_form2(raw[i * RAW : (i + 1) * RAW]) for i in range(n))
            if form2:
                blob, dest = raw, out / (path + ".raw2352")
            else:
                blob = b"".join(raw[i * RAW + USER_OFF : i * RAW + USER_OFF + USER] for i in range(n))[:size]
                dest = out / path
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(blob)
            rows.append((path, lba, size, 2 if form2 else 1, hashlib.sha1(blob).hexdigest()))

    with (out / "manifest.tsv").open("w") as m:
        m.write("path\tlba\tsize\tform\tsha1\n")
        for r in sorted(rows, key=lambda r: r[1]):
            m.write("\t".join(map(str, r)) + "\n")
    print(f"{len(rows)} files -> {out}")

    cnf = (out / "SYSTEM.CNF").read_text(errors="replace")
    print("SYSTEM.CNF:\n" + cnf)
    boot = next(line for line in cnf.splitlines() if line.upper().startswith("BOOT"))
    exe_name = boot.split("cdrom:")[1].lstrip("\\/").split(";")[0].strip().replace("\\", "/")
    exe = (out / exe_name).read_bytes()
    assert exe[:8] == b"PS-X EXE", f"{exe_name} is not a PS-X EXE"
    pc, gp, t_addr, t_size = struct.unpack_from("<4I", exe, 0x10)
    sp_base, sp_off = struct.unpack_from("<2I", exe, 0x30)
    print(f"boot exe: {exe_name} ({len(exe)} bytes)")
    print(f"  pc=0x{pc:08x} gp=0x{gp:08x} text=0x{t_addr:08x} size=0x{t_size:x} sp=0x{sp_base + sp_off:08x}")
    print(f"  region marker: {exe[0x4C:0x80].split(bytes(1))[0].decode(errors='replace')}")


if __name__ == "__main__":
    main()
