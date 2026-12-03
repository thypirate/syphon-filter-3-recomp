"""Write the app icon files from the emblem masters and the store cover.

usage: export.py NAVY_MASTER SMALL_MASTER COVER ASSETS_DIR PREVIEW_PNG

NAVY_MASTER and SMALL_MASTER come from emblem.py (emblem_navy.png, emblem_small.png).
COVER is the 1024 px square store cover (see assets/ICON_SOURCE.md).

Size mix: 16-24 px bold emblem, 32-64 px emblem, 128 px and up the cover art in the
same rounded dark tile with the green rim. psxrecomp.png (window icon, AppImage icon)
is the 512 px cover tile; psxrecomp.svg wraps a 256 px cover tile.

File size (run with: uv run --with pillow --with imagequant python -I export.py ...):
- psxrecomp.png: 256-colour palette PNG with full alpha, quantised by libimagequant with
  dithering (the lossless 512 px tile is ~530 KB).
- psxrecomp.ico: hand-written so each entry takes the smaller of 32-bit PNG and 32-bit
  BMP. 16-64 px are lossless. 128 and 256 px stay 32-bit RGBA PNG (the safest form for
  Windows) with each colour channel rounded to a multiple of POSTER_STEP (alpha untouched,
  at most 2 levels of error per channel).
- psxrecomp.svg: embeds the 256 px tile as the same palette PNG as psxrecomp.png.
"""
import sys, base64, io, struct
from PIL import Image, ImageDraw, ImageChops, ImageFilter
import imagequant

navy = Image.open(sys.argv[1]).convert("RGBA")
small = Image.open(sys.argv[2]).convert("RGBA")
cover_src = Image.open(sys.argv[3]).convert("RGBA")
assets, preview = sys.argv[4], sys.argv[5]

N = 1024
R = 0.19  # corner radius as a fraction of the side; matches emblem.py


RIM = (80, 220, 90)  # same green and alpha as emblem.py's rim
SS = 4               # supersampling factor for the cover frame


def _ring(size, inset, width, radius, alpha):
    """A rounded-rectangle outline as an L mask (coordinates already scaled)."""
    m = Image.new("L", (size, size), 0)
    ImageDraw.Draw(m).rounded_rectangle((inset, inset, size - 1 - inset, size - 1 - inset),
                                        radius=radius, outline=alpha, width=width)
    return m


def cover_tile():
    # The cover is already square: trim a thin border so the key art (Gabe, Lian and
    # the logo) fills the tile, then frame it like the emblem. No squashing.
    # The frame and the rounded mask are drawn at SS x and downscaled with LANCZOS so
    # every edge is anti-aliased; the rim feathers into the art instead of a hard line.
    M = N * SS
    side = cover_src.width
    m = int(side * 0.03)
    art = cover_src.crop((m, m, side - m, side - m)).resize((M, M), Image.LANCZOS)
    tile = Image.new("RGBA", (M, M), (8, 12, 18, 255))
    tile.alpha_composite(art)
    rad = lambda inset: int(N * R * SS) - inset

    # soft dark shade just inside the rim (separates it from bright art), blurred
    shade = _ring(M, 14 * SS, 22 * SS, rad(14 * SS), 110).filter(ImageFilter.GaussianBlur(9 * SS))
    tile.alpha_composite(Image.merge("RGBA", (*[Image.new("L", (M, M), 0)] * 3, shade)))
    # green glow feathering inward from the rim
    glow = _ring(M, 6 * SS, 26 * SS, rad(6 * SS), 120).filter(ImageFilter.GaussianBlur(11 * SS))
    tile.alpha_composite(Image.merge("RGBA", (*[Image.new("L", (M, M), c) for c in RIM], glow)))
    # the rim itself, crisp but anti-aliased by the downscale
    rim = _ring(M, 6 * SS, 12 * SS, rad(6 * SS), 200)
    tile.alpha_composite(Image.merge("RGBA", (*[Image.new("L", (M, M), c) for c in RIM], rim)))

    mask = Image.new("L", (M, M), 0)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, M - 1, M - 1), radius=rad(0), fill=255)
    tile.putalpha(ImageChops.multiply(tile.getchannel("A"), mask))
    return tile.resize((N, N), Image.LANCZOS)


cover = cover_tile()


def at(n):
    src = small if n <= 24 else navy if n <= 64 else cover
    return src.resize((n, n), Image.LANCZOS)


POSTER_STEP = 4  # ICO 128/256 px: round RGB to multiples of 4 (mean error ~1 level)


def png_bytes(img):
    buf = io.BytesIO(); img.save(buf, "PNG", optimize=True, compress_level=9); return buf.getvalue()


