"""Build the SF3 emblem master (1024px) from the official logo + cover art.
usage: emblem.py COVER LOGO OUTDIR"""
import sys, colorsys
from PIL import Image, ImageDraw, ImageFilter, ImageChops, ImageEnhance
cover_p, logo_p, outdir = sys.argv[1:4]
cover = Image.open(cover_p).convert("RGBA")
logo = Image.open(logo_p).convert("RGBA")
N = 1024
R = 0.19

def rounded_mask(n, r=R):
    m = Image.new("L", (n, n), 0)
    ImageDraw.Draw(m).rounded_rectangle((0, 0, n - 1, n - 1), radius=int(n * r), fill=255)
    return m

# --- chrome "3" keyed out of the logo's blue swirl (low saturation = chrome/bevel)
reg = logo.crop((1030, 160, 1240, 470))
px = reg.load(); w, h = reg.size
keep = Image.new("L", reg.size, 0); kp = keep.load()
for y in range(h):
    for x in range(w):
        r, g, b, a = px[x, y]
        if a < 200: continue
        _, s, v = colorsys.rgb_to_hsv(r / 255, g / 255, b / 255)
        if s < 0.22 or v < 0.25:
            kp[x, y] = 255
keep = keep.filter(ImageFilter.MedianFilter(3))
# The logo's syringe crosses the 3 (logo rows 249-262); keep only the stretch
# inside the numeral so no stray line runs off the crop edge.
kp = keep.load()
for y in range(249 - 160, 263 - 160):
    for x in range(w):
        if not (1080 - 1030 <= x <= 1215 - 1030):
            kp[x, y] = 0
three = reg.copy(); three.putalpha(keep)
PAD = 40  # room for the glow blur so it is not clipped to the crop rectangle
padded = Image.new("RGBA", (w + 2 * PAD, h + 2 * PAD), (0, 0, 0, 0))
padded.alpha_composite(three, (PAD, PAD)); three = padded; w, h = three.size
scale = (N * 0.80) / (h - 2 * PAD)
three = three.resize((int(w * scale), int(h * scale)), Image.LANCZOS)
tmask = three.getchannel("A")

def background(kind):
    if kind == "navy":
        bg = Image.new("RGBA", (N, N), (8, 12, 18, 255))
        g = Image.new("L", (N, N), 0)
        ImageDraw.Draw(g).ellipse((N * .1, N * .1, N * .9, N * .9), fill=150)
        g = g.filter(ImageFilter.GaussianBlur(N * .12))
        tint = Image.new("RGBA", (N, N), (20, 70, 40, 255)); tint.putalpha(g)
        bg.alpha_composite(tint)
        return bg
    # cover: crop around the scene, blur + darken so it stays behind the mark
    c = cover.crop((40, 60, 1000, 1020)).resize((N, N), Image.LANCZOS)
    c = c.filter(ImageFilter.GaussianBlur(N * .006))
    c = ImageEnhance.Brightness(c).enhance(0.42)
    vign = Image.new("L", (N, N), 0)
    ImageDraw.Draw(vign).ellipse((-N * .2, -N * .2, N * 1.2, N * 1.2), fill=255)
    vign = vign.filter(ImageFilter.GaussianBlur(N * .15))
    dark = Image.new("RGBA", (N, N), (6, 9, 14, 255))
    return Image.composite(c, dark, vign)

for kind in ("navy", "cover", "small"):
    img = background("navy" if kind == "small" else kind)
    ox, oy = (N - three.width) // 2, (N - three.height) // 2
    glow = Image.new("RGBA", three.size, (70, 255, 80, 0))
    glow.putalpha(ImageEnhance.Brightness(tmask.filter(ImageFilter.GaussianBlur(N * .03))).enhance(1.0))
    shadow = Image.new("RGBA", three.size, (0, 0, 0, 0)); shadow.putalpha(tmask.filter(ImageFilter.GaussianBlur(N * .01)))
    img.alpha_composite(glow, (ox, oy)); img.alpha_composite(glow, (ox, oy))
    img.alpha_composite(shadow, (ox + 6, oy + 8))
    if kind == "small":
        # Bolder silver body under the chrome so the strokes survive 16-24 px.
        bold = Image.new("RGBA", three.size, (225, 235, 230, 0))
        bold.putalpha(tmask.filter(ImageFilter.MaxFilter(int(N * .03) | 1)))
        img.alpha_composite(bold, (ox, oy))
    img.alpha_composite(three, (ox, oy))
    # thin green rim
    rim = Image.new("RGBA", (N, N), (0, 0, 0, 0))
    ImageDraw.Draw(rim).rounded_rectangle((6, 6, N - 7, N - 7), radius=int(N * R) - 6, outline=(80, 220, 90, 200), width=12)
    img.alpha_composite(rim)
    img.putalpha(ImageChops.multiply(img.getchannel("A"), rounded_mask(N)))
    img.save(f"{outdir}/emblem_{kind}.png")
