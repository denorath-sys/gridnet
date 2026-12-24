"""Where the keys are, and which one has which number.

The numbers are those of docs/keyboard.md: 8 x row + column of the matrix. The
places are the ones in firmware/tests/show_keyboard.py, which draws docs/keyboard.png;
`main` compares the two.
"""

from __future__ import annotations

PITCH_X, PITCH_Y = 18.0, 17.0  # mm, what caps for the PG1350 are made for
GAP = 4.0  # mm, between the letters and the block on the right
BOARD_W = 16 * PITCH_X + GAP
BOARD_H = 5 * PITCH_Y

# key number -> (column, row, width), in key widths. Row -1 is the one of M1 to M4.
KEYS = [(x, y, 1) for y in range(3) for x in range(12)]
KEYS += [(0, 3, 1.5), (1.5, 3, 1.5), (3, 3, 4), (7, 3, 1)]
KEYS += [(12 + x, -1, 1) for x in range(4)] + [(12 + x, y, 1) for y in range(4) for x in range(4)]
KEYS += [(10, 3, 1), (9, 3, 1), (8, 3, 1), (11, 3, 1)]
SPACE = 38

LEGENDS = ["Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "G_BREVE", "U_UML", "A", "S", "D", "F", "G", "H", "J", "K", "L", "S_CED",
           "I_DOT", "ENTER", "SHIFT", "Z", "X", "C", "V", "B", "N", "M", "O_UML", "C_CED", "DOT", "BACKSPACE", "ESC", "FN", "SPACE", "TAB",
           "M1", "M2", "M3", "M4", "N7", "N8", "N9", "SLASH", "N4", "N5", "N6", "STAR", "N1", "N2", "N3", "MINUS", "N0", "NDOT",
           "NENTER", "PLUS", "UP", "DOWN", "LEFT", "RIGHT"]
assert len(KEYS) == len(LEGENDS) == 64


def switches():
    """[(number of the part, key number, legend, x, y)]. The space bar is four keys wide and
    has two switches, side by side in the matrix, one key left and right of its middle."""
    out = []
    for key, (column, row, width) in enumerate(KEYS):
        x = (column + width / 2) * PITCH_X + (GAP if column >= 12 else 0)
        y = (row + 1.5) * PITCH_Y
        if key == SPACE:
            out += [(key + 1, key, "SPACE", x - PITCH_X, y), (65, key, "SPACE", x + PITCH_X, y)]
        else:
            out.append((key + 1, key, LEGENDS[key], x, y))
    return sorted(out)


if __name__ == "__main__":
    import re
    from pathlib import Path

    source = (Path(__file__).parents[4] / "firmware/tests/show_keyboard.py").read_text()
    places = {}
    exec("\n".join(re.findall(r"^places \+?= .*$", source, re.M)), places)
    drawn = [(round(x - .4) if x >= 12 else x, y, w) for x, y, w in places["places"]]
    assert drawn == KEYS, "not the keys of docs/keyboard.png"
    print("the keys are those of docs/keyboard.png")
