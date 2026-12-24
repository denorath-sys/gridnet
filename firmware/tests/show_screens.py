# SPDX-License-Identifier: GPL-3.0-only
"""The Terminal's screens as pictures, as they may look on the 800x480 display.

    make screens          writes them to docs/screens/

Needs Pillow and the font DejaVu Sans Mono. The display has a font of its own, so the
letters will look different there; what stands where will not.
"""
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

WIDTH, HEIGHT = 80, 25
CELL_W, CELL_H, SCALE = 10, 19, 2
FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"


def rgb(c: int) -> tuple[int, int, int]:
    """RRRGGGBB, as the display has it"""
    return (c >> 5) * 255 // 7, (c >> 2 & 7) * 255 // 7, (c & 3) * 85


def picture(data: bytes) -> Image.Image:
    cells, looks = data[: WIDTH * HEIGHT], data[WIDTH * HEIGHT : 2 * WIDTH * HEIGHT]
    cursor = data[2 * WIDTH * HEIGHT :][:2]
    back, *ink = (rgb(c) for c in data[2 * WIDTH * HEIGHT + 2 :])
    ink.append(back)  # inverse
    font = ImageFont.truetype(FONT, 16 * SCALE)
    image = Image.new("RGB", (800 * SCALE, 480 * SCALE), back)
    draw = ImageDraw.Draw(image)
    w, h = CELL_W * SCALE, CELL_H * SCALE
    top = (480 * SCALE - HEIGHT * h) // 2
    for i, (cell, look) in enumerate(zip(cells, looks)):
        x, y = i % WIDTH * w, top + i // WIDTH * h
        look &= 3
        if look == 3:
            draw.rectangle((x, y, x + w - 1, y + h - 1), ink[0])
        draw.text((x + w / 2, y + h * 0.76), bytes([cell]).decode("iso8859-9"), ink[look], font, anchor="ms")
    if cursor[0] < WIDTH:
        x, y = cursor[0] * w, top + cursor[1] * h
        draw.rectangle((x, y + h - 6, x + w - 1, y + h - 2), ink[2])
    return image


if __name__ == "__main__":
    source, target = Path(sys.argv[1]), Path(sys.argv[2])
    target.mkdir(parents=True, exist_ok=True)
    for path in sorted(source.glob("*.screen")):
        picture(path.read_bytes()).quantize(16).save(target / f"{path.stem}.png", optimize=True)
        print(target / f"{path.stem}.png")
