# SPDX-License-Identifier: GPL-3.0-only
"""The keyboard as a picture, from the layout that stress_keyboard.c holds the driver to.

    make keyboard         writes docs/keyboard.png

Needs Pillow and the font DejaVu Sans.
"""
import re
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

UNIT, GAP, EDGE = 92, 8, 24
FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
NAMES = {"E": "Enter", "B": "Back\nspace", "T": "Tab", "X": "Esc", "L": "M1\nDay\nNight", "-": "M2\nDarker", "+": "M3\nBrighter",
         "K": "M4\nKeys'\nlight", "^": "↑", "v": "↓", "<": "←", ">": "→", ".": "", "`": "`"}

source = (Path(__file__).parent / "stress_keyboard.c").read_text()
rest = re.search(r'#define REST "(.*)"', source)[1]
table = source[source.index("layout[4] = {"):].split("};")[0]
layers = []
for text, tail in re.findall(r'^\t"(.*?[^\\])"( REST)?,$', table, re.M):
    text = re.sub(r"\\(.)", r"\1", text) + (rest if tail else "")
    layers.append([NAMES[c[1]] if len(c) == 2 else c for c in re.findall(r"`.|.", text)])
assert [len(layer) for layer in layers] == [64] * 4

places = [(x, 0, 1) for x in range(12)] + [(x, 1, 1) for x in range(12)] + [(x, 2, 1) for x in range(12)]
places += [(0, 3, 1.5), (1.5, 3, 1.5), (3, 3, 4), (7, 3, 1)]
places += [(12.4 + x, -1, 1) for x in range(4)] + [(12.4 + x, y, 1) for y in range(4) for x in range(4)]
places += [(10, 3, 1), (9, 3, 1), (8, 3, 1), (11, 3, 1)]

image = Image.new("RGB", (int(16.4 * UNIT) + 2 * EDGE, 5 * UNIT + 2 * EDGE), (24, 24, 24))
draw = ImageDraw.Draw(image)


def text(x, y, what, size, colour, anchor="mm"):
    kind = {"align": "center"} if "\n" in what else {}
    draw.text((x, y), what, colour, ImageFont.truetype(FONT, size), anchor, **kind)


for key, (column, row, width) in enumerate(places):
    x, y = EDGE + column * UNIT, EDGE + (row + 1) * UNIT
    draw.rounded_rectangle((x, y, x + width * UNIT - GAP, y + UNIT - GAP), 8, (48, 48, 48))
    plain, shift, fn, both = (layer[key] for layer in layers)
    middle = x + (width * UNIT - GAP) / 2
    if key in (24, 37, 38):
        text(middle, y + 42, {24: "Shift", 37: "Fn", 38: ""}[key], 20, (255, 182, 0))
    elif len(plain) > 1:
        text(middle, y + 42, plain, 18, (230, 230, 230))
    elif key >= 60:
        text(middle, y + 42, plain, 34, (230, 230, 230))
    elif plain.isalpha():
        text(x + 12, y + 32, shift, 34, (230, 230, 230), "lm")
    else:
        text(x + 12, y + 32, plain, 34, (230, 230, 230), "lm")
        if shift != plain:
            text(x + 50, y + 32, shift, 34, (230, 230, 230), "lm")
    if fn != plain:
        text(x + 12, y + 66, fn, 24, (255, 182, 0), "lm")
    if both != fn:
        text(x + 72, y + 66, both, 24, (120, 170, 255), "rm")
image.save(sys.argv[1], optimize=True)
