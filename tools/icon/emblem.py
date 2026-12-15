"""Draw the app icon emblem masters (1024 px) from scratch: no logo, cover or game art is used.

usage: emblem.py DIGIT OUTDIR

DIGIT is the port's number (1, 2 or 3). The emblem is a night-vision style readout: a seven-segment numeral in a
targeting reticle, on a dark rounded square with a green glow and a thin green rim. Every shape is drawn here from
plain geometry. Writes emblem_navy.png (32 px and up) and emblem_small.png (16-24 px: no reticle, bolder numeral)
for export.py.
"""
import sys, math
from PIL import Image, ImageDraw, ImageFilter, ImageChops

digit, outdir = sys.argv[1], sys.argv[2]
N = 1024          # master size
SS = 4            # supersampling for smooth edges
S = N * SS
R = 0.19          # corner radius, fraction of the size

GREEN = (80, 220, 90)
PHOSPHOR = (214, 255, 218)

SEGMENTS = {      # seven-segment layout: a top, b top right, c bottom right, d bottom, e bottom left, f top left, g middle
    "0": "abcdef", "1": "bc", "2": "abged", "3": "abgcd", "4": "fgbc",
    "5": "afgcd", "6": "afgedc", "7": "abc", "8": "abcdefg", "9": "abcdfg",
}


def rounded_mask(n, r=R):
    m = Image.new("L", (n, n), 0)
    ImageDraw.Draw(m).rounded_rectangle((0, 0, n - 1, n - 1), radius=int(n * r), fill=255)
    return m


def hseg(x0, x1, y, t):
    h = t / 2
    return [(x0, y), (x0 + h, y - h), (x1 - h, y - h), (x1, y), (x1 - h, y + h), (x0 + h, y + h)]


def vseg(x, y0, y1, t):
    h = t / 2
    return [(x, y0), (x + h, y0 + h), (x + h, y1 - h), (x, y1), (x - h, y1 - h), (x - h, y0 + h)]


def numeral_mask(d, w, h, t, gap, slant):
    """Seven-segment numeral as an L mask of size S, centred. w/h/t/gap are fractions of N."""
    m = Image.new("L", (S, S), 0)
    dr = ImageDraw.Draw(m)
    w, h, t, gap = w * S, h * S, t * S, gap * S
    cx, cy = S / 2, S / 2
    L, Rt, T, M, B = cx - w / 2, cx + w / 2, cy - h / 2, cy, cy + h / 2
    segs = {
        "a": hseg(L + gap, Rt - gap, T, t), "g": hseg(L + gap, Rt - gap, M, t), "d": hseg(L + gap, Rt - gap, B, t),
        "f": vseg(L, T + gap, M - gap, t), "b": vseg(Rt, T + gap, M - gap, t),
        "e": vseg(L, M + gap, B - gap, t), "c": vseg(Rt, M + gap, B - gap, t),
    }
    on = SEGMENTS[d]
    if d == "1":  # a lone right-hand pair reads off-centre: put it on the centre line
        segs["b"] = vseg(cx, T + gap, M - gap, t); segs["c"] = vseg(cx, M + gap, B - gap, t)
    for k in on:
        # slant: shear x by the distance from the centre line, like a leaning readout
        dr.polygon([(x - (y - cy) * slant, y) for x, y in segs[k]], fill=255)
    return m


def reticle_mask(r, stroke, tick):
    m = Image.new("L", (S, S), 0)
    dr = ImageDraw.Draw(m)
    c = S / 2; r, stroke, tick = r * S, stroke * S, tick * S
    dr.ellipse((c - r, c - r, c + r, c + r), outline=255, width=int(stroke))
    for ang in (0, 90, 180, 270):  # ticks crossing the ring at N/E/S/W
        a = math.radians(ang)
        dx, dy = math.cos(a), math.sin(a)
        p0 = (c + dx * (r - tick * 0.55), c + dy * (r - tick * 0.55))
        p1 = (c + dx * (r + tick * 0.45), c + dy * (r + tick * 0.45))
        dr.line([p0, p1], fill=255, width=int(stroke))
    # small corner brackets, as on a scope's frame
    k, L, o = 0.30 * S, 0.075 * S, stroke * 0.8
    for sx in (-1, 1):
        for sy in (-1, 1):
            x, y = c + sx * k, c + sy * k
            xs, ys = sorted((x, x - sx * L)), sorted((y, y - sy * L))
            dr.rectangle((xs[0] - o / 2, y - o / 2, xs[1] + o / 2, y + o / 2), fill=255)
            dr.rectangle((x - o / 2, ys[0] - o / 2, x + o / 2, ys[1] + o / 2), fill=255)
    return m


def down(img):
    return img.resize((N, N), Image.LANCZOS)


def solid(color, alpha_mask):
    img = Image.new("RGBA", alpha_mask.size, color + (0,))
    img.putalpha(alpha_mask)
    return img


def background():
    bg = Image.new("RGBA", (N, N), (8, 12, 18, 255))
    g = Image.new("L", (N, N), 0)
    ImageDraw.Draw(g).ellipse((N * .1, N * .1, N * .9, N * .9), fill=150)
    g = g.filter(ImageFilter.GaussianBlur(N * .12))
    bg.alpha_composite(solid((20, 70, 40), g))
    # faint scan lines, night-vision style
    lines = Image.new("L", (N, N), 0)
    dl = ImageDraw.Draw(lines)
    for y in range(0, N, 12):
        dl.line([(0, y), (N, y)], fill=14, width=4)
    bg.alpha_composite(solid((0, 0, 0), lines))
    return bg


for kind in ("navy", "small"):
    img = background()
    if kind == "navy":
        ret = down(reticle_mask(0.355, 0.022, 0.085))
        img.alpha_composite(solid(GREEN, ret.point(lambda v: v * 150 // 255)))
        num = down(numeral_mask(digit, 0.34, 0.56, 0.088, 0.016, 0.08))
    else:
        num = down(numeral_mask(digit, 0.44, 0.70, 0.15, 0.012, 0.06))
    glow = solid((70, 255, 80), num.filter(ImageFilter.GaussianBlur(N * .035)))
    img.alpha_composite(glow); img.alpha_composite(glow)
    img.alpha_composite(solid((0, 0, 0), num.filter(ImageFilter.GaussianBlur(N * .01))), (6, 8))
    img.alpha_composite(solid(PHOSPHOR, num))
    # thin green rim
    rim = Image.new("RGBA", (N, N), (0, 0, 0, 0))
    ImageDraw.Draw(rim).rounded_rectangle((6, 6, N - 7, N - 7), radius=int(N * R) - 6,
                                          outline=GREEN + (200,), width=12)
    img.alpha_composite(rim)
    img.putalpha(ImageChops.multiply(img.getchannel("A"), rounded_mask(N)))
    img.save(f"{outdir}/emblem_{kind}.png")
