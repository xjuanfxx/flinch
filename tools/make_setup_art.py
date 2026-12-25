"""Makes the artwork of the installers from the brand files. The results are in the
repository, so this only runs again when the brand changes.

- installer/windows/Wordmark.h      the FLINCH wordmark as outlines
- installer/windows/Flinch.ico      the icon of the setup
- installer/windows/fonts/*.ttf     Inter, cut down to the Latin letters
- installer/macos/background-*.png  what is behind the Mac installer, light and dark
- installer/macos/hero.png          the wordmark in the middle of a twitch, only when the path
                                    of FlinchSetupPreview.exe is given: Flinch itself draws it

The fonts are looked up as in banner_art.py. Needs Pillow, numpy and fonttools.
"""
import glob
import math
import os
import subprocess
import sys
import tempfile

import numpy as np
from PIL import Image, ImageDraw
from fontTools import subset
from fontTools.pens.basePen import decomposeQuadraticSegment
from fontTools.pens.recordingPen import DecomposingRecordingPen
from fontTools.ttLib import TTFont

import banner_art

WINDOWS = os.path.join(banner_art.ROOT, "installer", "windows")
WORD = "FLINCH"


def outlines():
    """Commands (letter, x1, y1, x2, y2) of the wordmark: 1 is the height of the capitals,
    y points down and the letters lean forward as in the banner."""
    font = TTFont(banner_art.font("Inter-Black.ttf", 10).path)
    glyphs, cmap = font.getGlyphSet(), font.getBestCmap()
    cap = font["OS/2"].sCapHeight
    tracking = 6 / banner_art.WORD_SIZE * font["head"].unitsPerEm
    out, left = [], 0

    def place(p):
        x, y = (left + p[0]) / cap, p[1] / cap
        return x + y * banner_art.SLANT, 1 - y

    for letter in WORD:
        name = cmap[ord(letter)]
        pen = DecomposingRecordingPen(glyphs)
        glyphs[name].draw(pen)
        for op, args in pen.value:
            if op in ("moveTo", "lineTo"):
                out.append(("M" if op == "moveTo" else "L", *place(args[0]), 0, 0))
            elif op == "qCurveTo":
                for control, end in decomposeQuadraticSegment(args):
                    out.append(("Q", *place(control), *place(end)))
            elif op == "closePath":
                out.append(("Z", 0, 0, 0, 0))
            else:
                raise SystemExit(f"unexpected outline command {op}")
        left += glyphs[name].width + tracking
    return out


def write_wordmark(path):
    commands = outlines()
    points = [p for c in commands for p in ((c[1], c[2]),) + (((c[3], c[4]),) if c[0] == "Q" else ()) if c[0] != "Z"]
    x0, x1 = min(p[0] for p in points), max(p[0] for p in points)
    with open(path, "w", newline="\n") as f:
        f.write("// Made by tools/make_setup_art.py: FLINCH in Inter Black (SIL Open Font License).\n"
                "// 1 is the height of the capitals; y points down.\n#pragma once\n\n"
                "namespace flinch::setup {\n\n"
                "struct Stroke {\n    char op;  // Move, Line, Quadratic (control, end), Z closes\n"
                "    float x1, y1, x2, y2;\n};\n\n"
                f"constexpr float kWordmarkWidth = {x1 - x0:.4f}f;\n"
                "// The band that is out of place, and by how much.\n"
                f"constexpr float kSliceTop = {banner_art.SLICE[0]}f, kSliceBottom = {banner_art.SLICE[1]}f;\n"
                f"constexpr float kSliceShift = {banner_art.SLICE_SHIFT / 240:.4f}f, "
                f"kSliceSplit = {banner_art.SPLIT / 240:.4f}f;\n\n"
                "constexpr Stroke kWordmark[] = {\n")
        for op, a, b, c, d in commands:
            shift = 0 if op == "Z" else x0
            f.write(f"    {{'{op}', {a - shift:.4f}f, {b:.4f}f, {c - (shift if op == 'Q' else 0):.4f}f, {d:.4f}f}},\n")
        f.write("};\n\n}  // namespace flinch::setup\n")


def write_font(name, folder):
    options = subset.Options()
    options.layout_features = ["kern", "mark", "mkmk", "ccmp", "tnum"]
    options.hinting = False
    font = subset.load_font(banner_art.font(name, 10).path, options)
    cut = subset.Subsetter(options)
    # Latin with accents: Windows writes its errors in the language of the user.
    cut.populate(unicodes=[*range(0x20, 0x7F), *range(0xA0, 0x180), 0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2026])
    cut.subset(font)
    path = os.path.join(folder, name)
    subset.save_font(font, path, options)
    print(f"{path}: {os.path.getsize(path) // 1024} KB")


