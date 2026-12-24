#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Writes src/display/font.h from the X Window System's font "10x20" (public domain).

    python3 firmware/tools/make_font.py 10x20-ISO8859-9.pcf.gz

The file is in Debian's and Ubuntu's package xfonts-base.
"""

import gzip
import pathlib
import struct
import sys

WIDTH, ROWS = 10, 19


def load(path):
    """{character: its 20 rows, bit 9 on the left}"""
    data = gzip.open(path).read()
    assert data[:4] == b"\1fcp"
    tables = {}
    for i in range(struct.unpack("<I", data[4:8])[0]):
        kind, _, _, offset = struct.unpack("<4I", data[8 + 16 * i:24 + 16 * i])
        tables[kind] = offset

    def table(kind):
        form, = struct.unpack("<I", data[tables[kind]:tables[kind] + 4])
        return form, ">" if form & 4 else "<", tables[kind] + 4

    form, end, at = table(4)  # metrics: left, right, width, ascent, descent
    assert form & 0x100
    count, = struct.unpack(end + "H", data[at:at + 2])
    metrics = [[b - 128 for b in data[at + 2 + 5 * i:at + 7 + 5 * i]] for i in range(count)]

    form, end, at = table(8)  # bitmaps
    assert form & 8
    pad = 1 << (form & 3)
    offsets = struct.unpack(f"{end}{count}I", data[at + 4:at + 4 + 4 * count])
    bitmaps = at + 4 + 4 * count + 16

    _, end, at = table(2)  # accelerators
    ascent, descent = struct.unpack(end + "2i", data[at + 8:at + 16])
    assert ascent + descent == 20

    _, end, at = table(32)  # encodings
    first, last, row, last_row, _ = struct.unpack(end + "5H", data[at:at + 10])
    assert row == last_row == 0
    glyphs = {}
    for c in range(first, last + 1):
        index, = struct.unpack(end + "H", data[at + 10 + 2 * (c - first):at + 12 + 2 * (c - first)])
        if index == 0xFFFF:
            continue
        left, right, width, up, down = metrics[index]
        assert width == WIDTH
        size = ((right - left + 7) // 8 + pad - 1) // pad * pad
        rows = [0] * 20
        for y in range(up + down):
            start = bitmaps + offsets[index] + y * size
            value = int.from_bytes(data[start:start + size], "big") >> (8 * size - (right - left)) if right > left else 0
            rows[ascent - up + y] = value << (WIDTH - right)
        glyphs[c] = rows
    return glyphs


def main():
    glyphs = load(sys.argv[1])
    # The cell has 19 rows and only this letter uses the first of 20. Its ring gets smaller.
    ring = glyphs[0xC5]
    assert [c for c in glyphs if c > 0x20 and glyphs[c][0]] == [0xC5] and ring[:4] == [0x78, 0xCC, 0xCC, 0x78]
    ring[1:4] = [0x78, 0xCC, 0x78]

    codes = [c for c in range(0x21, 0x100) if not 0x7F <= c <= 0xA0]
    index, rows = [], []
    for c in codes:
        # The columns 1 to 8. A few signs lose the edge of a stroke: # % & J _ and some more.
        columns = [r >> 1 & 0xFF for r in glyphs[c][1:]]
        new, before = 0, 0
        offset = len(rows)
        for y, r in enumerate(columns):
            if r != before:
                new |= 1 << y
                rows.append(r)
            before = r
        index.append(new | offset << ROWS)
    assert len(rows) < 1 << (32 - ROWS) and len(index) == 94 + 95

    def lines(values, digits, per_line):
        text = [f"0x{v:0{digits}X}," for v in values]
        return "\n".join("\t" + " ".join(text[i:i + per_line]) for i in range(0, len(text), per_line))

    out = pathlib.Path(__file__).parent.parent / "src/display/font.h"
    out.write_text(f"""/* SPDX-License-Identifier: GPL-3.0-only */
/* Made by tools/make_font.py from the font "10x20" of the X Window System, which is
 * in the public domain. Do not edit. */
#ifndef GRIDNET_FONT_H
#define GRIDNET_FONT_H

#include <stdint.h>

/* ISO 8859-9 from 0x21 to 0x7E and from 0xA1 to 0xFF. A bit for each of the 19 rows that
 * differs from the one above it, and from bit 19 on where those rows are in gn_font_rows. */
static const uint32_t gn_font_index[{len(index)}] = {{
{lines(index, 8, 8)}
}};

/* The columns 1 to 8 of 10, bit 7 on the left. */
static const uint8_t gn_font_rows[{len(rows)}] = {{
{lines(rows, 2, 16)}
}};

#endif
""")
    print(f"{4 * len(index) + len(rows)} bytes")


if __name__ == "__main__":
    main()
