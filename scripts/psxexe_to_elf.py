"""Wrap a PS-X EXE (or a headerless overlay) in a minimal ELF32 MIPS little-endian file.

The ELF has one RWX PT_LOAD segment and a matching .text section, so analysis
tools that do not know the PS-X EXE format (Ghidra via REA) load it at the
right address. Code bytes are copied unchanged.

Usage:
  python3 -I scripts/psxexe_to_elf.py <SCUS_xxx.xx> <out.elf>
  python3 -I scripts/psxexe_to_elf.py --raw <file.ovl> --load 0x80xxxxxx [--entry 0x...] <out.elf>
  python3 -I scripts/psxexe_to_elf.py <SCUS_xxx.xx> <out.elf> --overlay INIT.OVL@0x8015E978 ...

--overlay copies an overlay into the EXE image at its load address, producing a snapshot of RAM for
one game phase. The target range must be all zero in the EXE (the reserved overlay arena) and inside
the image; anything else is refused, so a wrong address cannot silently overwrite code.
"""

import argparse
import struct
from pathlib import Path

EM_MIPS = 8
EF_MIPS_ARCH_1 = 0x00000000  # R3000 / MIPS I


def build_elf(code: bytes, load: int, entry: int) -> bytes:
    shstr = b"\x00.text\x00.shstrtab\x00"
    ehsize, phsize, shsize = 52, 32, 40
    code_off = 0x1000  # page-align the segment's file offset with its vaddr
    shstr_off = code_off + len(code)
    sh_off = (shstr_off + len(shstr) + 3) & ~3

    eh = b"\x7fELF" + bytes([1, 1, 1, 0]) + bytes(8)
    eh += struct.pack("<HHIIIIIHHHHHH", 2, EM_MIPS, 1, entry, ehsize, sh_off, EF_MIPS_ARCH_1,
                      ehsize, phsize, 1, shsize, 3, 2)
    ph = struct.pack("<8I", 1, code_off, load, load, len(code), len(code), 7, 0x1000)
    sh_null = bytes(shsize)
    sh_text = struct.pack("<10I", 1, 1, 0x7, load, code_off, len(code), 0, 0, 4, 0)
    sh_str = struct.pack("<10I", 7, 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0)

    out = bytearray(eh + ph)
    out += bytes(code_off - len(out))
    out += code + shstr
    out += bytes(sh_off - len(out))
    out += sh_null + sh_text + sh_str
    return bytes(out)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("src", type=Path)
    p.add_argument("out", type=Path)
    p.add_argument("--raw", action="store_true", help="headerless overlay; requires --load")
    p.add_argument("--load", type=lambda s: int(s, 0))
    p.add_argument("--entry", type=lambda s: int(s, 0))
    p.add_argument("--overlay", action="append", default=[], metavar="FILE@ADDR")
    a = p.parse_args()
    data = a.src.read_bytes()
    if a.raw:
        assert a.load is not None, "--raw needs --load"
        code, load, entry = data, a.load, a.entry if a.entry is not None else a.load
    else:
        assert data[:8] == b"PS-X EXE", "not a PS-X EXE"
        entry, _gp, load, size = struct.unpack_from("<4I", data, 0x10)
        code = data[0x800 : 0x800 + size]
    code = bytearray(code)
    for spec in a.overlay:
        path, addr = spec.rsplit("@", 1)
        addr = int(addr, 0)
        blob = Path(path).read_bytes()
        lo, hi = addr - load, addr - load + len(blob)
        assert 0 <= lo and hi <= len(code), f"{path} @ {addr:#x} falls outside the image"
        assert not any(code[lo:hi]), f"{path} @ {addr:#x} would overwrite non-zero bytes"
        code[lo:hi] = blob
        print(f"  overlay {Path(path).name}: 0x{addr:08x}-0x{addr + len(blob):08x}")
    code = bytes(code)
    a.out.write_bytes(build_elf(code, load, entry))
    print(f"{a.out}: load=0x{load:08x} size=0x{len(code):x} entry=0x{entry:08x}")


if __name__ == "__main__":
    main()
