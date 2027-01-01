#!/usr/bin/env python3
"""The Adapter's case: a deep base and a lid, both for a 3D printer.

    pip install cadquery trimesh manifold3d
    python3 build_case.py          # checks, then writes base/lid .step and .stl

The case is what protects people from the mains (docs/electrical-safety.md), so the script
refuses to write anything if one of its checks fails.

Positions come from ../../pcb/plc-board/plc-board.kicad_pcb, so the case follows the board.
Coordinates: millimetres, x and y of the board (y turned round), z = 0 at the board's lower face.
"""
import math
import pathlib
import re
import sys

import cadquery as cq
import trimesh

HERE = pathlib.Path(__file__).resolve().parent
PCB = HERE / "../../pcb/plc-board/plc-board.kicad_pcb"

BOARD_W, BOARD_H, BOARD_T = 100.0, 92.0, 1.6
GAP = 1.0            # board edge to wall
WALL = 3.0           # everywhere but at the windows
WINDOW = 1.2         # lid above the lights. Solid plastic, no opening
BELOW = 6.0          # board to floor; the longest pin sticks out 3.3
ABOVE = 37.0         # board's upper face to lid
LIP = 4.5            # how far the lid reaches into the base
LIP_T = 2.0
FIT = 0.25           # between lip and wall, on each side
POST = 7.0           # diameter of what carries the board
PRESS = 6.0          # and of what holds it down
PIN = 2.8            # goes through the 3.2 mm holes
HOLD = 0.3           # play of the board between the posts

GLAND_Y, GLAND_Z = 39.0, BOARD_T + 20.0
GLAND_HOLE = 16.4    # M16 x 1.5
GLAND_NUT = 25.0     # across the corners of the nut, inside
GLAND_REACH = 8.0    # nut and thread, inside

SCREW_CORE = 2.5     # for 3 mm screws for plastics, 12 mm long
SCREW_DEEP = 13.0
BOSS_R = 5.0
BOSS_OFF = 3.5       # from the cavity's corner, in x and in y

X0, X1 = -GAP, BOARD_W + GAP                    # the cavity
Y0, Y1 = -BOARD_H - GAP, GAP
Z0, Z1 = -BELOW, BOARD_T + ABOVE
CX, CY = (X0 + X1) / 2, (Y0 + Y1) / 2

# What stands on the board: x0, y0, x1, y1 as on the board, and the height above its upper face.
# Boxes around the 3D models of the board; heights from data sheets where a part is higher than its model.
PARTS = {
    "RV1": (15.7, 1.4, 25.3, 24.6, 28.0),       # Littelfuse: at most 28 with straight leads
    "C17": (7.7, 0.8, 14.7, 27.4, 16.5),
    "L3": (3.0, 27.8, 11.0, 35.8, 4.6),
    "D1": (3.6, 35.0, 14.8, 41.0, 6.5),
    "R22": (4.1, 43.2, 14.9, 45.8, 4.0),
    "R9": (4.1, 46.9, 14.9, 49.5, 4.0),
    "F1": (21.3, 26.2, 30.7, 50.6, 16.0),       # with its cover
    "J1 and plug": (4.0, 51.5, 20.5, 61.5, 24.0),
    "T1": (29.0, 5.0, 43.5, 19.0, 13.5),        # Wuerth: 13.46
    "L4": (0.6, 61.9, 21.6, 76.9, 20.5),        # TDK: 20.5
    "C36": (3.5, 78.0, 16.5, 84.0, 12.0),
    "U1": (22.1, 63.0, 63.1, 89.0, 18.5),
    "Y1": (46.2, 1.6, 58.8, 6.2, 4.5),
    "C10": (66.4, 21.3, 73.0, 27.9, 13.0),
    "C1": (64.7, 58.7, 72.9, 66.9, 13.0),
    "C7": (62.7, 43.1, 80.6, 52.2, 22.5),       # Eaton: 22
    "J2": (76.7, 20.4, 79.3, 35.6, 9.0),
    "J4": (85.0, 80.7, 90.0, 83.3, 9.0),
    "U2": (82.0, 21.0, 99.5, 35.0, 3.0),
    "D2": (65.4, 85.0, 71.0, 91.0, 12.0),
    "D3": (74.4, 85.0, 80.0, 91.0, 12.0),
    "D4": (83.4, 85.0, 89.0, 91.0, 12.0),
}
MAINS = ("RV1", "C17", "L3", "D1", "R22", "R9", "F1", "J1 and plug", "L4", "C36")
LIGHTS = {"D2": "POWER", "D3": "LINE", "D4": "WI-FI"}
LIGHT_TOP = 12.0


