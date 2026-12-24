"""Compare the finished board with docs/keyboard.md and the controller's firmware.

Reads the connections from the pads of the board itself, not from the scripts that made it.
"""

import re
from pathlib import Path

import pcbnew

from layout import KEYS, switches

ROOT = Path(__file__).resolve().parents[4]
board = pcbnew.LoadBoard("../keyboard-board.kicad_pcb")
pads, parts = {}, {}
for fp in board.GetFootprints():
    parts[fp.GetReference()] = fp
    for pad in fp.Pads():
        if pad.GetNumber():
            pads[fp.GetReference(), pad.GetNumber()] = pad.GetNetname()


def other_end(net, but):
    return [p for p, n in pads.items() if n == net and p not in but]


# Pins of the matrix: the table in the document, and the ports in the firmware
text = (ROOT / "docs/keyboard.md").read_text(encoding="utf-8")


def pins(what):
    out = []
    for cell in re.findall(rf"^\| ([\d, –]+) \|.*\| {what}", text, re.M):
        low, _, high = cell.partition("–")
        out += [str(n) for n in range(int(low), int(high) + 1)] if high else cell.split(", ")
    return out


ports = dict(zip(map(str, range(6, 14)), (f"PA{i}" for i in range(8))))
ports.update({"14": "PB0", "15": "PB1", "18": "PA8"}, **{str(26 + i): f"PB{3 + i}" for i in range(5)})
rows, columns = pins("rows"), pins("column")
source = (ROOT / "firmware/keyboard-controller/main.c").read_text(encoding="utf-8")
used = [f"P{port}{bit}" for port, bit in re.findall(r"\{P([AB]), 1 << (\d)\}", source)]
assert [ports[p] for p in rows] == [f"PA{i}" for i in range(8)], rows
assert [ports[p] for p in columns] == used and len(used) == 8, (columns, used)
row_nets = [pads["U1", p] for p in rows]
column_nets = [pads["U1", p] for p in columns]
assert len(set(row_nets + column_nets)) == 16

# Every key: row pin - switch - anode, cathode - column pin
found = {}
for n, key, _legend, x, y in switches():
    ref = f"SW{n}"
    assert pads[ref, "2"] == row_nets[key // 8], f"{ref}: wrong row"
    diodes = [p for p in other_end(pads[ref, "1"], ()) if p[0].startswith("D")]
    assert len(diodes) == 1 and diodes[0][1] == "2", f"{ref}: wants one anode, has {diodes}"
    assert pads[diodes[0][0], "1"] == column_nets[key % 8], f"{ref}: wrong column"
    at = parts[ref].GetPosition()
    assert abs(pcbnew.ToMM(at.x) - x) < .01 and abs(pcbnew.ToMM(at.y) - y) < .01, f"{ref}: wrong place"
    found.setdefault(key, []).append(ref)
    led, r = f"D{100 + n}", f"R{n}"
    assert pads[r, "1"] in ("+3V3", "/+3V3") and pads[r, "2"] == pads[led, "2"] and pads[led, "1"] == "/LIGHT_K", f"{led}: wrong light"
    assert len(other_end(pads[led, "2"], ())) == 2
assert sorted(found) == list(range(len(KEYS))) and len(found[38]) == 2

# The connectors, against the Main Board's own pads
main = pcbnew.LoadBoard("../../main-board/main-board.kicad_pcb")
theirs = {(fp.GetReference(), p.GetNumber()): p.GetNetname() for fp in main.GetFootprints() for p in fp.Pads()}
for a, b in ((("J1", "1"), ("J10", "1")), (("J2", "1"), ("J11", "1"))):
    assert pads[a].endswith("+3V3") and theirs[b] == "/+3V3_MCU", (a, b)
assert pads["J1", "2"] == theirs["J10", "2"] == "GND"
assert pads["J1", "3"] == pads["U1", "20"] and theirs["J10", "3"].endswith("USART2_TX")  # they talk, PA10 listens
assert pads["J1", "4"] == pads["U1", "19"] and theirs["J10", "4"].endswith("USART2_RX")
assert pads["J2", "2"] == "/LIGHT_K" and theirs["J11", "2"] == "/KBL_DRAIN"
print(f"{len(found)} keys, {len(parts)} parts: as in the document, connectors as on the Main Board")
