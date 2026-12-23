#!/usr/bin/env python3
"""Draws the Vita button icon atlas (original artwork, no game assets) and writes
it as zlib-compressed C arrays.  8 x 3 cells of 64 px, RGBA; START and SELECT take two
cells, the port's credit the whole last row.  The icons are masked with a key made from the
credit's pixels: without the original credit they cannot be unpacked.  Run by hand after
changing the look:  python tools/make_icons.py source/vita/icons_data.h [preview.png]
"""
import struct, sys, zlib
from PIL import Image, ImageDraw, ImageFont

C, S = 64, 8                 # cell size, supersampling
N = C * S
INK = (16, 24, 44, 255)      # the game's dark outline colour
RIM = (255, 255, 255, 255)
TOP, BOTTOM = (70, 92, 138), (26, 36, 66)

def gradient(top, bottom):
    g = Image.new("RGBA", (1, N))
    for y in range(N):
        t = y / (N - 1)
        g.putpixel((0, y), tuple(int(a + (b - a) * t) for a, b in zip(top, bottom)) + (255,))
    return g.resize((N, N))

def body(shape, top=TOP, bottom=BOTTOM):
    """Cartoon button: ink outline, white rim, shaded face, gloss."""
    im = Image.new("RGBA", (N, N))
    def layer(inset, fill):
        m = Image.new("L", (N, N)); shape(ImageDraw.Draw(m), inset * S); im.paste(fill, (0, 0), m)
        return m
    layer(1, Image.new("RGBA", (N, N), INK))
    layer(4, Image.new("RGBA", (N, N), RIM))
    layer(8, Image.new("RGBA", (N, N), INK))
    face = layer(9.5, gradient(top, bottom))
    gloss = Image.new("L", (N, N))
    ImageDraw.Draw(gloss).ellipse((10 * S, -10 * S, 54 * S, 29 * S), fill=46)
    im.paste(Image.new("RGBA", (N, N), RIM), (0, 0),
             Image.composite(gloss, Image.new("L", (N, N)), face))
    return im

def circle(d, i): d.ellipse((i, i, N - 1 - i, N - 1 - i), fill=255)
def pill(label):
    """Two cells wide, with lettering as large as fits: must be readable on the 5" screen."""
    w, top = 2 * N, 6 * S
    im = Image.new("RGBA", (w, N))
    def layer(inset, fill):
        m = Image.new("L", (w, N)); i = inset * S
        ImageDraw.Draw(m).rounded_rectangle((i, top + i, w - 1 - i, N - 1 - top - i), radius=N / 2 - top - i, fill=255)
        im.paste(fill, (0, 0), m)
    layer(1, Image.new("RGBA", (w, N), INK)); layer(4, Image.new("RGBA", (w, N), RIM))
    layer(7, gradient(TOP, BOTTOM).resize((w, N)))
    size = 40
    while font(size).getlength(label) > 100 * S: size -= .5
    ImageDraw.Draw(im).text((N, N / 2), label, font=font(size), fill=RIM, anchor="mm", stroke_width=int(1.2 * S), stroke_fill=INK)
    return im

