#!/usr/bin/env python3
"""Draws the Stream Deck images and the muted tray icon (run once, the
results are in the repository). Needs Pillow."""

import os
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "streamdeck", "com.easywipe91.easynoise.sdPlugin", "images")
FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
SS = 4  # supersampling

BLUE = ((40, 120, 230), (30, 70, 170))
RED = ((230, 60, 60), (160, 25, 25))
GREEN = ((60, 190, 90), (25, 120, 50))
GREY = ((90, 94, 104), (55, 58, 66))
ORANGE = ((245, 150, 40), (200, 95, 10))
PURPLE = ((150, 80, 230), (90, 40, 160))
WHITE = (255, 255, 255, 255)


def canvas(size):
    return Image.new("RGBA", (size * SS, size * SS), (0, 0, 0, 0))


def finish(img, size):
    return img.resize((size, size), Image.LANCZOS)


def background(img, colors, radius=0.18):
    w = img.size[0]
    grad = Image.new("RGBA", img.size)
    gd = ImageDraw.Draw(grad)
    top, bottom = colors
    for y in range(w):
        t = y / (w - 1)
        c = tuple(int(top[i] + (bottom[i] - top[i]) * t) for i in range(3)) + (255,)
        gd.line([(0, y), (w, y)], fill=c)
    mask = Image.new("L", img.size, 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, w - 1, w - 1], radius=int(w * radius), fill=255)
    img.paste(grad, (0, 0), mask)


def mic(d, w, cx, cy, scale, color=WHITE):
    """Microphone glyph centred at (cx, cy) in units of the image width."""
    u = w * scale
    lw = max(1, int(u * 0.075))
    # capsule
    d.rounded_rectangle([cx * w - u * 0.17, cy * w - u * 0.42, cx * w + u * 0.17, cy * w + u * 0.12],
                        radius=int(u * 0.17), fill=color)
    # holder
    d.arc([cx * w - u * 0.30, cy * w - u * 0.22, cx * w + u * 0.30, cy * w + u * 0.30], 0, 180, fill=color, width=lw)
    # stem and base
    d.line([(cx * w, cy * w + u * 0.30), (cx * w, cy * w + u * 0.44)], fill=color, width=lw)
    d.line([(cx * w - u * 0.17, cy * w + u * 0.45), (cx * w + u * 0.17, cy * w + u * 0.45)], fill=color, width=lw)


def waves(d, w, cx, cy, scale, color=WHITE):
    heights = [0.22, 0.45, 0.7, 0.95, 0.7, 0.45, 0.22]
    u = w * scale
    bar = u * 0.085
    gap = u * 0.145
    x0 = cx * w - gap * 3
    for i, h in enumerate(heights):
        x = x0 + i * gap
        hh = u * 0.5 * h
        d.rounded_rectangle([x - bar / 2, cy * w - hh, x + bar / 2, cy * w + hh], radius=int(bar / 2), fill=color)


def sliders(d, w, cx, cy, scale, color=WHITE):
    u = w * scale
    lw = max(1, int(u * 0.06))
    for i, pos in enumerate([0.25, -0.2, 0.1]):
        x = cx * w + (i - 1) * u * 0.32
        d.line([(x, cy * w - u * 0.42), (x, cy * w + u * 0.42)], fill=color, width=lw)
        y = cy * w + pos * u
        r = u * 0.1
        d.ellipse([x - r, y - r, x + r, y + r], fill=color)


def slash(d, w, color=WHITE, shadow=None):
    lw = int(w * 0.07)
    if shadow:
        d.line([(w * 0.22, w * 0.20), (w * 0.80, w * 0.80)], fill=shadow, width=lw * 2)
    d.line([(w * 0.22, w * 0.20), (w * 0.80, w * 0.80)], fill=color, width=lw)


def label(d, w, text, y=0.80):
    font = ImageFont.truetype(FONT, int(w * 0.16))
    tw = d.textlength(text, font=font)
    d.text(((w - tw) / 2, w * y - w * 0.09), text, font=font, fill=WHITE)


