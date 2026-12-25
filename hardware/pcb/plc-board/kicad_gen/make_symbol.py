"""Build a custom KiCad symbol as valid KiCad 9 S-expression text, for parts
that don't exist in KiCad's bundled libraries: a rectangle, or other lines, with
pins where the drawing in layout.py wants them. The pins are grouped by what
they do and not by their numbers, so that a person can read the schematic.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import List, Tuple

U = 1.27  # as in schematic.py; pins have to stand on whole steps

ELECTRICAL_TYPES = {
    "in": "input",
    "out": "output",
    "bidi": "bidirectional",
    "pwr": "power_in",
    "pas": "passive",
    "nc": "no_connect",
}


@dataclass
class Pin:
    number: str  # or several, "1 2 11": pins of one net, drawn as one
    name: str
    etype: str  # key into ELECTRICAL_TYPES
    side: str  # "left", "right", "top" or "bottom"
    place: int  # steps along that side from the symbol's middle, down or right


def _pins(pin: Pin, box: Tuple[int, int, int, int]) -> str:
    left, top, right, bottom = box
    x, y, rotation = {
        "left": (left - 2, pin.place, 0),
        "right": (right + 2, pin.place, 180),
        "top": (pin.place, top - 2, 270),
        "bottom": (pin.place, bottom + 2, 90),
    }[pin.side]
    out = ""
    for i, number in enumerate(pin.number.split()):
        # The others of a stack are at the same place, unseen. They are
        # "passive", as in KiCad's own libraries: an unseen supply pin would
        # be a global name.
        etype = ELECTRICAL_TYPES["pas" if i else pin.etype]
        hide = "\t\t\t\t(hide yes)\n" if i else ""
        out += (
            f"\t\t\t(pin {etype} line\n"
            f"\t\t\t\t(at {x * U:.2f} {-y * U:.2f} {rotation})\n"
            f"\t\t\t\t(length 2.54)\n{hide}"
            f'\t\t\t\t(name "{pin.name}"\n\t\t\t\t\t(effects (font (size 1.27 1.27)))\n\t\t\t\t)\n'
            f'\t\t\t\t(number "{number}"\n\t\t\t\t\t(effects (font (size 1.27 1.27)))\n\t\t\t\t)\n'
            f"\t\t\t)\n"
        )
    return out


def rectangle(box: Tuple[int, int, int, int]) -> str:
    left, top, right, bottom = (v * U for v in box)
    return (
        f"\t\t\t(rectangle\n\t\t\t\t(start {left:.2f} {-top:.2f})\n\t\t\t\t(end {right:.2f} {-bottom:.2f})\n"
        f"\t\t\t\t(stroke (width 0.254) (type default))\n\t\t\t\t(fill (type background))\n\t\t\t)\n"
    )


def line(*points: Tuple[float, float]) -> str:
    xy = " ".join(f"(xy {x * U:.3f} {-y * U:.3f})" for x, y in points)
    return f"\t\t\t(polyline\n\t\t\t\t(pts {xy})\n\t\t\t\t(stroke (width 0.254) (type default))\n\t\t\t\t(fill (type none))\n\t\t\t)\n"


def arc(start: Tuple[float, float], mid: Tuple[float, float], end: Tuple[float, float]) -> str:
    a, b, c = (f"{x * U:.3f} {-y * U:.3f}" for x, y in (start, mid, end))
    return (
        f"\t\t\t(arc\n\t\t\t\t(start {a})\n\t\t\t\t(mid {b})\n\t\t\t\t(end {c})\n"
        f"\t\t\t\t(stroke (width 0.254) (type default))\n\t\t\t\t(fill (type none))\n\t\t\t)\n"
    )


def build_symbol(
    name: str,
    reference: str,
    footprint: str,
    box: Tuple[int, int, int, int],
    pins: List[Pin],
    description: str,
    datasheet: str = "~",
    body: str = "",
    hide_names: bool = False,
) -> str:
    """box: left, top, right, bottom in steps of 1.27mm, y downwards."""
    hidden = {"Footprint": footprint, "Datasheet": datasheet, "Description": f"{description} — CUSTOM SYMBOL"}
    props = (
        f'\t\t(property "Reference" "{reference}"\n\t\t\t(at 0 {(-box[1] + 5) * U:.2f} 0)\n'
        f"\t\t\t(effects (font (size 1.27 1.27)))\n\t\t)\n"
        f'\t\t(property "Value" "{name}"\n\t\t\t(at 0 {(-box[1] + 3) * U:.2f} 0)\n'
        f"\t\t\t(effects (font (size 1.27 1.27)))\n\t\t)\n"
    ) + "".join(
        f'\t\t(property "{k}" "{v}"\n\t\t\t(at 0 0 0)\n\t\t\t(effects (font (size 1.27 1.27)) (hide yes))\n\t\t)\n'
        for k, v in hidden.items()
    )
    names = "\t\t(pin_names (offset 1.016) (hide yes))\n" if hide_names else ""
    return (
        f'\t(symbol "{name}"\n{names}'
        f"\t\t(exclude_from_sim no)\n\t\t(in_bom yes)\n\t\t(on_board yes)\n"
        f"{props}"
        f'\t\t(symbol "{name}_0_1"\n{body or rectangle(box)}\t\t)\n'
        f'\t\t(symbol "{name}_1_1"\n{"".join(_pins(p, box) for p in pins)}\t\t)\n'
        f"\t)\n"
    )