def footprints():
    """reference -> centre on the board: the middle of its pads, or the hole."""
    text = PCB.read_text()
    out = {}
    for block in re.split(r"\n\t(?=\(footprint )", text)[1:]:
        ref = re.search(r'\(property "Reference" "([^"]+)"', block)[1]
        x, y, a = re.search(r"\n\t\t\(at ([-\d.]+) ([-\d.]+)(?: ([-\d.]+))?\)", block).groups()
        a = math.radians(float(a or 0))
        pads = [tuple(map(float, p)) for p in re.findall(r"\(pad [^\n]*\n\t\t\t\(at ([-\d.]+) ([-\d.]+)", block)]
        px = sum(p[0] for p in pads) / len(pads)
        py = sum(p[1] for p in pads) / len(pads)
        out[ref] = (float(x) + px * math.cos(a) + py * math.sin(a), float(y) - px * math.sin(a) + py * math.cos(a))
    edge = re.search(r"\(gr_rect\s*\(start ([-\d.]+) ([-\d.]+)\)\s*\(end ([-\d.]+) ([-\d.]+)\)", text)
    return out, tuple(map(float, edge.groups())) if edge else None


FP, EDGE = footprints()
HOLES = [(FP[h][0], -FP[h][1]) for h in ("H1", "H2", "H3", "H4")]
CORNERS = [(x, y) for x in (X0 - BOSS_OFF, X1 + BOSS_OFF) for y in (Y0 - BOSS_OFF, Y1 + BOSS_OFF)]


def box(x0, y0, z0, x1, y1, z1):
    return cq.Workplane("XY").box(x1 - x0, y1 - y0, z1 - z0, centered=False).translate((x0, y0, z0))


def cyl(x, y, z0, z1, d, d2=None):
    if d2 is None:
        return cq.Workplane("XY").circle(d / 2).extrude(z1 - z0).translate((x, y, z0))
    return cq.Workplane("XY").add(cq.Solid.makeCone(d / 2, d2 / 2, z1 - z0)).translate((x, y, z0))


def outline(z0, z1):
    s = box(X0 - WALL, Y0 - WALL, z0, X1 + WALL, Y1 + WALL, z1)
    for x, y in CORNERS:
        s = s.union(cyl(x, y, z0, z1, 2 * BOSS_R))
    return s


def base():
    s = outline(Z0 - WALL, Z1).cut(box(X0, Y0, Z0, X1, Y1, Z1 + 1))
    for x, y in HOLES:
        s = s.union(cyl(x, y, Z0, 0, POST)).union(cyl(x, y, 0, BOARD_T + 1.4, PIN))
    for x, y in CORNERS:
        s = s.cut(cyl(x, y, Z1 - SCREW_DEEP, Z1 + 1, SCREW_CORE))
    hole = cq.Workplane("YZ").circle(GLAND_HOLE / 2).extrude(WALL + 2).translate((X0 - WALL - 1, -GLAND_Y, GLAND_Z))
    return s.cut(hole)


def text(s, words, x, y, size):
    t = cq.Workplane("XY").text(words, size, 0.6, font="DejaVu Sans", kind="bold").translate((x, y, Z1 + WALL - 0.6))
    return s.cut(t)


