"""Makes the artwork of the installers from the brand files. The results are in the
repository, so this only runs again when the brand changes.

- installer/windows/Wordmark.h      the FLINCH wordmark as outlines
- installer/windows/Flinch.ico      the icon of the setup
- installer/windows/fonts/*.ttf     Inter, cut down to the Latin letters
- installer/macos/hero.png          the wordmark flinching (animated PNG), only when the path
                                    of FlinchSetupPreview.exe is given: Flinch itself moves it

The fonts are looked up as in banner_art.py. Needs Pillow, numpy and fonttools.
"""
import glob
import os
import subprocess
import sys
import tempfile

from PIL import Image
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
    width, top, bottom = 640, 46, 202  # of the setup window: the part with the wordmark
    scale = 1.3125                     # twice the 420 points it takes in the Mac installer
    with tempfile.TemporaryDirectory() as folder:
        subprocess.run([os.path.abspath(program), "--logo", folder, str(scale)], check=True)
        files = sorted(glob.glob(os.path.join(folder, "*.png")))[::2]  # 30 a second are enough
        box = (0, round(top * scale), round(width * scale), round(bottom * scale))
        frames = [Image.open(f).convert("RGB").crop(box) for f in files]
    # Equal frames in a row become one that lasts longer; the still word closes the loop.
    kept, times = [], []
    for frame in frames:
        if kept and frame.tobytes() == kept[-1].tobytes():
            times[-1] += 33
        else:
            kept.append(frame)
            times.append(33)
    times[-1] += 3500
    kept[0].save(path, save_all=True, append_images=kept[1:], duration=times, loop=0, optimize=True)
    print(f"{path}: {len(kept)} frames, {os.path.getsize(path) // 1024} KB")


def main():
    fonts = os.path.join(WINDOWS, "fonts")
    os.makedirs(fonts, exist_ok=True)
    write_wordmark(os.path.join(WINDOWS, "Wordmark.h"))
    for name in ("Inter-Regular.ttf", "Inter-SemiBold.ttf"):
        write_font(name, fonts)
    banner_art.icon(256).save(os.path.join(WINDOWS, "Flinch.ico"),
                              sizes=[(s, s) for s in (16, 20, 24, 32, 40, 48, 64, 128, 256)])
    if len(sys.argv) > 1:
        write_hero(sys.argv[1], os.path.join(banner_art.ROOT, "installer", "macos", "hero.png"))


if __name__ == "__main__":
    main()