def palette_png(img):
    """256-colour palette PNG with alpha, dithered (libimagequant)."""
    return png_bytes(imagequant.quantize_pil_image(img, dithering_level=1.0, max_colors=256))


def posterize(img, step):
    lut = [min(255, round(v / step) * step) for v in range(256)]
    r, g, b, a = img.split()
    return Image.merge("RGBA", (r.point(lut), g.point(lut), b.point(lut), a))


def bmp_entry(img):
    """32-bit BGRA DIB for an ICO entry: header with doubled height, bottom-up pixels, AND mask."""
    w, h = img.size
    hdr = struct.pack("<IiiHHIIiiII", 40, w, h * 2, 1, 32, 0, 0, 0, 0, 0, 0)
    px = b"".join(img.crop((0, y, w, y + 1)).tobytes("raw", "BGRA") for y in range(h - 1, -1, -1))
    stride = (w + 31) // 32 * 4
    alpha = img.getchannel("A")
    rows = []
    for y in range(h - 1, -1, -1):
        bits = bytearray(stride)
        for x in range(w):
            if alpha.getpixel((x, y)) == 0:
                bits[x // 8] |= 0x80 >> (x % 8)
        rows.append(bytes(bits))
    return hdr + px + b"".join(rows)


def write_ico(path, entries):
    """entries: list of (size, data bytes). Size 256 is stored as 0 in the directory."""
    out = struct.pack("<HHH", 0, 1, len(entries))
    offset = 6 + 16 * len(entries)
    blobs = []
    for n, data in entries:
        d = n if n < 256 else 0
        out += struct.pack("<BBBBHHII", d, d, 0, 0, 1, 32, len(data), offset)
        offset += len(data); blobs.append(data)
    open(path, "wb").write(out + b"".join(blobs))


# Window icon / AppImage icon: 512 px (linuxdeploy rejects larger).
open(f"{assets}/psxrecomp.png", "wb").write(palette_png(at(512)))

ico_entries = []
for n in [16, 24, 32, 48, 64, 128, 256]:
    img = at(n)
    if n >= 128:
        img = posterize(img, POSTER_STEP)
    ico_entries.append((n, min(png_bytes(img), bmp_entry(img), key=len)))
write_ico(f"{assets}/psxrecomp.ico", ico_entries)

# The preview and the rim zoom show what actually ships: each size decoded from the ICO.
_ico = Image.open(f"{assets}/psxrecomp.ico")
shipped = {}
for n, _ in ico_entries:
    _ico.size = (n, n); shipped[n] = _ico.copy().convert("RGBA")

# SVG wrapper so assets/psxrecomp.svg matches the raster icon (artwork is raster).
b64 = base64.b64encode(palette_png(at(256))).decode()
svg = ('<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" '
       'viewBox="0 0 512 512" role="img" aria-label="Syphon Filter 3">\n'
       '  <!-- Raster icon; see assets/ICON_SOURCE.md. Artwork (c) Sony Interactive Entertainment. -->\n'
       f'  <image width="512" height="512" xlink:href="data:image/png;base64,{b64}"/>\n</svg>\n')
open(f"{assets}/psxrecomp.svg", "w").write(svg)

# Preview: each size at actual pixels, side by side, on a dark and a light strip.
show = [16, 32, 64, 128, 256]; pad = 24
W = sum(show) + pad * (len(show) + 1); H = 256 + 2 * pad
sheet = Image.new("RGBA", (W, H * 2), (0, 0, 0, 255))
for row, bgc in enumerate([(32, 34, 40, 255), (236, 236, 236, 255)]):
    strip = Image.new("RGBA", (W, H), bgc); x = pad
    for n in show:
        strip.alpha_composite(shipped[n], (x, pad + (256 - n) // 2)); x += n + pad
    sheet.alpha_composite(strip, (0, row * H))
sheet.save(preview)

# 2x zoom of the 256 px tile's top-left corner, to check the rim's edges.
zoom = preview.replace("icon-preview.png", "icon-rim-zoom.png") if preview.endswith("icon-preview.png") \
    else preview[:-4] + "-rim-zoom.png"
corner = Image.new("RGBA", (96, 96), (236, 236, 236, 255))
corner.alpha_composite(shipped[256].crop((0, 0, 96, 96)))
dark = Image.new("RGBA", (96, 96), (32, 34, 40, 255))
dark.alpha_composite(shipped[256].crop((0, 0, 96, 96)))
both = Image.new("RGBA", (96 * 2 * 2 + 16, 96 * 2), (128, 128, 128, 255))
both.alpha_composite(dark.resize((192, 192), Image.NEAREST), (0, 0))
both.alpha_composite(corner.resize((192, 192), Image.NEAREST), (192 + 16, 0))
both.save(zoom)