VOICES = [("monster", "Monster"), ("deep", "Tief"), ("high", "Hoch"), ("robot", "Roboter"), ("radio", "Funk"),
          ("hall", "Halle"), ("echo", "Echo"), ("vocoder", "Vocoder"), ("choir", "Chor"), ("ghost", "Geist")]

# --- pictograms for the voice keys: drawn in a box around (cx, cy) -------------
def P(w, x, y, cx=0.5, cy=0.40, size=0.5):
    """Maps unit coordinates (-1..1) of a pictogram to pixels."""
    return (cx * w + x * size * w / 2, cy * w + y * size * w / 2)


def pic_monster(d, w, c, bg):
    # head with horns, eyes and a jagged mouth
    d.polygon([P(w, -0.75, -0.35), P(w, -0.95, -1.0), P(w, -0.35, -0.6)], fill=c)
    d.polygon([P(w, 0.75, -0.35), P(w, 0.95, -1.0), P(w, 0.35, -0.6)], fill=c)
    d.ellipse([P(w, -0.8, -0.7), P(w, 0.8, 0.95)], fill=c)
    for ex in (-0.33, 0.33):
        d.polygon([P(w, ex - 0.2, -0.2), P(w, ex + 0.2, -0.05), P(w, ex - 0.15, 0.08)], fill=bg)
    pts = [P(w, -0.5, 0.35)]
    for i in range(7):
        pts.append(P(w, -0.5 + (i + 0.5) / 7 * 1.0, 0.55 if i % 2 == 0 else 0.35))
    pts += [P(w, 0.5, 0.35), P(w, 0.35, 0.72), P(w, -0.35, 0.72)]
    d.polygon(pts, fill=bg)


def pic_arrow(d, w, c, bg, up):
    s = -1 if up else 1
    d.rounded_rectangle([P(w, -0.18, -0.55 * s if not up else -0.2)[0], min(P(w, 0, -0.75)[1], P(w, 0, 0.75)[1]),
                         P(w, 0.18, 0)[0], max(P(w, 0, -0.75)[1], P(w, 0, 0.75)[1])], radius=int(w * 0.03), fill=c)
    tip = P(w, 0, 1.0 * s)
    d.polygon([P(w, -0.65, 0.2 * s), P(w, 0.65, 0.2 * s), tip], fill=c)


def pic_deep(d, w, c, bg):
    pic_arrow(d, w, c, bg, False)


def pic_high(d, w, c, bg):
    pic_arrow(d, w, c, bg, True)


