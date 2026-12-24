"""Write ../keyboard-board.kicad_pcb: keys and lights on top, everything else underneath.

    build_pcb.py          places the parts
    build_pcb.py --dsn F  writes F for the autorouter
    build_pcb.py --pour   pours the ground when the tracks are there

The netlist has to be in /tmp/keyboard-board.net, see route.sh.
"""

import json
import sys

import pcbnew

import common
from layout import BOARD_H, BOARD_W, switches

main = common.main_board_pcb()
main.BOARD_W, main.BOARD_H = BOARD_W, BOARD_H
mm = main.mm
BOARD, PROJECT = "../keyboard-board.kicad_pcb", "../keyboard-board.kicad_pro"
LIBS = {"gridnet_footprints": "../gridnet_footprints.pretty"}

# Free of keys: the strip above the letters, 216 x 17 mm. ref: x, y, rotation
BOTTOM = {
    "U1": (150, 8.5, 0), "C1": (156.5, 4, 90), "C2": (143.3, 13.5, 90), "C3": (143.3, 3.5, 90), "C4": (160, 4, 90),
    "C5": (141, 9, 90), "R66": (159, 13.5, 90), "R67": (140.3, 3.5, 90),
    "J1": (84, 8.5, 90), "J2": (100, 8.5, 90), "J3": (118, 8.5, 90),
}
HOLES = [(4, 4), (68, 4), (175, 4), (212, 4), (27, 76.5), (90, 76.5), (121.5, 76.5), (218, 34), (218, 68)]


def set_net(fp, nets, pins):
    for pad in fp.Pads():
        name = pins.get((fp.GetReference(), pad.GetNumber()))
        if name:
            pad.SetNet(nets[name])


def small_text(field, x, y, layer, size=0.8):
    field.SetTextSize(pcbnew.VECTOR2I(mm(size), mm(size)))
    field.SetTextThickness(mm(0.12))
    field.SetTextAngleDegrees(0)
    field.SetLayer(layer)
    field.SetMirrored(layer == pcbnew.B_SilkS)
    field.SetPosition(pcbnew.VECTOR2I(mm(x), mm(y)))