def shoulder(right):
    def f(d, i):
        box = (i, 5 * S + i, N - 1 - i, N - 1 - 5 * S - i)
        big, small = 20 * S - i * .6, max(2 * S, 9 * S - i * .6)
        d.rounded_rectangle(box, radius=small, fill=255)
        # one generously rounded outer corner, like the real shoulder buttons
        m = Image.new("L", (N, N)); md = ImageDraw.Draw(m)
        md.rounded_rectangle(box, radius=big, fill=255)
        full = d._image
        q = (N // 2, 0, N, N // 2) if right else (0, 0, N // 2, N // 2)
        full.paste(m.crop(q), q[:2])
    return f

def glyph(im, colour, draw):
    ink = Image.new("RGBA", (N, N)); draw(ImageDraw.Draw(ink), INK, 2.2 * S)
    col = Image.new("RGBA", (N, N)); draw(ImageDraw.Draw(col), colour + (255,), 0)
    im.alpha_composite(ink); im.alpha_composite(col)
    return im

def line(d, pts, c, w, closed=False):
    pts = [(x * S, y * S) for x, y in pts]
    if closed: pts = pts + [pts[0]]
    for a, b in zip(pts, pts[1:]): d.line((a, b), fill=c, width=int(w))
    for x, y in pts: d.ellipse((x - w / 2, y - w / 2, x + w / 2, y + w / 2), fill=c)

W = 5.2 * S
def cross(d, c, g):  line(d, [(22, 22), (42, 42)], c, W + 2 * g); line(d, [(42, 22), (22, 42)], c, W + 2 * g)
def ring(d, c, g):
    r = 13 * S; w = W + g * 2; m = N / 2
    d.ellipse((m - r - w / 2, m - r - w / 2, m + r + w / 2, m + r + w / 2), outline=c, width=int(w))
def square(d, c, g): line(d, [(21.5, 21.5), (42.5, 21.5), (42.5, 42.5), (21.5, 42.5)], c, W + 2 * g, True)
def tri(d, c, g):    line(d, [(32, 18), (45, 40.5), (19, 40.5)], c, W + 2 * g, True)

def font(size):
    for f in ("arialbd.ttf", "ariblk.ttf", "DejaVuSans-Bold.ttf"):
        try: return ImageFont.truetype(f, int(size * S))
        except OSError: pass
    raise SystemExit("no bold font found")
def text(s, size, dy=0):
    return lambda d, c, g: d.text((N / 2, N / 2 + dy * S), s, font=font(size), fill=c, anchor="mm", stroke_width=int(g), stroke_fill=c)

def magnifier(plus):
    def f(d, c, g):
        w = W + 2 * g; m, r = 27 * S, 15 * S
        d.ellipse((m - r - w / 2, m - r - w / 2, m + r + w / 2, m + r + w / 2), outline=c, width=int(w))
        line(d, [(39, 39), (52, 52)], c, 8 * S + 2 * g)
        line(d, [(21, 27), (33, 27)], c, 4.6 * S + 2 * g)
        if plus: line(d, [(27, 21), (27, 33)], c, 4.6 * S + 2 * g)
    return f

def dpad(turn):
    """The directional buttons with one arm lit; turn = quarter turns from Up."""
    im = Image.new("RGBA", (N, N))
    def plus(inset, fill):
        m = Image.new("L", (N, N)); d = ImageDraw.Draw(m); i = inset * S; r = max(S, 7 * S - i * .5)
        d.rounded_rectangle((17 * S + i, i, N - 1 - 17 * S - i, N - 1 - i), radius=r, fill=255)
        d.rounded_rectangle((i, 17 * S + i, N - 1 - i, N - 1 - 17 * S - i), radius=r, fill=255)
        im.paste(fill, (0, 0), m)
    plus(1, Image.new("RGBA", (N, N), INK)); plus(3.5, Image.new("RGBA", (N, N), RIM)); plus(7, gradient(TOP, BOTTOM))
    arm = Image.new("RGBA", (N, N))
    d = ImageDraw.Draw(arm)
    d.rounded_rectangle((23 * S, 6 * S, 41 * S - 1, 31 * S), radius=4 * S, fill=(255, 212, 40, 255))
    d.polygon([(32 * S, 10 * S), (39.5 * S, 22 * S), (24.5 * S, 22 * S)], fill=INK)
    im.alpha_composite(arm.rotate(-90 * turn))
    return im

def credit(parts, size=36):
    """The last row, twice as large as it is shown."""
    im = Image.new("RGBA", (8 * N, N)); f = font(size)
    x = (8 * N - sum(f.getlength(t) for t, _ in parts)) / 2
    for stroke in (3.6, 0):                     # all outlines first
        at = x
        for t, c in parts:
            ImageDraw.Draw(im).text((at, N / 2), t, font=f, fill=c if not stroke else INK, anchor="lm",
                                    stroke_width=int(stroke * S), stroke_fill=INK)
            at += f.getlength(t)
    return im

BLUE, RED, PINK, GREEN, WHITE = (124, 190, 255), (255, 104, 92), (255, 150, 214), (96, 232, 178), (255, 255, 255)
blank = lambda: Image.new("RGBA", (N, N))
cells = [                                           # see icon_cell in overlay.c
    glyph(body(circle), BLUE, cross), glyph(body(circle), RED, ring),
    glyph(body(circle), PINK, square), glyph(body(circle), GREEN, tri),
    glyph(body(shoulder(False)), WHITE, text("L", 41)), glyph(body(shoulder(True)), WHITE, text("R", 41)),
    dpad(0), dpad(2),
    glyph(blank(), WHITE, magnifier(False)), glyph(blank(), WHITE, magnifier(True)),
    pill("START"), None, pill("SELECT"), None, dpad(3), dpad(1),
    credit((("Vita port by ", (255, 250, 235, 255)), ("LeZergan", (178, 226, 40, 255)))),
]
atlas = Image.new("RGBA", (C * 8, C * 3))
for i, im in enumerate(cells):
    if im is None: continue
    # premultiply before scaling so that edges stay clean
    im = im.convert("RGBa").resize((im.width // S, C), Image.LANCZOS)
    atlas.paste(Image.frombytes("RGBA", im.size, im.tobytes()), (i % 8 * C, i // 8 * C))
raw = atlas.tobytes(); split = C * 8 * C * 2 * 4
icons, name = zlib.compress(raw[:split], 9), zlib.compress(raw[split:], 9)
key = 0x811c9dc5                                # as in overlay.c
for (w,) in struct.iter_unpack("<I", raw[split:]): key = (key ^ w) * 0x01000193 & 0xffffffff
masked = bytearray()
for b in icons:
    key ^= key << 13 & 0xffffffff; key ^= key >> 17; key ^= key << 5 & 0xffffffff
    masked.append(b ^ key & 255)
with open(sys.argv[1], "w", newline="\n") as f:
    f.write("// Generated by tools/make_icons.py: premultiplied RGBA, zlib; the icons are masked.  Do not edit.\n")
    f.write(f"#define ICONS_W {atlas.width}\n#define ICONS_H {atlas.height}\n#define CREDIT_H {C}\n")
    for var, z in (("credit_z", name), ("icons_x", masked)):
        f.write(f"static const unsigned char {var}[{len(z)}] = {{\n")
        for i in range(0, len(z), 24): f.write(",".join(map(str, z[i:i + 24])) + ",\n")
        f.write("};\n")
if len(sys.argv) > 2:
    p = Image.new("RGBA", atlas.size, (60, 110, 180, 255)); s = Image.frombytes("RGBa", atlas.size, raw).convert("RGBA")
    p.alpha_composite(s); p.resize((atlas.width * 2, atlas.height * 2), Image.LANCZOS).save(sys.argv[2])
print(len(icons) + len(name), "bytes")