def pic_robot(d, w, c, bg):
    lw = int(w * 0.035)
    d.line([P(w, 0, -0.62), P(w, 0, -0.92)], fill=c, width=lw)
    d.ellipse([P(w, -0.12, -1.04), P(w, 0.12, -0.8)], fill=c)
    d.rounded_rectangle([P(w, -0.8, -0.62), P(w, 0.8, 0.85)], radius=int(w * 0.06), fill=c)
    d.rounded_rectangle([P(w, -1.0, -0.2), P(w, -0.8, 0.35)], radius=int(w * 0.02), fill=c)
    d.rounded_rectangle([P(w, 0.8, -0.2), P(w, 1.0, 0.35)], radius=int(w * 0.02), fill=c)
    for ex in (-0.38, 0.38):
        d.ellipse([P(w, ex - 0.2, -0.35), P(w, ex + 0.2, 0.05)], fill=bg)
    d.rounded_rectangle([P(w, -0.5, 0.35), P(w, 0.5, 0.6)], radius=int(w * 0.02), fill=bg)
    for gx in (-0.25, 0.0, 0.25):
        d.line([P(w, gx, 0.35), P(w, gx, 0.6)], fill=c, width=max(1, lw // 2))


def pic_radio(d, w, c, bg):
    # walkie-talkie
    lw = int(w * 0.04)
    d.line([P(w, 0.35, -0.45), P(w, 0.35, -1.0)], fill=c, width=lw)
    d.rounded_rectangle([P(w, -0.5, -0.5), P(w, 0.5, 1.0)], radius=int(w * 0.05), fill=c)
    d.rounded_rectangle([P(w, -0.32, -0.32), P(w, 0.32, 0.12)], radius=int(w * 0.02), fill=bg)
    for gy in (0.35, 0.55, 0.75):
        d.line([P(w, -0.3, gy), P(w, 0.3, gy)], fill=bg, width=max(1, lw // 2))


def pic_hall(d, w, c, bg):
    # building with columns
    d.polygon([P(w, -1.0, -0.45), P(w, 0, -1.0), P(w, 1.0, -0.45)], fill=c)
    d.rectangle([P(w, -0.95, -0.4), P(w, 0.95, -0.28)], fill=c)
    for i in range(4):
        x = -0.72 + i * 0.48
        d.rectangle([P(w, x - 0.1, -0.22), P(w, x + 0.1, 0.72)], fill=c)
    d.rectangle([P(w, -1.0, 0.78), P(w, 1.0, 0.95)], fill=c)


def pic_echo(d, w, c, bg):
    # speaker with sound waves
    d.rectangle([P(w, -0.95, -0.25), P(w, -0.6, 0.25)], fill=c)
    d.polygon([P(w, -0.6, -0.25), P(w, -0.2, -0.65), P(w, -0.2, 0.65), P(w, -0.6, 0.25)], fill=c)
    lw = int(w * 0.04)
    for r in (0.35, 0.65, 0.95):
        d.arc([P(w, -0.2 - r, -r), P(w, -0.2 + r, r)], -50, 50, fill=c, width=lw)


def pic_vocoder(d, w, c, bg):
    # keyboard with a wave above
    d.rounded_rectangle([P(w, -1.0, 0.05), P(w, 1.0, 0.95)], radius=int(w * 0.03), fill=c)
    for i in range(1, 7):
        x = -1.0 + i * 2.0 / 7
        d.line([P(w, x, 0.05), P(w, x, 0.95)], fill=bg, width=max(1, int(w * 0.012)))
    for i in (0, 1, 3, 4, 5):
        x = -1.0 + (i + 1) * 2.0 / 7
        d.rectangle([P(w, x - 0.1, 0.05), P(w, x + 0.1, 0.55)], fill=bg)
    pts = [P(w, -1.0 + t / 40 * 2.0, -0.45 + 0.35 * __import__("math").sin(t / 40 * 4 * 3.14159)) for t in range(41)]
    d.line(pts, fill=c, width=int(w * 0.04), joint="curve")


def pic_choir(d, w, c, bg):
    # three singers
    for x, y, r in ((-0.6, -0.15, 0.26), (0.6, -0.15, 0.26), (0.0, -0.45, 0.3)):
        d.ellipse([P(w, x - r, y - r), P(w, x + r, y + r)], fill=c)
        d.pieslice([P(w, x - r * 2.1, y + r * 1.25), P(w, x + r * 2.1, y + r * 5.6)], 180, 360, fill=c)
    d.ellipse([P(w, -0.36, -0.95), P(w, 0.36, -0.75)], outline=bg, width=0)


def pic_ghost(d, w, c, bg):
    # dome, wavy hem, eyes
    d.pieslice([P(w, -0.75, -1.0), P(w, 0.75, 0.5)], 180, 360, fill=c)
    d.rectangle([P(w, -0.75, -0.25), P(w, 0.75, 0.7)], fill=c)
    for i in range(3):
        x0 = -0.75 + i * 0.5
        d.pieslice([P(w, x0, 0.45), P(w, x0 + 0.5, 0.95)], 0, 180, fill=c)
    for i in range(1, 3):
        x0 = -0.75 + i * 0.5
        d.pieslice([P(w, x0 - 0.12, 0.55), P(w, x0 + 0.12, 0.85)], 180, 360, fill=bg)
    for ex in (-0.28, 0.28):
        d.ellipse([P(w, ex - 0.13, -0.45), P(w, ex + 0.13, -0.1)], fill=bg)
    d.ellipse([P(w, -0.12, 0.0), P(w, 0.12, 0.3)], fill=bg)


PICTOS = {"monster": pic_monster, "deep": pic_deep, "high": pic_high, "robot": pic_robot, "radio": pic_radio,
          "hall": pic_hall, "echo": pic_echo, "vocoder": pic_vocoder, "choir": pic_choir, "ghost": pic_ghost}


def label_fit(d, w, text, y=0.80):
    size = 0.2
    font = ImageFont.truetype(FONT, int(w * size))
    while d.textlength(text, font=font) > w * 0.86 and size > 0.08:
        size -= 0.01
        font = ImageFont.truetype(FONT, int(w * size))
    tw = d.textlength(text, font=font)
    d.text(((w - tw) / 2, w * y - w * size * 0.55), text, font=font, fill=WHITE)


def sign(d, w, which, cx=0.66, cy=0.38, size=0.36):
    """A bold plus or minus sign."""
    lw = w * size * 0.24
    half = w * size / 2
    d.rounded_rectangle([cx * w - half, cy * w - lw / 2, cx * w + half, cy * w + lw / 2], radius=int(lw / 3), fill=WHITE)
    if which == "+":
        d.rounded_rectangle([cx * w - lw / 2, cy * w - half, cx * w + lw / 2, cy * w + half], radius=int(lw / 3), fill=WHITE)


def label_small(d, w, text):
    font = ImageFont.truetype(FONT, int(w * 0.36))
    d.text((w * 0.52, w * 0.28), text, font=font, fill=WHITE)


def bubble(d, w, c, bg, cx=0.5, cy=0.38, size=0.64):
    """Speech bubble with a censored word."""
    u = w * size
    x0, x1 = cx * w - u / 2, cx * w + u / 2
    y0, y1 = cy * w - u * 0.31, cy * w + u * 0.27
    d.rounded_rectangle([x0, y0, x1, y1], radius=int(u * 0.13), fill=c)
    d.polygon([(cx * w - u * 0.26, y1 - 2), (cx * w - u * 0.02, y1 - 2), (cx * w - u * 0.27, y1 + u * 0.19)], fill=c)
    font = ImageFont.truetype(FONT, int(u * 0.31))
    d.text((cx * w, (y0 + y1) / 2), "#@!", font=font, fill=bg, anchor="mm")


def key(name, colors, draw):
    for size, suffix in ((72, ""), (144, "@2x")):
        img = canvas(size)
        background(img, colors)
        d = ImageDraw.Draw(img)
        draw(d, img.size[0])
        finish(img, size).save(os.path.join(OUT, name + suffix + ".png"))


def glyph(name, sizes, draw):
    for size, suffix in zip(sizes, ("", "@2x")):
        img = canvas(size)
        d = ImageDraw.Draw(img)
        draw(d, img.size[0])
        finish(img, size).save(os.path.join(OUT, name + suffix + ".png"))


def main():
    os.makedirs(OUT, exist_ok=True)

    # Keys
    key("mute_on", BLUE, lambda d, w: mic(d, w, 0.5, 0.47, 0.62))
    key("mute_off", RED, lambda d, w: (mic(d, w, 0.5, 0.47, 0.62), slash(d, w, WHITE, (160, 25, 25, 255))))
    key("ptt_idle", GREY, lambda d, w: (mic(d, w, 0.5, 0.36, 0.45), label(d, w, "PTT")))
    key("ptt_talk", GREEN, lambda d, w: (mic(d, w, 0.5, 0.36, 0.45), label(d, w, "PTT")))
    key("bleep_off", GREY, lambda d, w: (bubble(d, w, WHITE, GREY[1] + (255,)), label_fit(d, w, "Piep")))
    key("bleep_on", ORANGE, lambda d, w: (bubble(d, w, WHITE, ORANGE[1] + (255,)), label_fit(d, w, "Piep")))
    key("filter_on", BLUE, lambda d, w: waves(d, w, 0.5, 0.5, 0.7))
    key("filter_off", GREY, lambda d, w: (waves(d, w, 0.5, 0.5, 0.7, (190, 190, 195, 255)), slash(d, w, WHITE, (55, 58, 66, 255))))
    key("preset", BLUE, lambda d, w: sliders(d, w, 0.5, 0.5, 0.62))
    key("voicefx_on", PURPLE, lambda d, w: (mic(d, w, 0.5, 0.36, 0.45), label(d, w, "FX")))
    key("voicefx_off", GREY, lambda d, w: (mic(d, w, 0.5, 0.36, 0.45, (190, 190, 195, 255)), label(d, w, "FX")))

    # The app's voice tiles: the same pictures without the label.
    app_dir = os.path.join(ROOT, "app", "images")
    os.makedirs(app_dir, exist_ok=True)
    for vid, name in VOICES:
        for state, colors, ink in (("on", PURPLE, WHITE), ("off", GREY, (190, 190, 195, 255))):
            img = canvas(144)
            background(img, colors)
            d = ImageDraw.Draw(img)
            w = img.size[0]
            # centred and a bit larger than on the keys
            def P2(w, x, y, cx=0.5, cy=0.5, size=0.62):
                return (cx * w + x * size * w / 2, cy * w + y * size * w / 2)
            globals()["P_saved"] = globals()["P"]
            globals()["P"] = P2
            try:
                PICTOS[vid](d, w, ink, colors[0] + (255,))
            finally:
                globals()["P"] = globals()["P_saved"]
            finish(img, 144).save(os.path.join(app_dir, "voice_%s_%s.png" % (vid, state)))

    for vid, name in VOICES:
        key("voice_%s_on" % vid, PURPLE,
            lambda d, w, n=name, v=vid: (PICTOS[v](d, w, WHITE, PURPLE[0] + (255,)), label_fit(d, w, n)))
        key("voice_%s_off" % vid, GREY,
            lambda d, w, n=name, v=vid: (PICTOS[v](d, w, (190, 190, 195, 255), GREY[0] + (255,)), label_fit(d, w, n)))

    key("pitch_up", PURPLE, lambda d, w: (mic(d, w, 0.3, 0.38, 0.42), sign(d, w, "+")))
    key("pitch_down", PURPLE, lambda d, w: (mic(d, w, 0.3, 0.38, 0.42), sign(d, w, "-")))
    glyph("action_pitchup", (20, 40), lambda d, w: sign(d, w, "+", 0.5, 0.5, 0.9))
    glyph("action_pitchdown", (20, 40), lambda d, w: sign(d, w, "-", 0.5, 0.5, 0.9))

    # Action list icons (white on transparent) and category icon
    glyph("action_mute", (20, 40), lambda d, w: mic(d, w, 0.5, 0.47, 0.95))
    glyph("action_ptt", (20, 40), lambda d, w: mic(d, w, 0.5, 0.47, 0.95))
    glyph("action_bleep", (20, 40), lambda d, w: bubble(d, w, WHITE, (0, 0, 0, 0), 0.5, 0.47, 0.98))
    glyph("action_filter", (20, 40), lambda d, w: waves(d, w, 0.5, 0.5, 1.0))
    glyph("action_preset", (20, 40), lambda d, w: sliders(d, w, 0.5, 0.5, 0.95))
    glyph("action_voicefx", (20, 40), lambda d, w: (mic(d, w, 0.3, 0.47, 0.8), label_small(d, w, "FX")))
    glyph("category", (28, 56), lambda d, w: waves(d, w, 0.5, 0.5, 1.0))

    # Plugin icon: the app icon
    src = Image.open(os.path.join(ROOT, "app", "easynoise.ico"))
    src.size = (256, 256)
    src.load()
    src = src.convert("RGBA")
    src.save(os.path.join(OUT, "plugin.png"))
    src.resize((512, 512), Image.LANCZOS).save(os.path.join(OUT, "plugin@2x.png"))

    # Muted tray icon: the app icon in red.
    frames = []
    for size in (16, 24, 32, 48, 64, 256):
        ico = Image.open(os.path.join(ROOT, "app", "easynoise.ico"))
        ico.size = (size, size)
        ico.load()
        im = ico.convert("RGBA")
        px = im.load()
        for y in range(size):
            for x in range(size):
                r, g, b, a = px[x, y]
                if b > r + 30 and b > g:  # blue background -> red
                    px[x, y] = (b, int(g * 0.35), int(r * 0.35), a)
        frames.append(im)
    frames[-1].save(os.path.join(ROOT, "app", "easynoise_muted.ico"), sizes=[f.size for f in frames],
                    append_images=frames[:-1])


if __name__ == "__main__":
    main()