def place():
    comps, net_nodes = main.parse_netlist("/tmp/keyboard-board.net")
    board = pcbnew.CreateEmptyBoard()
    main.apply_stackup(board)
    main.add_board_outline(board)
    nets, pins = {}, {}
    for name, nodes in net_nodes.items():
        nets[name] = pcbnew.NETINFO_ITEM(board, name)
        board.Add(nets[name])
        pins.update({node: name for node in nodes})

    left = dict(comps)

    def add(ref, x, y, rotation, bottom):
        info = left.pop(ref)
        lib, name = info.footprint.split(":")
        fp = pcbnew.FootprintLoad(LIBS.get(lib, f"{main.FOOTPRINT_DIR}/{lib}.pretty"), name)
        fp.SetReference(ref)
        fp.SetValue(info.value)
        fp.SetFPIDAsString(info.footprint)
        board.Add(fp)
        fp.SetPosition(pcbnew.VECTOR2I(mm(x), mm(y)))
        if bottom:
            fp.Flip(fp.GetPosition(), pcbnew.FLIP_DIRECTION_LEFT_RIGHT)
        fp.SetOrientationDegrees(rotation)
        set_net(fp, nets, pins)
        return fp

    def pad_x(fp, number):
        return pcbnew.ToMM(next(p for p in fp.Pads() if p.GetNumber() == number).GetPosition().x)

    for number, _key, _legend, x, y in switches():
        sw = add(f"SW{number}", x, y, 0, False)
        small_text(sw.Reference(), x + 4.9, y - 3.2, pcbnew.F_SilkS)
        led = add(f"D{100 + number}", x, y - 4.8, 0, False)
        small_text(led.Reference(), x - 4.9, y - 3.2, pcbnew.F_SilkS)
        assert pad_x(led, "2") > x, "the anode has to be next to the resistor"
        r = add(f"R{number}", x + 4.6, y - 4.8, 0, True)
        if pad_x(r, "2") > pad_x(r, "1"):
            r.SetOrientationDegrees(180)
        small_text(r.Reference(), x + 4.6, y - 6.3, pcbnew.B_SilkS)
        if number <= 64:
            d = add(f"D{number}", x + 4.3, y + 5.9, 0, True)
            if pad_x(d, "2") > pad_x(d, "1"):
                d.SetOrientationDegrees(180)
            assert pad_x(d, "2") < pad_x(d, "1")
            small_text(d.Reference(), x + 4.3, y + 7.6, pcbnew.B_SilkS)
    for ref, (x, y, rotation) in BOTTOM.items():
        fp = add(ref, x, y, rotation, True)
        box = dict(main.courtyard_boxes(board))[ref]  # x, y are the middle of the part, not pin 1
        centre = box.GetCenter()
        at = fp.GetPosition()
        fp.SetPosition(pcbnew.VECTOR2I(at.x + mm(x) - centre.x, at.y + mm(y) - centre.y))
    for i, (x, y) in enumerate(HOLES):
        hole = add(f"H{i + 1}", x, y, 0, False)
        hole.Reference().SetVisible(False)
        hole.SetExcludedFromBOM(False)  # as in the schematic
    assert not left, f"not placed: {sorted(left)}"

    def label(what, x, y, size=1.0):
        t = pcbnew.PCB_TEXT(board)
        t.SetText(what)
        t.SetLayer(pcbnew.B_SilkS)
        t.SetMirrored(True)
        t.SetTextSize(pcbnew.VECTOR2I(mm(size), mm(size)))
        t.SetTextThickness(mm(0.15))
        t.SetPosition(pcbnew.VECTOR2I(mm(x), mm(y)))
        board.Add(t)

    for ref, names in (("J1", ("3V3", "GND", "RX", "TX")), ("J2", ("3V3", "LIGHT")), ("J3", ("3V3", "GND", "DIO", "CLK", "RST"))):
        fp = board.FindFootprintByReference(ref)
        for pad in fp.Pads():
            p = pad.GetPosition()
            label(names[int(pad.GetNumber()) - 1], pcbnew.ToMM(p.x), 11.6 if int(pad.GetNumber()) % 2 else 13, 0.8)
        small_text(fp.Reference(), BOTTOM[ref][0], 5.6, pcbnew.B_SilkS, 1.0)
    label("GRIDNET keyboard board", 30, 5, 1.5)
    label("CERN-OHL-W-2.0", 30, 8, 1.0)
    board.Save(BOARD)
    print(f"placed {len(comps)} parts, {len(nets)} nets")


def write_project():
    """The Main Board's settings, with the widths of this board"""
    project = json.load(open(main.PROJECT_PATH.replace("..", "../../main-board")))
    project["meta"]["filename"] = "keyboard-board.kicad_pro"
    project["sheets"] = []
    settings = project["net_settings"]
    default = next(c for c in settings["classes"] if c["name"] == "Default")
    power = dict(default, name="Power", track_width=0.4, priority=1)
    settings["classes"] = [default, power]
    settings["netclass_patterns"] = [{"netclass": "Power", "pattern": net} for net in ("+3V3", "/+3V3", "/LIGHT_K")]
    with open(PROJECT, "w", encoding="utf-8") as f:
        json.dump(project, f, indent=2)
        f.write("\n")


def export(path):
    """For the autorouter, with an outline 0.3 mm smaller: it comes closer to the edge than the rule allows"""
    board = pcbnew.LoadBoard(BOARD)
    for shape in board.GetDrawings():
        if shape.GetLayer() == pcbnew.Edge_Cuts:
            for get, set_ in ((shape.GetStart, shape.SetStart), (shape.GetEnd, shape.SetEnd)):
                at = get()
                set_(pcbnew.VECTOR2I(min(max(at.x, mm(0.3)), mm(BOARD_W - 0.3)), min(max(at.y, mm(0.3)), mm(BOARD_H - 0.3))))
    if not pcbnew.ExportSpecctraDSN(board, path):
        raise SystemExit("no DSN written")


if __name__ == "__main__":
    if "--dsn" in sys.argv:
        export(sys.argv[-1])
    elif "--pour" in sys.argv:
        main.pour_ground(BOARD)
    else:
        place()
        write_project()
