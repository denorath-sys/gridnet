# SPDX-License-Identifier: GPL-3.0-only
"""The Terminal's screens as pictures, with the dots that the display's driver has sent.

    make screens          writes them to docs/screens/

Needs Pillow.
"""
import sys
from pathlib import Path

from PIL import Image

SCALE = 2


def rgb(c: int) -> tuple[int, int, int]:
    """RRRGGGBB, as the display has it"""
    return (c >> 5) * 255 // 7, (c >> 2 & 7) * 255 // 7, (c & 3) * 85


def picture(data: bytes) -> Image.Image:
    image = Image.frombytes("P", (800, 480), data)
    image.putpalette([v for c in range(256) for v in rgb(c)])
    return image.resize((800 * SCALE, 480 * SCALE), Image.Resampling.NEAREST)


if __name__ == "__main__":
    source, target = Path(sys.argv[1]), Path(sys.argv[2])
    target.mkdir(parents=True, exist_ok=True)
    for path in sorted(source.glob("*.screen")):
        picture(path.read_bytes()).save(target / f"{path.stem}.png", optimize=True)
        print(target / f"{path.stem}.png")
