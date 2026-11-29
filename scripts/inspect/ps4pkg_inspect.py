"""Read-only PS4 .pkg inspector: header, entry table, unencrypted metadata entries, param.sfo.

Usage: python3 -I ps4pkg_inspect.py <file.pkg> <out_dir>
Only reads the file. Writes unencrypted entries (by entry id) into out_dir. Encrypted entries and the
PFS image are reported by offset/size only; nothing is decrypted.
"""

import hashlib
import json
import struct
import sys
from pathlib import Path

KNOWN = {
    0x0001: "digests", 0x0010: "entry_keys", 0x0020: "image_key", 0x0080: "general_digests",
    0x0100: "metas", 0x0200: "entry_names", 0x0400: "license.dat", 0x0401: "license.info",
    0x0402: "nptitle.dat", 0x0403: "npbind.dat", 0x0404: "selfinfo.dat", 0x0406: "imageinfo.dat",
    0x0407: "target-deltainfo.dat", 0x0408: "origin-deltainfo.dat", 0x0409: "psreserved.dat",
    0x1000: "param.sfo", 0x1001: "playgo-chunk.dat", 0x1002: "playgo-chunk.sha", 0x1003: "playgo-manifest.xml",
    0x1004: "pronunciation.xml", 0x1005: "pronunciation.sig", 0x1006: "pic1.png", 0x1007: "pubtoolinfo.dat",
    0x1008: "app/playgo-chunk.dat", 0x1009: "app/playgo-chunk.sha", 0x100A: "app/playgo-manifest.xml",
    0x100B: "shareparam.json", 0x100C: "shareoverlayimage.png", 0x100D: "save_data.png",
    0x100E: "shareprivacyguardimage.png", 0x1200: "icon0.png", 0x1220: "pic0.png", 0x1240: "snd0.at9",
    0x1260: "changeinfo/changeinfo.xml", 0x1280: "icon0.dds", 0x12A0: "pic0.dds", 0x12C0: "pic1.dds",
}


def parse_sfo(b):
    if b[:4] != b"\0PSF":
        return None
    _ver, key_tab, data_tab, n = struct.unpack_from("<IIII", b, 4)
    out = {}
    for i in range(n):
        ko, fmt, length, _maxlen, do = struct.unpack_from("<HHIII", b, 0x14 + i * 16)
        key = b[key_tab + ko: b.index(b"\0", key_tab + ko)].decode()
        raw = b[data_tab + do: data_tab + do + length]
        if fmt == 0x0404:
            out[key] = struct.unpack("<I", raw[:4])[0]
        else:
            out[key] = raw.split(b"\0")[0].decode("utf-8", "replace")
    return out


def main():
    pkg, out = Path(sys.argv[1]), Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)
    with pkg.open("rb") as f:
        h = f.read(0x1000)
        (magic, pkg_type, _r, file_count, entry_count, sc_count, entry_count2, table_off,
         entry_data_size, body_off, body_size, content_off, content_size) = struct.unpack_from(">4sIIIIHHIIQQQQ", h, 0)
        content_id = h[0x40:0x64].split(b"\0")[0].decode()
        drm_type, content_type, content_flags, promote_size, version_date, version_hash = struct.unpack_from(
            ">IIIIII", h, 0x70)
        iro_tag, drm_type_version = struct.unpack_from(">II", h, 0x98)
        pfs_off, pfs_size = struct.unpack_from(">QQ", h, 0x410)
        header = dict(magic=magic.decode("latin1"), pkg_type=f"0x{pkg_type:08X}", file_count=file_count,
                      entry_count=entry_count, sc_entry_count=sc_count, table_offset=f"0x{table_off:X}",
                      body_offset=f"0x{body_off:X}", body_size=body_size, content_offset=f"0x{content_off:X}",
                      content_size=content_size, content_id=content_id, drm_type=f"0x{drm_type:X}",
                      content_type=f"0x{content_type:X}", content_flags=f"0x{content_flags:08X}",
                      version_date=f"0x{version_date:08X}", version_hash=f"0x{version_hash:08X}",
                      iro_tag=iro_tag, drm_type_version=drm_type_version,
                      pfs_image_offset=f"0x{pfs_off:X}", pfs_image_size=pfs_size,
                      file_size=pkg.stat().st_size)
        f.seek(table_off)
        tab = f.read(entry_count * 32)
        entries = []
        for i in range(entry_count):
            eid, name_off, flags1, flags2, off, size = struct.unpack_from(">IIIIII", tab, i * 32)
            entries.append(dict(id=eid, name_off=name_off, encrypted=bool(flags1 & 0x80000000),
                                key_index=(flags2 & 0xF000) >> 12, offset=off, size=size,
                                name=KNOWN.get(eid, "")))
        names_blob = None
        for e in entries:
            if e["id"] == 0x200 and not e["encrypted"]:
                f.seek(e["offset"]); names_blob = f.read(e["size"])
        for e in entries:
            if names_blob and e["name_off"] and e["name_off"] < len(names_blob):
                e["name"] = names_blob[e["name_off"]:names_blob.index(b"\0", e["name_off"])].decode("latin1") or e["name"]
            if not e["encrypted"] and e["size"] and e["size"] < 64 * 1024 * 1024:
                f.seek(e["offset"]); data = f.read(e["size"])
                e["sha256"] = hashlib.sha256(data).hexdigest()
                fname = f"{e['id']:04X}_{(e['name'] or 'entry').replace('/', '_')}"
                (out / fname).write_bytes(data)
                e["saved_as"] = fname
                if e["id"] == 0x1000:
                    e["param_sfo"] = parse_sfo(data)
        # Peek at the PFS image start (superblock) without decrypting
        f.seek(pfs_off)
        pfs_head = f.read(0x40)
    report = dict(header=header, pfs_head_hex=pfs_head.hex(), entries=entries)
    (out / "report.json").write_text(json.dumps(report, indent=1))
    print(json.dumps(header, indent=1))
    for e in entries:
        tag = "ENC" if e["encrypted"] else "   "
        print(f"{e['id']:#06x} {tag} off={e['offset']:#010x} size={e['size']:>10} {e['name']}")
    sfo = next((e.get("param_sfo") for e in entries if e.get("param_sfo")), None)
    print("param.sfo:", json.dumps(sfo, indent=1) if sfo else "not readable")
    print("pfs head:", pfs_head[:32].hex())


if __name__ == "__main__":
    main()