def lid():
    s = outline(Z1, Z1 + WALL)
    a, b = FIT, FIT + LIP_T
    s = s.union(box(X0 + a, Y0 + a, Z1 - LIP, X1 - a, Y1 - a, Z1).cut(box(X0 + b, Y0 + b, Z1 - LIP - 1, X1 - b, Y1 - b, Z1)))
    for x, y in HOLES:
        low = BOARD_T + HOLD
        s = s.union(cyl(x, y, low, Z1 - 12, PRESS)).union(cyl(x, y, Z1 - 12, Z1, PRESS, PRESS + 1.5))
        s = s.cut(cyl(x, y, low - 1, low + 2.5, PIN + 0.8))
    for x, y in CORNERS:
        s = s.cut(cyl(x, y, Z1 - 1, Z1 + WALL + 1, 3.4)).cut(cyl(x, y, Z1 + WALL - 1.6, Z1 + WALL + 1, 6.4))
    for ref in LIGHTS:                      # a tube down to each light, so that none shines into another's window
        x, y = FP[ref][0], -FP[ref][1]
        s = s.union(cyl(x, y, BOARD_T + LIGHT_TOP + 1.5, Z1, 8.3))
    for ref, name in LIGHTS.items():
        x, y = FP[ref][0], -FP[ref][1]
        s = s.cut(cyl(x, y, 0, Z1 + WALL - WINDOW, 6.0))
        s = text(s, name, x, y + (11.5 if name == "LINE" else 7.5), 2.8)
    s = text(s, "GRIDNET", CX, -22, 11)
    s = text(s, "230 V INSIDE", CX, -40, 6)
    return text(s, "UNPLUG BEFORE OPENING", CX, -50, 5)


def mesh(shape):
    v, f = shape.val().tessellate(0.05, 0.2)
    m = trimesh.Trimesh([p.toTuple() for p in v], f)
    m.merge_vertices(digits_vertex=4)
    m.update_faces(m.nondegenerate_faces())
    return m


def overlap(a, b):
    return a.intersect(b).val().Volume() if a.intersect(b).vals() else 0.0