def write_hero(program, path):
    """The wordmark at the peak of a twitch. A still: the Mac installer does not play animations."""
    width, top, bottom = 640, 46, 201  # of the setup window: the part with the wordmark
    scale = 1.2                        # twice the 384 points it has in the installer
    with tempfile.TemporaryDirectory() as folder:
        subprocess.run([os.path.abspath(program), "--logo", folder, str(scale)], check=True)
        frames = []
        for f in sorted(glob.glob(os.path.join(folder, "*.png"))):
            box = (0, round(top * scale), round(width * scale), round(bottom * scale))
            frames.append(np.asarray(Image.open(f).convert("RGB").crop(box)).astype(np.int16))
    # The one with the most color on its edges.
    peak = max(frames, key=lambda f: float((f.max(axis=2) - f.min(axis=2) > 90).sum()))
    hero = Image.fromarray(peak.astype(np.uint8))
    mask = Image.new("L", (hero.width * 4, hero.height * 4), 0)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, mask.width - 1, mask.height - 1), 12 * 4, fill=255)
    hero.putalpha(mask.resize(hero.size, Image.LANCZOS))
    hero.save(path, dpi=(144, 144), optimize=True)
    print(f"{path}: {os.path.getsize(path) // 1024} KB")


def write_mac_background(path, dark):
    """What is behind the Mac installer: the trace of the Windows setup, whose keyframe is one
    more in the column of steps, and the author in the corner. In points of its window."""
    width, height, scale, fine = 620, 418, 2, 4
    line_y, key_x, unit, tall = 330, 23.5, 13, 58
    base = np.array(banner_art.INK if dark else (247, 245, 240), float)
    glow = np.array((30, 20, 74) if dark else (-22, -30, 4), float)
    y, x = np.mgrid[0:height * scale, 0:width * scale] / scale
    amount = np.exp(-(((x - 70) / 260) ** 2 + ((y - line_y) / 190) ** 2))[..., None]
    rng = np.random.default_rng(1)  # dithered, or the glow shows bands
    pixels = np.floor(np.clip(base + glow * amount + rng.random((height * scale, width * scale, 1)), 0, 255))
    image = Image.fromarray(pixels.astype(np.uint8))

    big = Image.new("RGBA", (width * scale * fine, height * scale * fine))
    draw, k = ImageDraw.Draw(big), scale * fine
    quiet = (*(banner_art.CREAM if dark else banner_art.INK), 70)
    strong = (*banner_art.LIME, 255) if dark else (*banner_art.VIOLET, 255)
    center = key_x + 12 + 3 * unit

    def bump(v):
        return math.exp(-v * v)

    def beat(d):
        return bump(d * 1.5) - 0.44 * bump((d - 1.3) * 1.7) + 0.12 * bump((d - 2.6) * 1.6)

    draw.line((0, line_y * k, key_x * k, line_y * k), quiet, round(1.5 * k))
    draw.line(((center + 4.3 * unit) * k, line_y * k, width * k, line_y * k), quiet, round(1.5 * k))
    points = [(center + d / 100 * unit, line_y - beat(d / 100) * tall) for d in range(-300, 431)]
    draw.line([(px * k, py * k) for px, py in points], strong, round(2.5 * k), joint="curve")
    for r, fill in ((11, (0, 0, 0, 0)), (7, strong)):
        draw.polygon([((key_x + dx * r) * k, (line_y + dy * r) * k) for dx, dy in ((0, -1), (1, 0), (0, 1), (-1, 0))], fill)
    draw.text((20 * k, 396 * k), "xjuanfxx", (*(banner_art.CREAM if dark else banner_art.INK), 120),
              banner_art.font("Inter-Regular.ttf", 12 * k), anchor="ls")
    art = big.resize(image.size, Image.LANCZOS)
    image.paste(art, (0, 0), art)
    image.save(path, dpi=(144, 144), optimize=True)
    print(f"{path}: {os.path.getsize(path) // 1024} KB")


def main():
    fonts = os.path.join(WINDOWS, "fonts")
    os.makedirs(fonts, exist_ok=True)
    write_wordmark(os.path.join(WINDOWS, "Wordmark.h"))
    for name in ("Inter-Regular.ttf", "Inter-SemiBold.ttf"):
        write_font(name, fonts)
    banner_art.icon(256).save(os.path.join(WINDOWS, "Flinch.ico"),
                              sizes=[(s, s) for s in (16, 20, 24, 32, 40, 48, 64, 128, 256)])
    mac = os.path.join(banner_art.ROOT, "installer", "macos")
    write_mac_background(os.path.join(mac, "background-light.png"), dark=False)
    write_mac_background(os.path.join(mac, "background-dark.png"), dark=True)
    if len(sys.argv) > 1:
        write_hero(sys.argv[1], os.path.join(mac, "hero.png"))


if __name__ == "__main__":
    main()
