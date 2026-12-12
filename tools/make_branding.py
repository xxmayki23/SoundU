#!/usr/bin/env python3
"""Generate SoundU icon + splash screens (mock interface resembling the app UI)."""
from PIL import Image, ImageDraw, ImageFont
import os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONT = os.path.join(ROOT, "content", "font.ttf")
SC_SOURCE = os.path.join(ROOT, "meta", "sc-source.jpg")  # user-provided SoundCloud icon (white glyph on black)
ORANGE = (255, 85, 0)
DARK = (17, 17, 18)


def font(sz):
    return ImageFont.truetype(FONT, sz)


def soundcloud_glyph(d, x, y, s, color=(255, 255, 255)):
    """SoundCloud-style mark in a box at (x,y) of size s: bars + cloud, baseline ~y+0.72s."""
    base = y + 0.72 * s
    bars = [0.18, 0.34, 0.52, 0.66, 0.58, 0.46, 0.34]
    bw = 0.045 * s
    gap = 0.028 * s
    bx = x + 0.06 * s
    for h in bars:
        d.rounded_rectangle([bx, base - h * s, bx + bw, base], bw / 2, fill=color)
        bx += bw + gap
    # cloud: overlapping circles + base rect
    cx, cy = x + 0.66 * s, y + 0.42 * s
    r = 0.20 * s
    d.ellipse([cx - r, cy - r, cx + r, cy + r], fill=color)
    d.ellipse([cx - 0.30 * s, cy + 0.02 * s, cx - 0.02 * s, cy + 0.30 * s], fill=color)
    d.ellipse([cx + 0.08 * s, cy + 0.06 * s, cx + 0.34 * s, cy + 0.32 * s], fill=color)
    d.rounded_rectangle([cx - 0.30 * s, base - 0.16 * s, cx + 0.34 * s, base], 4, fill=color)


def load_glyph_L():
    """Luminance image of the white SC glyph from the source JPEG, tight-cropped."""
    im = Image.open(SC_SOURCE).convert("L")
    lo, hi = im.getextrema()
    im = im.point(lambda v: 255 if v > (lo + hi) // 2 else 0)
    bbox = im.getbbox()
    return im.crop(bbox) if bbox else im


def glyph_rgba(w, h, color):
    g = load_glyph_L().resize((w, h), Image.LANCZOS)
    out = Image.new("RGBA", (w, h), color + (0,))
    out.putalpha(g)
    return out


def make_icon():
    g = load_glyph_L()
    pad = int(0.14 * max(g.size))
    sq = max(g.size[0], g.size[1]) + 2 * pad
    im = Image.new("L", (sq, sq), 0)
    im.paste(g, ((sq - g.size[0]) // 2, (sq - g.size[1]) // 2))
    im.resize((128, 128), Image.LANCZOS).convert("RGB").save(os.path.join(ROOT, "meta", "icon.png"))


def cover_square(d, x, y, s, hue):
    """Fake cover art: gradient-ish square with SC bars."""
    cols = [(255, 85, 0), (200, 60, 10), (90, 90, 100), (255, 140, 60), (60, 60, 70)]
    c = cols[hue % len(cols)]
    d.rectangle([x, y, x + s, y + s], fill=c)
    soundcloud_glyph(d, x + s * 0.18, y + s * 0.22, s * 0.64, (255, 255, 255))


def make_splash():
    W, H = 1280, 720
    im = Image.new("RGB", (W, H), DARK)
    d = ImageDraw.Draw(im)
    # subtle vertical gradient
    for yy in range(H):
        v = int(26 * yy / H)
        d.line([(0, yy), (W, yy)], fill=(17 + v // 3, 17, 18))
    d.rectangle([0, 0, W, 8], fill=ORANGE)
    # header
    gw, gh = 92, 40
    im_rgba = im.convert("RGBA")
    im_rgba.paste(glyph_rgba(gw, gh, ORANGE), (44, 24), glyph_rgba(gw, gh, ORANGE))
    im = im_rgba.convert("RGB"); d = ImageDraw.Draw(im)
    d.text((152, 26), "SoundU", font=font(42), fill=(255, 255, 255))
    d.text((48, 80), "Wii U  ·  API v2", font=font(18), fill=(255, 140, 75))
    tabs = ["Home", "Search", "Liked", "History"]
    for i, t in enumerate(tabs):
        x = 580 + i * 170
        d.text((x, 36), t, font=font(26), fill=(255, 255, 255) if i == 0 else (150, 150, 155))
        if i == 0:
            d.rectangle([x, 74, x + 120, 78], fill=ORANGE)
    d.text((48, 108), "Charts · All   (Y: next genre)", font=font(22), fill=(200, 200, 205))
    d.text((48, 140), "Ready", font=font(18), fill=(150, 220, 160))
    # track rows (mock interface)
    tracks = [
        ("Midnight Drive", "Neon Coast", "3:24", True),
        ("Solar Wind", "Aero Fields", "2:58", False),
        ("Lo-Fi Rain", "Petal Sound", "4:12", True),
        ("Bassline Harbor", "DJ Corallo", "3:41", False),
        ("Paper Moons", "The Quiet Suns", "3:07", False),
        ("Vector Heart", "Kimi Waves", "2:47", True),
        ("Granite Sky", "North Relay", "4:33", False),
        ("Honey Circuit", "Mira Sol", "3:19", False),
    ]
    top_y, row_h = 182, 34
    for i, (title, artist, dur, liked) in enumerate(tracks):
        y = top_y + i * row_h
        if i == 0:
            d.rectangle([40, y - 4, 1240, y + 30], fill=(62, 36, 24))
        cover_square(d, 46, y - 3, 30, i)
        d.text((86, y), f"{i+1}.", font=font(22), fill=(255, 140, 75))
        d.text((140, y), ("♪ " if i == 0 else "") + title, font=font(22), fill=(245, 245, 245))
        d.text((760, y + 3), artist, font=font(18), fill=(175, 175, 175))
        d.text((1090, y + 3), dur, font=font(18), fill=(255, 140, 75))
        if liked:
            d.text((1175, y + 3), "♥", font=font(18), fill=ORANGE)
    d.text((48, 588), "↑↓ select  A play/pause  X pause/shuffle  Y genre/keyboard/like  L/R tabs  ←→ seek10s  ZL/ZR prev/next  +/− vol  R-stick repeat  L-stick audio out  B exit",
           font=font(18), fill=(140, 140, 145))
    # now-playing bar (mock player menu)
    d.rectangle([0, 608, W, H], fill=(10, 10, 11))
    d.rectangle([0, 608, W, 611], fill=ORANGE)
    cover_square(d, 24, 620, 88, 0)
    d.text((132, 622), "Midnight Drive", font=font(26), fill=(255, 255, 255))
    d.text((132, 656), "Neon Coast", font=font(22), fill=(190, 190, 195))
    d.text((1050, 622), "1:12 / 3:24", font=font(18), fill=(200, 200, 205))
    d.text((960, 656), "▶ playing  vol 80%  out: TV+GamePad", font=font(18), fill=(255, 140, 75))
    d.rectangle([132, 692, 1012, 700], fill=(60, 60, 64))
    d.rectangle([132, 692, 132 + int(880 * 72 / 204), 700], fill=ORANGE)
    im.save(os.path.join(ROOT, "meta", "tv-splash.png"))
    im.resize((854, 480), Image.LANCZOS).save(os.path.join(ROOT, "meta", "drc-splash.png"))


if __name__ == "__main__":
    make_icon()
    make_splash()
    print("branding generated")