def check(b, l):
    bad = []

    def need(ok, words):
        print(("ok    " if ok else "WRONG ") + words)
        if not ok:
            bad.append(words)

    need(EDGE is None or [round(v, 3) for v in EDGE] == [0, 0, BOARD_W, BOARD_H], "the board is 100 x 92")
    for ref in LIGHTS:
        p = PARTS[ref]
        need(p[0] < FP[ref][0] < p[2] and p[1] < FP[ref][1] < p[3], f"{ref} is where the table says")
    for ref in ("RV1", "C17", "D1", "F1", "L4", "C36", "U1", "C7", "J2", "J4"):
        p = PARTS[ref]
        need(p[0] - 1 < FP[ref][0] < p[2] + 1 and p[1] - 1 < FP[ref][1] < p[3] + 1, f"{ref} is where the table says")

    for name, s in (("base", b), ("lid", l)):
        need(s.val().isValid() and s.solids().size() == 1, f"{name} is one valid solid")
        need(mesh(s).is_watertight, f"{name} has a closed surface")
    need(overlap(b, l) < 1e-6, "base and lid do not cut into each other")

    board = box(0, -BOARD_H, 0, BOARD_W, 0, BOARD_T)
    for h in ("H1", "H2", "H3", "H4"):       # from the board itself, not from HOLES
        board = board.cut(cyl(FP[h][0], -FP[h][1], -1, BOARD_T + 1, 3.2))
    need(overlap(b, board) < 1e-6 and overlap(l, board) < 1e-6, "the board fits")
    tails = box(3, -BOARD_H + 3, -3.3 - 1, BOARD_W - 3, -3, 0)
    for x, y in HOLES:
        tails = tails.cut(cyl(x, y, -10, 1, POST + 0.5))
    need(overlap(b, tails) < 1e-6, "the pins below the board are clear of the floor by 1 mm")

    nut = cq.Workplane("YZ").circle(GLAND_NUT / 2).extrude(GLAND_REACH).translate((X0, -GLAND_Y, GLAND_Z))
    need(overlap(nut, b) < 1e-6 and overlap(nut, l) < 1e-6, "the gland's nut has room")
    for ref, (x0, y0, x1, y1, h) in PARTS.items():
        m = 0.8
        p = box(x0 - m, -y1 - m, BOARD_T + 0.01, x1 + m, -y0 + m, BOARD_T + h + m)
        near = box(X0, Y0, Z0, X1, Y1, Z1)          # parts at the edge may come nearer to the wall than m
        need(overlap(p.intersect(near), b) < 1e-6 and overlap(p, l) < 1e-6, f"{ref} is clear of the case")
        need(overlap(box(x0, -y1, BOARD_T, x1, -y0, BOARD_T + h), nut) < 1e-6, f"{ref} is clear of the gland")
    x0, y0, x1, y1, h = PARTS["J1 and plug"]
    need(ABOVE - h >= 10, "10 mm above J1's plug to bend the wires")

    # Closed: with a disc for the gland, nothing gets from outside into the cavity but through the joint.
    disc = cq.Workplane("YZ").circle(GLAND_HOLE / 2).extrude(WALL).translate((X0 - WALL, -GLAND_Y, GLAND_Z))
    seam = box(X0, Y0, Z1 - LIP, X1, Y1, Z1).cut(box(X0 + FIT, Y0 + FIT, Z1 - LIP - 1, X1 - FIT, Y1 - FIT, Z1 + 1))
    whole = b.union(l).union(disc).union(seam)
    voids = outline(Z0 - WALL, Z1 + WALL).cut(whole).solids().vals()
    rooms = [v for v in voids if v.Volume() > 5000]
    need(len(rooms) == 1, "one room inside, joined to the outside by the joint only")
    if len(rooms) == 1:
        around = box(X0 - 30, Y0 - 30, Z0 - 30, X1 + 30, Y1 + 30, Z1 + 30).cut(outline(Z0 - WALL, Z1 + WALL))
        thin = min(rooms[0].distance(o) for o in [around.val()] + [v for v in voids if v is not rooms[0]])
        need(thin >= WINDOW - 1e-3, f"{thin:.2f} mm of plastic at the thinnest place")
    need(WALL + LIP >= 7.5, "a way of 7.5 mm at least through the joint")
    screw = BOSS_OFF * math.sqrt(2) - 1.5
    need(screw >= 3, f"{screw:.1f} mm of plastic between the lid's screws and the room")
    for ref in MAINS:
        x0, y0, x1, y1, h = PARTS[ref]
        need(Z1 - LIP - (BOARD_T + h) >= 4, f"{ref} ends 4 mm or more below the joint")
    return bad


def main():
    b, l = base(), lid()
    bad = check(b, l)
    if bad:
        sys.exit(f"{len(bad)} checks failed; nothing written")
    for name, s in (("base", b), ("lid", l)):
        cq.exporters.export(s, str(HERE / f"adapter-{name}.step"))
        p = s.rotate((0, 0, 0), (1, 0, 0), 180) if name == "lid" else s      # as it lies on the printer
        low = p.val().BoundingBox().zmin
        mesh(p.translate((0, 0, -low))).export(HERE / f"adapter-{name}.stl")
    bb = b.union(l).val().BoundingBox()
    grams = sum(s.val().Volume() for s in (b, l)) / 1000 * 1.27
    print(f"outside {bb.xlen:.1f} x {bb.ylen:.1f} x {bb.zlen:.1f} mm, {grams:.0f} g of PETG if printed solid")


if __name__ == "__main__":
    main()
